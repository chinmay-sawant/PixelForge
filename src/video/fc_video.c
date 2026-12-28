#include "fc_container_internal.h"
#include "framecore/fc_error.h"
#include "framecore/fc_video.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"

/* Public container/probe dispatch and the internal parsed-container model.
   Frame extraction, thumbnails and transcoding live elsewhere.

   Lifetime:
   - fc_container_open borrows the caller's buffer; the caller must keep it
     alive until fc_container_close.
   - fc_container_open_file owns a copy of the file bytes
     (container->data_owned), freed by fc_container_close.
   - fc_container_info copies codec_private pointers that stay valid while
     the container is open. fc_video_probe has no handle to attach that
     lifetime to, so its copied streams report codec_private == NULL;
     use fc_container_open + fc_container_info to read codec config. */

/* ------------------------------------------------------------------ */
/* Internal parsed-container model                                    */
/* ------------------------------------------------------------------ */

void fc_parsed_container_init(fc_parsed_container_t *parsed)
{
    if (parsed == NULL) {
        return;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(parsed, 0, sizeof(*parsed));
}

void fc_parsed_container_free(fc_parsed_container_t *parsed)
{
    uint32_t i = 0;

    if (parsed == NULL) {
        return;
    }
    for (i = 0; i < FC_VIDEO_MAX_STREAMS; i++) {
        fc_mem_free(NULL, parsed->streams[i].samples);
        fc_mem_free(NULL, parsed->streams[i].codec_private_owned);
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(parsed, 0, sizeof(*parsed));
}

fc_status_t fc_parsed_add_sample(fc_parsed_container_t *parsed, uint32_t stream_index,
                                 uint64_t offset, uint32_t size, int64_t pts_us, int64_t dts_us,
                                 int is_keyframe)
{
    fc_parsed_stream_t *stream = NULL;
    fc_sample_entry_t *entry = NULL;
    size_t new_capacity = 0;
    size_t new_bytes = 0;
    fc_sample_entry_t *grown = NULL;

    if (parsed == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (stream_index >= FC_VIDEO_MAX_STREAMS) {
        return FC_ERR_BOUNDS;
    }
    /* Global sample ceiling: laced frames can be zero-size, so a tiny
       corrupt file must not expand into an unbounded sample table.
       1M entries bound the table to roughly 40 MB regardless of input. */
    {
        uint32_t total = 0;
        uint32_t i = 0;
        for (i = 0; i < FC_VIDEO_MAX_STREAMS; i++) {
            total += (uint32_t)parsed->streams[i].sample_count;
        }
        if (total >= 1000000u) {
            return FC_ERR_OVERFLOW;
        }
    }
    stream = &parsed->streams[stream_index];

    if (stream->sample_count == stream->sample_capacity) {
        if (stream->sample_capacity == 0u) {
            new_capacity = 16u;
        } else {
            if (fc_checked_mul_size(stream->sample_capacity, 2u, &new_capacity) != FC_OK) {
                return FC_ERR_OVERFLOW;
            }
        }
        if (new_capacity <= stream->sample_capacity) {
            return FC_ERR_OVERFLOW;
        }
        if (fc_checked_mul_size(new_capacity, sizeof(fc_sample_entry_t), &new_bytes) != FC_OK) {
            return FC_ERR_OVERFLOW;
        }
        grown = fc_mem_realloc(NULL, stream->samples, new_bytes);
        if (grown == NULL) {
            return FC_ERR_OOM;
        }
        stream->samples = grown;
        stream->sample_capacity = new_capacity;
    }

    entry = &stream->samples[stream->sample_count];
    entry->offset = offset;
    entry->size = size;
    entry->pts_us = pts_us;
    entry->dts_us = dts_us;
    entry->is_keyframe = (is_keyframe != 0) ? 1 : 0;
    stream->sample_count++;
    if (parsed->stream_count <= stream_index) {
        parsed->stream_count = stream_index + 1u;
    }
    return FC_OK;
}

fc_status_t fc_parsed_set_codec_private(fc_parsed_container_t *parsed, uint32_t stream_index,
                                        const uint8_t *data, size_t size)
{
    fc_parsed_stream_t *stream = NULL;
    uint8_t *copy = NULL;

    if (parsed == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (stream_index >= FC_VIDEO_MAX_STREAMS) {
        return FC_ERR_BOUNDS;
    }
    if (size > 0u && data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    stream = &parsed->streams[stream_index];

    if (size == 0u) {
        fc_mem_free(NULL, stream->codec_private_owned);
        stream->codec_private_owned = NULL;
        stream->info.codec_private = NULL;
        stream->info.codec_private_size = 0u;
        return FC_OK;
    }

    copy = fc_mem_alloc(NULL, size);
    if (copy == NULL) {
        return FC_ERR_OOM;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(copy, data, size);
    fc_mem_free(NULL, stream->codec_private_owned);
    stream->codec_private_owned = copy;
    stream->info.codec_private = copy;
    stream->info.codec_private_size = size;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Format sniffing and parsing dispatch                               */
/* ------------------------------------------------------------------ */

typedef enum {
    FC_CONTAINER_KIND_NONE = 0,
    FC_CONTAINER_KIND_MP4,
    FC_CONTAINER_KIND_MKV,
    FC_CONTAINER_KIND_AVI
} fc_container_kind_t;

static fc_container_kind_t fc_video_sniff(const uint8_t *data, size_t len)
{
    static const uint8_t kMatroskaMagic[4] = {0x1Au, 0x45u, 0xDFu, 0xA3u};

    if (data == NULL || len < 4u) {
        return FC_CONTAINER_KIND_NONE;
    }
    if (memcmp(data, kMatroskaMagic, sizeof(kMatroskaMagic)) == 0) {
        return FC_CONTAINER_KIND_MKV;
    }
    if (len >= 12u && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "AVI ", 4) == 0) {
        return FC_CONTAINER_KIND_AVI;
    }
    if (len >= 8u && (memcmp(data + 4, "ftyp", 4) == 0 || memcmp(data + 4, "moov", 4) == 0 ||
                      memcmp(data + 4, "mdat", 4) == 0 || memcmp(data + 4, "free", 4) == 0 ||
                      memcmp(data + 4, "skip", 4) == 0)) {
        return FC_CONTAINER_KIND_MP4;
    }
    return FC_CONTAINER_KIND_NONE;
}

/* Parses into `parsed`, which the caller must have initialized with
   fc_parsed_container_init. On failure the caller owns any partial
   contents and must call fc_parsed_container_free. */
static fc_status_t fc_video_parse_any(const uint8_t *data, size_t len,
                                      fc_parsed_container_t *parsed)
{
    fc_container_kind_t kind = FC_CONTAINER_KIND_NONE;

    if (parsed == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    kind = fc_video_sniff(data, len);
    switch (kind) {
    case FC_CONTAINER_KIND_MKV:
        return fc_mkv_parse_container(data, len, parsed);
    case FC_CONTAINER_KIND_AVI:
        return fc_avi_parse_container(data, len, parsed);
    case FC_CONTAINER_KIND_MP4:
        return fc_mp4_parse_container(data, len, parsed);
    case FC_CONTAINER_KIND_NONE:
    default:
        if (len < 4u) {
            return FC_ERR_TRUNCATED;
        }
        return FC_ERR_INVALID_FORMAT;
    }
}

/* Copies the public view of a parsed container. stream_count is truncated
   to FC_VIDEO_MAX_STREAMS: the parsed model only has room for that many
   streams, but a parser could report more, and the public struct cannot
   hold them. When keep_codec_private is 0 the codec_private pointers are
   cleared because the backing store dies with the temporary parsed copy. */
static void fc_video_parsed_to_info(const fc_parsed_container_t *parsed, int keep_codec_private,
                                    fc_video_info_t *out)
{
    uint32_t count = 0;
    uint32_t i = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    count = parsed->stream_count;
    if (count > FC_VIDEO_MAX_STREAMS) {
        count = FC_VIDEO_MAX_STREAMS;
    }
    out->stream_count = count;
    out->duration_us = parsed->duration_us;
    for (i = 0; i < count; i++) {
        out->streams[i] = parsed->streams[i].info;
        if (!keep_codec_private) {
            out->streams[i].codec_private = NULL;
            out->streams[i].codec_private_size = 0u;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Public probe / container API                                       */
/* ------------------------------------------------------------------ */

fc_status_t fc_video_probe(const uint8_t *data, size_t len, fc_video_info_t *out)
{
    fc_parsed_container_t parsed;
    fc_status_t st = FC_OK;

    if (data == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_parsed_container_init(&parsed);
    st = fc_video_parse_any(data, len, &parsed);
    if (st != FC_OK) {
        fc_parsed_container_free(&parsed);
        return st;
    }
    fc_video_parsed_to_info(&parsed, 0, out);
    fc_parsed_container_free(&parsed);
    return FC_OK;
}

static fc_status_t fc_container_wrap(const uint8_t *data, size_t len, int data_owned,
                                     fc_container_t **out)
{
    fc_container_t *container = NULL;
    fc_status_t st = FC_OK;

    container = fc_mem_calloc(NULL, 1u, sizeof(*container));
    if (container == NULL) {
        /* Owned data transfers to wrap on entry, so freeing it here leaves
           exactly one owner on every failure path (see fc_container_open_file). */
        if (data_owned != 0) {
            fc_mem_free(NULL, (void *)data);
        }
        return FC_ERR_OOM;
    }
    container->data = data;
    container->len = len;
    container->data_owned = data_owned;
    fc_parsed_container_init(&container->parsed);

    st = fc_video_parse_any(data, len, &container->parsed);
    if (st != FC_OK) {
        fc_parsed_container_free(&container->parsed);
        if (data_owned != 0) {
            fc_mem_free(NULL, (void *)container->data);
        }
        fc_mem_free(NULL, container);
        return st;
    }
    *out = container;
    return FC_OK;
}

fc_status_t fc_container_open(const uint8_t *data, size_t len, fc_container_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    /* Borrowed: the caller must keep `data` alive until fc_container_close. */
    return fc_container_wrap(data, len, 0, out);
}

static fc_status_t fc_video_read_entire_file(const char *path, fc_buffer_t *buf)
{
    FILE *f = NULL;
    uint8_t chunk[8192];

    f = fopen(path, "rb");
    if (f == NULL) {
        return (errno == ENOENT) ? FC_ERR_NOT_FOUND : FC_ERR_IO;
    }
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        fc_status_t st = FC_OK;

        if (n > 0u) {
            st = fc_buffer_append(buf, chunk, n);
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

fc_status_t fc_container_open_file(const char *path, fc_container_t **out)
{
    fc_buffer_t buf;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_init(&buf);
    st = fc_video_read_entire_file(path, &buf);
    if (st != FC_OK) {
        fc_buffer_free(&buf);
        return st;
    }
    /* Owned: the buffer bytes move into the container (data_owned) and are
       freed by fc_container_close, so fc_buffer_free must not run here.
       fc_container_wrap frees them itself on any failure (allocation or
       parse), so the failure return below must not free them again. */
    st = fc_container_wrap(buf.data, buf.len, 1, out);
    if (st != FC_OK) {
        return st;
    }
    return FC_OK;
}

void fc_container_close(fc_container_t *container)
{
    if (container == NULL) {
        return;
    }
    fc_parsed_container_free(&container->parsed);
    if (container->data_owned != 0) {
        fc_mem_free(NULL, (void *)container->data);
    }
    fc_mem_free(NULL, container);
}

fc_status_t fc_container_info(const fc_container_t *container, fc_video_info_t *out)
{
    if (container == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_video_parsed_to_info(&container->parsed, 1, out);
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* A/V sync                                                           */
/* ------------------------------------------------------------------ */

void fc_av_sync_init(fc_av_sync_t *sync, int64_t audio_start_us, int64_t video_start_us)
{
    if (sync == NULL) {
        return;
    }
    sync->audio_start_us = audio_start_us;
    sync->video_start_us = video_start_us;
}

static fc_status_t fc_av_sync_checked_sub(int64_t a, int64_t b, int64_t *out)
{
    if (b < 0 && a > INT64_MAX + b) {
        return FC_ERR_OVERFLOW;
    }
    if (b > 0 && a < INT64_MIN + b) {
        return FC_ERR_OVERFLOW;
    }
    *out = a - b;
    return FC_OK;
}

static fc_status_t fc_av_sync_checked_add(int64_t a, int64_t b, int64_t *out)
{
    if (b > 0 && a > INT64_MAX - b) {
        return FC_ERR_OVERFLOW;
    }
    if (b < 0 && a < INT64_MIN - b) {
        return FC_ERR_OVERFLOW;
    }
    *out = a + b;
    return FC_OK;
}

/* audio_us = video_us - video_start_us + audio_start_us */
fc_status_t fc_av_sync_audio_time(const fc_av_sync_t *sync, int64_t video_us, int64_t *audio_us)
{
    int64_t delta = 0;
    fc_status_t st = FC_OK;

    if (sync == NULL || audio_us == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_av_sync_checked_sub(video_us, sync->video_start_us, &delta);
    if (st != FC_OK) {
        return st;
    }
    return fc_av_sync_checked_add(delta, sync->audio_start_us, audio_us);
}

/* video_us = audio_us - audio_start_us + video_start_us */
fc_status_t fc_av_sync_video_time(const fc_av_sync_t *sync, int64_t audio_us, int64_t *video_us)
{
    int64_t delta = 0;
    fc_status_t st = FC_OK;

    if (sync == NULL || video_us == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_av_sync_checked_sub(audio_us, sync->audio_start_us, &delta);
    if (st != FC_OK) {
        return st;
    }
    return fc_av_sync_checked_add(delta, sync->video_start_us, video_us);
}
