#pragma once
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

fc_status_t fc_image_crop(const fc_image_t *src, uint32_t x, uint32_t y, uint32_t width,
                          uint32_t height, fc_image_t **out);
fc_status_t fc_image_flip_horizontal(const fc_image_t *src, fc_image_t **out);
fc_status_t fc_image_flip_vertical(const fc_image_t *src, fc_image_t **out);
fc_status_t fc_image_flip_horizontal_inplace(fc_image_t *image);
fc_status_t fc_image_flip_vertical_inplace(fc_image_t *image);

typedef enum { FC_ROTATE_90_CW = 0, FC_ROTATE_90_CCW = 1, FC_ROTATE_180 = 2 } fc_rotation_t;

fc_status_t fc_image_rotate(const fc_image_t *src, fc_rotation_t rotation, fc_image_t **out);

typedef enum {
    FC_RESIZE_NEAREST = 0,
    FC_RESIZE_BILINEAR = 1,
    FC_RESIZE_BICUBIC = 2,
    FC_RESIZE_LANCZOS = 3
} fc_resize_filter_t;

fc_status_t fc_image_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                            fc_resize_filter_t filter, fc_image_t **out);

#ifdef __cplusplus
}
#endif
