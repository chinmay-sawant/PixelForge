#include "fc_k_resize.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Table-based scalar horizontal variant (wave 11), defined in
 * fc_k_resize_scalar.c; declared here for the no-SSE2 fallback below. */
void fc_k_resize_h_f32_table_scalar(const float *src, float *dst, size_t src_len, size_t dst_len,
                                    int kind, const size_t *t_idx, const double *t_w,
                                    const double *t_sum, const size_t *t_cnt,
                                    const size_t *t_nearest, const size_t *t_l0,
                                    const size_t *t_l1, const float *t_frac, size_t t_stride);

#if defined(__i386__) || defined(__x86_64__)
#if defined(__SSE2__)
#include <emmintrin.h>

/* SSE2 backends. Horizontal gathers are scalar loads packed with
 * _mm_set_ps (SSE2 has no gather); vertical accumulation is vector
 * mul/add over columns. Per-file -msse2 (32-bit) comes from CMake;
 * SSE2 is baseline on x86_64. */

static float fc_k_sse2_hsum_ps(__m128 v)
{
    __m128 shuf = _mm_movehl_ps(v, v);
    __m128 sums = _mm_add_ps(v, shuf);
    sums = _mm_add_ss(sums, _mm_shuffle_ps(sums, sums, 1));
    return _mm_cvtss_f32(sums);
}

