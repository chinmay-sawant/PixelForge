#include "fc_accel_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(FC_GPU_ENABLED) && defined(__ANDROID__)

/*
 * MediaCodec single-frame H.264/HEVC decode, Android only.
 *
 * No NDK headers are included. libmediandk.so is opened with dlopen
 * and every AMediaCodec and AMediaFormat entry point used here is
 * resolved at runtime. If the library or any required symbol is
 * missing the function returns FC_ERR_UNSUPPORTED and the caller uses
 * its CPU path. The AMediaCodec_getOutputImage/AImage symbols are
 * optional (API 28+): when they do not resolve, output is read
 * through the byte buffer path instead. Wave 7 audit note:
 * AMediaCodec_getOutputImage is not declared in the master
 * NdkMediaCodec.h (it is a Java MediaCodec method), so that probe is
 * expected to fail on a stock libmediandk.so and the byte buffer path
 * is the operative one; see the AImage comment below. This code has
 * not been compiled or run on Android yet. It is written to be
 * checked in an Android NDK CI job first.
 */

#include <dlfcn.h>

#include "framecore/fc_alloc.h"

typedef struct fc_mc_codec fc_mc_codec_t;
typedef struct fc_mc_format fc_mc_format_t;
typedef struct fc_mc_image fc_mc_image_t;
typedef int32_t fc_mc_status_t;

/* Mirror of AMediaCodecBufferInfo in NdkMediaCodec.h:
   { int32_t offset; int32_t size; int64_t presentationTimeUs;
     uint32_t flags; }. Wave 6 used (long, size_t), which is a
   different layout on LP64 Android and would merge offset+size into
   one 64-bit read of `offset`. Only offset is read below; size,
   presentation_time_us and flags are never read. They are kept, in
   the NDK order and types, purely so the struct handed to
   AMediaCodec_dequeueOutputBuffer has the exact ABI layout (native
   padding included). cppcheck unusedStructMember warnings for the
   three unread fields are expected and intentional. */
typedef struct {
    int32_t offset;
    int32_t size;
    int64_t presentation_time_us;
    uint32_t flags;
} fc_mc_buffer_info_t;

typedef fc_mc_codec_t *(*fc_mc_create_fn)(const char *mime_type);
typedef fc_mc_status_t (*fc_mc_configure_fn)(fc_mc_codec_t *codec,
                                              const fc_mc_format_t *format,
                                              void *surface, void *crypto,
                                              uint32_t flags);
typedef fc_mc_status_t (*fc_mc_codec_status_fn)(fc_mc_codec_t *codec);
typedef void (*fc_mc_delete_fn)(fc_mc_codec_t *codec);
typedef long (*fc_mc_dequeue_input_fn)(fc_mc_codec_t *codec,
                                       int64_t timeout_us);
typedef uint8_t *(*fc_mc_get_buffer_fn)(fc_mc_codec_t *codec, size_t index,
                                        size_t *out_size);
typedef fc_mc_status_t (*fc_mc_queue_input_fn)(fc_mc_codec_t *codec,
                                               size_t index, long offset,
                                               size_t size,
                                               uint64_t timestamp_us,
                                               uint32_t flags);
typedef long (*fc_mc_dequeue_output_fn)(fc_mc_codec_t *codec,
                                        fc_mc_buffer_info_t *info,
                                        int64_t timeout_us);
typedef fc_mc_status_t (*fc_mc_release_fn)(fc_mc_codec_t *codec,
                                           size_t index, int render);
typedef fc_mc_format_t *(*fc_mc_get_output_format_fn)(fc_mc_codec_t *codec);
typedef fc_mc_format_t *(*fc_mc_format_new_fn)(void);
typedef void (*fc_mc_format_delete_fn)(fc_mc_format_t *format);
/* NdkMediaFormat.h declares all three setters as returning void.
   Wave 6 typed them as returning a status and tested the result,
   which read a register the callee never sets. There is no failure
   value to check; a failed configure() below is the authority. */
typedef void (*fc_mc_format_set_string_fn)(fc_mc_format_t *format,
                                           const char *key,
                                           const char *value);
typedef void (*fc_mc_format_set_int32_fn)(fc_mc_format_t *format,
                                          const char *key, int32_t value);
typedef void (*fc_mc_format_set_buffer_fn)(fc_mc_format_t *format,
                                           const char *key,
                                           const void *data, size_t size);
/* The NDK returns bool here. Reading it through int works on the
   Android ABIs because the result comes back in the low bits of the
   same return register. */
typedef int (*fc_mc_format_get_int32_fn)(const fc_mc_format_t *format,
                                         const char *key, int32_t *out);
/* Optional output-image path. All of these are resolved best-effort
   in fc_mc_load(); if any required symbol is missing the AImage path
   stays disabled and the byte buffer path is used.
   getNumberOfPlanes is optional on its own: when it is missing the
   three plane reads are the check.
   Wave 7 audit: the master NdkMediaCodec.h declares no
   AMediaCodec_getOutputImage (getOutputImage is a Java MediaCodec
   method), so that name is expected never to resolve on a stock
   libmediandk.so and this path stays disabled there. NDK AImage
   output needs an AImageReader surface as the decoder output, which
   is a larger restructure and is not done here. The typedef is kept
   as a harmless probe only.
   Wave 6 invented a combined AImage_getPlane call; no such symbol
   exists. NdkImage.h provides three separate calls, typed below:
   AImage_getPlaneData(image, idx, uint8_t **data, int *dataLength),
   AImage_getPlaneRowStride(image, idx, int32_t *rowStride) and
   AImage_getPlanePixelStride(image, idx, int32_t *pixelStride). The
   row/pixel stride calls share one signature shape. */
typedef fc_mc_status_t (*fc_mc_get_output_image_fn)(fc_mc_codec_t *codec,
                                                    size_t index,
                                                    fc_mc_image_t **image);
/* AImage_getFormat(const AImage *, int32_t *) in NdkImage.h. The
   wave-7 brief suggested an AHardwareBuffer_Format (uint64_t) out
   type; that conflates this call with AHardwareBuffer_Desc, whose
   format field is uint32_t and whose usage field is the uint64_t.
   Neither applies here, so the int32_t out type below (already in
   wave 6) is correct and unchanged. */
typedef fc_mc_status_t (*fc_mc_aimage_get_format_fn)(const fc_mc_image_t *image,
                                                     int32_t *out_format);
typedef fc_mc_status_t (*fc_mc_aimage_get_num_planes_fn)(
    const fc_mc_image_t *image, int32_t *out_count);
typedef fc_mc_status_t (*fc_mc_aimage_get_plane_data_fn)(
    const fc_mc_image_t *image, int plane_index, uint8_t **out_data,
    int *out_length);
typedef fc_mc_status_t (*fc_mc_aimage_get_plane_stride_fn)(
    const fc_mc_image_t *image, int plane_index, int32_t *out_stride);
typedef void (*fc_mc_aimage_delete_fn)(fc_mc_image_t *image);

/* Format value expected from AImage_getFormat. Provenance, checked
   for wave 7 against AOSP masters (still no NDK header on this
   host): AIMAGE_FORMAT_YUV_420_888 = 0x23 in NdkImage.h, and the
   same numeric value under the names
   AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420 = 0x23 in the current
   android/hardware_buffer.h and HAL_PIXEL_FORMAT_YCBCR_420_888 = 35
   (wave 6 called it YCBCR_420_P; the number is what matters).
   35 alone does NOT mean planar: these headers describe 0x23 as the
   flexible YUV 420 format, which may be planar or semiplanar. The
   NdkImage.h text guarantees the Y pixel stride is 1, but the U/V
   planes may share one interleaved buffer with pixel stride 2.
   Acceptance here therefore also requires three planes, every pixel
   stride == 1, row strides covering the picture, and plane data
   lengths covering the rows read. Semiplanar images are rejected
   and fall through to the byte buffer path / CPU fallback. */
#define FC_MC_FORMAT_YUV_420_888 35

typedef struct {
    void *handle;
    fc_mc_create_fn create_decoder;
    fc_mc_configure_fn configure;
    fc_mc_codec_status_fn start;
    fc_mc_codec_status_fn stop;
    fc_mc_delete_fn delete_codec;
    fc_mc_dequeue_input_fn dequeue_input;
    fc_mc_get_buffer_fn get_input_buffer;
    fc_mc_queue_input_fn queue_input;
    fc_mc_dequeue_output_fn dequeue_output;
    fc_mc_get_buffer_fn get_output_buffer;
    fc_mc_release_fn release_output;
    fc_mc_get_output_format_fn get_output_format;
    fc_mc_format_new_fn format_new;
    fc_mc_format_delete_fn format_delete;
    fc_mc_format_set_string_fn format_set_string;
    fc_mc_format_set_int32_fn format_set_int32;
    fc_mc_format_set_buffer_fn format_set_buffer;
    fc_mc_format_get_int32_fn format_get_int32;
    fc_mc_get_output_image_fn get_output_image;
    fc_mc_aimage_get_format_fn aimage_get_format;
    fc_mc_aimage_get_num_planes_fn aimage_get_num_planes;
    fc_mc_aimage_get_plane_data_fn aimage_get_plane_data;
    fc_mc_aimage_get_plane_stride_fn aimage_get_plane_row_stride;
    fc_mc_aimage_get_plane_stride_fn aimage_get_plane_pixel_stride;
    fc_mc_aimage_delete_fn aimage_delete;
} fc_mc_api_t;

static int fc_mc_resolve(void *handle, const char *name, void *out)
{
    void *symbol = dlsym(handle, name);

    if (symbol == NULL) {
        return 0;
    }
    /* memcpy avoids a pedantic object to function pointer cast. */
    (void)memcpy(out, &symbol, sizeof(symbol));
    return 1;
}

