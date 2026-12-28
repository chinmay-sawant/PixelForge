#include "fc_k_resize.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__i386__) || defined(__x86_64__)
#if defined(__AVX512F__)
#include <immintrin.h>

#if defined(__GNUC__) && !defined(__clang__)
/* GCC 11 header converts the 0xFFFF mask to signed short inside the
 * gather intrinsics, tripping -Wsign-conversion spuriously. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif

/* AVX-512F backends: 16-wide gathers / mul-add. Compile-only on hosts
 * without AVX-512; dispatch never selects this backend unless CPU and
 * OS support are reported by fc_cpu_features(). Per-file
 * -mavx512f/-mavx512bw come from CMake. */

static float fc_k_avx512_hsum_ps(__m512 v)
{
    /* Lane store + scalar sum: avoids extractf32x8 (AVX512DQ-only in
       GCC) and is only on the generic-tap path, not the bilinear hot path. */
    float lanes[16];
    float sum = 0.0f;
    size_t i = 0u;
    _mm512_storeu_ps(lanes, v);
    for (i = 0u; i < 16u; i++) {
        sum += lanes[i];
    }
    return sum;
}

void fc_k_resize_h_f32_avx512(const float *src, float *dst, size_t src_len, size_t dst_len,
                              int kind)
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
        for (; d + 16u <= dst_len; d += 16u) {
            int32_t idx0[16];
            int32_t idx1[16];
            float frac[16];
            float inv[16];
            size_t j = 0;
            for (j = 0u; j < 16u; j++) {
                size_t a = 0u;
                size_t b = 0u;
                float f = 0.0f;
                fc_k_resize_bilinear_lerp(d + j, src_len, dst_len, &a, &b, &f);
                idx0[j] = (int32_t)a;
                idx1[j] = (int32_t)b;
                frac[j] = f;
                inv[j] = 1.0f - f;
            }
            __m512i i0v = _mm512_loadu_si512(idx0);
            __m512i i1v = _mm512_loadu_si512(idx1);
            __mmask16 all = (__mmask16)0xFFFFu;
            __m512 g0 = _mm512_mask_i32gather_ps(_mm512_setzero_ps(), all, i0v, src, 4);
            __m512 g1 = _mm512_mask_i32gather_ps(_mm512_setzero_ps(), all, i1v, src, 4);
            __m512 a = _mm512_loadu_ps(inv);
            __m512 b = _mm512_loadu_ps(frac);
            __m512 r = _mm512_add_ps(_mm512_mul_ps(a, g0), _mm512_mul_ps(b, g1));
            _mm512_storeu_ps(dst + d, r);
        }
        for (; d < dst_len; d++) {
            dst[d] = fc_k_resize_h_dot_scalar(src, src_len, dst_len, d, kind);
        }
        return;
    }
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    for (; d < dst_len; d++) {
        double center = fc_k_resize_center(d, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        __m512 acc = _mm512_setzero_ps();
        double sum = 0.0;
        int32_t idx[16];
        float wgt[16];
        size_t n = 0u;
        size_t j = 0;
        for (j = 0u; j < 16u; j++) {
            idx[j] = 0;
            wgt[j] = 0.0f;
        }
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
            if (n == 16u) {
                __m512i iv = _mm512_loadu_si512(idx);
                __mmask16 all = (__mmask16)0xFFFFu;
                __m512 g = _mm512_mask_i32gather_ps(_mm512_setzero_ps(), all, iv, src, 4);
                acc = _mm512_add_ps(acc, _mm512_mul_ps(g, _mm512_loadu_ps(wgt)));
                for (j = 0u; j < 16u; j++) {
                    idx[j] = 0;
                    wgt[j] = 0.0f;
                }
                n = 0u;
            }
        }
        double sum_abs = sum < 0.0 ? -sum : sum;
        if (sum_abs < 1e-12) {
            dst[d] = src[fc_k_resize_nearest_index(d, src_len, dst_len)];
            continue;
        }
        if (n > 0u) {
            __m512i iv = _mm512_loadu_si512(idx);
            __mmask16 all = (__mmask16)0xFFFFu;
            __m512 g = _mm512_mask_i32gather_ps(_mm512_setzero_ps(), all, iv, src, 4);
            acc = _mm512_add_ps(acc, _mm512_mul_ps(g, _mm512_loadu_ps(wgt)));
        }
        dst[d] = fc_k_avx512_hsum_ps(acc) / (float)sum;
    }
}

