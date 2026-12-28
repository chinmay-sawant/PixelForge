#include "fc_k_resize.h"

#include <stdint.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Scalar reference backends: double accumulation, two-pass normalised
 * weights. Every SIMD backend must match these within +-1 byte unit. */

void fc_k_resize_h_f32_scalar(const float *src, float *dst, size_t src_len, size_t dst_len,
                              int kind)
{
    if (src == NULL || dst == NULL || src_len == 0u || dst_len == 0u) {
        return;
    }
    if (src_len == 1u) {
        float v = src[0];
        size_t d = 0;
        for (d = 0u; d < dst_len; d++) {
            dst[d] = v;
        }
        return;
    }
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    /* Single-evaluation tap buffer: fc_k_resize_h_dot_scalar evaluates the
     * kernel twice per tap (weight sum, then accumulation); storing each
     * tap's weight once halves the evaluations (two sin() calls per tap
     * for lanczos) with bit-identical results, because the stored weight
     * is the same double fc_k_resize_kernel_eval returned on the second
     * pass, the sum accumulates the same nonzero weights in the same
     * order, and the accumulation loop applies the same (w / sum) * src
     * operations in the same order. Taps per dst pixel are bounded by
     * 2*radius + 2; beyond the stack cap the original two-pass dot is
     * used unchanged. */
    if (2.0 * params.radius + 5.0 > 512.0) {
        size_t d = 0;
        for (d = 0u; d < dst_len; d++) {
            dst[d] = fc_k_resize_h_dot_scalar(src, src_len, dst_len, d, kind);
        }
        return;
    }
    {
        double wbuf[512];
        size_t ibuf[512];
        size_t d = 0;
        for (d = 0u; d < dst_len; d++) {
            double center = fc_k_resize_center(d, params.scale);
            int64_t first = 0;
            int64_t last = 0;
            fc_k_resize_tap_range(center, params.radius, &first, &last);
            double sum = 0.0;
            size_t cnt = 0u;
            int64_t s = 0;
            for (s = first; s <= last; s++) {
                double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                if (w != 0.0) {
                    sum += w;
                    wbuf[cnt] = w;
                    ibuf[cnt] = fc_k_resize_clamp_index(s, src_len);
                    cnt++;
                }
            }
            double sum_abs = sum < 0.0 ? -sum : sum;
            if (sum_abs < 1e-12) {
                dst[d] = src[fc_k_resize_nearest_index(d, src_len, dst_len)];
                continue;
            }
            double acc = 0.0;
            size_t t = 0;
            for (t = 0u; t < cnt; t++) {
                acc += (wbuf[t] / sum) * (double)src[ibuf[t]];
            }
            dst[d] = (float)acc;
        }
    }
}

/* One dst row in double with prebuilt merged taps (fallback path uses
 * taps==NULL and recomputes weights per pixel). */