static int fc_mc_load(fc_mc_api_t *api)
{
    void *handle = dlopen("libmediandk.so", RTLD_NOW | RTLD_LOCAL);

    if (handle == NULL) {
        return 0;
    }
    memset(api, 0, sizeof(*api));
    api->handle = handle;
    if (!fc_mc_resolve(handle, "AMediaCodec_createDecoderByType",
                       &api->create_decoder) ||
        !fc_mc_resolve(handle, "AMediaCodec_configure", &api->configure) ||
        !fc_mc_resolve(handle, "AMediaCodec_start", &api->start) ||
        !fc_mc_resolve(handle, "AMediaCodec_stop", &api->stop) ||
        !fc_mc_resolve(handle, "AMediaCodec_delete", &api->delete_codec) ||
        !fc_mc_resolve(handle, "AMediaCodec_dequeueInputBuffer",
                       &api->dequeue_input) ||
        !fc_mc_resolve(handle, "AMediaCodec_getInputBuffer",
                       &api->get_input_buffer) ||
        !fc_mc_resolve(handle, "AMediaCodec_queueInputBuffer",
                       &api->queue_input) ||
        !fc_mc_resolve(handle, "AMediaCodec_dequeueOutputBuffer",
                       &api->dequeue_output) ||
        !fc_mc_resolve(handle, "AMediaCodec_getOutputBuffer",
                       &api->get_output_buffer) ||
        !fc_mc_resolve(handle, "AMediaCodec_releaseOutputBuffer",
                       &api->release_output) ||
        !fc_mc_resolve(handle, "AMediaCodec_getOutputFormat",
                       &api->get_output_format) ||
        !fc_mc_resolve(handle, "AMediaFormat_new", &api->format_new) ||
        !fc_mc_resolve(handle, "AMediaFormat_delete", &api->format_delete) ||
        !fc_mc_resolve(handle, "AMediaFormat_setString",
                       &api->format_set_string) ||
        !fc_mc_resolve(handle, "AMediaFormat_setInt32",
                       &api->format_set_int32) ||
        !fc_mc_resolve(handle, "AMediaFormat_setBuffer",
                       &api->format_set_buffer) ||
        !fc_mc_resolve(handle, "AMediaFormat_getInt32",
                       &api->format_get_int32)) {
        (void)dlclose(handle);
        memset(api, 0, sizeof(*api));
        return 0;
    }
    /* Optional AImage path. Failure here only disables the path; the
       byte buffer calls above are the required set. The three real
       NdkImage.h plane calls are required (wave 7). */
    if (fc_mc_resolve(handle, "AMediaCodec_getOutputImage",
                      &api->get_output_image) &&
        fc_mc_resolve(handle, "AImage_getFormat", &api->aimage_get_format) &&
        fc_mc_resolve(handle, "AImage_getPlaneData",
                      &api->aimage_get_plane_data) &&
        fc_mc_resolve(handle, "AImage_getPlaneRowStride",
                      &api->aimage_get_plane_row_stride) &&
        fc_mc_resolve(handle, "AImage_getPlanePixelStride",
                      &api->aimage_get_plane_pixel_stride) &&
        fc_mc_resolve(handle, "AImage_delete", &api->aimage_delete)) {
        (void)fc_mc_resolve(handle, "AImage_getNumberOfPlanes",
                            &api->aimage_get_num_planes);
    } else {
        api->get_output_image = NULL;
        api->aimage_get_format = NULL;
        api->aimage_get_plane_data = NULL;
        api->aimage_get_plane_row_stride = NULL;
        api->aimage_get_plane_pixel_stride = NULL;
        api->aimage_delete = NULL;
        api->aimage_get_num_planes = NULL;
    }
    return 1;
}

/* VUI colour description captured from the SPS, -1 = unspecified.
   Only matrix_coeffs and full_range drive the conversion below
   (1 -> BT.709, 0 -> BT.601, anything else -> BT.601; full_range 1 ->
   full range, anything else -> limited). Primaries and transfer are
   captured but never read by the converter; they are retained for
   device-side debugging and any future primaries/transfer handling,
   so unusedStructMember tidy warnings for them are intentional. */
typedef struct {
    int primaries;
    int transfer;
    int matrix_coeffs;
    int full_range;
} fc_mc_colour_t;

static void fc_mc_colour_init(fc_mc_colour_t *colour)
{
    colour->primaries = -1;
    colour->transfer = -1;
    colour->matrix_coeffs = -1;
    colour->full_range = -1;
}

/* ------------------------------------------------------------------ */
/* SPS dimension extractor. Local copy of the smallest reader that    */
/* reaches the picture size fields. The H.264 reader stops after the  */
/* crop fields for dimensions, then makes a best-effort pass over the */
/* VUI fields up to the colour description. Interlaced H.264 pictures */
/* are rejected.                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bitpos;
} fc_mc_br_t;

static int fc_mc_rd(fc_mc_br_t *br, int n, uint32_t *out)
{
    uint32_t value = 0u;
    int i;

    if (n < 0 || n > 32) {
        return 0;
    }
    *out = 0u;
    if (br->bitpos > br->len * 8u || (size_t)n > br->len * 8u - br->bitpos) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        size_t byte_index = br->bitpos >> 3;
        unsigned bit_index = 7u - (unsigned)(br->bitpos & 7u);
        value = (value << 1) |
                (uint32_t)((br->data[byte_index] >> bit_index) & 1u);
        br->bitpos++;
    }
    *out = value;
    return 1;
}

static int fc_mc_rd_ue(fc_mc_br_t *br, uint32_t *out)
{
    uint32_t leading = 0u;
    uint32_t bit = 0u;
    uint32_t suffix = 0u;

    *out = 0u;
    for (;;) {
        if (!fc_mc_rd(br, 1, &bit)) {
            return 0;
        }
        if (bit != 0u) {
            break;
        }
        leading++;
        if (leading > 24u) {
            return 0;
        }
    }
    if (leading == 0u) {
        return 1;
    }
    if (!fc_mc_rd(br, (int)leading, &suffix)) {
        return 0;
    }
    *out = ((1u << leading) - 1u) + suffix;
    return 1;
}

static int fc_mc_rd_se(fc_mc_br_t *br, int32_t *out)
{
    uint32_t code = 0u;

    *out = 0;
    if (!fc_mc_rd_ue(br, &code)) {
        return 0;
    }
    if ((code & 1u) != 0u) {
        *out = (int32_t)((code + 1u) >> 1);
    } else {
        *out = -(int32_t)(code >> 1);
    }
    return 1;
}

static int fc_mc_skip_bits(fc_mc_br_t *br, int count)
{
    uint32_t discarded = 0u;

    while (count > 0) {
        int chunk = count > 32 ? 32 : count;

        if (!fc_mc_rd(br, chunk, &discarded)) {
            return 0;
        }
        count -= chunk;
    }
    return 1;
}

/* Copies a NAL unit past its header bytes (`skip` bytes) with
   emulation-prevention bytes removed. Returns NULL on allocation
   failure; the caller frees with fc_mem_free. */
static uint8_t *fc_mc_strip_rbsp(const uint8_t *nal, size_t len, size_t skip,
                                 size_t *out_len)
{
    uint8_t *rbsp = NULL;
    size_t src_len;
    size_t written = 0u;
    size_t i;
    int zeros = 0;

    *out_len = 0u;
    if (nal == NULL || skip > len) {
        return NULL;
    }
    src_len = len - skip;
    if (src_len == 0u) {
        return NULL;
    }
    rbsp = (uint8_t *)fc_mem_alloc(NULL, src_len);
    if (rbsp == NULL) {
        return NULL;
    }
    for (i = 0u; i < src_len; i++) {
        uint8_t byte = nal[skip + i];

        if (zeros >= 2 && byte == 3u) {
            zeros = 0;
            continue;
        }
        rbsp[written++] = byte;
        zeros = byte == 0u ? zeros + 1 : 0;
    }
    *out_len = written;
    return rbsp;
}

static int fc_mc_skip_scaling_list(fc_mc_br_t *br, int present, int size)
{
    int last = 8;
    int next = 8;
    int i;

    if (!present) {
        return 1;
    }
    for (i = 0; i < size; i++) {
        if (next != 0) {
            int32_t delta = 0;
            if (!fc_mc_rd_se(br, &delta)) {
                return 0;
            }
            next = (last + (int)delta) & 0xff;
        }
        if (i == 0 && next == 0) {
            break;
        }
        last = next != 0 ? next : last;
    }
    return 1;
}

