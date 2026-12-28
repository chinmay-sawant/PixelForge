#include "fc_k_convert.h"
#include <stdint.h>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#include <immintrin.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX2_FN __attribute__((target("avx2")))
#else
#define FC_K_AVX2_FN
#endif

/* One 256-bit block is two independent 128-bit lanes; pshufb shuffles
 * within each lane only. Each kernel therefore picks a per-lane pixel
 * count whose input and output both fit in one lane (e.g. 4 pixels of
 * RGBA -> 12 bytes of RGB, 5 pixels of RGB -> 15 bytes). The two lanes
 * are loaded as two 128-bit groups and inserted into one __m256i, which
 * also keeps 3-byte pixels (whose groups are not 16-byte aligned in the
 * source) lane-local. After the shuffle the lanes hold disjoint
 * contiguous output segments, stored back with two partial stores.
 * Zero shuffle indices (0x80) produce zero bytes; inserted alpha bytes
 * are ORed in from a constant mask afterwards. Loads/stores use padded
 * stack blocks, so no access crosses the exact block byte counts. */

#define FC_CVT_IDX256(...) _mm256_setr_epi8(__VA_ARGS__)

FC_K_AVX2_FN
static __m128i cvt2_load_part(const uint8_t *src, size_t nbytes)
{
    uint8_t tmp[16] = {0};
    /* Callers pass a literal byte count <= sizeof(tmp). */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(tmp, src, nbytes);
    return _mm_loadu_si128((const __m128i *)tmp);
}

FC_K_AVX2_FN
static __m256i cvt2_load256(const uint8_t *src, size_t lane_bytes)
{
    __m128i lo = cvt2_load_part(src, lane_bytes);
    __m128i hi = cvt2_load_part(src + lane_bytes, lane_bytes);
    return _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
}

