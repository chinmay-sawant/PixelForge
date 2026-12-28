#include "fc_accel_internal.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* VideoToolbox hardware H.264 decode entry point (see
   fc_accel_internal.h). On Apple with FC_GPU_ENABLED this dlopens the
   VideoToolbox/CoreMedia/CoreVideo/CoreFoundation frameworks, builds
   an H.264 format description from the parameter sets, submits one
   access unit through a VTDecompressionSession, and converts the
   delivered CVPixelBuffer to RGB24. The output callback is an Apple
   block, so this translation unit needs clang -fblocks on macOS:
   set_source_files_properties(src/gpu/fc_videotoolbox.c PROPERTIES
   COMPILE_OPTIONS -fblocks) in an if(APPLE) guard (CMake change owned
   by the integration step; see docs/GPU_VIDEOTOOLBOX.md). Block syntax
   appears only inside the Apple branch below, so the Linux stub still
   compiles as plain C. This branch is UNVERIFIED on a Mac (developed
   on a Linux host with no Apple SDK): treat every failure path as
   FC_ERR_UNSUPPORTED so callers fall back to the CPU decoder.
   Everywhere else this is an honest stub. */

#if defined(FC_GPU_ENABLED) && defined(__APPLE__)

#include <dlfcn.h>
#include <stdlib.h>

/* Minimal locally declared Apple types. No SDK headers are included;
   opaque reference types are void* aliases and only the signatures
   used here are modelled. Signatures follow the VideoToolbox /
   CoreMedia headers as mirrored in public bindings: session creation
   takes a plain-C-function callback RECORD (or NULL when the per-frame
   block form VTDecompressionSessionDecodeFrameWithOutputHandler is
   used), and CMSampleTimingInfo is {presentation, decode, duration}. */

typedef void *fc_vtb_cf_type_ref_t;
typedef void *fc_vtb_cf_allocator_ref_t;
typedef void *fc_vtb_cf_dictionary_ref_t;
typedef void *fc_vtb_session_ref_t;
typedef void *fc_vtb_format_desc_ref_t;
typedef void *fc_vtb_block_buffer_ref_t;
typedef void *fc_vtb_sample_buffer_ref_t;
typedef void *fc_vtb_pixel_buffer_ref_t;
typedef int32_t fc_vtb_os_status_t;
typedef uint32_t fc_vtb_codec_type_t;

/* kCMVideoCodecType_H264 ('h264'). OSType/CMVideoCodecType and
   CVPixelFormatType are uint32 fourccs packed big-endian: the first
   character is the most significant byte, i.e.
   ('4'<<24)|('2'<<16)|('0'<<8)|'v' = 0x34323076 for '420v'. The
   little-endian byte reversal (0x76323034) would never match a real
   CVPixelBufferGetPixelFormatType result. Wave-10 audit: every
   constant below was checked against that packing (values in the
   _Static_asserts) and was already correct; the asserts pin them. */
#define FC_VTB_CODEC_TYPE_H264 0x68323634u

_Static_assert(FC_VTB_CODEC_TYPE_H264 ==
                   (((uint32_t)'h' << 24) | ((uint32_t)'2' << 16) |
                    ((uint32_t)'6' << 8) | (uint32_t)'4'),
               "h264 fourcc packing");
/* CVPixelFormatType fourccs handled in the conversion step. Wave-7
   audit correction: '420f' is bi-planar FULL range, not planar (the
   wave-6 label was wrong); planar video range is 'y420'. Full-range
   formats ('420f' bi-planar, 'f420' planar) are defined only so the
   unsupported fall-through below can name them: the converters assume
   BT.601 limited range, so full-range buffers fall back to CPU. */
#define FC_VTB_PIXFMT_420Y_PLANAR_VIDEO 0x79343230u /* 'y420' */
#define FC_VTB_PIXFMT_420V_BIPLANAR_VIDEO 0x34323076u /* '420v' */
#define FC_VTB_PIXFMT_420F_BIPLANAR_FULL 0x34323066u /* '420f' (unsupported) */
#define FC_VTB_PIXFMT_F420_PLANAR_FULL 0x66343230u    /* 'f420' (unsupported) */

_Static_assert(FC_VTB_PIXFMT_420Y_PLANAR_VIDEO ==
                   (((uint32_t)'y' << 24) | ((uint32_t)'4' << 16) |
                    ((uint32_t)'2' << 8) | (uint32_t)'0'),
               "y420 fourcc packing");
_Static_assert(FC_VTB_PIXFMT_420V_BIPLANAR_VIDEO ==
                   (((uint32_t)'4' << 24) | ((uint32_t)'2' << 16) |
                    ((uint32_t)'0' << 8) | (uint32_t)'v'),
               "420v fourcc packing");
_Static_assert(FC_VTB_PIXFMT_420F_BIPLANAR_FULL ==
                   (((uint32_t)'4' << 24) | ((uint32_t)'2' << 16) |
                    ((uint32_t)'0' << 8) | (uint32_t)'f'),
               "420f fourcc packing");
_Static_assert(FC_VTB_PIXFMT_F420_PLANAR_FULL ==
                   (((uint32_t)'f' << 24) | ((uint32_t)'4' << 16) |
                    ((uint32_t)'2' << 8) | (uint32_t)'0'),
               "f420 fourcc packing");

/* kCVPixelBufferLock_ReadOnly. */
#define FC_VTB_PIXEL_LOCK_READONLY 1u

/* VTDecodeFrameFlags passed to VTDecompressionSessionDecodeFrame-
   WithOutputHandler (wave-11 audit). Bit 0, 1u << 0, is
   kVTDecodeFrame_EnableAsynchronousDecompression; it is deliberately
   NOT set here, so this call requests synchronous decode with
   respect to handler delivery. The code does not rely on that
   timing either way: VTDecompressionSessionWaitForAsynchronous-
   Frames runs inside the handler block's scope before the result
   struct is read or anything is torn down, and the acquire-load of
   ctx->done fails closed if the handler never ran (e.g. a submit
   error). The runner must confirm the actual delivery timing and
   thread for flags == 0 on the handler-form API. */
#define FC_VTB_DECODE_FLAGS_NONE 0u

/* CMTime layout (value, timescale, flags, epoch). Wave-10 audit
   against CoreMedia CMTime.h: CMTimeValue is int64_t, CMTimeScale is
   uint32_t, CMTimeFlags is uint32_t, CMTimeEpoch is int64_t, in that
   order (flags follows timescale; epoch is last, not swapped). The
   timescale field was int32_t here before this wave: same size and
   offsets, wrong signedness, now corrected to uint32_t. On the
   64-bit Apple platforms the asserts pin offsets 0/8/12/16 and the
   24-byte size; they are skipped on a hypothetical non-LP64 target
   where int64_t alignment could differ. */
typedef struct {
    int64_t value;
    uint32_t timescale;
    uint32_t flags;
    int64_t epoch;
} fc_vtb_cm_time_t;

#if defined(__LP64__)
_Static_assert(sizeof(fc_vtb_cm_time_t) == 24, "CMTime size");
_Static_assert(offsetof(fc_vtb_cm_time_t, timescale) == 8, "CMTime timescale");
_Static_assert(offsetof(fc_vtb_cm_time_t, flags) == 12, "CMTime flags");
_Static_assert(offsetof(fc_vtb_cm_time_t, epoch) == 16, "CMTime epoch");
#endif

