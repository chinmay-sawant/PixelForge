#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_buffer.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Binary P6 (RGB24), P5 (GRAY8) and ASCII P3/P2 PPM/PGM. */
fc_status_t fc_ppm_decode(const uint8_t *data, size_t len, fc_image_t **out);
fc_status_t fc_ppm_decode_file(const char *path, fc_image_t **out);
fc_status_t fc_ppm_encode(const fc_image_t *image, fc_buffer_t *out);
fc_status_t fc_ppm_encode_file(const fc_image_t *image, const char *path);

#ifdef __cplusplus
}
#endif
