#include "fc_k_adjust.h"
#include <stdint.h>
#include <stddef.h>

/* Scalar reference implementations. Brightness/contrast evaluates the
 * fc_filter.c formula in float:
 *   out = clamp_round(((v / 255 - 0.5) * contrast + 0.5) * 255 + brightness)
 * Saturation uses float BT.601 luma (see fc_k_adjust.h). */

static uint8_t clamp_round_f(float v)
{
    if (!(v > 0.0f)) {
        return 0u; /* also catches NaN, matching clamp_round_double */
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

void fc_k_brightness_contrast_gray8_scalar(uint8_t *row, size_t count, int brightness,
                                           float contrast)
{
    size_t i = 0;
    if (row == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        row[i] = adjust_channel_f(row[i], brightness, contrast);
    }
}

void fc_k_brightness_contrast_rgb24_scalar(uint8_t *row, size_t count, int brightness,
                                           float contrast)
{
    size_t i = 0;
    if (row == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        uint8_t *p = row + 3u * i;
        p[0] = adjust_channel_f(p[0], brightness, contrast);
        p[1] = adjust_channel_f(p[1], brightness, contrast);
        p[2] = adjust_channel_f(p[2], brightness, contrast);
    }
}

void fc_k_brightness_contrast_rgba32_scalar(uint8_t *row, size_t count, int brightness,
                                            float contrast)
{
    size_t i = 0;
    if (row == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        uint8_t *p = row + 4u * i;
        p[0] = adjust_channel_f(p[0], brightness, contrast);
        p[1] = adjust_channel_f(p[1], brightness, contrast);
        p[2] = adjust_channel_f(p[2], brightness, contrast);
        /* p[3] (alpha) untouched */
    }
}

void fc_k_saturation_rgb24_scalar(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return; /* identity: leave every byte untouched (bitwise exact) */
    }
    for (i = 0; i < count; i++) {
        uint8_t *p = row + 3u * i;
        float r = (float)p[0];
        float g = (float)p[1];
        float b = (float)p[2];
        float luma = 0.299f * r + 0.587f * g + 0.114f * b;
        p[0] = clamp_round_f(luma + saturation * (r - luma));
        p[1] = clamp_round_f(luma + saturation * (g - luma));
        p[2] = clamp_round_f(luma + saturation * (b - luma));
    }
}

void fc_k_saturation_rgba32_scalar(uint8_t *row, size_t count, float saturation)
{
    size_t i = 0;
    if (row == NULL || saturation == 1.0f) {
        return; /* identity: leave every byte untouched (bitwise exact) */
    }
    for (i = 0; i < count; i++) {
        uint8_t *p = row + 4u * i;
        float r = (float)p[0];
        float g = (float)p[1];
        float b = (float)p[2];
        float luma = 0.299f * r + 0.587f * g + 0.114f * b;
        p[0] = clamp_round_f(luma + saturation * (r - luma));
        p[1] = clamp_round_f(luma + saturation * (g - luma));
        p[2] = clamp_round_f(luma + saturation * (b - luma));
        /* p[3] (alpha) untouched */
    }
}
