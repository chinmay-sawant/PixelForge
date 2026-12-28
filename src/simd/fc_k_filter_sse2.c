#include "fc_k_filter.h"
#include <stdint.h>

#if defined(__SSE2__)

#include <emmintrin.h>
#include <math.h>
#include <string.h>

/* SSE2 backends (SSE2 instructions only: no pshufb/SSSE3, no SSE4.1
 * widening converts). Remainder/tail handling is scalar in every
 * kernel. Loads never read past the end of a row/plane: vector chunks
 * are only issued where the whole chunk (plus/minus the tap offsets
 * used) lies inside the plane.
 *
 * Box H: for radius <= 16 the middle region uses vector epi32 prefix
 * differences (two prefix loads and one subtract per chunk); the edges
 * (and the middle tail) use the scalar prefix-sum formula. radius > 16
 * or a NULL scratch delegates the whole row to the scalar backend.
 * Box V: sliding column sums are accumulated whole rows at a time in
 * epi32 lanes; the per-lane division by count is scalar (no vector
 * integer divide in SSE2). Initial sums add rows in epi32 lanes for
 * full chunks and stay scalar for the multiply rows (no PMULLD in
 * SSE2) and the tail.
 * Gaussian: mul+add over taps (no FMA in SSE2), two chunks per weight
 * broadcast; edges/tails scalar.
 * Sobel: int16 gx/gy lanes, then the scalar sqrt/clamp per pixel. */

static size_t clamp_index(int64_t v, size_t dim)
{
    if (dim == 0u) {
        return 0u;
    }
    if (v < 0) {
        return 0u;
    }
    if (v >= (int64_t)dim) {
        return dim - 1u;
    }
    return (size_t)v;
}

static __m128i widen_u8x4_to_epi32(const uint8_t *p)
{
    uint32_t word = 0u;
    __m128i zero = _mm_setzero_si128();
    __m128i b;
    __m128i wide16;
    /* Exactly the 4-byte word being widened. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(&word, p, sizeof(word));
    b = _mm_cvtsi32_si128((int)word);
    wide16 = _mm_unpacklo_epi8(b, zero);
    return _mm_unpacklo_epi16(wide16, zero);
}

static void box_v_init_col_sums(const uint8_t *src, size_t width, size_t height,
                                uint32_t radius, uint32_t *scratch)
{
    /* Every element is assigned below before any read, so the old zero
     * pass was dead. The repeated row adds run in epi32 lanes for full
     * chunks; each lane adds rows in ascending t order, as scalar. The
     * multiply rows (top_mult, extra, and the height == 1 count row)
     * stay scalar because SSE2 has no epi32 multiply. */
    size_t x = 0u;
    size_t t = 0u;
    size_t vec_cols = 0u;

    if (width == 0u || height == 0u) {
        return;
    }
    vec_cols = (width / 4u) * 4u;
    if (height == 1u) {
        uint64_t count = 2u * (uint64_t)radius + 1u;

        for (x = 0u; x < width; x++) {
            scratch[x] = (uint32_t)(count * (uint64_t)src[x]);
        }
        return;
    }
    {
        uint64_t top_mult = (uint64_t)radius + 1u;
        size_t last_included =
            (uint64_t)radius < (uint64_t)(height - 1u) ? (size_t)radius : height - 1u;

        for (x = 0u; x < width; x++) {
            scratch[x] = (uint32_t)(top_mult * (uint64_t)src[x]);
        }
        for (t = 1u; t <= last_included; t++) {
            const uint8_t *row = src + t * width;

            for (x = 0u; x < vec_cols; x += 4u) {
                __m128i sums = _mm_loadu_si128((const __m128i *)(scratch + x));
                sums = _mm_add_epi32(sums, widen_u8x4_to_epi32(row + x));
                _mm_storeu_si128((__m128i *)(scratch + x), sums);
            }
            for (; x < width; x++) {
                scratch[x] += (uint32_t)row[x];
            }
        }
        if ((uint64_t)radius >= (uint64_t)(height - 1u)) {
            uint64_t extra = (uint64_t)radius - (uint64_t)(height - 1u);
            const uint8_t *row = src + (height - 1u) * width;

            if (extra != 0u) {
                for (x = 0u; x < width; x++) {
                    scratch[x] += (uint32_t)(extra * (uint64_t)row[x]);
                }
            }
        }
    }
}

