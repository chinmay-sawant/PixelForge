#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_audio.h"
#ifdef __cplusplus
extern "C" {
#endif

/* MPEG audio Layer III decoding (clean-room): MPEG 1/2/2.5, mono, stereo
   and joint stereo (including intensity/MS), free-format bitrate is
   unsupported. Output is S16 interleaved. Layer I/II returns
   FC_ERR_UNSUPPORTED. ID3v2 tags are skipped; an ID3v1 trailer fills
   probe metadata when present. A Xing/Info frame with a LAME-extension
   tag trims encoder delay/padding (probe frame counts match). */
fc_status_t fc_mp3_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out);
fc_status_t fc_mp3_decode_file(const char *path, fc_audio_buffer_t **out);
fc_status_t fc_mp3_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                         fc_audio_metadata_t *meta); /* meta may be NULL; frames may be 0 if unknown */

#ifdef __cplusplus
}
#endif
