#define _POSIX_C_SOURCE 200809L
#include "fc_accel_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "framecore/fc_alloc.h"

/*
 * VA-API hardware H.264 decode entry (Linux), probe-level scope.
 *
 * No va.h is available in this build environment, so the few VA-API
 * declarations needed for the session-init path are declared locally
 * below: scalar/opaque handle typedefs, VAConfigAttrib (two words,
 * stable layout), VAImage/VAImageFormat (layout documented at their
 * definition), and function-pointer typedefs for the symbols resolved
 * with dlopen("libva.so.2") / dlopen("libva-drm.so.2") at runtime.
 * Nothing here links against libva at compile time.
 *
 * What this file does today, in order:
 *   1. Validate arguments exactly like fc_h264_decode_frame()
 *      (NULL out / NULL data / zero length -> FC_ERR_INVALID_ARG).
 *   2. Accept only H.264 candidates: an avcC codec_private (first
 *      byte 1) or an Annex B stream containing SPS NAL type 7.
 *      Anything else -> FC_ERR_UNSUPPORTED. H.265 / VP8 / VP9 / AV1 /
 *      MPEG-2 etc. are deliberately out of scope for this backend.
 *   3. Parse that SPS (minimal owned parser below) for profile_idc
 *      and coded dimensions; any parse failure -> FC_ERR_UNSUPPORTED.
 *   4. Open /dev/dri/renderD128. Absent (including this development
 *      host, which has no /dev/dri node at all) -> FC_ERR_UNSUPPORTED
 *      immediately, before any dlopen.
 *   5. dlopen libva.so.2 + libva-drm.so.2 (+ libdrm.so.2, optional:
 *      libva-drm depends on it, its absence surfaces via init
 *      failure), resolve the init-path symbols, then
 *      vaGetDisplayDRM(fd) + vaInitialize.
 *   6. Pick a profile with vaQueryConfigProfiles honoring the SPS
 *      profile_idc (66 baseline / 77 main / 100 high, preference
 *      order high>main>baseline otherwise) and confirm
 *      VA_RT_FORMAT_YUV420 via vaGetConfigAttributes.
 *   7. vaCreateConfig + vaCreateSurfaces + vaCreateContext.
 *   8. STOP. Tear everything down in reverse order and return
 *      FC_ERR_UNSUPPORTED. No picture is submitted, *out stays NULL.
 *
 * Why stop there: submitting a picture needs
 * VAPictureParameterBufferH264 / VASliceParameterBufferH264 /
 * VASliceDataBuffer payloads built by vaCreateBuffer. Those structs
 * are large, version-sensitive, and defined in <va/va_dec_h264.h>;
 * hand-rolling them from memory (as was done above only for the
 * small stable scalar types) would risk silent ABI corruption on a
 * real driver. The exact remaining steps are listed at the STOP
 * point in fc_gpu_vaapi_decode_frame() below.
 */

#if defined(FC_GPU_ENABLED) && defined(__linux__)

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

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
#define FC_VAAPI_RT_FORMAT_YUV420 0x00000001u /* VA_RT_FORMAT_YUV420 */
/* VAConfigAttribType: VAConfigAttribRTFormat is the first enumerator. */
#define FC_VAAPI_ATTRIB_RT_FORMAT 0
#define FC_VAAPI_PROFILE_NONE (-1)       /* VAProfileNone */
#define FC_VAAPI_PROFILE_H264_BASELINE 6 /* VAProfileH264Baseline */
#define FC_VAAPI_PROFILE_H264_MAIN 7     /* VAProfileH264Main */
#define FC_VAAPI_PROFILE_H264_HIGH 8     /* VAProfileH264High */
#define FC_VAAPI_ENTRYPOINT_VLD 0        /* VAEntrypointVLD: decode */
/* vaCreateContext flag for progressive (non-interlaced) frames. */
#define FC_VAAPI_PROGRESSIVE 1

/* VAConfigAttrib: { VAConfigAttribType type; unsigned int value; }. */
typedef struct {
    int type;
    uint32_t value;
} fc_vaapi_config_attrib_t;

