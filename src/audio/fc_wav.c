#include "framecore/fc_wav.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include <stdint.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_checked.h"

/* Decoding choices (documented per task):
   - A data chunk whose size is not a multiple of blockAlign is
     FC_ERR_INVALID_FORMAT (not truncated).
   - A blockAlign field that differs from channels * bytes-per-sample is
     FC_ERR_INVALID_FORMAT; byteRate is ignored entirely.
   - Truncated chunk headers and chunk payloads past the end of the buffer
     are FC_ERR_TRUNCATED; a missing fmt or data chunk is
     FC_ERR_INVALID_FORMAT; bad RIFF/WAVE magic is FC_ERR_INVALID_FORMAT,
     while RF64 and big-endian RIFX are FC_ERR_UNSUPPORTED.
   - The RIFF size field does not bound the walk (streaming writers leave
     placeholder values there); the actual buffer length is authoritative.
     Channel/sample-rate/frame-count validation mirrors fc_audio_create
     and returns its FC_ERR_INVALID_ARG. Unsupported format tags and bit
     depths are FC_ERR_UNSUPPORTED. The first fmt and first data chunk win;
     data before fmt is FC_ERR_INVALID_FORMAT. */

typedef struct {
    uint32_t sample_rate;
    uint32_t channels;
    fc_audio_format_t format;
    int bits_per_sample;
    uint32_t block_align; /* expected: channels * bytes per sample */
    int have_fmt;
    int have_data;
    size_t data_offset;
    size_t data_size; /* payload size of the first data chunk */
    uint64_t frames;
} wav_parsed_t;

static uint16_t wav_load_u16le(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t wav_load_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int wav_id_is(const uint8_t *p, const char id[4])
{
    return memcmp(p, id, 4) == 0;
}

static fc_status_t wav_parse_fmt(const uint8_t *payload, size_t size, wav_parsed_t *parsed)
{
    uint16_t tag = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t block_align_field = 0;
    uint16_t bits = 0;
    int is_float = 0;
    fc_audio_format_t format = FC_AUDIO_FMT_UNKNOWN;
    size_t bps = 0;
    uint32_t expected_block_align = 0;
    fc_status_t st = FC_OK;

    if (size < 16u) {
        return FC_ERR_INVALID_FORMAT;
    }
    tag = wav_load_u16le(payload);
    channels = wav_load_u16le(payload + 2);
    sample_rate = wav_load_u32le(payload + 4);
    /* payload + 8 is byteRate, deliberately ignored (see header comment). */
    block_align_field = wav_load_u16le(payload + 12);
    bits = wav_load_u16le(payload + 14);

    if (tag == 0xFFFEu) {
        /* WAVE_FORMAT_EXTENSIBLE: the SubFormat GUID's first two bytes at
           offset 24 hold the real format tag little-endian. */
        uint16_t subtag = 0;

        if (size < 40u) {
            return FC_ERR_INVALID_FORMAT;
        }
        subtag = wav_load_u16le(payload + 24);
        if (subtag == 1u) {
            is_float = 0;
        } else if (subtag == 3u) {
            is_float = 1;
        } else {
            return FC_ERR_UNSUPPORTED;
        }
    } else if (tag == 1u) {
        is_float = 0;
    } else if (tag == 3u) {
        is_float = 1;
    } else {
        return FC_ERR_UNSUPPORTED;
    }

    if (is_float) {
        if (bits != 32u) {
            return FC_ERR_UNSUPPORTED;
        }
        format = FC_AUDIO_FMT_F32;
    } else {
        switch (bits) {
        case 8u:
            format = FC_AUDIO_FMT_U8;
            break;
        case 16u:
            format = FC_AUDIO_FMT_S16;
            break;
        case 24u:
            format = FC_AUDIO_FMT_S24;
            break;
        case 32u:
            format = FC_AUDIO_FMT_S32;
            break;
        default:
            return FC_ERR_UNSUPPORTED;
        }
    }

    /* Mirror fc_audio_create validation so probe reports the same errors. */
    if (channels == 0u || channels > FC_AUDIO_MAX_CHANNELS) {
        return FC_ERR_INVALID_ARG;
    }
    if (sample_rate == 0u || sample_rate > FC_AUDIO_MAX_SAMPLE_RATE) {
        return FC_ERR_INVALID_ARG;
    }

    bps = fc_audio_bytes_per_sample(format);
    if (bps == 0) {
        return FC_ERR_INTERNAL;
    }
    st = fc_checked_mul_u32((uint32_t)channels, (uint32_t)bps, &expected_block_align);
    if (st != FC_OK) {
        return st;
    }
    if ((uint32_t)block_align_field != expected_block_align) {
        return FC_ERR_INVALID_FORMAT;
    }

    parsed->sample_rate = sample_rate;
    parsed->channels = (uint32_t)channels;
    parsed->format = format;
    parsed->bits_per_sample = (int)bits;
    parsed->block_align = expected_block_align;
    parsed->have_fmt = 1;
    return FC_OK;
}

static void wav_copy_info_string(char *dest, size_t dest_size, const uint8_t *src, size_t src_len)
{
    size_t effective = 0;
    size_t copy_len = 0;

    if (dest == NULL || dest_size == 0) {
        return;
    }
    while (effective < src_len && src[effective] != '\0') {
        effective++;
    }
    copy_len = (effective < dest_size - 1u) ? effective : dest_size - 1u;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dest, 0, dest_size);
    if (copy_len > 0 && src != NULL) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dest, src, copy_len);
    }
    dest[copy_len] = '\0';
}

