#include "fc_k_convert.h"
#include <stdint.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>

/* NEON structure loads (vld1q/vld2q/vld3q/vld4q) deinterleave 16 pixels
 * into per-channel vectors in hardware; the planes are staged through
 * stack arrays and packed back by a short scalar interleave, which keeps
 * every conversion obviously identical to the scalar reference (this
 * file is compile-checked with clang --target=aarch64 on x86 hosts; the
 * dispatcher's feature check means it only runs on NEON hardware).
 * Remainder pixels use the scalar tail. */

static uint8_t cvt_luma_neon(uint8_t c0, uint8_t c1, uint8_t c2, int bgr_order)
{
    uint32_t w0 = bgr_order != 0 ? 114u : 299u;
    uint32_t w2 = bgr_order != 0 ? 299u : 114u;
    uint32_t sum = w0 * (uint32_t)c0 + 587u * (uint32_t)c1 + w2 * (uint32_t)c2 + 500u;
    return (uint8_t)(sum / 1000u);
}

void fc_k_rgba_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x4_t v = vld4q_u8(src + 4u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 3u * (i + j);
            d[0] = p0[j];
            d[1] = p1[j];
            d[2] = p2[j];
        }
        i += 16u;
    }
    fc_k_rgba_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

void fc_k_rgb_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x3_t v = vld3q_u8(src + 3u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 4u * (i + j);
            d[0] = p0[j];
            d[1] = p1[j];
            d[2] = p2[j];
            d[3] = 255u;
        }
        i += 16u;
    }
    fc_k_rgb_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

void fc_k_bgra_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x4_t v = vld4q_u8(src + 4u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 3u * (i + j);
            d[0] = p2[j];
            d[1] = p1[j];
            d[2] = p0[j];
        }
        i += 16u;
    }
    fc_k_bgra_to_rgb_scalar(src + 4u * i, dst + 3u * i, count - i);
}

void fc_k_rgb_to_bgr_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x3_t v = vld3q_u8(src + 3u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 3u * (i + j);
            d[0] = p2[j];
            d[1] = p1[j];
            d[2] = p0[j];
        }
        i += 16u;
    }
    fc_k_rgb_to_bgr_scalar(src + 3u * i, dst + 3u * i, count - i);
}

void fc_k_bgr_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x3_t v = vld3q_u8(src + 3u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 4u * (i + j);
            d[0] = p2[j];
            d[1] = p1[j];
            d[2] = p0[j];
            d[3] = 255u;
        }
        i += 16u;
    }
    fc_k_bgr_to_rgba_scalar(src + 3u * i, dst + 4u * i, count - i);
}

void fc_k_rgba_to_bgra_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x4_t v = vld4q_u8(src + 4u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        uint8_t p3[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        vst1q_u8(p3, v.val[3]);
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 4u * (i + j);
            d[0] = p2[j];
            d[1] = p1[j];
            d[2] = p0[j];
            d[3] = p3[j];
        }
        i += 16u;
    }
    fc_k_rgba_to_bgra_scalar(src + 4u * i, dst + 4u * i, count - i);
}

void fc_k_gray_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8_t g[16];
        size_t j;
        vst1q_u8(g, vld1q_u8(src + i));
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 3u * (i + j);
            d[0] = g[j];
            d[1] = g[j];
            d[2] = g[j];
        }
        i += 16u;
    }
    fc_k_gray_to_rgb_scalar(src + i, dst + 3u * i, count - i);
}

void fc_k_gray_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8_t g[16];
        size_t j;
        vst1q_u8(g, vld1q_u8(src + i));
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 4u * (i + j);
            d[0] = g[j];
            d[1] = g[j];
            d[2] = g[j];
            d[3] = 255u;
        }
        i += 16u;
    }
    fc_k_gray_to_rgba_scalar(src + i, dst + 4u * i, count - i);
}

void fc_k_gray_to_bgra_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8_t g[16];
        size_t j;
        vst1q_u8(g, vld1q_u8(src + i));
        for (j = 0; j < 16u; ++j) {
            uint8_t *d = dst + 4u * (i + j);
            d[0] = g[j];
            d[1] = g[j];
            d[2] = g[j];
            d[3] = 255u;
        }
        i += 16u;
    }
    fc_k_gray_to_bgra_scalar(src + i, dst + 4u * i, count - i);
}

void fc_k_rgb3_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x3_t v = vld3q_u8(src + 3u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            dst[i + j] = cvt_luma_neon(p0[j], p1[j], p2[j], bgr_order);
        }
        i += 16u;
    }
    fc_k_rgb3_to_gray_scalar(src + 3u * i, dst + i, count - i, bgr_order);
}

