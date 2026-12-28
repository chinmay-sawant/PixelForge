#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Pixel-format conversion and fill kernels for one packed row.
 *
 * Buffers are pre-validated by the caller: src and dst point to at least
 * count * (bytes per pixel) writable/readable bytes respectively (dst for
 * fc_k_fill_pixels), src and dst do not overlap, and count is a pixel
 * count, not a byte count. Kernel entry points therefore do no NULL or
 * bounds checks beyond a zero-count early-out in the dispatchers; passing
 * NULL with a nonzero count is undefined behaviour.
 *
 * Conversions expand the source pixel exactly like fc_image_get_pixel
 * (gray formats replicate the gray byte, formats without alpha get
 * alpha 255) and store it like fc_image_set_pixel, with one exception:
 * the *_to_gray kernels and gray targets in fc_image_convert use integer
 * BT.601 luma, (299*r + 587*g + 114*b + 500) / 1000, matching
 * src/image/fc_image.c. For the luma kernels bgr_order selects the byte
 * order of the colour channels: 0 means byte 0 is r and byte 2 is b
 * (RGB/RGBA), nonzero means byte 0 is b and byte 2 is r (BGR/BGRA). The
 * alpha byte of 4-byte sources is ignored by the luma kernels.
 *
 * Every backend must match the scalar implementation bitwise; the scalar
 * versions below are the reference. Remainder pixels after the vector
 * block are handled by a scalar tail in every backend.
 *
 * Backend functions are suffixed per backend; the unsuffixed fc_k_*
 * functions in fc_k_convert_dispatch.c select through
 * fc_simd_current_backend() with fallback to lower backends when the
 * selected one is not supported (a forced AVX2/AVX-512 backend on a CPU
 * without the feature falls back down the chain and is never called).
 * On architectures without the matching instruction set the
 * _sse2/_avx2/_avx512 backends delegate to the scalar implementation;
 * the _neon backend is real NEON on AArch64 and likewise delegates to
 * scalar elsewhere, so the symbols always exist.
 */

/* 4 -> 3 bytes/pixel, alpha dropped. */
void fc_k_rgba_to_rgb(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgra_to_rgb(const uint8_t *src, uint8_t *dst, size_t count);
/* 3 -> 4 bytes/pixel, alpha 255 inserted. */
void fc_k_rgb_to_rgba(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgr_to_rgba(const uint8_t *src, uint8_t *dst, size_t count);
/* Channel swaps. */
void fc_k_rgb_to_bgr(const uint8_t *src, uint8_t *dst, size_t count);   /* also BGR->RGB */
void fc_k_rgba_to_bgra(const uint8_t *src, uint8_t *dst, size_t count); /* also BGRA->RGBA */
/* Gray expansion. */
void fc_k_gray_to_rgb(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgba(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_bgra(const uint8_t *src, uint8_t *dst, size_t count); /* same bytes as _rgba */
/* Luma targets. */
void fc_k_rgb3_to_gray(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_gray(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
/* Gray-alpha pair. */
void fc_k_grayalpha_to_gray(const uint8_t *src, uint8_t *dst,
                            size_t count); /* byte 0 of each pixel */
void fc_k_gray_to_grayalpha(const uint8_t *src, uint8_t *dst, size_t count); /* alpha 255 */
/* Alpha-preserving gray-alpha pairs. The luma kernel writes
 * (BT.601 luma, source alpha) per pixel; bgr_order selects the colour
 * byte order exactly as in fc_k_rgba4_to_gray. The expansion kernel
 * writes (gray, gray, gray, alpha) per pixel, reading both bytes of
 * the gray-alpha source; its bytes serve RGBA and BGRA targets alike
 * because r = g = b. */
void fc_k_rgba4_to_grayalpha(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_grayalpha_to_rgba(const uint8_t *src, uint8_t *dst, size_t count);
/* Broadcast pixel[0..channels-1] to every pixel; channels must be 1..4. */
void fc_k_fill_pixels(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);

/* Backend implementations (internal; use the fc_k_* dispatchers above). */
void fc_k_rgba_to_rgb_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_rgb_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_bgra_to_rgb_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgra_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgra_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgra_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgra_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_rgb_to_bgr_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_bgr_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_bgr_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_bgr_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgb_to_bgr_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_bgr_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgr_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgr_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgr_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_bgr_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_rgba_to_bgra_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_bgra_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_bgra_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_bgra_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_rgba_to_bgra_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_gray_to_rgb_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_gray_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_gray_to_bgra_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_bgra_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_bgra_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_bgra_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_bgra_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_rgb3_to_gray_scalar(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgb3_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgb3_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgb3_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgb3_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);

void fc_k_rgba4_to_gray_scalar(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);

void fc_k_grayalpha_to_gray_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_gray_to_grayalpha_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_grayalpha_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_grayalpha_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_grayalpha_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_gray_to_grayalpha_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_rgba4_to_grayalpha_scalar(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_grayalpha_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_grayalpha_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_grayalpha_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
void fc_k_rgba4_to_grayalpha_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);

void fc_k_grayalpha_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count);
void fc_k_grayalpha_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count);

void fc_k_fill_pixels_scalar(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);
void fc_k_fill_pixels_sse2(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);
void fc_k_fill_pixels_avx2(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);
void fc_k_fill_pixels_avx512(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);
void fc_k_fill_pixels_neon(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);

#ifdef __cplusplus
}
#endif
