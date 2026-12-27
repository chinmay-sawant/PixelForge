#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

#define FC_IMAGE_MAX_DIMENSION 16384u
#define FC_IMAGE_MAX_PIXELS (64u * 1024u * 1024u)

typedef enum {
    FC_PIXFMT_UNKNOWN = 0,
    FC_PIXFMT_GRAY8,
    FC_PIXFMT_GRAY_ALPHA8,
    FC_PIXFMT_RGB24,
    FC_PIXFMT_BGR24,
    FC_PIXFMT_RGBA32,
    FC_PIXFMT_BGRA32
} fc_pixel_format_t;

typedef struct {
    uint8_t r, g, b, a;
} fc_pixel_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    fc_pixel_format_t format;
    uint8_t *data;    /* row-major, stride bytes per row, no padding rows owned past rows-1 */
    size_t stride;    /* bytes per row */
    size_t data_size; /* stride * height */
} fc_image_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    fc_pixel_format_t format;
    int channels;
    int bits_per_pixel;
    size_t stride;
    size_t data_size;
} fc_image_info_t;

int fc_image_num_channels(fc_pixel_format_t format);
int fc_image_bits_per_pixel(fc_pixel_format_t format);
fc_status_t fc_image_stride_for_width(uint32_t width, fc_pixel_format_t format, size_t *out);
fc_status_t fc_image_validate_dimensions(uint32_t width, uint32_t height);
/* Zero dimensions, unknown format, or over-limit sizes return an error. */
fc_status_t fc_image_create(uint32_t width, uint32_t height, fc_pixel_format_t format,
                            fc_image_t **out);
void fc_image_destroy(fc_image_t *image); /* NULL-safe */
fc_status_t fc_image_clone(const fc_image_t *src, fc_image_t **out);
fc_status_t fc_image_get_info(const fc_image_t *image, fc_image_info_t *out);
fc_status_t fc_image_fill(const fc_image_t *image, fc_pixel_t color);
fc_status_t fc_image_get_pixel(const fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t *out);
fc_status_t fc_image_set_pixel(fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t color);
/* Converts between any two supported formats. Alpha defaults to 255 when the
   source has none; gray uses ITU-R BT.601 luma weights. */
fc_status_t fc_image_convert(const fc_image_t *src, fc_pixel_format_t format, fc_image_t **out);

#ifdef __cplusplus
}
#endif
