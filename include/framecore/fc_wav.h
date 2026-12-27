#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_audio.h"
#include "fc_buffer.h"
#ifdef __cplusplus
extern "C" {
#endif

/* RIFF/WAVE PCM (8 unsigned, 16, 24, 32-bit) and IEEE float (tag 3),
   including WAVE_FORMAT_EXTENSIBLE with a PCM or float subformat.
   A-law/mu-law and compressed tags return FC_ERR_UNSUPPORTED. */
fc_status_t fc_wav_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out);
fc_status_t fc_wav_decode_file(const char *path, fc_audio_buffer_t **out);
fc_status_t fc_wav_encode(const fc_audio_buffer_t *buf, fc_buffer_t *out);
fc_status_t fc_wav_encode_file(const fc_audio_buffer_t *buf, const char *path);
/* Parses headers only. frames comes from the data chunk size. meta may be
   NULL; LIST INFO strings (INAM/IART/IPRD/ICMT/IYEAR) fill it when present. */
fc_status_t fc_wav_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                         fc_audio_metadata_t *meta);

#ifdef __cplusplus
}
#endif
