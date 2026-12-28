#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_audio.h"
#include "fc_buffer.h"
#ifdef __cplusplus
extern "C" {
#endif

/* FLAC decoding (clean-room): STREAMINFO, VORBIS_COMMENT metadata, frames
   with constant/verbatim/fixed/LPC subframes, Rice residual coding
   (partitions order 0-5), wasted-bits. Output sample format: 16-bit ->
   S16, 24-bit -> S24, 32-bit -> S32; lower bit depths are left-shifted
   into S16. Encoding is declared below. */
fc_status_t fc_flac_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out);
fc_status_t fc_flac_decode_file(const char *path, fc_audio_buffer_t **out);
fc_status_t fc_flac_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                          fc_audio_metadata_t *meta); /* meta may be NULL */

/* FLAC encoding: fixed predictors 0-4 and LPC orders 1-8/12 with
   precision search, stereo decorrelation modes chosen per frame,
   Rice coding with partition order search 0..4, all by exact
   simulated bit count against verbatim. Input formats U8/S16/S24/S32
   are converted to the stream bits-per-sample (8/16/24/32); F32
   input is quantized to S32. */
fc_status_t fc_flac_encode(const fc_audio_buffer_t *buf, fc_buffer_t *out);
fc_status_t fc_flac_encode_file(const fc_audio_buffer_t *buf, const char *path);

#ifdef __cplusplus
}
#endif
