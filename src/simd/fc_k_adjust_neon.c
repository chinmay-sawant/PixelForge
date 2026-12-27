/* Used only in the ARM-NEON block below; unused on this target. */
// NOLINTNEXTLINE(misc-include-cleaner)
#include "fc_k_adjust.h"

#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>

#define FC_K_NEON_W 4

static uint8_t clamp_round_f(float v)
{
    if (!(v > 0.0f)) {
        return 0u;
    }
    if (v >= 255.0f) {
        return 255u;
    }
    return (uint8_t)(v + 0.5f);
}

static uint8_t adjust_channel_f(uint8_t v, int brightness, float contrast)
{
    float d = (((float)v / 255.0f) - 0.5f) * contrast + 0.5f;
    float out = d * 255.0f + (float)brightness;
    return clamp_round_f(out);
}

static void sat_pixel(uint8_t *p, float saturation)
{
    float r = (float)p[0];
    float g = (float)p[1];
    float b = (float)p[2];
    float luma = 0.299f * r + 0.587f * g + 0.114f * b;
    p[0] = clamp_round_f(luma + saturation * (r - luma));
    p[1] = clamp_round_f(luma + saturation * (g - luma));
    p[2] = clamp_round_f(luma + saturation * (b - luma));
}

static void bc_plane_neon(const float *in, float *out, float contrast, float brightness_f)
{
    const float32x4_t v255 = vdupq_n_f32(255.0f);
    const float32x4_t half = vdupq_n_f32(0.5f);
    const float32x4_t c = vdupq_n_f32(contrast);
    const float32x4_t b = vdupq_n_f32(brightness_f);
    float32x4_t v = vld1q_f32(in);
    float32x4_t t = vmulq_f32(vsubq_f32(vdivq_f32(v, v255), half), c);
    t = vaddq_f32(t, half);
    t = vaddq_f32(vmulq_f32(t, v255), b);
    vst1q_f32(out, t);
}

static void sat_planes_neon(const float *r, const float *g, const float *b, float *or_, float *og,
                            float *ob, float saturation)
{
    const float32x4_t wr = vdupq_n_f32(0.299f);
    const float32x4_t wg = vdupq_n_f32(0.587f);
    const float32x4_t wb = vdupq_n_f32(0.114f);
    const float32x4_t s = vdupq_n_f32(saturation);
    float32x4_t rv = vld1q_f32(r);
    float32x4_t gv = vld1q_f32(g);
    float32x4_t bv = vld1q_f32(b);
    float32x4_t luma =
        vaddq_f32(vaddq_f32(vmulq_f32(wr, rv), vmulq_f32(wg, gv)), vmulq_f32(wb, bv));
    vst1q_f32(or_, vaddq_f32(luma, vmulq_f32(s, vsubq_f32(rv, luma))));
    vst1q_f32(og, vaddq_f32(luma, vmulq_f32(s, vsubq_f32(gv, luma))));
    vst1q_f32(ob, vaddq_f32(luma, vmulq_f32(s, vsubq_f32(bv, luma))));
}

void fc_k_brightness_contrast_gray8_neon(uint8_t *row, size_t count, int brightness, float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_NEON_W <= count; i += FC_K_NEON_W) {
        float in[FC_K_NEON_W];
        float out[FC_K_NEON_W];
        size_t j = 0;
        for (j = 0; j < FC_K_NEON_W; j++) {
            in[j] = (float)row[i + j];
        }
        bc_plane_neon(in, out, contrast, brightness_f);
        for (j = 0; j < FC_K_NEON_W; j++) {
            row[i + j] = clamp_round_f(out[j]);
        }
    }
    for (; i < count; i++) {
        row[i] = adjust_channel_f(row[i], brightness, contrast);
    }
}