static uint32_t fc_k_load_u32(const uint8_t *p)
{
    uint32_t v = 0u;
    /* Exactly the 4 bytes of the word being loaded. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(&v, p, sizeof(v));
    return v;
}

void fc_k_resize_h_f32_sse2(const float *src, float *dst, size_t src_len, size_t dst_len, int kind)
{
    if (src == NULL || dst == NULL || src_len == 0u || dst_len == 0u) {
        return;
    }
    if (src_len == 1u) {
        size_t d = 0;
        for (d = 0u; d < dst_len; d++) {
            dst[d] = src[0];
        }
        return;
    }
    size_t d = 0u;
    if (kind == FC_K_RESIZE_BILINEAR && src_len <= dst_len) {
        /* Upscale bilinear: 2 taps, vectorised lerp over dst. */
        for (; d + 4u <= dst_len; d += 4u) {
            size_t idx0[4];
            size_t idx1[4];
            float frac[4];
            float inv[4];
            size_t j = 0;
            for (j = 0u; j < 4u; j++) {
                fc_k_resize_bilinear_lerp(d + j, src_len, dst_len, &idx0[j], &idx1[j], &frac[j]);
                inv[j] = 1.0f - frac[j];
            }
            __m128 g0 = _mm_set_ps(src[idx0[3]], src[idx0[2]], src[idx0[1]], src[idx0[0]]);
            __m128 g1 = _mm_set_ps(src[idx1[3]], src[idx1[2]], src[idx1[1]], src[idx1[0]]);
            __m128 a = _mm_loadu_ps(inv);
            __m128 b = _mm_loadu_ps(frac);
            __m128 r = _mm_add_ps(_mm_mul_ps(a, g0), _mm_mul_ps(b, g1));
            _mm_storeu_ps(dst + d, r);
        }
        for (; d < dst_len; d++) {
            size_t i0 = 0u;
            size_t i1 = 0u;
            float f = 0.0f;
            fc_k_resize_bilinear_lerp(d, src_len, dst_len, &i0, &i1, &f);
            dst[d] = (1.0f - f) * src[i0] + f * src[i1];
        }
        return;
    }
    /* General path: dot over taps, 4 gathers at a time. */
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    for (; d < dst_len; d++) {
        double center = fc_k_resize_center(d, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        __m128 acc = _mm_setzero_ps();
        double sum = 0.0;
        size_t idx[4] = {0u, 0u, 0u, 0u};
        float wgt[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        size_t n = 0u;
        int64_t s = 0;
        for (s = first; s <= last; s++) {
            double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
            if (w == 0.0) {
                continue;
            }
            sum += w;
            idx[n] = fc_k_resize_clamp_index(s, src_len);
            wgt[n] = (float)w;
            n++;
            if (n == 4u) {
                __m128 g = _mm_set_ps(src[idx[3]], src[idx[2]], src[idx[1]], src[idx[0]]);
                __m128 wv = _mm_loadu_ps(wgt);
                acc = _mm_add_ps(acc, _mm_mul_ps(g, wv));
                idx[0] = 0u;
                idx[1] = 0u;
                idx[2] = 0u;
                idx[3] = 0u;
                wgt[0] = 0.0f;
                wgt[1] = 0.0f;
                wgt[2] = 0.0f;
                wgt[3] = 0.0f;
                n = 0u;
            }
        }
        double sum_abs = sum < 0.0 ? -sum : sum;
        if (sum_abs < 1e-12) {
            dst[d] = src[fc_k_resize_nearest_index(d, src_len, dst_len)];
            continue;
        }
        if (n > 0u) {
            __m128 g = _mm_set_ps(src[idx[3]], src[idx[2]], src[idx[1]], src[idx[0]]);
            __m128 wv = _mm_loadu_ps(wgt);
            acc = _mm_add_ps(acc, _mm_mul_ps(g, wv));
        }
        dst[d] = fc_k_sse2_hsum_ps(acc) / (float)sum;
    }
}

/* Table-based SSE2 horizontal (wave 11): replays this backend's own
 * arithmetic on the prebuilt taps -- bilinear-upscale lerp chunks and
 * scalar lerp tail with the stored lerp parameters, otherwise 4-wide
 * float tap chunks with the stored raw weights cast to float, zero
 * padded remainder, horizontal sum and division by (float)sum. The tap
 * order, chunking and every float operation match the non-table
 * kernel. A NULL table delegates to that kernel. */
void fc_k_resize_h_f32_table_sse2(const float *src, float *dst, size_t src_len, size_t dst_len,
                                  int kind, const size_t *t_idx, const double *t_w,
                                  const double *t_sum, const size_t *t_cnt,
                                  const size_t *t_nearest, const size_t *t_l0,
                                  const size_t *t_l1, const float *t_frac, size_t t_stride)
{
    if (src == NULL || dst == NULL || src_len == 0u || dst_len == 0u) {
        return;
    }
    if (src_len == 1u) {
        size_t d = 0;
        for (d = 0u; d < dst_len; d++) {
            dst[d] = src[0];
        }
        return;
    }
    if (t_cnt == NULL) {
        fc_k_resize_h_f32_sse2(src, dst, src_len, dst_len, kind);
        return;
    }
    size_t d = 0u;
    if (kind == FC_K_RESIZE_BILINEAR && src_len <= dst_len) {
        if (t_l0 == NULL || t_l1 == NULL || t_frac == NULL) {
            fc_k_resize_h_f32_sse2(src, dst, src_len, dst_len, kind);
            return;
        }
        for (; d + 4u <= dst_len; d += 4u) {
            float frac[4];
            float inv[4];
            size_t j = 0;
            for (j = 0u; j < 4u; j++) {
                frac[j] = t_frac[d + j];
                inv[j] = 1.0f - frac[j];
            }
            __m128 g0 = _mm_set_ps(src[t_l0[d + 3u]], src[t_l0[d + 2u]], src[t_l0[d + 1u]],
                                   src[t_l0[d]]);
            __m128 g1 = _mm_set_ps(src[t_l1[d + 3u]], src[t_l1[d + 2u]], src[t_l1[d + 1u]],
                                   src[t_l1[d]]);
            __m128 a = _mm_loadu_ps(inv);
            __m128 b = _mm_loadu_ps(frac);
            __m128 r = _mm_add_ps(_mm_mul_ps(a, g0), _mm_mul_ps(b, g1));
            _mm_storeu_ps(dst + d, r);
        }
        for (; d < dst_len; d++) {
            dst[d] = (1.0f - t_frac[d]) * src[t_l0[d]] + t_frac[d] * src[t_l1[d]];
        }
        return;
    }
    if (t_idx == NULL || t_w == NULL || t_sum == NULL || t_nearest == NULL) {
        fc_k_resize_h_f32_sse2(src, dst, src_len, dst_len, kind);
        return;
    }
    for (; d < dst_len; d++) {
        double sum = t_sum[d];
        double sum_abs = sum < 0.0 ? -sum : sum;
        if (sum_abs < 1e-12) {
            dst[d] = src[t_nearest[d]];
            continue;
        }
        const size_t *row_idx = t_idx + d * t_stride;
        const double *row_w = t_w + d * t_stride;
        __m128 acc = _mm_setzero_ps();
        size_t idx[4] = {0u, 0u, 0u, 0u};
        float wgt[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        size_t n = 0u;
        size_t tap = 0u;
        for (; tap < t_cnt[d]; tap++) {
            idx[n] = row_idx[tap];
            wgt[n] = (float)row_w[tap];
            n++;
            if (n == 4u) {
                __m128 g = _mm_set_ps(src[idx[3]], src[idx[2]], src[idx[1]], src[idx[0]]);
                __m128 wv = _mm_loadu_ps(wgt);
                acc = _mm_add_ps(acc, _mm_mul_ps(g, wv));
                idx[0] = 0u;
                idx[1] = 0u;
                idx[2] = 0u;
                idx[3] = 0u;
                wgt[0] = 0.0f;
                wgt[1] = 0.0f;
                wgt[2] = 0.0f;
                wgt[3] = 0.0f;
                n = 0u;
            }
        }
        if (n > 0u) {
            __m128 g = _mm_set_ps(src[idx[3]], src[idx[2]], src[idx[1]], src[idx[0]]);
            __m128 wv = _mm_loadu_ps(wgt);
            acc = _mm_add_ps(acc, _mm_mul_ps(g, wv));
        }
        dst[d] = fc_k_sse2_hsum_ps(acc) / (float)sum;
    }
}

void fc_k_resize_v_f32_range_sse2(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end)
{
    if (src == NULL || dst == NULL || width == 0u || src_len == 0u || dst_len == 0u) {
        return;
    }
    if (dst_begin > dst_len) {
        dst_begin = dst_len;
    }
    if (dst_end > dst_len) {
        dst_end = dst_len;
    }
    if (dst_begin >= dst_end) {
        return;
    }
    if (src_len == 1u) {
        size_t dy = 0;
        for (dy = dst_begin; dy < dst_end; dy++) {
            /* dy is in the clamped [dst_begin, dst_end) range; one width row. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(dst + dy * width, src, width * sizeof(float));
        }
        return;
    }
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    /* Prebuilt tap table for this range: the kernel weights depend only
     * on the dst row, so each row's unmerged raw taps (clamped index,
     * weight, sum) are evaluated once here instead of twice per row in
     * the loops below (two sin() calls per tap for lanczos). The build
     * runs the same first loop as before (same evaluations, same
     * nonzero-tap sum order) and now stores the normalised float weight
     * wn = (float)(w / sum) computed once per tap at build time instead
     * of recomputing the same double division per tap per row below;
     * the stored float is bit-identical to the value the accumulation
     * loop computed, and a row whose weight sum is ~0 keeps count 0,
     * which the accumulation treats as the nearest-row fallback. Past
     * the entry cap, or on allocation failure, the original
     * two-evaluation per-row path runs. libc malloc/free: this may run
     * on pool workers (see the scalar backend for why fc_mem_* is
     * avoided here). */
    size_t rows = dst_end - dst_begin;
    size_t stride = 0u;
    if (2.0 * params.radius + 3.0 <= 9007199254740992.0) {
        /* +4 (not +2): taps per row are at most ceil(2r)+1 in exact
         * arithmetic; the extra slack absorbs endpoint rounding in
         * ceil(center-radius)/floor(center+radius). */
        stride = (size_t)ceil(2.0 * params.radius) + 4u;
    }
    size_t *t_idx = NULL;
    float *t_wn = NULL;
    size_t *t_cnt = NULL;
    if (stride != 0u && rows != 0u && stride <= ((size_t)1u << 20) &&
        rows <= (((size_t)1u << 20) / stride)) {
        size_t total = rows * stride;
        double *raw = (double *)malloc(stride * sizeof(double));
        t_idx = (size_t *)malloc(total * sizeof(size_t));
        if (t_idx != NULL) {
            t_wn = (float *)malloc(total * sizeof(float));
            if (t_wn != NULL) {
                t_cnt = (size_t *)malloc(rows * sizeof(size_t));
                if (t_cnt == NULL) {
                    free(t_wn);
                    t_wn = NULL;
                }
            }
            if (t_wn == NULL) {
                free(t_idx);
                t_idx = NULL;
            }
        }
        if (t_idx != NULL && raw == NULL) {
            free(t_idx);
            t_idx = NULL;
            free(t_wn);
            t_wn = NULL;
            free(t_cnt);
            t_cnt = NULL;
        }
        if (t_idx != NULL) {
            size_t r = 0u;
            for (r = 0u; r < rows; r++) {
                double center = fc_k_resize_center(dst_begin + r, params.scale);
                int64_t first = 0;
                int64_t last = 0;
                fc_k_resize_tap_range(center, params.radius, &first, &last);
                double sum = 0.0;
                size_t cnt = 0u;
                int64_t s = 0;
                for (s = first; s <= last; s++) {
                    double w =
                        fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                    if (w != 0.0) {
                        sum += w;
                        raw[cnt] = w;
                        t_idx[r * stride + cnt] = fc_k_resize_clamp_index(s, src_len);
                        cnt++;
                    }
                }
                double row_sum_abs = sum < 0.0 ? -sum : sum;
                if (cnt == 0u || row_sum_abs < 1e-12) {
                    t_cnt[r] = 0u;
                    continue;
                }
                size_t tap = 0u;
                for (; tap < cnt; tap++) {
                    t_wn[r * stride + tap] = (float)(raw[tap] / sum);
                }
                t_cnt[r] = cnt;
            }
        }
        free(raw);
    }
    size_t dy = 0;
    for (dy = dst_begin; dy < dst_end; dy++) {
        float *dst_row = dst + dy * width;
        const float *twn = NULL;
        const size_t *tidx = NULL;
        size_t tcnt = 0u;
        int have_table = 0;
        double center = 0.0;
        int64_t first = 0;
        int64_t last = 0;
        double sum = 0.0;
        if (t_idx != NULL) {
            /* Table row: normalised weights and the ~0-sum fallback were
             * resolved at build time, so no per-row center/tap-range
             * recomputation is needed here. */
            size_t r = dy - dst_begin;
            if (t_cnt[r] == 0u) {
                /* Nearest index is clamped into src by fc_k_resize_nearest_index. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(dst_row, src + fc_k_resize_nearest_index(dy, src_len, dst_len) * width,
                       width * sizeof(float));
                continue;
            }
            twn = t_wn + r * stride;
            tidx = t_idx + r * stride;
            tcnt = t_cnt[r];
            have_table = 1;
        } else {
            int64_t s = 0;
            center = fc_k_resize_center(dy, params.scale);
            fc_k_resize_tap_range(center, params.radius, &first, &last);
            for (s = first; s <= last; s++) {
                double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                if (w != 0.0) {
                    sum += w;
                }
            }
            double sum_abs = sum < 0.0 ? -sum : sum;
            if (sum_abs < 1e-12) {
                /* Nearest index is clamped into src by fc_k_resize_nearest_index. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(dst_row, src + fc_k_resize_nearest_index(dy, src_len, dst_len) * width,
                       width * sizeof(float));
                continue;
            }
        }
        /* dst_row is one width-float row of the dst plane. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(dst_row, 0, width * sizeof(float));
        size_t ntaps = have_table ? tcnt : (size_t)(last - first + 1);
        size_t tap = 0u;
        for (; tap < ntaps; tap++) {
            float wn = 0.0f;
            size_t sidx = 0u;
            if (have_table) {
                wn = twn[tap];
                sidx = tidx[tap];
            } else {
                int64_t s = first + (int64_t)tap;
                double w =
                    fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                if (w == 0.0) {
                    continue;
                }
                wn = (float)(w / sum);
                sidx = fc_k_resize_clamp_index(s, src_len);
            }
            const float *row = src + sidx * width;
            __m128 wv = _mm_set1_ps(wn);
            size_t x = 0u;
            for (; x + 4u <= width; x += 4u) {
                __m128 acc = _mm_loadu_ps(dst_row + x);
                __m128 v = _mm_loadu_ps(row + x);
                acc = _mm_add_ps(acc, _mm_mul_ps(wv, v));
                _mm_storeu_ps(dst_row + x, acc);
            }
            for (; x < width; x++) {
                dst_row[x] += wn * row[x];
            }
        }
    }
    free(t_idx);
    free(t_wn);
    free(t_cnt);
}

void fc_k_resize_v_f32_sse2(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind)
{
    fc_k_resize_v_f32_range_sse2(src, width, src_len, dst, dst_len, kind, 0u, dst_len);
}

void fc_k_nearest_px4_row_sse2(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w)
{
    if (src_row == NULL || col_map == NULL || dst_row == NULL) {
        return;
    }
    size_t d = 0u;
    for (; d + 4u <= dst_w; d += 4u) {
        __m128i v = _mm_set_epi32((int32_t)fc_k_load_u32(src_row + (size_t)col_map[d + 3u] * 4u),
                                  (int32_t)fc_k_load_u32(src_row + (size_t)col_map[d + 2u] * 4u),
                                  (int32_t)fc_k_load_u32(src_row + (size_t)col_map[d + 1u] * 4u),
                                  (int32_t)fc_k_load_u32(src_row + (size_t)col_map[d] * 4u));
        _mm_storeu_si128((__m128i *)(dst_row + d * 4u), v);
    }
    for (; d < dst_w; d++) {
        /* One validated 4-byte pixel (col_map entries must be valid). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row + d * 4u, src_row + (size_t)col_map[d] * 4u, 4u);
    }
}
#else
/* x86 without SSE2 enabled at compile time: scalar wrappers keep the
 * symbols defined; dispatch only picks this backend when SSE2 exists. */
void fc_k_resize_h_f32_sse2(const float *src, float *dst, size_t src_len, size_t dst_len, int kind)
{
    fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
}
void fc_k_resize_h_f32_table_sse2(const float *src, float *dst, size_t src_len, size_t dst_len,
                                  int kind, const size_t *t_idx, const double *t_w,
                                  const double *t_sum, const size_t *t_cnt,
                                  const size_t *t_nearest, const size_t *t_l0, const size_t *t_l1,
                                  const float *t_frac, size_t t_stride)
{
    fc_k_resize_h_f32_table_scalar(src, dst, src_len, dst_len, kind, t_idx, t_w, t_sum, t_cnt,
                                   t_nearest, t_l0, t_l1, t_frac, t_stride);
}
void fc_k_resize_v_f32_range_sse2(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end)
{
    fc_k_resize_v_f32_range_scalar(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
}
void fc_k_resize_v_f32_sse2(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind)
{
    fc_k_resize_v_f32_scalar(src, width, src_len, dst, dst_len, kind);
}
void fc_k_nearest_px4_row_sse2(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w)
{
    fc_k_nearest_px4_row_scalar(src_row, col_map, dst_row, dst_w);
}
#endif /* __SSE2__ */
#endif /* x86 */
