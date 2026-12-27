#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#include "fc_video.h"
#ifdef __cplusplus
extern "C" {
#endif

/* H.264 (AVC) decoder: intra-only subset.
 *
 * Evaluation notes (this agent):
 *  - NAL splitting: Annex B start codes (3/4 byte) with emulation
 *    prevention removal, and AVCC length-prefixed samples when
 *    codec_private contains an avcC record (lengthSizeMinusOne
 *    1/2/4-byte lengths; 3-byte length size is invalid per spec). Both
 *    paths produce an RBSP NAL list (header byte + payload).
 *  - SPS/PPS parsing covers the fields needed for intra CAVLC decode:
 *    4:2:0 only (chroma_format_idc==1), frame_mbs_only==1 only
 *    (MBAFF/fields), pic_order_cnt_type 0 or 2 (type 1 parsed but
 *    offsets ignored - only lsb fields are read where present),
 *    cropping, VUI timing (num_units_in_tick/time_scale -> fps).
 *    Other chroma formats / field pictures return
 *    FC_ERR_UNSUPPORTED from probe and decode.
 *  - Decode: CAVLC and CABAC I-slices only (slice_type 2/7, incl.
 *    all-intra; CABAC requires deblocking disabled, see below).
 *    P/B slices, separate colour planes, and
 *    deblocking-filter-enabled pictures return
 *    FC_ERR_UNSUPPORTED (probe still works for CABAC/P/B streams).
 *    Deblocking: decode proceeds only when deblocking is disabled
 *    in the slice header (disable_deblocking_filter_idc==1). When
 *    filtering is enabled (idc==0 or 2, or the PPS omits the control
 *    fields, which infers idc==0) the output would differ from a
 *    filtering decoder, so decode returns FC_ERR_UNSUPPORTED rather
 *    than wrong pixels. The test fixture is encoded with x264
 *    -x264opts no-deblock (which sets idc==1; note that x264's
 *    -deblock alpha:beta only sets the filter offsets).
 *  - CAVLC includes I_NxN (4x4 intra), I_PCM, and I_16x16 modes,
 *    chroma DC/AC, 4x4 integer inverse transform, dequantisation
 *    (scaling lists when present, chroma QP mapping; QP==0
 *    transform-bypass pictures return FC_ERR_UNSUPPORTED), intra prediction from
 *    already decoded neighbours (unavailable neighbours substituted
 *    per spec defaults), and BT.601/BT.709 limited/full-range
 *    YCbCr->RGB24 with nearest-neighbour chroma upsampling.
 *    Output is cropped to SPS display dimensions.
 *  - Exp-Golomb reading is bounds checked; garbage/truncated input
 *    yields clean FC_ERR_INVALID_FORMAT / FC_ERR_TRUNCATED, never UB.
 */

/* Decodes one access unit (Annex B bytestream or AVCC length-prefixed
   samples when codec_private contains avcC). Intra (I-slice) CAVLC
   and CABAC (deblocking disabled) pictures are supported; other
   cases return FC_ERR_UNSUPPORTED. */
fc_status_t fc_h264_decode_frame(const uint8_t *data, size_t len,
                                 const uint8_t *codec_private, size_t cp_len,
                                 fc_image_t **out);
/* Parses SPS (from the stream or avcC) into info: codec H264, w/h, fps if timing present. */
fc_status_t fc_h264_probe(const uint8_t *data, size_t len,
                          const uint8_t *codec_private, size_t cp_len,
                          fc_video_stream_info_t *out);

#ifdef __cplusplus
}
#endif
