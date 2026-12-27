#pragma once
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

fc_status_t fc_image_to_grayscale(const fc_image_t *src, fc_image_t **out);
fc_status_t fc_image_box_blur(const fc_image_t *src, uint32_t radius, fc_image_t **out);
fc_status_t fc_image_gaussian_blur(const fc_image_t *src, double sigma, fc_image_t **out);
fc_status_t fc_image_sharpen(const fc_image_t *src, float amount, fc_image_t **out);
fc_status_t fc_image_edge_detect(const fc_image_t *src, fc_image_t **out);
/* brightness in [-255, 255] added per channel; contrast is a multiplier, 1.0 = unchanged. */
fc_status_t fc_image_adjust_brightness_contrast(fc_image_t *image, int brightness, float contrast);
fc_status_t fc_image_adjust_saturation(fc_image_t *image,
                                       float saturation); /* 0 = gray, 1 = unchanged */
fc_status_t fc_image_adjust_brightness_contrast_copy(const fc_image_t *src, int brightness,
                                                     float contrast, fc_image_t **out);
fc_status_t fc_image_adjust_saturation_copy(const fc_image_t *src, float saturation,
                                            fc_image_t **out);
/* Source-over compositing of src onto dst in place at (dst_x, dst_y), clipped
   to dst bounds. opacity in [0, 1] scales source alpha. */
fc_status_t fc_image_alpha_composite(fc_image_t *dst, const fc_image_t *src, int32_t dst_x,
                                     int32_t dst_y, float opacity);
fc_pixel_t fc_alpha_blend_pixel(fc_pixel_t fg, fc_pixel_t bg, float opacity);

#ifdef __cplusplus
}
#endif
