#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_audio.h"
#ifdef __cplusplus
extern "C" {
#endif

/* ADTS AAC decoding (clean-room): AAC LC profile, channel configurations
   1 (mono) and 2 (stereo), no SBR/PS. Output is S16 interleaved.
   Other profiles, channel configurations, LATM and raw-data blocks without
   ADTS headers return FC_ERR_UNSUPPORTED. */
fc_status_t fc_aac_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out);
fc_status_t fc_aac_decode_file(const char *path, fc_audio_buffer_t **out);
fc_status_t fc_aac_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                         fc_audio_metadata_t *meta); /* meta may be NULL; frames may be 0 if unknown */

#ifdef __cplusplus
}
#endif
