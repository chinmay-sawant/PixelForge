#include "fc_k_convert.h"
#include <stdint.h>

/* Scalar reference implementations; see fc_k_convert.h for the contract.
 * Luma is the integer BT.601 form used by fc_image_convert:
 * (299*r + 587*g + 114*b + 500) / 1000. */

static uint8_t luma_c0c1c2(uint8_t c0, uint8_t c1, uint8_t c2, int bgr_order)
{
    uint32_t w0 = bgr_order != 0 ? 114u : 299u;
    uint32_t w2 = bgr_order != 0 ? 299u : 114u;
    uint32_t sum = w0 * (uint32_t)c0 + 587u * (uint32_t)c1 + w2 * (uint32_t)c2 + 500u;
    return (uint8_t)(sum / 1000u);
}

void fc_k_rgba_to_rgb_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[3u * i + 0u] = src[4u * i + 0u];
        dst[3u * i + 1u] = src[4u * i + 1u];
        dst[3u * i + 2u] = src[4u * i + 2u];
    }
}

void fc_k_rgb_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[4u * i + 0u] = src[3u * i + 0u];
        dst[4u * i + 1u] = src[3u * i + 1u];
        dst[4u * i + 2u] = src[3u * i + 2u];
        dst[4u * i + 3u] = 255u;
    }
}

void fc_k_bgra_to_rgb_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[3u * i + 0u] = src[4u * i + 2u];
        dst[3u * i + 1u] = src[4u * i + 1u];
        dst[3u * i + 2u] = src[4u * i + 0u];
    }
}

void fc_k_rgb_to_bgr_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[3u * i + 0u] = src[3u * i + 2u];
        dst[3u * i + 1u] = src[3u * i + 1u];
        dst[3u * i + 2u] = src[3u * i + 0u];
    }
}

void fc_k_bgr_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[4u * i + 0u] = src[3u * i + 2u];
        dst[4u * i + 1u] = src[3u * i + 1u];
        dst[4u * i + 2u] = src[3u * i + 0u];
        dst[4u * i + 3u] = 255u;
    }
}

void fc_k_rgba_to_bgra_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[4u * i + 0u] = src[4u * i + 2u];
        dst[4u * i + 1u] = src[4u * i + 1u];
        dst[4u * i + 2u] = src[4u * i + 0u];
        dst[4u * i + 3u] = src[4u * i + 3u];
    }
}

void fc_k_gray_to_rgb_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[3u * i + 0u] = src[i];
        dst[3u * i + 1u] = src[i];
        dst[3u * i + 2u] = src[i];
    }
}

void fc_k_gray_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[4u * i + 0u] = src[i];
        dst[4u * i + 1u] = src[i];
        dst[4u * i + 2u] = src[i];
        dst[4u * i + 3u] = 255u;
    }
}

void fc_k_gray_to_bgra_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    fc_k_gray_to_rgba_scalar(src, dst, count);
}

void fc_k_rgb3_to_gray_scalar(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[i] = luma_c0c1c2(src[3u * i + 0u], src[3u * i + 1u], src[3u * i + 2u], bgr_order);
    }
}

void fc_k_rgba4_to_gray_scalar(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[i] = luma_c0c1c2(src[4u * i + 0u], src[4u * i + 1u], src[4u * i + 2u], bgr_order);
    }
}

void fc_k_grayalpha_to_gray_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[i] = src[2u * i];
    }
}

void fc_k_gray_to_grayalpha_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[2u * i + 0u] = src[i];
        dst[2u * i + 1u] = 255u;
    }
}

void fc_k_rgba4_to_grayalpha_scalar(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        dst[2u * i + 0u] = luma_c0c1c2(src[4u * i + 0u], src[4u * i + 1u], src[4u * i + 2u], bgr_order);
        dst[2u * i + 1u] = src[4u * i + 3u];
    }
}

void fc_k_grayalpha_to_rgba_scalar(const uint8_t *src, uint8_t *dst, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i) {
        const uint8_t gray = src[2u * i + 0u];
        dst[4u * i + 0u] = gray;
        dst[4u * i + 1u] = gray;
        dst[4u * i + 2u] = gray;
        dst[4u * i + 3u] = src[2u * i + 1u];
    }
}

void fc_k_fill_pixels_scalar(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    size_t i;
    size_t c;
    if (channels == 0u || channels > 4u) {
        return;
    }
    for (i = 0; i < count; ++i) {
        for (c = 0; c < channels; ++c) {
            dst[i * channels + c] = pixel[c];
        }
    }
}