static void fc_k_resize_v_row_scalar(const float *src, size_t width, size_t src_len, float *dst_row,
                                     size_t dst_len, size_t dst_index, int kind,
                                     const size_t *indices, const double *weights, size_t count)
{
    if (indices != NULL && weights != NULL) {
        size_t x = 0;
        for (x = 0u; x < width; x++) {
            double acc = 0.0;
            size_t t = 0;
            for (t = 0u; t < count; t++) {
                acc += weights[t] * (double)src[indices[t] * width + x];
            }
            dst_row[x] = (float)acc;
        }
        return;
    }
    (void)src_len;
    {
        fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
        double center = fc_k_resize_center(dst_index, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        double sum = 0.0;
        int64_t s = 0;
        for (s = first; s <= last; s++) {
            double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
            if (w != 0.0) {
                sum += w;
            }
        }
        double sum_abs = sum < 0.0 ? -sum : sum;
        size_t x = 0;
        for (x = 0u; x < width; x++) {
            if (sum_abs < 1e-12) {
                dst_row[x] =
                    src[fc_k_resize_nearest_index(dst_index, src_len, dst_len) * width + x];
                continue;
            }
            double acc = 0.0;
            for (s = first; s <= last; s++) {
                double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
                if (w != 0.0) {
                    acc += (w / sum) * (double)src[fc_k_resize_clamp_index(s, src_len) * width + x];
                }
            }
            dst_row[x] = (float)acc;
        }
    }
}

/* Build one dst row's merged, unnormalised taps (edge-replication merge,
 * weight sum in tap order) into caller buffers sized to bound. Returns the
 * tap count; a 0 count with sum 0.0 is the existing overflow/all-zero
 * sentinel the caller treats as the nearest-neighbour fallback. This is
 * the per-row loop the range kernel ran inline, verbatim, so both the
 * per-row path and the prebuilt-table path produce identical taps. */
static size_t fc_k_resize_v_build_row(size_t src_len, int kind, const fc_k_tap_params_t *params,
                                      size_t dst_index,
                                      size_t bound, size_t *indices, double *weights,
                                      double *sum_out)
{
    double center = fc_k_resize_center(dst_index, params->scale);
    int64_t first = 0;
    int64_t last = 0;
    fc_k_resize_tap_range(center, params->radius, &first, &last);
    size_t count = 0u;
    double sum = 0.0;
    int64_t s = 0;
    for (s = first; s <= last; s++) {
        double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params->support);
        if (w == 0.0) {
            continue;
        }
        size_t clamped = fc_k_resize_clamp_index(s, src_len);
        if (count > 0u && indices[count - 1u] == clamped) {
            weights[count - 1u] += w; /* edge replication merge */
        } else {
            if (count >= bound) {
                count = 0u; /* cannot happen by construction; safe fallback below */
                sum = 0.0;
                break;
            }
            indices[count] = clamped;
            weights[count] = w;
            count++;
        }
        sum += w;
    }
    *sum_out = sum;
    return count;
}

