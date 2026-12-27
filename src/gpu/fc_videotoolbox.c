#include "fc_accel_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* VideoToolbox hardware H.264 decode entry point (see
   fc_accel_internal.h). Scope on Apple is probe-level only: this file
   dlopens the VideoToolbox/CoreMedia/CoreVideo/CoreFoundation
   frameworks and the ObjC runtime, resolves every symbol a real decode
   path needs, and calls VTIsHardwareDecodeSupported for H.264, then
   still returns FC_ERR_UNSUPPORTED. Frame submission is not wired
   because VTDecompressionSessionDecodeFrame takes a block-typed output
   callback, which a .c file compiled without -fblocks cannot form.
   See docs/GPU_VIDEOTOOLBOX.md for the remaining steps. Everywhere
   else (including Linux with FC_GPU_ENABLED) this is an honest stub. */

#if defined(FC_GPU_ENABLED) && defined(__APPLE__)

#include <dlfcn.h>

/* Minimal locally declared Apple types. No SDK headers are included;
   opaque reference types are void* aliases and only the signatures
   needed to resolve (and, for two symbols, call) through dlsym are
   modelled. */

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

/* kCMVideoCodecType_H264 ('h264'). */
#define FC_VTB_CODEC_TYPE_H264 0x68323634u

/* CMTime layout (value, timescale, flags, epoch), modelled for the
   CMSampleBufferCreate signature below. */
typedef struct {
    int64_t value;
    int32_t timescale;
    uint32_t flags;
    int64_t epoch;
} fc_vtb_cm_time_t;

/* CMSampleTimingInfo: three CMTimes. */
typedef struct {
    fc_vtb_cm_time_t duration;
    fc_vtb_cm_time_t presentation_ts;
    fc_vtb_cm_time_t decode_ts;
} fc_vtb_cm_sample_timing_info_t;

typedef void (*fc_vtb_cm_make_data_ready_callback_fn)(
    fc_vtb_sample_buffer_ref_t sample_buffer, void *refcon,
    fc_vtb_os_status_t status);

/* The C callback wrapped by VTDecompressionSessionOutputCallback
   (the struct handed to VTDecompressionSessionCreate). */
typedef void (*fc_vtb_vt_output_callback_fn)(
    void *refcon, void *source_frame_refcon, fc_vtb_os_status_t status,
    uint32_t decode_info_flags, fc_vtb_pixel_buffer_ref_t image_buffer,
    fc_vtb_cm_time_t presentation_ts, fc_vtb_cm_time_t duration);

typedef struct {
    fc_vtb_vt_output_callback_fn callback;
    void *refcon;
} fc_vtb_vt_output_callback_t;

/* VideoToolbox. VTIsHardwareDecodeSupported returns a Boolean, which
   is unsigned char on Apple platforms. */
typedef unsigned char (*fc_vtb_vt_is_hw_decode_supported_fn)(
    fc_vtb_codec_type_t codec_type);
typedef fc_vtb_os_status_t (*fc_vtb_vt_session_create_fn)(
    fc_vtb_cf_allocator_ref_t allocator,
    fc_vtb_cf_dictionary_ref_t image_buffer_attributes,
    fc_vtb_format_desc_ref_t format_description,
    fc_vtb_cf_dictionary_ref_t decoded_image_buffer_attributes,
    const fc_vtb_vt_output_callback_t *output_callback, void *refcon,
    fc_vtb_session_ref_t *session_out);
/* The output callback of DecodeFrame is a block
   (VTDecompressionOutputCallbackBlock); it is modelled as void*
   because a block type cannot be named in a TU compiled without
   -fblocks, and this probe never calls the function. */
typedef fc_vtb_os_status_t (*fc_vtb_vt_session_decode_frame_fn)(
    fc_vtb_session_ref_t session, fc_vtb_sample_buffer_ref_t sample_buffer,
    uint32_t decode_flags, void *output_callback_block, void *refcon);
typedef void (*fc_vtb_vt_session_invalidate_fn)(fc_vtb_session_ref_t session);
typedef void (*fc_vtb_vt_session_wait_fn)(fc_vtb_session_ref_t session);

/* CoreMedia. */
typedef fc_vtb_os_status_t (*fc_vtb_cm_format_desc_h264_fn)(
    fc_vtb_cf_allocator_ref_t allocator, size_t parameter_set_count,
    const uint8_t *const *parameter_set_pointers,
    const size_t *parameter_set_sizes, int nal_unit_header_length,
    fc_vtb_format_desc_ref_t *format_desc_out);
typedef fc_vtb_os_status_t (*fc_vtb_cm_block_buffer_create_fn)(
    fc_vtb_cf_allocator_ref_t allocator, void *memory_block,
    size_t block_length, fc_vtb_cf_allocator_ref_t block_allocator,
    fc_vtb_cf_allocator_ref_t custom_block_source, size_t offset_to_data,
    size_t data_length, uint32_t flags, fc_vtb_block_buffer_ref_t *out);
