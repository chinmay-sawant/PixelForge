#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Row kernels for brightness/contrast and saturation. All kernels operate
 * in place on one packed row; count is in pixels. A NULL row or a zero
 * count is a no-op. Alpha bytes in the rgba32 kernels are never touched.
 *
 * Brightness/contrast semantics match fc_image_adjust_brightness_contrast
 * in src/filter/fc_filter.c:
 *   out = clamp_round(((v / 255 - 0.5) * contrast + 0.5) * 255 + brightness)
 * brightness is an int (the filter validates [-255, 255]); contrast is a
 * float multiplier (the filter validates >= 0 and finite). The scalar
 * kernels evaluate that formula in float; the SIMD kernels evaluate the
 * same float operations lane-wise (fixed point was considered but float
 * keeps them within tolerance of the scalar reference without overflow
 * corner cases for large contrasts). Tolerance vs the scalar reference is
 * 0 in practice (identical IEEE operations) and at most 1 per channel.
 *
 * Saturation semantics (NEW, differs from the HSV-based
 * fc_image_adjust_saturation): with BT.601 float luma
 *   luma = 0.299f * r + 0.587f * g + 0.114f * b
 * each colour channel becomes
 *   out = clamp_round(luma + saturation * (c - luma))
 * saturation == 0 gives r == g == b == round(luma); saturation == 1 is the
 * identity and is short-circuited so it is bitwise exact in every backend.
 * saturation is a float (the filter validates >= 0).
 *
 * Backend functions are suffixed per backend; the unsuffixed fc_k_*
 * functions in fc_k_adjust_dispatch.c select through
 * fc_simd_current_backend() with fallback to lower backends when the
 * selected one is not supported. On architectures without the matching
 * instruction set the _sse2/_avx2/_avx512 backends delegate to the scalar
 * implementation; _neon is an empty translation unit off AArch64 and is
 * only referenced under the corresponding guard in the dispatch file.
 */

void fc_k_brightness_contrast_rgb24(uint8_t *row, size_t count, int brightness, float contrast);
void fc_k_brightness_contrast_rgba32(uint8_t *row, size_t count, int brightness,
                                     float contrast); /* alpha untouched */
void fc_k_brightness_contrast_gray8(uint8_t *row, size_t count, int brightness, float contrast);
void fc_k_saturation_rgb24(uint8_t *row, size_t count, float saturation);
void fc_k_saturation_rgba32(uint8_t *row, size_t count, float saturation);

/* Backend implementations (internal; use the fc_k_* dispatchers above). */
void fc_k_brightness_contrast_rgb24_scalar(uint8_t *row, size_t count, int brightness,
                                           float contrast);
void fc_k_brightness_contrast_rgba32_scalar(uint8_t *row, size_t count, int brightness,
                                            float contrast);
void fc_k_brightness_contrast_gray8_scalar(uint8_t *row, size_t count, int brightness,
                                           float contrast);
void fc_k_saturation_rgb24_scalar(uint8_t *row, size_t count, float saturation);
void fc_k_saturation_rgba32_scalar(uint8_t *row, size_t count, float saturation);

void fc_k_brightness_contrast_rgb24_sse2(uint8_t *row, size_t count, int brightness,
                                         float contrast);
void fc_k_brightness_contrast_rgba32_sse2(uint8_t *row, size_t count, int brightness,
                                          float contrast);
void fc_k_brightness_contrast_gray8_sse2(uint8_t *row, size_t count, int brightness,
                                         float contrast);
void fc_k_saturation_rgb24_sse2(uint8_t *row, size_t count, float saturation);
void fc_k_saturation_rgba32_sse2(uint8_t *row, size_t count, float saturation);

void fc_k_brightness_contrast_rgb24_avx2(uint8_t *row, size_t count, int brightness,
                                         float contrast);
void fc_k_brightness_contrast_rgba32_avx2(uint8_t *row, size_t count, int brightness,
                                          float contrast);
void fc_k_brightness_contrast_gray8_avx2(uint8_t *row, size_t count, int brightness,
                                         float contrast);
void fc_k_saturation_rgb24_avx2(uint8_t *row, size_t count, float saturation);
void fc_k_saturation_rgba32_avx2(uint8_t *row, size_t count, float saturation);

void fc_k_brightness_contrast_rgb24_avx512(uint8_t *row, size_t count, int brightness,
                                           float contrast);
void fc_k_brightness_contrast_rgba32_avx512(uint8_t *row, size_t count, int brightness,
                                            float contrast);
void fc_k_brightness_contrast_gray8_avx512(uint8_t *row, size_t count, int brightness,
                                           float contrast);
void fc_k_saturation_rgb24_avx512(uint8_t *row, size_t count, float saturation);
void fc_k_saturation_rgba32_avx512(uint8_t *row, size_t count, float saturation);

void fc_k_brightness_contrast_rgb24_neon(uint8_t *row, size_t count, int brightness,
                                         float contrast);
void fc_k_brightness_contrast_rgba32_neon(uint8_t *row, size_t count, int brightness,
                                          float contrast);
void fc_k_brightness_contrast_gray8_neon(uint8_t *row, size_t count, int brightness,
                                         float contrast);
void fc_k_saturation_rgb24_neon(uint8_t *row, size_t count, float saturation);
void fc_k_saturation_rgba32_neon(uint8_t *row, size_t count, float saturation);

#ifdef __cplusplus
}
#endif
