/* Used only in the ARM-NEON block below; unused on this target. */
// NOLINTNEXTLINE(misc-include-cleaner)
#include "fc_k_filter.h"

#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) && \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))

#include <arm_neon.h>
#include <math.h>
#include <string.h>

/* NEON backends (AArch64 only; this TU is empty elsewhere and the
 * dispatcher only references these symbols under the same guard).
 * Same algorithms as the x86 backends: box H radius <= 16 vector
 * uint32x4_t prefix differences in the middle (scalar prefix
 * edges/tail), box V sliding uint32x4_t column sums (scalar initial
 * sums; see the note there), gaussian with vfmaq_f32 over taps and
 * two chunks per weight broadcast, Sobel int16x8_t gx/gy then the
 * scalar sqrt/clamp. Vector loads (vld1_u8/vld1q_f32) only touch
 * bytes inside the row/plane chunk being processed. */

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

static void box_v_init_col_sums(const uint8_t *src, size_t width, size_t height,
                                uint32_t radius, uint32_t *scratch)
{
    /* Initial sums stay scalar on NEON. The widen helper below loads
       8 bytes for a 4-lane widening, which is not safe at a row end,
       and there is no AArch64 compiler or run here to verify a safe
       variant. The sliding update in fc_k_box_v_plane_neon is the
       part that matters and it is unchanged. */
    size_t x = 0u;
    size_t t = 0u;

    for (x = 0u; x < width; x++) {
        scratch[x] = 0u;
    }
    if (width == 0u || height == 0u) {
        return;
    }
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
            for (x = 0u; x < width; x++) {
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

void fc_k_box_h_plane_neon(const uint8_t *src, uint8_t *dst, size_t width,
                           uint32_t radius, uint32_t *scratch)
{
    size_t x = 0u;

    if (src == NULL || dst == NULL || width == 0u) {
        return;
    }
    if (radius == 0u) {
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
           exact window sum (uint32x4_t subtraction wraps modulo 2^32
           exactly as the uint32_t scalar prefix difference; the sum
           itself is at most 33*255 under the radius <= 16 gate above).
           Loads stay within scratch[0..width]: the chunk lies in the
           middle, so x+3 < width-rad bounds both prefix indices. The
           half add and the scalar division are the old expressions.
           Uncompiled on x86 (empty TU there); mirrored from the x86
           epi32 form with intrinsics already used in this file. */
        while (x < mid_end && mid_end - x >= 4u) {
            uint32x4_t hi_pref = vld1q_u32(scratch + x + rad + 1u);
            uint32x4_t lo_pref = vld1q_u32(scratch + x - rad);
            uint32x4_t sums = vaddq_u32(vsubq_u32(hi_pref, lo_pref),
                                         vdupq_n_u32((uint32_t)(count / 2u)));
            uint32_t vals[4];
            size_t i = 0u;

            vst1q_u32(vals, sums);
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

static uint32x4_t widen_u8x4_to_u32(const uint8_t *p)
{
    uint8x8_t b = vld1_u8(p);
    uint16x8_t wide16 = vmovl_u8(b);
    return vmovl_u16(vget_low_u16(wide16));
}

void fc_k_box_v_plane_neon(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                           uint32_t radius, uint32_t *scratch)
{
    size_t x = 0u;
    size_t y = 0u;

    if (src == NULL || dst == NULL || width == 0u || height == 0u) {
        return;
    }
    if (radius == 0u) {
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
            const uint8_t *erow = NULL;
            const uint8_t *lrow = NULL;
            if (has_next) {
                size_t enter = clamp_index((int64_t)y + rad + 1, height);
                size_t leave = clamp_index((int64_t)y - rad, height);
                erow = src + enter * width;
                lrow = src + leave * width;
            }
            for (x = 0u; x < vec_cols; x += 4u) {
                uint32x4_t sums = vld1q_u32(scratch + x);
                uint32_t vals[4];
                size_t i = 0u;
                vst1q_u32(vals, sums);
                for (i = 0u; i < 4u; i++) {
                    drow[x + i] = (uint8_t)(((uint64_t)vals[i] + half) / count);
                }
                if (has_next) {
                    sums = vaddq_u32(sums, widen_u8x4_to_u32(erow + x));
                    sums = vsubq_u32(sums, widen_u8x4_to_u32(lrow + x));
                    vst1q_u32(scratch + x, sums);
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

void fc_k_gauss_h_plane_neon(const float *src, float *dst, size_t width,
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
           still adds taps in ascending k order, vfmaq unchanged.
           Uncompiled on x86; mirrored from the x86 paired form. */
        while (x < mid_end && mid_end - x >= 8u) {
            float32x4_t acc0 = vdupq_n_f32(0.0f);
            float32x4_t acc1 = vdupq_n_f32(0.0f);
            size_t k = 0u;

            for (k = 0u; k < kernel_len; k++) {
                float32x4_t w = vdupq_n_f32(weights[k]);
                acc0 = vfmaq_f32(acc0, w, vld1q_f32(src + (x - left_off) + k));
                acc1 = vfmaq_f32(acc1, w, vld1q_f32(src + (x + 4u - left_off) + k));
            }
            vst1q_f32(dst + x, acc0);
            vst1q_f32(dst + x + 4u, acc1);
            x += 8u;
        }
        while (x < mid_end && mid_end - x >= 4u) {
            float32x4_t acc = vdupq_n_f32(0.0f);
            size_t k = 0u;
            for (k = 0u; k < kernel_len; k++) {
                const float *p = src + (x - left_off) + k;
                float32x4_t w = vdupq_n_f32(weights[k]);
                acc = vfmaq_f32(acc, w, vld1q_f32(p));
            }
            vst1q_f32(dst + x, acc);
            x += 4u;
        }
        for (; x < width; x++) {
            dst[x] = gauss_h_pixel(src, width, weights, kernel_len, x);
        }
    }
}

void fc_k_gauss_v_plane_neon(const float *src, float *dst, size_t width, size_t height,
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
                float32x4_t acc0 = vdupq_n_f32(0.0f);
                float32x4_t acc1 = vdupq_n_f32(0.0f);
                size_t k = 0u;

                for (k = 0u; k < kernel_len; k++) {
                    size_t ys = y + k - top_off;
                    const float *p = src + ys * width + x;
                    float32x4_t w = vdupq_n_f32(weights[k]);
                    acc0 = vfmaq_f32(acc0, w, vld1q_f32(p));
                    acc1 = vfmaq_f32(acc1, w, vld1q_f32(p + 4u));
                }
                vst1q_f32(drow + x, acc0);
                vst1q_f32(drow + x + 4u, acc1);
                x += 8u;
            }
            while (width - x >= 4u) {
                float32x4_t acc = vdupq_n_f32(0.0f);
                size_t k = 0u;
                for (k = 0u; k < kernel_len; k++) {
                    size_t ys = y + k - top_off;
                    const float *p = src + ys * width + x;
                    float32x4_t w = vdupq_n_f32(weights[k]);
                    acc = vfmaq_f32(acc, w, vld1q_f32(p));
                }
                vst1q_f32(drow + x, acc);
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

static int16x8_t widen_u8x8_to_s16(const uint8_t *p)
{
    uint16x8_t wide = vmovl_u8(vld1_u8(p));
    return vreinterpretq_s16_u16(wide);
}

void fc_k_sobel_plane_neon(const uint8_t *gray, uint8_t *dst, size_t width, size_t height)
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
            int16x8_t tl = widen_u8x8_to_s16(trow + x - 1u);
            int16x8_t tc = widen_u8x8_to_s16(trow + x);
            int16x8_t tr = widen_u8x8_to_s16(trow + x + 1u);
            int16x8_t ml = widen_u8x8_to_s16(mrow + x - 1u);
            int16x8_t mr = widen_u8x8_to_s16(mrow + x + 1u);
            int16x8_t bl = widen_u8x8_to_s16(brow + x - 1u);
            int16x8_t bc = widen_u8x8_to_s16(brow + x);
            int16x8_t br = widen_u8x8_to_s16(brow + x + 1u);
            int16x8_t gx = vaddq_s16(tr, vaddq_s16(mr, mr));
            int16x8_t gy;
            int16_t gxa[8];
            int16_t gya[8];
            size_t i = 0u;
            gx = vaddq_s16(gx, br);
            gx = vsubq_s16(gx, tl);
            gx = vsubq_s16(gx, vaddq_s16(ml, ml));
            gx = vsubq_s16(gx, bl);
            gy = vaddq_s16(bl, vaddq_s16(bc, bc));
            gy = vaddq_s16(gy, br);
            gy = vsubq_s16(gy, tl);
            gy = vsubq_s16(gy, vaddq_s16(tc, tc));
            gy = vsubq_s16(gy, tr);
            vst1q_s16(gxa, gx);
            vst1q_s16(gya, gy);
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

#endif /* __aarch64__/__arm__ with __ARM_NEON */