static int fc_mc_sps_dims(const uint8_t *nal, size_t len, uint32_t *width_out,
                          uint32_t *height_out, fc_mc_colour_t *colour)
{
    static const uint8_t high_profiles[] = {
        100u, 110u, 122u, 244u, 44u, 83u, 86u,
        118u, 128u, 138u, 139u, 134u, 135u, 144u,
    };
    uint8_t *rbsp = NULL;
    fc_mc_br_t br;
    size_t skip = 0u;
    size_t out_len = 0u;
    size_t i;
    int ok = 0;
    uint32_t value = 0u;
    uint32_t profile = 0u;
    uint32_t chroma = 1u;
    uint32_t separate = 0u;
    uint32_t depth_luma = 0u;
    uint32_t depth_chroma = 0u;
    uint32_t poc_type = 0u;
    uint32_t pic_width_mbs = 0u;
    uint32_t pic_height_map = 0u;
    uint32_t frame_mbs_only = 0u;
    uint32_t crop_left = 0u;
    uint32_t crop_right = 0u;
    uint32_t crop_top = 0u;
    uint32_t crop_bottom = 0u;
    uint32_t coded_w = 0u;
    uint32_t coded_h = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;

    *width_out = 0u;
    *height_out = 0u;
    /* Mirror the HEVC reader: unspecified until a VUI field is
       actually captured, even if this reader is called directly. */
    if (colour != NULL) {
        fc_mc_colour_init(colour);
    }
    if (nal == NULL || len == 0u || len > ((size_t)-1) / 8u) {
        return 0;
    }
    if (len >= 2u && (nal[0] & 0x80u) == 0u && (nal[0] & 31u) == 7u) {
        skip = 1u;
    }
    rbsp = fc_mc_strip_rbsp(nal, len, skip, &out_len);
    if (rbsp == NULL) {
        return 0;
    }
    br.data = rbsp;
    br.len = out_len;
    br.bitpos = 0u;

    if (!fc_mc_rd(&br, 8, &profile) || !fc_mc_rd(&br, 8, &value) ||
        !fc_mc_rd(&br, 8, &value) || !fc_mc_rd_ue(&br, &value)) {
        goto done;
    }
    for (i = 0u; i < sizeof(high_profiles); i++) {
        uint8_t high = high_profiles[i];
        if (profile == (uint32_t)high) {
            uint32_t scaling_present = 0u;
            int list_count;
            int list_index;

            if (!fc_mc_rd_ue(&br, &chroma) || chroma > 3u) {
                goto done;
            }
            if (chroma == 3u && !fc_mc_rd(&br, 1, &separate)) {
                goto done;
            }
            if (!fc_mc_rd_ue(&br, &depth_luma) ||
                !fc_mc_rd_ue(&br, &depth_chroma) ||
                !fc_mc_rd(&br, 1, &value) ||
                !fc_mc_rd(&br, 1, &scaling_present)) {
                goto done;
            }
            if (scaling_present != 0u) {
                list_count = chroma == 3u ? 12 : 8;
                for (list_index = 0; list_index < list_count; list_index++) {
                    uint32_t list_present = 0u;
                    int list_size = list_index < 6 ? 16 : 64;
                    if (!fc_mc_rd(&br, 1, &list_present) ||
                        !fc_mc_skip_scaling_list(&br, (int)list_present,
                                                  list_size)) {
                        goto done;
                    }
                }
            }
            break;
        }
    }
    if (chroma != 1u || separate != 0u || depth_luma != 0u ||
        depth_chroma != 0u) {
        goto done;
    }
    if (!fc_mc_rd_ue(&br, &value) || !fc_mc_rd_ue(&br, &poc_type) ||
        poc_type > 2u) {
        goto done;
    }
    if (poc_type == 0u) {
        if (!fc_mc_rd_ue(&br, &value)) {
            goto done;
        }
    } else if (poc_type == 1u) {
        uint32_t cycle_len = 0u;
        uint32_t cycle_index;
        int32_t signed_value = 0;

        if (!fc_mc_rd(&br, 1, &value) || !fc_mc_rd_se(&br, &signed_value) ||
            !fc_mc_rd_se(&br, &signed_value) ||
            !fc_mc_rd_ue(&br, &cycle_len)) {
            goto done;
        }
        for (cycle_index = 0u; cycle_index < cycle_len; cycle_index++) {
            if (!fc_mc_rd_se(&br, &signed_value)) {
                goto done;
            }
        }
    }
    if (!fc_mc_rd_ue(&br, &value) || !fc_mc_rd(&br, 1, &value) ||
        !fc_mc_rd_ue(&br, &pic_width_mbs) || pic_width_mbs >= 16384u ||
        !fc_mc_rd_ue(&br, &pic_height_map) || pic_height_map >= 16384u ||
        !fc_mc_rd(&br, 1, &frame_mbs_only)) {
        goto done;
    }
    if (frame_mbs_only == 0u) {
        goto done;
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done;
    }
    coded_w = (pic_width_mbs + 1u) * 16u;
    coded_h = (pic_height_map + 1u) * 16u;
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done;
    }
    if (value != 0u) {
        if (!fc_mc_rd_ue(&br, &crop_left) || !fc_mc_rd_ue(&br, &crop_right) ||
            !fc_mc_rd_ue(&br, &crop_top) || !fc_mc_rd_ue(&br, &crop_bottom)) {
            goto done;
        }
    }
    width = coded_w - (crop_left * 2u + crop_right * 2u);
    height = coded_h - (crop_top * 2u + crop_bottom * 2u);
    if ((crop_left * 2u + crop_right * 2u) >= coded_w ||
        (crop_top * 2u + crop_bottom * 2u) >= coded_h || width == 0u ||
        height == 0u ||
        fc_image_validate_dimensions(width, height) != FC_OK) {
        goto done;
    }
    *width_out = width;
    *height_out = height;
    ok = 1;

    /* Best-effort VUI colour description. Dimensions are already
       settled, so any failure here keeps them and leaves whichever
       colour fields were captured (defaults are unspecified). */
    if (colour != NULL) {
        uint32_t flag = 0u;
        uint32_t idc = 0u;

        if (!fc_mc_rd(&br, 1, &flag) || flag == 0u) {
            goto done; /* no VUI parameters present */
        }
        if (!fc_mc_rd(&br, 1, &flag)) {
            goto done; /* aspect_ratio_info_present_flag */
        }
        if (flag != 0u) {
            if (!fc_mc_rd(&br, 8, &idc)) {
                goto done;
            }
            if (idc == 255u) {
                int field;

                for (field = 0; field < 2; field++) {
                    if (!fc_mc_rd(&br, 16, &value)) {
                        goto done; /* sar_width, sar_height */
                    }
                }
            }
        }
        if (!fc_mc_rd(&br, 1, &flag)) {
            goto done; /* overscan_info_present_flag */
        }
        if (flag != 0u && !fc_mc_rd(&br, 1, &value)) {
            goto done;
        }
        if (!fc_mc_rd(&br, 1, &flag)) {
            goto done; /* video_signal_type_present_flag */
        }
        if (flag != 0u) {
            if (!fc_mc_rd(&br, 3, &value) || !fc_mc_rd(&br, 1, &value)) {
                goto done; /* video_format, video_full_range_flag */
            }
            colour->full_range = (int)value;
            if (!fc_mc_rd(&br, 1, &flag)) {
                goto done; /* colour_description_present_flag */
            }
            if (flag != 0u) {
                if (!fc_mc_rd(&br, 8, &value)) {
                    goto done;
                }
                colour->primaries = (int)value;
                if (!fc_mc_rd(&br, 8, &value)) {
                    goto done;
                }
                colour->transfer = (int)value;
                if (!fc_mc_rd(&br, 8, &value)) {
                    goto done;
                }
                colour->matrix_coeffs = (int)value;
            }
        }
    }

done:
    fc_mem_free(NULL, rbsp);
    return ok;
}

/* ------------------------------------------------------------------ */
/* HEVC SPS dimension extractor. Walks the SPS up to the conformance  */
/* window for the picture size, then continues best-effort through    */
/* the fields between the crop and the VUI so the colour description  */
/* can be captured the same way as for H.264. A failure in that       */
/* second pass (for example an explicit scaling list, whose data      */
/* this compact reader does not skip) keeps the dimensions already    */
/* read and leaves the colour unspecified. Only 4:2:0 8-bit streams   */
/* are accepted, matching the planar output copy.                     */
/* ------------------------------------------------------------------ */

static int fc_mc_hevc_ptl_profile(fc_mc_br_t *br)
{
    /* profile_space(2) + tier(1) + profile_idc(5) + compatibility(32),
       then the 48 constraint/reserved bits. */
    if (!fc_mc_skip_bits(br, 2 + 1 + 5 + 32)) {
        return 0;
    }
    return fc_mc_skip_bits(br, 48);
}

static int fc_mc_hevc_ptl(fc_mc_br_t *br, uint32_t max_sub_layers_minus1)
{
    uint32_t sub_profile_present[7] = {0};
    uint32_t sub_level_present[7] = {0};
    uint32_t i;

    if (max_sub_layers_minus1 > 7u) {
        return 0;
    }
    if (!fc_mc_hevc_ptl_profile(br) || !fc_mc_skip_bits(br, 8)) {
        return 0; /* general profile block plus general_level_idc */
    }
    for (i = 0u; i < max_sub_layers_minus1; i++) {
        if (!fc_mc_rd(br, 1, &sub_profile_present[i]) ||
            !fc_mc_rd(br, 1, &sub_level_present[i])) {
            return 0;
        }
    }
    if (max_sub_layers_minus1 > 0u) {
        for (i = max_sub_layers_minus1; i < 8u; i++) {
            if (!fc_mc_skip_bits(br, 2)) {
                return 0; /* reserved_zero_2bits */
            }
        }
    }
    for (i = 0u; i < max_sub_layers_minus1; i++) {
        if (sub_profile_present[i] != 0u && !fc_mc_hevc_ptl_profile(br)) {
            return 0;
        }
        if (sub_level_present[i] != 0u && !fc_mc_skip_bits(br, 8)) {
            return 0; /* sub_layer_level_idc */
        }
    }
    return 1;
}

