#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

/* H.264 P-slice inter probe: CAVLC baseline P slices only.
 *
 * Parses the first P slice of an access unit and reports macroblock
 * types and motion vectors for the first macroblock row only.
 * Evaluation prototype. It does not reconstruct pixels, does not
 * deblock, and does not keep reference pictures between calls.
 *
 * fc_h264_mv_t.sub_mb_type encoding:
 *  -1 (FC_H264_P_SKIP): P_Skip macroblock, inferred from mb_skip_run.
 *    The reported motion vector is the P_Skip derivation of
 *    H.264 clause 8.4.1.1. In the first macroblock row the neighbour
 *    above is unavailable, so the derivation gives (0, 0).
 *  0..30: the raw mb_type of a coded macroblock (H.264 Tables
 *    7-11 and 7-13). Values 0 to 4 are the inter types
 *    P_L0_16x16, P_L0_L0_16x8, P_L0_L0_8x16, P_8x8, P_8x8ref0.
 *    Values 5 to 30 are the intra types (subtract 5 for the I-slice
 *    table: 5 is I_NxN, 6..29 are I_16x16, 30 is I_PCM). For the
 *    intra types the reported motion vector is (0, 0).
 *  100..103 (FC_H264_P_8X8_SUB_BASE + sub_mb_type[0]): used instead
 *    of 3 or 4 for P_8x8 and P_8x8ref0 macroblocks, and gives the
 *    sub_mb_type of the top-left 8x8 sub-macroblock. 100 means one
 *    8x8 partition, 101 two 8x4 partitions, 102 two 4x8 partitions,
 *    103 four 4x4 partitions.
 *
 * For partitioned macroblocks the reported motion vector is the
 * vector of the top-left partition. Motion vectors are in
 * quarter-pel units.
 *
 * Unsupported cases return FC_ERR_UNSUPPORTED: CABAC streams,
 * transform_8x8_mode, slice groups (num_slice_groups_minus1 > 0),
 * picture or field parameters outside the 4:2:0 frame-only subset,
 * a first P slice that does not start at the first macroblock,
 * ref_pic_list_reordering entries, and adaptive memory management
 * in dec_ref_pic_marking. Weighted prediction tables are parsed
 * and skipped when present. Deblocking header fields are parsed
 * and ignored.
 */
#define FC_H264_P_SKIP (-1)
#define FC_H264_P_8X8_SUB_BASE 100

typedef struct {
    int16_t mvx, mvy; /* quarter-pel units */
    int sub_mb_type;  /* encoding documented above */
} fc_h264_mv_t;

/* data is one access unit (Annex B bytestream, or an AVCC sample
 * when codec_private holds an avcC record). The first P slice in
 * the access unit is parsed. On success *out_count is the number
 * of entries written to out_mvs, at most max_mvs and at most the
 * coded macroblock width. On failure *out_count is 0. */
fc_status_t fc_h264_p_probe_first_row(const uint8_t *data, size_t len, const uint8_t *codec_private,
                                      size_t cp_len, fc_h264_mv_t *out_mvs, uint32_t max_mvs,
                                      uint32_t *out_count);

/* Stateful CAVLC P-frame decoder (no deblocking).
 *
 * The state keeps the SPS/PPS parsed so far, a ring of up to 16
 * previously decoded pictures as coded-size YCbCr planes (newest
 * first, bounded by the SPS max_num_ref_frames sliding window;
 * list 0 without reordering is frame_num-descending), and
 * frame_num/POC tracking.
 * Each call decodes one access unit (Annex B, or AVCC using
 * codec_private SPS/PPS when present) and returns the picture as
 * RGB24 in *out (caller destroys it with fc_image_destroy):
 *
 *  - An AU whose slices are all I slices is decoded through the
 *    intra decoder fc_h264_decode_frame (included in this TU under
 *    a renamed symbol, see fc_h264_p.c) and the resulting RGB image
 *    is converted back to YCbCr planes (BT.601 limited-range
 *    integer approximation, or full-range when the SPS says so) to
 *    become the reference. That RGB round trip differs slightly
 *    from the encoder's original YUV reference, so P pictures drift
 *    a little versus a native YUV reference (measured in the test).
 *  - An AU whose slices are all P slices is decoded here: full
 *    macroblock rows, P_Skip / 16x16 / 16x8 / 8x16 / 8x8
 *    sub-partitions, intra macroblocks inside the P slice, luma
 *    6-tap half-pel and 8-tap quarter-pel motion compensation,
 *    chroma bilinear eighth-pel compensation, CAVLC residual
 *    reconstruction (dequantisation with the flat scaling list,
 *    4x4 inverse transform). The result replaces the reference.
 *    frame_num must be the previous frame's +1 (modulo the SPS
 *    wrap), otherwise FC_ERR_INVALID_FORMAT and the reference is
 *    dropped (resynchronise at the next I picture).
 *
 * Unsupported cases return FC_ERR_UNSUPPORTED: CABAC streams,
 * weighted prediction (pps weighted_pred_flag), deblocking enabled
 * in the slice header (disable idc != 1; encode fixtures with
 * x264 no-deblock), custom scaling lists in the SPS/PPS,
 * transform_8x8_mode, reference list reordering, adaptive memory
 * management, a ref_idx past the retained ring, mixed I/P access
 * units, B/SP/SI slices, and field pictures. On any decode error
 * *out is NULL and the retained references are dropped. */
typedef struct fc_h264_decoder_state fc_h264_decoder_state_t;

fc_h264_decoder_state_t *fc_h264_decoder_create(void);
void fc_h264_decoder_destroy(fc_h264_decoder_state_t *state);
fc_status_t fc_h264_decode_frame_with_ref(fc_h264_decoder_state_t *state, const uint8_t *data,
                                          size_t len, const uint8_t *codec_private, size_t cp_len,
                                          fc_image_t **out);

#ifdef __cplusplus
}
#endif
