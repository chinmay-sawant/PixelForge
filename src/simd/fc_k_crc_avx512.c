#include "fc_k_crc.h"
#include <stdint.h>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include <immintrin.h>
#include <string.h>
#include <threads.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX512_FN __attribute__((target("avx512f,avx512bw")))
#else
#define FC_K_AVX512_FN
#endif

/* AVX-512BW kernel: slicing-by-16 with 512-bit PSHUFB nibble
 * lookups, mirroring fc_k_crc_avx2.c lane for lane (the wave-2 host
 * has no AVX-512 silicon, so this file is compile-only there; the
 * dispatcher calls it only when AVX512F+BW were both detected).
 *
 * For a 16-byte step crc_next = XOR_i T_{15-i}[b_i], i = 0..15, with the
 * table family of fc_k_crc_scalar.c extended to 16 tables and
 * nibble-split byte lanes (byte_j(T_k[b]) = byte_j(T_k[b & 0x0F]) ^
 * byte_j(T_k[b & 0xF0])). The index vector carries the nibble in
 * byte 0 and zeroes elsewhere; nibble entry 0 is always 0, so only
 * byte 0 of each 512-bit accumulator is meaningful. 256-bit AVX2
 * halves would work equally well; the 512-bit form is used so the
 * file exercises the AVX512BW shuffle the CPU detection requires.
 *
 * No PCLMULQDQ (no such bit in fc_cpu_features_t). Tail steps of
 * 8..15 bytes reuse tables T_0..T_7 scalar-wise; < 8 bytes use
 * table 0. Pre/post conditioning matches fc_crc32() (fc_k_crc.h). */

static uint32_t fc_k_crc_tbl[16][256];
/* Each nibble table is padded to 64 bytes (the 16 entries repeated
 * in every 16-byte lane) so a 512-bit load never reads past an
 * entry; a 64-byte load from a 16-byte entry would be an overread. */
static uint8_t fc_k_crc_nib[16][4][2][64];
/* ONCE_FLAG_INIT/once_flag come from <threads.h>; include-cleaner maps them to C++ <mutex>, wrong for C. */
// NOLINTNEXTLINE(misc-include-cleaner)
static once_flag fc_k_crc_once = ONCE_FLAG_INIT;