/* VAImageFormat (va.h): eight unsigned int fields; fourcc is first. */
typedef struct {
    uint32_t fourcc;
    uint32_t byte_order;
    uint32_t bits_per_pixel;
    uint32_t depth;
    uint32_t red_mask;
    uint32_t green_mask;
    uint32_t blue_mask;
    uint32_t alpha_mask;
} fc_vaapi_image_format_t;

/*
 * VAImage (va.h), full layout. Note format is a VAImageFormat struct
 * (32 bytes), not a bare fourcc word; declaring it as a single
 * uint32_t would shift every following field. The data member is
 * only valid after vaCreateImage + vaMapBuffer in the picture-export
 * step that is not implemented yet (see STOP note).
 */
typedef struct {
    fc_vaapi_image_id_t image_id;
    fc_vaapi_image_format_t format;
    uint16_t width;
    uint16_t height;
    uint32_t pitches[3];
    uint32_t offsets[3];
    void *data;
    void *reserved[4];
} fc_vaapi_image_t;

/* Function-pointer typedefs for the symbols resolved at runtime. */
typedef fc_vaapi_status_t (*fc_vaapi_initialize_fn)(fc_vaapi_display_t display,
                                                    uint32_t *major_version,
                                                    uint32_t *minor_version);
typedef fc_vaapi_status_t (*fc_vaapi_terminate_fn)(fc_vaapi_display_t display);
typedef fc_vaapi_display_t (*fc_vaapi_get_display_drm_fn)(int fd);
typedef fc_vaapi_status_t (*fc_vaapi_query_config_profiles_fn)(fc_vaapi_display_t display,
                                                               fc_vaapi_profile_t *profile_list,
                                                               int *num_profiles);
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
/* Picture-stage symbols: resolved (so a driver/library lacking them
   fails the probe honestly) but not called yet; see the STOP note. */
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
 * symbol is vaAcquireBufferHandle). The export step below therefore
 * plans on vaCreateImage + vaMapBuffer, with vaDeriveImage / DRM-PRIME
 * as the zero-copy alternative to verify against vendored headers.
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
    fc_vaapi_create_image_fn create_image;
    fc_vaapi_map_buffer_fn map_buffer;
    fc_vaapi_unmap_buffer_fn unmap_buffer;
    fc_vaapi_destroy_image_fn destroy_image;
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
    memset(session, 0, sizeof(*session));
    session->fd = -1;
}

/* Resolve one symbol; memcpy avoids the pedantic object-to-function
   pointer conversion (same idiom as fc_platform_backends.c). */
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
    (void)memcpy(out, &symbol, sizeof(symbol));
    return 1;
}

