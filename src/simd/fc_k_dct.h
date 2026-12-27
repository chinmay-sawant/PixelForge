#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* 8x8 float DCT kernels for baseline JPEG.
 *
 * Scaling matches the original scalar codec (T.81): with
 * ct[u][x] = cos((2x+1)*u*pi/16) and C(0)=1/sqrt(2), C(i>0)=1,
 *   FDCT: F[v][u] = 0.25*C(u)*C(v) *
 *           sum_y sum_x in[y][x]*ct[u][x]*ct[v][y]
 *   IDCT: out[y][x] = 0.25 * sum_v sum_u C(u)*C(v)*F[v][u]*ct[u][x]*ct[v][y]
 * fc_k_fdct8x8 takes level-shifted samples (sample-128) as float[64]
 * row-major and writes FDCT coefficients to float[64] (natural order);
 * the caller then quantizes. fc_k_idct8x8 takes dequantized coefficients
 * (natural order) and writes level-shifted samples (no +128, no clamp);
 * the caller adds 128 and clamps/rounds.
 *
 * src and dst may alias: every implementation completes its row pass
 * through a private temporary before writing dst.
 *
 * No FMA anywhere: fc_cpu_features has no FMA flag and the AVX2 path
 * must not speculate. All vector kernels use separate mul+add, so
 * results cannot depend on whether the host CPU has FMA.
 *
 * Backend functions are suffixed _scalar/_sse2/_avx2/_avx512/_neon.
 * Every backend entry point exists on every target (non-native ones
 * fall back to scalar) so callers can link unconditionally; only call
 * a native backend when fc_simd_backend_is_supported() says so.
 * fc_k_* dispatches on fc_simd_current_backend() with fallback:
 * AVX-512 -> AVX2 -> SSE2 (SSSE3 has no kernel and maps to SSE2)
 * -> NEON -> scalar. */

void fc_k_fdct8x8(const float *src64, float *dst64);
void fc_k_idct8x8(const float *src64, float *dst64);

void fc_k_fdct8x8_scalar(const float *src64, float *dst64);
void fc_k_idct8x8_scalar(const float *src64, float *dst64);
void fc_k_fdct8x8_sse2(const float *src64, float *dst64);
void fc_k_idct8x8_sse2(const float *src64, float *dst64);
void fc_k_fdct8x8_avx2(const float *src64, float *dst64);
void fc_k_idct8x8_avx2(const float *src64, float *dst64);
void fc_k_fdct8x8_avx512(const float *src64, float *dst64);
void fc_k_idct8x8_avx512(const float *src64, float *dst64);
void fc_k_fdct8x8_neon(const float *src64, float *dst64);
void fc_k_idct8x8_neon(const float *src64, float *dst64);

#ifdef __cplusplus
}
#endif
