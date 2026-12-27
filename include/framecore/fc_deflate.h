#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_buffer.h"
#ifdef __cplusplus
extern "C" {
#endif

uint32_t fc_crc32(const uint8_t *data, size_t len);
uint32_t fc_adler32(const uint8_t *data, size_t len);

fc_status_t fc_deflate_decompress(const uint8_t *in, size_t in_len, fc_buffer_t *out);
fc_status_t fc_zlib_decompress(const uint8_t *in, size_t in_len, fc_buffer_t *out);
/* Stored-block compression. Valid deflate/zlib streams, not optimal size. */
fc_status_t fc_deflate_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out);
fc_status_t fc_zlib_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out);

#ifdef __cplusplus
}
#endif
