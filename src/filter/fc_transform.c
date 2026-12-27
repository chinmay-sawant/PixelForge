#include "framecore/fc_transform.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static fc_status_t fc_transform_validate(const fc_image_t *image, int *channels_out)
{
    if (image == NULL || image->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->width == 0u || image->height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    int channels = fc_image_num_channels(image->format);
    if (channels <= 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    uint64_t row_bytes = (uint64_t)image->width * (uint64_t)channels;
    if (row_bytes > (uint64_t)SIZE_MAX) {
        return FC_ERR_OVERFLOW;
    }
    if ((uint64_t)image->stride < row_bytes) {
        return FC_ERR_INVALID_ARG;
    }
    if (channels_out != NULL) {
        *channels_out = channels;
    }
    return FC_OK;
}

static const uint8_t *fc_transform_src_pixel(const fc_image_t *image, uint32_t x, uint32_t y,
                                             int channels)
{
    size_t offset = (size_t)y * image->stride + (size_t)x * (size_t)channels;
    return image->data + offset;
}

static uint8_t *fc_transform_dst_pixel(fc_image_t *image, uint32_t x, uint32_t y, int channels)
{
    size_t offset = (size_t)y * image->stride + (size_t)x * (size_t)channels;
    return image->data + offset;
}

static void fc_transform_copy_pixel(fc_image_t *dst, uint32_t dst_x, uint32_t dst_y,
                                    const fc_image_t *src, uint32_t src_x, uint32_t src_y,
                                    int channels)
{
    /* channels bytes between pixels callers bound to the images. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(fc_transform_dst_pixel(dst, dst_x, dst_y, channels),
           fc_transform_src_pixel(src, src_x, src_y, channels), (size_t)channels);
}

fc_status_t fc_image_crop(const fc_image_t *src, uint32_t x, uint32_t y, uint32_t width,
                          uint32_t height, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    int channels = 0;
    fc_status_t status = fc_transform_validate(src, &channels);
    if (status != FC_OK) {
        return status;
    }
    if (width == 0u || height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if ((uint64_t)x + (uint64_t)width > (uint64_t)src->width ||
        (uint64_t)y + (uint64_t)height > (uint64_t)src->height) {
        return FC_ERR_BOUNDS;
    }
    fc_image_t *dst = NULL;
    status = fc_image_create(width, height, src->format, &dst);
    if (status != FC_OK) {
        return status;
    }
    size_t row_bytes = (size_t)width * (size_t)channels;
    for (uint32_t row = 0u; row < height; row++) {
        const uint8_t *src_row =
            src->data + (size_t)(y + row) * src->stride + (size_t)x * (size_t)channels;
        uint8_t *dst_row = dst->data + (size_t)row * dst->stride;
        /* Crop rectangle validated above; copies width*channels bytes. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row, src_row, row_bytes);
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_flip_horizontal(const fc_image_t *src, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    int channels = 0;
    fc_status_t status = fc_transform_validate(src, &channels);
    if (status != FC_OK) {
        return status;
    }
    fc_image_t *dst = NULL;
    status = fc_image_create(src->width, src->height, src->format, &dst);
    if (status != FC_OK) {
        return status;
    }
    for (uint32_t y = 0u; y < src->height; y++) {
        for (uint32_t x = 0u; x < src->width; x++) {
            fc_transform_copy_pixel(dst, x, y, src, src->width - 1u - x, y, channels);
        }
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_flip_vertical(const fc_image_t *src, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    int channels = 0;
    fc_status_t status = fc_transform_validate(src, &channels);
    if (status != FC_OK) {
        return status;
    }
    fc_image_t *dst = NULL;
    status = fc_image_create(src->width, src->height, src->format, &dst);
    if (status != FC_OK) {
        return status;
    }
    for (uint32_t y = 0u; y < src->height; y++) {
        for (uint32_t x = 0u; x < src->width; x++) {
            fc_transform_copy_pixel(dst, x, y, src, x, src->height - 1u - y, channels);
        }
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_flip_horizontal_inplace(fc_image_t *image)
{
    int channels = 0;
    fc_status_t status = fc_transform_validate(image, &channels);
    if (status != FC_OK) {
        return status;
    }
    /* Only x < width/2 pairs swap; the middle column of an odd width is untouched. */
    uint32_t half = image->width / 2u;
    for (uint32_t y = 0u; y < image->height; y++) {
        for (uint32_t x = 0u; x < half; x++) {
            uint32_t other = image->width - 1u - x;
            uint8_t *left = fc_transform_dst_pixel(image, x, y, channels);
            uint8_t *right = fc_transform_dst_pixel(image, other, y, channels);
            for (int c = 0; c < channels; c++) {
                uint8_t tmp = left[c];
                left[c] = right[c];
                right[c] = tmp;
            }
        }
    }
    return FC_OK;
}

fc_status_t fc_image_flip_vertical_inplace(fc_image_t *image)
{
    int channels = 0;
    fc_status_t status = fc_transform_validate(image, &channels);
    if (status != FC_OK) {
        return status;
    }
    uint32_t half = image->height / 2u;
    size_t row_bytes = (size_t)image->width * (size_t)channels;
    for (uint32_t y = 0u; y < half; y++) {
        uint32_t other = image->height - 1u - y;
        uint8_t *top = image->data + (size_t)y * image->stride;
        uint8_t *bottom = image->data + (size_t)other * image->stride;
        for (size_t i = 0u; i < row_bytes; i++) {
            uint8_t tmp = top[i];
            top[i] = bottom[i];
            bottom[i] = tmp;
        }
    }
    return FC_OK;
}

fc_status_t fc_image_rotate(const fc_image_t *src, fc_rotation_t rotation, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (rotation != FC_ROTATE_90_CW && rotation != FC_ROTATE_90_CCW && rotation != FC_ROTATE_180) {
        return FC_ERR_INVALID_ARG;
    }
    int channels = 0;
    fc_status_t status = fc_transform_validate(src, &channels);
    if (status != FC_OK) {
        return status;
    }
    uint32_t dst_width = src->width;
    uint32_t dst_height = src->height;
    if (rotation == FC_ROTATE_90_CW || rotation == FC_ROTATE_90_CCW) {
        dst_width = src->height;
        dst_height = src->width;
    }
    fc_image_t *dst = NULL;
    status = fc_image_create(dst_width, dst_height, src->format, &dst);
    if (status != FC_OK) {
        return status;
    }
    for (uint32_t dy = 0u; dy < dst_height; dy++) {
        for (uint32_t dx = 0u; dx < dst_width; dx++) {
            uint32_t sx;
            uint32_t sy;
            if (rotation == FC_ROTATE_90_CW) {
                /* Forward map (sx,sy) -> (src_h-1-sy, sx); invert for dst -> src. */
                sx = dy;
                sy = src->height - 1u - dx;
            } else if (rotation == FC_ROTATE_90_CCW) {
                /* Forward map (sx,sy) -> (sy, src_w-1-sx); invert for dst -> src. */
                sx = src->width - 1u - dy;
                sy = dx;
            } else {
                sx = src->width - 1u - dx;
                sy = src->height - 1u - dy;
            }
            fc_transform_copy_pixel(dst, dx, dy, src, sx, sy, channels);
        }
    }
    *out = dst;
    return FC_OK;
}
