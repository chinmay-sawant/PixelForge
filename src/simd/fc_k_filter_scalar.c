#include "fc_k_filter.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* Scalar reference backends.
 *
 * Box H uses per-row prefix sums (uint32 scratch), box V uses sliding
 * width column sums with the same clamped-window update, gaussian is a
 * direct float tap sum, and Sobel is exact integer gx/gy followed by a
 * double sqrt. With a NULL scratch the box kernels fall back to direct
 * clamped tap sums (same result, slower). Edge replication everywhere.
 */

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

static uint8_t box_round(uint64_t sum, uint64_t count)
{
    return (uint8_t)((sum + count / 2u) / count);
}

/* Column sums for output row y = 0: sum over k in [-radius, radius] of
 * src[clamp(k, 0, height-1)][x], aggregated by distinct row so the
 * initialisation costs O(min(radius, height) * width) adds. */
static void box_v_init_col_sums(const uint8_t *src, size_t width, size_t height,
                                uint32_t radius, uint32_t *scratch)
{
    /* Per-element operations are independent across x and unchanged;
     * sequential pointers replace the indexed loops. */
    {
        uint32_t *sp = scratch;
        uint32_t *se = scratch + width;
        for (; sp < se; sp++) {
            *sp = 0u;
        }
    }
    if (width == 0u || height == 0u) {
        return;
    }
    if (height == 1u) {
        uint64_t count = 2u * (uint64_t)radius + 1u;
        uint32_t *sp = scratch;
        uint32_t *se = scratch + width;
        const uint8_t *bp = src;
        for (; sp < se; sp++, bp++) {
            *sp = (uint32_t)(count * (uint64_t)*bp);
        }
        return;
    }
    {
        uint64_t top_mult = (uint64_t)radius + 1u;
        size_t last_included =
            (uint64_t)radius < (uint64_t)(height - 1u) ? (size_t)radius : height - 1u;

        {
            uint32_t *sp = scratch;
            uint32_t *se = scratch + width;
            const uint8_t *bp = src;
            for (; sp < se; sp++, bp++) {
                *sp = (uint32_t)(top_mult * (uint64_t)*bp);
            }
        }
        for (size_t t = 1u; t <= last_included; t++) {
            const uint8_t *row = src + t * width;
            uint32_t *sp = scratch;
            uint32_t *se = scratch + width;
            const uint8_t *bp = row;
            for (; sp < se; sp++, bp++) {
                *sp += (uint32_t)*bp;
            }
        }
        if ((uint64_t)radius >= (uint64_t)(height - 1u)) {
            /* Last row's multiplicity is radius-height+2 in total; one
             * copy was added above, so add the clamped extras. */
            uint64_t extra = (uint64_t)radius - (uint64_t)(height - 1u);
            const uint8_t *row = src + (height - 1u) * width;
            if (extra != 0u) {
                uint32_t *sp = scratch;
                uint32_t *se = scratch + width;
                const uint8_t *bp = row;
                for (; sp < se; sp++, bp++) {
                    *sp += (uint32_t)(extra * (uint64_t)*bp);
                }
            }
        }
    }
}

void fc_k_box_h_plane_scalar(const uint8_t *src, uint8_t *dst, size_t width,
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
    if (scratch == NULL) {
        uint64_t count = 2u * (uint64_t)radius + 1u;
        int64_t rad = (int64_t)radius;
        for (x = 0u; x < width; x++) {
            uint64_t sum = 0u;
            int64_t k = 0;
            for (k = -rad; k <= rad; k++) {
                sum += (uint64_t)src[clamp_index((int64_t)x + k, width)];
            }
            dst[x] = box_round(sum, count);
        }
        return;
    }
    scratch[0] = 0u;
    {
        /* Same prefix sums in the same order; sequential pointers. */
        uint32_t *sp = scratch + 1;
        uint32_t *se = scratch + width + 1u;
        const uint8_t *bp = src;
        uint32_t run = 0u;
        for (; sp < se; sp++, bp++) {
            run += (uint32_t)*bp;
            *sp = run;
        }
    }
    {
        uint64_t count = 2u * (uint64_t)radius + 1u;
        int64_t rad = (int64_t)radius;
        int64_t w = (int64_t)width;
        uint64_t first = (uint64_t)src[0];
        uint64_t last = (uint64_t)src[width - 1u];
        for (x = 0u; x < width; x++) {
            int64_t lo = (int64_t)x - rad;
            int64_t hi = (int64_t)x + rad;
            int64_t lo_c = lo < 0 ? 0 : lo;
            int64_t hi_c = hi > w - 1 ? w - 1 : hi;
            uint64_t sum = (uint64_t)(scratch[(size_t)hi_c + 1u] - scratch[(size_t)lo_c]);
            if (lo < 0) {
                sum += (uint64_t)(-lo) * first;
            }
            if (hi >= w) {
                sum += (uint64_t)(hi - (w - 1)) * last;
            }
            dst[x] = box_round(sum, count);
        }
    }
}

