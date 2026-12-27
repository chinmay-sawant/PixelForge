#pragma once
#include <stddef.h>
#include <stdint.h>
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Parses VPS/SPS/PPS from Annex B data (or hvcc in codec_private) and
   fills out (codec H265, w/h from SPS, fps from VUI timing if present). */
fc_status_t fc_h265_probe(const uint8_t *data, size_t len, const uint8_t *codec_private,
                          size_t cp_len, fc_video_stream_info_t *out);
/* Always FC_ERR_UNSUPPORTED (decoder not implemented; see docs/eval_h265.md). */
fc_status_t fc_h265_decode_frame(const uint8_t *data, size_t len,
                                 const uint8_t *codec_private, size_t cp_len,
                                 fc_image_t **out);

#ifdef __cplusplus
}
#endif
