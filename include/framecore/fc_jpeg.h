#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_buffer.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Baseline JPEG (SOF0), Huffman coding, 8-bit samples. Decode supports
   1x1, 2x1, 2x2 chroma sampling, restart markers, 1-4 components
   (1 = gray, 3 = YCbCr, 4 = CMYK/YCCK treated as unsupported unless simple).
   Progressive JPEG (SOF2) returns FC_ERR_UNSUPPORTED.
   Encode writes baseline 4:4:4, quality 1..100, standard luminance and
   chrominance tables. Alpha is dropped. */
fc_status_t fc_jpeg_decode(const uint8_t *data, size_t len, fc_image_t **out);
fc_status_t fc_jpeg_decode_file(const char *path, fc_image_t **out);
fc_status_t fc_jpeg_encode(const fc_image_t *image, fc_buffer_t *out, int quality);
fc_status_t fc_jpeg_encode_file(const fc_image_t *image, const char *path, int quality);

#ifdef __cplusplus
}
#endif
