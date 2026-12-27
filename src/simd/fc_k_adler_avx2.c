#include "fc_k_adler.h"

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include <immintrin.h>
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX2_FN __attribute__((target("avx2")))
#else
#define FC_K_AVX2_FN
#endif

/* AVX2 kernel: 32-byte blocks, deferred modulo per 1024-byte
 * superblock (32 blocks). No PCLMULQDQ/FMA assumptions anywhere.
 *
 * For one superblock of L = 32*K bytes (K <= 32) starting from
 * state (a0, b0), the scalar recurrence a += x, b += a closes as
 *     a1 = a0 + S1
 *     b1 = b0 + L*a0 + W
 *     S1 = sum of all bytes in the superblock
 *     W  = sum_p (L - p) * x_p          (p 0-based, byte order)
 * Each 32-byte block t contributes, with block-local weights
 * (32 - i) for byte i of the block:
 *     W_t = sum_i (32 - i) * x_{t,i}
 * and W reassembles as
 *     W = sum_t W_t + 32 * sum_t (K - 1 - t) * sum_i x_{t,i}
 * because byte (t, i) sits at global position p = 32t + i, so its
 * global weight (L - p) = (32 - i) + 32*(K - 1 - t).
 *
 * Vectorisation per block (all values stay well inside signed
 * 32-bit lanes for K <= 32; maxima in parentheses):
 *   - s1: _mm256_maddubs_epi16(v, ones8) sums byte pairs (<= 510),
 *     _mm256_madd_epi16(..., ones16) sums pairs into 8 int32 lanes
 *     of 4 bytes (<= 1020/block, <= 32640/superblock lane).
 *   - weighted: _mm256_maddubs_epi16(v, weights32..1) -- worst pair
 *     is 255*32 + 255*31 = 16065 < 32767, so the saturating i16
 *     result never saturates; _mm256_madd_epi16 into int32 lanes
 *     (<= 31110/block, <= 995520/superblock lane).
 *   - cross term: _mm256_mullo_epi32(s1_lanes, K - 1 - t) adds the
 *     (K - 1 - t) * block_sum contribution (<= 505920/superblock
 *     lane). Skipped when the coefficient is 0 (last block).
 * Lane accumulators are horizontally summed once per superblock
 * (S1 <= 261120, W <= ~1.4e8, L*a0 <= 1024*65520), reduced modulo
 * 65521 in 64-bit scalar code, and the < 32 byte tail runs the
 * scalar recurrence. Result is exact for every length; reduction
 * timing cannot change a mod-65521 result, only overflow could,
 * and the bounds above exclude it. */

#define FC_K_ADLER_MOD 65521u

static const uint8_t fc_k_adler_weights32[32] = {32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22,
                                                 21, 20, 19, 18, 17, 16, 15, 14, 13, 12, 11,
                                                 10, 9,  8,  7,  6,  5,  4,  3,  2,  1};

FC_K_AVX2_FN
uint32_t fc_k_adler32_avx2(const uint8_t *data, size_t len, uint32_t adler)
{
    uint32_t a;
    uint32_t b;

    if (len == 0) {
        return adler;
    }
    if (data == NULL) {
        return 0u;
    }

    a = (adler & 0xFFFFu) % FC_K_ADLER_MOD;
    b = ((adler >> 16) & 0xFFFFu) % FC_K_ADLER_MOD;

    while (len >= 32u) {
        uint32_t blocks = (uint32_t)(len / 32u);
        __m256i avec = _mm256_setzero_si256();
        __m256i wvec = _mm256_setzero_si256();
        __m256i cvec = _mm256_setzero_si256();
        const __m256i ones8 = _mm256_set1_epi8(1);
        const __m256i ones16 = _mm256_set1_epi16(1);
        const __m256i weights =
            _mm256_loadu_si256((const __m256i *)fc_k_adler_weights32);
        uint32_t t;
        int32_t tmp[8];
        uint64_t sum_s1 = 0;
        uint64_t sum_w = 0;
        uint64_t sum_c = 0;
        uint64_t super_len;
        int lane;

        if (blocks > 32u) {
            blocks = 32u;
        }
        super_len = (uint64_t)blocks * 32u;

        for (t = 0; t < blocks; t++) {
            const __m256i v =
                _mm256_loadu_si256((const __m256i *)(data + (size_t)t * 32u));
            const __m256i s1_16 = _mm256_maddubs_epi16(v, ones8);
            const __m256i s1_32 = _mm256_madd_epi16(s1_16, ones16);
            const __m256i w_16 = _mm256_maddubs_epi16(v, weights);
            const __m256i w_32 = _mm256_madd_epi16(w_16, ones16);
            const int coeff = (int)(blocks - 1u - t);

            avec = _mm256_add_epi32(avec, s1_32);
            wvec = _mm256_add_epi32(wvec, w_32);
            if (coeff != 0) {
                cvec = _mm256_add_epi32(cvec, _mm256_mullo_epi32(s1_32, _mm256_set1_epi32(coeff)));
            }
        }

        _mm256_storeu_si256((__m256i *)tmp, avec);
        for (lane = 0; lane < 8; lane++) {
            sum_s1 += (uint64_t)(uint32_t)tmp[lane];
        }
        _mm256_storeu_si256((__m256i *)tmp, wvec);
        for (lane = 0; lane < 8; lane++) {
            sum_w += (uint64_t)(uint32_t)tmp[lane];
        }
        _mm256_storeu_si256((__m256i *)tmp, cvec);
        for (lane = 0; lane < 8; lane++) {
            sum_c += (uint64_t)(uint32_t)tmp[lane];
        }

        b = (uint32_t)(((uint64_t)b + super_len * (uint64_t)a + sum_w + 32u * sum_c) %
                       (uint64_t)FC_K_ADLER_MOD);
        a = (a + (uint32_t)(sum_s1 % (uint64_t)FC_K_ADLER_MOD)) % FC_K_ADLER_MOD;

        data += (size_t)super_len;
        len -= (size_t)super_len;
    }

    /* Tail (< 32 bytes): scalar recurrence, one reduction at the end
     * (b gains at most 31 * (65520 + 31*255) < 2.3e6 here). */
    while (len > 0) {
        a += (uint32_t)*data;
        if (a >= FC_K_ADLER_MOD) {
            a -= FC_K_ADLER_MOD;
        }
        b += a;
        data++;
        len--;
    }
    b %= FC_K_ADLER_MOD;
    return (b << 16) | a;
}

#else /* non-x86: keep the symbol, fall back to scalar */

uint32_t fc_k_adler32_avx2(const uint8_t *data, size_t len, uint32_t adler)
{
    return fc_k_adler32_scalar(data, len, adler);
}

#endif
