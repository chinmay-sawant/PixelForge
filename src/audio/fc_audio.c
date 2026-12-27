#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

size_t fc_audio_bytes_per_sample(fc_audio_format_t format)
{
    switch (format) {
    case FC_AUDIO_FMT_U8:
        return 1;
    case FC_AUDIO_FMT_S16:
        return 2;
    case FC_AUDIO_FMT_S24:
        return 3;
    case FC_AUDIO_FMT_S32:
    case FC_AUDIO_FMT_F32:
        return 4;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return 0;
    }
}

int fc_audio_bits_per_sample(fc_audio_format_t format)
{
    switch (format) {
    case FC_AUDIO_FMT_U8:
        return 8;
    case FC_AUDIO_FMT_S16:
        return 16;
    case FC_AUDIO_FMT_S24:
        return 24;
    case FC_AUDIO_FMT_S32:
    case FC_AUDIO_FMT_F32:
        return 32;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return 0;
    }
}

void fc_audio_metadata_init(fc_audio_metadata_t *meta)
{
    if (meta == NULL) {
        return;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(meta, 0, sizeof(*meta));
}

static double fc_audio_clamp_double(double value, double lo, double hi)
{
    if (value < lo) {
        return lo;
    }
    if (value > hi) {
        return hi;
    }
    return value;
}

static uint16_t fc_audio_load_u16le(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t fc_audio_load_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void fc_audio_store_u16le(uint8_t *p, uint16_t value)
{
    uint32_t u = (uint32_t)value;

    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)((u >> 8) & 0xFFu);
}

static void fc_audio_store_u32le(uint8_t *p, uint32_t u)
{
    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)((u >> 8) & 0xFFu);
    p[2] = (uint8_t)((u >> 16) & 0xFFu);
    p[3] = (uint8_t)((u >> 24) & 0xFFu);
}