typedef fc_vtb_os_status_t (*fc_vtb_cm_block_buffer_append_fn)(
    fc_vtb_block_buffer_ref_t block_buffer, const void *const *memory_blocks,
    size_t offset_to_data, size_t data_length, size_t block_count,
    fc_vtb_block_buffer_ref_t *out);
typedef fc_vtb_os_status_t (*fc_vtb_cm_sample_buffer_create_fn)(
    fc_vtb_cf_allocator_ref_t allocator,
    fc_vtb_block_buffer_ref_t data_buffer, unsigned char make_data_ready,
    fc_vtb_cm_make_data_ready_callback_fn make_data_ready_callback,
    void *make_data_ready_refcon,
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

/* CoreFoundation / ObjC runtime. */
typedef void (*fc_vtb_cf_release_fn)(fc_vtb_cf_type_ref_t value);
typedef void *(*fc_vtb_objc_get_class_fn)(const char *class_name);

/* dlsym yields void*; memcpy into the typed pointer avoids the
   pedantic object-to-function-pointer conversion. */
#define FC_VTB_RESOLVE(handle, symbol_name, out_var)                        \
    do {                                                                    \
        void *fc_vtb_raw = dlsym((handle), (symbol_name));                  \
        memcpy(&(out_var), &fc_vtb_raw, sizeof(out_var));                   \
    } while (0)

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

/* Staged for the decode wiring in docs/GPU_VIDEOTOOLBOX.md: planar
   I420 (Y plane, then U/V planes at half resolution, nearest chroma)
   to RGB24 using the BT.601 limited-range formula pattern from
   fc_h264.c. Not called yet: no CVPixelBuffer exists until a decode
   session is submitted, which the block callback currently prevents. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((unused))
#endif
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

/* Probe: dlopen every framework a decode path needs, resolve each
   symbol, call VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)
   and objc_getClass for the dictionary/number classes a session
   attribute dict would need. Returns 1 only when the probe completed
   (all symbols resolved, hardware query made); *hw_supported_out then
   reports the query result. Everything else is resolved for presence
   only and reserved for the decode wiring. */
static int fc_vtb_probe_hardware_decode(int *hw_supported_out)
{
    void *vt_handle = NULL;
    void *cm_handle = NULL;
    void *cv_handle = NULL;
    void *cf_handle = NULL;
    void *objc_handle = NULL;

    fc_vtb_vt_is_hw_decode_supported_fn is_hw_supported = NULL;
    fc_vtb_vt_session_create_fn session_create = NULL;
    fc_vtb_vt_session_decode_frame_fn session_decode_frame = NULL;
    fc_vtb_vt_session_invalidate_fn session_invalidate = NULL;
    fc_vtb_vt_session_wait_fn session_wait = NULL;
    fc_vtb_cm_format_desc_h264_fn format_desc_h264 = NULL;
    fc_vtb_cm_block_buffer_create_fn block_buffer_create = NULL;
    fc_vtb_cm_block_buffer_append_fn block_buffer_append = NULL;
    fc_vtb_cm_sample_buffer_create_fn sample_buffer_create = NULL;
    fc_vtb_cv_pixel_buffer_get_size_fn pixel_get_width = NULL;
    fc_vtb_cv_pixel_buffer_get_size_fn pixel_get_height = NULL;
    fc_vtb_cv_pixel_buffer_get_format_fn pixel_get_format = NULL;
    fc_vtb_cv_pixel_buffer_lock_fn pixel_lock = NULL;
    fc_vtb_cv_pixel_buffer_lock_fn pixel_unlock = NULL;
    fc_vtb_cv_pixel_buffer_get_plane_fn pixel_get_plane = NULL;
    fc_vtb_cv_pixel_buffer_get_plane_stride_fn pixel_get_plane_stride = NULL;
    fc_vtb_cf_release_fn cf_release = NULL;
    fc_vtb_objc_get_class_fn objc_get_class = NULL;

    int probe_ok = 0;

    if (hw_supported_out != NULL) {
        *hw_supported_out = 0;
    }

    vt_handle = dlopen(
        "/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox",
        RTLD_NOW);
    if (vt_handle == NULL) {
        goto fc_vtb_probe_done;
    }
    cm_handle = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia",
                       RTLD_NOW);
    if (cm_handle == NULL) {
        goto fc_vtb_probe_done;
    }
    cv_handle = dlopen("/System/Library/Frameworks/CoreVideo.framework/CoreVideo",
                       RTLD_NOW);
    if (cv_handle == NULL) {
        goto fc_vtb_probe_done;
    }
    cf_handle = dlopen(
        "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
        RTLD_NOW);
    if (cf_handle == NULL) {
        goto fc_vtb_probe_done;
    }
    objc_handle = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
    if (objc_handle == NULL) {
        goto fc_vtb_probe_done;
    }

    FC_VTB_RESOLVE(vt_handle, "VTIsHardwareDecodeSupported", is_hw_supported);
    FC_VTB_RESOLVE(vt_handle, "VTDecompressionSessionCreate", session_create);
    FC_VTB_RESOLVE(vt_handle, "VTDecompressionSessionDecodeFrame",
                   session_decode_frame);
    FC_VTB_RESOLVE(vt_handle, "VTDecompressionSessionInvalidate",
                   session_invalidate);
    FC_VTB_RESOLVE(vt_handle, "VTDecompressionSessionWaitForAsynchronousFrames",
                   session_wait);
    FC_VTB_RESOLVE(cm_handle, "CMFormatDescriptionCreateFromH264ParameterSets",
                   format_desc_h264);
    FC_VTB_RESOLVE(cm_handle, "CMBlockBufferCreateWithMemoryBlock",
                   block_buffer_create);
    FC_VTB_RESOLVE(cm_handle, "CMBlockBufferAppendMemoryBlocks",
                   block_buffer_append);
    FC_VTB_RESOLVE(cm_handle, "CMSampleBufferCreate", sample_buffer_create);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferGetWidth", pixel_get_width);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferGetHeight", pixel_get_height);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferGetPixelFormatType",
                   pixel_get_format);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferLockBaseAddress", pixel_lock);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferUnlockBaseAddress", pixel_unlock);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferGetBaseAddressOfPlane",
                   pixel_get_plane);
    FC_VTB_RESOLVE(cv_handle, "CVPixelBufferGetBytesPerRowOfPlane",
                   pixel_get_plane_stride);
    FC_VTB_RESOLVE(cf_handle, "CFRelease", cf_release);
    FC_VTB_RESOLVE(objc_handle, "objc_getClass", objc_get_class);

    if (is_hw_supported == NULL || session_create == NULL ||
        session_decode_frame == NULL || session_invalidate == NULL ||
        session_wait == NULL || format_desc_h264 == NULL ||
        block_buffer_create == NULL || block_buffer_append == NULL ||
        sample_buffer_create == NULL || pixel_get_width == NULL ||
        pixel_get_height == NULL || pixel_get_format == NULL ||
        pixel_lock == NULL || pixel_unlock == NULL ||
        pixel_get_plane == NULL || pixel_get_plane_stride == NULL ||
        cf_release == NULL || objc_get_class == NULL) {
        goto fc_vtb_probe_done;
    }

    /* Session attribute dictionaries (future wiring) are ObjC objects;
       confirm the runtime and the two classes needed are reachable.
       No message is sent at probe level. */
    if (objc_get_class("NSDictionary") == NULL ||
        objc_get_class("NSNumber") == NULL) {
        goto fc_vtb_probe_done;
    }

    /* The only framework decode symbol called at this stage. The
       result is deliberately not surfaced yet: this entry point still
       reports unsupported (see below), so callers keep falling back
       to the CPU decoder. */
    if (hw_supported_out != NULL) {
        *hw_supported_out = is_hw_supported(FC_VTB_CODEC_TYPE_H264) != 0;
    } else {
        (void)is_hw_supported(FC_VTB_CODEC_TYPE_H264);
    }
    probe_ok = 1;

