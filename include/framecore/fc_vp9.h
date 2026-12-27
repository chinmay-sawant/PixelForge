#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#include "fc_video.h"
#ifdef __cplusplus
extern "C" {
#endif

/* VP9 (evaluation tier): probing parses only the uncompressed frame
   header (VP9 bitstream spec section 6.2); pixel decoding is not
   implemented and fc_vp9_decode_frame always returns
   FC_ERR_UNSUPPORTED. See docs/eval_vp9.md for the full-decode
   requirements assessment. */

/* Parses the leading fields of one VP9 frame (no container headers).
   On success out->codec is FC_VIDEO_CODEC_VP9. For a keyframe (and for
   an intra-only inter frame) out->width/out->height hold the coded
   frame size from frame_size(). For a regular inter frame they stay
   0: its size comes from a reference frame buffer, which a single
   frame does not carry. For a show-existing frame they also stay 0
   (the shown frame's size is not signalled in this frame). All other
   fields are zeroed except duration_us (-1, unknown). A frame_marker
   other than 2, a profile-3 reserved bit of 1, or a keyframe sync
   code other than 0x498342 yields FC_ERR_INVALID_FORMAT; running out
   of input yields FC_ERR_TRUNCATED. */
fc_status_t fc_vp9_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out);

/* Evaluation tier: no VP9 pixel decode. For non-NULL arguments this
   always returns FC_ERR_UNSUPPORTED and sets *out to NULL. */
fc_status_t fc_vp9_decode_frame(const uint8_t *data, size_t len, fc_image_t **out);

#ifdef __cplusplus
}
#endif