static uint8_t box_h_prefix_pixel(const uint8_t *src, size_t width, uint32_t radius,
                                  const uint32_t *prefix, size_t x)
{
    uint64_t count = 2u * (uint64_t)radius + 1u;
    int64_t rad = (int64_t)radius;
    int64_t w = (int64_t)width;
    int64_t lo = (int64_t)x - rad;
    int64_t hi = (int64_t)x + rad;
    int64_t lo_c = lo < 0 ? 0 : lo;
    int64_t hi_c = hi > w - 1 ? w - 1 : hi;
    uint64_t sum = (uint64_t)(prefix[(size_t)hi_c + 1u] - prefix[(size_t)lo_c]);
    if (lo < 0) {
        sum += (uint64_t)(-lo) * (uint64_t)src[0];
    }
    if (hi >= w) {
        sum += (uint64_t)(hi - (w - 1)) * (uint64_t)src[width - 1u];
    }
    return (uint8_t)((sum + count / 2u) / count);
}

void fc_k_box_h_plane_sse2(const uint8_t *src, uint8_t *dst, size_t width,
                           uint32_t radius, uint32_t *scratch)
{
    size_t x = 0u;

    if (src == NULL || dst == NULL || width == 0u) {
        return;
    }
    if (radius == 0u) {
        /* Identity copy of the width-byte row (kernel contract). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst, src, width);
        return;
    }
    if (scratch == NULL || radius > 16u) {
        fc_k_box_h_plane_scalar(src, dst, width, radius, scratch);
        return;
    }
    scratch[0] = 0u;
    for (x = 0u; x < width; x++) {
        scratch[x + 1u] = scratch[x] + (uint32_t)src[x];
    }
    {
        size_t rad = (size_t)radius;
        size_t mid_begin = rad;
        size_t mid_end = width > 2u * rad ? width - rad : mid_begin;
        uint64_t count = 2u * (uint64_t)radius + 1u;

        for (x = 0u; x < mid_begin && x < width; x++) {
            dst[x] = box_h_prefix_pixel(src, width, radius, scratch, x);
        }
        x = mid_begin;
        /* Prefix difference per lane: P[x+i+rad+1] - P[x+i-rad] is the
           exact window sum (epi32 subtraction wraps modulo 2^32 exactly
           as the uint32_t scalar prefix difference; the sum itself is
           at most 33*255 under the radius <= 16 gate above). Loads stay
           within scratch[0..width]: the chunk lies in the middle, so
           x+3 < width-rad bounds both prefix indices. The half add and
           the scalar division are the old expressions. */
        while (x < mid_end && mid_end - x >= 4u) {
            __m128i hi_pref = _mm_loadu_si128((const __m128i *)(scratch + x + rad + 1u));
            __m128i lo_pref = _mm_loadu_si128((const __m128i *)(scratch + x - rad));
            __m128i sums = _mm_sub_epi32(hi_pref, lo_pref);
            uint32_t vals[4];
            size_t i = 0u;

            sums = _mm_add_epi32(sums, _mm_set1_epi32((int)(count / 2u)));
            _mm_storeu_si128((__m128i *)vals, sums);
            for (i = 0u; i < 4u; i++) {
                dst[x + i] = (uint8_t)((uint64_t)vals[i] / count);
            }
            x += 4u;
        }
        for (; x < width; x++) {
            dst[x] = box_h_prefix_pixel(src, width, radius, scratch, x);
        }
    }
}