void fc_k_box_v_plane_scalar(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                             uint32_t radius, uint32_t *scratch)
{
    size_t x;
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
        uint64_t count = 2u * (uint64_t)radius + 1u;
        int64_t rad = (int64_t)radius;
        for (y = 0u; y < height; y++) {
            for (x = 0u; x < width; x++) {
                uint64_t sum = 0u;
                int64_t k = 0;
                for (k = -rad; k <= rad; k++) {
                    size_t yy = clamp_index((int64_t)y + k, height);
                    sum += (uint64_t)src[yy * width + x];
                }
                dst[y * width + x] = box_round(sum, count);
            }
        }
        return;
    }
    box_v_init_col_sums(src, width, height, radius, scratch);
    {
        uint64_t count = 2u * (uint64_t)radius + 1u;
        uint64_t half = count / 2u;
        int64_t rad = (int64_t)radius;
        for (y = 0u; y < height; y++) {
            /* Same divisions and column-sum updates in the same order;
             * sequential pointers replace the indexed loops. The integer
             * division (sum + count/2) / count is kept exact (no float
             * reciprocal), per the rounding contract. */
            uint8_t *dp = dst + y * width;
            uint8_t *de = dp + width;
            const uint32_t *sp = scratch;
            for (; dp < de; dp++, sp++) {
                *dp = (uint8_t)(((uint64_t)*sp + half) / count);
            }
            if (y + 1u < height) {
                size_t enter = clamp_index((int64_t)y + rad + 1, height);
                size_t leave = clamp_index((int64_t)y - rad, height);
                const uint8_t *ep = src + enter * width;
                const uint8_t *lp = src + leave * width;
                const uint8_t *ee = ep + width;
                uint32_t *wp = scratch;
                for (; ep < ee; ep++, lp++, wp++) {
                    *wp = *wp + (uint32_t)*ep - (uint32_t)*lp;
                }
            }
        }
    }
}

void fc_k_gauss_h_plane_scalar(const float *src, float *dst, size_t width,
                               const float *weights, size_t kernel_len)
{
    if (src == NULL || dst == NULL || weights == NULL || width == 0u || kernel_len == 0u) {
        return;
    }
    {
        /* Interior pixels need no clamp (every tap index is in range by
         * construction); edge pixels keep the clamped loop. Tap order and
         * float operations are unchanged in both. */
        int64_t centre = (int64_t)(kernel_len / 2u);
        int64_t w = (int64_t)width;
        int64_t x_lo = centre;
        int64_t x_hi = w - ((int64_t)kernel_len - 1 - centre);
        int64_t x = 0;
        for (; x < x_lo && x < w; x++) {
            float acc = 0.0f;
            for (size_t k = 0u; k < kernel_len; k++) {
                size_t xs = clamp_index(x + (int64_t)k - centre, width);
                acc += weights[k] * src[xs];
            }
            dst[(size_t)x] = acc;
        }
        for (; x < x_hi && x < w; x++) {
            float acc = 0.0f;
            const float *tap_src = src + (size_t)(x - centre);
            for (size_t k = 0u; k < kernel_len; k++) {
                acc += weights[k] * tap_src[k];
            }
            dst[(size_t)x] = acc;
        }
        for (; x < w; x++) {
            float acc = 0.0f;
            for (size_t k = 0u; k < kernel_len; k++) {
                size_t xs = clamp_index(x + (int64_t)k - centre, width);
                acc += weights[k] * src[xs];
            }
            dst[(size_t)x] = acc;
        }
    }
}