static uint32_t wav_parse_year(const uint8_t *src, size_t src_len)
{
    size_t i = 0;
    size_t effective = 0;
    int negative = 0;
    int any_digit = 0;
    uint64_t value = 0;

    while (effective < src_len && src[effective] != '\0') {
        effective++;
    }
    while (i < effective && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) {
        i++;
    }
    if (i < effective && (src[i] == '+' || src[i] == '-')) {
        negative = (src[i] == '-');
        i++;
    }
    while (i < effective && src[i] >= '0' && src[i] <= '9') {
        any_digit = 1;
        if (value <= (uint64_t)UINT32_MAX) {
            value = value * 10u + (uint64_t)(src[i] - '0');
        }
        i++;
    }
    if (!any_digit || negative) {
        return 0;
    }
    if (value > (uint64_t)UINT32_MAX) {
        return UINT32_MAX;
    }
    return (uint32_t)value;
}

static void wav_parse_list_info(const uint8_t *payload, size_t size, fc_audio_metadata_t *meta)
{
    size_t pos = 0;
    size_t end = 0;

    if (meta == NULL || size < 4u) {
        return;
    }
    if (!wav_id_is(payload, "INFO")) {
        return;
    }
    pos = 4u;
    end = size;
    while (end - pos >= 8u) {
        const uint8_t *sub = payload + pos;
        uint32_t sub_size_u32 = wav_load_u32le(sub + 4);
        size_t sub_size = (size_t)sub_size_u32;
        const uint8_t *sub_payload = sub + 8;
        size_t advance = 0;

        if (sub_size > end - pos - 8u) {
            break; /* malformed subchunk: stop, keep what we have */
        }
        if (wav_id_is(sub, "INAM")) {
            wav_copy_info_string(meta->title, sizeof(meta->title), sub_payload, sub_size);
        } else if (wav_id_is(sub, "IART")) {
            wav_copy_info_string(meta->artist, sizeof(meta->artist), sub_payload, sub_size);
        } else if (wav_id_is(sub, "IPRD")) {
            wav_copy_info_string(meta->album, sizeof(meta->album), sub_payload, sub_size);
        } else if (wav_id_is(sub, "ICMT")) {
            wav_copy_info_string(meta->comment, sizeof(meta->comment), sub_payload, sub_size);
        } else if (wav_id_is(sub, "IYEAR")) {
            meta->year = wav_parse_year(sub_payload, sub_size);
        }
        if (fc_checked_add_size(8u, sub_size, &advance) != FC_OK) {
            break;
        }
        if ((sub_size & 1u) != 0u) {
            advance += 1u; /* cannot overflow: advance <= end-pos+1 <= size+1 */
        }
        if (advance > end - pos) {
            break; /* pad byte at the very end of the LIST payload */
        }
        pos += advance;
    }
}

