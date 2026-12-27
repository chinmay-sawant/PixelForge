#include "fc_accel_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(FC_GPU_ENABLED) && defined(__ANDROID__)

/*
 * MediaCodec single-frame H.264 decode, Android only.
 *
 * No NDK headers are included. libmediandk.so is opened with dlopen
 * and every AMediaCodec and AMediaFormat entry point used here is
 * resolved at runtime. If the library or any symbol is missing the
 * function returns FC_ERR_UNSUPPORTED and the caller uses its CPU
 * path. This code has not been compiled or run on Android yet. It is
 * written to be checked in an Android NDK CI job first.
 */

#include <dlfcn.h>
#include <sched.h>

#include "framecore/fc_alloc.h"

typedef struct fc_mc_codec fc_mc_codec_t;
typedef struct fc_mc_format fc_mc_format_t;
typedef int32_t fc_mc_status_t;

typedef struct {
    long offset;
    size_t size;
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
typedef fc_mc_status_t (*fc_mc_format_set_string_fn)(fc_mc_format_t *format,
                                                     const char *key,
                                                     const char *value);
typedef fc_mc_status_t (*fc_mc_format_set_int32_fn)(fc_mc_format_t *format,
                                                    const char *key,
                                                    int32_t value);
typedef fc_mc_status_t (*fc_mc_format_set_buffer_fn)(fc_mc_format_t *format,
                                                     const char *key,
                                                     const void *data,
                                                     size_t size);
/* The NDK returns bool here. Reading it through int works on the
   Android ABIs because the result comes back in the low bits of the
   same return register. */
typedef int (*fc_mc_format_get_int32_fn)(const fc_mc_format_t *format,
                                         const char *key, int32_t *out);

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
    return 1;
}