static void fc_k_crc_build_tables(void)
{
    uint32_t n;
    int k;
    int j;
    int step;

    for (n = 0; n < 256u; n++) {
        uint32_t c = n;
        for (step = 0; step < 8; step++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        fc_k_crc_tbl[0][n] = c;
    }
    for (k = 1; k < 16; k++) {
        for (n = 0; n < 256u; n++) {
            const uint32_t prev = fc_k_crc_tbl[k - 1][n];
            fc_k_crc_tbl[k][n] = (prev >> 8) ^ fc_k_crc_tbl[0][prev & 0xFFu];
        }
    }
    for (k = 0; k < 16; k++) {
        for (j = 0; j < 4; j++) {
            for (n = 0; n < 16u; n++) {
                fc_k_crc_nib[k][j][0][n] = (uint8_t)((fc_k_crc_tbl[k][n] >> (8 * j)) & 0xFFu);
                fc_k_crc_nib[k][j][0][n + 16u] = fc_k_crc_nib[k][j][0][n];
                fc_k_crc_nib[k][j][0][n + 32u] = fc_k_crc_nib[k][j][0][n];
                fc_k_crc_nib[k][j][0][n + 48u] = fc_k_crc_nib[k][j][0][n];
                fc_k_crc_nib[k][j][1][n] = (uint8_t)((fc_k_crc_tbl[k][n << 4] >> (8 * j)) & 0xFFu);
                fc_k_crc_nib[k][j][1][n + 16u] = fc_k_crc_nib[k][j][1][n];
                fc_k_crc_nib[k][j][1][n + 32u] = fc_k_crc_nib[k][j][1][n];
                fc_k_crc_nib[k][j][1][n + 48u] = fc_k_crc_nib[k][j][1][n];
            }
        }
    }
}

FC_K_AVX512_FN
uint32_t fc_k_crc32_avx512(const uint8_t *data, size_t len, uint32_t crc)
{
    uint32_t c;

    if (len == 0) {
        return crc;
    }
    if (data == NULL) {
        return 0u;
    }

    call_once(&fc_k_crc_once, fc_k_crc_build_tables);
    c = crc ^ 0xFFFFFFFFu;

    while (len >= 16u) {
        uint8_t b[16];
        __m512i acc0 = _mm512_setzero_si512();
        __m512i acc1 = _mm512_setzero_si512();
        __m512i acc2 = _mm512_setzero_si512();
        __m512i acc3 = _mm512_setzero_si512();
        uint8_t tmp[4][64];
        int k;
        int i;

        for (i = 0; i < 16; i++) {
            b[i] = data[i];
        }
        b[0] = (uint8_t)(data[0] ^ (uint8_t)(c & 0xFFu));
        b[1] = (uint8_t)(data[1] ^ (uint8_t)((c >> 8) & 0xFFu));
        b[2] = (uint8_t)(data[2] ^ (uint8_t)((c >> 16) & 0xFFu));
        b[3] = (uint8_t)(data[3] ^ (uint8_t)((c >> 24) & 0xFFu));

        for (k = 0; k < 16; k++) {
            uint8_t idxb[64];
            __m512i idx_lo;
            __m512i idx_hi;

            /* Length is sizeof() of the stack object it zeroes. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(idxb, 0, sizeof(idxb));
            idxb[0] = (uint8_t)(b[k] & 0x0Fu);
            idx_lo = _mm512_loadu_si512((const void *)(const void *)idxb);
            idxb[0] = (uint8_t)((b[k] >> 4) & 0x0Fu);
            idx_hi = _mm512_loadu_si512((const void *)(const void *)idxb);

            /* clang-format off */
            acc0 = _mm512_xor_si512(acc0, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][0][0][0]), idx_lo));
            acc0 = _mm512_xor_si512(acc0, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][0][1][0]), idx_hi));
            acc1 = _mm512_xor_si512(acc1, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][1][0][0]), idx_lo));
            acc1 = _mm512_xor_si512(acc1, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][1][1][0]), idx_hi));
            acc2 = _mm512_xor_si512(acc2, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][2][0][0]), idx_lo));
            acc2 = _mm512_xor_si512(acc2, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][2][1][0]), idx_hi));
            acc3 = _mm512_xor_si512(acc3, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][3][0][0]), idx_lo));
            acc3 = _mm512_xor_si512(acc3, _mm512_shuffle_epi8(
                _mm512_loadu_si512((const void *)(const void *)&fc_k_crc_nib[15 - k][3][1][0]), idx_hi));
            /* clang-format on */
        }

        _mm512_storeu_si512((void *)(void *)&tmp[0][0], acc0);
        _mm512_storeu_si512((void *)(void *)&tmp[1][0], acc1);
        _mm512_storeu_si512((void *)(void *)&tmp[2][0], acc2);
        _mm512_storeu_si512((void *)(void *)&tmp[3][0], acc3);
        c = (uint32_t)tmp[0][0] | ((uint32_t)tmp[1][0] << 8) | ((uint32_t)tmp[2][0] << 16) |
            ((uint32_t)tmp[3][0] << 24);

        data += 16;
        len -= 16;
    }
    while (len >= 8u) {
        const uint32_t b0 = (uint32_t)(data[0] ^ (uint8_t)(c & 0xFFu));
        const uint32_t b1 = (uint32_t)(data[1] ^ (uint8_t)((c >> 8) & 0xFFu));
        const uint32_t b2 = (uint32_t)(data[2] ^ (uint8_t)((c >> 16) & 0xFFu));
        const uint32_t b3 = (uint32_t)(data[3] ^ (uint8_t)((c >> 24) & 0xFFu));
        c = fc_k_crc_tbl[7][b0] ^ fc_k_crc_tbl[6][b1] ^ fc_k_crc_tbl[5][b2] ^ fc_k_crc_tbl[4][b3] ^
            fc_k_crc_tbl[3][data[4]] ^ fc_k_crc_tbl[2][data[5]] ^ fc_k_crc_tbl[1][data[6]] ^
            fc_k_crc_tbl[0][data[7]];
        data += 8;
        len -= 8;
    }
    while (len > 0) {
        c = fc_k_crc_tbl[0][(c ^ (uint32_t)*data) & 0xFFu] ^ (c >> 8);
        data++;
        len--;
    }
    return c ^ 0xFFFFFFFFu;
}

#else /* non-x86: keep the symbol, fall back to scalar */

uint32_t fc_k_crc32_avx512(const uint8_t *data, size_t len, uint32_t crc)
{
    return fc_k_crc32_scalar(data, len, crc);
}

#endif
