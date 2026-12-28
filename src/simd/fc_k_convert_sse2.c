#include "fc_k_convert.h"
#include <stdint.h>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_SSE2_FN __attribute__((target("sse2")))
#else
#define FC_K_SSE2_FN
#endif

/* SSE2 has no pshufb (SSSE3), so byte permutations of one 16-byte block are
 * built from byte shifts grouped by (source_index - dest_index): every
 * output byte whose source sits at one fixed byte offset from its
 * destination comes from a single _mm_srli_si128/_mm_slli_si128 masked
 * with the positions of that group and OR-accumulated. Masks are given
 * byte 0 first, -1 for a kept position. Loads/stores go through a padded
 * stack block so a vector block never reads or writes past the exact
 * input/output byte count of the block (the scalar tail in the scalar
 * file handles any remaining pixels). */

#define FC_CVT_MASK(...) _mm_setr_epi8(__VA_ARGS__)

FC_K_SSE2_FN
static __m128i cvt_load_part(const uint8_t *src, size_t nbytes)
{
    uint8_t tmp[16] = {0};
    /* Callers pass a literal byte count <= sizeof(tmp). */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(tmp, src, nbytes);
    return _mm_loadu_si128((const __m128i *)tmp);
}

FC_K_SSE2_FN
static void cvt_store_part(uint8_t *dst, __m128i v, size_t nbytes)
{
    uint8_t tmp[16];
    _mm_storeu_si128((__m128i *)tmp, v);
    /* Callers pass a literal byte count <= sizeof(tmp). */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(dst, tmp, nbytes);
}

/* Permutation helpers below: mask lists are kept intact per line. */
/* clang-format off */
FC_K_SSE2_FN
static __m128i cvt_perm_rgba_to_rgb(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, 0, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, 0, 0, 0, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_bgra_to_rgb(__m128i v)
{
    __m128i o;
    o = _mm_and_si128(v, FC_CVT_MASK(0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 2),
                                      FC_CVT_MASK(-1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_rgb_to_rgba(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1, -1, 0)));
    o = _mm_or_si128(o, FC_CVT_MASK(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_bgr_to_rgba(__m128i v)
{
    __m128i o;
    o = _mm_and_si128(v, FC_CVT_MASK(0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 2),
                                      FC_CVT_MASK(-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0)));
    o = _mm_or_si128(o, FC_CVT_MASK(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_rgb_to_bgr(__m128i v)
{
    __m128i o = _mm_and_si128(_mm_srli_si128(v, 2),
                              FC_CVT_MASK(-1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(v,
                                      FC_CVT_MASK(0, -1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_rgba_to_bgra(__m128i v)
{
    __m128i o = _mm_and_si128(_mm_srli_si128(v, 2),
                              FC_CVT_MASK(-1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(v,
                                      FC_CVT_MASK(0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_gray_to_rgb(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 1),
                                      FC_CVT_MASK(0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 7),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 8),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_gray_to_rgba(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 1),
                                      FC_CVT_MASK(0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 7),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 8),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 9),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 10),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 11),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0)));
    o = _mm_or_si128(o, FC_CVT_MASK(0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, -1));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_grayalpha_to_gray(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 1),
                                      FC_CVT_MASK(0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 7),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_gray_to_grayalpha(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 7),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0)));
    o = _mm_or_si128(o, FC_CVT_MASK(0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1, 0, -1));
    return o;
}

/* Gray-alpha to RGBA for one 4 pixel block (8 source bytes in the low
 * half, zero padded above). The gray byte of each pixel is expanded by
 * the two permutations above, which also write 255 at the alpha
 * positions; the mask clears those positions and the four shifted
 * alpha bytes (source bytes 1, 3, 5, 7 landing at output bytes 3, 7,
 * 11, 15) are ORed back in. Each alpha mask keeps exactly one byte. */
FC_K_SSE2_FN
static __m128i cvt_perm_grayalpha_to_rgba(__m128i v)
{
    __m128i o = _mm_and_si128(cvt_perm_gray_to_rgba(cvt_perm_grayalpha_to_gray(v)),
                              FC_CVT_MASK(-1, -1, -1, 0, -1, -1, -1, 0, -1, -1, -1, 0, -1, -1, -1, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 8),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1)));
    return o;
}

/* Planar layout for the luma core: bytes 0..7 are the interleaved
 * c0/c1 pairs (c0_0 c1_0 c0_1 c1_1 ...), bytes 8,10,12,14 are
 * c2_0..c2_3 (odd bytes zero), so widening to epi16 puts one pixel's
 * c0/c1 in each madd pair of the low half and one pixel's c2 (paired
 * with a zero word) in each madd pair of the high half. */
FC_K_SSE2_FN
static __m128i cvt_perm_rgb3_planar(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 1),
                                      FC_CVT_MASK(0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 3),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 5),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0)));
    return o;
}

