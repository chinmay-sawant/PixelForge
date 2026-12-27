#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_buffer.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

/* PNG decode: color types 0, 2, 3, 4, 6 at bit depths 1, 2, 4, 8, 16
   (16-bit samples reduced to 8, sub-byte gray packed per spec), all five
   row filters, interlace type 0 only. Adam7 returns FC_ERR_UNSUPPORTED.
   Encode: 8-bit gray/RGB/RGBA depending on source format. */
fc_status_t fc_png_decode(const uint8_t *data, size_t len, fc_image_t **out);
fc_status_t fc_png_decode_file(const char *path, fc_image_t **out);
fc_status_t fc_png_encode(const fc_image_t *image, fc_buffer_t *out);
fc_status_t fc_png_encode_file(const fc_image_t *image, const char *path);

#ifdef __cplusplus
}
#endif