static fc_status_t wav_parse(const uint8_t *data, size_t len, fc_audio_metadata_t *meta,
                             wav_parsed_t *parsed)
{
    size_t pos = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(parsed, 0, sizeof(*parsed));
    if (meta != NULL) {
        fc_audio_metadata_init(meta);
    }
    if (len < 4u) {
        return FC_ERR_TRUNCATED;
    }
    if (wav_id_is(data, "RF64")) {
        return FC_ERR_UNSUPPORTED;
    }
    if (wav_id_is(data, "RIFX")) {
        return FC_ERR_UNSUPPORTED;
    }
    if (!wav_id_is(data, "RIFF")) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (len < 12u) {
        return FC_ERR_TRUNCATED;
    }
    if (!wav_id_is(data + 8, "WAVE")) {
        return FC_ERR_INVALID_FORMAT;
    }

    pos = 12u;
    while (pos < len) {
        size_t remaining = len - pos;
        uint32_t chunk_size_u32 = 0;
        size_t chunk_size = 0;
        const uint8_t *payload = NULL;
        size_t advance = 0;

        if (remaining < 8u) {
            return FC_ERR_TRUNCATED;
        }
        chunk_size_u32 = wav_load_u32le(data + pos + 4);
        chunk_size = (size_t)chunk_size_u32;
        if (chunk_size > remaining - 8u) {
            return FC_ERR_TRUNCATED;
        }
        payload = data + pos + 8u;

        if (wav_id_is(data + pos, "fmt ")) {
            if (!parsed->have_fmt) {
                fc_status_t st = wav_parse_fmt(payload, chunk_size, parsed);
                if (st != FC_OK) {
                    return st;
                }
            }
        } else if (wav_id_is(data + pos, "data")) {
            if (!parsed->have_fmt) {
                return FC_ERR_INVALID_FORMAT;
            }
            if (!parsed->have_data) {
                parsed->have_data = 1;
                parsed->data_offset = pos + 8u;
                parsed->data_size = chunk_size;
            }
        } else if (wav_id_is(data + pos, "LIST")) {
            if (meta != NULL) {
                wav_parse_list_info(payload, chunk_size, meta);
            }
        }
        /* All other chunks (fact, bext, JUNK, ...) are skipped. */

        if (fc_checked_add_size(8u, chunk_size, &advance) != FC_OK) {
            return FC_ERR_OVERFLOW;
        }
        if ((chunk_size & 1u) != 0u) {
            if (fc_checked_add_size(advance, 1u, &advance) != FC_OK) {
                return FC_ERR_OVERFLOW;
            }
        }
        if (advance > remaining) {
            /* Odd-sized final chunk with its pad byte omitted at EOF. */
            break;
        }
        pos += advance;
    }

    if (!parsed->have_fmt) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (!parsed->have_data) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (parsed->block_align == 0u) {
        return FC_ERR_INTERNAL;
    }
    if (parsed->data_size % (size_t)parsed->block_align != 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    parsed->frames = (uint64_t)(parsed->data_size / (size_t)parsed->block_align);
    if (parsed->frames > (uint64_t)FC_AUDIO_MAX_FRAMES) {
        return FC_ERR_INVALID_ARG;
    }
    return FC_OK;
}

static fc_status_t wav_read_entire_file(const char *path, fc_buffer_t *buf)
{
    FILE *f = fopen(path, "rb");
    uint8_t chunk[8192];

    if (f == NULL) {
        return FC_ERR_NOT_FOUND;
    }
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        if (n > 0) {
            fc_status_t st = fc_buffer_append(buf, chunk, n);
            if (st != FC_OK) {
                fclose(f);
                return st;
            }
        }
        if (n < sizeof(chunk)) {
            if (ferror(f)) {
                fclose(f);
                return FC_ERR_IO;
            }
            break;
        }
    }
    if (fclose(f) != 0) {
        return FC_ERR_IO;
    }
    return FC_OK;
}

static fc_status_t wav_write_entire_file(const char *path, const uint8_t *data, size_t len)
{
    FILE *f = fopen(path, "wb");

    if (f == NULL) {
        return FC_ERR_IO;
    }
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f);
        return FC_ERR_IO;
    }
    if (fclose(f) != 0) {
        return FC_ERR_IO;
    }
    return FC_OK;
}

fc_status_t fc_wav_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)
{
    wav_parsed_t parsed;
    fc_audio_buffer_t *buf = NULL;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = wav_parse(data, len, NULL, &parsed);
    if (st != FC_OK) {
        return st;
    }
    st = fc_audio_create(parsed.sample_rate, parsed.channels, parsed.format, parsed.frames, &buf);
    if (st != FC_OK) {
        return st;
    }
    if (parsed.data_size > 0u) {
        if (buf == NULL || buf->data == NULL || buf->data_size != parsed.data_size) {
            fc_audio_destroy(buf);
            return FC_ERR_INTERNAL;
        }
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(buf->data, data + parsed.data_offset, parsed.data_size);
    }
    *out = buf;
    return FC_OK;
}

