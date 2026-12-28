#include "fc_k_resize.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Table-based scalar horizontal variant (wave 11), defined in
 * fc_k_resize_scalar.c; declared here for the no-AVX2 fallback below. */
void fc_k_resize_h_f32_table_scalar(const float *src, float *dst, size_t src_len, size_t dst_len,
                                    int kind, const size_t *t_idx, const double *t_w,
                                    const double *t_sum, const size_t *t_cnt,
                                    const size_t *t_nearest, const size_t *t_l0,
                                    const size_t *t_l1, const float *t_frac, size_t t_stride);

#if defined(__i386__) || defined(__x86_64__)
#if defined(__AVX2__)
#include <immintrin.h>

/* AVX2 backends: horizontal bilinear via _mm256_i32gather_ps lerp,
 * general horizontal via gathered tap chunks (mul/add, no FMA so the
 * file builds with plain -mavx2), vertical via mul/add over columns.
 * Per-file -mavx2 comes from CMake. */

static float fc_k_avx2_hsum_ps(__m256 v)
{
    __m128 low = _mm256_castps256_ps128(v);
    __m128 high = _mm256_extractf128_ps(v, 1);
    __m128 sum128 = _mm_add_ps(low, high);
    __m128 shuf = _mm_movehl_ps(sum128, sum128);
    __m128 sums = _mm_add_ps(sum128, shuf);
    sums = _mm_add_ss(sums, _mm_shuffle_ps(sums, sums, 1));
    return _mm_cvtss_f32(sums);
}

