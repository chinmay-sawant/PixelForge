#include "fc_k_crc.h"
#include <stdint.h>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include <immintrin.h>
#include <string.h>
#include <threads.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX2_FN __attribute__((target("avx2")))
#else
#define FC_K_AVX2_FN
#endif

/* AVX2 kernel: slicing-by-16 with 256-bit PSHUFB nibble lookups.
 *
 * For a 16-byte step crc_next = XOR_i T_{15-i}[b_i], i = 0..15, with the
 * same table family as fc_k_crc_scalar.c extended to 16 tables
 * (T_k built by successive byte-steps from T_0, polynomial
 * 0xEDB88320) and b0..b3 = data[0..3] XOR the little-endian bytes
 * of the internal register. As in the SSSE3 kernel, each table byte
 * lane is split by nibble -- byte_j(T_k[b]) =
 * byte_j(T_k[b & 0x0F]) ^ byte_j(T_k[b & 0xF0]) by GF(2) linearity
 * -- so two 16-byte PSHUFB tables per (k, j) suffice. The index
 * vector is the nibble broadcast to every byte lane. Only byte 0 of
 * each 256-bit accumulator is read back, and byte 0 of a shuffle
 * with a broadcast index is the same table entry the old
 * zero-padded index vector produced there (entry 0 is always 0, so
 * the padded form left the other lanes at 0; the broadcast form
 * fills them with the same entry the byte 0 lane got, and those
 * lanes stay unread). Building the index with a 32 byte set used to
 * dominate this kernel (wave 7 measured it far slower than scalar);
 * a broadcast is one instruction and produces the identical byte 0
 * terms. Note _mm256_shuffle_epi8 is per-128-bit-lane with a
 * duplicated table in each lane, and no cross-lane result is ever
 * used.
 *
 * No PCLMULQDQ: fc_cpu_features_t has no such bit. Tail steps of
 * 8..15 bytes reuse tables T_0..T_7 in scalar slicing-by-8 form;
 * the < 8 byte tail uses table 0. Pre/post conditioning matches
 * fc_crc32() (see fc_k_crc.h). */

static uint32_t fc_k_crc_tbl[16][256];
/* Each nibble table is padded to 32 bytes (both 128-bit lanes hold
 * the same 16 entries) so a 256-bit load never reads past an entry;
 * ASan would rightly flag a 32-byte load from a 16-byte entry. The
 * array is 32 byte aligned so each entry sits on a 32 byte boundary
 * and the aligned load in the loop below is valid. */
static _Alignas(32) uint8_t fc_k_crc_nib[16][4][2][32];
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
                fc_k_crc_nib[k][j][1][n] = (uint8_t)((fc_k_crc_tbl[k][n << 4] >> (8 * j)) & 0xFFu);
                fc_k_crc_nib[k][j][1][n + 16u] = fc_k_crc_nib[k][j][1][n];
            }
        }
    }
}

FC_K_AVX2_FN
uint32_t fc_k_crc32_avx2(const uint8_t *data, size_t len, uint32_t crc)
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
        __m256i acc0 = _mm256_setzero_si256();
        __m256i acc1 = _mm256_setzero_si256();
        __m256i acc2 = _mm256_setzero_si256();
        __m256i acc3 = _mm256_setzero_si256();
        uint8_t tmp[4][32];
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
            const __m256i idx_lo = _mm256_set1_epi8((char)(b[k] & 0x0Fu));
            const __m256i idx_hi = _mm256_set1_epi8((char)((b[k] >> 4) & 0x0Fu));
            /* clang-format off */
            acc0 = _mm256_xor_si256(acc0, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][0][0][0]), idx_lo));
            acc0 = _mm256_xor_si256(acc0, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][0][1][0]), idx_hi));
            acc1 = _mm256_xor_si256(acc1, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][1][0][0]), idx_lo));
            acc1 = _mm256_xor_si256(acc1, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][1][1][0]), idx_hi));
            acc2 = _mm256_xor_si256(acc2, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][2][0][0]), idx_lo));
            acc2 = _mm256_xor_si256(acc2, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][2][1][0]), idx_hi));
            acc3 = _mm256_xor_si256(acc3, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][3][0][0]), idx_lo));
            acc3 = _mm256_xor_si256(acc3, _mm256_shuffle_epi8(
                _mm256_load_si256((const __m256i *)&fc_k_crc_nib[15 - k][3][1][0]), idx_hi));
            /* clang-format on */
        }

        _mm256_storeu_si256((__m256i *)&tmp[0][0], acc0);
        _mm256_storeu_si256((__m256i *)&tmp[1][0], acc1);
        _mm256_storeu_si256((__m256i *)&tmp[2][0], acc2);
        _mm256_storeu_si256((__m256i *)&tmp[3][0], acc3);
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

uint32_t fc_k_crc32_avx2(const uint8_t *data, size_t len, uint32_t crc)
{
    return fc_k_crc32_scalar(data, len, crc);
}

#endif
