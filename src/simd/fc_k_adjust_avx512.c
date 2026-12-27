#include "fc_k_adjust.h"
#include <stdint.h>
#include <stddef.h>

#if defined(__AVX512F__)
#include <immintrin.h>

#define FC_K_AVX512_W 16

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

static void bc_plane_avx512(const float *in, float *out, float contrast, float brightness_f)
{
    const __m512 v255 = _mm512_set1_ps(255.0f);
    const __m512 half = _mm512_set1_ps(0.5f);
    const __m512 c = _mm512_set1_ps(contrast);
    const __m512 b = _mm512_set1_ps(brightness_f);
    __m512 v = _mm512_loadu_ps(in);
    __m512 t = _mm512_mul_ps(_mm512_sub_ps(_mm512_div_ps(v, v255), half), c);
    t = _mm512_add_ps(t, half);
    t = _mm512_add_ps(_mm512_mul_ps(t, v255), b);
    _mm512_storeu_ps(out, t);
}

static void sat_planes_avx512(const float *r, const float *g, const float *b, float *or_, float *og,
                              float *ob, float saturation)
{
    const __m512 wr = _mm512_set1_ps(0.299f);
    const __m512 wg = _mm512_set1_ps(0.587f);
    const __m512 wb = _mm512_set1_ps(0.114f);
    const __m512 s = _mm512_set1_ps(saturation);
    __m512 rv = _mm512_loadu_ps(r);
    __m512 gv = _mm512_loadu_ps(g);
    __m512 bv = _mm512_loadu_ps(b);
    __m512 luma = _mm512_add_ps(_mm512_add_ps(_mm512_mul_ps(wr, rv), _mm512_mul_ps(wg, gv)),
                                _mm512_mul_ps(wb, bv));
    _mm512_storeu_ps(or_, _mm512_add_ps(luma, _mm512_mul_ps(s, _mm512_sub_ps(rv, luma))));
    _mm512_storeu_ps(og, _mm512_add_ps(luma, _mm512_mul_ps(s, _mm512_sub_ps(gv, luma))));
    _mm512_storeu_ps(ob, _mm512_add_ps(luma, _mm512_mul_ps(s, _mm512_sub_ps(bv, luma))));
}

void fc_k_brightness_contrast_gray8_avx512(uint8_t *row, size_t count, int brightness,
                                           float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_AVX512_W <= count; i += FC_K_AVX512_W) {
        float in[FC_K_AVX512_W];
        float out[FC_K_AVX512_W];
        size_t j = 0;
        for (j = 0; j < FC_K_AVX512_W; j++) {
            in[j] = (float)row[i + j];
        }
        bc_plane_avx512(in, out, contrast, brightness_f);
        for (j = 0; j < FC_K_AVX512_W; j++) {
            row[i + j] = clamp_round_f(out[j]);
        }
    }
    for (; i < count; i++) {
        row[i] = adjust_channel_f(row[i], brightness, contrast);
    }
}

void fc_k_brightness_contrast_rgb24_avx512(uint8_t *row, size_t count, int brightness,
                                           float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_AVX512_W <= count; i += FC_K_AVX512_W) {
        float in_r[FC_K_AVX512_W];
        float in_g[FC_K_AVX512_W];
        float in_b[FC_K_AVX512_W];
        float out_r[FC_K_AVX512_W];
        float out_g[FC_K_AVX512_W];
        float out_b[FC_K_AVX512_W];
        size_t j = 0;
        for (j = 0; j < FC_K_AVX512_W; j++) {
            const uint8_t *p = row + 3u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        bc_plane_avx512(in_r, out_r, contrast, brightness_f);
        bc_plane_avx512(in_g, out_g, contrast, brightness_f);
        bc_plane_avx512(in_b, out_b, contrast, brightness_f);
        for (j = 0; j < FC_K_AVX512_W; j++) {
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

void fc_k_brightness_contrast_rgba32_avx512(uint8_t *row, size_t count, int brightness,
                                            float contrast)
{
    size_t i = 0;
    float brightness_f = (float)brightness;
    if (row == NULL) {
        return;
    }
    for (i = 0; i + FC_K_AVX512_W <= count; i += FC_K_AVX512_W) {
        float in_r[FC_K_AVX512_W];
        float in_g[FC_K_AVX512_W];
        float in_b[FC_K_AVX512_W];
        float out_r[FC_K_AVX512_W];
        float out_g[FC_K_AVX512_W];
        float out_b[FC_K_AVX512_W];
        size_t j = 0;
        for (j = 0; j < FC_K_AVX512_W; j++) {
            const uint8_t *p = row + 4u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        bc_plane_avx512(in_r, out_r, contrast, brightness_f);
        bc_plane_avx512(in_g, out_g, contrast, brightness_f);
        bc_plane_avx512(in_b, out_b, contrast, brightness_f);
        for (j = 0; j < FC_K_AVX512_W; j++) {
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

void fc_k_saturation_rgb24_avx512(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return;
    }
    for (i = 0; i + FC_K_AVX512_W <= count; i += FC_K_AVX512_W) {
        float in_r[FC_K_AVX512_W];
        float in_g[FC_K_AVX512_W];
        float in_b[FC_K_AVX512_W];
        float out_r[FC_K_AVX512_W];
        float out_g[FC_K_AVX512_W];
        float out_b[FC_K_AVX512_W];
        size_t j = 0;
        for (j = 0; j < FC_K_AVX512_W; j++) {
            const uint8_t *p = row + 3u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        sat_planes_avx512(in_r, in_g, in_b, out_r, out_g, out_b, saturation);
        for (j = 0; j < FC_K_AVX512_W; j++) {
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

void fc_k_saturation_rgba32_avx512(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return;
    }
    for (i = 0; i + FC_K_AVX512_W <= count; i += FC_K_AVX512_W) {
        float in_r[FC_K_AVX512_W];
        float in_g[FC_K_AVX512_W];
        float in_b[FC_K_AVX512_W];
        float out_r[FC_K_AVX512_W];
        float out_g[FC_K_AVX512_W];
        float out_b[FC_K_AVX512_W];
        size_t j = 0;
        for (j = 0; j < FC_K_AVX512_W; j++) {
            const uint8_t *p = row + 4u * (i + j);
            in_r[j] = (float)p[0];
            in_g[j] = (float)p[1];
            in_b[j] = (float)p[2];
        }
        sat_planes_avx512(in_r, in_g, in_b, out_r, out_g, out_b, saturation);
        for (j = 0; j < FC_K_AVX512_W; j++) {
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
/* No avx512 on this target: delegate to the scalar reference. */
void fc_k_brightness_contrast_rgb24_avx512(uint8_t *row, size_t count, int brightness,
                                           float contrast)
{
    fc_k_brightness_contrast_rgb24_scalar(row, count, brightness, contrast);
}
void fc_k_brightness_contrast_rgba32_avx512(uint8_t *row, size_t count, int brightness,
                                            float contrast)
{
    fc_k_brightness_contrast_rgba32_scalar(row, count, brightness, contrast);
}
void fc_k_brightness_contrast_gray8_avx512(uint8_t *row, size_t count, int brightness,
                                           float contrast)
{
    fc_k_brightness_contrast_gray8_scalar(row, count, brightness, contrast);
}
void fc_k_saturation_rgb24_avx512(uint8_t *row, size_t count, float saturation)
{
    fc_k_saturation_rgb24_scalar(row, count, saturation);
}
void fc_k_saturation_rgba32_avx512(uint8_t *row, size_t count, float saturation)
{
    fc_k_saturation_rgba32_scalar(row, count, saturation);
}
#endif