void fc_k_resize_v_f32_range_scalar(const float *src, size_t width, size_t src_len, float *dst,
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
    /* Prebuild per-row taps (merged edge taps, normalised) once; the
       scratch is sized to the tap range bound. Very large bounds (extreme
       downscale) fall back to recomputing weights per pixel. */
    size_t bound = 0u;
    double extended = ceil(2.0 * params.radius) + 2.0;
    size_t *indices = NULL;
    double *weights = NULL;
    /* malloc/free, not fc_mem_*: this backend may run on thread-pool
       workers via fc_parallel_for, and the fc_mem statistics counters
       are non-atomic, so concurrent fc_mem calls would race them.
       libc malloc is thread-safe and does not touch those counters. */
    if (extended <= 1048576.0) {
        bound = (size_t)extended + 2u;
        indices = (size_t *)malloc(bound * sizeof(size_t));
        if (indices != NULL) {
            weights = (double *)malloc(bound * sizeof(double));
            if (weights == NULL) {
                free(indices);
                indices = NULL;
            }
        }
    }

    /* Prebuilt per-range tap table: kernel weights depend only on the dst
     * row index, so the merged normalised taps for every row in
     * [dst_begin, dst_end) are built once here instead of once per row
     * (and once per channel, since the caller re-enters per channel with
     * the same geometry). Each row's taps are produced by the same build
     * the per-row path runs and normalised by the same divisions, so the
     * stored values are bit-identical; a 0 count keeps the existing
     * nearest-row fallback. The table is capped (rows * bound entries);
     * past the cap, or on allocation failure, the per-row path below runs
     * unchanged. libc malloc/free for the same thread-safety reason as
     * the per-row buffers above. */
    size_t rows = dst_end - dst_begin;
    size_t *t_idx = NULL;
    double *t_w = NULL;
    size_t *t_cnt = NULL;
    if (indices != NULL && weights != NULL && bound != 0u && rows != 0u &&
        bound <= ((size_t)1u << 20) && rows <= (((size_t)1u << 20) / bound)) {
        size_t total = rows * bound;
        t_idx = (size_t *)malloc(total * sizeof(size_t));
        if (t_idx != NULL) {
            t_w = (double *)malloc(total * sizeof(double));
            if (t_w != NULL) {
                t_cnt = (size_t *)malloc(rows * sizeof(size_t));
                if (t_cnt == NULL) {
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
                size_t *ridx = t_idx + r * bound;
                double *rw = t_w + r * bound;
                double sum = 0.0;
                size_t count =
                    fc_k_resize_v_build_row(src_len, kind, &params, dst_begin + r, bound, ridx,
                                            rw, &sum);
                double sum_abs = sum < 0.0 ? -sum : sum;
                if (count == 0u || sum_abs < 1e-12) {
                    t_cnt[r] = 0u;
                    continue;
                }
                size_t t = 0;
                for (t = 0u; t < count; t++) {
                    rw[t] /= sum;
                }
                t_cnt[r] = count;
            }
        }
    }

    size_t dy = 0;
    for (dy = dst_begin; dy < dst_end; dy++) {
        float *dst_row = dst + dy * width;
        if (t_idx != NULL) {
            size_t r = dy - dst_begin;
            if (t_cnt[r] == 0u) {
                /* Nearest index is clamped into src by fc_k_resize_nearest_index. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(dst_row, src + fc_k_resize_nearest_index(dy, src_len, dst_len) * width,
                       width * sizeof(float));
                continue;
            }
            fc_k_resize_v_row_scalar(src, width, src_len, dst_row, dst_len, dy, kind,
                                     t_idx + r * bound, t_w + r * bound, t_cnt[r]);
            continue;
        }
        if (indices == NULL || weights == NULL) {
            fc_k_resize_v_row_scalar(src, width, src_len, dst_row, dst_len, dy, kind, NULL, NULL,
                                     0u);
            continue;
        }
        double sum = 0.0;
        size_t count = fc_k_resize_v_build_row(src_len, kind, &params, dy, bound, indices,
                                               weights, &sum);
        double sum_abs = sum < 0.0 ? -sum : sum;
        if (count == 0u || sum_abs < 1e-12) {
            /* Nearest index is clamped into src by fc_k_resize_nearest_index. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(dst_row, src + fc_k_resize_nearest_index(dy, src_len, dst_len) * width,
                   width * sizeof(float));
            continue;
        }
        size_t t = 0;
        for (t = 0u; t < count; t++) {
            weights[t] /= sum;
        }
        fc_k_resize_v_row_scalar(src, width, src_len, dst_row, dst_len, dy, kind, indices, weights,
                                 count);
    }
    free(t_idx);
    free(t_w);
    free(t_cnt);
    free(indices);
    free(weights);
}

void fc_k_resize_v_f32_scalar(const float *src, size_t width, size_t src_len, float *dst,
                              size_t dst_len, int kind)
{
    fc_k_resize_v_f32_range_scalar(src, width, src_len, dst, dst_len, kind, 0u, dst_len);
}

void fc_k_nearest_px4_row_scalar(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                 size_t dst_w)
{
    if (src_row == NULL || col_map == NULL || dst_row == NULL) {
        return;
    }
    size_t d = 0;
    for (d = 0u; d < dst_w; d++) {
        /* One validated 4-byte pixel (col_map entries must be valid). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row + d * 4u, src_row + (size_t)col_map[d] * 4u, 4u);
    }
}

void fc_k_nearest_px_row_scalar(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                size_t dst_w, size_t channels)
{
    if (src_row == NULL || col_map == NULL || dst_row == NULL || channels == 0u) {
        return;
    }
    size_t d = 0;
    for (d = 0u; d < dst_w; d++) {
        /* channels bytes of one validated pixel (col_map valid). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row + d * channels, src_row + (size_t)col_map[d] * channels, channels);
    }
}