/* CMSampleTimingInfo: presentation, decode, duration (header order). */
typedef struct {
    fc_vtb_cm_time_t presentation_ts;
    fc_vtb_cm_time_t decode_ts;
    fc_vtb_cm_time_t duration;
} fc_vtb_cm_sample_timing_info_t;

#if defined(__LP64__)
_Static_assert(sizeof(fc_vtb_cm_sample_timing_info_t) == 72,
               "CMSampleTimingInfo size");
#endif

/* Plain-C session callback record accepted by
   VTDecompressionSessionCreate. Passed as NULL here because delivery
   uses the per-frame block instead; modelled so the create signature
   matches the real header. */
typedef void (*fc_vtb_vt_output_callback_fn)(
    void *decompression_output_refcon, void *source_frame_refcon,
    fc_vtb_os_status_t status, uint32_t info_flags,
    fc_vtb_pixel_buffer_ref_t image_buffer,
    fc_vtb_cm_time_t presentation_ts, fc_vtb_cm_time_t duration);

typedef struct {
    fc_vtb_vt_output_callback_fn callback;
    void *decompression_output_refcon;
} fc_vtb_vt_output_callback_record_t;

/* Per-frame output handler block delivered to
   VTDecompressionSessionDecodeFrameWithOutputHandler. Parameter order
   matches the header: status, info flags, image buffer, presentation
   timestamp, presentation duration. Naming this type (and the literal
   in fc_gpu_videotoolbox_decode_frame) is what requires -fblocks. */
typedef void (^fc_vtb_output_handler_block_t)(
    fc_vtb_os_status_t status, uint32_t info_flags,
    fc_vtb_pixel_buffer_ref_t image_buffer,
    fc_vtb_cm_time_t presentation_ts, fc_vtb_cm_time_t duration);

/* VideoToolbox. VTIsHardwareDecodeSupported returns a Boolean
   (unsigned char). */
typedef unsigned char (*fc_vtb_vt_is_hw_decode_supported_fn)(
    fc_vtb_codec_type_t codec_type);
typedef fc_vtb_os_status_t (*fc_vtb_vt_session_create_fn)(
    fc_vtb_cf_allocator_ref_t allocator,
    fc_vtb_format_desc_ref_t format_description,
    fc_vtb_cf_dictionary_ref_t video_decoder_specification,
    fc_vtb_cf_dictionary_ref_t image_buffer_attributes,
    const fc_vtb_vt_output_callback_record_t *output_callback,
    fc_vtb_session_ref_t *session_out);
typedef fc_vtb_os_status_t (*fc_vtb_vt_decode_with_handler_fn)(
    fc_vtb_session_ref_t session, fc_vtb_sample_buffer_ref_t sample_buffer,
    uint32_t decode_flags, uint32_t *info_flags_out,
    fc_vtb_output_handler_block_t output_handler);
typedef void (*fc_vtb_vt_session_invalidate_fn)(fc_vtb_session_ref_t session);
typedef fc_vtb_os_status_t (*fc_vtb_vt_session_wait_fn)(
    fc_vtb_session_ref_t session);

/* CoreMedia. NALUnitHeaderLength is the length-field size used in the
   sample buffer; this file always emits 4-byte lengths, so it is 4. */
typedef fc_vtb_os_status_t (*fc_vtb_cm_format_desc_h264_fn)(
    fc_vtb_cf_allocator_ref_t allocator, size_t parameter_set_count,
    const uint8_t *const *parameter_set_pointers,
    const size_t *parameter_set_sizes, int32_t nal_unit_header_length,
    fc_vtb_format_desc_ref_t *format_desc_out);
/* memory_block NULL allocates block_length bytes of block-buffer-owned
   storage, which CMBlockBufferReplaceDataBytes then fills. */
typedef fc_vtb_os_status_t (*fc_vtb_cm_block_buffer_create_fn)(
    fc_vtb_cf_allocator_ref_t allocator, void *memory_block,
    size_t block_length, fc_vtb_cf_allocator_ref_t block_allocator,
    const void *custom_block_source, size_t offset_to_data,
    size_t data_length, uint32_t flags, fc_vtb_block_buffer_ref_t *out);
typedef fc_vtb_os_status_t (*fc_vtb_cm_block_buffer_replace_fn)(
    const void *data_bytes, fc_vtb_block_buffer_ref_t block_buffer,
    size_t offset_to_data, size_t data_length);
typedef fc_vtb_os_status_t (*fc_vtb_cm_sample_buffer_create_fn)(
    fc_vtb_cf_allocator_ref_t allocator,
    fc_vtb_block_buffer_ref_t data_buffer, unsigned char make_data_ready,
    void *make_data_ready_callback, void *make_data_ready_refcon,
    fc_vtb_format_desc_ref_t format_description, size_t num_samples,
    size_t num_sample_timing_entries,
    const fc_vtb_cm_sample_timing_info_t *sample_timing_array,
    size_t num_sample_size_entries, const size_t *sample_size_array,
    fc_vtb_sample_buffer_ref_t *sample_buffer_out);

/* CoreVideo. */
typedef size_t (*fc_vtb_cv_pixel_buffer_get_size_fn)(
    fc_vtb_pixel_buffer_ref_t pixel_buffer);
typedef uint32_t (*fc_vtb_cv_pixel_buffer_get_format_fn)(
    fc_vtb_pixel_buffer_ref_t pixel_buffer);
typedef fc_vtb_os_status_t (*fc_vtb_cv_pixel_buffer_lock_fn)(
    fc_vtb_pixel_buffer_ref_t pixel_buffer, uint64_t lock_flags);
typedef void *(*fc_vtb_cv_pixel_buffer_get_plane_fn)(
    fc_vtb_pixel_buffer_ref_t pixel_buffer, size_t plane_index);
typedef size_t (*fc_vtb_cv_pixel_buffer_get_plane_stride_fn)(
    fc_vtb_pixel_buffer_ref_t pixel_buffer, size_t plane_index);

/* CoreFoundation. */
typedef void (*fc_vtb_cf_release_fn)(fc_vtb_cf_type_ref_t value);
typedef fc_vtb_cf_type_ref_t (*fc_vtb_cf_retain_fn)(fc_vtb_cf_type_ref_t value);
/* CFDictionaryCreateMutable(NULL allocator = default, capacity,
   &keyCallbacks, &valueCallbacks). The callbacks arguments point at
   the exported kCFTypeDictionaryKeyCallBacks / ValueCallBacks structs
   themselves, so they are modelled as opaque pointers here. */
typedef fc_vtb_cf_dictionary_ref_t (*fc_vtb_cf_dict_create_mutable_fn)(
    fc_vtb_cf_allocator_ref_t allocator, long capacity,
    const void *key_callbacks, const void *value_callbacks);
typedef void (*fc_vtb_cf_dict_set_value_fn)(
    fc_vtb_cf_dictionary_ref_t dictionary, const void *key,
    const void *value);

/* dlsym yields void*; memcpy into the typed pointer avoids the
   pedantic object-to-function-pointer conversion. The copy is
   exact-size (sizeof(out_var), a function-pointer object) from the
   void* temporary, so the suppression inside the macro is bounded. */