void fc_k_resize_h_f32_avx2(const float *src, float *dst, size_t src_len, size_t dst_len, int kind)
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
    if (src_len > 2147483647u) {
        fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
        return;
    }
    size_t d = 0u;
    if (kind == FC_K_RESIZE_BILINEAR && src_len <= dst_len) {
        for (; d + 8u <= dst_len; d += 8u) {
            int32_t idx0[8];
            int32_t idx1[8];
            float frac[8];
            float inv[8];
            size_t j = 0;
            for (j = 0u; j < 8u; j++) {
                size_t a = 0u;
                size_t b = 0u;
                float f = 0.0f;
                fc_k_resize_bilinear_lerp(d + j, src_len, dst_len, &a, &b, &f);
                idx0[j] = (int32_t)a;
                idx1[j] = (int32_t)b;
                frac[j] = f;
                inv[j] = 1.0f - f;
            }
            __m256i i0v = _mm256_loadu_si256((const __m256i *)idx0);
            __m256i i1v = _mm256_loadu_si256((const __m256i *)idx1);
            __m256 g0 = _mm256_i32gather_ps(src, i0v, 4);
            __m256 g1 = _mm256_i32gather_ps(src, i1v, 4);
            __m256 a = _mm256_loadu_ps(inv);
            __m256 b = _mm256_loadu_ps(frac);
            __m256 r = _mm256_add_ps(_mm256_mul_ps(a, g0), _mm256_mul_ps(b, g1));
            _mm256_storeu_ps(dst + d, r);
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
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    for (; d < dst_len; d++) {
        double center = fc_k_resize_center(d, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        __m256 acc = _mm256_setzero_ps();
        double sum = 0.0;
        int32_t idx[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        float wgt[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        size_t n = 0u;
        int64_t s = 0;
        for (s = first; s <= last; s++) {
            double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
            if (w == 0.0) {
                continue;
            }
            sum += w;
            idx[n] = (int32_t)fc_k_resize_clamp_index(s, src_len);
            wgt[n] = (float)w;
            n++;
            if (n == 8u) {
                __m256i iv = _mm256_loadu_si256((const __m256i *)idx);
                __m256 g = _mm256_i32gather_ps(src, iv, 4);
                acc = _mm256_add_ps(acc, _mm256_mul_ps(g, _mm256_loadu_ps(wgt)));
                /* Length is sizeof() of the stack object it zeroes. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(idx, 0, sizeof(idx));
                /* Length is sizeof() of the stack object it zeroes. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(wgt, 0, sizeof(wgt));
                n = 0u;
            }
        }
        double sum_abs = sum < 0.0 ? -sum : sum;
        if (sum_abs < 1e-12) {
            dst[d] = src[fc_k_resize_nearest_index(d, src_len, dst_len)];
            continue;
        }
        if (n > 0u) {
            __m256i iv = _mm256_loadu_si256((const __m256i *)idx);
            __m256 g = _mm256_i32gather_ps(src, iv, 4);
            acc = _mm256_add_ps(acc, _mm256_mul_ps(g, _mm256_loadu_ps(wgt)));
        }
        dst[d] = fc_k_avx2_hsum_ps(acc) / (float)sum;
    }
}

/* Table-based AVX2 horizontal (wave 11): replays this backend's own
 * arithmetic on the prebuilt taps -- bilinear-upscale lerp chunks and
 * scalar lerp tail with the stored lerp parameters, otherwise 8-wide
 * gathered float tap chunks with the stored raw weights cast to float,
 * zero padded remainder, horizontal sum and division by (float)sum.
 * The tap order, chunking and every float operation match the
 * non-table kernel. A NULL table delegates to that kernel. */
void fc_k_resize_h_f32_table_avx2(const float *src, float *dst, size_t src_len, size_t dst_len,
                                  int kind, const size_t *t_idx, const double *t_w,
                                  const double *t_sum, const size_t *t_cnt,
                                  const size_t *t_nearest, const size_t *t_l0, const size_t *t_l1,
                                  const float *t_frac, size_t t_stride)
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
    if (src_len > 2147483647u) {
        fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
        return;
    }
    if (t_cnt == NULL) {
        fc_k_resize_h_f32_avx2(src, dst, src_len, dst_len, kind);
        return;
    }
    size_t d = 0u;
    if (kind == FC_K_RESIZE_BILINEAR && src_len <= dst_len) {
        if (t_l0 == NULL || t_l1 == NULL || t_frac == NULL) {
            fc_k_resize_h_f32_avx2(src, dst, src_len, dst_len, kind);
            return;
        }
        for (; d + 8u <= dst_len; d += 8u) {
            int32_t idx0[8];
            int32_t idx1[8];
            float frac[8];
            float inv[8];
            size_t j = 0;
            for (j = 0u; j < 8u; j++) {
                idx0[j] = (int32_t)t_l0[d + j];
                idx1[j] = (int32_t)t_l1[d + j];
                frac[j] = t_frac[d + j];
                inv[j] = 1.0f - frac[j];
            }
            __m256i i0v = _mm256_loadu_si256((const __m256i *)idx0);
            __m256i i1v = _mm256_loadu_si256((const __m256i *)idx1);
            __m256 g0 = _mm256_i32gather_ps(src, i0v, 4);
            __m256 g1 = _mm256_i32gather_ps(src, i1v, 4);
            __m256 a = _mm256_loadu_ps(inv);
            __m256 b = _mm256_loadu_ps(frac);
            __m256 r = _mm256_add_ps(_mm256_mul_ps(a, g0), _mm256_mul_ps(b, g1));
            _mm256_storeu_ps(dst + d, r);
        }
        for (; d < dst_len; d++) {
            dst[d] = (1.0f - t_frac[d]) * src[t_l0[d]] + t_frac[d] * src[t_l1[d]];
        }
        return;
    }
    if (t_idx == NULL || t_w == NULL || t_sum == NULL || t_nearest == NULL) {
        fc_k_resize_h_f32_avx2(src, dst, src_len, dst_len, kind);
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
        __m256 acc = _mm256_setzero_ps();
        int32_t idx[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        float wgt[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        size_t n = 0u;
        size_t tap = 0u;
        for (; tap < t_cnt[d]; tap++) {
            idx[n] = (int32_t)row_idx[tap];
            wgt[n] = (float)row_w[tap];
            n++;
            if (n == 8u) {
                __m256i iv = _mm256_loadu_si256((const __m256i *)idx);
                __m256 g = _mm256_i32gather_ps(src, iv, 4);
                acc = _mm256_add_ps(acc, _mm256_mul_ps(g, _mm256_loadu_ps(wgt)));
                /* Length is sizeof() of the stack object it zeroes. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(idx, 0, sizeof(idx));
                /* Length is sizeof() of the stack object it zeroes. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(wgt, 0, sizeof(wgt));
                n = 0u;
            }
        }
        if (n > 0u) {
            __m256i iv = _mm256_loadu_si256((const __m256i *)idx);
            __m256 g = _mm256_i32gather_ps(src, iv, 4);
            acc = _mm256_add_ps(acc, _mm256_mul_ps(g, _mm256_loadu_ps(wgt)));
        }
        dst[d] = fc_k_avx2_hsum_ps(acc) / (float)sum;
    }
}

void fc_k_resize_v_f32_range_avx2(const float *src, size_t width, size_t src_len, float *dst,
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
            __m256 wv = _mm256_set1_ps(wn);
            size_t x = 0u;
            for (; x + 8u <= width; x += 8u) {
                __m256 acc = _mm256_loadu_ps(dst_row + x);
                __m256 v = _mm256_loadu_ps(row + x);
                acc = _mm256_add_ps(acc, _mm256_mul_ps(wv, v));
                _mm256_storeu_ps(dst_row + x, acc);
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

void fc_k_resize_v_f32_avx2(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind)
{
    fc_k_resize_v_f32_range_avx2(src, width, src_len, dst, dst_len, kind, 0u, dst_len);
}

void fc_k_nearest_px4_row_avx2(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w)
{
    if (src_row == NULL || col_map == NULL || dst_row == NULL) {
        return;
    }
    size_t d = 0u;
    for (; d + 8u <= dst_w; d += 8u) {
        int32_t idx[8];
        size_t j = 0;
        for (j = 0u; j < 8u; j++) {
            idx[j] = (int32_t)col_map[d + j];
        }
        __m256i iv = _mm256_loadu_si256((const __m256i *)idx);
        __m256i v = _mm256_i32gather_epi32((const int32_t *)src_row, iv, 4);
        _mm256_storeu_si256((__m256i *)(dst_row + d * 4u), v);
    }
    for (; d < dst_w; d++) {
        /* One validated 4-byte pixel (col_map entries must be valid). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row + d * 4u, src_row + (size_t)col_map[d] * 4u, 4u);
    }
}
#else
void fc_k_resize_h_f32_avx2(const float *src, float *dst, size_t src_len, size_t dst_len, int kind)
{
    fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
}
void fc_k_resize_h_f32_table_avx2(const float *src, float *dst, size_t src_len, size_t dst_len,
                                  int kind, const size_t *t_idx, const double *t_w,
                                  const double *t_sum, const size_t *t_cnt,
                                  const size_t *t_nearest, const size_t *t_l0, const size_t *t_l1,
                                  const float *t_frac, size_t t_stride)
{
    fc_k_resize_h_f32_table_scalar(src, dst, src_len, dst_len, kind, t_idx, t_w, t_sum, t_cnt,
                                   t_nearest, t_l0, t_l1, t_frac, t_stride);
}
void fc_k_resize_v_f32_range_avx2(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end)
{
    fc_k_resize_v_f32_range_scalar(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
}
void fc_k_resize_v_f32_avx2(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind)
{
    fc_k_resize_v_f32_scalar(src, width, src_len, dst, dst_len, kind);
}
void fc_k_nearest_px4_row_avx2(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w)
{
    fc_k_nearest_px4_row_scalar(src_row, col_map, dst_row, dst_w);
}
#endif /* __AVX2__ */
#endif /* x86 */
