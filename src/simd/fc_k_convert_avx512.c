#include "fc_k_convert.h"
#include <stdint.h>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#include <immintrin.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX512_FN __attribute__((target("avx512f,avx512bw")))
#else
#define FC_K_AVX512_FN
#endif

/* 16 pixels per 512-bit block. vpshufb shuffles all 64 bytes (no 128-bit
 * lanes), so one shuffle per block handles every conversion here; blocks
 * are 16 pixels so input (16..64 bytes) and output (16..64 bytes) both
 * fit one register. Zero shuffle indices produce zero bytes and inserted
 * alpha bytes are ORed in from a broadcast mask. Shuffle indices come
 * from static byte arrays (this compiler has no _mm512_setr_epi8).
 * Loads/stores use padded stack blocks, so no access crosses the exact
 * block byte counts; hosts without AVX-512 never call these functions
 * (the dispatcher checks fc_cpu_features first). */

FC_K_AVX512_FN
static __m512i cvt5_load_part(const uint8_t *src, size_t nbytes)
{
    uint8_t tmp[64] = {0};
    /* Callers pass a literal byte count <= sizeof(tmp). */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(tmp, src, nbytes);
    return _mm512_loadu_si512(tmp);
}

FC_K_AVX512_FN
static void cvt5_store_part(uint8_t *dst, __m512i v, size_t nbytes)
{
    uint8_t tmp[64];
    _mm512_storeu_si512(tmp, v);
    /* Callers pass a literal byte count <= sizeof(tmp). */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(dst, tmp, nbytes);
}

FC_K_AVX512_FN
static void cvt5_luma16_avx512(__m512i planar, int bgr_order, uint8_t *dst)
{
    const int16_t w_c0 = (int16_t)(bgr_order != 0 ? 114 : 299);
    const int16_t w_c2 = (int16_t)(bgr_order != 0 ? 299 : 114);
    int16_t w01arr[32];
    int16_t w2arr[32];
    __m512i w01;
    __m512i w2;
    __m512i lo;
    __m512i hi;
    __m512i sum;
    uint32_t tmp[16];
    size_t j;
    for (j = 0; j < 32u; ++j) {
        if (j % 2u == 0u) {
            w01arr[j] = w_c0;
            w2arr[j] = w_c2;
        } else {
            w01arr[j] = (int16_t)587;
            w2arr[j] = (int16_t)0;
        }
    }
    w01 = _mm512_loadu_si512(w01arr);
    w2 = _mm512_loadu_si512(w2arr);
    lo = _mm512_unpacklo_epi8(planar, _mm512_setzero_si512());
    hi = _mm512_unpackhi_epi8(planar, _mm512_setzero_si512());
    sum = _mm512_add_epi32(_mm512_add_epi32(_mm512_madd_epi16(lo, w01), _mm512_madd_epi16(hi, w2)),
                           _mm512_set1_epi32(500));
    _mm512_storeu_si512(tmp, sum);
    for (j = 0; j < 16u; ++j) {
        dst[j] = (uint8_t)(tmp[j] / 1000u);
    }
}