#define FC_VTB_RESOLVE(handle, symbol_name, out_var)                        \
    do {                                                                    \
        void *fc_vtb_raw = dlsym((handle), (symbol_name));                  \
        /* NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling) */ \
        memcpy((void *)&(out_var), (const void *)&fc_vtb_raw,               \
               sizeof(out_var));                                            \
    } while (0)

typedef struct {
    void *vt_handle;
    void *cm_handle;
    void *cv_handle;
    void *cf_handle;
    fc_vtb_vt_is_hw_decode_supported_fn is_hw_supported;
    fc_vtb_vt_session_create_fn session_create;
    fc_vtb_vt_decode_with_handler_fn decode_with_handler;
    fc_vtb_vt_session_invalidate_fn session_invalidate;
    fc_vtb_vt_session_wait_fn session_wait;
    fc_vtb_cm_format_desc_h264_fn format_desc_h264;
    fc_vtb_cm_block_buffer_create_fn block_buffer_create;
    fc_vtb_cm_block_buffer_replace_fn block_buffer_replace;
    fc_vtb_cm_sample_buffer_create_fn sample_buffer_create;
    fc_vtb_cv_pixel_buffer_get_size_fn pixel_get_width;
    fc_vtb_cv_pixel_buffer_get_size_fn pixel_get_height;
    fc_vtb_cv_pixel_buffer_get_format_fn pixel_get_format;
    fc_vtb_cv_pixel_buffer_lock_fn pixel_lock;
    fc_vtb_cv_pixel_buffer_lock_fn pixel_unlock;
    fc_vtb_cv_pixel_buffer_get_plane_fn pixel_get_plane;
    fc_vtb_cv_pixel_buffer_get_plane_stride_fn pixel_get_plane_stride;
    fc_vtb_cf_release_fn cf_release;
    fc_vtb_cf_retain_fn cf_retain;
    /* Optional hardware-decoder specification pieces (wave 7). Any of
       these may be NULL on a framework build that lacks them; the
       caller then passes a NULL specification and decode proceeds. */
    fc_vtb_cf_dict_create_mutable_fn dict_create_mutable;
    fc_vtb_cf_dict_set_value_fn dict_set_value;
    fc_vtb_cf_type_ref_t cf_boolean_true; /* dereferenced kCFBooleanTrue
                                             (CFBooleanRef-as-void*) */
    fc_vtb_cf_type_ref_t vt_hw_decode_key; /* dereferenced VT spec key
                                              (CFStringRef-as-void*:
                                              kVTVideoDecoderSpecification_
                                              EnableHardwareAccelerated-
                                              VideoDecoder is a CFString) */
    const void *dict_key_callbacks; /* &kCFTypeDictionaryKeyCallBacks */
    const void *dict_value_callbacks; /* &kCFTypeDictionaryValueCallBacks */
} fc_vtb_api_t;

static uint8_t fc_vtb_clip8(int value)
{
    if (value < 0) {
        return 0;
    }
    if (value > 255) {
        return 255;
    }
    return (uint8_t)value;
}

/* Planar I420 (Y plane, then U/V planes at half resolution, nearest
   chroma) to RGB24 using the BT.601 limited-range formula pattern from
   fc_h264.c. Used for 'y420' (planar, video/limited range) pixel
   buffers. This file has no SPS RBSP parser, so the SPS VUI
   colour/full-range flags are never captured; limited range is an
   explicit assumption of both converters here (wave-7 audit).
   Wave-11 stride audit: every stride here comes from
   CVPixelBufferGetBytesPerRowOfPlane for that plane and may exceed
   the minimum row width (alignment padding). Row advances use the
   stride; intra-row reads are bounded by the width/chroma_width
   checks below against the same strides, so padding is never read. */
