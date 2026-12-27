#include "fc_k_adjust.h"
#include <stdint.h>
#include <stddef.h>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>

#define FC_K_SSE2_W 4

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

static void bc_plane_sse2(const float *in, float *out, float contrast, float brightness_f)
{
    const __m128 v255 = _mm_set1_ps(255.0f);
    const __m128 half = _mm_set1_ps(0.5f);
    const __m128 c = _mm_set1_ps(contrast);
    const __m128 b = _mm_set1_ps(brightness_f);
    __m128 v = _mm_loadu_ps(in);
    __m128 t = _mm_mul_ps(_mm_sub_ps(_mm_div_ps(v, v255), half), c);
    t = _mm_add_ps(t, half);
    t = _mm_add_ps(_mm_mul_ps(t, v255), b);
    _mm_storeu_ps(out, t);
}

static void sat_planes_sse2(const float *r, const float *g, const float *b, float *or_, float *og,
                            float *ob, float saturation)
{
    const __m128 wr = _mm_set1_ps(0.299f);
    const __m128 wg = _mm_set1_ps(0.587f);
    const __m128 wb = _mm_set1_ps(0.114f);
    const __m128 s = _mm_set1_ps(saturation);
    __m128 rv = _mm_loadu_ps(r);
    __m128 gv = _mm_loadu_ps(g);
    __m128 bv = _mm_loadu_ps(b);
    __m128 luma =
        _mm_add_ps(_mm_add_ps(_mm_mul_ps(wr, rv), _mm_mul_ps(wg, gv)), _mm_mul_ps(wb, bv));
    _mm_storeu_ps(or_, _mm_add_ps(luma, _mm_mul_ps(s, _mm_sub_ps(rv, luma))));
    _mm_storeu_ps(og, _mm_add_ps(luma, _mm_mul_ps(s, _mm_sub_ps(gv, luma))));
    _mm_storeu_ps(ob, _mm_add_ps(luma, _mm_mul_ps(s, _mm_sub_ps(bv, luma))));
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

void fc_k_brightness_contrast_gray8_sse2(uint8_t *row, size_t count, int brightness, float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_SSE2_W <= count; i += FC_K_SSE2_W) {
        float in[FC_K_SSE2_W];
        float out[FC_K_SSE2_W];
        size_t j = 0;
        for (j = 0; j < FC_K_SSE2_W; j++) {
            in[j] = (float)row[i + j];
        }
        bc_plane_sse2(in, out, contrast, brightness_f);
        for (j = 0; j < FC_K_SSE2_W; j++) {
            row[i + j] = clamp_round_f(out[j]);
        }
    }
    for (; i < count; i++) {
        row[i] = adjust_channel_f(row[i], brightness, contrast);
    }
}

void fc_k_brightness_contrast_rgb24_sse2(uint8_t *row, size_t count, int brightness, float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_SSE2_W <= count; i += FC_K_SSE2_W) {
        float in_r[FC_K_SSE2_W];
        float in_g[FC_K_SSE2_W];
        float in_b[FC_K_SSE2_W];
        float out_r[FC_K_SSE2_W];
        float out_g[FC_K_SSE2_W];
        float out_b[FC_K_SSE2_W];
        size_t j = 0;
        for (j = 0; j < FC_K_SSE2_W; j++) {
            const uint8_t *p = row + 3u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        bc_plane_sse2(in_r, out_r, contrast, brightness_f);
        bc_plane_sse2(in_g, out_g, contrast, brightness_f);
        bc_plane_sse2(in_b, out_b, contrast, brightness_f);
        for (j = 0; j < FC_K_SSE2_W; j++) {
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

void fc_k_brightness_contrast_rgba32_sse2(uint8_t *row, size_t count, int brightness,
                                          float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_SSE2_W <= count; i += FC_K_SSE2_W) {
        float in_r[FC_K_SSE2_W];
        float in_g[FC_K_SSE2_W];
        float in_b[FC_K_SSE2_W];
        float out_r[FC_K_SSE2_W];
        float out_g[FC_K_SSE2_W];
        float out_b[FC_K_SSE2_W];
        size_t j = 0;
        for (j = 0; j < FC_K_SSE2_W; j++) {
            const uint8_t *p = row + 4u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        bc_plane_sse2(in_r, out_r, contrast, brightness_f);
        bc_plane_sse2(in_g, out_g, contrast, brightness_f);
        bc_plane_sse2(in_b, out_b, contrast, brightness_f);
        for (j = 0; j < FC_K_SSE2_W; j++) {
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

void fc_k_saturation_rgb24_sse2(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return;
    }
    for (i = 0; i + FC_K_SSE2_W <= count; i += FC_K_SSE2_W) {
        float in_r[FC_K_SSE2_W];
        float in_g[FC_K_SSE2_W];
        float in_b[FC_K_SSE2_W];
        float out_r[FC_K_SSE2_W];
        float out_g[FC_K_SSE2_W];
        float out_b[FC_K_SSE2_W];
        size_t j = 0;
        for (j = 0; j < FC_K_SSE2_W; j++) {
            const uint8_t *p = row + 3u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        sat_planes_sse2(in_r, in_g, in_b, out_r, out_g, out_b, saturation);
        for (j = 0; j < FC_K_SSE2_W; j++) {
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

void fc_k_saturation_rgba32_sse2(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return;
    }
    for (i = 0; i + FC_K_SSE2_W <= count; i += FC_K_SSE2_W) {
        float in_r[FC_K_SSE2_W];
        float in_g[FC_K_SSE2_W];
        float in_b[FC_K_SSE2_W];
        float out_r[FC_K_SSE2_W];
        float out_g[FC_K_SSE2_W];
        float out_b[FC_K_SSE2_W];
        size_t j = 0;
        for (j = 0; j < FC_K_SSE2_W; j++) {
            const uint8_t *p = row + 4u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        sat_planes_sse2(in_r, in_g, in_b, out_r, out_g, out_b, saturation);
        for (j = 0; j < FC_K_SSE2_W; j++) {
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

#else
/* No SSE2 on this target: delegate to the scalar reference. */
void fc_k_brightness_contrast_rgb24_sse2(uint8_t *row, size_t count, int brightness, float contrast)
{
    fc_k_brightness_contrast_rgb24_scalar(row, count, brightness, contrast);
}
void fc_k_brightness_contrast_rgba32_sse2(uint8_t *row, size_t count, int brightness,
                                          float contrast)
{
    fc_k_brightness_contrast_rgba32_scalar(row, count, brightness, contrast);
}
void fc_k_brightness_contrast_gray8_sse2(uint8_t *row, size_t count, int brightness, float contrast)
{
    fc_k_brightness_contrast_gray8_scalar(row, count, brightness, contrast);
}
void fc_k_saturation_rgb24_sse2(uint8_t *row, size_t count, float saturation)
{
    fc_k_saturation_rgb24_scalar(row, count, saturation);
}
void fc_k_saturation_rgba32_sse2(uint8_t *row, size_t count, float saturation)
{
    fc_k_saturation_rgba32_scalar(row, count, saturation);
}
#endif
