/* Standard feature test macro. The underscore name is reserved by design. */
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _POSIX_C_SOURCE 200809L
#include "fc_accel_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

/*
 * VA-API hardware H.264 decode entry (Linux).
 *
 * No va.h is available in this build environment, so the VA-API
 * declarations needed here are declared locally below: scalar/opaque
 * handle typedefs, VAConfigAttrib, the H.264 picture/slice/IQ-matrix
 * parameter structs, VAImage/VAImageFormat, and function-pointer
 * typedefs for the symbols resolved with dlopen("libva.so.2") /
 * dlopen("libva-drm.so.2") at runtime. Nothing here links against
 * libva at compile time. Layouts verified against libva-dev headers
 * (extracted to /tmp, libva 2.14.0): offsets asserted below with
 * _Static_assert, and cross-checked in a /tmp compile that includes
 * both the real <va/va.h> and this file and static-asserts that the
 * offsets of the real and local structs agree field by field.
 *
 * What this file does, in order:
 *   1. Validate arguments exactly like fc_h264_decode_frame()
 *      (NULL out / NULL data / zero length -> FC_ERR_INVALID_ARG).
 *   2. Collect NAL units: length-prefixed AVCC samples plus SPS/PPS
 *      from an avcC codec_private, or Annex B units from the sample.
 *      Anything else -> FC_ERR_UNSUPPORTED. H.265 / VP8 / VP9 / AV1 /
 *      MPEG-2 etc. are deliberately out of scope for this backend.
 *   3. Parse SPS (dimensions, profile, POC/frame-num lengths, VUI
 *      colour info), the PPS referenced by the slice, and every
 *      slice header. Scope accepted here: progressive frames only,
 *      non-separate-plane 4:2:0, I slices of an IDR picture only,
 *      no reference-list modifications, no weighted prediction, no
 *      FMO (num_slice_groups_minus1 == 0), no signalled scaling
 *      lists (SPS seq_scaling_matrix_present_flag or PPS
 *      pic_scaling_matrix_present_flag set -> FC_ERR_UNSUPPORTED;
 *      when absent the spec-inferred flat lists of 16 are sent).
 *      Any parse failure -> FC_ERR_UNSUPPORTED.
 *   4. Open /dev/dri/renderD128. Absent (including this development
 *      host, which has no /dev/dri node at all) -> FC_ERR_UNSUPPORTED
 *      immediately, before any dlopen.
 *   5. dlopen libva.so.2 + libva-drm.so.2 (+ libdrm.so.2, optional:
 *      libva-drm depends on it, its absence surfaces via init
 *      failure), resolve the symbols, then vaGetDisplayDRM(fd) +
 *      vaInitialize.
 *   6. Pick a profile with vaQueryConfigProfiles honoring the SPS
 *      profile_idc and confirm VA_RT_FORMAT_YUV420 via
 *      vaGetConfigAttributes, then vaCreateConfig +
 *      vaCreateSurfaces + vaCreateContext. Both the surface and the
 *      context are created at the coded (macroblock-aligned)
 *      dimensions: va.h documents vaCreateContext's picture size as
 *      the coded size, and the picture parameters below carry coded
 *      macroblock counts, so a surface at the cropped display size
 *      would be too small whenever SPS cropping removes padding.
 *   7. Build VAPictureParameterBufferH264 (CurrPic = the single
 *      target surface; ReferenceFrames all invalid: this stateless
 *      one-shot entry has no DPB, so only IDR pictures decode),
 *      VAIQMatrixBufferH264 (flat 16 lists), one
 *      VASliceParameterBufferH264 buffer holding every slice, and
 *      one VASliceDataBuffer holding the slice NALs concatenated
 *      with start codes / length prefixes stripped and emulation
 *      prevention bytes retained verbatim (the convention of the
 *      libva sample apps and the Intel driver: the driver strips
 *      them itself, guided by slice_data_bit_offset). Submit with
 *      vaBeginPicture / vaRenderPicture / vaEndPicture, then sync
 *      through vaSyncSurface2 with a 2 second timeout when libva
 *      resolves it, falling back to vaSyncSurface when the symbol
 *      is absent or the driver reports it unimplemented. A timeout
 *      from vaSyncSurface2 becomes FC_ERR_UNSUPPORTED rather than
 *      retrying the unbounded call behind it (wave 10, see
 *      docs/GPU_VAAPI.md). The untimed vaSyncSurface fallback still
 *      blocks until the picture completes or the driver errors, so
 *      on a libva build without the timed call a hung GPU or driver
 *      hangs this caller indefinitely. That residual risk stays
 *      only on the fallback path.
 *   8. Export the surface: vaDeriveImage (falling back to
 *      vaQueryImageFormats + vaCreateImage + vaGetImage), map NV12
 *      or I420/YV12 planes honoring pitches/offsets, apply the SPS
 *      crop offsets (in luma samples; chroma is sampled at the
 *      cropped coordinates divided by two) when copying into a
 *      display-sized image, and convert YUV->RGB24 on the CPU
 *      (BT.601 limited-range by default;
 *      BT.709 coefficients when SPS VUI matrix_coeffs == 1; full
 *      range when video_full_range_flag == 1), then unmap and
 *      destroy the image, destroy the VA buffers, and tear the
 *      session down in reverse order on every path.
 */

#if defined(FC_GPU_ENABLED) && defined(__linux__)

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include "framecore/fc_alloc.h"

/* ------------------------------------------------------------------ */
/* Minimal VA-API typedefs (no va.h available).                       */
/* ------------------------------------------------------------------ */

typedef void *fc_vaapi_display_t;       /* VADisplay (opaque) */
typedef uint32_t fc_vaapi_surface_id_t; /* VASurfaceID */
typedef uint32_t fc_vaapi_config_id_t;  /* VAConfigID */
typedef uint32_t fc_vaapi_context_id_t; /* VAContextID */
typedef uint32_t fc_vaapi_buffer_id_t;  /* VABufferID */
typedef uint32_t fc_vaapi_image_id_t;   /* VAImageID */
typedef int fc_vaapi_status_t;          /* VAStatus */
typedef int fc_vaapi_profile_t;         /* VAProfile */
typedef int fc_vaapi_entrypoint_t;      /* VAEntrypoint */

#define FC_VAAPI_STATUS_OK 0
/* vaSyncSurface2 results (libva 2.14 va.h, verified wave 10). */
#define FC_VAAPI_STATUS_UNIMPLEMENTED 0x14 /* VA_STATUS_ERROR_UNIMPLEMENTED */
#define FC_VAAPI_STATUS_TIMEDOUT 0x26      /* VA_STATUS_ERROR_TIMEDOUT */
/* vaSyncSurface2 timeout budget: 2 seconds in its nanosecond units. */
#define FC_VAAPI_SYNC_TIMEOUT_NS 2000000000ULL
#define FC_VAAPI_RT_FORMAT_YUV420 0x00000001u /* VA_RT_FORMAT_YUV420 */
/* vaGetConfigAttributes sets an unsupported attribute to this
   (VA_ATTRIB_NOT_SUPPORTED); such a config must not be selected. */
#define FC_VAAPI_ATTRIB_NOT_SUPPORTED 0x80000000u
/* VAConfigAttribType: VAConfigAttribRTFormat is the first enumerator. */
#define FC_VAAPI_ATTRIB_RT_FORMAT 0
/* Enum values verified against libva 2.14 va.h (wave 5 had the H.264
   profiles and VAEntrypointVLD off by one: baseline was written 6 for
   what is really VAProfileH264Main, and VLD 0 for VAEntrypointVideoProc;
   corrected here so a real driver sees the intended config). */
#define FC_VAAPI_PROFILE_NONE (-1)           /* VAProfileNone */
#define FC_VAAPI_PROFILE_H264_BASELINE 5     /* VAProfileH264Baseline */
#define FC_VAAPI_PROFILE_H264_MAIN 6         /* VAProfileH264Main */
#define FC_VAAPI_PROFILE_H264_HIGH 7         /* VAProfileH264High */
#define FC_VAAPI_PROFILE_H264_CONSTRAINED 13 /* VAProfileH264ConstrainedBaseline */
#define FC_VAAPI_ENTRYPOINT_VLD 1            /* VAEntrypointVLD: decode */
/* vaCreateContext flag for progressive (non-interlaced) frames:
   VA_PROGRESSIVE is 0x1 in va.h, and va.h defines no interlaced
   counterpart for this call. The SPS parser rejects
   frame_mbs_only_flag == 0, so this is the only flag ever passed. */
#define FC_VAAPI_PROGRESSIVE 1
/* VABufferType values (libva 2.14 va.h, verified). */
#define FC_VAAPI_BUF_PICTURE_PARAM 0 /* VAPictureParameterBufferType */
#define FC_VAAPI_BUF_IQ_MATRIX 1     /* VAIQMatrixBufferType */
#define FC_VAAPI_BUF_SLICE_PARAM 4   /* VASliceParameterBufferType */
#define FC_VAAPI_BUF_SLICE_DATA 5    /* VASliceDataBufferType */
/* VA_SLICE_DATA_FLAG_ALL: whole slice in the buffer. */
#define FC_VAAPI_SLICE_DATA_FLAG_ALL 0u
/* VAPictureH264 flags. */
#define FC_VAAPI_PICTURE_H264_INVALID 0x00000001u
#define FC_VAAPI_PICTURE_H264_SHORT_TERM 0x00000008u
#define FC_VAAPI_INVALID_SURFACE 0xffffffffu /* VA_INVALID_SURFACE */
/* VA_FOURCC values for the planar formats supported on export. */
#define FC_VAAPI_FOURCC_NV12 0x3231564eu
#define FC_VAAPI_FOURCC_I420 0x30323449u
#define FC_VAAPI_FOURCC_YV12 0x32315659u
#define FC_VAAPI_PADDING_LOW 4
#define FC_VAAPI_PADDING_MEDIUM 8

/* VAConfigAttrib: { VAConfigAttribType type; unsigned int value; }. */
typedef struct {
    int type;
    uint32_t value;
} fc_vaapi_config_attrib_t;

/*
 * VAImageFormat (va.h): eight unsigned int fields plus reserved[4].
 * Layouts verified against libva-dev headers (extracted /tmp),
 * offsets asserted below. Wave 5 declared format without the
 * reserved words and VAImage with a bogus data pointer; the real
 * VAImage has no data member (planes are reached by mapping
 * VAImage.buf) and carries buf/data_size/num_planes and the palette
 * fields below. Both corrected here.
 */
typedef struct {
    uint32_t fourcc;
    uint32_t byte_order;
    uint32_t bits_per_pixel;
    uint32_t depth;
    uint32_t red_mask;
    uint32_t green_mask;
    uint32_t blue_mask;
    uint32_t alpha_mask;
    uint32_t va_reserved[FC_VAAPI_PADDING_LOW];
} fc_vaapi_image_format_t;

typedef struct {
    fc_vaapi_image_id_t image_id;
    fc_vaapi_image_format_t format;
    fc_vaapi_buffer_id_t buf;
    uint16_t width;
    uint16_t height;
    uint32_t data_size;
    uint32_t num_planes;
    uint32_t pitches[3];
    uint32_t offsets[3];
    int32_t num_palette_entries;
    int32_t entry_bytes;
    int8_t component_order[4];
    uint32_t va_reserved[FC_VAAPI_PADDING_LOW];
} fc_vaapi_image_t;

/* VAPictureH264 (va.h). */
typedef struct {
    fc_vaapi_surface_id_t picture_id;
    uint32_t frame_idx;
    uint32_t flags;
    int32_t top_field_order_cnt;
    int32_t bottom_field_order_cnt;
    uint32_t va_reserved[FC_VAAPI_PADDING_LOW];
} fc_vaapi_picture_h264_t;

/*
 * VAPictureParameterBufferH264 (va.h). Minimal copy containing only
 * the fields this backend fills; layout (including the FMO words and
 * the reserved tail) is kept whole so offsets match the real struct.
 */
typedef struct {
    fc_vaapi_picture_h264_t curr_pic;
    fc_vaapi_picture_h264_t reference_frames[16];
    uint16_t picture_width_in_mbs_minus1;
    uint16_t picture_height_in_mbs_minus1;
    uint8_t bit_depth_luma_minus8;
    uint8_t bit_depth_chroma_minus8;
    uint8_t num_ref_frames;
    /* va.h bit names in trailing comments; most fields are unnamed
       padding because values are written via .value shifts (see
       fc_vaapi_build_picture_param), never through .bits. One member
       per union keeps a name (assigned in the builder) so the struct
       has named members under -Wpedantic. */
    union {
        struct {
            uint32_t : 2; /* chroma_format_idc */
            uint32_t : 1; /* residual_colour_transform_flag */
            uint32_t : 1; /* gaps_in_frame_num_value_allowed_flag */
            uint32_t : 1; /* frame_mbs_only_flag */
            uint32_t : 1; /* mb_adaptive_frame_field_flag */
            uint32_t : 1; /* direct_8x8_inference_flag */
            uint32_t min_luma_bi_pred_size8x8 : 1;
            uint32_t : 4; /* log2_max_frame_num_minus4 */
            uint32_t : 2; /* pic_order_cnt_type */
            uint32_t : 4; /* log2_max_pic_order_cnt_lsb_minus4 */
            uint32_t : 1; /* delta_pic_order_always_zero_flag */
        } bits;
        uint32_t value;
    } seq_fields;
    uint8_t num_slice_groups_minus1;
    uint8_t slice_group_map_type;
    uint16_t slice_group_change_rate_minus1;
    int8_t pic_init_qp_minus26;
    int8_t pic_init_qs_minus26;
    int8_t chroma_qp_index_offset;
    int8_t second_chroma_qp_index_offset;
    /* Same unnamed-padding rationale as seq_fields above. */
    union {
        struct {
            uint32_t : 1; /* entropy_coding_mode_flag */
            uint32_t : 1; /* weighted_pred_flag */
            uint32_t : 2; /* weighted_bipred_idc */
            uint32_t : 1; /* transform_8x8_mode_flag */
            uint32_t field_pic_flag : 1;
            uint32_t : 1; /* constrained_intra_pred_flag */
            uint32_t : 1; /* pic_order_present_flag */
            uint32_t : 1; /* deblocking_filter_control_present_flag */
            uint32_t : 1; /* redundant_pic_cnt_present_flag */
            uint32_t : 1; /* reference_pic_flag */
        } bits;
        uint32_t value;
    } pic_fields;
    uint16_t frame_num;
    uint32_t va_reserved[FC_VAAPI_PADDING_MEDIUM];
} fc_vaapi_picture_param_h264_t;