static int fc_vaapi_resolve_all(fc_vaapi_session_t *session)
{
    void *raw = NULL;

    if (!fc_vaapi_resolve(session->va_handle, "vaInitialize", &raw)) {
        return 0;
    }
    (void)memcpy(&session->initialize, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaTerminate", &raw)) {
        return 0;
    }
    (void)memcpy(&session->terminate, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaQueryConfigProfiles", &raw)) {
        return 0;
    }
    (void)memcpy(&session->query_config_profiles, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaGetConfigAttributes", &raw)) {
        return 0;
    }
    (void)memcpy(&session->get_config_attributes, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateConfig", &raw)) {
        return 0;
    }
    (void)memcpy(&session->create_config, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateContext", &raw)) {
        return 0;
    }
    (void)memcpy(&session->create_context, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateSurfaces", &raw)) {
        return 0;
    }
    (void)memcpy(&session->create_surfaces, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroySurfaces", &raw)) {
        return 0;
    }
    (void)memcpy(&session->destroy_surfaces, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyContext", &raw)) {
        return 0;
    }
    (void)memcpy(&session->destroy_context, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyConfig", &raw)) {
        return 0;
    }
    (void)memcpy(&session->destroy_config, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaBeginPicture", &raw)) {
        return 0;
    }
    (void)memcpy(&session->begin_picture, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaRenderPicture", &raw)) {
        return 0;
    }
    (void)memcpy(&session->render_picture, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaEndPicture", &raw)) {
        return 0;
    }
    (void)memcpy(&session->end_picture, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaSyncSurface", &raw)) {
        return 0;
    }
    (void)memcpy(&session->sync_surface, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaCreateImage", &raw)) {
        return 0;
    }
    (void)memcpy(&session->create_image, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaMapBuffer", &raw)) {
        return 0;
    }
    (void)memcpy(&session->map_buffer, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaUnmapBuffer", &raw)) {
        return 0;
    }
    (void)memcpy(&session->unmap_buffer, &raw, sizeof(raw));
    if (!fc_vaapi_resolve(session->va_handle, "vaDestroyImage", &raw)) {
        return 0;
    }
    (void)memcpy(&session->destroy_image, &raw, sizeof(raw));
    /* vaGetDisplayDRM lives in libva-drm.so.2, not libva.so.2. */
    if (!fc_vaapi_resolve(session->drm_handle, "vaGetDisplayDRM", &raw)) {
        return 0;
    }
    (void)memcpy(&session->get_display_drm, &raw, sizeof(raw));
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

/* ------------------------------------------------------------------ */
/* Minimal SPS dimension extraction.                                  */
/*                                                                    */
/* Only the fields up to pic_width/pic_height (plus cropping) are    */
/* read; PPS/slice parsing is part of the remaining picture-buffer   */
/* step. Every failure maps to FC_ERR_UNSUPPORTED: this backend      */
/* treats "not a usable H.264 SPS" and "no device" identically, as   */
/* probe-scope outcomes. The RBSP copy strips emulation-prevention   */
/* bytes (00 00 03 -> 00 00).                                         */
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

/* Find the first SPS NAL. avcC codec_private wins when present and
   well-formed (it is authoritative for MP4 samples); otherwise scan
   the sample as Annex B for a type-7 NAL. On FC_OK, *out is an owned
   RBSP copy (NAL header already skipped) and *profile_idc_out is the
   SPS profile_idc byte. All failures -> FC_ERR_UNSUPPORTED. */
static fc_status_t fc_vaapi_find_sps_rbsp(const uint8_t *data, size_t len,
                                          const uint8_t *codec_private, size_t cp_len,
                                          uint8_t **out, size_t *out_len, uint32_t *profile_idc_out)
{
    size_t i;

    if (out == NULL || out_len == NULL || profile_idc_out == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    *out = NULL;
    *out_len = 0u;
    *profile_idc_out = 0u;

    /* avcC: version(1) profile(1) compat(1) level(1)
       lengthSizeMinus2/reserved(1) numSPS(1), then per SPS a
       uint16 BE length and the NAL unit (header byte included). */
    if (codec_private != NULL && cp_len >= 7u && codec_private[0] == 1u &&
        (codec_private[5] & 0x1fu) >= 1u) {
        size_t off = 6u;
        uint32_t sps_len = (uint32_t)codec_private[off] << 8;
        sps_len |= (uint32_t)codec_private[off + 1u];
        off += 2u;
        if (sps_len >= 2u && off + (size_t)sps_len <= cp_len) {
            const uint8_t *nal = codec_private + off;
            if ((nal[0] & 0x1fu) == 7u) {
                *profile_idc_out = (uint32_t)codec_private[1];
                return fc_vaapi_copy_rbsp(nal + 1, (size_t)sps_len - 1u, out, out_len);
            }
        }
        return FC_ERR_UNSUPPORTED;
    }

    /* Annex B scan for start codes 00 00 01 / 00 00 00 01. */
    if (data == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    for (i = 0u; i + 2u < len; i++) {
        size_t nal_start;
        size_t nal_end;
        size_t j;

        if (data[i] != 0u || data[i + 1u] != 0u) {
            continue;
        }
        if (data[i + 2u] == 1u) {
            nal_start = i + 3u;
        } else if (i + 3u < len && data[i + 2u] == 0u && data[i + 3u] == 1u) {
            nal_start = i + 4u;
        } else {
            continue;
        }
        if (nal_start >= len) {
            return FC_ERR_UNSUPPORTED;
        }
        if ((data[nal_start] & 0x1fu) != 7u) {
            continue;
        }
        /* SPS found; its end is the next start code (or end of input).
           Emulation-prevented bytes (00 00 03 xx) cannot match the
           00 00 01 / 00 00 00 01 patterns searched here. */
        nal_end = len;
        for (j = nal_start + 1u; j + 2u < len; j++) {
            if (data[j] == 0u && data[j + 1u] == 0u &&
                (data[j + 2u] == 1u ||
                 (j + 3u < len && data[j + 2u] == 0u && data[j + 3u] == 1u))) {
                nal_end = j;
                break;
            }
        }
        if (nal_end <= nal_start + 1u) {
            return FC_ERR_UNSUPPORTED;
        }
        *profile_idc_out = (uint32_t)data[nal_start + 1u];
        return fc_vaapi_copy_rbsp(data + nal_start + 1u, nal_end - (nal_start + 1u), out, out_len);
    }
    return FC_ERR_UNSUPPORTED;
}

static int fc_vaapi_sps_skip_scaling_lists(fc_vaapi_bitreader_t *br, uint32_t chroma_format_idc)
{
    uint32_t list_count = chroma_format_idc != 3u ? 8u : 12u;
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

/* Parse coded dimensions from an SPS RBSP (header already skipped).
   Mirrors the field order of H.264 seq_parameter_set_rbsp up to the
   cropping fields. All failures -> FC_ERR_UNSUPPORTED. */
static fc_status_t fc_vaapi_parse_sps_dimensions(const uint8_t *rbsp, size_t len,
                                                 uint32_t *width_out, uint32_t *height_out)
{
    fc_vaapi_bitreader_t br;
    uint32_t profile_idc = 0u;
    uint32_t sps_id = 0u;
    uint32_t chroma_format_idc = 1u;
    uint32_t pic_order_cnt_type = 0u;
    uint32_t pic_width_mbs_minus1 = 0u;
    uint32_t pic_height_map_minus1 = 0u;
    uint32_t frame_mbs_only = 0u;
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

    if (rbsp == NULL || width_out == NULL || height_out == NULL) {
        return FC_ERR_UNSUPPORTED;
    }
    *width_out = 0u;
    *height_out = 0u;
    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    {
        uint32_t discard = 0u;
        /* profile_idc, constraint flags, level_idc: the caller needs
           only dimensions, so profile_idc is recovered from rbsp[0]
           below (the bit reader has already advanced past it). */
        if (!fc_vaapi_br_bits(&br, 8, &discard) || !fc_vaapi_br_bits(&br, 8, &discard) ||
            !fc_vaapi_br_bits(&br, 8, &discard) || !fc_vaapi_br_ue(&br, &sps_id)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)sps_id;
        profile_idc = (uint32_t)rbsp[0];
    }

    if (profile_idc == 100u || profile_idc == 110u || profile_idc == 122u || profile_idc == 244u ||
        profile_idc == 44u || profile_idc == 83u || profile_idc == 86u || profile_idc == 118u ||
        profile_idc == 128u || profile_idc == 138u || profile_idc == 139u || profile_idc == 134u ||
        profile_idc == 135u) {
        uint32_t bit_depth_luma = 0u;
        uint32_t bit_depth_chroma = 0u;
        uint32_t qpprime = 0u;
        uint32_t scaling_present = 0u;
        if (!fc_vaapi_br_ue(&br, &chroma_format_idc) || chroma_format_idc > 3u) {
            return FC_ERR_UNSUPPORTED;
        }
        if (chroma_format_idc == 3u) {
            uint32_t separate_plane = 0u;
            if (!fc_vaapi_br_bits(&br, 1, &separate_plane)) {
                return FC_ERR_UNSUPPORTED;
            }
            if (separate_plane != 0u) {
                /* Separate colour planes are not a YUV420 surface. */
                return FC_ERR_UNSUPPORTED;
            }
        }
        if (!fc_vaapi_br_ue(&br, &bit_depth_luma) || !fc_vaapi_br_ue(&br, &bit_depth_chroma) ||
            !fc_vaapi_br_bits(&br, 1, &qpprime) || !fc_vaapi_br_bits(&br, 1, &scaling_present)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)bit_depth_luma;
        (void)bit_depth_chroma;
        (void)qpprime;
        if (scaling_present != 0u && !fc_vaapi_sps_skip_scaling_lists(&br, chroma_format_idc)) {
            return FC_ERR_UNSUPPORTED;
        }
    }

    {
        uint32_t log2_max_frame_num = 0u;
        uint32_t max_num_ref_frames = 0u;
        uint32_t gaps_allowed = 0u;
        if (!fc_vaapi_br_ue(&br, &log2_max_frame_num) ||
            !fc_vaapi_br_ue(&br, &pic_order_cnt_type)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)log2_max_frame_num;
        if (pic_order_cnt_type == 0u) {
            uint32_t log2_max_poc = 0u;
            if (!fc_vaapi_br_ue(&br, &log2_max_poc)) {
                return FC_ERR_UNSUPPORTED;
            }
            (void)log2_max_poc;
        } else if (pic_order_cnt_type == 1u) {
            uint32_t always_zero = 0u;
            uint32_t cycle_len = 0u;
            uint32_t k;
            int64_t offset_se = 0;
            if (!fc_vaapi_br_bits(&br, 1, &always_zero) || !fc_vaapi_br_se(&br, &offset_se) ||
                !fc_vaapi_br_se(&br, &offset_se) || !fc_vaapi_br_ue(&br, &cycle_len) ||
                cycle_len > 255u) {
                return FC_ERR_UNSUPPORTED;
            }
            (void)always_zero;
            (void)offset_se;
            for (k = 0u; k < cycle_len; k++) {
                if (!fc_vaapi_br_se(&br, &offset_se)) {
                    return FC_ERR_UNSUPPORTED;
                }
            }
        } else if (pic_order_cnt_type != 2u) {
            return FC_ERR_UNSUPPORTED;
        }
        if (!fc_vaapi_br_ue(&br, &max_num_ref_frames) || !fc_vaapi_br_bits(&br, 1, &gaps_allowed) ||
            !fc_vaapi_br_ue(&br, &pic_width_mbs_minus1) ||
            !fc_vaapi_br_ue(&br, &pic_height_map_minus1) ||
            !fc_vaapi_br_bits(&br, 1, &frame_mbs_only)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)max_num_ref_frames;
        (void)gaps_allowed;
    }

    if (frame_mbs_only == 0u) {
        uint32_t mb_adaptive = 0u;
        if (!fc_vaapi_br_bits(&br, 1, &mb_adaptive)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)mb_adaptive;
    }
    {
        uint32_t direct_8x8 = 0u;
        if (!fc_vaapi_br_bits(&br, 1, &direct_8x8) || !fc_vaapi_br_bits(&br, 1, &crop_flag)) {
            return FC_ERR_UNSUPPORTED;
        }
        (void)direct_8x8;
    }
    if (pic_width_mbs_minus1 > 16383u / 16u || pic_height_map_minus1 > 16383u / 16u) {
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

    if (chroma_format_idc == 0u || chroma_format_idc == 3u) {
        sub_width = 1u;
        sub_height = 1u;
    } else if (chroma_format_idc == 2u) {
        sub_width = 2u;
        sub_height = 1u;
    } else {
        sub_width = 2u;
        sub_height = 2u;
    }
    crop_unit_x = chroma_format_idc == 0u ? 1u : sub_width;
    crop_unit_y = (chroma_format_idc == 0u ? 1u : sub_height) * (2u - frame_mbs_only);

    width = (int64_t)(pic_width_mbs_minus1 + 1u) * 16 -
            (int64_t)(crop_left + crop_right) * (int64_t)crop_unit_x;
    height = (int64_t)(2u - frame_mbs_only) * (int64_t)(pic_height_map_minus1 + 1u) * 16 -
             (int64_t)(crop_top + crop_bottom) * (int64_t)crop_unit_y;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) {
        return FC_ERR_UNSUPPORTED;
    }
    if (fc_image_validate_dimensions((uint32_t)width, (uint32_t)height) != FC_OK) {
        return FC_ERR_UNSUPPORTED;
    }
    *width_out = (uint32_t)width;
    *height_out = (uint32_t)height;
    return FC_OK;
}

/* Preference order from the SPS profile_idc, then keep only profiles
   the driver actually offers with a YUV420 RT format. Returns
   FC_VAAPI_PROFILE_NONE when nothing qualifies. */
static fc_vaapi_profile_t fc_vaapi_select_profile(fc_vaapi_session_t *session, uint32_t profile_idc)
{
    fc_vaapi_profile_t queried[64];
    fc_vaapi_profile_t preference[3];
    int num_profiles = (int)(sizeof(queried) / sizeof(queried[0]));
    size_t p;

    if (profile_idc == 66u) {
        preference[0] = FC_VAAPI_PROFILE_H264_BASELINE;
        preference[1] = FC_VAAPI_PROFILE_H264_MAIN;
        preference[2] = FC_VAAPI_PROFILE_H264_HIGH;
    } else if (profile_idc == 77u) {
        preference[0] = FC_VAAPI_PROFILE_H264_MAIN;
        preference[1] = FC_VAAPI_PROFILE_H264_HIGH;
        preference[2] = FC_VAAPI_PROFILE_H264_BASELINE;
    } else {
        preference[0] = FC_VAAPI_PROFILE_H264_HIGH;
        preference[1] = FC_VAAPI_PROFILE_H264_MAIN;
        preference[2] = FC_VAAPI_PROFILE_H264_BASELINE;
    }

    if (session->query_config_profiles(session->display, queried, &num_profiles) !=
            FC_VAAPI_STATUS_OK ||
        num_profiles <= 0) {
        return FC_VAAPI_PROFILE_NONE;
    }
    if (num_profiles > (int)(sizeof(queried) / sizeof(queried[0]))) {
        num_profiles = (int)(sizeof(queried) / sizeof(queried[0]));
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
        attrib.type = FC_VAAPI_ATTRIB_RT_FORMAT;
        attrib.value = 0u;
        if (session->get_config_attributes(session->display, preference[p], FC_VAAPI_ENTRYPOINT_VLD,
                                           &attrib, 1) == FC_VAAPI_STATUS_OK &&
            (attrib.value & FC_VAAPI_RT_FORMAT_YUV420) != 0u) {
            return preference[p];
        }
    }
    return FC_VAAPI_PROFILE_NONE;
}

fc_status_t fc_gpu_vaapi_decode_frame(const uint8_t *data, size_t len, const uint8_t *codec_private,
                                      size_t cp_len, fc_image_t **out)
{
    fc_vaapi_session_t session;
    uint8_t *sps_rbsp = NULL;
    size_t sps_len = 0u;
    uint32_t profile_idc = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    fc_vaapi_profile_t profile;
    fc_vaapi_config_attrib_t attrib;
    uint32_t major_version = 0u;
    uint32_t minor_version = 0u;
    fc_status_t result = FC_ERR_UNSUPPORTED;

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

    /* H.264 candidate + SPS dimensions. Any failure is
       FC_ERR_UNSUPPORTED (not H.264, no SPS, unparsable SPS). */
    if (fc_vaapi_find_sps_rbsp(data, len, codec_private, cp_len, &sps_rbsp, &sps_len,
                               &profile_idc) != FC_OK) {
        return FC_ERR_UNSUPPORTED;
    }
    if (fc_vaapi_parse_sps_dimensions(sps_rbsp, sps_len, &width, &height) != FC_OK) {
        fc_mem_free(NULL, sps_rbsp);
        return FC_ERR_UNSUPPORTED;
    }
    fc_mem_free(NULL, sps_rbsp);
    sps_rbsp = NULL;

    fc_vaapi_session_init(&session);

    /* Device gate first: no render node, no dlopen, no driver calls. */
    session.fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (session.fd < 0) {
        return FC_ERR_UNSUPPORTED;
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
        goto done;
    }

    session.display = session.get_display_drm(session.fd);
    if (session.display == NULL) {
        goto done;
    }
    if (session.initialize(session.display, &major_version, &minor_version) != FC_VAAPI_STATUS_OK) {
        goto done;
    }
    session.initialized = 1;
    (void)major_version;
    (void)minor_version;

    profile = fc_vaapi_select_profile(&session, profile_idc);
    if (profile == FC_VAAPI_PROFILE_NONE) {
        goto done;
    }

    attrib.type = FC_VAAPI_ATTRIB_RT_FORMAT;
    attrib.value = FC_VAAPI_RT_FORMAT_YUV420;
    if (session.create_config(session.display, profile, FC_VAAPI_ENTRYPOINT_VLD, &attrib, 1,
                              &session.config_id) != FC_VAAPI_STATUS_OK) {
        goto done;
    }
    session.config_created = 1;

    if (session.create_surfaces(session.display, FC_VAAPI_RT_FORMAT_YUV420, width, height,
                                &session.surface_id, 1u, NULL, 0u) != FC_VAAPI_STATUS_OK) {
        goto done;
    }
    session.surface_created = 1;

    if (session.create_context(session.display, session.config_id, (int)width, (int)height,
                               FC_VAAPI_PROGRESSIVE, &session.surface_id, 1,
                               &session.context_id) != FC_VAAPI_STATUS_OK) {
        goto done;
    }
    session.context_created = 1;

    /*
     * STOP (probe-level backend). Everything above is the complete
     * init/teardown path: display, config, surface, context, and
     * their releases in fc_vaapi_session_teardown(). A real picture
     * still needs, in order:
     *
     * 1. Vendored libva headers for struct correctness. Copy the
     *    needed declarations from an installed libva SDK into this
     *    file (or a private header): <va/va_dec_h264.h> defines
     *    VAPictureParameterBufferH264 (sequence fields, picture
     *    fields, ReferenceFrames[16], weighted-pred tables,
     *    QMatrix lists) and VASliceParameterBufferH264, and va.h
     *    defines the VABufferType values (VAPictureParameterBufferType,
     *    VASliceParameterBufferType, VASliceDataBufferType,
     *    VAQMatrixBufferType, ...). Those layouts are large and
     *    version-sensitive; do not hand-roll them from memory.
     * 2. PPS and slice-header parsing (the SPS parser above only
     *    reaches pic_width/pic_height). Reuse or share the parser in
     *    src/video/fc_h264.c (currently static there) to fill the
     *    picture-parameter buffer: pic_parameter_set_id, frame_num,
     *    field/bottom-field flags, curr_pic, reference pictures
     *    mapped to decode surfaces (DPB), frame_num_offset, deblock
     *    and QMatrix data when PPS/SPS scaling lists are present.
     * 3. Per-slice VASliceParameterBufferH264 buffers (first_mb,
     *    slice_type, pps_id, frame_num, field flags, direct_spatial_mv,
     *    dec_ref_pic_marking, cabac_init_idc, qp delta, slice
     *    alpha/beta offsets, reference-list modifications, weighted
     *    prediction tables) created with vaCreateBuffer, plus the
     *    slice data buffers: Annex B NAL payloads with start codes
     *    stripped (AVCC length prefixes likewise), RBSP bytes as
     *    the driver expects them (verify emulation handling against
     *    the vendored header docs).
     * 4. vaBeginPicture(context, target surface) ->
     *    vaRenderPicture(context, buffer_ids, count) ->
     *    vaEndPicture(context) -> vaSyncSurface(surface). These
     *    symbols are already resolved above.
     * 5. Surface export to fc_image_t: vaQueryImageFormats, pick
     *    NV12/YUV420, vaCreateImage into the VAImage layout declared
     *    above, vaMapBuffer, copy planes honoring pitches/offsets
     *    into a new RGB24 image with the YCbCr conversion implied by
     *    the SPS VUI (BT.601/BT.709, limited/full range: another
     *    SPS field to parse), then vaUnmapBuffer + vaDestroyImage.
     *    Zero-copy alternative: vaDeriveImage / DRM PRIME export via
     *    libdrm. Verify whether vaMapBuffer keys on the VAImageID or
     *    on an associated buffer id against the vendored va.h.
     * 6. Reference/DPB lifetime across frames. This entry point is
     *    stateless (one frame in, one image out, no session object),
     *    so a first real implementation can only cover IDR frames
     *    with no references honestly; P/B frames need reference
     *    surfaces retained between calls, which is an API design
     *    decision (session cache keyed by stream, or IDR-only).
     *
     * Until then the honest result on a capable device is still
     * FC_ERR_UNSUPPORTED.
     */
    (void)session.begin_picture;
    (void)session.render_picture;
    (void)session.end_picture;
    (void)session.sync_surface;
    (void)session.create_image;
    (void)session.map_buffer;
    (void)session.unmap_buffer;
    (void)session.destroy_image;

done:
    fc_vaapi_session_teardown(&session);
    *out = NULL;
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