static fc_status_t fc_vtb_yuv420p_to_rgb24(uint32_t width, uint32_t height,
                                           const uint8_t *y_plane,
                                           size_t y_stride,
                                           const uint8_t *u_plane,
                                           size_t u_stride,
                                           const uint8_t *v_plane,
                                           size_t v_stride,
                                           fc_image_t **out)
{
    fc_status_t status;
    fc_image_t *image = NULL;
    uint32_t x;
    uint32_t y;
    uint32_t chroma_width;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (y_plane == NULL || u_plane == NULL || v_plane == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_validate_dimensions(width, height);
    if (status != FC_OK) {
        return status;
    }
    chroma_width = (width + 1u) / 2u;
    if (y_stride < (size_t)width || u_stride < (size_t)chroma_width ||
        v_stride < (size_t)chroma_width) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_create(width, height, FC_PIXFMT_RGB24, &image);
    if (status != FC_OK) {
        return status;
    }
    for (y = 0; y < height; y++) {
        uint8_t *dst_row = image->data + (size_t)y * image->stride;
        const uint8_t *y_row = y_plane + (size_t)y * y_stride;
        const uint8_t *u_row = u_plane + (size_t)(y / 2u) * u_stride;
        const uint8_t *v_row = v_plane + (size_t)(y / 2u) * v_stride;
        for (x = 0; x < width; x++) {
            int yy = (int)y_row[x] - 16;
            int cbc = (int)u_row[x / 2u] - 128;
            int crc = (int)v_row[x / 2u] - 128;
            uint8_t *dst = dst_row + (size_t)x * 3u;
            dst[0] = fc_vtb_clip8((298 * yy + 409 * crc + 128) >> 8);
            dst[1] = fc_vtb_clip8((298 * yy - 100 * cbc - 208 * crc + 128) >> 8);
            dst[2] = fc_vtb_clip8((298 * yy + 516 * cbc + 128) >> 8);
        }
    }
    *out = image;
    return FC_OK;
}

/* Bi-planar 4:2:0 ('420v', video/limited range): Y plane plus one
   plane of interleaved Cb/Cr pairs (Cb first, NV12 order) at half
   resolution. Same BT.601 limited formula as the planar helper. The
   chroma stride is bytes per Cb/Cr row (>= 2*chroma_width, padding
   included) and the row is y/2; the deinterleave is the (x/2)*2 /
   (x/2)*2+1 indexing in the loop below, audited wave 7.
   Wave-11 stride audit, re-verified: plane 1 from
   CVPixelBufferGetBaseAddressOfPlane(1) is that interleaved CbCr
   plane, and CVPixelBufferGetBytesPerRowOfPlane(1) may exceed
   ceil(width/2)*2 when the row is padded to an alignment boundary.
   The check below requires cbcr_stride >= 2*ceil(width/2), the row
   advance multiplies by cbcr_stride (not by the packed width), and
   the largest intra-row offset, ((width-1)/2)*2+1, is < 2*chroma_
   width for both even and odd widths, so padding bytes at the end
   of each chroma row are never read. The y_stride handling is the
   same shape (>= width, row advance by stride). */
static fc_status_t fc_vtb_biplanar420_to_rgb24(uint32_t width, uint32_t height,
                                               const uint8_t *y_plane,
                                               size_t y_stride,
                                               const uint8_t *cbcr_plane,
                                               size_t cbcr_stride,
                                               fc_image_t **out)
{
    fc_status_t status;
    fc_image_t *image = NULL;
    uint32_t x;
    uint32_t y;
    uint32_t chroma_width;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (y_plane == NULL || cbcr_plane == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_validate_dimensions(width, height);
    if (status != FC_OK) {
        return status;
    }
    chroma_width = (width + 1u) / 2u;
    if (y_stride < (size_t)width ||
        cbcr_stride < (size_t)chroma_width * 2u) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_create(width, height, FC_PIXFMT_RGB24, &image);
    if (status != FC_OK) {
        return status;
    }
    for (y = 0; y < height; y++) {
        uint8_t *dst_row = image->data + (size_t)y * image->stride;
        const uint8_t *y_row = y_plane + (size_t)y * y_stride;
        const uint8_t *c_row =
            cbcr_plane + (size_t)(y / 2u) * cbcr_stride;
        for (x = 0; x < width; x++) {
            int yy = (int)y_row[x] - 16;
            int cbc = (int)c_row[(size_t)(x / 2u) * 2u] - 128;
            int crc = (int)c_row[(size_t)(x / 2u) * 2u + 1u] - 128;
            uint8_t *dst = dst_row + (size_t)x * 3u;
            dst[0] = fc_vtb_clip8((298 * yy + 409 * crc + 128) >> 8);
            dst[1] = fc_vtb_clip8((298 * yy - 100 * cbc - 208 * crc + 128) >> 8);
            dst[2] = fc_vtb_clip8((298 * yy + 516 * cbc + 128) >> 8);
        }
    }
    *out = image;
    return FC_OK;
}

/* dlsym on a data symbol returns the address of the exported variable,
   not the variable's value. For CFString/CFBoolean constants the
   variable holds a CF reference, so this copies that reference out
   (kCFBooleanTrue, kVTVideoDecoderSpecification_* keys). The dictionary
   callback structs are the opposite case: the variable IS the struct,
   so callers keep the dlsym address itself for those. */
static fc_vtb_cf_type_ref_t fc_vtb_resolve_data_ref(void *handle,
                                                    const char *name)
{
    void *address = dlsym(handle, name);

    if (address == NULL) {
        return NULL;
    }
    return *(fc_vtb_cf_type_ref_t *)address;
}

/* Loads every framework and symbol the decode path needs. Returns 1
   only when all handles opened and every symbol resolved; the caller
   releases retained objects before fc_vtb_api_unload dlcloses. */
static int fc_vtb_api_load(fc_vtb_api_t *api)
{
    if (api == NULL) {
        return 0;
    }
    /* Exact-size clear of the whole api struct. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(api, 0, sizeof(*api));

    api->vt_handle = dlopen(
        "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox",
        RTLD_NOW);
    if (api->vt_handle == NULL) {
        goto fc_vtb_load_failed;
    }
    api->cm_handle = dlopen(
        "/System/Library/Frameworks/CoreMedia.framework/CoreMedia",
        RTLD_NOW);
    if (api->cm_handle == NULL) {
        goto fc_vtb_load_failed;
    }
    api->cv_handle = dlopen(
        "/System/Library/Frameworks/CoreVideo.framework/CoreVideo",
        RTLD_NOW);
    if (api->cv_handle == NULL) {
        goto fc_vtb_load_failed;
    }
    api->cf_handle = dlopen(
        "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
        RTLD_NOW);
    if (api->cf_handle == NULL) {
        goto fc_vtb_load_failed;
    }

    FC_VTB_RESOLVE(api->vt_handle, "VTIsHardwareDecodeSupported",
                   api->is_hw_supported);
    FC_VTB_RESOLVE(api->vt_handle, "VTDecompressionSessionCreate",
                   api->session_create);
    FC_VTB_RESOLVE(api->vt_handle,
                   "VTDecompressionSessionDecodeFrameWithOutputHandler",
                   api->decode_with_handler);
    FC_VTB_RESOLVE(api->vt_handle, "VTDecompressionSessionInvalidate",
                   api->session_invalidate);
    FC_VTB_RESOLVE(api->vt_handle,
                   "VTDecompressionSessionWaitForAsynchronousFrames",
                   api->session_wait);
    FC_VTB_RESOLVE(api->cm_handle,
                   "CMFormatDescriptionCreateFromH264ParameterSets",
                   api->format_desc_h264);
    FC_VTB_RESOLVE(api->cm_handle, "CMBlockBufferCreateWithMemoryBlock",
                   api->block_buffer_create);
    FC_VTB_RESOLVE(api->cm_handle, "CMBlockBufferReplaceDataBytes",
                   api->block_buffer_replace);
    FC_VTB_RESOLVE(api->cm_handle, "CMSampleBufferCreate",
                   api->sample_buffer_create);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferGetWidth",
                   api->pixel_get_width);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferGetHeight",
                   api->pixel_get_height);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferGetPixelFormatType",
                   api->pixel_get_format);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferLockBaseAddress",
                   api->pixel_lock);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferUnlockBaseAddress",
                   api->pixel_unlock);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferGetBaseAddressOfPlane",
                   api->pixel_get_plane);
    FC_VTB_RESOLVE(api->cv_handle, "CVPixelBufferGetBytesPerRowOfPlane",
                   api->pixel_get_plane_stride);
    FC_VTB_RESOLVE(api->cf_handle, "CFRelease", api->cf_release);
    FC_VTB_RESOLVE(api->cf_handle, "CFRetain", api->cf_retain);
    /* Optional (wave 7): hardware decoder specification. Resolved but
       deliberately NOT in the required check below, so a build lacking
       any piece falls back to a NULL specification instead of failing
       the whole decode. The two data-ref values are dereferenced
       copies; the two callback pointers are struct addresses. */
    FC_VTB_RESOLVE(api->cf_handle, "CFDictionaryCreateMutable",
                   api->dict_create_mutable);
    FC_VTB_RESOLVE(api->cf_handle, "CFDictionarySetValue",
                   api->dict_set_value);
    api->cf_boolean_true =
        fc_vtb_resolve_data_ref(api->cf_handle, "kCFBooleanTrue");
    api->vt_hw_decode_key = fc_vtb_resolve_data_ref(
        api->vt_handle,
        "kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder");
    api->dict_key_callbacks =
        dlsym(api->cf_handle, "kCFTypeDictionaryKeyCallBacks");
    api->dict_value_callbacks =
        dlsym(api->cf_handle, "kCFTypeDictionaryValueCallBacks");

    if (api->is_hw_supported == NULL || api->session_create == NULL ||
        api->decode_with_handler == NULL || api->session_invalidate == NULL ||
        api->session_wait == NULL || api->format_desc_h264 == NULL ||
        api->block_buffer_create == NULL || api->block_buffer_replace == NULL ||
        api->sample_buffer_create == NULL || api->pixel_get_width == NULL ||
        api->pixel_get_height == NULL || api->pixel_get_format == NULL ||
        api->pixel_lock == NULL || api->pixel_unlock == NULL ||
        api->pixel_get_plane == NULL || api->pixel_get_plane_stride == NULL ||
        api->cf_release == NULL || api->cf_retain == NULL) {
        goto fc_vtb_load_failed;
    }
    return 1;

fc_vtb_load_failed:
    if (api->cf_handle != NULL) {
        (void)dlclose(api->cf_handle);
        api->cf_handle = NULL;
    }
    if (api->cv_handle != NULL) {
        (void)dlclose(api->cv_handle);
        api->cv_handle = NULL;
    }
    if (api->cm_handle != NULL) {
        (void)dlclose(api->cm_handle);
        api->cm_handle = NULL;
    }
    if (api->vt_handle != NULL) {
        (void)dlclose(api->vt_handle);
        api->vt_handle = NULL;
    }
    return 0;
}

static void fc_vtb_api_unload(fc_vtb_api_t *api)
{
    if (api->cf_handle != NULL) {
        (void)dlclose(api->cf_handle);
        api->cf_handle = NULL;
    }
    if (api->cv_handle != NULL) {
        (void)dlclose(api->cv_handle);
        api->cv_handle = NULL;
    }
    if (api->cm_handle != NULL) {
        (void)dlclose(api->cm_handle);
        api->cm_handle = NULL;
    }
    if (api->vt_handle != NULL) {
        (void)dlclose(api->vt_handle);
        api->vt_handle = NULL;
    }
}

/* Best-effort hardware decoder specification {EnableHardware...: true}
   for VTDecompressionSessionCreate. Returns NULL (VideoToolbox chooses
   the decoder) when any optional piece is missing or creation fails;
   the caller releases a non-NULL result after the create call, since
   the session retains/copies what it needs. Never fails the decode.
   Wave-10 ownership audit: the key is a CFStringRef global and the
   value is kCFBooleanTrue (CFBooleanRef), both modelled as the
   void* fc_vtb_cf_type_ref_t; CFDictionarySetValue takes
   (const void *key, const void *value), so the modelled types line
   up with the real key/value types. The kCFType...CallBacks retain
   the key and value when set, so this file takes no separate retain
   on them and the dictionary's own release balances those retains
   (both are immortal singletons regardless). The caller releases the
   dictionary exactly once, after VTDecompressionSessionCreate has
   returned, on both the success and failure paths (see the call
   site): assumption, per the usual CF create-rule reading of that
   API, is that the session copies/retains the specification it needs
   at creation and does not borrow the caller's dictionary beyond the
   call. The macOS runner must confirm this empirically. */
static fc_vtb_cf_dictionary_ref_t fc_vtb_create_hw_decoder_spec(
    const fc_vtb_api_t *api)
{
    fc_vtb_cf_dictionary_ref_t spec = NULL;

    if (api == NULL || api->dict_create_mutable == NULL ||
        api->dict_set_value == NULL || api->cf_boolean_true == NULL ||
        api->vt_hw_decode_key == NULL || api->dict_key_callbacks == NULL ||
        api->dict_value_callbacks == NULL) {
        return NULL;
    }
    spec = api->dict_create_mutable(NULL, 1L, api->dict_key_callbacks,
                                     api->dict_value_callbacks);
    if (spec == NULL) {
        return NULL;
    }
    api->dict_set_value(spec, api->vt_hw_decode_key, api->cf_boolean_true);
    return spec;
}

/* One NAL unit view into caller-owned bytes (header byte included). */
typedef struct {
    const uint8_t *ptr;
    size_t len;
    uint32_t type;
} fc_vtb_nal_view_t;

static int fc_vtb_find_start_code(const uint8_t *data, size_t len,
                                  size_t from, size_t *index_out)
{
    size_t i;

    if (from > len) {
        return 0;
    }
    for (i = from; i + 2u < len; i++) {
        if (data[i] == 0u && data[i + 1u] == 0u && data[i + 2u] == 1u) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

/* Annex B iterator. Returns 1 with a NAL view (skipping empty units
   between consecutive start codes), 0 at end of stream. A zero byte
   directly before a following start code belongs to that start code
   (the 4-byte form) and is excluded, matching fc_h264.c. */
static int fc_vtb_annexb_next(const uint8_t *data, size_t len,
                              size_t *pos_io, fc_vtb_nal_view_t *view)
{
    size_t pos = *pos_io;
    size_t start_code = 0u;

    while (fc_vtb_find_start_code(data, len, pos, &start_code)) {
        size_t payload = start_code + 3u;
        size_t next_code = 0u;
        size_t end = len;

        if (fc_vtb_find_start_code(data, len, payload, &next_code)) {
            end = next_code;
            if (end > payload && data[end - 1u] == 0u) {
                end -= 1u;
            }
            *pos_io = next_code;
        } else {
            *pos_io = len;
        }
        if (end > payload) {
            view->ptr = data + payload;
            view->len = end - payload;
            view->type = (uint32_t)(data[payload] & 31u);
            return 1;
        }
        pos = *pos_io;
    }
    *pos_io = len;
    return 0;
}

/* AVCC iterator over length_size-byte big-endian lengths (1, 2 or 4).
   Returns 1 with a NAL view, 0 at end, -1 on malformed lengths. */
static int fc_vtb_avcc_next(const uint8_t *data, size_t len,
                            size_t length_size, size_t *pos_io,
                            fc_vtb_nal_view_t *view)
{
    size_t pos = *pos_io;
    size_t nal_len = 0u;
    size_t i;

    if (length_size != 1u && length_size != 2u && length_size != 4u) {
        return -1;
    }
    if (pos >= len) {
        return 0;
    }
    if (len - pos < length_size) {
        return -1;
    }
    for (i = 0u; i < length_size; i++) {
        nal_len = (nal_len << 8) | (size_t)data[pos + i];
    }
    pos += length_size;
    if (nal_len == 0u || nal_len > len - pos) {
        return -1;
    }
    view->ptr = data + pos;
    view->len = nal_len;
    view->type = (uint32_t)(data[pos] & 31u);
    *pos_io = pos + nal_len;
    return 1;
}

static int fc_vtb_next_nal(const uint8_t *data, size_t len, int annexb,
                           size_t length_size, size_t *pos_io,
                           fc_vtb_nal_view_t *view)
{
    if (annexb) {
        return fc_vtb_annexb_next(data, len, pos_io, view);
    }
    return fc_vtb_avcc_next(data, len, length_size, pos_io, view);
}

static int fc_vtb_starts_with_start_code(const uint8_t *data, size_t len)
{
    return len >= 3u && data[0] == 0u && data[1] == 0u && data[2] == 1u;
}

/* First SPS (type 7) and PPS (type 8) views in an Annex B buffer. */
static void fc_vtb_annexb_find_param_sets(const uint8_t *data, size_t len,
                                          fc_vtb_nal_view_t *sps_out,
                                          int *have_sps_out,
                                          fc_vtb_nal_view_t *pps_out,
                                          int *have_pps_out)
{
    size_t pos = 0u;
    fc_vtb_nal_view_t view;

    while (fc_vtb_annexb_next(data, len, &pos, &view)) {
        if (view.type == 7u && !*have_sps_out) {
            *sps_out = view;
            *have_sps_out = 1;
        } else if (view.type == 8u && !*have_pps_out) {
            *pps_out = view;
            *have_pps_out = 1;
        }
        if (*have_sps_out && *have_pps_out) {
            break;
        }
    }
}

/* Parses an avcC record in codec_private: byte 4 low bits give
   lengthSizeMinusOne (2 is reserved and rejected, as in fc_h264.c),
   byte 5 low bits the SPS count, then 2-byte lengths and SPS units,
   a PPS count byte, then the same again. SPS/PPS bytes keep their NAL
   header byte, which CMFormatDescriptionCreateFromH264ParameterSets
   expects. Returns FC_OK with views into codec_private, or
   FC_ERR_UNSUPPORTED on any malformed/truncated record. */
static fc_status_t fc_vtb_parse_avcc_param_sets(
    const uint8_t *cp, size_t cp_len, fc_vtb_nal_view_t *sps_out,
    int *have_sps_out, fc_vtb_nal_view_t *pps_out, int *have_pps_out,
    size_t *length_size_out)
{
    size_t pos;
    uint32_t num_sps;
    uint32_t num_pps;
    uint32_t i;
    int length_minus_one;

    if (cp == NULL || cp_len < 7u || cp[0] != 1u) {
        return FC_ERR_UNSUPPORTED;
    }
    length_minus_one = (int)(cp[4] & 3u);
    if (length_minus_one == 2) {
        return FC_ERR_UNSUPPORTED;
    }
    *length_size_out = (size_t)length_minus_one + 1u;
    num_sps = (uint32_t)(cp[5] & 31u);
    pos = 6u;
    for (i = 0u; i < num_sps; i++) {
        size_t unit_len;

        if (cp_len - pos < 2u) {
            return FC_ERR_UNSUPPORTED;
        }
        unit_len = ((size_t)cp[pos] << 8) | (size_t)cp[pos + 1u];
        pos += 2u;
        if (unit_len == 0u || unit_len > cp_len - pos) {
            return FC_ERR_UNSUPPORTED;
        }
        if (!*have_sps_out) {
            sps_out->ptr = cp + pos;
            sps_out->len = unit_len;
            sps_out->type = 7u;
            *have_sps_out = 1;
        }
        pos += unit_len;
    }
    if (pos >= cp_len) {
        return FC_ERR_UNSUPPORTED;
    }
    num_pps = (uint32_t)cp[pos];
    pos += 1u;
    for (i = 0u; i < num_pps; i++) {
        size_t unit_len;

        if (cp_len - pos < 2u) {
            return FC_ERR_UNSUPPORTED;
        }
        unit_len = ((size_t)cp[pos] << 8) | (size_t)cp[pos + 1u];
        pos += 2u;
        if (unit_len == 0u || unit_len > cp_len - pos) {
            return FC_ERR_UNSUPPORTED;
        }
        if (!*have_pps_out) {
            pps_out->ptr = cp + pos;
            pps_out->len = unit_len;
            pps_out->type = 8u;
            *have_pps_out = 1;
        }
        pos += unit_len;
    }
    return FC_OK;
}

/* Builds the sample payload VideoToolbox expects: 4-byte big-endian
   length + NAL unit (header included) per unit, SPS/PPS excluded (they
   live in the format description), emulation-prevention bytes kept
   exactly as stored (that is the AVCC stored form AVFoundation feeds
   the decoder; stripping them is the container parsers' RBSP concern,
   not this layer's). Input may be Annex B or AVCC with length_size
   byte lengths regardless of the output length size. Two passes over
   the iterator: measure, then fill. UNVERIFIED on macOS. */
static fc_status_t fc_vtb_build_sample(const uint8_t *data, size_t len,
                                       int annexb, size_t length_size,
                                       uint8_t **au_out, size_t *au_len_out)
{
    fc_vtb_nal_view_t view;
    size_t pos = 0u;
    size_t total = 0u;
    size_t written = 0u;
    uint8_t *au = NULL;
    int found;

    *au_out = NULL;
    *au_len_out = 0u;
    while ((found = fc_vtb_next_nal(data, len, annexb, length_size, &pos,
                                    &view)) == 1) {
        if (view.type == 7u || view.type == 8u) {
            continue;
        }
        if (view.len > SIZE_MAX - total - 4u) {
            return FC_ERR_UNSUPPORTED;
        }
        total += 4u + view.len;
    }
    if (found < 0 || total == 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    au = (uint8_t *)malloc(total);
    if (au == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    pos = 0u;
    while ((found = fc_vtb_next_nal(data, len, annexb, length_size, &pos,
                                    &view)) == 1) {
        if (view.type == 7u || view.type == 8u) {
            continue;
        }
        au[written] = (uint8_t)((view.len >> 24) & 0xffu);
        au[written + 1u] = (uint8_t)((view.len >> 16) & 0xffu);
        au[written + 2u] = (uint8_t)((view.len >> 8) & 0xffu);
        au[written + 3u] = (uint8_t)(view.len & 0xffu);
        /* Bounded by the measured total: pass 1 overflow-checked the
           sum, so written+4+view.len stays within the total-byte au
           allocation, and written==total is verified after the loop. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(au + written + 4u, view.ptr, view.len);
        written += 4u + view.len;
    }
    if (found < 0 || written != total) {
        free(au);
        return FC_ERR_UNSUPPORTED;
    }
    *au_out = au;
    *au_len_out = total;
    return FC_OK;
}

/* Result handed to the output-handler block. The block captures a
   pointer to this stack struct; the main thread waits for asynchronous
   frames before reading it, and the struct outlives the call. Wave-7
   sync fix: `done` is touched only through __atomic builtins. The
   block stores status/image (after CFRetain) and then release-stores
   done=1; the reader acquire-loads done after the wait, so those
   writes happen-before the reads. Plain/volatile flag access (wave 6)
   relied entirely on the opaque wait for ordering. */
typedef struct {
    fc_vtb_pixel_buffer_ref_t image; /* retained by the block */
    fc_vtb_os_status_t status;
    int done; /* __atomic access only; see above */
} fc_vtb_decode_ctx_t;

#undef FC_VTB_RESOLVE

fc_status_t fc_gpu_videotoolbox_decode_frame(const uint8_t *data, size_t len,
                                             const uint8_t *codec_private,
                                             size_t cp_len, fc_image_t **out)
{
    fc_vtb_api_t api;
    fc_vtb_nal_view_t sps;
    fc_vtb_nal_view_t pps;
    int have_sps = 0;
    int have_pps = 0;
    int have_avcc = 0;
    int annexb_data;
    size_t length_size = 4u;
    uint8_t *au = NULL;
    size_t au_len = 0u;
    fc_vtb_format_desc_ref_t format_desc = NULL;
    fc_vtb_block_buffer_ref_t block_buffer = NULL;
    fc_vtb_sample_buffer_ref_t sample_buffer = NULL;
    fc_vtb_session_ref_t session = NULL;
    fc_vtb_pixel_buffer_ref_t image_buffer = NULL;
    fc_vtb_cm_sample_timing_info_t timing;
    size_t sample_size;
    uint32_t info_flags = 0u;
    fc_vtb_decode_ctx_t decode_ctx;
    fc_vtb_cf_retain_fn cf_retain;
    fc_vtb_cf_dictionary_ref_t decoder_spec = NULL;
    int hw_supported = 0;
    fc_vtb_os_status_t vt_status;
    fc_status_t status = FC_ERR_UNSUPPORTED;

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
    /* Exact-size clears of the local view structs. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&sps, 0, sizeof(sps));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&pps, 0, sizeof(pps));

    /* Parameter sets: avcC first, then an Annex B codec_private, then
       in-band SPS/PPS in an Annex B access unit. All views point into
       caller-owned buffers that outlive this call. */
    if (codec_private != NULL && cp_len >= 7u && codec_private[0] == 1u) {
        status = fc_vtb_parse_avcc_param_sets(
            codec_private, cp_len, &sps, &have_sps, &pps, &have_pps,
            &length_size);
        if (status != FC_OK) {
            return FC_ERR_UNSUPPORTED;
        }
        have_avcc = 1;
    } else if (codec_private != NULL && cp_len > 0u) {
        fc_vtb_annexb_find_param_sets(codec_private, cp_len, &sps, &have_sps,
                                      &pps, &have_pps);
    }
    if (!have_sps || !have_pps) {
        fc_vtb_annexb_find_param_sets(data, len, &sps, &have_sps, &pps,
                                      &have_pps);
    }
    if (!have_sps || !have_pps) {
        return FC_ERR_UNSUPPORTED;
    }

    /* Sample form: AVCC when avcC is present and the unit does not start
       with a start code (mirrors fc_h264_build_nal_list); retry as
       Annex B when AVCC yields nothing, so Annex-B-wrapped samples in
       avcC streams still decode. */
    annexb_data = !have_avcc || fc_vtb_starts_with_start_code(data, len);
    status = fc_vtb_build_sample(data, len, annexb_data, length_size, &au,
                                 &au_len);
    if (status != FC_OK && !annexb_data) {
        status = fc_vtb_build_sample(data, len, 1, length_size, &au, &au_len);
    }
    if (status != FC_OK) {
        return FC_ERR_UNSUPPORTED;
    }

    /* Exact-size clear of the local decode context. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&decode_ctx, 0, sizeof(decode_ctx));
    status = FC_ERR_UNSUPPORTED;
    if (!fc_vtb_api_load(&api)) {
        goto fc_vtb_decode_done;
    }
    cf_retain = api.cf_retain;

    /* Hardware query steers the decoder specification only: a session
       that ends up software is still a valid decode, so the result
       never gates the attempt. */
    hw_supported = api.is_hw_supported(FC_VTB_CODEC_TYPE_H264) != 0;

    /* Wave-11 pointer audit: the arrays are declared with exactly
       the real parameter types -- parameterSetCount 2 (SPS first,
       PPS second), parameterSetPointers as const uint8_t *const *
       (decayed from this const-pointer array), parameterSetSizes
       as const size_t pairs matching each pointer -- so no
       qualifier conversion is needed at the call. Both views keep
       their NAL header byte (the avcC parser and the Annex B
       iterator both start at the header), which is the form this
       API expects, and NALUnitHeaderLength 4 matches the 4-byte
       lengths fc_vtb_build_sample emits. */
    const uint8_t *const param_ptrs[2] = {sps.ptr, pps.ptr};
    const size_t param_sizes[2] = {sps.len, pps.len};
    /* Wave-10 audit, retained: CMFormatDescriptionCreateFromH264-
       ParameterSets copies the SPS/PPS bytes into the format
       description it creates, so sps/pps views (into caller-owned
       data / codec_private) and these stack pointer/size arrays
       only need to live for this call; the views outlive the call
       anyway (see the parameter-set search above). Failure mode,
       both branches: a nonzero status or a NULL format_desc goes
       to teardown with the result still FC_ERR_UNSUPPORTED, i.e.
       CPU fallback, and format_desc stays NULL so nothing is
       released; a successful create owns its copy of the parameter
       sets from here on. */
    vt_status = api.format_desc_h264(NULL, 2u, param_ptrs, param_sizes, 4,
                                     &format_desc);
    if (vt_status != 0 || format_desc == NULL) {
        goto fc_vtb_decode_done;
    }

    /* Block buffer with its own storage: a NULL memory block makes
       CMBlockBuffer allocate blockLength bytes via the block allocator
       (NULL = default allocator), and CMBlockBufferReplaceDataBytes
       then COPIES au in (it also assures the block memory). So au is
       not referenced by the block buffer and could be freed right
       after the replace; keeping it until teardown below, after the
       asynchronous wait, is the conservative ordering and also safe. */
    vt_status = api.block_buffer_create(NULL, NULL, au_len, NULL, NULL, 0u,
                                        au_len, 0u, &block_buffer);
    if (vt_status != 0 || block_buffer == NULL) {
        goto fc_vtb_decode_done;
    }
    vt_status = api.block_buffer_replace(au, block_buffer, 0u, au_len);
    if (vt_status != 0) {
        goto fc_vtb_decode_done;
    }

    /* One sample (numSamples=1), one timing entry and one size entry:
       entry counts must be 0, 1 or numSamples, so 1/1 is the matched
       form. The explicit one-entry size array avoids the NULL/0-array
       form (which would mean one whole-buffer sample); here it states
       the same thing directly as au_len. CMSampleBufferCreate copies
       both arrays, so these stack values need not outlive the call.
       Timing at zero with valid flags (duration invalid = all-zero
       CMTime). CM_TIME flags: 1 is kCMTimeFlags_Valid. Wave-10
       audit: the memset zeroes every field including both epochs
       and the whole duration CMTime (flags 0 there = invalid, as
       intended); presentation/decode then get value 0, timescale 1,
       flags kCMTimeFlags_Valid. The struct field order is
       presentation, decode, duration (header order). */
    /* Exact-size clear; individual fields are set just below. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&timing, 0, sizeof(timing));
    timing.presentation_ts.value = 0;
    timing.presentation_ts.timescale = 1u;
    timing.presentation_ts.flags = 1u;
    timing.decode_ts.value = 0;
    timing.decode_ts.timescale = 1u;
    timing.decode_ts.flags = 1u;
    sample_size = au_len;
    vt_status = api.sample_buffer_create(
        NULL, block_buffer, (unsigned char)1u, NULL, NULL, format_desc, 1u, 1u,
        &timing, 1u,
        &sample_size, &sample_buffer);
    if (vt_status != 0 || sample_buffer == NULL) {
        goto fc_vtb_decode_done;
    }

    /* NULL output-callback record and NULL image attributes: the
       decoder picks the output pixel format, and delivery goes through
       the per-frame block below instead of a session callback. The
       decoder specification requests hardware acceleration only when
       VTIsHardwareDecodeSupported said yes, and only on a best-effort
       basis: NULL (any piece missing) lets VideoToolbox choose, which
       is the wave-6 behaviour. Released right after create either
       way: on success the session is assumed to have copied/retained
       the specification it needs during the create call (see
       fc_vtb_create_hw_decoder_spec), and on failure this function
       still owns the dictionary, so the unconditional release below
       -- placed after the create call returns and before the status
       check branches to teardown -- covers both paths exactly once.
       decoder_spec is not referenced again after this. */
    if (hw_supported) {
        decoder_spec = fc_vtb_create_hw_decoder_spec(&api);
    }
    vt_status = api.session_create(NULL, format_desc, decoder_spec, NULL,
                                   NULL, &session);
    if (decoder_spec != NULL) {
        api.cf_release(decoder_spec);
    }
    if (vt_status != 0 || session == NULL) {
        goto fc_vtb_decode_done;
    }

    {
        fc_vtb_decode_ctx_t *ctx = &decode_ctx;
        fc_vtb_output_handler_block_t output_handler =
            ^(fc_vtb_os_status_t callback_status, uint32_t callback_flags,
              fc_vtb_pixel_buffer_ref_t callback_image,
              fc_vtb_cm_time_t callback_pts,
              fc_vtb_cm_time_t callback_duration) {
                (void)callback_flags;
                (void)callback_pts;
                (void)callback_duration;
                ctx->status = callback_status;
                if (callback_image != NULL) {
                    /* The image buffer is only borrowed for the call;
                       retain it (before the release-store below) for
                       the conversion after the wait. */
                    (void)cf_retain(callback_image);
                    ctx->image = callback_image;
                }
                __atomic_store_n(&ctx->done, 1, __ATOMIC_RELEASE);
            };

        /* decodeFlags audit (wave 11, see FC_VTB_DECODE_FLAGS_NONE):
           0 does not set kVTDecodeFrame_EnableAsynchronous-
           Decompression (1u << 0), so the submit requests
           synchronous delivery; the wait below runs regardless, so
           a handler implementation that queues delivery anyway is
           still drained before ctx is read. */
        vt_status = api.decode_with_handler(session, sample_buffer,
                                            FC_VTB_DECODE_FLAGS_NONE,
                                            &info_flags, output_handler);
        /* Always wait before reading ctx or tearing down, even when
           the submit call failed: the headers say the handler is not
           called on a submit error, but draining here is harmless and
           covers an implementation that queued it anyway. Waiting
           inside this scope also keeps the block variable alive until
           any queued invocation is done with it. */
        (void)api.session_wait(session);
        if (vt_status != 0) {
            goto fc_vtb_decode_done;
        }
    }
    (void)info_flags;
    if (__atomic_load_n(&decode_ctx.done, __ATOMIC_ACQUIRE) == 0 ||
        decode_ctx.status != 0 || decode_ctx.image == NULL) {
        goto fc_vtb_decode_done;
    }
    image_buffer = decode_ctx.image;

    {
        size_t width_sz = api.pixel_get_width(image_buffer);
        size_t height_sz = api.pixel_get_height(image_buffer);
        uint32_t pixel_format = api.pixel_get_format(image_buffer);

        if (width_sz == 0u || height_sz == 0u ||
            width_sz > (size_t)UINT32_MAX ||
            height_sz > (size_t)UINT32_MAX) {
            goto fc_vtb_decode_done;
        }
        /* Failed lock: no base address to read, and nothing to unlock. */
        if (api.pixel_lock(image_buffer, (uint64_t)FC_VTB_PIXEL_LOCK_READONLY) !=
            0) {
            goto fc_vtb_decode_done;
        }
        if (pixel_format == FC_VTB_PIXFMT_420Y_PLANAR_VIDEO) {
            const uint8_t *y_plane = (const uint8_t *)api.pixel_get_plane(
                image_buffer, 0u);
            const uint8_t *u_plane = (const uint8_t *)api.pixel_get_plane(
                image_buffer, 1u);
            const uint8_t *v_plane = (const uint8_t *)api.pixel_get_plane(
                image_buffer, 2u);
            size_t y_stride = api.pixel_get_plane_stride(image_buffer, 0u);
            size_t u_stride = api.pixel_get_plane_stride(image_buffer, 1u);
            size_t v_stride = api.pixel_get_plane_stride(image_buffer, 2u);

            /* A NULL plane base after a successful lock means the
               plane layout disagrees with this format: leave the
               result unsupported (the unlock below still runs). The
               converters NULL-check again as a second guard. */
            if (y_plane == NULL || u_plane == NULL || v_plane == NULL) {
                /* unsupported: fall through to unlock */
            } else if (fc_vtb_yuv420p_to_rgb24((uint32_t)width_sz,
                                               (uint32_t)height_sz, y_plane,
                                               y_stride, u_plane, u_stride,
                                               v_plane, v_stride,
                                               out) == FC_OK) {
                status = FC_OK;
            }
        } else if (pixel_format == FC_VTB_PIXFMT_420V_BIPLANAR_VIDEO) {
            const uint8_t *y_plane = (const uint8_t *)api.pixel_get_plane(
                image_buffer, 0u);
            const uint8_t *cbcr_plane =
                (const uint8_t *)api.pixel_get_plane(image_buffer, 1u);
            size_t y_stride = api.pixel_get_plane_stride(image_buffer, 0u);
            size_t cbcr_stride =
                api.pixel_get_plane_stride(image_buffer, 1u);

            /* Same NULL-plane rule as the planar branch above.
               cbcr_stride/y_stride are the plane row strides and
               may exceed the packed row widths; the converter
               advances by stride and validates the minimums
               (wave-11 audit in fc_vtb_biplanar420_to_rgb24). */
            if (y_plane == NULL || cbcr_plane == NULL) {
                /* unsupported: fall through to unlock */
            } else if (fc_vtb_biplanar420_to_rgb24((uint32_t)width_sz,
                                                   (uint32_t)height_sz,
                                                   y_plane, y_stride,
                                                   cbcr_plane, cbcr_stride,
                                                   out) == FC_OK) {
                status = FC_OK;
            }
        }
        (void)api.pixel_unlock(image_buffer,
                               (uint64_t)FC_VTB_PIXEL_LOCK_READONLY);
        /* Any other pixel format stays FC_ERR_UNSUPPORTED: fall back.
           Only 'y420' (planar) and '420v' (bi-planar) have branches
           above, compared against the big-endian OSType constants at
           the defines (wave-10 checked, asserts pin them). That
           includes full-range '420f'/'f420' (see defines above)
           and 10-bit formats, which the limited-range BT.601
           converters must not claim. */
    }

fc_vtb_decode_done:
    /* Teardown order (all after the asynchronous wait above):
       retained pixel buffer, invalidate then release the session,
       sample buffer, block buffer, format description, the malloc'd
       au copy (already copied into the block buffer, freed last for
       conservatism), then dlclose. decoder_spec was already released
       immediately after session creation.
       Wave-11 invalidation audit: this label is the single exit
       after fc_vtb_api_load -- every failure goto from format
       description creation through decode submit, the done/status/
       image check, the dimension check, and the pixel lock lands
       here, the success path falls through here, and there is no
       return between VTDecompressionSessionCreate and this label.
       The session is invalidated immediately before its CFRelease,
       exactly once, on every post-create exit; exits before a
       successful create have session == NULL and skip both calls.
       A failed api_load also lands here with all handles NULL (the
       load failure path already dlclosed them), so the unload
       guard below does not double-close. */
    if (image_buffer != NULL) {
        api.cf_release(image_buffer);
    } else if (decode_ctx.image != NULL) {
        api.cf_release(decode_ctx.image);
    }
    if (session != NULL) {
        api.session_invalidate(session);
        api.cf_release(session);
    }
    if (sample_buffer != NULL) {
        api.cf_release(sample_buffer);
    }
    if (block_buffer != NULL) {
        api.cf_release(block_buffer);
    }
    if (format_desc != NULL) {
        api.cf_release(format_desc);
    }
    free(au);
    if (api.vt_handle != NULL || api.cm_handle != NULL ||
        api.cv_handle != NULL || api.cf_handle != NULL) {
        fc_vtb_api_unload(&api);
    }
    if (status != FC_OK && *out != NULL) {
        fc_image_destroy(*out);
        *out = NULL;
    }
    return status;
}

#else /* !(FC_GPU_ENABLED && __APPLE__) */

fc_status_t fc_gpu_videotoolbox_decode_frame(const uint8_t *data, size_t len,
                                             const uint8_t *codec_private,
                                             size_t cp_len, fc_image_t **out)
{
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

#endif /* defined(FC_GPU_ENABLED) && defined(__APPLE__) */
