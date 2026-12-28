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
/* Bounded zlib decompress: like fc_zlib_decompress, but aborts with
   FC_ERR_OVERFLOW as soon as this call would produce more than max_out
   bytes (bytes already in *out do not count against max_out), instead of
   inflating up to the global 512 MiB cap first. On overflow *out holds a
   partial prefix of at most max_out new bytes; the caller frees it. */
fc_status_t fc_zlib_decompress_bounded(const uint8_t *in, size_t in_len, size_t max_out,
                                       fc_buffer_t *out);
/* LZ77 + fixed-Huffman compression (stored-block fallback per block
   when incompressible). Valid deflate/zlib streams. */
fc_status_t fc_deflate_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out);
fc_status_t fc_zlib_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out);

#ifdef __cplusplus
}
#endif
