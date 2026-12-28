#include "fc_container_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_mkv_write.h"
#include "framecore/fc_video.h"

/* Matroska remuxer: copies video samples from a parsed MP4/MOV, Matroska/WebM
   or AVI container into a new Matroska file without re-encoding.
   EBML choices:
   - Element IDs are written at the width implied by the leading bit of the
     first ID byte (1-4 bytes).
   - Element sizes are vint-encoded at the minimal width whose value range
     fits the size without using the all-ones (unknown size) value; master
     sizes are computed by buffering the element content first.
   - Unsigned integer element data is minimal big-endian (0 -> one 0x00 byte),
     which is distinct from size vint encoding. Signed integers (cluster
     timestamps) use the minimal two's-complement width so values such as
     200 ms are not misread as negative int8 by sint readers.
   - Unknown sizes are never emitted.
   Audio: the public model reports every audio codec as
   FC_VIDEO_CODEC_OTHER (no AAC/... enum), so codec_private presence is the
   AAC signal: the MP4 parser only sets it from an esds
   AudioSpecificConfig (objectTypeIndication 0x40). Audio tracks with
   codec_private are written as A_AAC (TrackType 2), except WAVEFORMATEX
   private bytes (see fc_mkw_private_is_waveformatex): the AVI parser
   stores the audio strf bytes there, so AVI PCM (OTHER, WAVEFORMATEX
   private) is skipped and AVI input stays video-only. An audio-only input
   is supported when at least one such AAC track exists.
   Timestamps use TimestampScale 1000000 (1 unit = 1 ms). */

#define FC_MKW_ID_EBML 0x1A45DFA3u
#define FC_MKW_ID_EBML_VERSION 0x4286u
#define FC_MKW_ID_EBML_READ_VERSION 0x42F7u
#define FC_MKW_ID_EBML_MAX_ID_LENGTH 0x42F2u
#define FC_MKW_ID_EBML_MAX_SIZE_LENGTH 0x42F3u
#define FC_MKW_ID_DOCTYPE 0x4282u
#define FC_MKW_ID_DOCTYPE_VERSION 0x4287u
#define FC_MKW_ID_DOCTYPE_READ_VERSION 0x42F5u
#define FC_MKW_ID_SEGMENT 0x18538067u
#define FC_MKW_ID_INFO 0x1549A966u
#define FC_MKW_ID_TIMESTAMP_SCALE 0x2AD7B1u
#define FC_MKW_ID_DURATION 0x4489u
#define FC_MKW_ID_MUXING_APP 0x4D80u
#define FC_MKW_ID_WRITING_APP 0x5741u
#define FC_MKW_ID_TRACKS 0x1654AE6Bu
#define FC_MKW_ID_TRACK_ENTRY 0xAEu
#define FC_MKW_ID_TRACK_NUMBER 0xD7u
#define FC_MKW_ID_TRACK_UID 0x73C5u
#define FC_MKW_ID_TRACK_TYPE 0x83u
#define FC_MKW_ID_DEFAULT_DURATION 0x23E383u
#define FC_MKW_ID_LANGUAGE 0x22B59Cu
#define FC_MKW_ID_CODEC_ID 0x86u
#define FC_MKW_ID_CODEC_PRIVATE 0x63A2u
#define FC_MKW_ID_VIDEO 0xE0u
#define FC_MKW_ID_PIXEL_WIDTH 0xB0u
#define FC_MKW_ID_PIXEL_HEIGHT 0xBAu
#define FC_MKW_ID_AUDIO 0xE1u
#define FC_MKW_ID_SAMPLING_FREQUENCY 0xB5u
#define FC_MKW_ID_CHANNELS 0x9Fu
#define FC_MKW_ID_CLUSTER 0x1F43B675u
#define FC_MKW_ID_CLUSTER_TIMESTAMP 0xE7u
#define FC_MKW_ID_SIMPLE_BLOCK 0xA3u

#define FC_MKW_CHAIN(st, expr)                                                                     \
    do {                                                                                           \
        if ((st) == FC_OK) {                                                                       \
            (st) = (expr);                                                                         \
        }                                                                                          \
    } while (0)

