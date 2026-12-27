#pragma once

/* Resize kernels on float planes / rows.
 *
 * kind values: 0 = bilinear, 1 = bicubic, 2 = lanczos. These are
 * fc_resize_filter_t values 1..3 minus one (nearest is handled by the
 * fc_k_nearest_* kernels, not here).
 *
 * Weight math matches the former scalar fc_resize.c exactly:
 *   scale   = src_len / dst_len
 *   support = max(scale, 1)
 *   radius  = base_radius(kind) * support      (1 / 2 / 3)
 *   center  = (dst + 0.5) * scale - 0.5
 *   taps    = s in [ceil(center-radius), floor(center+radius)]
 *   w(s)    = kernel((s - center) / support), zero weights skipped
 *   result  = sum(w(s) * src[clamp(s)]) / sum(w(s))
 * with a nearest-neighbour fallback when the weight sum is ~0.
 * Out-of-range taps clamp to the edge pixel (edge replication); SIMD
 * backends accumulate clamped duplicate taps separately instead of
 * merging them first, which is the same result up to float rounding.
 *
 * Backend functions carry a suffix matching fc_simd_backend_t; the
 * unsuffixed fc_k_* functions dispatch via fc_simd_current_backend()
 * with feature fallback (see fc_k_resize_dispatch.c). Every backend
 * must agree with the scalar backend to within +-1 in byte terms
 * (nearest is bitwise).
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#define FC_K_RESIZE_BILINEAR 0
#define FC_K_RESIZE_BICUBIC 1
#define FC_K_RESIZE_LANCZOS 2

/* Horizontal resample of one float row. */
void fc_k_resize_h_f32(const float *src, float *dst, size_t src_len, size_t dst_len, int kind);
void fc_k_resize_h_f32_scalar(const float *src, float *dst, size_t src_len, size_t dst_len,
                              int kind);
void fc_k_resize_h_f32_sse2(const float *src, float *dst, size_t src_len, size_t dst_len, int kind);
void fc_k_resize_h_f32_avx2(const float *src, float *dst, size_t src_len, size_t dst_len, int kind);
void fc_k_resize_h_f32_avx512(const float *src, float *dst, size_t src_len, size_t dst_len,
                              int kind);
void fc_k_resize_h_f32_neon(const float *src, float *dst, size_t src_len, size_t dst_len, int kind);

/* Vertical resample of a float plane (row-major, width columns).
 * The _range form resamples only dst rows [dst_begin, dst_end) of the
 * dst plane; it exists so callers can parallelise over dst rows.
 * dst_begin/dst_end are clamped to dst_len. */
void fc_k_resize_v_f32(const float *src, size_t width, size_t src_len, float *dst, size_t dst_len,
                       int kind);
void fc_k_resize_v_f32_range(const float *src, size_t width, size_t src_len, float *dst,
                             size_t dst_len, int kind, size_t dst_begin, size_t dst_end);
void fc_k_resize_v_f32_range_scalar(const float *src, size_t width, size_t src_len, float *dst,
                                    size_t dst_len, int kind, size_t dst_begin, size_t dst_end);
void fc_k_resize_v_f32_range_sse2(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end);
void fc_k_resize_v_f32_range_avx2(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end);
void fc_k_resize_v_f32_range_avx512(const float *src, size_t width, size_t src_len, float *dst,
                                    size_t dst_len, int kind, size_t dst_begin, size_t dst_end);
void fc_k_resize_v_f32_range_neon(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end);
void fc_k_resize_v_f32_scalar(const float *src, size_t width, size_t src_len, float *dst,
                              size_t dst_len, int kind);
void fc_k_resize_v_f32_sse2(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind);
void fc_k_resize_v_f32_avx2(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind);
void fc_k_resize_v_f32_avx512(const float *src, size_t width, size_t src_len, float *dst,
                              size_t dst_len, int kind);
void fc_k_resize_v_f32_neon(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind);

/* Nearest-neighbour gather of 4-byte pixels: dst pixel i is copied
 * from src pixel col_map[i]. col_map entries must be valid.
 * The generic form copies `channels` bytes per pixel (1..4 used). */
void fc_k_nearest_px4_row(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                          size_t dst_w);
void fc_k_nearest_px4_row_scalar(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                 size_t dst_w);
void fc_k_nearest_px4_row_sse2(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w);
void fc_k_nearest_px4_row_avx2(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w);
void fc_k_nearest_px4_row_avx512(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                 size_t dst_w);
void fc_k_nearest_px4_row_neon(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w);

void fc_k_nearest_px_row(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                         size_t dst_w, size_t channels);
void fc_k_nearest_px_row_scalar(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                                size_t dst_w, size_t channels);

/* ---- shared scalar weight math (the reference behaviour) ---- */