fc_vtb_probe_done:
    if (objc_handle != NULL) {
        (void)dlclose(objc_handle);
    }
    if (cf_handle != NULL) {
        (void)dlclose(cf_handle);
    }
    if (cv_handle != NULL) {
        (void)dlclose(cv_handle);
    }
    if (cm_handle != NULL) {
        (void)dlclose(cm_handle);
    }
    if (vt_handle != NULL) {
        (void)dlclose(vt_handle);
    }
    return probe_ok;
}

#undef FC_VTB_RESOLVE

fc_status_t fc_gpu_videotoolbox_decode_frame(const uint8_t *data, size_t len,
                                             const uint8_t *codec_private,
                                             size_t cp_len, fc_image_t **out)
{
    int hw_supported = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    (void)len;
    (void)codec_private;
    (void)cp_len;

    /* Probe-level scope: run the framework/symbol/hardware probe,
       then report unsupported regardless of its outcome. Wiring real
       decode needs the block callback (see file header and
       docs/GPU_VIDEOTOOLBOX.md); until then callers fall back to the
       CPU H.264 decoder. */
    (void)fc_vtb_probe_hardware_decode(&hw_supported);
    (void)hw_supported;
    return FC_ERR_UNSUPPORTED;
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
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    (void)len;
    (void)codec_private;
    (void)cp_len;
    return FC_ERR_UNSUPPORTED;
}

#endif /* defined(FC_GPU_ENABLED) && defined(__APPLE__) */