void fc_k_box_v_plane_sse2(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                           uint32_t radius, uint32_t *scratch)
{
    size_t x = 0u;
    size_t y = 0u;

    if (src == NULL || dst == NULL || width == 0u || height == 0u) {
        return;
    }
    if (radius == 0u) {
        /* Identity copy of the width*height plane (kernel contract). */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst, src, width * height);
        return;
    }
    if (scratch == NULL) {
        fc_k_box_v_plane_scalar(src, dst, width, height, radius, NULL);
        return;
    }
    box_v_init_col_sums(src, width, height, radius, scratch);
    {
        uint64_t count = 2u * (uint64_t)radius + 1u;
        uint64_t half = count / 2u;
        int64_t rad = (int64_t)radius;
        size_t vec_cols = (width / 4u) * 4u;

        for (y = 0u; y < height; y++) {
            uint8_t *drow = dst + y * width;
            int has_next = y + 1u < height;
            size_t enter = 0u;
            size_t leave = 0u;
            const uint8_t *erow = NULL;
            const uint8_t *lrow = NULL;
            if (has_next) {
                enter = clamp_index((int64_t)y + rad + 1, height);
                leave = clamp_index((int64_t)y - rad, height);
                erow = src + enter * width;
                lrow = src + leave * width;
            }
            for (x = 0u; x < vec_cols; x += 4u) {
                __m128i sums = _mm_loadu_si128((const __m128i *)(scratch + x));
                uint32_t vals[4];
                size_t i = 0u;
                _mm_storeu_si128((__m128i *)vals, sums);
                for (i = 0u; i < 4u; i++) {
                    drow[x + i] = (uint8_t)(((uint64_t)vals[i] + half) / count);
                }
                if (has_next) {
                    sums = _mm_add_epi32(sums, widen_u8x4_to_epi32(erow + x));
                    sums = _mm_sub_epi32(sums, widen_u8x4_to_epi32(lrow + x));
                    _mm_storeu_si128((__m128i *)(scratch + x), sums);
                }
            }
            for (; x < width; x++) {
                drow[x] = (uint8_t)(((uint64_t)scratch[x] + half) / count);
                if (has_next) {
                    scratch[x] = scratch[x] + (uint32_t)erow[x] - (uint32_t)lrow[x];
                }
            }
        }
    }
}

static float gauss_h_pixel(const float *src, size_t width, const float *weights,
                           size_t kernel_len, size_t x)
{
    int64_t centre = (int64_t)(kernel_len / 2u);
    float acc = 0.0f;
    size_t k = 0u;
    for (k = 0u; k < kernel_len; k++) {
        size_t xs = clamp_index((int64_t)x + (int64_t)k - centre, width);
        acc += weights[k] * src[xs];
    }
    return acc;
}

static float gauss_v_pixel(const float *src, size_t width, size_t height,
                           const float *weights, size_t kernel_len, size_t x, size_t y)
{
    int64_t centre = (int64_t)(kernel_len / 2u);
    float acc = 0.0f;
    size_t k = 0u;
    for (k = 0u; k < kernel_len; k++) {
        size_t ys = clamp_index((int64_t)y + (int64_t)k - centre, height);
        acc += weights[k] * src[ys * width + x];
    }
    return acc;
}

void fc_k_gauss_h_plane_sse2(const float *src, float *dst, size_t width,
                             const float *weights, size_t kernel_len)
{
    size_t x = 0u;

    if (src == NULL || dst == NULL || weights == NULL || width == 0u || kernel_len == 0u) {
        return;
    }
    {
        size_t left_off = kernel_len / 2u;
        size_t right_off = kernel_len - 1u - left_off;
        size_t mid_begin = left_off;
        size_t mid_end = width > right_off ? width - right_off : mid_begin;

        for (x = 0u; x < mid_begin && x < width; x++) {
            dst[x] = gauss_h_pixel(src, width, weights, kernel_len, x);
        }
        x = mid_begin;
        /* Two chunks share each weight broadcast. Each accumulator
           still adds taps in ascending k order, mul+add unchanged. */
        while (x < mid_end && mid_end - x >= 8u) {
            __m128 acc0 = _mm_setzero_ps();
            __m128 acc1 = _mm_setzero_ps();
            size_t k = 0u;

            for (k = 0u; k < kernel_len; k++) {
                __m128 w = _mm_set1_ps(weights[k]);
                acc0 = _mm_add_ps(
                    acc0, _mm_mul_ps(w, _mm_loadu_ps(src + (x - left_off) + k)));
                acc1 = _mm_add_ps(
                    acc1, _mm_mul_ps(w, _mm_loadu_ps(src + (x + 4u - left_off) + k)));
            }
            _mm_storeu_ps(dst + x, acc0);
            _mm_storeu_ps(dst + x + 4u, acc1);
            x += 8u;
        }
        while (x < mid_end && mid_end - x >= 4u) {
            __m128 acc = _mm_setzero_ps();
            size_t k = 0u;
            for (k = 0u; k < kernel_len; k++) {
                const float *p = src + (x - left_off) + k;
                __m128 w = _mm_set1_ps(weights[k]);
                acc = _mm_add_ps(acc, _mm_mul_ps(w, _mm_loadu_ps(p)));
            }
            _mm_storeu_ps(dst + x, acc);
            x += 4u;
        }
        for (; x < width; x++) {
            dst[x] = gauss_h_pixel(src, width, weights, kernel_len, x);
        }
    }
}