void fc_k_gauss_v_plane_scalar(const float *src, float *dst, size_t width, size_t height,
                               const float *weights, size_t kernel_len, float *scratch_row)
{
    if (src == NULL || dst == NULL || weights == NULL || width == 0u || height == 0u ||
        kernel_len == 0u) {
        return;
    }
    {
        /* The clamped source row for tap k depends only on y, so resolve
         * the row pointers once per output row (stack-capped; longer
         * kernels keep the per-pixel clamp loop). Same tap order and
         * float operations. */
        int64_t centre = (int64_t)(kernel_len / 2u);
        int use_rows = kernel_len <= 256u;
        for (size_t y = 0u; y < height; y++) {
            float *orow = scratch_row != NULL ? scratch_row : dst + y * width;
            if (use_rows) {
                const float *rows[256];
                for (size_t k = 0u; k < kernel_len; k++) {
                    size_t ys = clamp_index((int64_t)y + (int64_t)k - centre, height);
                    rows[k] = src + ys * width;
                }
                /* Tap-major accumulation: each output element still
                 * starts at 0.0f and adds weights[k] * rows[k][x] in
                 * ascending k order, so every partial sum is the same
                 * float as the per-pixel loop had; only the traversal
                 * order changes, streaming one source row at a time
                 * through sequential pointers instead of gathering one
                 * column per pixel. */
                {
                    float *op = orow;
                    float *oe = orow + width;
                    for (; op < oe; op++) {
                        *op = 0.0f;
                    }
                    for (size_t k = 0u; k < kernel_len; k++) {
                        const float *rp = rows[k];
                        const float *re = rp + width;
                        float w = weights[k];
                        float *wp = orow;
                        for (; rp < re; rp++, wp++) {
                            *wp += w * *rp;
                        }
                    }
                }
            } else {
                for (size_t x = 0u; x < width; x++) {
                    float acc = 0.0f;
                    for (size_t k = 0u; k < kernel_len; k++) {
                        size_t ys = clamp_index((int64_t)y + (int64_t)k - centre, height);
                        acc += weights[k] * src[ys * width + x];
                    }
                    orow[x] = acc;
                }
            }
            if (scratch_row != NULL) {
                /* scratch_row holds width floats; dst row stays in plane. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(dst + y * width, scratch_row, width * sizeof(float));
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

/* Row bases are hoisted by the caller (ym/y/yp row offsets are the same
 * for every x in the row); neighbour indices and integer math unchanged. */
static uint8_t sobel_pixel(const uint8_t *gray, size_t top_off, size_t mid_off, size_t bot_off,
                           size_t x, size_t xm, size_t xp)
{
    int tl = (int)gray[top_off + xm];
    int tc = (int)gray[top_off + x];
    int tr = (int)gray[top_off + xp];
    int ml = (int)gray[mid_off + xm];
    int mr = (int)gray[mid_off + xp];
    int bl = (int)gray[bot_off + xm];
    int bc = (int)gray[bot_off + x];
    int br = (int)gray[bot_off + xp];
    int gx = -tl - 2 * ml - bl + tr + 2 * mr + br;
    int gy = -tl - 2 * tc - tr + bl + 2 * bc + br;
    return sobel_magnitude(gx, gy);
}

void fc_k_sobel_plane_scalar(const uint8_t *gray, uint8_t *dst, size_t width, size_t height)
{
    size_t y = 0u;

    if (gray == NULL || dst == NULL || width == 0u || height == 0u) {
        return;
    }
    for (y = 0u; y < height; y++) {
        size_t ym = y > 0u ? y - 1u : 0u;
        size_t yp = y + 1u < height ? y + 1u : height - 1u;
        size_t top_off = ym * width;
        size_t mid_off = y * width;
        size_t bot_off = yp * width;
        for (size_t x = 0u; x < width; x++) {
            size_t xm = x > 0u ? x - 1u : 0u;
            size_t xp = x + 1u < width ? x + 1u : width - 1u;
            dst[mid_off + x] = sobel_pixel(gray, top_off, mid_off, bot_off, x, xm, xp);
        }
    }
}