/* VAIQMatrixBufferH264 (va.h; VAQMatrixBufferH264 in older drafts). */
typedef struct {
    uint8_t scaling_list4x4[6][16];
    uint8_t scaling_list8x8[2][64];
    uint32_t va_reserved[FC_VAAPI_PADDING_LOW];
} fc_vaapi_iq_matrix_h264_t;

/* VASliceParameterBufferBase (va.h): the first three words of every
   slice parameter buffer, including the H.264 one below. */
typedef struct {
    uint32_t slice_data_size;
    uint32_t slice_data_offset;
    uint32_t slice_data_flag;
} fc_vaapi_slice_param_base_t;

/* VASliceParameterBufferH264 (va.h), full layout. Note there are no
   dec_ref_pic_marking fields in this struct in libva 2.14: marking
   is implicit in the IDR / reference_pic_flag picture fields, so the
   slice-header marking bits are parsed (to advance the bit reader
   correctly) but have no VA field to land in. */
typedef struct {
    uint32_t slice_data_size;
    uint32_t slice_data_offset;
    uint32_t slice_data_flag;
    uint16_t slice_data_bit_offset;
    uint16_t first_mb_in_slice;
    uint8_t slice_type;
    uint8_t direct_spatial_mv_pred_flag;
    uint8_t num_ref_idx_l0_active_minus1;
    uint8_t num_ref_idx_l1_active_minus1;
    uint8_t cabac_init_idc;
    int8_t slice_qp_delta;
    uint8_t disable_deblocking_filter_idc;
    int8_t slice_alpha_c0_offset_div2;
    int8_t slice_beta_offset_div2;
    fc_vaapi_picture_h264_t ref_pic_list0[32];
    fc_vaapi_picture_h264_t ref_pic_list1[32];
    uint8_t luma_log2_weight_denom;
    uint8_t chroma_log2_weight_denom;
    uint8_t luma_weight_l0_flag;
    int16_t luma_weight_l0[32];
    int16_t luma_offset_l0[32];
    uint8_t chroma_weight_l0_flag;
    int16_t chroma_weight_l0[32][2];
    int16_t chroma_offset_l0[32][2];
    uint8_t luma_weight_l1_flag;
    int16_t luma_weight_l1[32];
    int16_t luma_offset_l1[32];
    uint8_t chroma_weight_l1_flag;
    int16_t chroma_weight_l1[32][2];
    int16_t chroma_offset_l1[32][2];
    uint32_t va_reserved[FC_VAAPI_PADDING_LOW];
} fc_vaapi_slice_param_h264_t;

/*
 * Offset assertions: every value below was read from the real libva
 * 2.14 headers in /tmp before being written here (see the file
 * comment). They pin this file's declarations to the verified ABI;
 * if a future libva renumbers a field these fail at compile time
 * instead of corrupting a driver silently.
 */
_Static_assert(sizeof(fc_vaapi_config_attrib_t) == 8, "VAConfigAttrib size");
_Static_assert(sizeof(fc_vaapi_picture_h264_t) == 36, "VAPictureH264 size");
_Static_assert(offsetof(fc_vaapi_picture_h264_t, frame_idx) == 4, "VAPictureH264.frame_idx");
_Static_assert(offsetof(fc_vaapi_picture_h264_t, flags) == 8, "VAPictureH264.flags");
_Static_assert(offsetof(fc_vaapi_picture_h264_t, bottom_field_order_cnt) == 16,
               "VAPictureH264.BottomFieldOrderCnt");
_Static_assert(sizeof(fc_vaapi_picture_param_h264_t) == 672, "VAPictureParameterBufferH264 size");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, reference_frames) == 36,
               "picparam.ReferenceFrames");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, picture_width_in_mbs_minus1) == 612,
               "picparam.picture_width_in_mbs_minus1");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, picture_height_in_mbs_minus1) == 614,
               "picparam.picture_height_in_mbs_minus1");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, bit_depth_luma_minus8) == 616,
               "picparam.bit_depth_luma_minus8");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, num_ref_frames) == 618,
               "picparam.num_ref_frames");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, seq_fields) == 620, "picparam.seq_fields");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, pic_init_qp_minus26) == 628,
               "picparam.pic_init_qp_minus26");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, pic_fields) == 632, "picparam.pic_fields");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, frame_num) == 636, "picparam.frame_num");
_Static_assert(offsetof(fc_vaapi_picture_param_h264_t, va_reserved) == 640, "picparam.reserved");
_Static_assert(sizeof(fc_vaapi_iq_matrix_h264_t) == 240, "VAIQMatrixBufferH264 size");
_Static_assert(offsetof(fc_vaapi_iq_matrix_h264_t, scaling_list8x8) == 96,
               "iqmatrix.ScalingList8x8");
_Static_assert(offsetof(fc_vaapi_iq_matrix_h264_t, va_reserved) == 224, "iqmatrix.reserved");
_Static_assert(sizeof(fc_vaapi_slice_param_base_t) == 12, "VASliceParameterBufferBase size");
_Static_assert(offsetof(fc_vaapi_slice_param_base_t, slice_data_flag) == 8, "slicebase.flag");
_Static_assert(sizeof(fc_vaapi_slice_param_h264_t) == 3128, "VASliceParameterBufferH264 size");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, slice_data_bit_offset) == 12,
               "sliceparam.slice_data_bit_offset");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, first_mb_in_slice) == 14,
               "sliceparam.first_mb_in_slice");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, slice_type) == 16, "sliceparam.slice_type");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, slice_qp_delta) == 21,
               "sliceparam.slice_qp_delta");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, ref_pic_list0) == 28,
               "sliceparam.RefPicList0");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, ref_pic_list1) == 1180,
               "sliceparam.RefPicList1");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, luma_log2_weight_denom) == 2332,
               "sliceparam.luma_log2_weight_denom");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, luma_weight_l0) == 2336,
               "sliceparam.luma_weight_l0");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, chroma_weight_l0) == 2466,
               "sliceparam.chroma_weight_l0");
_Static_assert(offsetof(fc_vaapi_slice_param_h264_t, va_reserved) == 3112, "sliceparam.reserved");
_Static_assert(sizeof(fc_vaapi_image_format_t) == 48, "VAImageFormat size");
_Static_assert(offsetof(fc_vaapi_image_format_t, va_reserved) == 32, "VAImageFormat.reserved");
_Static_assert(sizeof(fc_vaapi_image_t) == 120, "VAImage size");
_Static_assert(offsetof(fc_vaapi_image_t, format) == 4, "VAImage.format");
_Static_assert(offsetof(fc_vaapi_image_t, buf) == 52, "VAImage.buf");
_Static_assert(offsetof(fc_vaapi_image_t, width) == 56, "VAImage.width");
_Static_assert(offsetof(fc_vaapi_image_t, data_size) == 60, "VAImage.data_size");
_Static_assert(offsetof(fc_vaapi_image_t, num_planes) == 64, "VAImage.num_planes");
_Static_assert(offsetof(fc_vaapi_image_t, pitches) == 68, "VAImage.pitches");
_Static_assert(offsetof(fc_vaapi_image_t, offsets) == 80, "VAImage.offsets");
_Static_assert(offsetof(fc_vaapi_image_t, num_palette_entries) == 92,
               "VAImage.num_palette_entries");

/* Function-pointer typedefs for the symbols resolved at runtime. */
/* va.h declares the version outputs as int *, not uint32_t *. */
typedef fc_vaapi_status_t (*fc_vaapi_initialize_fn)(fc_vaapi_display_t display, int *major_version,
                                                    int *minor_version);
typedef fc_vaapi_status_t (*fc_vaapi_terminate_fn)(fc_vaapi_display_t display);
typedef fc_vaapi_display_t (*fc_vaapi_get_display_drm_fn)(int fd);
typedef fc_vaapi_status_t (*fc_vaapi_query_config_profiles_fn)(fc_vaapi_display_t display,
                                                               fc_vaapi_profile_t *profile_list,
                                                               int *num_profiles);
typedef fc_vaapi_status_t (*fc_vaapi_query_config_entrypoints_fn)(
    fc_vaapi_display_t display, fc_vaapi_profile_t profile, fc_vaapi_entrypoint_t *entrypoint_list,
    int *num_entrypoints);
typedef int (*fc_vaapi_max_num_profiles_fn)(fc_vaapi_display_t display);
typedef fc_vaapi_status_t (*fc_vaapi_get_config_attributes_fn)(
    fc_vaapi_display_t display, fc_vaapi_profile_t profile, fc_vaapi_entrypoint_t entrypoint,
    fc_vaapi_config_attrib_t *attrib_list, int num_attribs);
typedef fc_vaapi_status_t (*fc_vaapi_create_config_fn)(
    fc_vaapi_display_t display, fc_vaapi_profile_t profile, fc_vaapi_entrypoint_t entrypoint,
    fc_vaapi_config_attrib_t *attrib_list, int num_attribs, fc_vaapi_config_id_t *config_id);
typedef fc_vaapi_status_t (*fc_vaapi_create_context_fn)(fc_vaapi_display_t display,
                                                        fc_vaapi_config_id_t config_id, int width,
                                                        int height, int flag,
                                                        fc_vaapi_surface_id_t *render_targets,
                                                        int num_render_targets,
                                                        fc_vaapi_context_id_t *context_id);
typedef fc_vaapi_status_t (*fc_vaapi_create_surfaces_fn)(
    fc_vaapi_display_t display, uint32_t format, uint32_t width, uint32_t height,
    fc_vaapi_surface_id_t *surfaces, uint32_t num_surfaces, fc_vaapi_config_attrib_t *attrib_list,
    uint32_t num_attribs);
typedef fc_vaapi_status_t (*fc_vaapi_destroy_surfaces_fn)(fc_vaapi_display_t display,
                                                          fc_vaapi_surface_id_t *surfaces,
                                                          int num_surfaces);
typedef fc_vaapi_status_t (*fc_vaapi_destroy_context_fn)(fc_vaapi_display_t display,
                                                         fc_vaapi_context_id_t context_id);
typedef fc_vaapi_status_t (*fc_vaapi_destroy_config_fn)(fc_vaapi_display_t display,
                                                        fc_vaapi_config_id_t config_id);
typedef fc_vaapi_status_t (*fc_vaapi_create_buffer_fn)(fc_vaapi_display_t display,
                                                       fc_vaapi_context_id_t context, int type,
                                                       uint32_t size, uint32_t num_elements,
                                                       void *data, fc_vaapi_buffer_id_t *buf_id);
typedef fc_vaapi_status_t (*fc_vaapi_destroy_buffer_fn)(fc_vaapi_display_t display,
                                                        fc_vaapi_buffer_id_t buffer_id);
typedef fc_vaapi_status_t (*fc_vaapi_derive_image_fn)(fc_vaapi_display_t display,
                                                      fc_vaapi_surface_id_t surface,
                                                      fc_vaapi_image_t *image);
typedef fc_vaapi_status_t (*fc_vaapi_query_image_formats_fn)(fc_vaapi_display_t display,
                                                             fc_vaapi_image_format_t *format_list,
                                                             int *num_formats);
typedef fc_vaapi_status_t (*fc_vaapi_get_image_fn)(fc_vaapi_display_t display,
                                                   fc_vaapi_surface_id_t surface, int x, int y,
                                                   uint32_t width, uint32_t height,
                                                   fc_vaapi_image_id_t image);
typedef int (*fc_vaapi_max_num_image_formats_fn)(fc_vaapi_display_t display);
/* Picture-stage symbols. */
typedef fc_vaapi_status_t (*fc_vaapi_begin_picture_fn)(fc_vaapi_display_t display,
                                                       fc_vaapi_context_id_t context_id,
                                                       fc_vaapi_surface_id_t render_target);
typedef fc_vaapi_status_t (*fc_vaapi_render_picture_fn)(fc_vaapi_display_t display,
                                                        fc_vaapi_context_id_t context_id,
                                                        fc_vaapi_buffer_id_t *buffers,
                                                        int num_buffers);
typedef fc_vaapi_status_t (*fc_vaapi_end_picture_fn)(fc_vaapi_display_t display,
                                                     fc_vaapi_context_id_t context_id);
typedef fc_vaapi_status_t (*fc_vaapi_sync_surface_fn)(fc_vaapi_display_t display,
                                                      fc_vaapi_surface_id_t render_target);
/* va.h: VAStatus vaSyncSurface2(VADisplay, VASurfaceID, uint64_t timeout_ns). */
typedef fc_vaapi_status_t (*fc_vaapi_sync_surface2_fn)(fc_vaapi_display_t display,
                                                       fc_vaapi_surface_id_t surface,
                                                       uint64_t timeout_ns);
typedef fc_vaapi_status_t (*fc_vaapi_create_image_fn)(fc_vaapi_display_t display,
                                                      fc_vaapi_image_format_t *format, int width,
                                                      int height, fc_vaapi_image_t *image);
typedef fc_vaapi_status_t (*fc_vaapi_map_buffer_fn)(fc_vaapi_display_t display,
                                                    fc_vaapi_buffer_id_t buffer_id, void **pbuf);
typedef fc_vaapi_status_t (*fc_vaapi_unmap_buffer_fn)(fc_vaapi_display_t display,
                                                      fc_vaapi_buffer_id_t buffer_id);
typedef fc_vaapi_status_t (*fc_vaapi_destroy_image_fn)(fc_vaapi_display_t display,
                                                       fc_vaapi_image_id_t image_id);

/*
 * There is no vaAcquireBufferInfo in libva (checked against the
 * libva.so.2.1400.0 exports on the development host: the buffer-export
 * symbol is vaAcquireBufferHandle). Surface export therefore uses
 * vaDeriveImage + vaMapBuffer(image.buf), falling back to
 * vaCreateImage + vaGetImage + vaMapBuffer(image.buf) exactly as the
 * libva 2.14 header prescribes for implementations without a
 * mappable derived image.
 */