FC_K_SSE2_FN
static __m128i cvt_perm_rgba4_planar(__m128i v)
{
    __m128i o = _mm_and_si128(v, FC_CVT_MASK(-1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_srli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 2),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 4),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0)));
    o = _mm_or_si128(o, _mm_and_si128(_mm_slli_si128(v, 6),
                                      FC_CVT_MASK(0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0)));
    return o;
}
/* clang-format on */

/* pmaddwd: lane j = c0_j*w_c0 + c1_j*w_c1, plus a second pmaddwd for the
 * c2 weight (paired with zero), plus 500, then a scalar /1000 per lane.
 * Products fit epi32 (max total 255500), so the division is exact. */
FC_K_SSE2_FN
static void cvt_luma4_sse2(__m128i planar, int bgr_order, uint8_t *dst)
{
    const __m128i zero = _mm_setzero_si128();
    const int16_t w_c0 = (int16_t)(bgr_order != 0 ? 114 : 299);
    const int16_t w_c2 = (int16_t)(bgr_order != 0 ? 299 : 114);
    const __m128i w01 = _mm_setr_epi16(w_c0, 587, w_c0, 587, w_c0, 587, w_c0, 587);
    const __m128i w2 = _mm_setr_epi16(w_c2, 0, w_c2, 0, w_c2, 0, w_c2, 0);
    __m128i lo = _mm_unpacklo_epi8(planar, zero);
    __m128i hi = _mm_unpackhi_epi8(planar, zero);
    __m128i sum = _mm_add_epi32(_mm_add_epi32(_mm_madd_epi16(lo, w01), _mm_madd_epi16(hi, w2)),
                                _mm_set1_epi32(500));
    uint32_t tmp[4];
    size_t j;
    _mm_storeu_si128((__m128i *)tmp, sum);
    for (j = 0; j < 4u; ++j) {
        dst[j] = (uint8_t)(tmp[j] / 1000u);
    }
}