/* ------------------------------------------------------------------ */
/* EBML writers                                                       */
/* ------------------------------------------------------------------ */

static fc_status_t fc_mkw_append_id(fc_buffer_t *buf, uint32_t id)
{
    int width = (id > 0xFFFFFFu) ? 4 : (id > 0xFFFFu) ? 3 : (id > 0xFFu) ? 2 : 1;
    uint8_t first = (uint8_t)((id >> (unsigned)((width - 1) * 8)) & 0xFFu);
    int shift = 0;
    fc_status_t st = FC_OK;

    /* The first byte's leading bit must mark exactly this width. */
    if (!((width == 1 && (first & 0x80u) != 0u) || (width == 2 && (first & 0xC0u) == 0x40u) ||
          (width == 3 && (first & 0xE0u) == 0x20u) || (width == 4 && (first & 0xF0u) == 0x10u))) {
        return FC_ERR_INVALID_ARG;
    }
    for (shift = (width - 1) * 8; shift >= 0 && st == FC_OK; shift -= 8) {
        st = fc_buffer_append_u8(buf, (uint8_t)((id >> (unsigned)shift) & 0xFFu));
    }
    return st;
}

static fc_status_t fc_mkw_append_vint_value(fc_buffer_t *buf, uint64_t value)
{
    int width = 1;
    uint64_t coded = 0;
    int shift = 0;
    fc_status_t st = FC_OK;

    while (width < 8 && value >= (1ULL << (unsigned)(7 * width))) {
        width++;
    }
    if (value >= (1ULL << (unsigned)(7 * width))) {
        return FC_ERR_OVERFLOW;
    }
    coded = value | (1ULL << (unsigned)(7 * width));
    for (shift = (width - 1) * 8; shift >= 0 && st == FC_OK; shift -= 8) {
        st = fc_buffer_append_u8(buf, (uint8_t)((coded >> (unsigned)shift) & 0xFFu));
    }
    return st;
}

static fc_status_t fc_mkw_append_size(fc_buffer_t *buf, uint64_t size)
{
    int width = 1;
    uint64_t coded = 0;
    int shift = 0;
    fc_status_t st = FC_OK;

    /* Minimal width that fits without the all-ones unknown-size value. */
    while (width < 8 && size >= ((1ULL << (unsigned)(7 * width)) - 1ULL)) {
        width++;
    }
    if (size >= ((1ULL << (unsigned)(7 * width)) - 1ULL)) {
        return FC_ERR_OVERFLOW;
    }
    coded = size | (1ULL << (unsigned)(7 * width));
    for (shift = (width - 1) * 8; shift >= 0 && st == FC_OK; shift -= 8) {
        st = fc_buffer_append_u8(buf, (uint8_t)((coded >> (unsigned)shift) & 0xFFu));
    }
    return st;
}

static fc_status_t fc_mkw_append_element(fc_buffer_t *buf, uint32_t id, const uint8_t *payload,
                                         size_t len)
{
    fc_status_t st = fc_mkw_append_id(buf, id);

    FC_MKW_CHAIN(st, fc_mkw_append_size(buf, (uint64_t)len));
    if (st == FC_OK && len > 0u) {
        st = fc_buffer_append(buf, payload, len);
    }
    return st;
}

static fc_status_t fc_mkw_append_uint_element(fc_buffer_t *buf, uint32_t id, uint64_t value)
{
    uint8_t tmp[8];
    size_t bytes = 1u;
    size_t i = 0u;

    while (bytes < 8u && (value >> (unsigned)(bytes * 8u)) != 0u) {
        bytes++;
    }
    for (i = 0u; i < bytes; i++) {
        unsigned shift = (unsigned)((bytes - 1u - i) * 8u);
        tmp[i] = (uint8_t)((value >> shift) & 0xFFu);
    }
    return fc_mkw_append_element(buf, id, tmp, bytes);
}