fc_status_t fc_audio_create(uint32_t sample_rate, uint32_t channels, fc_audio_format_t format,
                            uint64_t frames, fc_audio_buffer_t **out)
{
    size_t bps = 0;
    size_t total = 0;
    fc_audio_buffer_t *buf = NULL;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (sample_rate == 0 || sample_rate > FC_AUDIO_MAX_SAMPLE_RATE) {
        return FC_ERR_INVALID_ARG;
    }
    if (channels == 0 || channels > FC_AUDIO_MAX_CHANNELS) {
        return FC_ERR_INVALID_ARG;
    }
    bps = fc_audio_bytes_per_sample(format);
    if (bps == 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (frames > FC_AUDIO_MAX_FRAMES) {
        return FC_ERR_INVALID_ARG;
    }
    /* frames <= FC_AUDIO_MAX_FRAMES (2^28), so the cast cannot truncate
       any size_t of 32 bits or wider; the checked multiply then guards
       the full frames*channels*bps product (e.g. 64-bit data on a
       32-bit size_t). */
    st = fc_checked_mul_size3((size_t)frames, (size_t)channels, bps, &total);
    if (st != FC_OK) {
        return st;
    }
    buf = (fc_audio_buffer_t *)fc_mem_calloc(NULL, 1, sizeof(*buf));
    if (buf == NULL) {
        return FC_ERR_OOM;
    }
    if (total > 0) {
        buf->data = (uint8_t *)fc_mem_calloc(NULL, 1, total);
        if (buf->data == NULL) {
            fc_mem_free(NULL, buf);
            return FC_ERR_OOM;
        }
    }
    buf->sample_rate = sample_rate;
    buf->channels = channels;
    buf->frames = frames;
    buf->format = format;
    buf->data_size = total;
    *out = buf;
    return FC_OK;
}

void fc_audio_destroy(fc_audio_buffer_t *buf)
{
    if (buf == NULL) {
        return;
    }
    fc_mem_free(NULL, buf->data);
    fc_mem_free(NULL, buf);
}

fc_status_t fc_audio_clone(const fc_audio_buffer_t *src, fc_audio_buffer_t **out)
{
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (src == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (src->data == NULL && src->data_size > 0) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_audio_create(src->sample_rate, src->channels, src->format, src->frames, out);
    if (st != FC_OK) {
        return st;
    }
    if (src->data != NULL && src->data_size > 0 && (*out)->data != NULL) {
        size_t n = (src->data_size < (*out)->data_size) ? src->data_size : (*out)->data_size;

        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy((*out)->data, src->data, n);
    }
    return FC_OK;
}

fc_status_t fc_audio_get_info(const fc_audio_buffer_t *buf, fc_audio_info_t *out)
{
    if (buf == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    out->sample_rate = buf->sample_rate;
    out->channels = buf->channels;
    out->frames = buf->frames;
    out->format = buf->format;
    out->bits_per_sample = fc_audio_bits_per_sample(buf->format);
    out->duration_seconds =
        (buf->sample_rate != 0) ? (double)buf->frames / (double)buf->sample_rate : 0.0;
    return FC_OK;
}

static fc_status_t fc_audio_sample_ptr(const fc_audio_buffer_t *buf, uint64_t frame,
                                       uint32_t channel, uint8_t **out_ptr)
{
    size_t bps = 0;
    size_t base = 0;
    size_t chan_off = 0;
    size_t offset = 0;
    fc_status_t st = FC_OK;

    if (buf == NULL || out_ptr == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (frame >= buf->frames || channel >= buf->channels) {
        return FC_ERR_BOUNDS;
    }
    if (buf->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    bps = fc_audio_bytes_per_sample(buf->format);
    if (bps == 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (frame > (uint64_t)SIZE_MAX) {
        return FC_ERR_OVERFLOW;
    }
    st = fc_checked_mul_size3((size_t)frame, (size_t)buf->channels, bps, &base);
    if (st != FC_OK) {
        return st;
    }
    st = fc_checked_mul_size((size_t)channel, bps, &chan_off);
    if (st != FC_OK) {
        return st;
    }
    st = fc_checked_add_size(base, chan_off, &offset);
    if (st != FC_OK) {
        return st;
    }
    *out_ptr = buf->data + offset;
    return FC_OK;
}

fc_status_t fc_audio_get_sample_f32(const fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel,
                                    float *out)
{
    uint8_t *p = NULL;
    uint32_t u = 0;
    int32_t v32 = 0;
    int64_t v64 = 0;
    float f = 0.0f;
    fc_status_t st = FC_OK;

    if (buf == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_audio_sample_ptr(buf, frame, channel, &p);
    if (st != FC_OK) {
        return st;
    }
    switch (buf->format) {
    case FC_AUDIO_FMT_U8:
        *out = ((float)p[0] - 128.0f) / 128.0f;
        break;
    case FC_AUDIO_FMT_S16:
        u = (uint32_t)fc_audio_load_u16le(p);
        v32 = (u >= 32768u) ? (int32_t)u - 65536 : (int32_t)u;
        *out = (float)v32 / 32768.0f;
        break;
    case FC_AUDIO_FMT_S24:
        u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
        v32 = (u >= 8388608u) ? (int32_t)u - 16777216 : (int32_t)u;
        *out = (float)v32 / 8388608.0f;
        break;
    case FC_AUDIO_FMT_S32:
        u = fc_audio_load_u32le(p);
        v64 = (u >= 2147483648u) ? (int64_t)u - 4294967296ll : (int64_t)u;
        *out = (float)v64 / 2147483648.0f;
        break;
    case FC_AUDIO_FMT_F32:
        u = fc_audio_load_u32le(p);
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(&f, &u, sizeof(f));
        *out = f;
        break;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return FC_ERR_INVALID_ARG;
    }
    return FC_OK;
}

fc_status_t fc_audio_set_sample_f32(fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel,
                                    float value)
{
    uint8_t *p = NULL;
    uint32_t u = 0;
    float clamped = value;
    double d = 0.0;
    double r = 0.0;
    fc_status_t st = FC_OK;

    if (buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_audio_sample_ptr(buf, frame, channel, &p);
    if (st != FC_OK) {
        return st;
    }
    if (isnan((double)value)) {
        return FC_ERR_INVALID_ARG;
    }
    if (clamped > 1.0f) {
        clamped = 1.0f;
    } else if (clamped < -1.0f) {
        clamped = -1.0f;
    }
    d = (double)clamped;
    switch (buf->format) {
    case FC_AUDIO_FMT_U8:
        r = fc_audio_clamp_double(round(d * 128.0) + 128.0, 0.0, 255.0);
        p[0] = (uint8_t)(uint32_t)r;
        break;
    case FC_AUDIO_FMT_S16:
        r = fc_audio_clamp_double(round(d * 32768.0), -32768.0, 32767.0);
        fc_audio_store_u16le(p, (uint16_t)(uint32_t)(int32_t)r);
        break;
    case FC_AUDIO_FMT_S24:
        r = fc_audio_clamp_double(round(d * 8388608.0), -8388608.0, 8388607.0);
        u = (uint32_t)(int32_t)r;
        p[0] = (uint8_t)(u & 0xFFu);
        p[1] = (uint8_t)((u >> 8) & 0xFFu);
        p[2] = (uint8_t)((u >> 16) & 0xFFu);
        break;
    case FC_AUDIO_FMT_S32:
        /* d is already clamped to [-1, 1], so d * 2^31 stays within
           [-2147483648, 2147483648] as a double; round in double and
           clamp before narrowing to int32, avoiding any overflow. */
        r = fc_audio_clamp_double(round(d * 2147483648.0), -2147483648.0, 2147483647.0);
        fc_audio_store_u32le(p, (uint32_t)(int32_t)r);
        break;
    case FC_AUDIO_FMT_F32:
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(&u, &clamped, sizeof(u));
        fc_audio_store_u32le(p, u);
        break;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return FC_ERR_INVALID_ARG;
    }
    return FC_OK;
}

fc_status_t fc_audio_convert(const fc_audio_buffer_t *src, fc_audio_format_t format,
                             fc_audio_buffer_t **out)
{
    fc_audio_buffer_t *dst = NULL;
    fc_status_t st = FC_OK;
    uint64_t frame = 0;
    uint32_t channel = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (src == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_audio_bytes_per_sample(format) == 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (format == src->format) {
        return fc_audio_clone(src, out);
    }
    st = fc_audio_create(src->sample_rate, src->channels, format, src->frames, &dst);
    if (st != FC_OK) {
        return st;
    }
    for (frame = 0; frame < src->frames; frame++) {
        for (channel = 0; channel < src->channels; channel++) {
            float v = 0.0f;

            st = fc_audio_get_sample_f32(src, frame, channel, &v);
            if (st == FC_OK) {
                st = fc_audio_set_sample_f32(dst, frame, channel, v);
            }
            if (st != FC_OK) {
                fc_audio_destroy(dst);
                return st;
            }
        }
    }
    *out = dst;
    return FC_OK;
}
