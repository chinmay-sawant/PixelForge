#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Plane kernels for box blur, gaussian blur and Sobel edge detection.
 *
 * All planes are tightly packed row-major: a uint8 plane is width*height
 * bytes (one row is width bytes), a float plane is width*height floats.
 * src and dst must not overlap (the integration code always uses
 * distinct planes). A zero width/height, a NULL plane, or (for the
 * 1-D kernels) a NULL scratch that the kernel needs is a no-op; the
 * direct kernels below tolerate a NULL scratch by computing tap sums
 * directly instead of via prefix sums.
 *
 * Box blur is separable integer arithmetic with edge replication and
 * per-pass rounding ((sum + count/2) / count, count = 2*radius+1),
 * exactly matching the pre-SIMD fc_filter.c implementation, so results
 * are bitwise identical in every backend for every radius.
 *   fc_k_box_h_plane: one row; scratch holds width+1 prefix sums.
 *   fc_k_box_v_plane: whole plane; scratch holds width sliding column
 *                     sums for the current output row window.
 *
 * Gaussian blur is separable float arithmetic with edge replication.
 * weights has kernel_len entries (odd in practice, centre at
 * kernel_len/2) and is assumed normalised by the caller. Backends use
 * mul+add (no FMA) except NEON, which may use vfmaq; results may differ
 * from a double reference by a few float ulps.
 *   fc_k_gauss_h_plane: one row.
 *   fc_k_gauss_v_plane: whole plane; scratch_row (width floats) is a
 *                       per-row output buffer and may be NULL.
 *
 * Sobel magnitude on a gray plane:
 *   gx = -tl - 2*ml - bl + tr + 2*mr + br
 *   gy = -tl - 2*tc - tr + bl + 2*bc + br
 * with neighbours clamped to the plane edges (same definitions as the
 * pre-SIMD code). gx/gy are computed exactly in integer math (SIMD
 * backends in int16 lanes); the magnitude sqrt(gx*gx + gy*gy) is taken
 * in a scalar loop and clamped/rounded to [0,255], matching the
 * previous double-precision result (within +-1 for the float sqrtf
 * path some backends document; the shipped backends use the same
 * scalar double sqrt so the result is bitwise identical).
 *
 * Backend functions are suffixed _scalar/_sse2/_avx2/_avx512/_neon.
 * The unsuffixed fc_k_* functions in fc_k_filter_dispatch.c select
 * through fc_simd_current_backend() with fallback to lower backends
 * when the selected one is not supported, so an unsupported ISA is
 * never executed (e.g. AVX-512 code on this host falls back to AVX2).
 * The _sse2 backend uses SSE2 instructions only (no pshufb/SSSE3).
 * On a target without the matching ISA the _sse2/_avx2/_avx512
 * backends delegate to the scalar implementation so the symbols
 * always link; _neon is an empty translation unit off AArch64 and is
 * only referenced under the corresponding guard in the dispatch file.
 */

/* Integer box blur on a single-channel plane. Edge replication. Exact. */
void fc_k_box_h_plane(const uint8_t *src, uint8_t *dst, size_t width,
                      uint32_t radius, uint32_t *scratch /* width+1 prefix sums */);
void fc_k_box_v_plane(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                      uint32_t radius, uint32_t *scratch /* width column sums */);
/* Gaussian blur on float planes, separable, weights given (length
 * 2*radius+1, normalized): */
void fc_k_gauss_h_plane(const float *src, float *dst, size_t width,
                        const float *weights, size_t kernel_len);
void fc_k_gauss_v_plane(const float *src, float *dst, size_t width, size_t height,
                        const float *weights, size_t kernel_len,
                        float *scratch_row /* width */);
/* Sobel magnitude on a gray plane, int math, sqrt in scalar tail loop of kernel: */
void fc_k_sobel_plane(const uint8_t *gray, uint8_t *dst, size_t width, size_t height);

/* Backend implementations (internal; use the fc_k_* dispatchers above). */
void fc_k_box_h_plane_scalar(const uint8_t *src, uint8_t *dst, size_t width,
                             uint32_t radius, uint32_t *scratch);
void fc_k_box_v_plane_scalar(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                             uint32_t radius, uint32_t *scratch);
void fc_k_gauss_h_plane_scalar(const float *src, float *dst, size_t width,
                               const float *weights, size_t kernel_len);
void fc_k_gauss_v_plane_scalar(const float *src, float *dst, size_t width, size_t height,
                               const float *weights, size_t kernel_len, float *scratch_row);
void fc_k_sobel_plane_scalar(const uint8_t *gray, uint8_t *dst, size_t width, size_t height);

void fc_k_box_h_plane_sse2(const uint8_t *src, uint8_t *dst, size_t width,
                           uint32_t radius, uint32_t *scratch);
void fc_k_box_v_plane_sse2(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                           uint32_t radius, uint32_t *scratch);
void fc_k_gauss_h_plane_sse2(const float *src, float *dst, size_t width,
                             const float *weights, size_t kernel_len);
void fc_k_gauss_v_plane_sse2(const float *src, float *dst, size_t width, size_t height,
                             const float *weights, size_t kernel_len, float *scratch_row);
void fc_k_sobel_plane_sse2(const uint8_t *gray, uint8_t *dst, size_t width, size_t height);

void fc_k_box_h_plane_avx2(const uint8_t *src, uint8_t *dst, size_t width,
                           uint32_t radius, uint32_t *scratch);
void fc_k_box_v_plane_avx2(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                           uint32_t radius, uint32_t *scratch);
void fc_k_gauss_h_plane_avx2(const float *src, float *dst, size_t width,
                             const float *weights, size_t kernel_len);
void fc_k_gauss_v_plane_avx2(const float *src, float *dst, size_t width, size_t height,
                             const float *weights, size_t kernel_len, float *scratch_row);
void fc_k_sobel_plane_avx2(const uint8_t *gray, uint8_t *dst, size_t width, size_t height);

void fc_k_box_h_plane_avx512(const uint8_t *src, uint8_t *dst, size_t width,
                             uint32_t radius, uint32_t *scratch);
void fc_k_box_v_plane_avx512(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                             uint32_t radius, uint32_t *scratch);
void fc_k_gauss_h_plane_avx512(const float *src, float *dst, size_t width,
                               const float *weights, size_t kernel_len);
void fc_k_gauss_v_plane_avx512(const float *src, float *dst, size_t width, size_t height,
                               const float *weights, size_t kernel_len, float *scratch_row);
void fc_k_sobel_plane_avx512(const uint8_t *gray, uint8_t *dst, size_t width, size_t height);

void fc_k_box_h_plane_neon(const uint8_t *src, uint8_t *dst, size_t width,
                           uint32_t radius, uint32_t *scratch);
void fc_k_box_v_plane_neon(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                           uint32_t radius, uint32_t *scratch);
void fc_k_gauss_h_plane_neon(const float *src, float *dst, size_t width,
                             const float *weights, size_t kernel_len);
void fc_k_gauss_v_plane_neon(const float *src, float *dst, size_t width, size_t height,
                             const float *weights, size_t kernel_len, float *scratch_row);
void fc_k_sobel_plane_neon(const uint8_t *gray, uint8_t *dst, size_t width, size_t height);

#ifdef __cplusplus
}
#endif
