#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_buffer.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Windows BMP, BITMAPINFOHEADER and later. Decode: 24/32 bpp uncompressed,
   8 bpp palette. Encode: 24 bpp, or 32 bpp when the source has alpha. */
fc_status_t fc_bmp_decode(const uint8_t *data, size_t len, fc_image_t **out);
fc_status_t fc_bmp_decode_file(const char *path, fc_image_t **out);
fc_status_t fc_bmp_encode(const fc_image_t *image, fc_buffer_t *out);
fc_status_t fc_bmp_encode_file(const fc_image_t *image, const char *path);

#ifdef __cplusplus
}
#endif