void fc_k_brightness_contrast_rgb24_neon(uint8_t *row, size_t count, int brightness, float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_NEON_W <= count; i += FC_K_NEON_W) {
        float in_r[FC_K_NEON_W];
        float in_g[FC_K_NEON_W];
        float in_b[FC_K_NEON_W];
        float out_r[FC_K_NEON_W];
        float out_g[FC_K_NEON_W];
        float out_b[FC_K_NEON_W];
        size_t j = 0;
        for (j = 0; j < FC_K_NEON_W; j++) {
            const uint8_t *p = row + 3u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        bc_plane_neon(in_r, out_r, contrast, brightness_f);
        bc_plane_neon(in_g, out_g, contrast, brightness_f);
        bc_plane_neon(in_b, out_b, contrast, brightness_f);
        for (j = 0; j < FC_K_NEON_W; j++) {
            uint8_t *p = row + 3u * (i + j);
            p[0] = clamp_round_f(out_r[j]);
            p[1] = clamp_round_f(out_g[j]);
            p[2] = clamp_round_f(out_b[j]);
        }
    }
    for (; i < count; i++) {
        uint8_t *p = row + 3u * i;
        p[0] = adjust_channel_f(p[0], brightness, contrast);
        p[1] = adjust_channel_f(p[1], brightness, contrast);
        p[2] = adjust_channel_f(p[2], brightness, contrast);
    }
}

void fc_k_brightness_contrast_rgba32_neon(uint8_t *row, size_t count, int brightness,
                                          float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_NEON_W <= count; i += FC_K_NEON_W) {
        float in_r[FC_K_NEON_W];
        float in_g[FC_K_NEON_W];
        float in_b[FC_K_NEON_W];
        float out_r[FC_K_NEON_W];
        float out_g[FC_K_NEON_W];
        float out_b[FC_K_NEON_W];
        size_t j = 0;
        for (j = 0; j < FC_K_NEON_W; j++) {
            const uint8_t *p = row + 4u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        bc_plane_neon(in_r, out_r, contrast, brightness_f);
        bc_plane_neon(in_g, out_g, contrast, brightness_f);
        bc_plane_neon(in_b, out_b, contrast, brightness_f);
        for (j = 0; j < FC_K_NEON_W; j++) {
            uint8_t *p = row + 4u * (i + j);
            p[0] = clamp_round_f(out_r[j]);
            p[1] = clamp_round_f(out_g[j]);
            p[2] = clamp_round_f(out_b[j]);
        }
    }
    for (; i < count; i++) {
        uint8_t *p = row + 4u * i;
        p[0] = adjust_channel_f(p[0], brightness, contrast);
        p[1] = adjust_channel_f(p[1], brightness, contrast);
        p[2] = adjust_channel_f(p[2], brightness, contrast);
    }
}

void fc_k_saturation_rgb24_neon(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return;
    }
    for (i = 0; i + FC_K_NEON_W <= count; i += FC_K_NEON_W) {
        float in_r[FC_K_NEON_W];
        float in_g[FC_K_NEON_W];
        float in_b[FC_K_NEON_W];
        float out_r[FC_K_NEON_W];
        float out_g[FC_K_NEON_W];
        float out_b[FC_K_NEON_W];
        size_t j = 0;
        for (j = 0; j < FC_K_NEON_W; j++) {
            const uint8_t *p = row + 3u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        sat_planes_neon(in_r, in_g, in_b, out_r, out_g, out_b, saturation);
        for (j = 0; j < FC_K_NEON_W; j++) {
            uint8_t *p = row + 3u * (i + j);
            p[0] = clamp_round_f(out_r[j]);
            p[1] = clamp_round_f(out_g[j]);
            p[2] = clamp_round_f(out_b[j]);
        }
    }
    for (; i < count; i++) {
        sat_pixel(row + 3u * i, saturation);
    }
}

void fc_k_saturation_rgba32_neon(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return;
    }
    for (i = 0; i + FC_K_NEON_W <= count; i += FC_K_NEON_W) {
        float in_r[FC_K_NEON_W];
        float in_g[FC_K_NEON_W];
        float in_b[FC_K_NEON_W];
        float out_r[FC_K_NEON_W];
        float out_g[FC_K_NEON_W];
        float out_b[FC_K_NEON_W];
        size_t j = 0;
        for (j = 0; j < FC_K_NEON_W; j++) {
            const uint8_t *p = row + 4u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        sat_planes_neon(in_r, in_g, in_b, out_r, out_g, out_b, saturation);
        for (j = 0; j < FC_K_NEON_W; j++) {
            uint8_t *p = row + 4u * (i + j);
            p[0] = clamp_round_f(out_r[j]);
            p[1] = clamp_round_f(out_g[j]);
            p[2] = clamp_round_f(out_b[j]);
        }
    }
    for (; i < count; i++) {
        sat_pixel(row + 4u * i, saturation);
    }
}

#endif /* __aarch64__ + NEON: empty translation unit elsewhere */