FC_K_SSE2_FN
void fc_k_rgba_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 3u * i, cvt_perm_rgba_to_rgb(cvt_load_part(src + 4u * i, 16u)), 12u);
        i += 4u;
    }
    fc_k_rgba_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_bgra_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 3u * i, cvt_perm_bgra_to_rgb(cvt_load_part(src + 4u * i, 16u)), 12u);
        i += 4u;
    }
    fc_k_bgra_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_rgb_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 4u * i, cvt_perm_rgb_to_rgba(cvt_load_part(src + 3u * i, 12u)), 16u);
        i += 4u;
    }
    fc_k_rgb_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_bgr_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 4u * i, cvt_perm_bgr_to_rgba(cvt_load_part(src + 3u * i, 12u)), 16u);
        i += 4u;
    }
    fc_k_bgr_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_rgb_to_bgr_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 5u <= count) {
        cvt_store_part(dst + 3u * i, cvt_perm_rgb_to_bgr(cvt_load_part(src + 3u * i, 15u)), 15u);
        i += 5u;
    }
    fc_k_rgb_to_bgr_scalar(src + 3u * i, dst + 3u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_rgba_to_bgra_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 4u * i, cvt_perm_rgba_to_bgra(cvt_load_part(src + 4u * i, 16u)), 16u);
        i += 4u;
    }
    fc_k_rgba_to_bgra_scalar(src + 4u * i, dst + 4u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_gray_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 3u * i, cvt_perm_gray_to_rgb(cvt_load_part(src + i, 4u)), 12u);
        i += 4u;
    }
    fc_k_gray_to_rgb_scalar(src + i, dst + 3u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_gray_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 4u * i, cvt_perm_gray_to_rgba(cvt_load_part(src + i, 4u)), 16u);
        i += 4u;
    }
    fc_k_gray_to_rgba_scalar(src + i, dst + 4u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_gray_to_bgra_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 4u * i, cvt_perm_gray_to_rgba(cvt_load_part(src + i, 4u)), 16u);
        i += 4u;
    }
    fc_k_gray_to_bgra_scalar(src + i, dst + 4u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_rgb3_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_luma4_sse2(cvt_perm_rgb3_planar(cvt_load_part(src + 3u * i, 12u)), bgr_order, dst + i);
        i += 4u;
    }
    fc_k_rgb3_to_gray_scalar(src + 3u * i, dst + i, count - i, bgr_order);
}

FC_K_SSE2_FN
void fc_k_rgba4_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_luma4_sse2(cvt_perm_rgba4_planar(cvt_load_part(src + 4u * i, 16u)), bgr_order, dst + i);
        i += 4u;
    }
    fc_k_rgba4_to_gray_scalar(src + 4u * i, dst + i, count - i, bgr_order);
}

FC_K_SSE2_FN
void fc_k_grayalpha_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 8u <= count) {
        cvt_store_part(dst + i, cvt_perm_grayalpha_to_gray(cvt_load_part(src + 2u * i, 16u)), 8u);
        i += 8u;
    }
    fc_k_grayalpha_to_gray_scalar(src + 2u * i, dst + i, count - i);
}

FC_K_SSE2_FN
void fc_k_gray_to_grayalpha_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 8u <= count) {
        cvt_store_part(dst + 2u * i, cvt_perm_gray_to_grayalpha(cvt_load_part(src + i, 8u)), 16u);
        i += 8u;
    }
    fc_k_gray_to_grayalpha_scalar(src + i, dst + 2u * i, count - i);
}

/* Luma goes through cvt_luma4_sse2 into a stack block, then each
 * (luma, alpha) pair is packed scalar-wise from the same source bytes
 * the permutation read. The packed bytes are exactly the scalar
 * kernel's. */
FC_K_SSE2_FN
void fc_k_rgba4_to_grayalpha_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i = 0;
    while (i + 4u <= count) {
        uint8_t luma[4];
        size_t j;
        cvt_luma4_sse2(cvt_perm_rgba4_planar(cvt_load_part(src + 4u * i, 16u)), bgr_order, luma);
        for (j = 0; j < 4u; ++j) {
            dst[2u * (i + j) + 0u] = luma[j];
            dst[2u * (i + j) + 1u] = src[4u * (i + j) + 3u];
        }
        i += 4u;
    }
    fc_k_rgba4_to_grayalpha_scalar(src + 4u * i, dst + 2u * i, count - i, bgr_order);
}

FC_K_SSE2_FN
void fc_k_grayalpha_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 4u <= count) {
        cvt_store_part(dst + 4u * i, cvt_perm_grayalpha_to_rgba(cvt_load_part(src + 2u * i, 8u)), 16u);
        i += 4u;
    }
    fc_k_grayalpha_to_rgba_scalar(src + 2u * i, dst + 4u * i, count - i);
}