typedef struct {
    void *va_handle;
    void *drm_handle;
    void *libdrm_handle;
    int fd;
    fc_vaapi_display_t display;
    fc_vaapi_initialize_fn initialize;
    fc_vaapi_terminate_fn terminate;
    fc_vaapi_get_display_drm_fn get_display_drm;
    fc_vaapi_query_config_profiles_fn query_config_profiles;
    fc_vaapi_query_config_entrypoints_fn query_config_entrypoints;
    fc_vaapi_max_num_profiles_fn max_num_profiles;
    fc_vaapi_get_config_attributes_fn get_config_attributes;
    fc_vaapi_create_config_fn create_config;
    fc_vaapi_create_context_fn create_context;
    fc_vaapi_create_surfaces_fn create_surfaces;
    fc_vaapi_destroy_surfaces_fn destroy_surfaces;
    fc_vaapi_destroy_context_fn destroy_context;
    fc_vaapi_destroy_config_fn destroy_config;
    fc_vaapi_begin_picture_fn begin_picture;
    fc_vaapi_render_picture_fn render_picture;
    fc_vaapi_end_picture_fn end_picture;
    fc_vaapi_sync_surface_fn sync_surface;
    fc_vaapi_sync_surface2_fn sync_surface2;
    fc_vaapi_create_image_fn create_image;
    fc_vaapi_map_buffer_fn map_buffer;
    fc_vaapi_unmap_buffer_fn unmap_buffer;
    fc_vaapi_destroy_image_fn destroy_image;
    fc_vaapi_create_buffer_fn create_buffer;
    fc_vaapi_destroy_buffer_fn destroy_buffer;
    fc_vaapi_derive_image_fn derive_image;
    fc_vaapi_query_image_formats_fn query_image_formats;
    fc_vaapi_get_image_fn get_image;
    fc_vaapi_max_num_image_formats_fn max_num_image_formats;
    int initialized;
    int config_created;
    int surface_created;
    int context_created;
    fc_vaapi_config_id_t config_id;
    fc_vaapi_surface_id_t surface_id;
    fc_vaapi_context_id_t context_id;
} fc_vaapi_session_t;

static void fc_vaapi_session_init(fc_vaapi_session_t *session)
{
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(session, 0, sizeof(*session));
    session->fd = -1;
}

/* Resolve one symbol; memcpy avoids the pedantic object-to-function
   pointer conversion (same idiom as fc_platform_backends.c). Every
   memcpy in this group copies sizeof(void *) bytes from a void *
   into a function pointer member or a void **, so the length is one
   pointer and cannot overrun either side. */
static int fc_vaapi_resolve(void *handle, const char *name, void **out)
{
    void *symbol;

    if (handle == NULL || out == NULL) {
        return 0;
    }
    *out = NULL;
    symbol = dlsym(handle, name);
    if (symbol == NULL) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)out, (const void *)&symbol, sizeof(symbol));
    return 1;
}