static fc_status_t fc_mkw_append_sint_element(fc_buffer_t *buf, uint32_t id, int64_t value)
{
    uint8_t tmp[8];
    uint64_t uv = (uint64_t)value;
    size_t bytes = 1u;
    size_t i = 0u;

    while (bytes < 8u) {
        unsigned bits = (unsigned)(bytes * 8u);
        int64_t lo = -(int64_t)(1ULL << (bits - 1u));
        int64_t hi = (int64_t)((1ULL << (bits - 1u)) - 1ULL);
        if (value >= lo && value <= hi) {
            break;
        }
        bytes++;
    }
    for (i = 0u; i < bytes; i++) {
        unsigned shift = (unsigned)((bytes - 1u - i) * 8u);
        tmp[i] = (uint8_t)((uv >> shift) & 0xFFu);
    }
    return fc_mkw_append_element(buf, id, tmp, bytes);
}

static fc_status_t fc_mkw_append_string_element(fc_buffer_t *buf, uint32_t id, const char *s)
{
    return fc_mkw_append_element(buf, id, (const uint8_t *)s, strlen(s));
}

static fc_status_t fc_mkw_append_float64_element(fc_buffer_t *buf, uint32_t id, double value)
{
    uint64_t bits = 0u;
    uint8_t tmp[8];
    size_t i = 0u;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(&bits, &value, sizeof(bits));
    for (i = 0u; i < 8u; i++) {
        tmp[i] = (uint8_t)((bits >> (unsigned)((7u - i) * 8u)) & 0xFFu);
    }
    return fc_mkw_append_element(buf, id, tmp, sizeof(tmp));
}

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static const char *fc_mkw_codec_id(fc_video_codec_t codec)
{
    switch (codec) {
    case FC_VIDEO_CODEC_H264:
        return "V_MPEG4/ISO/AVC";
    case FC_VIDEO_CODEC_H265:
        return "V_MPEGH/ISO/HEVC";
    case FC_VIDEO_CODEC_VP8:
        return "V_VP8";
    case FC_VIDEO_CODEC_VP9:
        return "V_VP9";
    case FC_VIDEO_CODEC_AV1:
        return "V_AV1";
    case FC_VIDEO_CODEC_MJPEG:
        return "V_MJPEG";
    case FC_VIDEO_CODEC_MPEG4:
        return "V_MPEG4/ISO/SP";
    default:
        return NULL;
    }
}

/* The AVI parser stores WAVEFORMATEX (strf) bytes in codec_private for
   audio, unlike the MP4 parser's short AAC AudioSpecificConfig. Recognise
   it by its little-endian layout — format tag (known non-ASC values),
   channels and sample rate matching the stream info — so such tracks are
   skipped rather than mislabelled A_AAC. A genuine ASC is far shorter
   than the 14-byte WAVEFORMAT minimum checked here. */