/* ------------------------------------------------------------------ */
/* SPS dimension extractor. Local copy of the smallest reader that    */
/* reaches pic_width_in_mbs and pic_height_in_map_units. It stops     */
/* after the crop fields. Interlaced pictures are rejected.           */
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
                          uint32_t *height_out)
{
    static const uint8_t high_profiles[] = {
        100u, 110u, 122u, 244u, 44u, 83u, 86u,
        118u, 128u, 138u, 139u, 134u, 135u, 144u,
    };
    uint8_t *rbsp = NULL;
    fc_mc_br_t br;
    size_t skip = 0u;
    size_t src_len;
    size_t out_len = 0u;
    size_t i;
    int zeros = 0;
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
    if (nal == NULL || len == 0u || len > ((size_t)-1) / 8u) {
        return 0;
    }
    if (len >= 2u && (nal[0] & 0x80u) == 0u && (nal[0] & 31u) == 7u) {
        skip = 1u;
    }
    src_len = len - skip;
    rbsp = (uint8_t *)fc_mem_alloc(NULL, src_len);
    if (rbsp == NULL) {
        return 0;
    }
    for (i = 0u; i < src_len; i++) {
        uint8_t byte = nal[skip + i];
        if (zeros >= 2 && byte == 3u) {
            zeros = 0;
            continue;
        }
        rbsp[out_len++] = byte;
        zeros = byte == 0u ? zeros + 1 : 0;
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

done:
    fc_mem_free(NULL, rbsp);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Parameter sets and sample conversion.                              */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *sps;
    size_t sps_len;
    const uint8_t *pps;
    size_t pps_len;
    int length_size;
    int sps_has_header;
    int pps_has_header;
} fc_mc_params_t;

static int fc_mc_nal_has_header(const uint8_t *data, size_t len, int type)
{
    return len > 0u && (data[0] & 0x80u) == 0u &&
           (int)(data[0] & 31u) == type;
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

static int fc_mc_annexb_find(const uint8_t *data, size_t len, int type,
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

        if (nal >= len) {
            return 0;
        }
        has_next = fc_mc_find_start(data, len, nal, &next_start);
        end = has_next ? next_start : len;
        if (has_next && end > nal && data[end - 1u] == 0u) {
            end--;
        }
        if ((int)(data[nal] & 31u) == type && end > nal) {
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

static fc_status_t fc_mc_find_params(const uint8_t *data, size_t len,
                                     const uint8_t *cp, size_t cp_len,
                                     fc_mc_params_t *params)
{
    const uint8_t *sps = NULL;
    const uint8_t *pps = NULL;
    size_t sps_len = 0u;
    size_t pps_len = 0u;
    size_t pos = 0u;

    memset(params, 0, sizeof(*params));
    params->length_size = 4;
    if (cp != NULL && cp_len >= 7u && cp[0] == 1u) {
        return fc_mc_params_from_avcc(cp, cp_len, params);
    }
    if (cp != NULL && cp_len > 0u &&
        fc_mc_annexb_find(cp, cp_len, 7, &sps, &sps_len) &&
        fc_mc_annexb_find(cp, cp_len, 8, &pps, &pps_len)) {
        params->sps = sps;
        params->sps_len = sps_len;
        params->pps = pps;
        params->pps_len = pps_len;
        params->sps_has_header = 1;
        params->pps_has_header = 1;
        return FC_OK;
    }
    if (fc_mc_is_annexb(data, len) &&
        fc_mc_annexb_find(data, len, 7, &sps, &sps_len) &&
        fc_mc_annexb_find(data, len, 8, &pps, &pps_len)) {
        params->sps = sps;
        params->sps_len = sps_len;
        params->pps = pps;
        params->pps_len = pps_len;
        params->sps_has_header = 1;
        params->pps_has_header = 1;
        return FC_OK;
    }
    if (!fc_mc_is_annexb(data, len)) {
        while (pos < len) {
            uint32_t nal_len;

            if (len - pos < (size_t)params->length_size) {
                return FC_ERR_INVALID_FORMAT;
            }
            nal_len = fc_mc_read_length(data + pos, params->length_size);
            pos += (size_t)params->length_size;
            if (nal_len == 0u || (size_t)nal_len > len - pos ||
                (data[pos] & 0x80u) != 0u) {
                return FC_ERR_INVALID_FORMAT;
            }
            if (params->sps == NULL && (data[pos] & 31u) == 7u) {
                params->sps = data + pos;
                params->sps_len = (size_t)nal_len;
                params->sps_has_header = 1;
            } else if (params->pps == NULL && (data[pos] & 31u) == 8u) {
                params->pps = data + pos;
                params->pps_len = (size_t)nal_len;
                params->pps_has_header = 1;
            }
            pos += (size_t)nal_len;
        }
        if (params->sps != NULL && params->pps != NULL) {
            return FC_OK;
        }
    }
    return FC_ERR_UNSUPPORTED;
}

static void fc_mc_append_annexb(uint8_t *dst, size_t *offset,
                                const uint8_t *nal, size_t len,
                                int has_header, uint8_t synth_header)
{
    size_t at = *offset;

    dst[at] = 0u;
    dst[at + 1u] = 0u;
    dst[at + 2u] = 0u;
    dst[at + 3u] = 1u;
    at += 4u;
    if (!has_header) {
        dst[at++] = synth_header;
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
            (data[pos] & 0x80u) != 0u) {
            return FC_ERR_INVALID_FORMAT;
        }
        if ((data[pos] & 31u) == 7u) {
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
    if (!has_sps) {
        total += 4u + params->sps_len +
                 (size_t)(params->sps_has_header ? 0 : 1);
    }
    if (!has_pps) {
        total += 4u + params->pps_len +
                 (size_t)(params->pps_has_header ? 0 : 1);
    }
    if (total == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    buffer = (uint8_t *)fc_mem_alloc(NULL, total);
    if (buffer == NULL) {
        return FC_ERR_OOM;
    }
    if (!has_sps) {
        fc_mc_append_annexb(buffer, &offset, params->sps, params->sps_len,
                            params->sps_has_header, 0x67u);
    }
    if (!has_pps) {
        fc_mc_append_annexb(buffer, &offset, params->pps, params->pps_len,
                            params->pps_has_header, 0x68u);
    }
    pos = 0u;
    while (pos < len) {
        uint32_t nal_len = fc_mc_read_length(data + pos,
                                             params->length_size);

        pos += (size_t)params->length_size;
        fc_mc_append_annexb(buffer, &offset, data + pos, (size_t)nal_len,
                            1, 0u);
        pos += (size_t)nal_len;
    }
    *out_data = buffer;
    *out_len = offset;
    *owned = buffer;
    return FC_OK;
}

static fc_status_t fc_mc_build_csd(const uint8_t *nal, size_t len,
                                   int has_header, uint8_t synth_header,
                                   uint8_t **out)
{
    size_t total = 4u + len + (size_t)(has_header ? 0 : 1);
    uint8_t *buffer = NULL;
    size_t offset = 0u;

    *out = NULL;
    buffer = (uint8_t *)fc_mem_alloc(NULL, total);
    if (buffer == NULL) {
        return FC_ERR_OOM;
    }
    fc_mc_append_annexb(buffer, &offset, nal, len, has_header, synth_header);
    *out = buffer;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Output copy. MediaCodec byte buffers with a flexible colour       */
/* format lay out planar YUV 4:2:0 planes. Stride and slice height   */
/* come from the output format. Semiplanar output is rejected.       */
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

static fc_status_t fc_mc_copy_yuv(const uint8_t *buf, size_t avail,
                                  uint32_t width, uint32_t height,
                                  int32_t stride_value,
                                  int32_t slice_height_value,
                                  int32_t color_format, fc_image_t *image)
{
    size_t stride;
    size_t slice_height;
    size_t uv_stride;
    size_t uv_height;
    uint64_t needed;
    const uint8_t *y_plane;
    const uint8_t *u_plane;
    const uint8_t *v_plane;
    uint32_t x;
    uint32_t y;

    if (stride_value <= 0 || slice_height_value <= 0 ||
        (uint32_t)stride_value < width ||
        (uint32_t)slice_height_value < height) {
        return FC_ERR_UNSUPPORTED;
    }
    if (color_format == 21 || color_format == 2130706434) {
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
    for (y = 0u; y < height; y++) {
        uint8_t *dst = image->data + (size_t)y * image->stride;
        const uint8_t *y_row = y_plane + (size_t)y * stride;
        const uint8_t *u_row = u_plane + (size_t)(y / 2u) * uv_stride;
        const uint8_t *v_row = v_plane + (size_t)(y / 2u) * uv_stride;

        for (x = 0u; x < width; x++) {
            int luma = (int)y_row[x] - 16;
            int cb = (int)u_row[x / 2u] - 128;
            int cr = (int)v_row[x / 2u] - 128;
            uint8_t *pixel = dst + (size_t)x * 3u;

            pixel[0] = fc_mc_clip8((298 * luma + 409 * cr + 128) >> 8);
            pixel[1] = fc_mc_clip8((298 * luma - 100 * cb - 208 * cr + 128) >> 8);
            pixel[2] = fc_mc_clip8((298 * luma + 516 * cb + 128) >> 8);
        }
    }
    return FC_OK;
}

static long fc_mc_dequeue_input(const fc_mc_api_t *api, fc_mc_codec_t *codec)
{
    int tries;

    for (tries = 0; tries < 100; tries++) {
        long index = api->dequeue_input(codec, 0);

        if (index >= 0) {
            return index;
        }
        if (index != -1) {
            return -1;
        }
        (void)sched_yield();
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
    fc_image_t *image = NULL;
    fc_status_t status = FC_ERR_UNSUPPORTED;
    uint32_t width = 0u;
    uint32_t height = 0u;
    long input_index = -1;
    long output_index = -1;
    int started = 0;
    int tries;
    size_t input_capacity = 0u;
    uint8_t *input_buffer = NULL;
    uint8_t *output_buffer = NULL;
    size_t output_capacity = 0u;
    size_t output_offset = 0u;
    int32_t stride_value = 0;
    int32_t slice_height_value = 0;
    int32_t color_format = 19;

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

    status = fc_mc_find_params(data, len, codec_private, cp_len, &params);
    if (status != FC_OK) {
        return status;
    }
    if (!fc_mc_sps_dims(params.sps, params.sps_len, &width, &height)) {
        return FC_ERR_UNSUPPORTED;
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
    codec = api.create_decoder("video/avc");
    if (codec == NULL) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    format = api.format_new();
    if (format == NULL) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    status = fc_mc_build_csd(params.sps, params.sps_len,
                             params.sps_has_header, 0x67u, &csd0);
    if (status != FC_OK) {
        goto done;
    }
    status = fc_mc_build_csd(params.pps, params.pps_len,
                             params.pps_has_header, 0x68u, &csd1);
    if (status != FC_OK) {
        goto done;
    }
    if (api.format_set_string(format, "mime", "video/avc") != 0 ||
        api.format_set_int32(format, "width", (int32_t)width) != 0 ||
        api.format_set_int32(format, "height", (int32_t)height) != 0 ||
        api.format_set_buffer(format, "csd-0", csd0,
                              4u + params.sps_len +
                                  (size_t)(params.sps_has_header ? 0 : 1)) != 0 ||
        api.format_set_buffer(format, "csd-1", csd1,
                              4u + params.pps_len +
                                  (size_t)(params.pps_has_header ? 0 : 1)) != 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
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

    input_index = fc_mc_dequeue_input(&api, codec);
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
    input_index = fc_mc_dequeue_input(&api, codec);
    if (input_index >= 0) {
        /* Best effort end of stream marker so a decoder that waits
           for flush still produces the frame. Failure is ignored. */
        (void)api.queue_input(codec, (size_t)input_index, 0, 0u, 0, 4u);
        input_index = -1;
    }

    for (tries = 0; tries < 1000; tries++) {
        long result;

        memset(&info, 0, sizeof(info));
        result = api.dequeue_output(codec, &info, 0);
        if (result >= 0) {
            output_index = result;
            break;
        }
        if (result != -1 && result != -2) {
            break;
        }
        (void)sched_yield();
    }
    if (output_index < 0) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    output_buffer = api.get_output_buffer(codec, (size_t)output_index,
                                          &output_capacity);
    if (output_buffer == NULL || info.offset < 0 ||
        (uint64_t)info.offset > (uint64_t)output_capacity) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    output_offset = (size_t)info.offset;
    output_format = api.get_output_format(codec);
    if (output_format == NULL ||
        !api.format_get_int32(output_format, "stride", &stride_value)) {
        status = FC_ERR_UNSUPPORTED;
        goto done;
    }
    if (!api.format_get_int32(output_format, "slice-height",
                              &slice_height_value)) {
        slice_height_value = (int32_t)height;
    }
    if (!api.format_get_int32(output_format, "color-format",
                              &color_format)) {
        color_format = 19;
    }
    status = fc_image_create(width, height, FC_PIXFMT_RGB24, &image);
    if (status != FC_OK) {
        goto done;
    }
    status = fc_mc_copy_yuv(output_buffer + output_offset,
                            output_capacity - output_offset, width, height,
                            stride_value, slice_height_value, color_format,
                            image);
    if (status != FC_OK) {
        goto done;
    }
    *out = image;
    image = NULL;
    status = FC_OK;

done:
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
    (void)len;
    (void)codec_private;
    (void)cp_len;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    return FC_ERR_UNSUPPORTED;
}

#endif