static int fc_vaapi_resolve_all(fc_vaapi_session_t *session)
{
    void *raw = NULL;

    if (!fc_vaapi_resolve(session->va_handle, "vaInitialize", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->initialize, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaTerminate", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->terminate, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaQueryConfigProfiles", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->query_config_profiles, (const void *)&raw, sizeof(raw));
    /* Entrypoint/profile-count queries are optional individually:
       profile selection falls back to the attribute check alone
       when they are absent (see fc_vaapi_select_profile). */
    if (fc_vaapi_resolve(session->va_handle, "vaQueryConfigEntrypoints", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->query_config_entrypoints, (const void *)&raw, sizeof(raw));
    }
    if (fc_vaapi_resolve(session->va_handle, "vaMaxNumProfiles", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->max_num_profiles, (const void *)&raw, sizeof(raw));
    }
    if (!fc_vaapi_resolve(session->va_handle, "vaGetConfigAttributes", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->get_config_attributes, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateConfig", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->create_config, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateContext", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->create_context, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateSurfaces", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->create_surfaces, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroySurfaces", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->destroy_surfaces, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyContext", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->destroy_context, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyConfig", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->destroy_config, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaBeginPicture", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->begin_picture, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaRenderPicture", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->render_picture, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaEndPicture", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->end_picture, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaSyncSurface", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->sync_surface, (const void *)&raw, sizeof(raw));
    /* vaSyncSurface2 is optional: libva 2.14 declares it, older builds
       may not export it. Its absence keeps the untimed vaSyncSurface
       above as the only sync path (see fc_vaapi_sync_surface). */
    if (fc_vaapi_resolve(session->va_handle, "vaSyncSurface2", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->sync_surface2, (const void *)&raw, sizeof(raw));
    }
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateImage", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->create_image, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaMapBuffer", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->map_buffer, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaUnmapBuffer", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->unmap_buffer, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyImage", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->destroy_image, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateBuffer", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->create_buffer, (const void *)&raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyBuffer", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->destroy_buffer, (const void *)&raw, sizeof(raw));
    /* Surface-export symbols are optional individually: deriving an
       image needs vaDeriveImage, the fallback needs the other three;
       export fails cleanly later if neither path is usable. */
    if (fc_vaapi_resolve(session->va_handle, "vaDeriveImage", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->derive_image, (const void *)&raw, sizeof(raw));
    }
    if (fc_vaapi_resolve(session->va_handle, "vaQueryImageFormats", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->query_image_formats, (const void *)&raw, sizeof(raw));
    }
    if (fc_vaapi_resolve(session->va_handle, "vaGetImage", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->get_image, (const void *)&raw, sizeof(raw));
    }
    if (fc_vaapi_resolve(session->va_handle, "vaMaxNumImageFormats", &raw)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        (void)memcpy((void *)&session->max_num_image_formats, (const void *)&raw, sizeof(raw));
    }
    /* vaGetDisplayDRM lives in libva-drm.so.2, not libva.so.2. */
    if (!fc_vaapi_resolve(session->drm_handle, "vaGetDisplayDRM", &raw)) {
        return 0;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&session->get_display_drm, (const void *)&raw, sizeof(raw));
    return 1;
}

static void fc_vaapi_session_teardown(fc_vaapi_session_t *session)
{
    if (session->context_created && session->display != NULL && session->destroy_context != NULL) {
        (void)session->destroy_context(session->display, session->context_id);
    }
    if (session->surface_created && session->display != NULL && session->destroy_surfaces != NULL) {
        (void)session->destroy_surfaces(session->display, &session->surface_id, 1);
    }
    if (session->config_created && session->display != NULL && session->destroy_config != NULL) {
        (void)session->destroy_config(session->display, session->config_id);
    }
    if (session->initialized && session->display != NULL && session->terminate != NULL) {
        (void)session->terminate(session->display);
    }
    if (session->fd >= 0) {
        (void)close(session->fd);
        session->fd = -1;
    }
    /* Unload in dependency order: libva-drm depends on libva/libdrm. */
    if (session->drm_handle != NULL) {
        (void)dlclose(session->drm_handle);
        session->drm_handle = NULL;
    }
    if (session->libdrm_handle != NULL) {
        (void)dlclose(session->libdrm_handle);
        session->libdrm_handle = NULL;
    }
    if (session->va_handle != NULL) {
        (void)dlclose(session->va_handle);
        session->va_handle = NULL;
    }
    session->display = NULL;
}

/* Sync the target surface, preferring the timed vaSyncSurface2 when
   libva resolved it. A VA_STATUS_ERROR_TIMEDOUT after the 2 second
   budget becomes FC_ERR_UNSUPPORTED with no retry: falling back to
   the unbounded vaSyncSurface at that point would undo the timeout.
   VA_STATUS_ERROR_UNIMPLEMENTED means the driver does not offer the
   timed entry point, so the untimed call is used. When the symbol did
   not resolve at all, vaSyncSurface is used directly and keeps its
   unbounded wait (the residual risk noted in the file header). */
static fc_status_t fc_vaapi_sync_surface(fc_vaapi_session_t *session)
{
    fc_vaapi_status_t status;

    if (session == NULL || session->display == NULL || session->sync_surface == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    if (session->sync_surface2 != NULL) {
        status =
            session->sync_surface2(session->display, session->surface_id, FC_VAAPI_SYNC_TIMEOUT_NS);
        if (status == FC_VAAPI_STATUS_OK) {
            return FC_OK;
        }
        if (status == FC_VAAPI_STATUS_TIMEDOUT) {
            return FC_ERR_UNSUPPORTED;
        }
        if (status != FC_VAAPI_STATUS_UNIMPLEMENTED) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    return session->sync_surface(session->display, session->surface_id) == FC_VAAPI_STATUS_OK
               ? FC_OK
               : FC_ERR_UNSUPPORTED;
}

/* ------------------------------------------------------------------ */
/* SPS / PPS / slice-header parsing and NAL collection.                */
/*                                                                    */
/* Compact parsers written for the VA picture/slice parameter        */
/* buffers, mirroring the field order of H.264 seq_parameter_set_,   */
/* pic_parameter_set_ and slice_header(). Every failure maps to      */
/* FC_ERR_UNSUPPORTED: this backend treats "not a usable H.264 IDR   */
/* picture" like the probe scope did. The RBSP copies strip          */
/* emulation-prevention bytes (00 00 03 -> 00 00) for parsing only;  */
/* the bytes handed to the driver keep them (see file comment).      */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bitpos;
} fc_vaapi_bitreader_t;

static int fc_vaapi_br_bits(fc_vaapi_bitreader_t *br, int n, uint32_t *out)
{
    uint32_t value = 0u;
    int i;

    if (br == NULL || out == NULL || n < 0 || n > 32) {
        return 0;
    }
    *out = 0u;
    if (n == 0) {
        return 1;
    }
    if (br->bitpos > br->len * 8u || (size_t)n > br->len * 8u - br->bitpos) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        size_t byte_idx = br->bitpos >> 3;
        unsigned int bit_idx = 7u - (unsigned int)(br->bitpos & 7u);
        value = (value << 1) | (uint32_t)((br->data[byte_idx] >> bit_idx) & 1u);
        br->bitpos++;
    }
    *out = value;
    return 1;
}

static int fc_vaapi_br_ue(fc_vaapi_bitreader_t *br, uint32_t *out)
{
    uint32_t leading = 0u;
    uint32_t bit = 0u;
    uint32_t suffix = 0u;

    if (out == NULL) {
        return 0;
    }
    *out = 0u;
    for (;;) {
        if (!fc_vaapi_br_bits(br, 1, &bit)) {
            return 0;
        }
        if (bit != 0u) {
            break;
        }
        leading++;
        if (leading > 31u) {
            return 0;
        }
    }
    if (leading == 0u) {
        *out = 0u;
        return 1;
    }
    if (!fc_vaapi_br_bits(br, (int)leading, &suffix)) {
        return 0;
    }
    *out = ((1u << leading) - 1u) + suffix;
    return 1;
}

static int fc_vaapi_br_se(fc_vaapi_bitreader_t *br, int64_t *out)
{
    uint32_t code_num = 0u;

    if (out == NULL || !fc_vaapi_br_ue(br, &code_num)) {
        return 0;
    }
    if ((code_num & 1u) != 0u) {
        *out = (int64_t)((code_num + 1u) / 2u);
    } else {
        *out = -(int64_t)(code_num / 2u);
    }
    return 1;
}

/* Syntax bits excluding rbsp_stop_one_bit and its zero alignment. */
static size_t fc_vaapi_rbsp_content_bits(const uint8_t *data, size_t len)
{
    size_t trailing_zeros = 0u;
    size_t i = len;

    if (data == NULL) {
        return 0u;
    }
    while (i > 0u) {
        uint8_t b = data[i - 1u];
        if (b != 0u) {
            while ((b & 1u) == 0u) {
                trailing_zeros++;
                b = (uint8_t)(b >> 1);
            }
            break;
        }
        trailing_zeros += 8u;
        i--;
    }
    if (trailing_zeros >= len * 8u) {
        return 0u;
    }
    return len * 8u - trailing_zeros - 1u;
}

/* Copy raw RBSP bytes (after the NAL header) with emulation
   prevention removed. Caller frees with fc_mem_free(NULL, ...). */
static fc_status_t fc_vaapi_copy_rbsp(const uint8_t *raw, size_t raw_len, uint8_t **out,
                                      size_t *out_len)
{
    uint8_t *copy;
    size_t i;
    size_t w = 0u;

    if (raw == NULL || out == NULL || out_len == NULL || raw_len == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    *out = NULL;
    *out_len = 0u;
    copy = (uint8_t *)fc_mem_alloc(NULL, raw_len);
    if (copy == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    for (i = 0u; i < raw_len; i++) {
        if (i + 2u < raw_len && raw[i] == 0u && raw[i + 1u] == 0u && raw[i + 2u] == 3u) {
            copy[w] = 0u;
            w++;
            copy[w] = 0u;
            w++;
            i += 2u; /* loop step consumes the 0x03 */
        } else {
            copy[w] = raw[i];
            w++;
        }
    }
    *out = copy;
    *out_len = w;
    return FC_OK;
}

/* Skip seq/pic scaling lists without decoding them: list_count lists,
   each a present flag and, when present, 16 (lists 0..5) or 64
   entries. The caller rejects signalled lists outright; skipping is
   only needed to reach the fields after them. */
static int fc_vaapi_skip_scaling_lists(fc_vaapi_bitreader_t *br, uint32_t list_count)
{
    uint32_t i;

    for (i = 0u; i < list_count; i++) {
        uint32_t present = 0u;
        if (!fc_vaapi_br_bits(br, 1, &present)) {
            return 0;
        }
        if (present != 0u) {
            uint32_t size = i < 6u ? 16u : 64u;
            uint32_t j;
            int64_t last_scale = 8;
            int64_t next_scale = 8;
            for (j = 0u; j < size; j++) {
                int64_t delta = 0;
                if (next_scale != 0) {
                    int64_t combined;
                    if (!fc_vaapi_br_se(br, &delta)) {
                        return 0;
                    }
                    combined = last_scale + delta + 256;
                    next_scale = ((combined % 256) + 256) % 256;
                }
                last_scale = next_scale == 0 ? last_scale : next_scale;
            }
        }
    }
    return 1;
}

typedef struct {
    uint32_t sps_id;
    uint32_t profile_idc;
    uint32_t constraint_byte; /* SPS RBSP byte 1 (constraint flags) */
    uint32_t chroma_format_idc;
    uint32_t separate_colour_plane;
    uint32_t bit_depth_luma_minus8;
    uint32_t bit_depth_chroma_minus8;
    uint32_t log2_max_frame_num_minus4;
    uint32_t poc_type;
    uint32_t log2_max_poc_lsb_minus4;
    uint32_t delta_pic_order_always_zero;
    uint32_t max_num_ref_frames;
    uint32_t gaps_allowed;
    uint32_t pic_width_mbs_minus1;
    uint32_t pic_height_map_minus1;
    uint32_t frame_mbs_only;
    uint32_t mb_adaptive;
    uint32_t direct_8x8;
    uint32_t width; /* display pixels after cropping */
    uint32_t height;
    uint32_t coded_width;  /* macroblock dims: (pic_width_mbs_minus1+1)*16 */
    uint32_t coded_height; /* macroblock dims, frame_mbs_only factored in */
    uint32_t crop_left;    /* luma samples: crop_left syntax * SubWidthC (2) */
    uint32_t crop_top;     /* luma samples: crop_top syntax * crop_unit_y (2) */
    int full_range;        /* -1 unknown, 0 limited, 1 full */
    int matrix_coeffs;    /* -1 unknown */
    int colour_primaries; /* -1 unknown */
    int scaling_present;  /* seq_scaling_matrix_present_flag */
} fc_vaapi_sps_t;

/* Parse an SPS RBSP (NAL header already skipped) through the VUI
   colour fields. Fills sps (zeroed by the caller). Only progressive
   4:2:0 8-bit frames are accepted: everything else cannot land on
   the YUV420 surface this backend creates. */
static fc_status_t fc_vaapi_parse_sps(const uint8_t *rbsp, size_t len, fc_vaapi_sps_t *sps)
{
    fc_vaapi_bitreader_t br;
    uint32_t crop_flag = 0u;
    uint32_t crop_left = 0u;
    uint32_t crop_right = 0u;
    uint32_t crop_top = 0u;
    uint32_t crop_bottom = 0u;
    uint32_t sub_width = 2u;
    uint32_t sub_height = 2u;
    uint32_t crop_unit_x;
    uint32_t crop_unit_y;
    int64_t width;
    int64_t height;
    uint32_t discard = 0u;

    if (rbsp == NULL || sps == NULL || len < 4u) {
        return FC_ERR_UNSUPPORTED;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(sps, 0, sizeof(*sps));
    sps->full_range = -1;
    sps->matrix_coeffs = -1;
    sps->colour_primaries = -1;
    sps->chroma_format_idc = 1u;
    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    sps->profile_idc = (uint32_t)rbsp[0];
    sps->constraint_byte = (uint32_t)rbsp[1];
    {
        int skip_i;
        for (skip_i = 0; skip_i < 3; skip_i++) {
            if (!fc_vaapi_br_bits(&br, 8, &discard)) {
                return FC_ERR_UNSUPPORTED;
            }
        }
    }
    if (!fc_vaapi_br_ue(&br, &sps->sps_id)) {
        return FC_ERR_UNSUPPORTED;
    }
    if (sps->sps_id > 31u) {
        return FC_ERR_UNSUPPORTED;
    }

    if (sps->profile_idc == 100u || sps->profile_idc == 110u || sps->profile_idc == 122u ||
        sps->profile_idc == 244u || sps->profile_idc == 44u || sps->profile_idc == 83u ||
        sps->profile_idc == 86u || sps->profile_idc == 118u || sps->profile_idc == 128u ||
        sps->profile_idc == 138u || sps->profile_idc == 139u || sps->profile_idc == 134u ||
        sps->profile_idc == 135u) {
        uint32_t qpprime = 0u;
        if (!fc_vaapi_br_ue(&br, &sps->chroma_format_idc) || sps->chroma_format_idc > 3u) {
            return FC_ERR_UNSUPPORTED;
        }
        if (sps->chroma_format_idc == 3u) {
            if (!fc_vaapi_br_bits(&br, 1, &sps->separate_colour_plane)) {
                return FC_ERR_UNSUPPORTED;
            }
            if (sps->separate_colour_plane != 0u) {
                return FC_ERR_UNSUPPORTED;
            }
        }
        if (!fc_vaapi_br_ue(&br, &sps->bit_depth_luma_minus8) ||
            !fc_vaapi_br_ue(&br, &sps->bit_depth_chroma_minus8) ||
            !fc_vaapi_br_bits(&br, 1, &qpprime) || !fc_vaapi_br_bits(&br, 1, &discard)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)qpprime;
        sps->scaling_present = discard != 0u ? 1 : 0;
        if (discard != 0u &&
            !fc_vaapi_skip_scaling_lists(&br, sps->chroma_format_idc != 3u ? 8u : 12u)) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    /* YUV420 surface only: 4:2:0, 8-bit, non-separate planes. */
    if (sps->chroma_format_idc != 1u || sps->bit_depth_luma_minus8 != 0u ||
        sps->bit_depth_chroma_minus8 != 0u) {
        return FC_ERR_UNSUPPORTED;
    }

    if (!fc_vaapi_br_ue(&br, &sps->log2_max_frame_num_minus4) ||
        sps->log2_max_frame_num_minus4 > 12u || !fc_vaapi_br_ue(&br, &sps->poc_type) ||
        sps->poc_type > 2u) {
        return FC_ERR_UNSUPPORTED;
    }
    if (sps->poc_type == 0u) {
        if (!fc_vaapi_br_ue(&br, &sps->log2_max_poc_lsb_minus4) ||
            sps->log2_max_poc_lsb_minus4 > 12u) {
            return FC_ERR_UNSUPPORTED;
        }
    } else if (sps->poc_type == 1u) {
        uint32_t cycle_len = 0u;
        uint32_t k;
        int64_t offset_se = 0;
        if (!fc_vaapi_br_bits(&br, 1, &sps->delta_pic_order_always_zero) ||
            !fc_vaapi_br_se(&br, &offset_se) || !fc_vaapi_br_se(&br, &offset_se) ||
            !fc_vaapi_br_ue(&br, &cycle_len) || cycle_len > 255u) {
            return FC_ERR_UNSUPPORTED;
        }
        for (k = 0u; k < cycle_len; k++) {
            if (!fc_vaapi_br_se(&br, &offset_se)) {
                return FC_ERR_UNSUPPORTED;
            }
        }
    }
    if (!fc_vaapi_br_ue(&br, &sps->max_num_ref_frames) ||
        !fc_vaapi_br_bits(&br, 1, &sps->gaps_allowed) ||
        !fc_vaapi_br_ue(&br, &sps->pic_width_mbs_minus1) ||
        !fc_vaapi_br_ue(&br, &sps->pic_height_map_minus1) ||
        !fc_vaapi_br_bits(&br, 1, &sps->frame_mbs_only)) {
        return FC_ERR_UNSUPPORTED;
    }
    if (sps->pic_width_mbs_minus1 > 16383u / 16u || sps->pic_height_map_minus1 > 16383u / 16u) {
        return FC_ERR_UNSUPPORTED;
    }
    /* Progressive frames only this wave (see file comment). */
    if (sps->frame_mbs_only == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    if (!fc_vaapi_br_bits(&br, 1, &sps->direct_8x8) || !fc_vaapi_br_bits(&br, 1, &crop_flag)) {
        return FC_ERR_UNSUPPORTED;
    }
    if (crop_flag != 0u) {
        if (!fc_vaapi_br_ue(&br, &crop_left) || !fc_vaapi_br_ue(&br, &crop_right) ||
            !fc_vaapi_br_ue(&br, &crop_top) || !fc_vaapi_br_ue(&br, &crop_bottom)) {
            return FC_ERR_UNSUPPORTED;
        }
        if (crop_left > 16384u || crop_right > 16384u || crop_top > 16384u ||
            crop_bottom > 16384u) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    sub_width = 2u;
    sub_height = 2u;
    crop_unit_x = sub_width;
    crop_unit_y = sub_height * (2u - sps->frame_mbs_only);
    width = (int64_t)(sps->pic_width_mbs_minus1 + 1u) * 16 -
            (int64_t)(crop_left + crop_right) * (int64_t)crop_unit_x;
    height = (int64_t)(2u - sps->frame_mbs_only) * (int64_t)(sps->pic_height_map_minus1 + 1u) * 16 -
             (int64_t)(crop_top + crop_bottom) * (int64_t)crop_unit_y;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        return FC_ERR_UNSUPPORTED;
    }
    if (fc_image_validate_dimensions((uint32_t)width, (uint32_t)height) != FC_OK) {
        return FC_ERR_UNSUPPORTED;
    }
    sps->width = (uint32_t)width;
    sps->height = (uint32_t)height;
    /* Coded dimensions are what the surface, the context, and the
       picture parameters must agree on. Crop offsets are stored in
       luma samples (syntax value times its crop unit: 2 for both
       axes in 4:2:0 progressive frames) so the export copy can
       index luma directly and chroma at (offset + pixel) / 2. The
       width/height checks above already prove
       crop + display <= coded on both axes. */
    sps->coded_width = (sps->pic_width_mbs_minus1 + 1u) * 16u;
    sps->coded_height = (2u - sps->frame_mbs_only) * (sps->pic_height_map_minus1 + 1u) * 16u;
    sps->crop_left = crop_left * crop_unit_x;
    sps->crop_top = crop_top * crop_unit_y;

    /* VUI colour fields (best effort: a truncated/short VUI leaves
       the BT.601 limited defaults in place rather than failing a
       picture that decoded fine up to here). */
    {
        uint32_t vui = 0u;
        if (fc_vaapi_br_bits(&br, 1, &vui) && vui != 0u) {
            uint32_t flag = 0u;
            if (fc_vaapi_br_bits(&br, 1, &flag) && flag != 0u) {
                uint32_t idc = 0u;
                if (fc_vaapi_br_bits(&br, 8, &idc) && idc == 255u) {
                    (void)fc_vaapi_br_bits(&br, 16, &discard);
                    (void)fc_vaapi_br_bits(&br, 16, &discard);
                }
            }
            if (fc_vaapi_br_bits(&br, 1, &flag) && flag != 0u) {
                (void)fc_vaapi_br_bits(&br, 1, &discard); /* overscan appropriate */
            }
            if (fc_vaapi_br_bits(&br, 1, &flag) && flag != 0u) {
                uint32_t format = 0u;
                uint32_t range = 0u;
                (void)fc_vaapi_br_bits(&br, 3, &format);
                (void)format;
                if (fc_vaapi_br_bits(&br, 1, &range)) {
                    sps->full_range = range != 0u ? 1 : 0;
                }
                if (fc_vaapi_br_bits(&br, 1, &flag) && flag != 0u) {
                    uint32_t primaries = 0u;
                    uint32_t transfer = 0u;
                    uint32_t matrix = 0u;
                    (void)fc_vaapi_br_bits(&br, 8, &primaries);
                    (void)fc_vaapi_br_bits(&br, 8, &transfer);
                    (void)fc_vaapi_br_bits(&br, 8, &matrix);
                    sps->colour_primaries = (int)primaries;
                    sps->matrix_coeffs = (int)matrix;
                }
            }
        }
    }
    return FC_OK;
}

typedef struct {
    uint32_t pps_id;
    uint32_t sps_id;
    uint32_t entropy_coding_mode; /* 1 = CABAC */
    uint32_t bottom_field_pic_order_in_frame_present;
    uint32_t num_ref_idx_l0_default_active_minus1;
    uint32_t num_ref_idx_l1_default_active_minus1;
    uint32_t weighted_pred_flag;
    uint32_t weighted_bipred_idc;
    int64_t pic_init_qp_minus26;
    int64_t pic_init_qs_minus26;
    int64_t chroma_qp_index_offset;
    int64_t second_chroma_qp_index_offset;
    uint32_t deblocking_filter_control_present;
    uint32_t constrained_intra_pred_flag;
    uint32_t redundant_pic_cnt_present;
    uint32_t transform_8x8_mode;
    int scaling_present; /* pic_scaling_matrix_present_flag */
} fc_vaapi_pps_t;

/* Parse a PPS RBSP against its SPS. FMO (num_slice_groups_minus1 > 0)
   is rejected here; signalled scaling lists are skipped and flagged
   for the caller to reject. */
static fc_status_t fc_vaapi_parse_pps(const uint8_t *rbsp, size_t len, const fc_vaapi_sps_t *sps,
                                      fc_vaapi_pps_t *pps)
{
    fc_vaapi_bitreader_t br;
    uint32_t num_slice_groups = 0u;

    if (rbsp == NULL || sps == NULL || pps == NULL || len == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(pps, 0, sizeof(*pps));
    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    if (!fc_vaapi_br_ue(&br, &pps->pps_id) || pps->pps_id > 255u ||
        !fc_vaapi_br_ue(&br, &pps->sps_id) || pps->sps_id != sps->sps_id ||
        !fc_vaapi_br_bits(&br, 1, &pps->entropy_coding_mode) ||
        !fc_vaapi_br_bits(&br, 1, &pps->bottom_field_pic_order_in_frame_present) ||
        !fc_vaapi_br_ue(&br, &num_slice_groups) || num_slice_groups != 0u ||
        !fc_vaapi_br_ue(&br, &pps->num_ref_idx_l0_default_active_minus1) ||
        pps->num_ref_idx_l0_default_active_minus1 > 31u ||
        !fc_vaapi_br_ue(&br, &pps->num_ref_idx_l1_default_active_minus1) ||
        pps->num_ref_idx_l1_default_active_minus1 > 31u ||
        !fc_vaapi_br_bits(&br, 1, &pps->weighted_pred_flag) ||
        !fc_vaapi_br_bits(&br, 2, &pps->weighted_bipred_idc) ||
        !fc_vaapi_br_se(&br, &pps->pic_init_qp_minus26) ||
        !fc_vaapi_br_se(&br, &pps->pic_init_qs_minus26) ||
        !fc_vaapi_br_se(&br, &pps->chroma_qp_index_offset) || pps->chroma_qp_index_offset < -12 ||
        pps->chroma_qp_index_offset > 12 ||
        !fc_vaapi_br_bits(&br, 1, &pps->deblocking_filter_control_present) ||
        !fc_vaapi_br_bits(&br, 1, &pps->constrained_intra_pred_flag) ||
        !fc_vaapi_br_bits(&br, 1, &pps->redundant_pic_cnt_present)) {
        return FC_ERR_UNSUPPORTED;
    }
    pps->second_chroma_qp_index_offset = pps->chroma_qp_index_offset;

    /* Optional extension, present only when more_rbsp_data(). */
    {
        int no_more = 0;
        if ((sps->profile_idc == 66u || sps->profile_idc == 77u || sps->profile_idc == 88u) &&
            (sps->constraint_byte & 0xe0u) != 0u) {
            no_more = 1;
        }
        if (!no_more && fc_vaapi_rbsp_content_bits(rbsp, len) > br.bitpos) {
            uint32_t scaling = 0u;
            if (!fc_vaapi_br_bits(&br, 1, &pps->transform_8x8_mode) ||
                !fc_vaapi_br_bits(&br, 1, &scaling)) {
                return FC_ERR_UNSUPPORTED;
            }
            if (scaling != 0u) {
                uint32_t lists =
                    pps->transform_8x8_mode != 0u ? (sps->chroma_format_idc == 3u ? 12u : 8u) : 6u;
                pps->scaling_present = 1;
                if (!fc_vaapi_skip_scaling_lists(&br, lists)) {
                    return FC_ERR_UNSUPPORTED;
                }
            }
            if (!fc_vaapi_br_se(&br, &pps->second_chroma_qp_index_offset) ||
                pps->second_chroma_qp_index_offset < -12 ||
                pps->second_chroma_qp_index_offset > 12) {
                return FC_ERR_UNSUPPORTED;
            }
        }
    }
    return FC_OK;
}

typedef struct {
    uint8_t nal_type;
    uint8_t ref_idc;
    const uint8_t *raw; /* NAL header byte + raw RBSP, emulation kept */
    size_t raw_len;
    uint32_t first_mb;
    uint32_t slice_type_raw;
    uint32_t slice_type; /* normalised % 5: 2 = I */
    uint32_t frame_num;
    uint32_t idr_pic_id;
    uint32_t poc_lsb;
    int64_t delta_pic_order_cnt_bottom;
    uint32_t redundant_pic_cnt;
    uint32_t direct_spatial_mv_pred_flag;
    uint32_t num_ref_idx_l0_active_minus1;
    uint32_t num_ref_idx_l1_active_minus1;
    uint32_t cabac_init_idc;
    int64_t slice_qp_delta;
    uint32_t disable_deblocking_filter_idc;
    int32_t slice_alpha_c0_offset_div2; /* se(v) value as signalled */
    int32_t slice_beta_offset_div2;
    uint32_t slice_data_bit_offset; /* incl. NAL header byte, CABAC-aligned */
    uint32_t dec_ref_no_output;
    uint32_t dec_ref_long_term;
    uint32_t dec_ref_adaptive;
} fc_vaapi_slice_t;

/* Parse one slice header (RBSP copy supplied by the caller). Only
   the branches reachable on the way to a plain I slice are fully
   walked; reference-list modifications and weighted-prediction
   tables abort as unsupported, as permitted for this wave. The
   dec_ref_pic_marking bits are consumed and retained in the struct
   even though VASliceParameterBufferH264 has no field for them. */
static fc_status_t fc_vaapi_parse_slice_header(const uint8_t *rbsp, size_t len, uint8_t nal_type,
                                               uint8_t ref_idc, const fc_vaapi_sps_t *sps,
                                               const fc_vaapi_pps_t *pps, fc_vaapi_slice_t *slice)
{
    fc_vaapi_bitreader_t br;
    uint32_t v = 0u;
    int64_t se = 0;
    uint32_t nos;

    if (rbsp == NULL || sps == NULL || pps == NULL || slice == NULL || len == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(slice, 0, sizeof(*slice));
    slice->nal_type = nal_type;
    slice->ref_idc = ref_idc;
    slice->num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;
    slice->num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;
    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    if (!fc_vaapi_br_ue(&br, &slice->first_mb) || !fc_vaapi_br_ue(&br, &slice->slice_type_raw) ||
        slice->slice_type_raw > 9u || !fc_vaapi_br_ue(&br, &v) || v != pps->pps_id) {
        return FC_ERR_UNSUPPORTED;
    }
    nos = slice->slice_type_raw % 5u;
    slice->slice_type = nos;

    if (!fc_vaapi_br_bits(&br, (int)(sps->log2_max_frame_num_minus4 + 4u), &slice->frame_num)) {
        return FC_ERR_UNSUPPORTED;
    }
    if (nal_type == 5u) {
        if (!fc_vaapi_br_ue(&br, &slice->idr_pic_id)) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    if (sps->poc_type == 0u) {
        if (!fc_vaapi_br_bits(&br, (int)(sps->log2_max_poc_lsb_minus4 + 4u), &slice->poc_lsb)) {
            return FC_ERR_UNSUPPORTED;
        }
        if (pps->bottom_field_pic_order_in_frame_present != 0u &&
            !fc_vaapi_br_se(&br, &slice->delta_pic_order_cnt_bottom)) {
            return FC_ERR_UNSUPPORTED;
        }
    } else if (sps->poc_type == 1u && sps->delta_pic_order_always_zero == 0u) {
        if (!fc_vaapi_br_se(&br, &se) ||
            (pps->bottom_field_pic_order_in_frame_present != 0u && !fc_vaapi_br_se(&br, &se))) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    if (pps->redundant_pic_cnt_present != 0u && !fc_vaapi_br_ue(&br, &slice->redundant_pic_cnt)) {
        return FC_ERR_UNSUPPORTED;
    }

    if (nos == 1u) { /* B */
        if (!fc_vaapi_br_bits(&br, 1, &slice->direct_spatial_mv_pred_flag)) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    /* P, B, SP. The spec repeats this guard for ref_pic_list_modification
       below; merged into one block (cppcheck duplicateCondition). */
    if (nos == 0u || nos == 1u || nos == 3u) {
        uint32_t override_flag = 0u;
        if (!fc_vaapi_br_bits(&br, 1, &override_flag)) {
            return FC_ERR_UNSUPPORTED;
        }
        if (override_flag != 0u) {
            if (!fc_vaapi_br_ue(&br, &slice->num_ref_idx_l0_active_minus1) ||
                slice->num_ref_idx_l0_active_minus1 > 31u) {
                return FC_ERR_UNSUPPORTED;
            }
            if (nos == 1u && (!fc_vaapi_br_ue(&br, &slice->num_ref_idx_l1_active_minus1) ||
                              slice->num_ref_idx_l1_active_minus1 > 31u)) {
                return FC_ERR_UNSUPPORTED;
            }
        }
        /* ref_pic_list_modification(): any modification is out of
           scope for an IDR-only, reference-free decode. */
        if (!fc_vaapi_br_bits(&br, 1, &v)) {
            return FC_ERR_UNSUPPORTED;
        }
        if (v != 0u) {
            return FC_ERR_UNSUPPORTED;
        }
        if (nos == 1u) {
            if (!fc_vaapi_br_bits(&br, 1, &v)) {
                return FC_ERR_UNSUPPORTED;
            }
            if (v != 0u) {
                return FC_ERR_UNSUPPORTED;
            }
        }
    }
    if ((pps->weighted_pred_flag != 0u && (nos == 0u || nos == 3u)) ||
        (pps->weighted_bipred_idc == 2u && nos == 1u)) {
        return FC_ERR_UNSUPPORTED; /* pred_weight_table() present */
    }

    if (ref_idc != 0u) {
        if (nal_type == 5u) {
            if (!fc_vaapi_br_bits(&br, 1, &slice->dec_ref_no_output) ||
                !fc_vaapi_br_bits(&br, 1, &slice->dec_ref_long_term)) {
                return FC_ERR_UNSUPPORTED;
            }
        } else {
            uint32_t adaptive = 0u;
            if (!fc_vaapi_br_bits(&br, 1, &adaptive)) {
                return FC_ERR_UNSUPPORTED;
            }
            slice->dec_ref_adaptive = adaptive;
            if (adaptive != 0u) {
                for (;;) {
                    uint32_t mmco = 0u;
                    if (!fc_vaapi_br_ue(&br, &mmco)) {
                        return FC_ERR_UNSUPPORTED;
                    }
                    if (mmco == 0u) {
                        break;
                    }
                    if (mmco > 6u) {
                        return FC_ERR_UNSUPPORTED;
                    }
                    if ((mmco == 1u || mmco == 3u) && !fc_vaapi_br_ue(&br, &v)) {
                        return FC_ERR_UNSUPPORTED;
                    }
                    if ((mmco == 2u || mmco == 3u) && !fc_vaapi_br_ue(&br, &v)) {
                        return FC_ERR_UNSUPPORTED;
                    }
                    if (mmco >= 4u && !fc_vaapi_br_ue(&br, &v)) {
                        return FC_ERR_UNSUPPORTED;
                    }
                }
            }
        }
    }

    if (pps->entropy_coding_mode != 0u && nos != 2u && nos != 4u) {
        if (!fc_vaapi_br_ue(&br, &slice->cabac_init_idc) || slice->cabac_init_idc > 2u) {
            return FC_ERR_UNSUPPORTED;
        }
    }
    if (!fc_vaapi_br_se(&br, &slice->slice_qp_delta) || slice->slice_qp_delta < -26 ||
        slice->slice_qp_delta > 25) {
        return FC_ERR_UNSUPPORTED;
    }

    slice->disable_deblocking_filter_idc = 0u;
    if (pps->deblocking_filter_control_present != 0u) {
        uint32_t idc = 0u;
        if (!fc_vaapi_br_ue(&br, &idc) || idc > 2u) {
            return FC_ERR_UNSUPPORTED;
        }
        slice->disable_deblocking_filter_idc = idc;
        if (idc != 1u) {
            int64_t alpha = 0;
            int64_t beta = 0;
            if (!fc_vaapi_br_se(&br, &alpha) || !fc_vaapi_br_se(&br, &beta) || alpha < -6 ||
                alpha > 6 || beta < -6 || beta > 6) {
                return FC_ERR_UNSUPPORTED;
            }
            slice->slice_alpha_c0_offset_div2 = (int32_t)alpha;
            slice->slice_beta_offset_div2 = (int32_t)beta;
        }
    }

    if (pps->entropy_coding_mode != 0u) {
        /* cabac_alignment_one_bit run up to the byte boundary. */
        while ((br.bitpos & 7u) != 0u) {
            uint32_t bit = 0u;
            if (!fc_vaapi_br_bits(&br, 1, &bit)) {
                return FC_ERR_UNSUPPORTED;
            }
        }
    }
    if (br.bitpos + 8u > 0xffffu) {
        return FC_ERR_UNSUPPORTED;
    }
    /* VA slice_data_bit_offset counts bits from the NAL header byte
       through the slice header in the emulation-stripped stream. */
    slice->slice_data_bit_offset = (uint32_t)(br.bitpos + 8u);
    return FC_OK;
}

typedef struct {
    uint8_t type;
    uint8_t ref_idc;
    const uint8_t *raw; /* includes the NAL header byte */
    size_t raw_len;
} fc_vaapi_nal_view_t;

static fc_status_t fc_vaapi_push_nal(fc_vaapi_nal_view_t **views, size_t *count, size_t *capacity,
                                     const uint8_t *raw, size_t raw_len)
{
    if (raw == NULL || raw_len == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    if (*count == *capacity) {
        size_t new_cap = *capacity == 0u ? 16u : *capacity * 2u;
        fc_vaapi_nal_view_t *grown;
        if (new_cap < *capacity || new_cap > (size_t)1 << 20) {
            return FC_ERR_UNSUPPORTED;
        }
        grown = (fc_vaapi_nal_view_t *)fc_mem_realloc(NULL, *views, new_cap * sizeof(*grown));
        if (grown == NULL) {
            return FC_ERR_OOM;
        }
        *views = grown;
        *capacity = new_cap;
    }
    (*views)[*count].type = (uint8_t)(raw[0] & 0x1fu);
    (*views)[*count].ref_idc = (uint8_t)((raw[0] >> 5) & 0x3u);
    (*views)[*count].raw = raw;
    (*views)[*count].raw_len = raw_len;
    *count += 1u;
    return FC_OK;
}

/* Find the next Annex B start code at or after from. On success
   *sc_pos is its first byte and *payload_pos the NAL header byte. */
static int fc_vaapi_next_start_code(const uint8_t *data, size_t len, size_t from, size_t *sc_pos,
                                    size_t *payload_pos)
{
    size_t i;

    if (data == NULL || sc_pos == NULL || payload_pos == NULL) {
        return 0;
    }
    for (i = from; i + 2u < len; i++) {
        if (data[i] != 0u || data[i + 1u] != 0u) {
            continue;
        }
        if (data[i + 2u] == 1u) {
            *sc_pos = i;
            *payload_pos = i + 3u;
            return *payload_pos < len;
        }
        if (i + 3u < len && data[i + 2u] == 0u && data[i + 3u] == 1u) {
            *sc_pos = i;
            *payload_pos = i + 4u;
            return *payload_pos < len;
        }
    }
    return 0;
}

static fc_status_t fc_vaapi_collect_annexb(const uint8_t *data, size_t len,
                                           fc_vaapi_nal_view_t **views, size_t *count)
{
    size_t capacity = 0u;
    size_t sc = 0u;
    size_t payload = 0u;

    *views = NULL;
    *count = 0u;
    if (!fc_vaapi_next_start_code(data, len, 0u, &sc, &payload)) {
        return FC_ERR_UNSUPPORTED;
    }
    for (;;) {
        size_t next_sc = 0u;
        size_t next_payload = 0u;
        size_t nal_end = len;
        fc_status_t st;
        if (fc_vaapi_next_start_code(data, len, payload + 1u, &next_sc, &next_payload)) {
            nal_end = next_sc;
        }
        st = fc_vaapi_push_nal(views, count, &capacity, data + payload, nal_end - payload);
        if (st != FC_OK) {
            fc_mem_free(NULL, *views);
            *views = NULL;
            *count = 0u;
            return st;
        }
        if (nal_end >= len) {
            break;
        }
        payload = next_payload;
    }
    return FC_OK;
}

static fc_status_t fc_vaapi_collect_avcc_sample(const uint8_t *data, size_t len,
                                                uint32_t length_size, fc_vaapi_nal_view_t **views,
                                                size_t *count)
{
    size_t capacity = 0u;
    size_t off = 0u;

    *views = NULL;
    *count = 0u;
    if (length_size == 0u || length_size > 4u) {
        return FC_ERR_UNSUPPORTED;
    }
    while (off < len) {
        uint32_t nalu_len = 0u;
        uint32_t k;
        fc_status_t st;
        if (len - off < (size_t)length_size) {
            fc_mem_free(NULL, *views);
            *views = NULL;
            *count = 0u;
            return FC_ERR_UNSUPPORTED;
        }
        for (k = 0u; k < length_size; k++) {
            nalu_len = (nalu_len << 8) | (uint32_t)data[off + (size_t)k];
        }
        off += (size_t)length_size;
        if (nalu_len == 0u || (size_t)nalu_len > len - off) {
            fc_mem_free(NULL, *views);
            *views = NULL;
            *count = 0u;
            return FC_ERR_UNSUPPORTED;
        }
        st = fc_vaapi_push_nal(views, count, &capacity, data + off, (size_t)nalu_len);
        if (st != FC_OK) {
            fc_mem_free(NULL, *views);
            *views = NULL;
            *count = 0u;
            return st;
        }
        off += (size_t)nalu_len;
    }
    return *count > 0u ? FC_OK : FC_ERR_UNSUPPORTED;
}

/* Parse an avcC record for its first SPS/PPS views (when present in
   the record) and length size. Returns FC_OK only for a record whose
   declared lengths stay inside cp_len. */
static fc_status_t fc_vaapi_parse_avcc(const uint8_t *cp, size_t cp_len, uint32_t *length_size_out,
                                       const uint8_t **sps_raw, size_t *sps_raw_len,
                                       const uint8_t **pps_raw, size_t *pps_raw_len)
{
    size_t off;
    uint32_t num_sps;
    uint32_t i;

    if (cp == NULL || length_size_out == NULL || sps_raw == NULL || sps_raw_len == NULL ||
        pps_raw == NULL || pps_raw_len == NULL || cp_len < 7u || cp[0] != 1u) {
        return FC_ERR_UNSUPPORTED;
    }
    *sps_raw = NULL;
    *sps_raw_len = 0u;
    *pps_raw = NULL;
    *pps_raw_len = 0u;
    *length_size_out = (uint32_t)(cp[4] & 0x3u) + 1u;
    num_sps = (uint32_t)(cp[5] & 0x1fu);
    if (num_sps == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    off = 6u;
    for (i = 0u; i < num_sps; i++) {
        uint32_t entry_len;
        if (cp_len - off < 2u) {
            return FC_ERR_UNSUPPORTED;
        }
        entry_len = ((uint32_t)cp[off] << 8) | (uint32_t)cp[off + 1u];
        off += 2u;
        if (entry_len == 0u || (size_t)entry_len > cp_len - off) {
            return FC_ERR_UNSUPPORTED;
        }
        if (i == 0u) {
            if ((cp[off] & 0x1fu) != 7u) {
                return FC_ERR_UNSUPPORTED;
            }
            *sps_raw = cp + off;
            *sps_raw_len = (size_t)entry_len;
        }
        off += (size_t)entry_len;
    }
    if (cp_len - off >= 1u) {
        uint32_t num_pps = (uint32_t)cp[off];
        off += 1u;
        for (i = 0u; i < num_pps; i++) {
            uint32_t entry_len;
            if (cp_len - off < 2u) {
                return FC_ERR_UNSUPPORTED;
            }
            entry_len = ((uint32_t)cp[off] << 8) | (uint32_t)cp[off + 1u];
            off += 2u;
            if (entry_len == 0u || (size_t)entry_len > cp_len - off) {
                return FC_ERR_UNSUPPORTED;
            }
            if (i == 0u) {
                if ((cp[off] & 0x1fu) != 8u) {
                    return FC_ERR_UNSUPPORTED;
                }
                *pps_raw = cp + off;
                *pps_raw_len = (size_t)entry_len;
            }
            off += (size_t)entry_len;
        }
    }
    return FC_OK;
}

static const fc_vaapi_nal_view_t *fc_vaapi_find_nal(const fc_vaapi_nal_view_t *views, size_t count,
                                                    uint8_t type)
{
    size_t i;

    for (i = 0u; i < count; i++) {
        if (views[i].type == type) {
            return &views[i];
        }
    }
    return NULL;
}

static fc_status_t fc_vaapi_parse_nal_rbsp(const uint8_t *raw, size_t raw_len, uint8_t **out,
                                           size_t *out_len)
{
    if (raw == NULL || raw_len == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    return fc_vaapi_copy_rbsp(raw + 1, raw_len - 1u, out, out_len);
}

/* Preference order from the SPS profile_idc, then keep only profiles
   the driver actually offers for decode (VAEntrypointVLD) with a
   YUV420 RT format. Returns FC_VAAPI_PROFILE_NONE when nothing
   qualifies; the caller then fails FC_ERR_UNSUPPORTED rather than
   creating a config in some other RT format. va.h requires the
   profile array to hold at least vaMaxNumProfiles() entries, so the
   capacity comes from that query when available (clamped to a sane
   range) instead of a fixed guess the driver could overrun. */
static fc_vaapi_profile_t fc_vaapi_select_profile(fc_vaapi_session_t *session, uint32_t profile_idc)
{
    fc_vaapi_profile_t *queried = NULL;
    fc_vaapi_profile_t preference[3];
    fc_vaapi_profile_t result = FC_VAAPI_PROFILE_NONE;
    int capacity = 256;
    int num_profiles;
    size_t p;

    if (profile_idc == 66u) {
        preference[0] = FC_VAAPI_PROFILE_H264_CONSTRAINED;
        preference[1] = FC_VAAPI_PROFILE_H264_BASELINE;
        preference[2] = FC_VAAPI_PROFILE_H264_MAIN;
    } else if (profile_idc == 77u) {
        preference[0] = FC_VAAPI_PROFILE_H264_MAIN;
        preference[1] = FC_VAAPI_PROFILE_H264_HIGH;
        preference[2] = FC_VAAPI_PROFILE_H264_BASELINE;
    } else {
        preference[0] = FC_VAAPI_PROFILE_H264_HIGH;
        preference[1] = FC_VAAPI_PROFILE_H264_MAIN;
        preference[2] = FC_VAAPI_PROFILE_H264_BASELINE;
    }

    if (session->max_num_profiles != NULL) {
        int reported = session->max_num_profiles(session->display);
        if (reported > 16384) {
            /* va.h requires room for at least vaMaxNumProfiles()
               entries, so never clamp below the reported count;
               a count this far above any real profile table means
               the driver answer cannot be trusted. */
            return FC_VAAPI_PROFILE_NONE;
        }
        if (reported > 0) {
            capacity = reported < 64 ? 64 : reported;
        }
    }
    queried = (fc_vaapi_profile_t *)fc_mem_calloc(NULL, (size_t)capacity, sizeof(*queried));
    if (queried == NULL) {
        return FC_VAAPI_PROFILE_NONE;
    }
    num_profiles = capacity;
    if (session->query_config_profiles(session->display, queried, &num_profiles) !=
            FC_VAAPI_STATUS_OK ||
        num_profiles <= 0) {
        fc_mem_free(NULL, queried);
        return FC_VAAPI_PROFILE_NONE;
    }
    if (num_profiles > capacity) {
        num_profiles = capacity;
    }

    for (p = 0u; p < 3u; p++) {
        int i;
        int offered = 0;
        fc_vaapi_config_attrib_t attrib;
        for (i = 0; i < num_profiles; i++) {
            if (queried[i] == preference[p]) {
                offered = 1;
                break;
            }
        }
        if (!offered) {
            continue;
        }
        /* vaQueryConfigProfiles lists profiles for every entrypoint;
           a profile offered only for encode/proc must not qualify. */
        if (session->query_config_entrypoints != NULL) {
            fc_vaapi_entrypoint_t entrypoints[64];
            int num_entrypoints = (int)(sizeof(entrypoints) / sizeof(entrypoints[0]));
            int has_vld = 0;
            if (session->query_config_entrypoints(session->display, preference[p], entrypoints,
                                                  &num_entrypoints) != FC_VAAPI_STATUS_OK) {
                continue;
            }
            if (num_entrypoints > (int)(sizeof(entrypoints) / sizeof(entrypoints[0]))) {
                num_entrypoints = (int)(sizeof(entrypoints) / sizeof(entrypoints[0]));
            }
            for (i = 0; i < num_entrypoints; i++) {
                if (entrypoints[i] == FC_VAAPI_ENTRYPOINT_VLD) {
                    has_vld = 1;
                    break;
                }
            }
            if (!has_vld) {
                continue;
            }
        }
        attrib.type = FC_VAAPI_ATTRIB_RT_FORMAT;
        attrib.value = 0u;
        if (session->get_config_attributes(session->display, preference[p], FC_VAAPI_ENTRYPOINT_VLD,
                                           &attrib, 1) == FC_VAAPI_STATUS_OK &&
            attrib.value != FC_VAAPI_ATTRIB_NOT_SUPPORTED &&
            (attrib.value & FC_VAAPI_RT_FORMAT_YUV420) != 0u) {
            result = preference[p];
            break;
        }
    }
    fc_mem_free(NULL, queried);
    return result;
}

static uint8_t fc_vaapi_clip8(int value)
{
    if (value < 0) {
        return 0u;
    }
    if (value > 255) {
        return 255u;
    }
    return (uint8_t)value;
}

static void fc_vaapi_yuv_to_rgb(uint8_t yv, uint8_t cb, uint8_t cr, int full_range, int matrix_709,
                                uint8_t *rgb)
{
    int r = 0;
    int g = 0;
    int b = 0;

    if (full_range) {
        int cbc = (int)cb - 128;
        int crc = (int)cr - 128;
        if (matrix_709) {
            r = (int)yv + ((403 * crc + 128) >> 8);
            g = (int)yv - ((48 * cbc + 120 * crc + 128) >> 8);
            b = (int)yv + ((475 * cbc + 128) >> 8);
        } else {
            r = (int)yv + ((359 * crc + 128) >> 8);
            g = (int)yv - ((88 * cbc + 183 * crc + 128) >> 8);
            b = (int)yv + ((454 * cbc + 128) >> 8);
        }
    } else {
        int yy = (int)yv - 16;
        int cbc = (int)cb - 128;
        int crc = (int)cr - 128;
        if (matrix_709) {
            r = (298 * yy + 459 * crc + 128) >> 8;
            g = (298 * yy - 136 * cbc - 55 * crc + 128) >> 8;
            b = (298 * yy + 542 * cbc + 128) >> 8;
        } else {
            r = (298 * yy + 409 * crc + 128) >> 8;
            g = (298 * yy - 100 * cbc - 208 * crc + 128) >> 8;
            b = (298 * yy + 516 * cbc + 128) >> 8;
        }
    }
    rgb[0] = fc_vaapi_clip8(r);
    rgb[1] = fc_vaapi_clip8(g);
    rgb[2] = fc_vaapi_clip8(b);
}

static void fc_vaapi_mark_picture_invalid(fc_vaapi_picture_h264_t *pic, uint32_t frame_idx)
{
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(pic, 0, sizeof(*pic));
    pic->picture_id = FC_VAAPI_INVALID_SURFACE;
    pic->frame_idx = frame_idx;
    pic->flags = FC_VAAPI_PICTURE_H264_INVALID;
}

/* Export the decoded surface to an RGB24 fc_image_t. Goes through
   vaDeriveImage when the driver offers a mappable derived image and
   through vaCreateImage + vaGetImage otherwise (the fallback the
   libva header prescribes). Only NV12 / I420 / YV12 fourccs are
   accepted. */
static fc_status_t fc_vaapi_export_surface(fc_vaapi_session_t *session, const fc_vaapi_sps_t *sps,
                                           fc_image_t **out)
{
    fc_vaapi_image_t va_image;
    fc_image_t *rgb = NULL;
    uint8_t *mapped = NULL;
    int have_image = 0;
    int have_mapping = 0;
    fc_status_t result = FC_ERR_UNSUPPORTED;
    uint32_t width;
    uint32_t height;
    uint32_t coded_width;
    uint32_t coded_height;
    uint32_t crop_left;
    uint32_t crop_top;
    uint32_t x;
    uint32_t y;
    int full_range;
    int matrix_709;
    uint32_t fourcc;

    if (session == NULL || sps == NULL || out == NULL || session->display == NULL ||
        session->map_buffer == NULL || session->unmap_buffer == NULL ||
        session->destroy_image == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    *out = NULL;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&va_image, 0, sizeof(va_image));
    width = sps->width;
    height = sps->height;
    coded_width = sps->coded_width;
    coded_height = sps->coded_height;
    crop_left = sps->crop_left;
    crop_top = sps->crop_top;
    /* The VAImage covers the coded surface; the RGB output covers
       only the cropped display rect inside it. */
    if (coded_width < width || coded_height < height || crop_left + width > coded_width ||
        crop_top + height > coded_height) {
        return FC_ERR_UNSUPPORTED;
    }
    full_range = sps->full_range == 1;
    matrix_709 = sps->matrix_coeffs == 1;

    if (session->derive_image != NULL &&
        session->derive_image(session->display, session->surface_id, &va_image) ==
            FC_VAAPI_STATUS_OK) {
        have_image = 1;
    } else if (session->create_image != NULL && session->get_image != NULL) {
        fc_vaapi_image_format_t chosen;
        int have_chosen = 0;
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(&chosen, 0, sizeof(chosen));
        if (session->query_image_formats != NULL) {
            int capacity = 64;
            int num_formats = 0;
            if (session->max_num_image_formats != NULL) {
                /* va.h requires room for vaMaxNumImageFormats()
                   entries; honour a larger reported count instead of
                   truncating to the default. */
                int reported = session->max_num_image_formats(session->display);
                if (reported > 16384) {
                    /* Same va.h rule as vaQueryConfigProfiles: room
                       for at least the reported count, never clamp
                       below it; refuse an implausible count. */
                    return FC_ERR_UNSUPPORTED;
                }
                if (reported > 0) {
                    capacity = reported < 64 ? 64 : reported;
                }
            }
            num_formats = capacity;
            {
                fc_vaapi_image_format_t *formats = (fc_vaapi_image_format_t *)fc_mem_calloc(
                    NULL, (size_t)capacity, sizeof(*formats));
                static const uint32_t preference[3] = {FC_VAAPI_FOURCC_NV12, FC_VAAPI_FOURCC_I420,
                                                       FC_VAAPI_FOURCC_YV12};
                if (formats == NULL) {
                    return FC_ERR_OOM;
                }
                if (session->query_image_formats(session->display, formats, &num_formats) ==
                        FC_VAAPI_STATUS_OK &&
                    num_formats > 0) {
                    int i;
                    if (num_formats > capacity) {
                        num_formats = capacity;
                    }
                    for (size_t p = 0u; p < 3u && !have_chosen; p++) {
                        for (i = 0; i < num_formats; i++) {
                            if (formats[i].fourcc == preference[p]) {
                                chosen = formats[i];
                                have_chosen = 1;
                                break;
                            }
                        }
                    }
                }
                fc_mem_free(NULL, formats);
            }
            if (!have_chosen) {
                return FC_ERR_UNSUPPORTED;
            }
        } else {
            chosen.fourcc = FC_VAAPI_FOURCC_NV12;
        }
        /* Create and fill the image at coded surface size, like the
           vaDeriveImage path, so both exports share the validation
           and crop-on-copy below (vaCreateImage may enlarge the
           returned dims for YUV formats; the checks accept that). */
        if (session->create_image(session->display, &chosen, (int)coded_width,
                                  (int)coded_height, &va_image) != FC_VAAPI_STATUS_OK) {
            return FC_ERR_UNSUPPORTED;
        }
        have_image = 1;
        if (session->get_image(session->display, session->surface_id, 0, 0, coded_width,
                               coded_height, va_image.image_id) != FC_VAAPI_STATUS_OK) {
            goto done;
        }
    }
    if (!have_image) {
        goto done;
    }

    fourcc = va_image.format.fourcc;
    if (fourcc != FC_VAAPI_FOURCC_NV12 && fourcc != FC_VAAPI_FOURCC_I420 &&
        fourcc != FC_VAAPI_FOURCC_YV12) {
        goto done;
    }
    /* va.h caps VAImage at three planes. */
    if (va_image.num_planes > 3u || (fourcc == FC_VAAPI_FOURCC_NV12 && va_image.num_planes < 2u) ||
        (fourcc != FC_VAAPI_FOURCC_NV12 && va_image.num_planes < 3u)) {
        goto done;
    }
    /* Validate against the coded surface the VAImage describes,
       not the cropped output: the copy loop only touches rows and
       columns inside [crop, crop + display), which the guard above
       proved lies inside the coded rect. No (uint16_t) cast: a
       coded dimension above the VAImage field range must fail
       this comparison, not wrap into passing it. */
    if (va_image.pitches[0] < coded_width || va_image.width < coded_width ||
        va_image.height < coded_height) {
        goto done;
    }
    {
        uint64_t need_y = (uint64_t)va_image.offsets[0] +
                          (uint64_t)va_image.pitches[0] * (uint64_t)(coded_height - 1u) +
                          coded_width;
        uint32_t chroma_h = (coded_height + 1u) / 2u;
        /* Bytes touched per chroma row: NV12 interleaves U,V pairs
           (two bytes per chroma sample, rounded up for odd widths);
           planar formats carry one byte per sample per plane. */
        uint32_t chroma_row_bytes = fourcc == FC_VAAPI_FOURCC_NV12
                                        ? ((coded_width + 1u) / 2u) * 2u
                                        : (coded_width + 1u) / 2u;
        uint32_t chroma_pitch = va_image.pitches[1];
        uint64_t need_c;
        uint64_t need_last;
        if (chroma_pitch < chroma_row_bytes) {
            goto done;
        }
        if (fourcc != FC_VAAPI_FOURCC_NV12 && va_image.pitches[2] < chroma_row_bytes) {
            goto done;
        }
        need_c = (uint64_t)va_image.offsets[1] +
                 (uint64_t)chroma_pitch * (uint64_t)(chroma_h - 1u) + chroma_row_bytes;
        need_last = need_c;
        if (fourcc != FC_VAAPI_FOURCC_NV12) {
            uint64_t need_v = (uint64_t)va_image.offsets[2] +
                              (uint64_t)va_image.pitches[2] * (uint64_t)(chroma_h - 1u) +
                              chroma_row_bytes;
            need_last = need_v > need_c ? need_v : need_c;
        }
        if (va_image.data_size > 0u &&
            (need_y > va_image.data_size || need_last > va_image.data_size)) {
            goto done;
        }
    }

    if (session->map_buffer(session->display, va_image.buf, (void **)&mapped) !=
            FC_VAAPI_STATUS_OK ||
        mapped == NULL) {
        goto done;
    }
    have_mapping = 1;

    if (fc_image_create(width, height, FC_PIXFMT_RGB24, &rgb) != FC_OK) {
        result = FC_ERR_OOM;
        goto done;
    }
    /* Source coordinates are display coordinates plus the SPS crop
       offsets in luma samples. Chroma samples sit at source
       coordinates divided by two (4:2:0 subsampling), not at the
       luma offsets themselves. */
    for (y = 0u; y < height; y++) {
        uint32_t src_y = crop_top + y;
        const uint8_t *y_row =
            mapped + va_image.offsets[0] + (size_t)src_y * va_image.pitches[0];
        uint32_t cy = src_y / 2u;
        uint8_t *dst = rgb->data + (size_t)y * rgb->stride;
        for (x = 0u; x < width; x++) {
            uint8_t cb = 128u;
            uint8_t cr = 128u;
            uint32_t src_x = crop_left + x;
            uint32_t cx = src_x / 2u;
            if (fourcc == FC_VAAPI_FOURCC_NV12) {
                const uint8_t *uv = mapped + va_image.offsets[1] +
                                    (size_t)cy * va_image.pitches[1] + (size_t)cx * 2u;
                cb = uv[0];
                cr = uv[1];
            } else if (fourcc == FC_VAAPI_FOURCC_I420) {
                cb = *(mapped + va_image.offsets[1] + (size_t)cy * va_image.pitches[1] + cx);
                cr = *(mapped + va_image.offsets[2] + (size_t)cy * va_image.pitches[2] + cx);
            } else { /* YV12: V plane precedes U plane */
                cr = *(mapped + va_image.offsets[1] + (size_t)cy * va_image.pitches[1] + cx);
                cb = *(mapped + va_image.offsets[2] + (size_t)cy * va_image.pitches[2] + cx);
            }
            fc_vaapi_yuv_to_rgb(y_row[src_x], cb, cr, full_range, matrix_709,
                                dst + (size_t)x * 3u);
        }
    }
    result = FC_OK;

done:
    if (have_mapping) {
        (void)session->unmap_buffer(session->display, va_image.buf);
    }
    if (have_image) {
        (void)session->destroy_image(session->display, va_image.image_id);
    }
    if (result != FC_OK) {
        fc_image_destroy(rgb);
        return result;
    }
    *out = rgb;
    return FC_OK;
}

static fc_status_t fc_vaapi_build_picture_param(const fc_vaapi_sps_t *sps,
                                                const fc_vaapi_pps_t *pps,
                                                const fc_vaapi_slice_t *first_slice,
                                                fc_vaapi_surface_id_t surface_id,
                                                fc_vaapi_picture_param_h264_t *pic)
{
    uint32_t i;
    int32_t top_poc = 0;
    int32_t bottom_poc = 0;

    if (sps == NULL || pps == NULL || first_slice == NULL || pic == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    if (pps->pic_init_qp_minus26 < -26 || pps->pic_init_qp_minus26 > 25 ||
        pps->pic_init_qs_minus26 < -26 || pps->pic_init_qs_minus26 > 25) {
        return FC_ERR_UNSUPPORTED;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(pic, 0, sizeof(*pic));

    pic->curr_pic.picture_id = surface_id;
    pic->curr_pic.frame_idx = first_slice->frame_num;
    pic->curr_pic.flags = first_slice->ref_idc != 0u ? FC_VAAPI_PICTURE_H264_SHORT_TERM : 0u;
    if (sps->poc_type == 0u) {
        uint32_t bits = sps->log2_max_poc_lsb_minus4 + 4u;
        int32_t sign_bit = (int32_t)(1u << (bits - 1u));
        int32_t full = (int32_t)(1u << bits);
        top_poc = (int32_t)first_slice->poc_lsb >= sign_bit ? (int32_t)first_slice->poc_lsb - full
                                                            : (int32_t)first_slice->poc_lsb;
        bottom_poc = top_poc;
        if (pps->bottom_field_pic_order_in_frame_present != 0u) {
            bottom_poc = (int32_t)((int64_t)top_poc + first_slice->delta_pic_order_cnt_bottom);
        }
    }
    pic->curr_pic.top_field_order_cnt = top_poc;
    pic->curr_pic.bottom_field_order_cnt = bottom_poc;

    /* No DPB in this stateless entry: every reference slot invalid. */
    for (i = 0u; i < 16u; i++) {
        fc_vaapi_mark_picture_invalid(&pic->reference_frames[i], i);
    }

    pic->picture_width_in_mbs_minus1 = (uint16_t)sps->pic_width_mbs_minus1;
    pic->picture_height_in_mbs_minus1 =
        (uint16_t)((2u - sps->frame_mbs_only) * (sps->pic_height_map_minus1 + 1u) - 1u);
    pic->bit_depth_luma_minus8 = (uint8_t)sps->bit_depth_luma_minus8;
    pic->bit_depth_chroma_minus8 = (uint8_t)sps->bit_depth_chroma_minus8;
    pic->num_ref_frames = (uint8_t)(sps->max_num_ref_frames > 16u ? 16u : sps->max_num_ref_frames);

    /* seq_fields built through the union value: shifts follow the
       declared bitfield order above (LSB first, as GCC/Clang lay out
       the real va.h struct on the supported targets). Assigning
       through .bits trips -Wconversion on the narrowing uint32_t ->
       bitfield conversions; the masked value form does
       not, and pic was memset to zero so unset bits stay zero
       (min_luma_bi_pred_size8x8 = 0 included). */
    pic->seq_fields.value =
        (sps->chroma_format_idc & 0x3u) | ((sps->separate_colour_plane & 0x1u) << 2) |
        ((sps->gaps_allowed & 0x1u) << 3) | ((sps->frame_mbs_only & 0x1u) << 4) |
        ((sps->mb_adaptive & 0x1u) << 5) | ((sps->direct_8x8 & 0x1u) << 6) |
        ((sps->log2_max_frame_num_minus4 & 0xfu) << 8) | ((sps->poc_type & 0x3u) << 12) |
        (((sps->poc_type == 0u ? sps->log2_max_poc_lsb_minus4 : 0u) & 0xfu) << 14) |
        ((sps->delta_pic_order_always_zero & 0x1u) << 18);
    pic->seq_fields.bits.min_luma_bi_pred_size8x8 = 0u;

    pic->num_slice_groups_minus1 = 0u;
    pic->slice_group_map_type = 0u;
    pic->slice_group_change_rate_minus1 = 0u;
    pic->pic_init_qp_minus26 = (int8_t)pps->pic_init_qp_minus26;
    pic->pic_init_qs_minus26 = (int8_t)pps->pic_init_qs_minus26;
    pic->chroma_qp_index_offset = (int8_t)pps->chroma_qp_index_offset;
    pic->second_chroma_qp_index_offset = (int8_t)pps->second_chroma_qp_index_offset;

    /* pic_fields likewise (field_pic_flag stays 0: frame pictures). */
    pic->pic_fields.value =
        (pps->entropy_coding_mode & 0x1u) | ((pps->weighted_pred_flag & 0x1u) << 1) |
        ((pps->weighted_bipred_idc & 0x3u) << 2) | ((pps->transform_8x8_mode & 0x1u) << 4) |
        ((pps->constrained_intra_pred_flag & 0x1u) << 6) |
        ((pps->bottom_field_pic_order_in_frame_present & 0x1u) << 7) |
        ((pps->deblocking_filter_control_present & 0x1u) << 8) |
        ((pps->redundant_pic_cnt_present & 0x1u) << 9) |
        ((first_slice->ref_idc != 0u ? 1u : 0u) << 10);
    pic->pic_fields.bits.field_pic_flag = 0u;
    pic->frame_num = (uint16_t)first_slice->frame_num;
    return FC_OK;
}

static fc_status_t fc_vaapi_build_slice_params(const fc_vaapi_slice_t *slices, size_t slice_count,
                                               uint32_t packed_len,
                                               fc_vaapi_slice_param_h264_t **out)
{
    fc_vaapi_slice_param_h264_t *params = NULL;
    uint32_t offset = 0u;
    size_t i;

    if (slices == NULL || out == NULL || slice_count == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    *out = NULL;
    params = (fc_vaapi_slice_param_h264_t *)fc_mem_calloc(NULL, slice_count, sizeof(*params));
    if (params == NULL) {
        return FC_ERR_OOM;
    }
    for (i = 0u; i < slice_count; i++) {
        fc_vaapi_slice_param_h264_t *sp = &params[i];
        uint32_t j;
        if (slices[i].first_mb > 0xffffu || slices[i].raw_len > packed_len ||
            offset + slices[i].raw_len > packed_len) {
            fc_mem_free(NULL, params);
            return FC_ERR_UNSUPPORTED;
        }
        sp->slice_data_size = (uint32_t)slices[i].raw_len;
        sp->slice_data_offset = offset;
        sp->slice_data_flag = FC_VAAPI_SLICE_DATA_FLAG_ALL;
        sp->slice_data_bit_offset = (uint16_t)slices[i].slice_data_bit_offset;
        sp->first_mb_in_slice = (uint16_t)slices[i].first_mb;
        sp->slice_type = (uint8_t)slices[i].slice_type;
        sp->direct_spatial_mv_pred_flag = (uint8_t)slices[i].direct_spatial_mv_pred_flag;
        sp->num_ref_idx_l0_active_minus1 = (uint8_t)slices[i].num_ref_idx_l0_active_minus1;
        sp->num_ref_idx_l1_active_minus1 = (uint8_t)slices[i].num_ref_idx_l1_active_minus1;
        sp->cabac_init_idc = (uint8_t)slices[i].cabac_init_idc;
        sp->slice_qp_delta = (int8_t)slices[i].slice_qp_delta;
        sp->disable_deblocking_filter_idc = (uint8_t)slices[i].disable_deblocking_filter_idc;
        /* Parser already holds the div2 syntax values; copy verbatim. */
        sp->slice_alpha_c0_offset_div2 = (int8_t)slices[i].slice_alpha_c0_offset_div2;
        sp->slice_beta_offset_div2 = (int8_t)slices[i].slice_beta_offset_div2;
        for (j = 0u; j < 32u; j++) {
            fc_vaapi_mark_picture_invalid(&sp->ref_pic_list0[j], j);
            fc_vaapi_mark_picture_invalid(&sp->ref_pic_list1[j], j);
        }
        offset += (uint32_t)slices[i].raw_len;
    }
    *out = params;
    return FC_OK;
}

fc_status_t fc_gpu_vaapi_decode_frame(const uint8_t *data, size_t len, const uint8_t *codec_private,
                                      size_t cp_len, fc_image_t **out)
{
    fc_vaapi_session_t session;
    fc_vaapi_nal_view_t *views = NULL;
    size_t view_count = 0u;
    fc_vaapi_slice_t *slices = NULL;
    size_t slice_count = 0u;
    size_t slice_capacity = 0u;
    fc_vaapi_sps_t sps;
    fc_vaapi_pps_t pps;
    const uint8_t *cp_sps = NULL;
    const uint8_t *cp_pps = NULL;
    size_t cp_sps_len = 0u;
    size_t cp_pps_len = 0u;
    uint32_t length_size = 0u;
    const fc_vaapi_nal_view_t *sps_view = NULL;
    const fc_vaapi_nal_view_t *pps_view = NULL;
    uint8_t *rbsp = NULL;
    size_t rbsp_len = 0u;
    uint8_t *packed = NULL;
    size_t packed_len = 0u;
    fc_vaapi_slice_param_h264_t *slice_params = NULL;
    fc_vaapi_picture_param_h264_t pic_param;
    fc_vaapi_iq_matrix_h264_t iq_matrix;
    fc_vaapi_buffer_id_t pic_buf = 0u;
    fc_vaapi_buffer_id_t iq_buf = 0u;
    fc_vaapi_buffer_id_t slice_param_buf = 0u;
    fc_vaapi_buffer_id_t slice_data_buf = 0u;
    int have_pic_buf = 0;
    int have_iq_buf = 0;
    int have_slice_param_buf = 0;
    int have_slice_data_buf = 0;
    fc_vaapi_profile_t profile;
    fc_vaapi_config_attrib_t attrib;
    int major_version = 0;
    int minor_version = 0;
    fc_status_t result = FC_ERR_UNSUPPORTED;
    size_t i;
    uint64_t total_mbs;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL || len == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (cp_len > 0u && codec_private == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&sps, 0, sizeof(sps));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&pps, 0, sizeof(pps));
    fc_vaapi_session_init(&session);

    /* ---- Collect NALs ------------------------------------------------ */
    if (codec_private != NULL && cp_len >= 7u && codec_private[0] == 1u) {
        if (fc_vaapi_parse_avcc(codec_private, cp_len, &length_size, &cp_sps, &cp_sps_len, &cp_pps,
                                &cp_pps_len) != FC_OK) {
            return FC_ERR_UNSUPPORTED;
        }
        if (fc_vaapi_collect_avcc_sample(data, len, length_size, &views, &view_count) != FC_OK &&
            fc_vaapi_collect_annexb(data, len, &views, &view_count) != FC_OK) {
            return FC_ERR_UNSUPPORTED;
        }
    } else if (fc_vaapi_collect_annexb(data, len, &views, &view_count) != FC_OK) {
        return FC_ERR_UNSUPPORTED;
    }

    /* ---- SPS ------------------------------------------------------------ */
    if (cp_sps != NULL) {
        if (fc_vaapi_parse_nal_rbsp(cp_sps, cp_sps_len, &rbsp, &rbsp_len) != FC_OK) {
            goto cleanup;
        }
    } else {
        sps_view = fc_vaapi_find_nal(views, view_count, 7u);
        if (sps_view == NULL ||
            fc_vaapi_parse_nal_rbsp(sps_view->raw, sps_view->raw_len, &rbsp, &rbsp_len) != FC_OK) {
            goto cleanup;
        }
    }
    if (fc_vaapi_parse_sps(rbsp, rbsp_len, &sps) != FC_OK) {
        fc_mem_free(NULL, rbsp);
        rbsp = NULL;
        goto cleanup;
    }
    fc_mem_free(NULL, rbsp);
    rbsp = NULL;

    /* ---- PPS ------------------------------------------------------------ */
    if (cp_pps != NULL) {
        if (fc_vaapi_parse_nal_rbsp(cp_pps, cp_pps_len, &rbsp, &rbsp_len) != FC_OK) {
            goto cleanup;
        }
    } else {
        pps_view = fc_vaapi_find_nal(views, view_count, 8u);
        if (pps_view == NULL ||
            fc_vaapi_parse_nal_rbsp(pps_view->raw, pps_view->raw_len, &rbsp, &rbsp_len) != FC_OK) {
            goto cleanup;
        }
    }
    if (fc_vaapi_parse_pps(rbsp, rbsp_len, &sps, &pps) != FC_OK) {
        fc_mem_free(NULL, rbsp);
        rbsp = NULL;
        goto cleanup;
    }
    fc_mem_free(NULL, rbsp);
    rbsp = NULL;

    /* Signalled scaling lists are not decoded by this backend; the
       flat-16 defaults sent below are only the spec inference when
       no lists are signalled. */
    if (sps.scaling_present != 0 || pps.scaling_present != 0) {
        goto cleanup;
    }

    /* ---- Slice headers -------------------------------------------------- */
    total_mbs =
        (uint64_t)(sps.pic_width_mbs_minus1 + 1u) * (uint64_t)(sps.pic_height_map_minus1 + 1u);
    for (i = 0u; i < view_count; i++) {
        fc_vaapi_slice_t slice;
        if (views[i].type != 1u && views[i].type != 5u) {
            continue;
        }
        if (fc_vaapi_parse_nal_rbsp(views[i].raw, views[i].raw_len, &rbsp, &rbsp_len) != FC_OK) {
            goto cleanup;
        }
        if (fc_vaapi_parse_slice_header(rbsp, rbsp_len, views[i].type, views[i].ref_idc, &sps, &pps,
                                        &slice) != FC_OK) {
            fc_mem_free(NULL, rbsp);
            rbsp = NULL;
            goto cleanup;
        }
        fc_mem_free(NULL, rbsp);
        rbsp = NULL;
        /* IDR pictures and I slices only this wave, one picture per call. */
        if (slice.nal_type != 5u || slice.slice_type != 2u ||
            (uint64_t)slice.first_mb >= total_mbs) {
            goto cleanup;
        }
        if (slice_count > 0u &&
            (slice.frame_num != slices[0].frame_num || slice.poc_lsb != slices[0].poc_lsb ||
             slice.idr_pic_id != slices[0].idr_pic_id)) {
            goto cleanup;
        }
        if (slice_count == slice_capacity) {
            size_t new_cap = slice_capacity == 0u ? 8u : slice_capacity * 2u;
            fc_vaapi_slice_t *grown;
            if (new_cap < slice_capacity || new_cap > 4096u) {
                goto cleanup;
            }
            grown = (fc_vaapi_slice_t *)fc_mem_realloc(NULL, slices, new_cap * sizeof(*grown));
            if (grown == NULL) {
                result = FC_ERR_OOM;
                goto cleanup;
            }
            slices = grown;
            slice_capacity = new_cap;
        }
        slice.raw = views[i].raw;
        slice.raw_len = views[i].raw_len;
        slices[slice_count] = slice;
        slice_count++;
        packed_len += views[i].raw_len;
    }
    if (slice_count == 0u || packed_len > 0xffffffffULL) {
        goto cleanup;
    }

    /* Packed slice data: NAL payloads concatenated, start codes /
       length prefixes stripped, emulation bytes retained verbatim.
       packed_len is the sum of the same raw_len values copied here,
       and packed holds packed_len bytes, so each copy fits. */
    packed = (uint8_t *)fc_mem_alloc(NULL, packed_len);
    if (packed == NULL) {
        result = FC_ERR_OOM;
        goto cleanup;
    }
    {
        size_t off = 0u;
        for (i = 0u; i < slice_count; i++) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            (void)memcpy(packed + off, slices[i].raw, slices[i].raw_len);
            off += slices[i].raw_len;
        }
    }
    if (fc_vaapi_build_picture_param(&sps, &pps, &slices[0], 0u, &pic_param) != FC_OK) {
        goto cleanup;
    }
    if (fc_vaapi_build_slice_params(slices, slice_count, (uint32_t)packed_len, &slice_params) !=
        FC_OK) {
        goto cleanup;
    }

    /* ---- Device gate (unchanged from wave 5) ---------------------------- */
    session.fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (session.fd < 0) {
        goto cleanup;
    }

    session.va_handle = dlopen("libva.so.2", RTLD_NOW | RTLD_LOCAL);
    session.drm_handle = dlopen("libva-drm.so.2", RTLD_NOW | RTLD_LOCAL);
    /* libdrm.so.2 is a dependency of libva-drm; open it so its
       absence is observable, but do not fail the probe on it alone:
       the render-node fd above is opened with open(2), and a missing
       libdrm surfaces as a vaGetDisplayDRM / vaInitialize failure. */
    session.libdrm_handle = dlopen("libdrm.so.2", RTLD_NOW | RTLD_LOCAL);
    if (session.va_handle == NULL || session.drm_handle == NULL ||
        !fc_vaapi_resolve_all(&session)) {
        goto cleanup;
    }

    session.display = session.get_display_drm(session.fd);
    if (session.display == NULL) {
        goto cleanup;
    }
    /* Mark before vaInitialize: a failed initialize still leaves a
       display for vaTerminate to release in teardown. Without this
       the display VA-API allocated would leak on the init-failure
       path before the handles are dlclosed. */
    session.initialized = 1;
    if (session.initialize(session.display, &major_version, &minor_version) != FC_VAAPI_STATUS_OK) {
        goto cleanup;
    }
    (void)major_version;
    (void)minor_version;

    profile = fc_vaapi_select_profile(&session, sps.profile_idc);
    if (profile == FC_VAAPI_PROFILE_NONE) {
        goto cleanup;
    }

    attrib.type = FC_VAAPI_ATTRIB_RT_FORMAT;
    attrib.value = FC_VAAPI_RT_FORMAT_YUV420;
    if (session.create_config(session.display, profile, FC_VAAPI_ENTRYPOINT_VLD, &attrib, 1,
                              &session.config_id) != FC_VAAPI_STATUS_OK) {
        goto cleanup;
    }
    session.config_created = 1;

    /* Coded dims, not display dims: va.h documents vaCreateContext's
       picture size as the coded size, the picture parameters carry
       coded macroblock counts, and a cropped stream's display size
       can be smaller than the coded size the driver must write.
       Passing NULL attribs is the documented optional form for
       vaCreateSurfaces. Cropping is applied on export instead. */
    if (session.create_surfaces(session.display, FC_VAAPI_RT_FORMAT_YUV420, sps.coded_width,
                                sps.coded_height, &session.surface_id, 1u, NULL, 0u) !=
        FC_VAAPI_STATUS_OK) {
        goto cleanup;
    }
    session.surface_created = 1;

    if (session.create_context(session.display, session.config_id, (int)sps.coded_width,
                               (int)sps.coded_height,
                               FC_VAAPI_PROGRESSIVE, &session.surface_id, 1,
                               &session.context_id) != FC_VAAPI_STATUS_OK) {
        goto cleanup;
    }
    session.context_created = 1;

    /* CurrPic must name the real target surface now that it exists. */
    pic_param.curr_pic.picture_id = session.surface_id;

    /* ---- VA buffers ------------------------------------------------------ */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&iq_matrix, 0, sizeof(iq_matrix));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(iq_matrix.scaling_list4x4, 16, sizeof(iq_matrix.scaling_list4x4));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(iq_matrix.scaling_list8x8, 16, sizeof(iq_matrix.scaling_list8x8));

    if (session.create_buffer(session.display, session.context_id, FC_VAAPI_BUF_PICTURE_PARAM,
                              (uint32_t)sizeof(pic_param), 1u, &pic_param,
                              &pic_buf) != FC_VAAPI_STATUS_OK) {
        goto cleanup_buffers;
    }
    have_pic_buf = 1;
    if (session.create_buffer(session.display, session.context_id, FC_VAAPI_BUF_IQ_MATRIX,
                              (uint32_t)sizeof(iq_matrix), 1u, &iq_matrix,
                              &iq_buf) != FC_VAAPI_STATUS_OK) {
        goto cleanup_buffers;
    }
    have_iq_buf = 1;
    if (session.create_buffer(session.display, session.context_id, FC_VAAPI_BUF_SLICE_PARAM,
                              (uint32_t)sizeof(*slice_params), (uint32_t)slice_count, slice_params,
                              &slice_param_buf) != FC_VAAPI_STATUS_OK) {
        goto cleanup_buffers;
    }
    have_slice_param_buf = 1;
    if (session.create_buffer(session.display, session.context_id, FC_VAAPI_BUF_SLICE_DATA,
                              (uint32_t)packed_len, 1u, packed,
                              &slice_data_buf) != FC_VAAPI_STATUS_OK) {
        goto cleanup_buffers;
    }
    have_slice_data_buf = 1;

    /* ---- Submit the picture ---------------------------------------------- */
    /* No picture_begun flag: render failure ends the picture inline. */
    if (session.begin_picture(session.display, session.context_id, session.surface_id) !=
        FC_VAAPI_STATUS_OK) {
        goto cleanup_buffers;
    }
    {
        fc_vaapi_buffer_id_t render_ids[4];
        render_ids[0] = pic_buf;
        render_ids[1] = iq_buf;
        render_ids[2] = slice_param_buf;
        render_ids[3] = slice_data_buf;
        if (session.render_picture(session.display, session.context_id, render_ids, 4) !=
            FC_VAAPI_STATUS_OK) {
            (void)session.end_picture(session.display, session.context_id);
            goto cleanup_buffers;
        }
    }
    if (session.end_picture(session.display, session.context_id) != FC_VAAPI_STATUS_OK) {
        goto cleanup_buffers;
    }
    if (fc_vaapi_sync_surface(&session) != FC_OK) {
        goto cleanup_buffers;
    }

    /* ---- Export ------------------------------------------------------------ */
    result = fc_vaapi_export_surface(&session, &sps, out);

cleanup_buffers:
    if (session.display != NULL && session.destroy_buffer != NULL) {
        if (have_slice_data_buf) {
            (void)session.destroy_buffer(session.display, slice_data_buf);
        }
        if (have_slice_param_buf) {
            (void)session.destroy_buffer(session.display, slice_param_buf);
        }
        if (have_iq_buf) {
            (void)session.destroy_buffer(session.display, iq_buf);
        }
        if (have_pic_buf) {
            (void)session.destroy_buffer(session.display, pic_buf);
        }
    }

cleanup:
    fc_mem_free(NULL, slice_params);
    fc_mem_free(NULL, packed);
    fc_mem_free(NULL, slices);
    fc_mem_free(NULL, views);
    fc_vaapi_session_teardown(&session);
    if (result != FC_OK) {
        *out = NULL;
    }
    return result;
}

#else /* !(FC_GPU_ENABLED && __linux__) */

fc_status_t fc_gpu_vaapi_decode_frame(const uint8_t *data, size_t len, const uint8_t *codec_private,
                                      size_t cp_len, fc_image_t **out)
{
    (void)codec_private;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL || len == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (cp_len > 0u && codec_private == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    return FC_ERR_UNSUPPORTED;
}

#endif /* defined(FC_GPU_ENABLED) && defined(__linux__) */