fc_status_t fc_wav_decode_file(const char *path, fc_audio_buffer_t **out)
{
    fc_buffer_t buf;
    fc_status_t st = FC_OK;

    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    fc_buffer_init(&buf);
    st = wav_read_entire_file(path, &buf);
    if (st == FC_OK) {
        st = fc_wav_decode(buf.data, buf.len, out);
    }
    fc_buffer_free(&buf);
    return st;
}

fc_status_t fc_wav_encode(const fc_audio_buffer_t *buf, fc_buffer_t *out)
{
    size_t bps = 0;
    size_t expected = 0;
    uint16_t tag = 1u;
    uint32_t block_align = 0;
    uint32_t byte_rate = 0;
    uint64_t riff_size64 = 0;
    uint32_t riff_size = 0;
    size_t pad = 0;
    fc_status_t st = FC_OK;

    if (buf == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    bps = fc_audio_bytes_per_sample(buf->format);
    if (bps == 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->channels == 0u || buf->channels > FC_AUDIO_MAX_CHANNELS) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->sample_rate == 0u || buf->sample_rate > FC_AUDIO_MAX_SAMPLE_RATE) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->frames > (uint64_t)FC_AUDIO_MAX_FRAMES) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_checked_mul_size3((size_t)buf->frames, (size_t)buf->channels, bps, &expected);
    if (st != FC_OK) {
        return st;
    }
    if (buf->data_size != expected) {
        return FC_ERR_INVALID_ARG;
    }
    if (expected > 0u && buf->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    pad = expected & 1u;
    riff_size64 = 36ull + (uint64_t)expected + (uint64_t)pad;
    if (riff_size64 > (uint64_t)UINT32_MAX) {
        return FC_ERR_OVERFLOW;
    }
    riff_size = (uint32_t)riff_size64;
    st = fc_checked_mul_u32(buf->channels, (uint32_t)bps, &block_align);
    if (st != FC_OK) {
        return st;
    }
    st = fc_checked_mul_u32(buf->sample_rate, block_align, &byte_rate);
    if (st != FC_OK) {
        return st;
    }
    tag = (buf->format == FC_AUDIO_FMT_F32) ? 3u : 1u;

    st = fc_buffer_append(out, "RIFF", 4u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(out, riff_size);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append(out, "WAVE", 4u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append(out, "fmt ", 4u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(out, 16u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u16le(out, tag);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u16le(out, (uint16_t)buf->channels);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(out, buf->sample_rate);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(out, byte_rate);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u16le(out, (uint16_t)block_align);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u16le(out, (uint16_t)fc_audio_bits_per_sample(buf->format));
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append(out, "data", 4u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(out, (uint32_t)expected);
    if (st != FC_OK) {
        return st;
    }
    if (expected > 0u) {
        st = fc_buffer_append(out, buf->data, expected);
        if (st != FC_OK) {
            return st;
        }
    }
    if (pad != 0u) {
        st = fc_buffer_append_u8(out, 0u);
        if (st != FC_OK) {
            return st;
        }
    }
    return FC_OK;
}

fc_status_t fc_wav_encode_file(const fc_audio_buffer_t *buf, const char *path)
{
    fc_buffer_t out;
    fc_status_t st = FC_OK;

    if (buf == NULL || path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_init(&out);
    st = fc_wav_encode(buf, &out);
    if (st == FC_OK) {
        st = wav_write_entire_file(path, out.data, out.len);
    }
    fc_buffer_free(&out);
    return st;
}

fc_status_t fc_wav_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                         fc_audio_metadata_t *meta)
{
    wav_parsed_t parsed;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    if (meta != NULL) {
        fc_audio_metadata_init(meta);
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = wav_parse(data, len, meta, &parsed);
    if (st != FC_OK) {
        return st;
    }
    out->sample_rate = parsed.sample_rate;
    out->channels = parsed.channels;
    out->frames = parsed.frames;
    out->format = parsed.format;
    out->bits_per_sample = parsed.bits_per_sample;
    out->duration_seconds =
        (parsed.sample_rate != 0u) ? (double)parsed.frames / (double)parsed.sample_rate : 0.0;
    return FC_OK;
}