void fc_k_resize_v_f32_range_avx512(const float *src, size_t width, size_t src_len, float *dst,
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
     * nonzero-tap sum order) and the accumulation applies the same
     * (float)(w / sum) per tap in the same tap order, so every float
     * operation is unchanged. Past the entry cap, or on allocation
     * failure, the original two-evaluation per-row path runs. libc
     * malloc/free: this may run on pool workers (see the scalar backend
     * for why fc_mem_* is avoided here). */
    size_t rows = dst_end - dst_begin;
    size_t stride = 0u;
    if (2.0 * params.radius + 3.0 <= 9007199254740992.0) {
        /* +4 (not +2): taps per row are at most ceil(2r)+1 in exact
         * arithmetic; the extra slack absorbs endpoint rounding in
         * ceil(center-radius)/floor(center+radius). */
        stride = (size_t)ceil(2.0 * params.radius) + 4u;
    }
    size_t *t_idx = NULL;
    double *t_w = NULL;
    double *t_sum = NULL;
    size_t *t_cnt = NULL;
    if (stride != 0u && rows != 0u && stride <= ((size_t)1u << 20) &&
        rows <= (((size_t)1u << 20) / stride)) {
        size_t total = rows * stride;
        t_idx = (size_t *)malloc(total * sizeof(size_t));
        if (t_idx != NULL) {
            t_w = (double *)malloc(total * sizeof(double));
            if (t_w != NULL) {
                t_sum = (double *)malloc(rows * sizeof(double));
                if (t_sum != NULL) {
                    t_cnt = (size_t *)malloc(rows * sizeof(size_t));
                    if (t_cnt == NULL) {
                        free(t_sum);
                        t_sum = NULL;
                    }
                }
                if (t_sum == NULL) {
                    free(t_w);
                    t_w = NULL;
                }
            }
            if (t_w == NULL) {
                free(t_idx);
                t_idx = NULL;
            }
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
                        t_w[r * stride + cnt] = w;
                        t_idx[r * stride + cnt] = fc_k_resize_clamp_index(s, src_len);
                        cnt++;
                    }
                }
                t_sum[r] = sum;
                t_cnt[r] = cnt;
            }
        }
    }
    size_t dy = 0;
    for (dy = dst_begin; dy < dst_end; dy++) {
        float *dst_row = dst + dy * width;
        double center = fc_k_resize_center(dy, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        double sum = 0.0;
        int64_t s = 0;
        const double *tw = NULL;
        const size_t *tidx = NULL;
        size_t tcnt = 0u;
        int have_table = 0;
        if (t_idx != NULL) {
            size_t r = dy - dst_begin;
            sum = t_sum[r];
            tw = t_w + r * stride;
            tidx = t_idx + r * stride;
            tcnt = t_cnt[r];
            have_table = 1;
        } else {
            for (s = first; s <= last; s++) {
                double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                if (w != 0.0) {
                    sum += w;
                }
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
        /* dst_row is one width-float row of the dst plane. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(dst_row, 0, width * sizeof(float));
        size_t ntaps = have_table ? tcnt : (size_t)(last - first + 1);
        size_t tap = 0u;
        for (; tap < ntaps; tap++) {
            double w = 0.0;
            size_t sidx = 0u;
            if (have_table) {
                w = tw[tap];
                sidx = tidx[tap];
            } else {
                s = first + (int64_t)tap;
                w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                if (w == 0.0) {
                    continue;
                }
                sidx = fc_k_resize_clamp_index(s, src_len);
            }
            float wn = (float)(w / sum);
            const float *row = src + sidx * width;
            __m512 wv = _mm512_set1_ps(wn);
            size_t x = 0u;
            for (; x + 16u <= width; x += 16u) {
                __m512 acc = _mm512_loadu_ps(dst_row + x);
                __m512 v = _mm512_loadu_ps(row + x);
                acc = _mm512_add_ps(acc, _mm512_mul_ps(wv, v));
                _mm512_storeu_ps(dst_row + x, acc);
            }
            for (; x < width; x++) {
                dst_row[x] += wn * row[x];
            }
        }
    }
    free(t_idx);
    free(t_w);
    free(t_sum);
    free(t_cnt);
}

void fc_k_resize_v_f32_avx512(const float *src, size_t width, size_t src_len, float *dst,
                              size_t dst_len, int kind)
{
    fc_k_resize_v_f32_range_avx512(src, width, src_len, dst, dst_len, kind, 0u, dst_len);
}

void fc_k_nearest_px4_row_avx512(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                 size_t dst_w)
{
    if (src_row == NULL || col_map == NULL || dst_row == NULL) {
        return;
    }
    size_t d = 0u;
    for (; d + 16u <= dst_w; d += 16u) {
        int32_t idx[16];
        size_t j = 0;
        for (j = 0u; j < 16u; j++) {
            idx[j] = (int32_t)col_map[d + j];
        }
        __m512i iv = _mm512_loadu_si512(idx);
        __mmask16 all = (__mmask16)0xFFFFu;
        __m512i v = _mm512_mask_i32gather_epi32(_mm512_setzero_si512(), all, iv,
                                                (const int32_t *)src_row, 4);
        _mm512_storeu_si512(dst_row + d * 4u, v);
    }
    for (; d < dst_w; d++) {
        /* One validated 4-byte pixel (col_map entries must be valid). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row + d * 4u, src_row + (size_t)col_map[d] * 4u, 4u);
    }
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#else
void fc_k_resize_h_f32_avx512(const float *src, float *dst, size_t src_len, size_t dst_len,
                              int kind)
{
    fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
}
void fc_k_resize_v_f32_range_avx512(const float *src, size_t width, size_t src_len, float *dst,
                                    size_t dst_len, int kind, size_t dst_begin, size_t dst_end)
{
    fc_k_resize_v_f32_range_scalar(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
}
void fc_k_resize_v_f32_avx512(const float *src, size_t width, size_t src_len, float *dst,
                              size_t dst_len, int kind)
{
    fc_k_resize_v_f32_scalar(src, width, src_len, dst, dst_len, kind);
}
void fc_k_nearest_px4_row_avx512(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                 size_t dst_w)
{
    fc_k_nearest_px4_row_scalar(src_row, col_map, dst_row, dst_w);
}
#endif /* __AVX512F__ */
#endif /* x86 */