void fc_k_rgba4_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x4_t v = vld4q_u8(src + 4u * i);
        uint8_t p0[16];
        uint8_t p1[16];
        uint8_t p2[16];
        size_t j;
        vst1q_u8(p0, v.val[0]);
        vst1q_u8(p1, v.val[1]);
        vst1q_u8(p2, v.val[2]);
        for (j = 0; j < 16u; ++j) {
            dst[i + j] = cvt_luma_neon(p0[j], p1[j], p2[j], bgr_order);
        }
        i += 16u;
    }
    fc_k_rgba4_to_gray_scalar(src + 4u * i, dst + i, count - i, bgr_order);
}

void fc_k_grayalpha_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x2_t v = vld2q_u8(src + 2u * i);
        vst1q_u8(dst + i, v.val[0]);
        i += 16u;
    }
    fc_k_grayalpha_to_gray_scalar(src + 2u * i, dst + i, count - i);
}

void fc_k_gray_to_grayalpha_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i = 0;
    while (i + 16u <= count) {
        uint8x16x2_t v;
        v.val[0] = vld1q_u8(src + i);
        v.val[1] = vdupq_n_u8(255u);
        vst2q_u8(dst + 2u * i, v);
        i += 16u;
    }
    fc_k_gray_to_grayalpha_scalar(src + i, dst + 2u * i, count - i);
}

/* The two alpha-preserving gray-alpha kernels delegate to scalar in
 * this backend for now. Output is the scalar reference by
 * construction; a NEON deinterleave version can replace this later
 * without changing results. */
void fc_k_rgba4_to_grayalpha_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
}

void fc_k_grayalpha_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_rgba_scalar(src, dst, count);
}

void fc_k_fill_pixels_neon(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    size_t i = 0;
    if (channels == 1u) {
        const uint8x16_t pat = vdupq_n_u8(pixel[0]);
        while (i + 16u <= count) {
            vst1q_u8(dst + i, pat);
            i += 16u;
        }
    } else if (channels == 2u) {
        uint8_t tile[16];
        uint8x16_t pat;
        size_t j;
        for (j = 0; j < 16u; ++j) {
            tile[j] = pixel[j % 2u];
        }
        pat = vld1q_u8(tile);
        while (i + 8u <= count) {
            vst1q_u8(dst + 2u * i, pat);
            i += 8u;
        }
    } else if (channels == 3u) {
        uint8_t t0[16];
        uint8_t t1[16];
        uint8_t t2[16];
        uint8x16_t pat0;
        uint8x16_t pat1;
        uint8x16_t pat2;
        size_t j;
        for (j = 0; j < 16u; ++j) {
            t0[j] = pixel[j % 3u];
            t1[j] = pixel[(j + 1u) % 3u];
            t2[j] = pixel[(j + 2u) % 3u];
        }
        pat0 = vld1q_u8(t0);
        pat1 = vld1q_u8(t1);
        pat2 = vld1q_u8(t2);
        while (i + 16u <= count) {
            vst1q_u8(dst + 3u * i, pat0);
            vst1q_u8(dst + 3u * i + 16u, pat1);
            vst1q_u8(dst + 3u * i + 32u, pat2);
            i += 16u;
        }
    } else if (channels == 4u) {
        uint8_t tile[16];
        uint8x16_t pat;
        size_t j;
        for (j = 0; j < 16u; ++j) {
            tile[j] = pixel[j % 4u];
        }
        pat = vld1q_u8(tile);
        while (i + 4u <= count) {
            vst1q_u8(dst + 4u * i, pat);
            i += 4u;
        }
    }
    if (channels >= 1u && channels <= 4u) {
        fc_k_fill_pixels_scalar(dst + i * channels, count - i, channels, pixel);
    }
}

#else /* non-NEON: keep the symbols, fall back to scalar (never selected
         by the dispatcher without a NEON feature flag) */
void fc_k_rgba_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_rgba_scalar(src, dst, count);
}
void fc_k_bgra_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgra_to_rgb_scalar(src, dst, count);
}
void fc_k_rgb_to_bgr_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgb_to_bgr_scalar(src, dst, count);
}
void fc_k_bgr_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_bgr_to_rgba_scalar(src, dst, count);
}
void fc_k_rgba_to_bgra_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_rgba_to_bgra_scalar(src, dst, count);
}
void fc_k_gray_to_rgb_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgb_scalar(src, dst, count);
}
void fc_k_gray_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgba_scalar(src, dst, count);
}
void fc_k_gray_to_bgra_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_bgra_scalar(src, dst, count);
}
void fc_k_rgb3_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgb3_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_rgba4_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_gray_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_gray_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_gray_scalar(src, dst, count);
}
void fc_k_gray_to_grayalpha_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_grayalpha_scalar(src, dst, count);
}
void fc_k_rgba4_to_grayalpha_neon(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
}
void fc_k_grayalpha_to_rgba_neon(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_grayalpha_to_rgba_scalar(src, dst, count);
}
void fc_k_fill_pixels_neon(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    fc_k_fill_pixels_scalar(dst, count, channels, pixel);
}
#endif