void fc_k_gauss_v_plane_sse2(const float *src, float *dst, size_t width, size_t height,
                             const float *weights, size_t kernel_len, float *scratch_row)
{
    size_t x = 0u;
    size_t y = 0u;

    (void)scratch_row;
    if (src == NULL || dst == NULL || weights == NULL || width == 0u || height == 0u ||
        kernel_len == 0u) {
        return;
    }
    {
        size_t top_off = kernel_len / 2u;
        size_t bot_off = kernel_len - 1u - top_off;
        for (y = 0u; y < height; y++) {
            float *drow = dst + y * width;
            int middle_row = y >= top_off && height > bot_off && y < height - bot_off;
            if (!middle_row) {
                for (x = 0u; x < width; x++) {
                    drow[x] = gauss_v_pixel(src, width, height, weights, kernel_len, x, y);
                }
                continue;
            }
            x = 0u;
            while (width - x >= 8u) {
                __m128 acc0 = _mm_setzero_ps();
                __m128 acc1 = _mm_setzero_ps();
                size_t k = 0u;
                /* Tap rows advance one source row per tap; the bumped
                 * pointer visits the same addresses as ys * width + x. */
                const float *p = src + (y - top_off) * width + x;

                for (k = 0u; k < kernel_len; k++) {
                    __m128 w = _mm_set1_ps(weights[k]);
                    acc0 = _mm_add_ps(acc0, _mm_mul_ps(w, _mm_loadu_ps(p)));
                    acc1 = _mm_add_ps(acc1, _mm_mul_ps(w, _mm_loadu_ps(p + 4u)));
                    if (k + 1u < kernel_len) {
                        p += width;
                    }
                }
                _mm_storeu_ps(drow + x, acc0);
                _mm_storeu_ps(drow + x + 4u, acc1);
                x += 8u;
            }
            while (width - x >= 4u) {
                __m128 acc = _mm_setzero_ps();
                size_t k = 0u;
                const float *p = src + (y - top_off) * width + x;
                for (k = 0u; k < kernel_len; k++) {
                    __m128 w = _mm_set1_ps(weights[k]);
                    acc = _mm_add_ps(acc, _mm_mul_ps(w, _mm_loadu_ps(p)));
                    if (k + 1u < kernel_len) {
                        p += width;
                    }
                }
                _mm_storeu_ps(drow + x, acc);
                x += 4u;
            }
            for (; x < width; x++) {
                drow[x] = gauss_v_pixel(src, width, height, weights, kernel_len, x, y);
            }
        }
    }
}

static uint8_t sobel_magnitude(int gx, int gy)
{
    double mag = sqrt((double)(gx * gx + gy * gy));
    if (isnan(mag) || mag <= 0.0) {
        return 0u;
    }
    if (mag >= 255.0) {
        return 255u;
    }
    return (uint8_t)floor(mag + 0.5);
}

static uint8_t sobel_pixel(const uint8_t *gray, size_t width, size_t height, size_t x, size_t y)
{
    size_t xm = x > 0u ? x - 1u : 0u;
    size_t xp = x + 1u < width ? x + 1u : width - 1u;
    size_t ym = y > 0u ? y - 1u : 0u;
    size_t yp = y + 1u < height ? y + 1u : height - 1u;
    int tl = (int)gray[ym * width + xm];
    int tc = (int)gray[ym * width + x];
    int tr = (int)gray[ym * width + xp];
    int ml = (int)gray[y * width + xm];
    int mr = (int)gray[y * width + xp];
    int bl = (int)gray[yp * width + xm];
    int bc = (int)gray[yp * width + x];
    int br = (int)gray[yp * width + xp];
    int gx = -tl - 2 * ml - bl + tr + 2 * mr + br;
    int gy = -tl - 2 * tc - tr + bl + 2 * bc + br;
    return sobel_magnitude(gx, gy);
}