FC_K_AVX2_FN
static void cvt2_store256_split(uint8_t *dst, __m256i v, size_t lane_bytes)
{
    uint8_t tmp[32];
    _mm256_storeu_si256((__m256i *)tmp, v);
    /* Callers pass a literal lane byte count <= 16. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(dst, tmp, lane_bytes);
    /* Callers pass a literal lane byte count <= 16. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(dst + lane_bytes, tmp + 16, lane_bytes);
}

FC_K_AVX2_FN
static void cvt2_luma8_avx2(__m256i planar, int bgr_order, uint8_t *dst)
{
    const __m256i zero = _mm256_setzero_si256();
    const int16_t w_c0 = (int16_t)(bgr_order != 0 ? 114 : 299);
    const int16_t w_c2 = (int16_t)(bgr_order != 0 ? 299 : 114);
    const __m256i w01 = _mm256_setr_epi16(w_c0, 587, w_c0, 587, w_c0, 587, w_c0, 587, w_c0, 587,
                                          w_c0, 587, w_c0, 587, w_c0, 587);
    const __m256i w2 =
        _mm256_setr_epi16(w_c2, 0, w_c2, 0, w_c2, 0, w_c2, 0, w_c2, 0, w_c2, 0, w_c2, 0, w_c2, 0);
    __m256i lo = _mm256_unpacklo_epi8(planar, zero);
    __m256i hi = _mm256_unpackhi_epi8(planar, zero);
    __m256i sum =
        _mm256_add_epi32(_mm256_add_epi32(_mm256_madd_epi16(lo, w01), _mm256_madd_epi16(hi, w2)),
                         _mm256_set1_epi32(500));
    uint32_t tmp[8];
    size_t j;
    _mm256_storeu_si256((__m256i *)tmp, sum);
    for (j = 0; j < 8u; ++j) {
        dst[j] = (uint8_t)(tmp[j] / 1000u);
    }
}

FC_K_AVX2_FN
void fc_k_rgba_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx =
        FC_CVT_IDX256(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -128, -128, -128, -128, 0, 1, 2, 4, 5,
                      6, 8, 9, 10, 12, 13, 14, -128, -128, -128, -128);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 4u * i, 16u);
        cvt2_store256_split(dst + 3u * i, _mm256_shuffle_epi8(v, idx), 12u);
        i += 8u;
    }
    fc_k_rgba_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_rgb_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(0, 1, 2, -128, 3, 4, 5, -128, 6, 7, 8, -128, 9, 10, 11, -128,
                                      0, 1, 2, -128, 3, 4, 5, -128, 6, 7, 8, -128, 9, 10, 11, -128);
    const __m256i amask = _mm256_setr_epi8(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0,
                                           0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 3u * i, 12u);
        __m256i o = _mm256_or_si256(_mm256_shuffle_epi8(v, idx), amask);
        cvt2_store256_split(dst + 4u * i, o, 16u);
        i += 8u;
    }
    fc_k_rgb_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_bgra_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx =
        FC_CVT_IDX256(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -128, -128, -128, -128, 2, 1, 0, 6, 5,
                      4, 10, 9, 8, 14, 13, 12, -128, -128, -128, -128);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 4u * i, 16u);
        cvt2_store256_split(dst + 3u * i, _mm256_shuffle_epi8(v, idx), 12u);
        i += 8u;
    }
    fc_k_bgra_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_rgb_to_bgr_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(2, 1, 0, 5, 4, 3, 8, 7, 6, 11, 10, 9, 14, 13, 12, -128, 2, 1,
                                      0, 5, 4, 3, 8, 7, 6, 11, 10, 9, 14, 13, 12, -128);
    size_t i = 0;
    while (i + 10u <= count) {
        __m256i v = cvt2_load256(src + 3u * i, 15u);
        cvt2_store256_split(dst + 3u * i, _mm256_shuffle_epi8(v, idx), 15u);
        i += 10u;
    }
    fc_k_rgb_to_bgr_scalar(src + 3u * i, dst + 3u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_bgr_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(2, 1, 0, -128, 5, 4, 3, -128, 8, 7, 6, -128, 11, 10, 9, -128,
                                      2, 1, 0, -128, 5, 4, 3, -128, 8, 7, 6, -128, 11, 10, 9, -128);
    const __m256i amask = _mm256_setr_epi8(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0,
                                           0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 3u * i, 12u);
        __m256i o = _mm256_or_si256(_mm256_shuffle_epi8(v, idx), amask);
        cvt2_store256_split(dst + 4u * i, o, 16u);
        i += 8u;
    }
    fc_k_bgr_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_rgba_to_bgra_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15, 2, 1, 0,
                                      3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 4u * i, 16u);
        cvt2_store256_split(dst + 4u * i, _mm256_shuffle_epi8(v, idx), 16u);
        i += 8u;
    }
    fc_k_rgba_to_bgra_scalar(src + 4u * i, dst + 4u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_gray_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, -128, 0, 0, 0, 1,
                                      1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, -128);
    size_t i = 0;
    while (i + 10u <= count) {
        __m256i v = cvt2_load256(src + i, 5u);
        cvt2_store256_split(dst + 3u * i, _mm256_shuffle_epi8(v, idx), 15u);
        i += 10u;
    }
    fc_k_gray_to_rgb_scalar(src + i, dst + 3u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_gray_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(0, 0, 0, -128, 1, 1, 1, -128, 2, 2, 2, -128, 3, 3, 3, -128, 0,
                                      0, 0, -128, 1, 1, 1, -128, 2, 2, 2, -128, 3, 3, 3, -128);
    const __m256i amask = _mm256_setr_epi8(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0,
                                           0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + i, 4u);
        __m256i o = _mm256_or_si256(_mm256_shuffle_epi8(v, idx), amask);
        cvt2_store256_split(dst + 4u * i, o, 16u);
        i += 8u;
    }
    fc_k_gray_to_rgba_scalar(src + i, dst + 4u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_gray_to_bgra_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(0, 0, 0, -128, 1, 1, 1, -128, 2, 2, 2, -128, 3, 3, 3, -128, 0,
                                      0, 0, -128, 1, 1, 1, -128, 2, 2, 2, -128, 3, 3, 3, -128);
    const __m256i amask = _mm256_setr_epi8(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0,
                                           0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + i, 4u);
        __m256i o = _mm256_or_si256(_mm256_shuffle_epi8(v, idx), amask);
        cvt2_store256_split(dst + 4u * i, o, 16u);
        i += 8u;
    }
    fc_k_gray_to_bgra_scalar(src + i, dst + 4u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_rgb3_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    const __m256i idx = FC_CVT_IDX256(0, 1, 3, 4, 6, 7, 9, 10, 2, -128, 5, -128, 8, -128, 11, -128,
                                      0, 1, 3, 4, 6, 7, 9, 10, 2, -128, 5, -128, 8, -128, 11, -128);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 3u * i, 12u);
        cvt2_luma8_avx2(_mm256_shuffle_epi8(v, idx), bgr_order, dst + i);
        i += 8u;
    }
    fc_k_rgb3_to_gray_scalar(src + 3u * i, dst + i, count - i, bgr_order);
}

FC_K_AVX2_FN
void fc_k_rgba4_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    const __m256i idx =
        FC_CVT_IDX256(0, 1, 4, 5, 8, 9, 12, 13, 2, -128, 6, -128, 10, -128, 14, -128, 0, 1, 4, 5, 8,
                      9, 12, 13, 2, -128, 6, -128, 10, -128, 14, -128);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 4u * i, 16u);
        cvt2_luma8_avx2(_mm256_shuffle_epi8(v, idx), bgr_order, dst + i);
        i += 8u;
    }
    fc_k_rgba4_to_gray_scalar(src + 4u * i, dst + i, count - i, bgr_order);
}

FC_K_AVX2_FN
void fc_k_grayalpha_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx =
        FC_CVT_IDX256(0, 2, 4, 6, 8, 10, 12, 14, -128, -128, -128, -128, -128, -128, -128, -128, 0,
                      2, 4, 6, 8, 10, 12, 14, -128, -128, -128, -128, -128, -128, -128, -128);
    size_t i = 0;
    while (i + 16u <= count) {
        __m256i v = cvt2_load256(src + 2u * i, 16u);
        cvt2_store256_split(dst + i, _mm256_shuffle_epi8(v, idx), 8u);
        i += 16u;
    }
    fc_k_grayalpha_to_gray_scalar(src + 2u * i, dst + i, count - i);
}

FC_K_AVX2_FN
void fc_k_gray_to_grayalpha_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx =
        FC_CVT_IDX256(0, -128, 1, -128, 2, -128, 3, -128, 4, -128, 5, -128, 6, -128, 7, -128, 0,
                      -128, 1, -128, 2, -128, 3, -128, 4, -128, 5, -128, 6, -128, 7, -128);
    const __m256i amask = _mm256_setr_epi8(0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1,
                                           0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1);
    size_t i = 0;
    while (i + 16u <= count) {
        __m256i v = cvt2_load256(src + i, 8u);
        __m256i o = _mm256_or_si256(_mm256_shuffle_epi8(v, idx), amask);
        cvt2_store256_split(dst + 2u * i, o, 16u);
        i += 16u;
    }
    fc_k_gray_to_grayalpha_scalar(src + i, dst + 2u * i, count - i);
}

/* Luma goes through cvt2_luma8_avx2 into a stack block, then each
 * (luma, alpha) pair is packed scalar-wise from the same source bytes
 * the shuffle read. The packed bytes are exactly the scalar kernel's. */
FC_K_AVX2_FN
void fc_k_rgba4_to_grayalpha_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    const __m256i idx =
        FC_CVT_IDX256(0, 1, 4, 5, 8, 9, 12, 13, 2, -128, 6, -128, 10, -128, 14, -128, 0, 1, 4, 5, 8,
                      9, 12, 13, 2, -128, 6, -128, 10, -128, 14, -128);
    size_t i = 0;
    while (i + 8u <= count) {
        uint8_t luma[8];
        size_t j;
        __m256i v = cvt2_load256(src + 4u * i, 16u);
        cvt2_luma8_avx2(_mm256_shuffle_epi8(v, idx), bgr_order, luma);
        for (j = 0; j < 8u; ++j) {
            dst[2u * (i + j) + 0u] = luma[j];
            dst[2u * (i + j) + 1u] = src[4u * (i + j) + 3u];
        }
        i += 8u;
    }
    fc_k_rgba4_to_grayalpha_scalar(src + 4u * i, dst + 2u * i, count - i, bgr_order);
}