static int fc_mkw_private_is_waveformatex(const fc_video_stream_info_t *vi)
{
    const uint8_t *p = NULL;
    uint16_t tag = 0;
    uint16_t channels = 0;
    uint32_t rate = 0u;

    if (vi->codec_private == NULL || vi->codec_private_size < 14u) {
        return 0;
    }
    p = vi->codec_private;
    tag = (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    channels = (uint16_t)((uint16_t)p[2] | ((uint16_t)p[3] << 8));
    rate = (uint32_t)p[4] | ((uint32_t)p[5] << 8) | ((uint32_t)p[6] << 16) |
           ((uint32_t)p[7] << 24);
    if (vi->channels > 0u && (uint32_t)channels != vi->channels) {
        return 0;
    }
    if (vi->sample_rate > 0u && rate != vi->sample_rate) {
        return 0;
    }
    switch (tag) {
    case 0x0001u: /* PCM */
    case 0x0002u: /* ADPCM */
    case 0x0003u: /* IEEE float */
    case 0x0006u: /* ALAW */
    case 0x0007u: /* MULAW */
    case 0x0011u: /* IMA ADPCM */
    case 0x0031u: /* GSM 6.10 */
    case 0x0050u: /* MPEG Layer 1/2 */
    case 0x0055u: /* MP3 */
    case 0x00FFu: /* AAC (in AVI WAVEFORMATEX) */
    case 0x0161u: /* WMA1 */
    case 0x0162u: /* WMA2 */
    case 0x0163u: /* WMA3 */
    case 0x2000u: /* AC-3 */
    case 0x2001u: /* DTS */
    case 0x706Fu: /* Opus */
    case 0xFFFEu: /* extensible */
        return 1;
    default:
        return 0;
    }
}

static int64_t fc_mkw_pts_ms(int64_t pts_us)
{
    int64_t ms = pts_us / 1000;

    if (pts_us < 0 && (pts_us % 1000) != 0) {
        ms--;
    }
    return ms;
}

static fc_status_t fc_mkw_read_entire_file(const char *path, fc_buffer_t *buf)
{
    FILE *f = NULL;
    uint8_t chunk[8192];

    f = fopen(path, "rb");
    if (f == NULL) {
        return (errno == ENOENT) ? FC_ERR_NOT_FOUND : FC_ERR_IO;
    }
    for (;;) {
        size_t n = fread(chunk, 1u, sizeof(chunk), f);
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

static void fc_mkw_remove_output(const char *input_path, const char *output_path)
{
    if (output_path != NULL && (input_path == NULL || strcmp(input_path, output_path) != 0)) {
        remove(output_path);
    }
}

/* ------------------------------------------------------------------ */
/* Entry point                                                        */
/* ------------------------------------------------------------------ */

fc_status_t fc_video_remux_mkv(const char *input_path, const char *output_path)
{
    fc_buffer_t input;
    fc_buffer_t out;
    fc_buffer_t segment;
    fc_buffer_t ebml;
    fc_buffer_t info;
    fc_buffer_t tracks;
    fc_buffer_t entry;
    fc_buffer_t video;
    fc_buffer_t audio;
    fc_buffer_t cluster;
    fc_buffer_t block;
    fc_container_t *handle = NULL;
    struct fc_container *container = NULL;
    uint32_t track_no[FC_VIDEO_MAX_STREAMS];
    size_t cursors[FC_VIDEO_MAX_STREAMS];
    uint32_t stream_count = 0u;
    uint32_t included = 0u;
    uint32_t next_track = 1u;
    uint32_t i = 0u;
    int64_t duration_us = -1;
    int has_duration = 0;
    int64_t max_pts_us = 0;
    int has_max_pts = 0;
    int64_t cluster_ts_ms = 0;
    int has_cluster = 0;
    int output_opened = 0;
    fc_status_t st = FC_OK;

    if (input_path == NULL || output_path == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    fc_buffer_init(&input);
    fc_buffer_init(&out);
    fc_buffer_init(&segment);
    fc_buffer_init(&ebml);
    fc_buffer_init(&info);
    fc_buffer_init(&tracks);
    fc_buffer_init(&entry);
    fc_buffer_init(&video);
    fc_buffer_init(&audio);
    fc_buffer_init(&cluster);
    fc_buffer_init(&block);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(track_no, 0, sizeof(track_no));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(cursors, 0, sizeof(cursors));

    st = fc_mkw_read_entire_file(input_path, &input);
    if (st != FC_OK) {
        goto cleanup;
    }
    st = fc_container_open(input.data, input.len, &handle);
    if (st != FC_OK) {
        goto cleanup;
    }
    container = (struct fc_container *)handle;

    stream_count = container->parsed.stream_count;
    if (stream_count > FC_VIDEO_MAX_STREAMS) {
        stream_count = FC_VIDEO_MAX_STREAMS;
    }

    /* Include video streams whose codec has a Matroska CodecID, plus AAC
       audio streams: is_audio with codec_private (the MP4 AudioSpecificConfig;
       see file comment). Audio without codec_private, and AVI audio whose
       private bytes are WAVEFORMATEX (e.g. PCM OTHER), is skipped.
       Unsupported only when zero tracks are included below, so audio-only
       AAC input is supported. */
    for (i = 0u; i < stream_count; i++) {
        const fc_parsed_stream_t *stream = &container->parsed.streams[i];

        if (stream->info.is_audio) {
            if (stream->info.codec_private == NULL || stream->info.codec_private_size == 0u) {
                continue;
            }
            if (fc_mkw_private_is_waveformatex(&stream->info)) {
                continue;
            }
            if (stream->sample_count == 0u) {
                continue;
            }
            track_no[i] = next_track++;
            included++;
            continue;
        }
        if (fc_mkw_codec_id(stream->info.codec) == NULL) {
            continue;
        }
        if (stream->sample_count == 0u) {
            continue;
        }
        track_no[i] = next_track++;
        included++;
    }
    if (included == 0u) {
        /* No output has been opened yet (output_opened is still 0 and the
           cleanup path below only unlinks when it is set), so a pre-existing
           file at output_path must be left untouched here. */
        st = FC_ERR_UNSUPPORTED;
        goto cleanup;
    }

    /* Duration in ms (TimestampScale is 1 ms) from the container, falling
       back to the greatest included sample pts. */
    if (container->parsed.duration_us >= 0) {
        duration_us = container->parsed.duration_us;
        has_duration = 1;
    } else {
        for (i = 0u; i < stream_count; i++) {
            const fc_parsed_stream_t *stream = NULL;
            size_t j = 0u;

            if (track_no[i] == 0u) {
                continue;
            }
            stream = &container->parsed.streams[i];
            for (j = 0u; j < stream->sample_count; j++) {
                int64_t pts = stream->samples[j].pts_us;
                if (!has_max_pts || pts > max_pts_us) {
                    max_pts_us = pts;
                    has_max_pts = 1;
                }
            }
        }
        if (has_max_pts) {
            duration_us = max_pts_us;
            has_duration = 1;
        }
    }

    /* EBML header. */
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&ebml, FC_MKW_ID_EBML_VERSION, 1ULL));
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&ebml, FC_MKW_ID_EBML_READ_VERSION, 1ULL));
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&ebml, FC_MKW_ID_EBML_MAX_ID_LENGTH, 4ULL));
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&ebml, FC_MKW_ID_EBML_MAX_SIZE_LENGTH, 8ULL));
    FC_MKW_CHAIN(st, fc_mkw_append_string_element(&ebml, FC_MKW_ID_DOCTYPE, "matroska"));
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&ebml, FC_MKW_ID_DOCTYPE_VERSION, 4ULL));
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&ebml, FC_MKW_ID_DOCTYPE_READ_VERSION, 2ULL));

    /* Info. */
    FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&info, FC_MKW_ID_TIMESTAMP_SCALE, 1000000ULL));
    if (has_duration) {
        FC_MKW_CHAIN(st, fc_mkw_append_float64_element(&info, FC_MKW_ID_DURATION,
                                                       (double)duration_us / 1000.0));
    }
    FC_MKW_CHAIN(st, fc_mkw_append_string_element(&info, FC_MKW_ID_MUXING_APP, "FrameCore"));
    FC_MKW_CHAIN(st, fc_mkw_append_string_element(&info, FC_MKW_ID_WRITING_APP, "FrameCore"));
    FC_MKW_CHAIN(st, fc_mkw_append_element(&segment, FC_MKW_ID_INFO, info.data, info.len));

    /* Tracks. */
    for (i = 0u; i < stream_count && st == FC_OK; i++) {
        const fc_parsed_stream_t *stream = NULL;
        const fc_video_stream_info_t *vi = NULL;

        if (track_no[i] == 0u) {
            continue;
        }
        stream = &container->parsed.streams[i];
        vi = &stream->info;
        fc_buffer_reset(&entry);
        fc_buffer_reset(&video);
        fc_buffer_reset(&audio);

        FC_MKW_CHAIN(
            st, fc_mkw_append_uint_element(&entry, FC_MKW_ID_TRACK_NUMBER, (uint64_t)track_no[i]));
        FC_MKW_CHAIN(
            st, fc_mkw_append_uint_element(&entry, FC_MKW_ID_TRACK_UID, (uint64_t)track_no[i]));
        FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&entry, FC_MKW_ID_TRACK_TYPE,
                                                    vi->is_audio ? 2ULL : 1ULL));
        if (!vi->is_audio && vi->fps_num > 0u && vi->fps_den > 0u) {
            uint64_t dd = (1000000000ULL * (uint64_t)vi->fps_den) / (uint64_t)vi->fps_num;
            if (dd > 0u) {
                FC_MKW_CHAIN(st,
                             fc_mkw_append_uint_element(&entry, FC_MKW_ID_DEFAULT_DURATION, dd));
            }
        }
        FC_MKW_CHAIN(st, fc_mkw_append_string_element(&entry, FC_MKW_ID_LANGUAGE, "und"));
        FC_MKW_CHAIN(st, fc_mkw_append_string_element(&entry, FC_MKW_ID_CODEC_ID,
                                                      vi->is_audio
                                                          ? "A_AAC"
                                                          : fc_mkw_codec_id(vi->codec)));
        if (vi->codec_private != NULL && vi->codec_private_size > 0u) {
            FC_MKW_CHAIN(st, fc_mkw_append_element(&entry, FC_MKW_ID_CODEC_PRIVATE,
                                                   vi->codec_private, vi->codec_private_size));
        }
        if (vi->is_audio) {
            if (vi->sample_rate > 0u) {
                FC_MKW_CHAIN(st, fc_mkw_append_float64_element(
                                     &audio, FC_MKW_ID_SAMPLING_FREQUENCY,
                                     (double)vi->sample_rate));
            }
            if (vi->channels > 0u) {
                FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&audio, FC_MKW_ID_CHANNELS,
                                                            (uint64_t)vi->channels));
            }
            if (audio.len > 0u) {
                FC_MKW_CHAIN(st, fc_mkw_append_element(&entry, FC_MKW_ID_AUDIO, audio.data,
                                                       audio.len));
            }
        }
        if (vi->width > 0u) {
            FC_MKW_CHAIN(
                st, fc_mkw_append_uint_element(&video, FC_MKW_ID_PIXEL_WIDTH, (uint64_t)vi->width));
        }
        if (vi->height > 0u) {
            FC_MKW_CHAIN(st, fc_mkw_append_uint_element(&video, FC_MKW_ID_PIXEL_HEIGHT,
                                                        (uint64_t)vi->height));
        }
        if (!vi->is_audio) {
            FC_MKW_CHAIN(st, fc_mkw_append_element(&entry, FC_MKW_ID_VIDEO, video.data, video.len));
        }
        FC_MKW_CHAIN(st,
                     fc_mkw_append_element(&tracks, FC_MKW_ID_TRACK_ENTRY, entry.data, entry.len));
    }
    FC_MKW_CHAIN(st, fc_mkw_append_element(&segment, FC_MKW_ID_TRACKS, tracks.data, tracks.len));

    /* Clusters: merged sample walk in pts order across included streams.
       A new cluster starts roughly every 1 s, or whenever the int16ms
       SimpleBlock timecode would overflow. No lacing is emitted. */
    while (st == FC_OK) {
        uint32_t best = FC_VIDEO_MAX_STREAMS;
        int64_t best_pts = 0;
        const fc_sample_entry_t *sample = NULL;
        int64_t pts_ms = 0;
        int64_t delta_ms = 0;
        int new_cluster = 0;
        uint8_t flags = 0u;

        for (i = 0u; i < stream_count; i++) {
            const fc_parsed_stream_t *stream = NULL;
            int64_t pts = 0;

            if (track_no[i] == 0u) {
                continue;
            }
            stream = &container->parsed.streams[i];
            if (cursors[i] >= stream->sample_count) {
                continue;
            }
            pts = stream->samples[cursors[i]].pts_us;
            if (best == FC_VIDEO_MAX_STREAMS || pts < best_pts) {
                best = i;
                best_pts = pts;
            }
        }
        if (best == FC_VIDEO_MAX_STREAMS) {
            break;
        }
        sample = &container->parsed.streams[best].samples[cursors[best]];
        pts_ms = fc_mkw_pts_ms(sample->pts_us);

        if (sample->offset > (uint64_t)container->len ||
            (uint64_t)sample->size > (uint64_t)container->len - sample->offset) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }

        if (!has_cluster) {
            new_cluster = 1;
        } else {
            delta_ms = pts_ms - cluster_ts_ms;
            if (delta_ms < -32768 || delta_ms >= 1000) {
                new_cluster = 1;
            }
        }
        if (new_cluster) {
            if (has_cluster && cluster.len > 0u) {
                FC_MKW_CHAIN(st, fc_mkw_append_element(&segment, FC_MKW_ID_CLUSTER, cluster.data,
                                                       cluster.len));
                fc_buffer_reset(&cluster);
            }
            FC_MKW_CHAIN(st,
                         fc_mkw_append_sint_element(&cluster, FC_MKW_ID_CLUSTER_TIMESTAMP, pts_ms));
            cluster_ts_ms = pts_ms;
            has_cluster = 1;
        }
        if (st != FC_OK) {
            break;
        }

        delta_ms = pts_ms - cluster_ts_ms;
        if (delta_ms < -32768 || delta_ms > 32767) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }

        fc_buffer_reset(&block);
        /* AAC frames are all keyframes in Matroska SimpleBlock convention. */
        flags = (container->parsed.streams[best].info.is_audio || sample->is_keyframe) ? 0x80u : 0x00u;
        /* Direct track value, as the Matroska parser expects: the track
           vint marker width encodes the number (track <= 127 -> 1 byte). */
        FC_MKW_CHAIN(st, fc_mkw_append_vint_value(&block, (uint64_t)track_no[best]));
        FC_MKW_CHAIN(st, fc_buffer_append_u16be(&block, (uint16_t)(int16_t)delta_ms));
        FC_MKW_CHAIN(st, fc_buffer_append_u8(&block, flags));
        if (st == FC_OK && sample->size > 0u) {
            st = fc_buffer_append(&block, container->data + (size_t)sample->offset,
                                  (size_t)sample->size);
        }
        FC_MKW_CHAIN(
            st, fc_mkw_append_element(&cluster, FC_MKW_ID_SIMPLE_BLOCK, block.data, block.len));
        cursors[best]++;
    }
    if (st == FC_OK && has_cluster && cluster.len > 0u) {
        st = fc_mkw_append_element(&segment, FC_MKW_ID_CLUSTER, cluster.data, cluster.len);
    }

    FC_MKW_CHAIN(st, fc_mkw_append_element(&out, FC_MKW_ID_EBML, ebml.data, ebml.len));
    FC_MKW_CHAIN(st, fc_mkw_append_element(&out, FC_MKW_ID_SEGMENT, segment.data, segment.len));

    if (st == FC_OK) {
        FILE *f = fopen(output_path, "wb");

        if (f == NULL) {
            st = FC_ERR_IO;
        } else {
            size_t written = 0u;
            int close_rc = 0;

            output_opened = 1;
            if (out.len > 0u) {
                written = fwrite(out.data, 1u, out.len, f);
            }
            close_rc = fclose(f);
            if (written != out.len || close_rc != 0) {
                st = FC_ERR_IO;
            }
        }
    }

cleanup:
    /* Only unlink when we created/truncated the output ourselves
       (output_opened, set after a successful fopen "wb"). If that fopen
       truncated a pre-existing file and the write then failed, removing the
       partial output is intended. Failures before creation never unlink. */
    if (st != FC_OK && output_opened) {
        fc_mkw_remove_output(input_path, output_path);
    }
    fc_buffer_free(&block);
    fc_buffer_free(&cluster);
    fc_buffer_free(&audio);
    fc_buffer_free(&video);
    fc_buffer_free(&entry);
    fc_buffer_free(&tracks);
    fc_buffer_free(&info);
    fc_buffer_free(&ebml);
    fc_buffer_free(&segment);
    fc_buffer_free(&out);
    if (handle != NULL) {
        fc_container_close(handle);
    }
    fc_buffer_free(&input);
    return st;
}
