#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Source-over alpha blend of one packed RGBA32 src row onto dst_row, in
 * place. count is in pixels. A NULL row or a zero count is a no-op.
 *
 * Math matches fc_alpha_blend_pixel in src/filter/fc_filter.c, evaluated
 * in float (the reference uses double; results agree to within 1 per
 * channel):
 *   fa = (fg.a / 255) * opacity    (opacity clamped to [0, 1] first)
 *   ba = bg.a / 255
 *   oa = fa + ba * (1 - fa)
 *   if oa == 0 -> (0, 0, 0, 0)
 *   else c = (fg.c * fa + bg.c * ba * (1 - fa)) / oa, a = oa * 255
 * with clamp-and-round to [0, 255] per channel. Note opacity 0 therefore
 * reproduces the dst pixel whenever bg.a > 0, and yields (0,0,0,0) where
 * bg.a == 0, exactly like fc_alpha_blend_pixel.
 *
 * The SIMD backends deinterleave to float planes, compute the same float
 * operations per lane, and interleave back. Division uses a safe divisor
 * (oa replaced by 1 where oa == 0) and the results are zero-selected where
 * oa == 0. Tolerance vs the scalar reference is 0 in practice (identical
 * IEEE operations, division included) and at most 1 per channel.
 *
 * Backend functions are suffixed per backend; the unsuffixed fc_k_*
 * function in fc_k_alpha_dispatch.c selects through
 * fc_simd_current_backend() with fallback to lower backends when the
 * selected one is not supported. On architectures without the matching
 * instruction set the _sse2/_avx2/_avx512 backends delegate to the scalar
 * implementation; _neon is an empty translation unit off AArch64 and is
 * only referenced under the corresponding guard in the dispatch file.
 */

void fc_k_alpha_blend_rgba32(uint8_t *dst_row, const uint8_t *src_row, size_t count, float opacity);

/* Backend implementations (internal; use the fc_k_alpha_blend_rgba32
 * dispatcher above). */
void fc_k_alpha_blend_rgba32_scalar(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                    float opacity);
void fc_k_alpha_blend_rgba32_sse2(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                  float opacity);
void fc_k_alpha_blend_rgba32_avx2(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                  float opacity);
void fc_k_alpha_blend_rgba32_avx512(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                    float opacity);
void fc_k_alpha_blend_rgba32_neon(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                  float opacity);

#ifdef __cplusplus
}
#endif
