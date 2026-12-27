#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320) kernel.
 *
 * Convention -- mirrors fc_crc32() in src/codec/fc_deflate.c exactly:
 * that single-shot function starts from the internal register
 * 0xFFFFFFFF, runs the byte-at-a-time table update, and returns the
 * register XOR 0xFFFFFFFF (so the empty string maps to 0). This
 * kernel applies the same pre/post conditioning on every call:
 *
 *     internal = crc ^ 0xFFFFFFFFu;   // start (crc is the caller's state)
 *     ... process bytes into internal ...
 *     return internal ^ 0xFFFFFFFFu;
 *
 * The crc argument is therefore the already-conditioned (finalised,
 * externally visible) running value, exactly like zlib's crc32().
 * Consequences, all verified by tests/test_simd_crc.c:
 *
 *     fc_k_crc32(data, len, 0) == fc_crc32(data, len)
 *     fc_k_crc32(b, len2, fc_k_crc32(a, len1, 0)) == fc_crc32(a++b)
 *     fc_k_crc32(data, 0, crc) == crc          (empty chunk is identity)
 *     fc_k_crc32(data, 0, 0) == 0 == fc_crc32(data, 0)
 *
 * NULL input mirrors fc_crc32(): fc_crc32(NULL, len > 0) == 0, while a
 * zero-length call returns the passed state before the NULL check
 * (so fc_k_crc32(NULL, 0, 0) == fc_crc32(NULL, 0) == 0). A NULL
 * pointer with len > 0 returns 0. No carryless-multiply instruction
 * is used anywhere: fc_cpu_features_t has no PCLMULQDQ bit, so every
 * backend is table based (slicing-by-8/16).
 *
 * Backend functions are suffixed _scalar/_sse2/_avx2/_avx512/_neon and
 * exist on every target (non-native ones fall back to scalar) so
 * callers can link unconditionally; only call a native backend when
 * fc_simd_backend_is_supported() says so. The _sse2 entry point uses
 * its SSSE3 PSHUFB path only when SSSE3 was detected at runtime and
 * otherwise runs the scalar slicing-by-8 body. fc_k_crc32 dispatches
 * on fc_simd_current_backend() with fallback:
 * AVX-512 -> AVX2 -> SSE2 (SSSE3 maps to the _sse2 kernel, which
 * runtime-checks SSSE3) -> NEON -> scalar. */
uint32_t fc_k_crc32(const uint8_t *data, size_t len, uint32_t crc);

uint32_t fc_k_crc32_scalar(const uint8_t *data, size_t len, uint32_t crc);
uint32_t fc_k_crc32_sse2(const uint8_t *data, size_t len, uint32_t crc);
uint32_t fc_k_crc32_avx2(const uint8_t *data, size_t len, uint32_t crc);
uint32_t fc_k_crc32_avx512(const uint8_t *data, size_t len, uint32_t crc);
uint32_t fc_k_crc32_neon(const uint8_t *data, size_t len, uint32_t crc);

#ifdef __cplusplus
}
#endif