#define FC_K_RESIZE_PI 3.14159265358979323846

static inline double fc_k_resize_base_radius(int kind)
{
    if (kind == FC_K_RESIZE_BICUBIC) {
        return 2.0;
    }
    if (kind == FC_K_RESIZE_LANCZOS) {
        return 3.0;
    }
    return 1.0; /* bilinear and any unknown kind */
}

static inline double fc_k_resize_kernel_eval(int kind, double x)
{
    double ax = x < 0.0 ? -x : x;
    if (kind == FC_K_RESIZE_BICUBIC) {
        const double a = -0.5;
        if (ax < 1.0) {
            return ((a + 2.0) * ax - (a + 3.0)) * ax * ax + 1.0;
        }
        if (ax < 2.0) {
            return a * (((ax - 5.0) * ax + 8.0) * ax - 4.0);
        }
        return 0.0;
    }
    if (kind == FC_K_RESIZE_LANCZOS) {
        if (ax >= 3.0) {
            return 0.0;
        }
        if (x == 0.0) {
            return 1.0;
        }
        /* sinc is exactly zero at nonzero integers; return the exact
           value so same-size resampling is an exact identity. */
        if (x == (double)(int64_t)x) {
            return 0.0;
        }
        {
            double pix = FC_K_RESIZE_PI * x;
            double sinc_x = sin(pix) / pix;
            double pix3 = pix / 3.0;
            double sinc_3 = sin(pix3) / pix3;
            return sinc_x * sinc_3;
        }
    }
    /* bilinear */
    if (ax >= 1.0) {
        return 0.0;
    }
    return 1.0 - ax;
}

static inline size_t fc_k_resize_clamp_index(int64_t index, size_t src_len)
{
    if (index <= 0) {
        return 0u;
    }
    if ((uint64_t)index >= (uint64_t)src_len) {
        return src_len - 1u;
    }
    return (size_t)index;
}

typedef struct {
    double scale;
    double support;
    double radius;
} fc_k_tap_params_t;

static inline fc_k_tap_params_t fc_k_resize_tap_params(size_t src_len, size_t dst_len, int kind)
{
    fc_k_tap_params_t params;
    params.scale = (double)src_len / (double)dst_len;
    params.support = params.scale > 1.0 ? params.scale : 1.0;
    params.radius = fc_k_resize_base_radius(kind) * params.support;
    return params;
}

static inline double fc_k_resize_center(size_t dst_index, double scale)
{
    return ((double)dst_index + 0.5) * scale - 0.5;
}

static inline size_t fc_k_resize_nearest_index(size_t dst_index, size_t src_len, size_t dst_len)
{
    double scale = (double)src_len / (double)dst_len;
    double center = fc_k_resize_center(dst_index, scale);
    int64_t nearest = (int64_t)floor(center + 0.5);
    return fc_k_resize_clamp_index(nearest, src_len);
}

/* First/last raw tap index for one dst position (inclusive). */
static inline void fc_k_resize_tap_range(double center, double radius, int64_t *first,
                                         int64_t *last)
{
    *first = (int64_t)ceil(center - radius);
    *last = (int64_t)floor(center + radius);
}

/* Scalar reference dot product for one horizontal dst pixel:
 * two passes (weight sum, then normalised accumulation) in double,
 * exactly like the former fc_resize.c axis weights. */
static inline float fc_k_resize_h_dot_scalar(const float *src, size_t src_len, size_t dst_len,
                                             size_t dst_index, int kind)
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
    if (sum_abs < 1e-12) {
        return src[fc_k_resize_nearest_index(dst_index, src_len, dst_len)];
    }
    double acc = 0.0;
    for (s = first; s <= last; s++) {
        double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
        if (w != 0.0) {
            acc += (w / sum) * (double)src[fc_k_resize_clamp_index(s, src_len)];
        }
    }
    return (float)acc;
}

/* Bilinear lerp parameters for the support==1 (upscale) case:
 * dst pixel is (1-frac)*src[idx0] + frac*src[idx1], with duplicate
 * clamped indices merged (frac forced to 0) at the edges. */
static inline void fc_k_resize_bilinear_lerp(size_t dst_index, size_t src_len, size_t dst_len,
                                             size_t *idx0, size_t *idx1, float *frac)
{
    double scale = (double)src_len / (double)dst_len;
    double center = fc_k_resize_center(dst_index, scale);
    int64_t base = (int64_t)floor(center);
    double f = center - (double)base;
    size_t a = fc_k_resize_clamp_index(base, src_len);
    size_t b = fc_k_resize_clamp_index(base + 1, src_len);
    if (a == b) {
        f = 0.0;
    }
    *idx0 = a;
    *idx1 = b;
    *frac = (float)f;
}
