#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#include "fc_video.h"
#ifdef __cplusplus
extern "C" {
#endif

/* AV1 (AOMedia AV1 Video Codec, low-overhead bitstream format) support is
   evaluation-tier only: an OBU walk plus sequence-header parsing for probing.
   No frame decoding is implemented; see docs/eval_av1.md for what a full
   decoder would require.

   fc_av1_probe walks OBUs (temporal delimiter, sequence header, metadata,
   padding, and skippable reserved types that carry a size) until the first
   frame header (type 3), frame (type 6), or tile group (type 4) OBU, or the
   end of the buffer, and reports the dimensions from the last sequence
   header seen before that point, plus a frame rate when the sequence header
   carries timing info with equal_picture_count. The uncompressed_header in
   a frame header OBU is not parsed. Parsing of the sequence header stops
   right after max_frame_width/height; later fields (frame_id_numbers_present,
   filter/screen-content/order-hint/render-size/color-config toggles, film
   grain) are not read.

   The input must be a raw OBU stream (low-overhead bitstream format, as in
   an .obu/.av1 file or an IVF AV1 sample payload). ISO-BMFF AV1 samples are
   length-prefixed OBUs and the codec configuration is an AV1CodecConfigurationRecord
   (av1C), which has no length prefix here and cannot be probed directly: a
   container layer must extract sequence_header_obu from av1C and pass this
   function an OBU stream. There is deliberately no codec_private parameter. */
fc_status_t fc_av1_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out);
/* Always returns FC_ERR_UNSUPPORTED (and sets *out to NULL when out is
   non-NULL); AV1 frame decoding is not implemented. */
fc_status_t fc_av1_decode_frame(const uint8_t *data, size_t len, fc_image_t **out);

#ifdef __cplusplus
}
#endif
