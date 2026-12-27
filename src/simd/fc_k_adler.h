#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Adler-32 kernel (modulus 65521), zlib semantics.
 *
 * Convention -- mirrors fc_adler32() in src/codec/fc_deflate.c exactly:
 * that single-shot function starts from a = 1, b = 0, accumulates
 * a += byte / b += a per byte (reducing modulo 65521 at least every
 * 5552 bytes) and returns (b << 16) | a, so the empty string maps
 * to 1. This kernel takes the previous finished value apart:
 *
 *     a = (adler & 0xFFFFu) % 65521u;  b = (adler >> 16) % 65521u;
 *     ... accumulate ...
 *     return (b << 16) | a;
 *
 * The initial value is therefore 1 (not 0). Consequences, all
 * verified by tests/test_simd_crc.c:
 *
 *     fc_k_adler32(data, len, 1) == fc_adler32(data, len)
 *     fc_k_adler32(b, len2, fc_k_adler32(a, len1, 1)) == fc_adler32(a++b)
 *     fc_k_adler32(data, 0, adler) == adler   (empty chunk is identity)
 *     fc_k_adler32(data, 0, 1) == 1 == fc_adler32(data, 0)
 *
 * Reducing the a/b fields modulo 65521 on entry is a no-op for any
 * value produced by this kernel or by fc_adler32() (both fields are
 * < 65521); it only defines behaviour for out-of-range inputs.
 *
 * NULL input mirrors fc_adler32(): fc_adler32(NULL, len > 0) == 0 and
 * a zero-length call returns the initial value before the NULL check
 * (so fc_k_adler32(NULL, 0, 1) == fc_adler32(NULL, 0) == 1). A NULL
 * pointer with len > 0 returns 0.
 *
 * Backend functions are suffixed _scalar/_sse2/_avx2/_avx512/_neon and
 * exist on every target (non-native ones fall back to scalar) so
 * callers can link unconditionally; only call a native backend when
 * fc_simd_backend_is_supported() says so. The _sse2, _avx512 and
 * _neon entry points are intentionally scalar-identical: they call
 * fc_k_adler32_scalar() and claim no speedup (see their .c files).
 * Only _avx2 contains a genuine vector kernel (32-byte blocks,
 * _mm256_maddubs_epi16/_mm256_madd_epi16 weighted sums, deferred
 * modulo once per 1024-byte superblock). fc_k_adler32 dispatches on
 * fc_simd_current_backend() with fallback: AVX-512 -> AVX2 -> SSE2
 * (SSSE3 maps to the _sse2 kernel) -> NEON -> scalar. */
uint32_t fc_k_adler32(const uint8_t *data, size_t len, uint32_t adler);

uint32_t fc_k_adler32_scalar(const uint8_t *data, size_t len, uint32_t adler);
uint32_t fc_k_adler32_sse2(const uint8_t *data, size_t len, uint32_t adler);
uint32_t fc_k_adler32_avx2(const uint8_t *data, size_t len, uint32_t adler);
uint32_t fc_k_adler32_avx512(const uint8_t *data, size_t len, uint32_t adler);
uint32_t fc_k_adler32_neon(const uint8_t *data, size_t len, uint32_t adler);

#ifdef __cplusplus
}
#endif
