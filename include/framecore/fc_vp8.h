#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#include "fc_video.h"
#ifdef __cplusplus
extern "C" {
#endif

/* VP8 (evaluation tier): probing parses the uncompressed frame header
   plus the literal (L(n), probability-128 bool-decoder) fields of the
   compressed frame header up to the refresh flags (RFC 6386 sections
   9.1, 9.2-9.10, 19.1, 19.2); pixel decoding is not implemented and
   fc_vp8_decode_frame always returns FC_ERR_UNSUPPORTED. See
   docs/eval_vp8.md for the full-decode requirements assessment. */

/* Parses the header of one VP8 frame (no container headers).
   On success out->codec is FC_VIDEO_CODEC_VP8. For a keyframe
   out->width/out->height hold the coded frame size (the low 14 bits
   of each 16-bit size field; the top 2 bits are a display scale that
   does not change the coded size). For an interframe they stay 0:
   an interframe header carries no size, which comes from the most
   recent keyframe. show_frame does not affect probing: a frame with
   show_frame==0 still has its header parsed and reported. All other
   fields are zeroed except duration_us (-1, unknown). A keyframe
   whose start code is not 0x9d012a, a version above 3, or a coded
   size of zero / beyond fc_image limits yields
   FC_ERR_INVALID_FORMAT; running out of input (including a first
   partition extending past len) yields FC_ERR_TRUNCATED. Note that
   an interframe tag has no magic bytes, so probe acceptance of an
   interframe only means its header fields were consumable. */
fc_status_t fc_vp8_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out);

/* Evaluation tier: no VP8 pixel decode. For non-NULL arguments this
   always returns FC_ERR_UNSUPPORTED and sets *out to NULL. */
fc_status_t fc_vp8_decode_frame(const uint8_t *data, size_t len, fc_image_t **out);

#ifdef __cplusplus
}
#endif