FC_K_AVX2_FN
void fc_k_grayalpha_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    const __m256i idx = FC_CVT_IDX256(0, 0, 0, 1, 2, 2, 2, 3, 4, 4, 4, 5, 6, 6, 6, 7, 0, 0, 0, 1, 2,
                                      2, 2, 3, 4, 4, 4, 5, 6, 6, 6, 7);
    size_t i = 0;
    while (i + 8u <= count) {
        __m256i v = cvt2_load256(src + 2u * i, 8u);
        cvt2_store256_split(dst + 4u * i, _mm256_shuffle_epi8(v, idx), 16u);
        i += 8u;
    }
    fc_k_grayalpha_to_rgba_scalar(src + 2u * i, dst + 4u * i, count - i);
}

FC_K_AVX2_FN
void fc_k_fill_pixels_avx2(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    size_t i = 0;
    if (channels == 1u) {
        const __m256i pat = _mm256_set1_epi8((char)pixel[0]);
        while (i + 32u <= count) {
            _mm256_storeu_si256((__m256i *)(dst + i), pat);
            i += 32u;
        }
    } else if (channels == 2u) {
        const uint16_t p16 = (uint16_t)((uint16_t)pixel[0] | (uint16_t)((uint16_t)pixel[1] << 8));
        const __m256i pat = _mm256_set1_epi16((int16_t)p16);
        while (i + 16u <= count) {
            _mm256_storeu_si256((__m256i *)(dst + 2u * i), pat);
            i += 16u;
        }
    } else if (channels == 3u) {
        const __m128i lane =
            _mm_setr_epi8((char)pixel[0], (char)pixel[1], (char)pixel[2], (char)pixel[0],
                          (char)pixel[1], (char)pixel[2], (char)pixel[0], (char)pixel[1],
                          (char)pixel[2], (char)pixel[0], (char)pixel[1], (char)pixel[2],
                          (char)pixel[0], (char)pixel[1], (char)pixel[2], (char)pixel[0]);
        const __m256i pat = _mm256_inserti128_si256(_mm256_castsi128_si256(lane), lane, 1);
        while (i + 10u <= count) {
            cvt2_store256_split(dst + 3u * i, pat, 15u);
            i += 10u;
        }
    } else if (channels == 4u) {
        const uint32_t p32 = (uint32_t)pixel[0] | ((uint32_t)pixel[1] << 8) |
                             ((uint32_t)pixel[2] << 16) | ((uint32_t)pixel[3] << 24);
        const __m256i pat = _mm256_set1_epi32((int32_t)p32);
        while (i + 8u <= count) {
            _mm256_storeu_si256((__m256i *)(dst + 4u * i), pat);
            i += 8u;
        }
    }
    if (channels >= 1u && channels <= 4u) {
        fc_k_fill_pixels_scalar(dst + i * channels, count - i, channels, pixel);
    }
}

#else /* non-x86: keep the symbols, fall back to scalar */
void fc_k_rgba_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_rgba_scalar(src, dst, count);
}
void fc_k_bgra_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgra_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_bgr_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_bgr_scalar(src, dst, count);
}
void fc_k_bgr_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgr_to_rgba_scalar(src, dst, count);
}
void fc_k_rgba_to_bgra_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_bgra_scalar(src, dst, count);
}
void fc_k_gray_to_rgb_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgb_scalar(src, dst, count);
}
void fc_k_gray_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgba_scalar(src, dst, count);
}
void fc_k_gray_to_bgra_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_bgra_scalar(src, dst, count);
}
void fc_k_rgb3_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgb3_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_rgba4_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_gray_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_gray_scalar(src, dst, count);
}
void fc_k_gray_to_grayalpha_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_grayalpha_scalar(src, dst, count);
}
void fc_k_rgba4_to_grayalpha_avx2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_rgba_avx2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_rgba_scalar(src, dst, count);
}
void fc_k_fill_pixels_avx2(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    fc_k_fill_pixels_scalar(dst, count, channels, pixel);
}
#endif