static __m128i widen_u8x8_to_epi16(const uint8_t *p)
{
    __m128i b = _mm_loadl_epi64((const __m128i *)p);
    return _mm_unpacklo_epi8(b, _mm_setzero_si128());
}

void fc_k_sobel_plane_sse2(const uint8_t *gray, uint8_t *dst, size_t width, size_t height)
{
    size_t x = 0u;
    size_t y = 0u;

    if (gray == NULL || dst == NULL || width == 0u || height == 0u) {
        return;
    }
    for (y = 0u; y < height; y++) {
        size_t ym = y > 0u ? y - 1u : 0u;
        size_t yp = y + 1u < height ? y + 1u : height - 1u;
        const uint8_t *trow = gray + ym * width;
        const uint8_t *mrow = gray + y * width;
        const uint8_t *brow = gray + yp * width;
        uint8_t *drow = dst + y * width;
        size_t vec_end = width > 1u ? width - 1u : 1u;

        drow[0] = sobel_pixel(gray, width, height, 0u, y);
        x = 1u;
        while (x < vec_end && vec_end - x >= 8u) {
            __m128i tl = widen_u8x8_to_epi16(trow + x - 1u);
            __m128i tc = widen_u8x8_to_epi16(trow + x);
            __m128i tr = widen_u8x8_to_epi16(trow + x + 1u);
            __m128i ml = widen_u8x8_to_epi16(mrow + x - 1u);
            __m128i mr = widen_u8x8_to_epi16(mrow + x + 1u);
            __m128i bl = widen_u8x8_to_epi16(brow + x - 1u);
            __m128i bc = widen_u8x8_to_epi16(brow + x);
            __m128i br = widen_u8x8_to_epi16(brow + x + 1u);
            __m128i gx = _mm_add_epi16(tr, _mm_add_epi16(mr, mr));
            __m128i gy;
            int16_t gxa[8];
            int16_t gya[8];
            size_t i = 0u;
            gx = _mm_add_epi16(gx, br);
            gx = _mm_sub_epi16(gx, tl);
            gx = _mm_sub_epi16(gx, _mm_add_epi16(ml, ml));
            gx = _mm_sub_epi16(gx, bl);
            gy = _mm_add_epi16(bl, _mm_add_epi16(bc, bc));
            gy = _mm_add_epi16(gy, br);
            gy = _mm_sub_epi16(gy, tl);
            gy = _mm_sub_epi16(gy, _mm_add_epi16(tc, tc));
            gy = _mm_sub_epi16(gy, tr);
            _mm_storeu_si128((__m128i *)gxa, gx);
            _mm_storeu_si128((__m128i *)gya, gy);
            for (i = 0u; i < 8u; i++) {
                drow[x + i] = sobel_magnitude((int)gxa[i], (int)gya[i]);
            }
            x += 8u;
        }
        for (; x < vec_end; x++) {
            drow[x] = sobel_pixel(gray, width, height, x, y);
        }
        if (width > 1u) {
            drow[width - 1u] = sobel_pixel(gray, width, height, width - 1u, y);
        }
    }
}

#else /* no SSE2: delegate to scalar so the symbols always link */

void fc_k_box_h_plane_sse2(const uint8_t *src, uint8_t *dst, size_t width,
                           uint32_t radius, uint32_t *scratch)
{
    fc_k_box_h_plane_scalar(src, dst, width, radius, scratch);
}

void fc_k_box_v_plane_sse2(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                           uint32_t radius, uint32_t *scratch)
{
    fc_k_box_v_plane_scalar(src, dst, width, height, radius, scratch);
}

void fc_k_gauss_h_plane_sse2(const float *src, float *dst, size_t width,
                             const float *weights, size_t kernel_len)
{
    fc_k_gauss_h_plane_scalar(src, dst, width, weights, kernel_len);
}

void fc_k_gauss_v_plane_sse2(const float *src, float *dst, size_t width, size_t height,
                             const float *weights, size_t kernel_len, float *scratch_row)
{
    fc_k_gauss_v_plane_scalar(src, dst, width, height, weights, kernel_len, scratch_row);
}

void fc_k_sobel_plane_sse2(const uint8_t *gray, uint8_t *dst, size_t width, size_t height)
{
    fc_k_sobel_plane_scalar(gray, dst, width, height);
}

#endif