FC_K_SSE2_FN
void fc_k_fill_pixels_sse2(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    size_t i = 0;
    if (channels == 1u) {
        const __m128i pat = _mm_set1_epi8((char)pixel[0]);
        while (i + 16u <= count) {
            _mm_storeu_si128((__m128i *)(dst + i), pat);
            i += 16u;
        }
    } else if (channels == 2u) {
        const uint16_t p16 = (uint16_t)((uint16_t)pixel[0] | (uint16_t)((uint16_t)pixel[1] << 8));
        const __m128i pat = _mm_set1_epi16((int16_t)p16);
        while (i + 8u <= count) {
            _mm_storeu_si128((__m128i *)(dst + 2u * i), pat);
            i += 8u;
        }
    } else if (channels == 3u) {
        const __m128i pat0 =
            _mm_setr_epi8((char)pixel[0], (char)pixel[1], (char)pixel[2], (char)pixel[0],
                          (char)pixel[1], (char)pixel[2], (char)pixel[0], (char)pixel[1],
                          (char)pixel[2], (char)pixel[0], (char)pixel[1], (char)pixel[2],
                          (char)pixel[0], (char)pixel[1], (char)pixel[2], (char)pixel[0]);
        const __m128i pat1 =
            _mm_setr_epi8((char)pixel[1], (char)pixel[2], (char)pixel[0], (char)pixel[1],
                          (char)pixel[2], (char)pixel[0], (char)pixel[1], (char)pixel[2],
                          (char)pixel[0], (char)pixel[1], (char)pixel[2], (char)pixel[0],
                          (char)pixel[1], (char)pixel[2], (char)pixel[0], (char)pixel[1]);
        const __m128i pat2 =
            _mm_setr_epi8((char)pixel[2], (char)pixel[0], (char)pixel[1], (char)pixel[2],
                          (char)pixel[0], (char)pixel[1], (char)pixel[2], (char)pixel[0],
                          (char)pixel[1], (char)pixel[2], (char)pixel[0], (char)pixel[1],
                          (char)pixel[2], (char)pixel[0], (char)pixel[1], (char)pixel[2]);
        while (i + 16u <= count) {
            _mm_storeu_si128((__m128i *)(dst + 3u * i), pat0);
            _mm_storeu_si128((__m128i *)(dst + 3u * i + 16u), pat1);
            _mm_storeu_si128((__m128i *)(dst + 3u * i + 32u), pat2);
            i += 16u;
        }
    } else if (channels == 4u) {
        const uint32_t p32 = (uint32_t)pixel[0] | ((uint32_t)pixel[1] << 8) |
                             ((uint32_t)pixel[2] << 16) | ((uint32_t)pixel[3] << 24);
        const __m128i pat = _mm_set1_epi32((int32_t)p32);
        while (i + 4u <= count) {
            _mm_storeu_si128((__m128i *)(dst + 4u * i), pat);
            i += 4u;
        }
    }
    if (channels >= 1u && channels <= 4u) {
        fc_k_fill_pixels_scalar(dst + i * channels, count - i, channels, pixel);
    }
}

#else /* non-x86: keep the symbols, fall back to scalar */
void fc_k_rgba_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_rgba_scalar(src, dst, count);
}
void fc_k_bgra_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgra_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_bgr_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_bgr_scalar(src, dst, count);
}
void fc_k_bgr_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgr_to_rgba_scalar(src, dst, count);
}
void fc_k_rgba_to_bgra_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_bgra_scalar(src, dst, count);
}
void fc_k_gray_to_rgb_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgb_scalar(src, dst, count);
}
void fc_k_gray_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgba_scalar(src, dst, count);
}
void fc_k_gray_to_bgra_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_bgra_scalar(src, dst, count);
}
void fc_k_rgb3_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgb3_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_rgba4_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_gray_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_gray_scalar(src, dst, count);
}
void fc_k_gray_to_grayalpha_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_grayalpha_scalar(src, dst, count);
}
void fc_k_rgba4_to_grayalpha_sse2(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_rgba_sse2(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_rgba_scalar(src, dst, count);
}
void fc_k_fill_pixels_sse2(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    fc_k_fill_pixels_scalar(dst, count, channels, pixel);
}
#endif