FC_K_AVX512_FN
void fc_k_rgba_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        0,    1,    2,    4,    5,    6,    8,    9,    10,   12,   13,   14,   16,
        17,   18,   20,   21,   22,   24,   25,   26,   28,   29,   30,   32,   33,
        34,   36,   37,   38,   40,   41,   42,   44,   45,   46,   48,   49,   50,
        52,   53,   54,   56,   57,   58,   60,   61,   62,   0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 4u * i, 64u);
        cvt5_store_part(dst + 3u * i, _mm512_shuffle_epi8(v, idv), 48u);
        i += 16u;
    }
    fc_k_rgba_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_rgb_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        0,  1,  2,  0x80, 3,  4,  5,  0x80, 6,  7,  8,  0x80, 9,  10, 11, 0x80,
        12, 13, 14, 0x80, 15, 16, 17, 0x80, 18, 19, 20, 0x80, 21, 22, 23, 0x80,
        24, 25, 26, 0x80, 27, 28, 29, 0x80, 30, 31, 32, 0x80, 33, 34, 35, 0x80,
        36, 37, 38, 0x80, 39, 40, 41, 0x80, 42, 43, 44, 0x80, 45, 46, 47, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    const __m512i amask = _mm512_set1_epi32((int32_t)0xFF000000u);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 3u * i, 48u);
        __m512i o = _mm512_or_si512(_mm512_shuffle_epi8(v, idv), amask);
        cvt5_store_part(dst + 4u * i, o, 64u);
        i += 16u;
    }
    fc_k_rgb_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_bgra_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        2,    1,    0,    6,    5,    4,    10,   9,    8,    14,   13,   12,   18,
        17,   16,   22,   21,   20,   26,   25,   24,   30,   29,   28,   34,   33,
        32,   38,   37,   36,   42,   41,   40,   46,   45,   44,   50,   49,   48,
        54,   53,   52,   58,   57,   56,   62,   61,   60,   0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 4u * i, 64u);
        cvt5_store_part(dst + 3u * i, _mm512_shuffle_epi8(v, idv), 48u);
        i += 16u;
    }
    fc_k_bgra_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_rgb_to_bgr_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        2,    1,    0,    5,    4,    3,    8,    7,    6,    11,   10,   9,    14,
        13,   12,   17,   16,   15,   20,   19,   18,   23,   22,   21,   26,   25,
        24,   29,   28,   27,   32,   31,   30,   35,   34,   33,   38,   37,   36,
        41,   40,   39,   44,   43,   42,   47,   46,   45,   0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 3u * i, 48u);
        cvt5_store_part(dst + 3u * i, _mm512_shuffle_epi8(v, idv), 48u);
        i += 16u;
    }
    fc_k_rgb_to_bgr_scalar(src + 3u * i, dst + 3u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_bgr_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        2,  1,  0,  0x80, 5,  4,  3,  0x80, 8,  7,  6,  0x80, 11, 10, 9,  0x80,
        14, 13, 12, 0x80, 17, 16, 15, 0x80, 20, 19, 18, 0x80, 23, 22, 21, 0x80,
        26, 25, 24, 0x80, 29, 28, 27, 0x80, 32, 31, 30, 0x80, 35, 34, 33, 0x80,
        38, 37, 36, 0x80, 41, 40, 39, 0x80, 44, 43, 42, 0x80, 45, 46, 47, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    const __m512i amask = _mm512_set1_epi32((int32_t)0xFF000000u);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 3u * i, 48u);
        __m512i o = _mm512_or_si512(_mm512_shuffle_epi8(v, idv), amask);
        cvt5_store_part(dst + 4u * i, o, 64u);
        i += 16u;
    }
    fc_k_bgr_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_rgba_to_bgra_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {2,  1,  0,  3,  6,  5,  4,  7,  10, 9,  8,  11, 14, 13, 12, 15,
                                    18, 17, 16, 19, 22, 21, 20, 23, 26, 25, 24, 27, 30, 29, 28, 31,
                                    34, 33, 32, 35, 38, 37, 36, 39, 42, 41, 40, 43, 46, 45, 44, 47,
                                    50, 49, 48, 51, 54, 53, 52, 55, 58, 57, 56, 59, 62, 61, 60, 63};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 4u * i, 64u);
        cvt5_store_part(dst + 4u * i, _mm512_shuffle_epi8(v, idv), 64u);
        i += 16u;
    }
    fc_k_rgba_to_bgra_scalar(src + 4u * i, dst + 4u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_gray_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        0,    0,    0,    1,    1,    1,    2,    2,    2,    3,    3,    3,    4,
        4,    4,    5,    5,    5,    6,    6,    6,    7,    7,    7,    8,    8,
        8,    9,    9,    9,    10,   10,   10,   11,   11,   11,   12,   12,   12,
        13,   13,   13,   14,   14,   14,   15,   15,   15,   0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + i, 16u);
        cvt5_store_part(dst + 3u * i, _mm512_shuffle_epi8(v, idv), 48u);
        i += 16u;
    }
    fc_k_gray_to_rgb_scalar(src + i, dst + 3u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_gray_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        0,  0,  0,  0x80, 1,  1,  1,  0x80, 2,  2,  2,  0x80, 3,  3,  3,  0x80,
        4,  4,  4,  0x80, 5,  5,  5,  0x80, 6,  6,  6,  0x80, 7,  7,  7,  0x80,
        8,  8,  8,  0x80, 9,  9,  9,  0x80, 10, 10, 10, 0x80, 11, 11, 11, 0x80,
        12, 12, 12, 0x80, 13, 13, 13, 0x80, 14, 14, 14, 0x80, 15, 15, 15, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    const __m512i amask = _mm512_set1_epi32((int32_t)0xFF000000u);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + i, 16u);
        __m512i o = _mm512_or_si512(_mm512_shuffle_epi8(v, idv), amask);
        cvt5_store_part(dst + 4u * i, o, 64u);
        i += 16u;
    }
    fc_k_gray_to_rgba_scalar(src + i, dst + 4u * i, count - i);
}

FC_K_AVX512_FN
void fc_k_gray_to_bgra_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgba_avx512(src, dst, count);
}

FC_K_AVX512_FN
void fc_k_rgb3_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    static const uint8_t idx[64] = {
        0,  1,    3,  4,    6,  7,    9,  10,   12, 13,   15, 16,   18, 19,   21, 22,
        24, 25,   27, 28,   30, 31,   33, 34,   36, 37,   39, 40,   42, 43,   45, 46,
        2,  0x80, 5,  0x80, 8,  0x80, 11, 0x80, 14, 0x80, 17, 0x80, 20, 0x80, 23, 0x80,
        26, 0x80, 29, 0x80, 32, 0x80, 35, 0x80, 38, 0x80, 41, 0x80, 44, 0x80, 47, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 3u * i, 48u);
        cvt5_luma16_avx512(_mm512_shuffle_epi8(v, idv), bgr_order, dst + i);
        i += 16u;
    }
    fc_k_rgb3_to_gray_scalar(src + 3u * i, dst + i, count - i, bgr_order);
}

