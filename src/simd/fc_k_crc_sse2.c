#include "fc_k_crc.h"
#include <stdint.h>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include "framecore/fc_cpu.h"

#include <immintrin.h>
#include <string.h>
#include <threads.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_SSSE3_FN __attribute__((target("ssse3"), noinline))
#else
#define FC_K_SSSE3_FN
#endif

/* SSE2 entry point, SSSE3 kernel.
 *
 * This file is compiled as SSE2 (the CMake per-file flags give
 * _sse2.c no SSSE3 option, and SSE2 is the x86_64 baseline), so the
 * PSHUFB body lives in a separate target("ssse3") helper that the
 * plain entry point calls only after fc_cpu_features() confirms
 * SSSE3 at runtime. On an SSE2-only CPU the entry point runs the
 * scalar slicing-by-8 body instead; the result is identical.
 *
 * Kernel: slicing-by-8 with PSHUFB nibble lookups. For an 8-byte
 * step, crc_next = XOR_i T_{7-i}[b_i] (see fc_k_crc_scalar.c). Each
 * 32-bit table entry is split into its 4 bytes and each byte lane
 * is a linear map of the index byte, so byte_j(T_k[b]) equals
 * byte_j(T_k[b & 0x0F]) ^ byte_j(T_k[b & 0xF0]): two 16-entry
 * nibble tables per (k, j) fit in one PSHUFB each. The index vector
 * is the nibble broadcast to every byte lane; only byte 0 of each
 * accumulator is read back, and byte 0 matches what the old
 * zero-padded index produced there (entry 0 is always 0 since
 * T_k[0] == 0, so padding only zeroed lanes that stay unread). A
 * broadcast replaces a 16 byte set per lookup. That wastes
 * lanes -- PSHUFB needs one table register per lookup -- so this
 * path is a genuine SSSE3 kernel but throughput depends on the
 * bench; correctness does not.
 *
 * Tail (< 8 bytes) uses the same slicing tables scalar-wise. */

static uint32_t fc_k_crc_tbl[8][256];
/* 16 byte aligned so every entry sits on a 16 byte boundary and
 * the aligned load in the loop below is valid. */
static _Alignas(16) uint8_t fc_k_crc_nib[8][4][2][16];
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
    for (k = 1; k < 8; k++) {
        for (n = 0; n < 256u; n++) {
            const uint32_t prev = fc_k_crc_tbl[k - 1][n];
            fc_k_crc_tbl[k][n] = (prev >> 8) ^ fc_k_crc_tbl[0][prev & 0xFFu];
        }
    }
    for (k = 0; k < 8; k++) {
        for (j = 0; j < 4; j++) {
            for (n = 0; n < 16u; n++) {
                fc_k_crc_nib[k][j][0][n] = (uint8_t)((fc_k_crc_tbl[k][n] >> (8 * j)) & 0xFFu);
                fc_k_crc_nib[k][j][1][n] = (uint8_t)((fc_k_crc_tbl[k][n << 4] >> (8 * j)) & 0xFFu);
            }
        }
    }
}

FC_K_SSSE3_FN
static uint32_t fc_k_crc32_ssse3_body(const uint8_t *data, size_t len, uint32_t crc)
{
    uint32_t c = crc ^ 0xFFFFFFFFu;

    call_once(&fc_k_crc_once, fc_k_crc_build_tables);

    while (len >= 8u) {
        uint8_t b[8];
        __m128i acc0 = _mm_setzero_si128();
        __m128i acc1 = _mm_setzero_si128();
        __m128i acc2 = _mm_setzero_si128();
        __m128i acc3 = _mm_setzero_si128();
        uint8_t tmp[4][16];
        int k;

        b[0] = (uint8_t)(data[0] ^ (uint8_t)(c & 0xFFu));
        b[1] = (uint8_t)(data[1] ^ (uint8_t)((c >> 8) & 0xFFu));
        b[2] = (uint8_t)(data[2] ^ (uint8_t)((c >> 16) & 0xFFu));
        b[3] = (uint8_t)(data[3] ^ (uint8_t)((c >> 24) & 0xFFu));
        b[4] = data[4];
        b[5] = data[5];
        b[6] = data[6];
        b[7] = data[7];

        for (k = 0; k < 8; k++) {
            const __m128i idx_lo = _mm_set1_epi8((char)(b[k] & 0x0Fu));
            const __m128i idx_hi = _mm_set1_epi8((char)((b[k] >> 4) & 0x0Fu));
            /* clang-format off */
            acc0 = _mm_xor_si128(acc0, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][0][0][0]), idx_lo));
            acc0 = _mm_xor_si128(acc0, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][0][1][0]), idx_hi));
            acc1 = _mm_xor_si128(acc1, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][1][0][0]), idx_lo));
            acc1 = _mm_xor_si128(acc1, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][1][1][0]), idx_hi));
            acc2 = _mm_xor_si128(acc2, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][2][0][0]), idx_lo));
            acc2 = _mm_xor_si128(acc2, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][2][1][0]), idx_hi));
            acc3 = _mm_xor_si128(acc3, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][3][0][0]), idx_lo));
            acc3 = _mm_xor_si128(acc3, _mm_shuffle_epi8(
                _mm_load_si128((const __m128i *)&fc_k_crc_nib[7 - k][3][1][0]), idx_hi));
            /* clang-format on */
        }

        _mm_storeu_si128((__m128i *)&tmp[0][0], acc0);
        _mm_storeu_si128((__m128i *)&tmp[1][0], acc1);
        _mm_storeu_si128((__m128i *)&tmp[2][0], acc2);
        _mm_storeu_si128((__m128i *)&tmp[3][0], acc3);
        c = (uint32_t)tmp[0][0] | ((uint32_t)tmp[1][0] << 8) | ((uint32_t)tmp[2][0] << 16) |
            ((uint32_t)tmp[3][0] << 24);

        data += 8;
        len -= 8;
    }
    /* Tail: slicing-by-8 falls back to table 0 byte steps. */
    while (len > 0) {
        c = fc_k_crc_tbl[0][(c ^ (uint32_t)*data) & 0xFFu] ^ (c >> 8);
        data++;
        len--;
    }
    return c ^ 0xFFFFFFFFu;
}

uint32_t fc_k_crc32_sse2(const uint8_t *data, size_t len, uint32_t crc)
{
    if (len == 0) {
        return crc;
    }
    if (data == NULL) {
        return 0u;
    }
    if (fc_cpu_features()->ssse3) {
        return fc_k_crc32_ssse3_body(data, len, crc);
    }
    return fc_k_crc32_scalar(data, len, crc);
}

#else /* non-x86: keep the symbol, fall back to scalar */

uint32_t fc_k_crc32_sse2(const uint8_t *data, size_t len, uint32_t crc)
{
    return fc_k_crc32_scalar(data, len, crc);
}

#endif