static int fc_mc_hevc_sps_dims(const uint8_t *nal, size_t len, uint32_t *width_out,
                               uint32_t *height_out, fc_mc_colour_t *colour)
{
    uint8_t *rbsp = NULL;
    fc_mc_br_t br;
    size_t skip = 0u;
    size_t out_len = 0u;
    int ok = 0;
    uint32_t value = 0u;
    uint32_t max_sub_layers_minus1 = 0u;
    uint32_t chroma_format_idc = 1u;
    uint32_t separate_colour_plane = 0u;
    uint32_t pic_width = 0u;
    uint32_t pic_height = 0u;
    uint32_t crop_left = 0u;
    uint32_t crop_right = 0u;
    uint32_t crop_top = 0u;
    uint32_t crop_bottom = 0u;
    uint32_t depth_luma = 0u;
    uint32_t depth_chroma = 0u;
    uint32_t log2_max_pic_order_cnt_lsb = 0u;
    uint32_t num_short_term_ref_pic_sets = 0u;
    uint32_t num_delta_pocs[64] = {0};
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t i;

    *width_out = 0u;
    *height_out = 0u;
    if (colour != NULL) {
        fc_mc_colour_init(colour);
    }
    if (nal == NULL || len == 0u || len > ((size_t)-1) / 8u) {
        return 0;
    }
    if (len >= 2u && (nal[0] & 0x80u) == 0u &&
        (((uint32_t)nal[0] >> 1) & 0x3fu) == 33u) {
        skip = 2u;
    }
    rbsp = fc_mc_strip_rbsp(nal, len, skip, &out_len);
    if (rbsp == NULL) {
        return 0;
    }
    br.data = rbsp;
    br.len = out_len;
    br.bitpos = 0u;

    if (!fc_mc_skip_bits(&br, 4) || !fc_mc_rd(&br, 3, &max_sub_layers_minus1) ||
        !fc_mc_skip_bits(&br, 1) ||
        !fc_mc_hevc_ptl(&br, max_sub_layers_minus1) ||
        !fc_mc_rd_ue(&br, &value) ||
        !fc_mc_rd_ue(&br, &chroma_format_idc) || chroma_format_idc > 3u) {
        goto done;
    }
    if (chroma_format_idc == 3u && !fc_mc_rd(&br, 1, &separate_colour_plane)) {
        goto done;
    }
    if (!fc_mc_rd_ue(&br, &pic_width) || !fc_mc_rd_ue(&br, &pic_height) ||
        pic_width == 0u || pic_height == 0u ||
        pic_width > FC_IMAGE_MAX_DIMENSION ||
        pic_height > FC_IMAGE_MAX_DIMENSION) {
        goto done;
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* conformance_window_flag */
    }
    if (value != 0u &&
        (!fc_mc_rd_ue(&br, &crop_left) || !fc_mc_rd_ue(&br, &crop_right) ||
         !fc_mc_rd_ue(&br, &crop_top) || !fc_mc_rd_ue(&br, &crop_bottom))) {
        goto done;
    }
    if (!fc_mc_rd_ue(&br, &depth_luma) || !fc_mc_rd_ue(&br, &depth_chroma) ||
        !fc_mc_rd_ue(&br, &value)) {
        goto done;
    }
    log2_max_pic_order_cnt_lsb = value + 4u;
    if (chroma_format_idc != 1u || separate_colour_plane != 0u ||
        depth_luma != 0u || depth_chroma != 0u ||
        log2_max_pic_order_cnt_lsb > 16u) {
        goto done;
    }
    {
        /* 4:2:0 conformance units are 2 by 2. */
        uint64_t crop_x = 2u * ((uint64_t)crop_left + (uint64_t)crop_right);
        uint64_t crop_y = 2u * ((uint64_t)crop_top + (uint64_t)crop_bottom);

        if (crop_x >= (uint64_t)pic_width || crop_y >= (uint64_t)pic_height) {
            goto done;
        }
        width = pic_width - (uint32_t)crop_x;
        height = pic_height - (uint32_t)crop_y;
    }
    if (width == 0u || height == 0u ||
        fc_image_validate_dimensions(width, height) != FC_OK) {
        goto done;
    }
    *width_out = width;
    *height_out = height;
    ok = 1;

    /* Best-effort walk to the VUI colour description. Dimensions are
       settled; any failure below keeps them (goto done with ok set). */
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* sps_sub_layer_ordering_info_present_flag */
    }
    {
        uint32_t first = value != 0u ? 0u : max_sub_layers_minus1;
        uint32_t layer;

        for (layer = first; layer <= max_sub_layers_minus1; layer++) {
            int field;

            for (field = 0; field < 3; field++) {
                if (!fc_mc_rd_ue(&br, &value)) {
                    goto done;
                }
            }
        }
    }
    for (i = 0u; i < 6u; i++) {
        if (!fc_mc_rd_ue(&br, &value)) {
            goto done; /* coding/transform block size and depth fields */
        }
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* scaling_list_enabled_flag */
    }
    if (value != 0u) {
        if (!fc_mc_rd(&br, 1, &value)) {
            goto done; /* sps_scaling_list_data_present_flag */
        }
        if (value != 0u) {
            goto done; /* explicit scaling lists are not skipped here */
        }
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* amp_enabled_flag */
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* sample_adaptive_offset_enabled_flag */
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* pcm_enabled_flag */
    }
    if (value != 0u) {
        if (!fc_mc_skip_bits(&br, 4 + 4) || !fc_mc_rd_ue(&br, &value) ||
            !fc_mc_rd_ue(&br, &value) || !fc_mc_rd(&br, 1, &value)) {
            goto done;
        }
    }
    if (!fc_mc_rd_ue(&br, &num_short_term_ref_pic_sets) ||
        num_short_term_ref_pic_sets > 64u) {
        goto done;
    }
    for (i = 0u; i < num_short_term_ref_pic_sets; i++) {
        uint32_t prediction = 0u;

        if (i != 0u && !fc_mc_rd(&br, 1, &prediction)) {
            goto done; /* inter_ref_pic_set_prediction_flag */
        }
        if (prediction == 0u) {
            uint32_t num_negative = 0u;
            uint32_t num_positive = 0u;
            uint32_t j;

            if (!fc_mc_rd_ue(&br, &num_negative) ||
                !fc_mc_rd_ue(&br, &num_positive) || num_negative > 64u ||
                num_positive > 64u) {
                goto done;
            }
            for (j = 0u; j < num_negative; j++) {
                if (!fc_mc_rd_ue(&br, &value) || !fc_mc_rd(&br, 1, &value)) {
                    goto done;
                }
            }
            for (j = 0u; j < num_positive; j++) {
                if (!fc_mc_rd_ue(&br, &value) || !fc_mc_rd(&br, 1, &value)) {
                    goto done;
                }
            }
            num_delta_pocs[i] = num_negative + num_positive;
        } else {
            uint32_t ref_count = num_delta_pocs[i - 1u];
            uint32_t count = 0u;
            uint32_t j;

            if (!fc_mc_rd(&br, 1, &value) || !fc_mc_rd_ue(&br, &value)) {
                goto done; /* delta_rps_sign, abs_delta_rps_minus1 */
            }
            for (j = 0u; j <= ref_count; j++) {
                uint32_t used = 0u;
                uint32_t use_delta = 0u;

                if (!fc_mc_rd(&br, 1, &used)) {
                    goto done;
                }
                if (used != 0u) {
                    count++;
                } else {
                    if (!fc_mc_rd(&br, 1, &use_delta)) {
                        goto done;
                    }
                    if (use_delta != 0u) {
                        count++;
                    }
                }
            }
            num_delta_pocs[i] = count;
        }
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* long_term_ref_pics_present_flag */
    }
    if (value != 0u) {
        uint32_t num_long_term = 0u;
        uint32_t j;

        if (!fc_mc_rd_ue(&br, &num_long_term) || num_long_term > 32u) {
            goto done;
        }
        for (j = 0u; j < num_long_term; j++) {
            if (!fc_mc_skip_bits(&br, (int)log2_max_pic_order_cnt_lsb) ||
                !fc_mc_rd(&br, 1, &value)) {
                goto done;
            }
        }
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* sps_temporal_mvp_enabled_flag */
    }
    if (!fc_mc_rd(&br, 1, &value)) {
        goto done; /* strong_intra_smoothing_enabled_flag */
    }
    if (!fc_mc_rd(&br, 1, &value) || value == 0u) {
        goto done; /* vui_parameters_present_flag: nothing to capture */
    }
    if (colour != NULL) {
        uint32_t flag = 0u;
        uint32_t idc = 0u;

        if (!fc_mc_rd(&br, 1, &flag)) {
            goto done; /* aspect_ratio_info_present_flag */
        }
        if (flag != 0u) {
            if (!fc_mc_rd(&br, 8, &idc)) {
                goto done;
            }
            if (idc == 255u) {
                int field;

                for (field = 0; field < 2; field++) {
                    if (!fc_mc_rd(&br, 16, &value)) {
                        goto done; /* sar_width, sar_height */
                    }
                }
            }
        }
        if (!fc_mc_rd(&br, 1, &flag)) {
            goto done; /* overscan_info_present_flag */
        }
        if (flag != 0u && !fc_mc_rd(&br, 1, &value)) {
            goto done;
        }
        if (!fc_mc_rd(&br, 1, &flag)) {
            goto done; /* video_signal_type_present_flag */
        }
        if (flag != 0u) {
            if (!fc_mc_rd(&br, 3, &value) || !fc_mc_rd(&br, 1, &value)) {
                goto done; /* video_format, video_full_range_flag */
            }
            colour->full_range = (int)value;
            if (!fc_mc_rd(&br, 1, &flag)) {
                goto done; /* colour_description_present_flag */
            }
            if (flag != 0u) {
                if (!fc_mc_rd(&br, 8, &value)) {
                    goto done;
                }
                colour->primaries = (int)value;
                if (!fc_mc_rd(&br, 8, &value)) {
                    goto done;
                }
                colour->transfer = (int)value;
                if (!fc_mc_rd(&br, 8, &value)) {
                    goto done;
                }
                colour->matrix_coeffs = (int)value;
            }
        }
    }

done:
    fc_mem_free(NULL, rbsp);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Parameter sets and sample conversion.                              */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *vps;
    size_t vps_len;
    const uint8_t *sps;
    size_t sps_len;
    const uint8_t *pps;
    size_t pps_len;
    int length_size;
    int vps_has_header;
    int sps_has_header;
    int pps_has_header;
    int is_hevc;
} fc_mc_params_t;

static int fc_mc_nal_has_header(const uint8_t *data, size_t len, int type)
{
    return len > 0u && (data[0] & 0x80u) == 0u &&
           (int)(data[0] & 31u) == type;
}

static int fc_mc_hevc_nal_type(const uint8_t *data, size_t len)
{
    if (len < 2u || (data[0] & 0x80u) != 0u) {
        return -1;
    }
    return (int)((data[0] >> 1) & 0x3fu);
}

static int fc_mc_hevc_nal_has_header(const uint8_t *data, size_t len, int type)
{
    return fc_mc_hevc_nal_type(data, len) == type;
}