FC_K_AVX512_FN
void fc_k_rgba4_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    static const uint8_t idx[64] = {
        0,  1,    4,  5,    8,  9,    12, 13,   16, 17,   20, 21,   24, 25,   28, 29,
        32, 33,   36, 37,   40, 41,   44, 45,   48, 49,   52, 53,   56, 57,   60, 61,
        2,  0x80, 6,  0x80, 10, 0x80, 14, 0x80, 18, 0x80, 22, 0x80, 26, 0x80, 30, 0x80,
        34, 0x80, 38, 0x80, 42, 0x80, 46, 0x80, 50, 0x80, 54, 0x80, 58, 0x80, 62, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 4u * i, 64u);
        cvt5_luma16_avx512(_mm512_shuffle_epi8(v, idv), bgr_order, dst + i);
        i += 16u;
    }
    fc_k_rgba4_to_gray_scalar(src + 4u * i, dst + i, count - i, bgr_order);
}

FC_K_AVX512_FN
void fc_k_grayalpha_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        0,    2,    4,    6,    8,    10,   12,   14,   16,   18,   20,   22,   24,
        26,   28,   30,   0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + 2u * i, 32u);
        cvt5_store_part(dst + i, _mm512_shuffle_epi8(v, idv), 16u);
        i += 16u;
    }
    fc_k_grayalpha_to_gray_scalar(src + 2u * i, dst + i, count - i);
}

FC_K_AVX512_FN
void fc_k_gray_to_grayalpha_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    static const uint8_t idx[64] = {
        0,    0x80, 1,    0x80, 2,    0x80, 3,    0x80, 4,    0x80, 5,    0x80, 6,
        0x80, 7,    0x80, 8,    0x80, 9,    0x80, 10,   0x80, 11,   0x80, 12,   0x80,
        13,   0x80, 14,   0x80, 15,   0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
        0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80};
    const __m512i idv = _mm512_loadu_si512(idx);
    const __m512i amask = _mm512_set1_epi16((int16_t)0xFF00u);
    size_t i = 0;
    while (i + 16u <= count) {
        __m512i v = cvt5_load_part(src + i, 16u);
        __m512i o = _mm512_or_si512(_mm512_shuffle_epi8(v, idv), amask);
        cvt5_store_part(dst + 2u * i, o, 32u);
        i += 16u;
    }
    fc_k_gray_to_grayalpha_scalar(src + i, dst + 2u * i, count - i);
}

/* The two alpha-preserving gray-alpha kernels delegate to scalar in
 * this backend for now. Output is the scalar reference by
 * construction; a 512 bit shuffle version can replace this later
 * without changing results. */
FC_K_AVX512_FN
void fc_k_rgba4_to_grayalpha_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
}

FC_K_AVX512_FN
void fc_k_grayalpha_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_rgba_scalar(src, dst, count);
}

FC_K_AVX512_FN
void fc_k_fill_pixels_avx512(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    size_t i = 0;
    if (channels >= 1u && channels <= 4u) {
        uint8_t tile[64];
        __m512i pat;
        size_t j;
        for (j = 0; j < 64u; ++j) {
            tile[j] = pixel[j % channels];
        }
        pat = _mm512_loadu_si512(tile);
        if (channels == 1u) {
            while (i + 64u <= count) {
                _mm512_storeu_si512(dst + i, pat);
                i += 64u;
            }
        } else if (channels == 2u) {
            while (i + 32u <= count) {
                _mm512_storeu_si512(dst + 2u * i, pat);
                i += 32u;
            }
        } else if (channels == 3u) {
            while (i + 16u <= count) {
                cvt5_store_part(dst + 3u * i, pat, 48u);
                i += 16u;
            }
        } else {
            while (i + 16u <= count) {
                _mm512_storeu_si512(dst + 4u * i, pat);
                i += 16u;
            }
        }
        fc_k_fill_pixels_scalar(dst + i * channels, count - i, channels, pixel);
    }
}

#else /* non-x86: keep the symbols, fall back to scalar */
void fc_k_rgba_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_rgba_scalar(src, dst, count);
}
void fc_k_bgra_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgra_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_bgr_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_bgr_scalar(src, dst, count);
}
void fc_k_bgr_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgr_to_rgba_scalar(src, dst, count);
}
void fc_k_rgba_to_bgra_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_bgra_scalar(src, dst, count);
}
void fc_k_gray_to_rgb_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgb_scalar(src, dst, count);
}
void fc_k_gray_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgba_scalar(src, dst, count);
}
void fc_k_gray_to_bgra_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_bgra_scalar(src, dst, count);
}
void fc_k_rgb3_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgb3_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_rgba4_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_gray_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_gray_scalar(src, dst, count);
}
void fc_k_gray_to_grayalpha_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_grayalpha_scalar(src, dst, count);
}
void fc_k_rgba4_to_grayalpha_avx512(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_rgba_avx512(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_rgba_scalar(src, dst, count);
}
void fc_k_fill_pixels_avx512(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    fc_k_fill_pixels_scalar(dst, count, channels, pixel);
}
#endif
