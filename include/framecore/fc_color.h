#pragma once
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float h; /* [0, 360) */
    float s; /* [0, 1] */
    float v; /* [0, 1] */
} fc_hsv_t;

typedef struct {
    float y; /* [0, 255] */
    float u; /* roughly [-128, 127], BT.601 */
    float v; /* roughly [-128, 127], BT.601 */
} fc_yuv_t;

void fc_rgb_to_hsv(uint8_t r, uint8_t g, uint8_t b, fc_hsv_t *out);
void fc_hsv_to_rgb(const fc_hsv_t *in, fc_pixel_t *out); /* out->a set to 255 */
void fc_rgb_to_yuv(uint8_t r, uint8_t g, uint8_t b, fc_yuv_t *out);
void fc_yuv_to_rgb(const fc_yuv_t *in, fc_pixel_t *out); /* out->a set to 255 */

#ifdef __cplusplus
}
#endif