static int fc_mc_find_start(const uint8_t *data, size_t len, size_t from,
                            size_t *index_out)
{
    size_t i;

    for (i = from; i + 2u < len; i++) {
        if (data[i] == 0u && data[i + 1u] == 0u && data[i + 2u] == 1u) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static int fc_mc_annexb_find(const uint8_t *data, size_t len, int type, int is_hevc,
                             const uint8_t **out, size_t *out_len)
{
    size_t start = 0u;

    *out = NULL;
    *out_len = 0u;
    if (!fc_mc_find_start(data, len, 0u, &start)) {
        return 0;
    }
    for (;;) {
        size_t nal = start + 3u;
        size_t next_start = 0u;
        size_t end;
        int has_next;
        int matches;

        if (nal >= len) {
            return 0;
        }
        has_next = fc_mc_find_start(data, len, nal, &next_start);
        end = has_next ? next_start : len;
        if (has_next && end > nal && data[end - 1u] == 0u) {
            end--;
        }
        if (is_hevc) {
            matches = fc_mc_hevc_nal_type(data + nal, end - nal) == type;
        } else {
            matches = (data[nal] & 0x80u) == 0u &&
                      (int)(data[nal] & 31u) == type;
        }
        if (matches && end > nal) {
            *out = data + nal;
            *out_len = end - nal;
            return 1;
        }
        if (!has_next) {
            return 0;
        }
        start = next_start;
    }
}

static int fc_mc_is_annexb(const uint8_t *data, size_t len)
{
    if (len >= 4u && data[0] == 0u && data[1] == 0u && data[2] == 0u &&
        data[3] == 1u) {
        return 1;
    }
    return len >= 3u && data[0] == 0u && data[1] == 0u && data[2] == 1u;
}

static uint32_t fc_mc_read_length(const uint8_t *data, int length_size)
{
    uint32_t value = 0u;
    int i;

    for (i = 0; i < length_size; i++) {
        value = (value << 8) | (uint32_t)data[i];
    }
    return value;
}

static fc_status_t fc_mc_params_from_avcc(const uint8_t *cp, size_t cp_len,
                                          fc_mc_params_t *params)
{
    size_t pos = 6u;
    uint32_t num_sps;
    uint32_t i;

    if (cp_len < 7u || cp[0] != 1u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((cp[4] & 3u) == 2u) {
        return FC_ERR_INVALID_FORMAT;
    }
    params->length_size = (int)(cp[4] & 3u) + 1;
    num_sps = (uint32_t)(cp[5] & 31u);
    for (i = 0u; i < num_sps; i++) {
        uint32_t nal_len;
        if (cp_len - pos < 2u) {
            return FC_ERR_TRUNCATED;
        }
        nal_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
        pos += 2u;
        if ((size_t)nal_len > cp_len - pos) {
            return FC_ERR_TRUNCATED;
        }
        if (i == 0u && nal_len > 0u) {
            params->sps = cp + pos;
            params->sps_len = (size_t)nal_len;
        }
        pos += (size_t)nal_len;
    }
    if (pos >= cp_len) {
        return FC_ERR_UNSUPPORTED;
    }
    {
        uint32_t num_pps = (uint32_t)cp[pos];

        pos++;
        for (i = 0u; i < num_pps; i++) {
            uint32_t nal_len;
            if (cp_len - pos < 2u) {
                return FC_ERR_TRUNCATED;
            }
            nal_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
            pos += 2u;
            if ((size_t)nal_len > cp_len - pos) {
                return FC_ERR_TRUNCATED;
            }
            if (i == 0u && nal_len > 0u) {
                params->pps = cp + pos;
                params->pps_len = (size_t)nal_len;
            }
            pos += (size_t)nal_len;
        }
    }
    if (params->sps == NULL || params->pps == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    params->sps_has_header = fc_mc_nal_has_header(params->sps,
                                                  params->sps_len, 7);
    params->pps_has_header = fc_mc_nal_has_header(params->pps,
                                                  params->pps_len, 8);
    return FC_OK;
}

/* Parses an hvcC record (ISO/IEC 14496-15) for its first VPS, SPS and
   PPS NAL units. The arrays store complete NAL units, header bytes
   included, so a stored unit whose header type does not match its
   array type is not recorded. That strictness is also what keeps an
   avcC record (which also starts with version 1) from being accepted
   here by accident: the caller only commits this result when all
   three parameter sets were found. */
static fc_status_t fc_mc_params_from_hvcc(const uint8_t *cp, size_t cp_len,
                                          fc_mc_params_t *params)
{
    size_t pos = 23u;
    uint32_t num_arrays;
    uint32_t a;

    if (cp_len < 23u || cp[0] != 1u) {
        return FC_ERR_INVALID_FORMAT;
    }
    params->length_size = (int)(cp[21] & 3u) + 1;
    params->is_hevc = 1;
    num_arrays = (uint32_t)cp[22];
    for (a = 0u; a < num_arrays; a++) {
        uint32_t array_type;
        uint32_t num_nalus;
        uint32_t i;

        if (cp_len - pos < 3u) {
            return FC_ERR_TRUNCATED;
        }
        array_type = (uint32_t)cp[pos] & 0x3fu;
        num_nalus = ((uint32_t)cp[pos + 1u] << 8) | (uint32_t)cp[pos + 2u];
        pos += 3u;
        for (i = 0u; i < num_nalus; i++) {
            uint32_t nal_len;
            const uint8_t *nal;

            if (cp_len - pos < 2u) {
                return FC_ERR_TRUNCATED;
            }
            nal_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
            pos += 2u;
            if (nal_len == 0u || (size_t)nal_len > cp_len - pos) {
                return FC_ERR_TRUNCATED;
            }
            nal = cp + pos;
            if (array_type == 32u && params->vps == NULL &&
                fc_mc_hevc_nal_has_header(nal, (size_t)nal_len, 32)) {
                params->vps = nal;
                params->vps_len = (size_t)nal_len;
                params->vps_has_header = 1;
            } else if (array_type == 33u && params->sps == NULL &&
                       fc_mc_hevc_nal_has_header(nal, (size_t)nal_len, 33)) {
                params->sps = nal;
                params->sps_len = (size_t)nal_len;
                params->sps_has_header = 1;
            } else if (array_type == 34u && params->pps == NULL &&
                       fc_mc_hevc_nal_has_header(nal, (size_t)nal_len, 34)) {
                params->pps = nal;
                params->pps_len = (size_t)nal_len;
                params->pps_has_header = 1;
            }
            pos += (size_t)nal_len;
        }
    }
    if (params->vps == NULL || params->sps == NULL || params->pps == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    return FC_OK;
}

/* Walks a length-prefixed sample recording the first parameter sets.
   Returns FC_ERR_INVALID_FORMAT on a malformed walk and
   FC_ERR_UNSUPPORTED when the walk completes without every required
   parameter set. params must be zeroed by the caller. */
static fc_status_t fc_mc_walk_length_params(const uint8_t *data, size_t len,
                                            int length_size, int is_hevc,
                                            fc_mc_params_t *params)
{
    size_t pos = 0u;

    params->length_size = length_size;
    params->is_hevc = is_hevc;
    while (pos < len) {
        uint32_t nal_len;
        const uint8_t *nal;
        int type;

        if (len - pos < (size_t)length_size) {
            return FC_ERR_INVALID_FORMAT;
        }
        nal_len = fc_mc_read_length(data + pos, length_size);
        pos += (size_t)length_size;
        if (nal_len == 0u || (size_t)nal_len > len - pos ||
            (data[pos] & 0x80u) != 0u ||
            (is_hevc && nal_len < 2u)) {
            return FC_ERR_INVALID_FORMAT;
        }
        nal = data + pos;
        if (is_hevc) {
            type = fc_mc_hevc_nal_type(nal, (size_t)nal_len);
            if (type == 32 && params->vps == NULL) {
                params->vps = nal;
                params->vps_len = (size_t)nal_len;
                params->vps_has_header = 1;
            } else if (type == 33 && params->sps == NULL) {
                params->sps = nal;
                params->sps_len = (size_t)nal_len;
                params->sps_has_header = 1;
            } else if (type == 34 && params->pps == NULL) {
                params->pps = nal;
                params->pps_len = (size_t)nal_len;
                params->pps_has_header = 1;
            }
        } else {
            type = (int)(nal[0] & 31u);
            if (type == 7 && params->sps == NULL) {
                params->sps = nal;
                params->sps_len = (size_t)nal_len;
                params->sps_has_header = 1;
            } else if (type == 8 && params->pps == NULL) {
                params->pps = nal;
                params->pps_len = (size_t)nal_len;
                params->pps_has_header = 1;
            }
        }
        pos += (size_t)nal_len;
    }
    if (is_hevc) {
        if (params->vps != NULL && params->sps != NULL && params->pps != NULL) {
            return FC_OK;
        }
    } else if (params->sps != NULL && params->pps != NULL) {
        return FC_OK;
    }
    return FC_ERR_UNSUPPORTED;
}

static fc_status_t fc_mc_find_params(const uint8_t *data, size_t len,
                                     const uint8_t *cp, size_t cp_len,
                                     fc_mc_params_t *params)
{
    const uint8_t *vps = NULL;
    const uint8_t *sps = NULL;
    const uint8_t *pps = NULL;
    size_t vps_len = 0u;
    size_t sps_len = 0u;
    size_t pps_len = 0u;

    memset(params, 0, sizeof(*params));
    params->length_size = 4;
    /* HEVC parameter sets in an Annex B codec_private. */
    if (cp != NULL && cp_len > 0u &&
        fc_mc_annexb_find(cp, cp_len, 32, 1, &vps, &vps_len) &&
        fc_mc_annexb_find(cp, cp_len, 33, 1, &sps, &sps_len) &&
        fc_mc_annexb_find(cp, cp_len, 34, 1, &pps, &pps_len)) {
        params->vps = vps;
        params->vps_len = vps_len;
        params->sps = sps;
        params->sps_len = sps_len;
        params->pps = pps;
        params->pps_len = pps_len;
        params->vps_has_header = 1;
        params->sps_has_header = 1;
        params->pps_has_header = 1;
        params->is_hevc = 1;
        return FC_OK;
    }
    /* An hvcC record also starts with version 1, like avcC. Try it
       first but only commit when every parameter set was found; an
       avcC record fails that strict check and falls through. */
    if (cp != NULL && cp_len >= 23u && cp[0] == 1u) {
        fc_mc_params_t trial;

        memset(&trial, 0, sizeof(trial));
        trial.length_size = 4;
        if (fc_mc_params_from_hvcc(cp, cp_len, &trial) == FC_OK) {
            *params = trial;
            return FC_OK;
        }
    }
    if (cp != NULL && cp_len >= 7u && cp[0] == 1u) {
        return fc_mc_params_from_avcc(cp, cp_len, params);
    }
    if (cp != NULL && cp_len > 0u &&
        fc_mc_annexb_find(cp, cp_len, 7, 0, &sps, &sps_len) &&
        fc_mc_annexb_find(cp, cp_len, 8, 0, &pps, &pps_len)) {
        params->sps = sps;
        params->sps_len = sps_len;
        params->pps = pps;
        params->pps_len = pps_len;
        params->sps_has_header = 1;
        params->pps_has_header = 1;
        return FC_OK;
    }
    if (fc_mc_is_annexb(data, len) &&
        fc_mc_annexb_find(data, len, 32, 1, &vps, &vps_len) &&
        fc_mc_annexb_find(data, len, 33, 1, &sps, &sps_len) &&
        fc_mc_annexb_find(data, len, 34, 1, &pps, &pps_len)) {
        params->vps = vps;
        params->vps_len = vps_len;
        params->sps = sps;
        params->sps_len = sps_len;
        params->pps = pps;
        params->pps_len = pps_len;
        params->vps_has_header = 1;
        params->sps_has_header = 1;
        params->pps_has_header = 1;
        params->is_hevc = 1;
        return FC_OK;
    }
    if (fc_mc_is_annexb(data, len) &&
        fc_mc_annexb_find(data, len, 7, 0, &sps, &sps_len) &&
        fc_mc_annexb_find(data, len, 8, 0, &pps, &pps_len)) {
        params->sps = sps;
        params->sps_len = sps_len;
        params->pps = pps;
        params->pps_len = pps_len;
        params->sps_has_header = 1;
        params->pps_has_header = 1;
        return FC_OK;
    }
    if (!fc_mc_is_annexb(data, len)) {
        fc_mc_params_t trial;
        fc_status_t walk_status;

        memset(&trial, 0, sizeof(trial));
        walk_status = fc_mc_walk_length_params(data, len, 4, 0, &trial);
        if (walk_status == FC_OK) {
            *params = trial;
            return FC_OK;
        }
        {
            fc_status_t hevc_status;

            memset(&trial, 0, sizeof(trial));
            hevc_status = fc_mc_walk_length_params(data, len, 4, 1, &trial);
            if (hevc_status == FC_OK) {
                *params = trial;
                return FC_OK;
            }
            if (walk_status == FC_ERR_INVALID_FORMAT ||
                hevc_status == FC_ERR_INVALID_FORMAT) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
    }
    return FC_ERR_UNSUPPORTED;
}

static const uint8_t fc_mc_hdr_sps_h264[] = {0x67u};
static const uint8_t fc_mc_hdr_pps_h264[] = {0x68u};
static const uint8_t fc_mc_hdr_vps_hevc[] = {0x40u, 0x01u};
static const uint8_t fc_mc_hdr_sps_hevc[] = {0x42u, 0x01u};
static const uint8_t fc_mc_hdr_pps_hevc[] = {0x44u, 0x01u};

static void fc_mc_append_annexb(uint8_t *dst, size_t *offset,
                                const uint8_t *nal, size_t len,
                                int has_header, const uint8_t *synth_header,
                                size_t synth_len)
{
    size_t at = *offset;

    dst[at] = 0u;
    dst[at + 1u] = 0u;
    dst[at + 2u] = 0u;
    dst[at + 3u] = 1u;
    at += 4u;
    if (!has_header) {
        (void)memcpy(dst + at, synth_header, synth_len);
        at += synth_len;
    }
    (void)memcpy(dst + at, nal, len);
    *offset = at + len;
}

static fc_status_t fc_mc_build_input(const uint8_t *data, size_t len,
                                     const fc_mc_params_t *params,
                                     const uint8_t **out_data,
                                     size_t *out_len, uint8_t **owned)
{
    size_t pos = 0u;
    size_t total = 0u;
    size_t offset = 0u;
    size_t synth_len = params->is_hevc ? 2u : 1u;
    int has_vps = 0;
    int has_sps = 0;
    int has_pps = 0;
    uint8_t *buffer = NULL;

    *out_data = NULL;
    *out_len = 0u;
    *owned = NULL;
    if (fc_mc_is_annexb(data, len)) {
        *out_data = data;
        *out_len = len;
        return FC_OK;
    }
    while (pos < len) {
        uint32_t nal_len;

        if (len - pos < (size_t)params->length_size) {
            return FC_ERR_INVALID_FORMAT;
        }
        nal_len = fc_mc_read_length(data + pos, params->length_size);
        pos += (size_t)params->length_size;
        if (nal_len == 0u || (size_t)nal_len > len - pos ||
            (data[pos] & 0x80u) != 0u ||
            (params->is_hevc && nal_len < 2u)) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (params->is_hevc) {
            int hevc_type = fc_mc_hevc_nal_type(data + pos, (size_t)nal_len);

            if (hevc_type == 32) {
                has_vps = 1;
            } else if (hevc_type == 33) {
                has_sps = 1;
            } else if (hevc_type == 34) {
                has_pps = 1;
            }
        } else if ((data[pos] & 31u) == 7u) {
            has_sps = 1;
        } else if ((data[pos] & 31u) == 8u) {
            has_pps = 1;
        }
        if (total > ((size_t)-1) - (4u + (size_t)nal_len)) {
            return FC_ERR_OVERFLOW;
        }
        total += 4u + (size_t)nal_len;
        pos += (size_t)nal_len;
    }
    if (params->is_hevc && !has_vps) {
        total += 4u + params->vps_len +
                 (size_t)(params->vps_has_header ? 0 : synth_len);
    }
    if (!has_sps) {
        total += 4u + params->sps_len +
                 (size_t)(params->sps_has_header ? 0 : synth_len);
    }
    if (!has_pps) {
        total += 4u + params->pps_len +
                 (size_t)(params->pps_has_header ? 0 : synth_len);
    }
    if (total == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    buffer = (uint8_t *)fc_mem_alloc(NULL, total);
    if (buffer == NULL) {
        return FC_ERR_OOM;
    }
    if (params->is_hevc && !has_vps) {
        fc_mc_append_annexb(buffer, &offset, params->vps, params->vps_len,
                            params->vps_has_header, fc_mc_hdr_vps_hevc,
                            sizeof(fc_mc_hdr_vps_hevc));
    }
    if (!has_sps) {
        fc_mc_append_annexb(buffer, &offset, params->sps, params->sps_len,
                            params->sps_has_header,
                            params->is_hevc ? fc_mc_hdr_sps_hevc
                                            : fc_mc_hdr_sps_h264,
                            synth_len);
    }
    if (!has_pps) {
        fc_mc_append_annexb(buffer, &offset, params->pps, params->pps_len,
                            params->pps_has_header,
                            params->is_hevc ? fc_mc_hdr_pps_hevc
                                            : fc_mc_hdr_pps_h264,
                            synth_len);
    }
    pos = 0u;
    while (pos < len) {
        uint32_t nal_len = fc_mc_read_length(data + pos,
                                             params->length_size);

        pos += (size_t)params->length_size;
        fc_mc_append_annexb(buffer, &offset, data + pos, (size_t)nal_len,
                            1, NULL, 0u);
        pos += (size_t)nal_len;
    }
    *out_data = buffer;
    *out_len = offset;
    *owned = buffer;
    return FC_OK;
}

static fc_status_t fc_mc_build_csd(const uint8_t *nal, size_t len,
                                   int has_header, const uint8_t *synth_header,
                                   size_t synth_len, uint8_t **out,
                                   size_t *out_len)
{
    size_t total = 4u + len + (size_t)(has_header ? 0 : synth_len);
    uint8_t *buffer = NULL;
    size_t offset = 0u;

    *out = NULL;
    *out_len = 0u;
    buffer = (uint8_t *)fc_mem_alloc(NULL, total);
    if (buffer == NULL) {
        return FC_ERR_OOM;
    }
    fc_mc_append_annexb(buffer, &offset, nal, len, has_header, synth_header,
                        synth_len);
    *out = buffer;
    *out_len = offset;
    return FC_OK;
}

/* HEVC csd-0 carries VPS, then SPS, then PPS, each in Annex B form
   (00 00 00 01 start code included), concatenated in one buffer;
   csd-1 and csd-2 are "Not Used" for HEVC. That is the codec
   specific data table in the Android MediaCodec reference (checked
   for wave 7). Wave 6 instead put the PPS alone in csd-1, mirroring
   the H.264 layout; that was wrong against the table and is
   corrected here. Residual uncertainty: the table is the documented
   contract, but no device run has confirmed that every OEM HEVC
   decoder accepts only this shape (some may also tolerate a split),
   and no claim is made beyond following the documented layout. */
static fc_status_t fc_mc_build_csd_hevc(const fc_mc_params_t *params,
                                        uint8_t **out, size_t *out_len)
{
    size_t total = 4u + params->vps_len +
                   (size_t)(params->vps_has_header ? 0
                                                    : sizeof(fc_mc_hdr_vps_hevc)) +
                   4u + params->sps_len +
                   (size_t)(params->sps_has_header ? 0
                                                    : sizeof(fc_mc_hdr_sps_hevc)) +
                   4u + params->pps_len +
                   (size_t)(params->pps_has_header ? 0
                                                    : sizeof(fc_mc_hdr_pps_hevc));
    uint8_t *buffer = NULL;
    size_t offset = 0u;

    *out = NULL;
    *out_len = 0u;
    buffer = (uint8_t *)fc_mem_alloc(NULL, total);
    if (buffer == NULL) {
        return FC_ERR_OOM;
    }
    fc_mc_append_annexb(buffer, &offset, params->vps, params->vps_len,
                        params->vps_has_header, fc_mc_hdr_vps_hevc,
                        sizeof(fc_mc_hdr_vps_hevc));
    fc_mc_append_annexb(buffer, &offset, params->sps, params->sps_len,
                        params->sps_has_header, fc_mc_hdr_sps_hevc,
                        sizeof(fc_mc_hdr_sps_hevc));
    fc_mc_append_annexb(buffer, &offset, params->pps, params->pps_len,
                        params->pps_has_header, fc_mc_hdr_pps_hevc,
                        sizeof(fc_mc_hdr_pps_hevc));
    *out = buffer;
    *out_len = offset;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Output copy. The AImage path (when it resolves) hands over three   */
/* planes with individual row strides. On the byte buffer path only   */
/* an explicitly planar colour format (see fc_mc_copy_yuv) is read,   */
/* laid out with the stride and slice height from the output format.  */
/* Flexible/semiplanar output is rejected there.                      */
/* ------------------------------------------------------------------ */

static uint8_t fc_mc_clip8(int value)
{
    if (value < 0) {
        return 0u;
    }
    if (value > 255) {
        return 255u;
    }
    return (uint8_t)value;
}

/* One YUV 4:2:0 sample to RGB24. The matrix is BT.709 only when the
   SPS said matrix_coeffs == 1, BT.601 otherwise (0, unspecified, and
   every other value). The range is full only when the SPS said
   video_full_range_flag == 1, limited otherwise. Coefficients match
   fc_h264_yuv_to_rgb_channel in src/video/fc_h264.c. */
static void fc_mc_yuv_to_rgb(uint8_t yv, uint8_t cbv, uint8_t crv,
                             const fc_mc_colour_t *colour, uint8_t *pixel)
{
    int is709 = colour != NULL && colour->matrix_coeffs == 1;
    int limited = !(colour != NULL && colour->full_range == 1);
    int cb = (int)cbv - 128;
    int cr = (int)crv - 128;
    int r = 0;
    int g = 0;
    int b = 0;

    if (limited) {
        int yy = (int)yv - 16;

        if (is709) {
            r = (298 * yy + 459 * cr + 128) >> 8;
            g = (298 * yy - 136 * cb - 55 * cr + 128) >> 8;
            b = (298 * yy + 542 * cb + 128) >> 8;
        } else {
            r = (298 * yy + 409 * cr + 128) >> 8;
            g = (298 * yy - 100 * cb - 208 * cr + 128) >> 8;
            b = (298 * yy + 516 * cb + 128) >> 8;
        }
    } else if (is709) {
        r = (int)yv + ((403 * cr + 128) >> 8);
        g = (int)yv - ((48 * cb + 120 * cr + 128) >> 8);
        b = (int)yv + ((475 * cb + 128) >> 8);
    } else {
        r = (int)yv + ((359 * cr + 128) >> 8);
        g = (int)yv - ((88 * cb + 183 * cr + 128) >> 8);
        b = (int)yv + ((454 * cb + 128) >> 8);
    }
    pixel[0] = fc_mc_clip8(r);
    pixel[1] = fc_mc_clip8(g);
    pixel[2] = fc_mc_clip8(b);
}

/* Converts three planar 4:2:0 planes (pixel stride 1) into an RGB24
   image. Shared by the AImage path and the byte buffer path; callers
   validate their strides before calling. */
static void fc_mc_convert_planes(const uint8_t *y_plane, size_t y_stride,
                                 const uint8_t *u_plane, size_t u_stride,
                                 const uint8_t *v_plane, size_t v_stride,
                                 uint32_t width, uint32_t height,
                                 const fc_mc_colour_t *colour,
                                 fc_image_t *image)
{
    uint32_t x;
    uint32_t y;

    for (y = 0u; y < height; y++) {
        uint8_t *dst = image->data + (size_t)y * image->stride;
        const uint8_t *y_row = y_plane + (size_t)y * y_stride;
        const uint8_t *u_row = u_plane + (size_t)(y / 2u) * u_stride;
        const uint8_t *v_row = v_plane + (size_t)(y / 2u) * v_stride;

        for (x = 0u; x < width; x++) {
            fc_mc_yuv_to_rgb(y_row[x], u_row[x / 2u], v_row[x / 2u], colour,
                             dst + (size_t)x * 3u);
        }
    }
}

static fc_status_t fc_mc_copy_yuv(const uint8_t *buf, size_t avail,
                                  uint32_t width, uint32_t height,
                                  int32_t stride_value,
                                  int32_t slice_height_value,
                                  int32_t color_format,
                                  const fc_mc_colour_t *colour,
                                  fc_image_t *image)
{
    size_t stride;
    size_t slice_height;
    size_t uv_stride;
    size_t uv_height;
    uint64_t needed;
    const uint8_t *y_plane;
    const uint8_t *u_plane;
    const uint8_t *v_plane;

    if (stride_value <= 0 || slice_height_value <= 0 ||
        (uint32_t)stride_value < width ||
        (uint32_t)slice_height_value < height) {
        return FC_ERR_UNSUPPORTED;
    }
    /* Byte-buffer colour format whitelist (wave 7). The output
       format's "color-format" key uses the Android MediaCodec
       COLOR_Format values (MediaCodecConstants.h): 19 is
       COLOR_FormatYUV420Planar. 6 is accepted alongside it as the
       OMX_COLOR_FormatYUV420Planar value some stacks surface; note
       6 also means COLOR_Format16bitRGB565 in the Android namespace,
       an ambiguity only a device run can settle, and accepting it
       is the documented wave-7 choice. Everything else is rejected
       here rather than guessed at as planar: flexible
       COLOR_FormatYUV420Flexible (0x7F420888, may be semiplanar),
       semiplanar 21 / packed-semiplanar 39 and the QCOM/TI
       semiplanar vendor values, packed-planar 20 (its plane offsets
       are not stride-derived), 4:2:2/4:4:4 formats, and the -1
       "key absent" sentinel from the caller. Wave 6 only rejected
       21 and one vendor RGB value, silently treating every other
       layout as planar. The AImage path is where a flexible format
       can be accepted, because per-plane pixel strides prove (or
       disprove) planarity there. */
    if (color_format != 6 && color_format != 19) {
        return FC_ERR_UNSUPPORTED;
    }
    stride = (size_t)stride_value;
    slice_height = (size_t)slice_height_value;
    uv_stride = (stride + 1u) / 2u;
    uv_height = (slice_height + 1u) / 2u;
    needed = (uint64_t)stride * (uint64_t)slice_height +
             2u * (uint64_t)uv_stride * (uint64_t)uv_height;
    if (needed > (uint64_t)avail) {
        return FC_ERR_INVALID_FORMAT;
    }
    y_plane = buf;
    u_plane = buf + stride * slice_height;
    v_plane = u_plane + uv_stride * uv_height;
    fc_mc_convert_planes(y_plane, stride, u_plane, uv_stride, v_plane,
                         uv_stride, width, height, colour, image);
    return FC_OK;
}

/* Blocking dequeue timeout (wave 7). Wave 6 passed timeoutUs = 0
   and busy-yielded up to 100 (input) / 1000 (output) times.
   AMediaCodec_dequeue needs no yield loop: each call now blocks up
   to 10 ms inside the codec. Total attempts stay bounded so a
   stream that never produces input/output cannot spin forever:
   input uses FC_MC_INPUT_TRIES attempts (~100 ms), the best-effort
   end-of-stream probe uses 1, and output uses FC_MC_OUTPUT_TRIES
   attempts (~1 s). Exhaustion returns a negative index here and
   FC_ERR_UNSUPPORTED at the call sites. -1 from either dequeue is
   AMEDIACODEC_INFO_TRY_AGAIN_LATER; any other negative input result
   is fatal, while output -2 (FORMAT_CHANGED) and -3
   (BUFFERS_CHANGED) are retryable at the call site loop. */
#define FC_MC_DEQUEUE_TIMEOUT_US 10000
#define FC_MC_INPUT_TRIES 10
#define FC_MC_OUTPUT_TRIES 100

static long fc_mc_dequeue_input(const fc_mc_api_t *api, fc_mc_codec_t *codec,
                                int max_tries)
{
    int tries;

    for (tries = 0; tries < max_tries; tries++) {
        long index = api->dequeue_input(codec, FC_MC_DEQUEUE_TIMEOUT_US);

        if (index >= 0) {
            return index;
        }
        if (index != -1) {
            return -1;
        }
    }
    return -1;
}

fc_status_t fc_gpu_mediacodec_decode_frame(const uint8_t *data, size_t len,
                                           const uint8_t *codec_private,
                                           size_t cp_len, fc_image_t **out)
{
    fc_mc_api_t api;
    fc_mc_params_t params;
    fc_mc_codec_t *codec = NULL;
    fc_mc_format_t *format = NULL;
    fc_mc_format_t *output_format = NULL;
    fc_mc_buffer_info_t info;
    const uint8_t *input = NULL;
    size_t input_len = 0u;
    uint8_t *owned_input = NULL;
    uint8_t *csd0 = NULL;
    uint8_t *csd1 = NULL;
    size_t csd0_len = 0u;
    size_t csd1_len = 0u;
    const char *mime = NULL;
    fc_mc_colour_t colour;
    fc_mc_image_t *aimage = NULL;
    fc_image_t *image = NULL;
    fc_status_t status = FC_ERR_UNSUPPORTED;
    uint32_t width = 0u;
    uint32_t height = 0u;
    long input_index = -1;
    long output_index = -1;
    int started = 0;
    int used_aimage = 0;
    int tries;
    size_t input_capacity = 0u;
    uint8_t *input_buffer = NULL;
    uint8_t *output_buffer = NULL;
    size_t output_capacity = 0u;
    size_t output_offset = 0u;
    int32_t stride_value = 0;
    int32_t slice_height_value = 0;
    int32_t color_format = -1;

    memset(&api, 0, sizeof(api));
    memset(&info, 0, sizeof(info));
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (cp_len > 0u && codec_private == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    fc_mc_colour_init(&colour);
    status = fc_mc_find_params(data, len, codec_private, cp_len, &params);
    if (status != FC_OK) {
        return status;
    }
    if (params.is_hevc) {
        if (!fc_mc_hevc_sps_dims(params.sps, params.sps_len, &width, &height,
                                 &colour)) {
            return FC_ERR_UNSUPPORTED;
        }
        mime = "video/hevc";
    } else {
        if (!fc_mc_sps_dims(params.sps, params.sps_len, &width, &height,
                            &colour)) {
            return FC_ERR_UNSUPPORTED;
        }
        mime = "video/avc";
    }
    status = fc_mc_build_input(data, len, &params, &input, &input_len,
                               &owned_input);
    if (status != FC_OK) {
        goto done;
    }
    if (!fc_mc_load(&api)) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    codec = api.create_decoder(mime);
    if (codec == NULL) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    format = api.format_new();
    if (format == NULL) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    if (params.is_hevc) {
        /* Documented HEVC layout: csd-0 = VPS+SPS+PPS, no csd-1. */
        status = fc_mc_build_csd_hevc(&params, &csd0, &csd0_len);
    } else {
        status = fc_mc_build_csd(params.sps, params.sps_len,
                                 params.sps_has_header, fc_mc_hdr_sps_h264,
                                 sizeof(fc_mc_hdr_sps_h264), &csd0, &csd0_len);
        if (status == FC_OK) {
            status = fc_mc_build_csd(params.pps, params.pps_len,
                                     params.pps_has_header,
                                     fc_mc_hdr_pps_h264,
                                     sizeof(fc_mc_hdr_pps_h264), &csd1,
                                     &csd1_len);
        }
    }
    if (status != FC_OK) {
        goto done;
    }
    /* The AMediaFormat setters return void in the NDK (wave 7), so
       there is no per-key failure to test here; configure() below
       rejects a format it cannot use. csd-1 is set for H.264 only:
       for HEVC the PPS already sits inside csd-0. */
    api.format_set_string(format, "mime", mime);
    api.format_set_int32(format, "width", (int32_t)width);
    api.format_set_int32(format, "height", (int32_t)height);
    api.format_set_buffer(format, "csd-0", csd0, csd0_len);
    if (!params.is_hevc) {
        api.format_set_buffer(format, "csd-1", csd1, csd1_len);
    }
    if (api.configure(codec, format, NULL, NULL, 0u) != 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    if (api.start(codec) != 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    started = 1;

    input_index = fc_mc_dequeue_input(&api, codec, FC_MC_INPUT_TRIES);
    if (input_index < 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    input_buffer = api.get_input_buffer(codec, (size_t)input_index,
                                        &input_capacity);
    if (input_buffer == NULL || input_len > input_capacity) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    (void)memcpy(input_buffer, input, input_len);
    if (api.queue_input(codec, (size_t)input_index, 0, input_len, 0, 0u) != 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    /* One blocking 10 ms probe for the best-effort EOS buffer. */
    input_index = fc_mc_dequeue_input(&api, codec, 1);
    if (input_index >= 0) {
        /* Best effort end of stream marker so a decoder that waits
           for flush still produces the frame. Failure is ignored. */
        (void)api.queue_input(codec, (size_t)input_index, 0, 0u, 0, 4u);
        input_index = -1;
    }

    /* Bounded blocking polls: at most FC_MC_OUTPUT_TRIES x 10 ms.
       FORMAT_CHANGED (-2) and BUFFERS_CHANGED (-3) only mean "ask
       again", TRY_AGAIN_LATER (-1) is the timeout case; anything
       else is fatal. Exhaustion leaves output_index < 0 and becomes
       FC_ERR_UNSUPPORTED just below. */
    for (tries = 0; tries < FC_MC_OUTPUT_TRIES; tries++) {
        long result;

        memset(&info, 0, sizeof(info));
        result = api.dequeue_output(codec, &info, FC_MC_DEQUEUE_TIMEOUT_US);
        if (result >= 0) {
            output_index = result;
            break;
        }
        if (result != -1 && result != -2 && result != -3) {
            break;
        }
    }
    if (output_index < 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    /* Preferred output path: AMediaCodec_getOutputImage when the
       symbols resolved (expected never on a stock NDK library; see
       the typedef audit). Only flexible-YUV-420 images (value 35,
       FC_MC_FORMAT_YUV_420_888) presenting as three planes at pixel
       stride 1 are accepted; anything else (missing symbol, failed
       call, other format, semiplanar planes) falls back to the byte
       buffer path below. The AImage is deleted right after its
       planes are copied (or rejected), before the output buffer is
       released. Plane access uses the three real NdkImage.h calls
       (data, row stride, pixel stride), not the combined call wave
       6 assumed. */
    if (api.get_output_image != NULL &&
        api.get_output_image(codec, (size_t)output_index, &aimage) == 0 &&
        aimage != NULL) {
        uint8_t *plane_data[3] = {NULL, NULL, NULL};
        int plane_lengths[3] = {0, 0, 0};
        int32_t row_strides[3] = {0, 0, 0};
        int32_t pixel_strides[3] = {0, 0, 0};
        int32_t image_format = 0;
        int planes_ok = 1;
        int plane;

        if (api.aimage_get_num_planes != NULL) {
            int32_t plane_count = 0;

            if (api.aimage_get_num_planes(aimage, &plane_count) != 0 ||
                plane_count != 3) {
                planes_ok = 0;
            }
        }
        if (planes_ok &&
            (api.aimage_get_format(aimage, &image_format) != 0 ||
             image_format != FC_MC_FORMAT_YUV_420_888)) {
            planes_ok = 0;
        }
        for (plane = 0; planes_ok && plane < 3; plane++) {
            if (api.aimage_get_plane_data(aimage, plane, &plane_data[plane],
                                          &plane_lengths[plane]) != 0 ||
                api.aimage_get_plane_row_stride(aimage, plane,
                                                &row_strides[plane]) != 0 ||
                api.aimage_get_plane_pixel_stride(aimage, plane,
                                                  &pixel_strides[plane]) != 0) {
                planes_ok = 0;
            }
        }
        if (planes_ok &&
            (plane_data[0] == NULL || plane_data[1] == NULL ||
             plane_data[2] == NULL || pixel_strides[0] != 1 ||
             pixel_strides[1] != 1 || pixel_strides[2] != 1 ||
             row_strides[0] < (int32_t)width ||
             row_strides[1] < (int32_t)((width + 1u) / 2u) ||
             row_strides[2] < (int32_t)((width + 1u) / 2u))) {
            planes_ok = 0;
        }
        if (planes_ok) {
            /* The converter reads (rows-1)*row_stride + cols bytes of
               each plane; reject a plane whose reported data length
               is shorter than that instead of reading past it. */
            int64_t y_needed = (int64_t)row_strides[0] * (int64_t)(height - 1u) +
                               (int64_t)width;
            int64_t uv_needed =
                (int64_t)row_strides[1] * (int64_t)((height + 1u) / 2u - 1u) +
                (int64_t)((width + 1u) / 2u);
            int64_t v_needed =
                (int64_t)row_strides[2] * (int64_t)((height + 1u) / 2u - 1u) +
                (int64_t)((width + 1u) / 2u);

            if ((int64_t)plane_lengths[0] < y_needed ||
                (int64_t)plane_lengths[1] < uv_needed ||
                (int64_t)plane_lengths[2] < v_needed) {
                planes_ok = 0;
            }
        }
        if (planes_ok) {
            status = fc_image_create(width, height, FC_PIXFMT_RGB24, &image);
            if (status != FC_OK) {
                goto done; /* aimage is deleted in the done cleanup */
            }
            fc_mc_convert_planes(plane_data[0], (size_t)row_strides[0],
                                 plane_data[1], (size_t)row_strides[1],
                                 plane_data[2], (size_t)row_strides[2],
                                 width, height, &colour, image);
            used_aimage = 1;
        }
        api.aimage_delete(aimage);
        aimage = NULL;
    }
    if (!used_aimage) {
        output_buffer = api.get_output_buffer(codec, (size_t)output_index,
                                              &output_capacity);
        if (output_buffer == NULL || info.offset < 0 ||
            (uint64_t)info.offset > (uint64_t)output_capacity) {
            status = FC_ERR_UNSUPPORTED;
            goto done;
        }
        output_offset = (size_t)info.offset;
        /* Output-format keys, with SPS-dimension fallbacks (wave 7).
           Defaults are pre-loaded before each getInt32 so an absent
           key keeps the fallback: stride = picture width,
           slice-height = picture height, color-format = -1
           (unknown). Wave 6 required "stride" and defaulted an
           absent colour format to planar 19. Known risk, accepted
           and documented here: on a device whose real stride/slice
           height exceed the picture size but which omits a key, the
           packed fallback reads rows at the wrong pitch (wrong
           pixels, but the needed-bytes check in fc_mc_copy_yuv
           still bounds the reads to the buffer). An absent
           colour-format is NOT fallen back to planar: -1 fails the
           whitelist in fc_mc_copy_yuv and returns
           FC_ERR_UNSUPPORTED. */
        stride_value = (int32_t)width;
        slice_height_value = (int32_t)height;
        color_format = -1;
        output_format = api.get_output_format(codec);
        if (output_format != NULL) {
            if (api.format_get_int32(output_format, "stride",
                                     &stride_value)) {
                /* reported stride wins over the SPS-width fallback */
            }
            if (api.format_get_int32(output_format, "slice-height",
                                     &slice_height_value)) {
                /* reported slice height wins over the fallback */
            }
            if (api.format_get_int32(output_format, "color-format",
                                     &color_format)) {
                /* reported colour format wins; still whitelisted */
            }
        }
        status = fc_image_create(width, height, FC_PIXFMT_RGB24, &image);
        if (status != FC_OK) {
            goto done;
        }
        status = fc_mc_copy_yuv(output_buffer + output_offset,
                                output_capacity - output_offset, width, height,
                                stride_value, slice_height_value, color_format,
                                &colour, image);
        if (status != FC_OK) {
            goto done;
        }
    }
    *out = image;
    image = NULL;
    status = FC_OK;

done:
    if (aimage != NULL && api.aimage_delete != NULL) {
        api.aimage_delete(aimage);
    }
    if (output_format != NULL && api.format_delete != NULL) {
        api.format_delete(output_format);
    }
    if (codec != NULL && output_index >= 0 && api.release_output != NULL) {
        (void)api.release_output(codec, (size_t)output_index, 0);
    }
    if (codec != NULL && started && api.stop != NULL) {
        (void)api.stop(codec);
    }
    if (codec != NULL && api.delete_codec != NULL) {
        api.delete_codec(codec);
    }
    if (format != NULL && api.format_delete != NULL) {
        api.format_delete(format);
    }
    fc_mem_free(NULL, csd0);
    fc_mem_free(NULL, csd1);
    fc_mem_free(NULL, owned_input);
    if (api.handle != NULL) {
        (void)dlclose(api.handle);
    }
    if (image != NULL) {
        fc_image_destroy(image);
    }
    if (status != FC_OK && out != NULL) {
        *out = NULL;
    }
    return status;
}

#else

fc_status_t fc_gpu_mediacodec_decode_frame(const uint8_t *data, size_t len,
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

#endif
