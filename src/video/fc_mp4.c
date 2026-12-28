#include "fc_container_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"
#include "framecore/fc_video.h"

/* ISO-BMFF (MP4/MOV) container parser.
 *
 * Contract: fc_mp4_parse_container initializes *out on entry (callers may
 * pass a zeroed or fc_parsed_container_init'ed struct). On error it frees
 * any partial contents and re-initializes *out (duration_us = -1), so a
 * caller may safely call fc_parsed_container_free on it again.
 *
 * Documented choices:
 * - Fragmented MP4: a top-level "moof" box is FC_ERR_UNSUPPORTED.
 * - Encrypted samples: "encv"/"enca" sample entries, a "sinf" (or "encp")
 *   box inside a sample entry, and a "senc" box in the sample table are
 *   FC_ERR_UNSUPPORTED.
 * - "stz2" compact sample sizes are FC_ERR_UNSUPPORTED.
 * - Tracks whose hdlr handler_type is "hint" or "meta" are skipped
 *   entirely (not counted as streams). Other non-"vide"/"soun" handlers are
 *   kept; is_audio then follows the sample entry format.
 * - Only the first stsd entry is used. Edit lists (edts/elst) are ignored,
 *   so timestamps are media timelines. For mp4a audio, the AudioSpecificConfig
 *   from the esds DecoderSpecificInfo descriptor is recorded as
 *   codec_private when objectTypeIndication is 0x40 (AAC); other or
 *   unparseable audio (incl. ".mp3") leaves it empty, with no hard error.
 * - Stream duration_us is the last sample's pts_us plus its stts delta,
 *   converted to microseconds; with no samples (or no stts) it falls back
 *   to the mdhd duration, and to -1 when no timescale is available.
 * - fps for non-audio streams is timescale/first-nonzero-stts-delta,
 *   unreduced, as specified.
 */

typedef struct {
    size_t start;      /* offset of the size field */
    size_t header_len; /* 8, or 16 with a 64-bit largesize */
    size_t end;        /* one past the last payload byte */
    uint8_t type[4];
} mp4_box_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    fc_parsed_container_t *out;
} mp4_ctx_t;

typedef struct {
    uint32_t count;
    uint32_t delta;
} mp4_stts_entry_t;

typedef struct {
    uint32_t count;
    int64_t offset; /* media timescale units */
} mp4_ctts_entry_t;

typedef struct {
    uint32_t first_chunk;
    uint32_t samples_per_chunk;
    uint32_t description_index; /* recorded, first description always used */
} mp4_stsc_entry_t;

typedef struct {
    uint8_t handler[4];
    int have_handler;
    uint32_t timescale; /* mdhd timescale, 0 when absent */
    uint64_t mdhd_duration;
    int have_mdhd;
    int have_stsd;
    fc_video_codec_t codec;
    int format_is_audio;
    uint32_t width;
    uint32_t height;
    uint32_t sample_rate;
    uint32_t channels;
    const uint8_t *codec_private;
    size_t codec_private_size;
    mp4_stts_entry_t *stts;
    size_t stts_count;
    mp4_ctts_entry_t *ctts;
    size_t ctts_count;
    uint32_t *stss;
    size_t stss_count;
    int have_stss;
    uint32_t *sample_sizes; /* NULL when constant size */
    uint32_t constant_sample_size;
    uint32_t sample_count;
    int have_stsz;
    mp4_stsc_entry_t *stsc;
    size_t stsc_count;
    uint64_t *chunk_offsets;
    size_t chunk_count;
} mp4_track_t;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint16_t mp4_u16be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t mp4_u32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint64_t mp4_u64be(const uint8_t *p)
{
    return ((uint64_t)mp4_u32be(p) << 32) | (uint64_t)mp4_u32be(p + 4);
}

static int mp4_type_eq(const uint8_t type[4], const char other[4])
{
    return memcmp(type, other, 4u) == 0;
}

static int mp4_box_eq(const mp4_box_t *box, const char other[4])
{
    return mp4_type_eq(box->type, other);
}

/* media_time * 1e6 / timescale, saturating into int64 range. The
   decomposition (whole seconds, then remainder) keeps every intermediate
   inside uint64 range without needing __int128. timescale 0 yields 0. */
static int64_t mp4_time_us_sat(uint64_t media_time, uint32_t timescale)
{
    uint64_t seconds = 0;
    uint64_t remainder = 0;
    uint64_t us = 0;

    if (timescale == 0u) {
        return 0;
    }
    seconds = media_time / (uint64_t)timescale;
    remainder = media_time % (uint64_t)timescale;
    if (seconds > (uint64_t)INT64_MAX / 1000000u) {
        return INT64_MAX;
    }
    us = seconds * 1000000u;
    /* remainder < timescale <= UINT32_MAX, so remainder * 1e6 fits. */
    us += (remainder * 1000000u) / (uint64_t)timescale;
    if (us > (uint64_t)INT64_MAX) {
        return INT64_MAX;
    }
    return (int64_t)us;
}

static int64_t mp4_signed_time_us_sat(int64_t media_time, uint32_t timescale)
{
    uint64_t magnitude = 0;
    int64_t us = 0;

    if (timescale == 0u || media_time == 0) {
        return 0;
    }
    if (media_time > 0) {
        return mp4_time_us_sat((uint64_t)media_time, timescale);
    }
    /* Magnitude without overflowing on INT64_MIN. */
    magnitude = (uint64_t)(-(media_time + 1)) + 1u;
    us = mp4_time_us_sat(magnitude, timescale);
    if (us == INT64_MAX) {
        return INT64_MIN;
    }
    return -us;
}

static int64_t mp4_add_sat(int64_t a, int64_t b)
{
    if (b > 0 && a > INT64_MAX - b) {
        return INT64_MAX;
    }
    if (b < 0 && a < INT64_MIN - b) {
        return INT64_MIN;
    }
    return a + b;
}

static uint64_t mp4_add_sat_u64(uint64_t a, uint64_t b)
{
    if (a > UINT64_MAX - b) {
        return UINT64_MAX;
    }
    return a + b;
}

static fc_status_t mp4_alloc_array(size_t count, size_t elem_size, void **out)
{
    size_t bytes = 0;

    *out = NULL;
    if (count == 0u) {
        return FC_OK;
    }
    if (fc_checked_mul_size(count, elem_size, &bytes) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    *out = fc_mem_alloc(NULL, bytes);
    if (*out == NULL) {
        return FC_ERR_OOM;
    }
    return FC_OK;
}

static void mp4_track_clear(mp4_track_t *track)
{
    fc_mem_free(NULL, track->stts);
    fc_mem_free(NULL, track->ctts);
    fc_mem_free(NULL, track->stss);
    fc_mem_free(NULL, track->sample_sizes);
    fc_mem_free(NULL, track->stsc);
    fc_mem_free(NULL, track->chunk_offsets);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(track, 0, sizeof(*track));
}

/* ------------------------------------------------------------------ */
/* Box walking                                                        */
/* ------------------------------------------------------------------ */

/* Reads the box header at pos inside [pos, parent_end). A box claiming to
   extend past the end of the buffer at top level (parent_end == file len)
   is FC_ERR_TRUNCATED; a box extending past a nested parent is
   FC_ERR_INVALID_FORMAT. Size 0 extends to the parent end (mdat to EOF). */
static fc_status_t mp4_read_box(const mp4_ctx_t *ctx, size_t pos, size_t parent_end,
                                mp4_box_t *box, size_t *next_pos)
{
    size_t remaining = parent_end - pos;
    uint32_t size32 = 0;
    uint64_t box_size = 0;
    size_t header_len = 8u;

    if (remaining < 8u) {
        return FC_ERR_TRUNCATED;
    }
    size32 = mp4_u32be(ctx->data + pos);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(box->type, ctx->data + pos + 4u, 4u);
    if (size32 == 1u) {
        if (remaining < 16u) {
            return FC_ERR_TRUNCATED;
        }
        header_len = 16u;
        box_size = mp4_u64be(ctx->data + pos + 8u);
        if (box_size < 16u) {
            return FC_ERR_INVALID_FORMAT;
        }
    } else if (size32 == 0u) {
        box_size = (uint64_t)remaining;
    } else {
        box_size = (uint64_t)size32;
        if (box_size < 8u) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    if (box_size > (uint64_t)remaining) {
        return (parent_end == ctx->len) ? FC_ERR_TRUNCATED : FC_ERR_INVALID_FORMAT;
    }
    box->start = pos;
    box->header_len = header_len;
    box->end = pos + (size_t)box_size;
    *next_pos = box->end;
    return FC_OK;
}

static size_t mp4_box_payload(const mp4_box_t *box)
{
    return box->start + box->header_len;
}

static size_t mp4_box_payload_len(const mp4_box_t *box)
{
    return box->end - mp4_box_payload(box);
}

/* ------------------------------------------------------------------ */
/* mvhd / mdhd / hdlr                                                 */
/* ------------------------------------------------------------------ */

/* Reads timescale and duration from a version 0 or 1 header box following
   the mvhd/mdhd layout: version/flags, creation, modification, then
   timescale and duration. */
static fc_status_t mp4_parse_timescale_duration(const mp4_ctx_t *ctx, const mp4_box_t *box,
                                                uint32_t *timescale, uint64_t *duration)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint8_t version = 0;

    (void)ctx;
    if (payload_len < 4u) {
        return FC_ERR_INVALID_FORMAT;
    }
    version = ctx->data[payload];
    if (version == 1u) {
        if (payload_len < 32u) {
            return FC_ERR_INVALID_FORMAT;
        }
        *timescale = mp4_u32be(ctx->data + payload + 20u);
        *duration = mp4_u64be(ctx->data + payload + 24u);
    } else if (version == 0u) {
        if (payload_len < 20u) {
            return FC_ERR_INVALID_FORMAT;
        }
        *timescale = mp4_u32be(ctx->data + payload + 12u);
        *duration = (uint64_t)mp4_u32be(ctx->data + payload + 16u);
    } else {
        return FC_ERR_INVALID_FORMAT;
    }
    return FC_OK;
}

static fc_status_t mp4_parse_mvhd(const mp4_ctx_t *ctx, const mp4_box_t *box)
{
    uint32_t timescale = 0;
    uint64_t duration = 0;
    fc_status_t st = mp4_parse_timescale_duration(ctx, box, &timescale, &duration);

    if (st != FC_OK) {
        return st;
    }
    if (timescale == 0u) {
        ctx->out->duration_us = -1;
    } else {
        ctx->out->duration_us = mp4_time_us_sat(duration, timescale);
    }
    return FC_OK;
}

static fc_status_t mp4_parse_mdhd(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    fc_status_t st =
        mp4_parse_timescale_duration(ctx, box, &track->timescale, &track->mdhd_duration);

    if (st != FC_OK) {
        return st;
    }
    track->have_mdhd = 1;
    return FC_OK;
}

static fc_status_t mp4_parse_hdlr(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);

    if (mp4_box_payload_len(box) < 12u) {
        return FC_ERR_INVALID_FORMAT;
    }
    /* version/flags (4) + pre_defined (4) + handler_type (4) */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(track->handler, ctx->data + payload + 8u, 4u);
    track->have_handler = 1;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Sample entry (stsd)                                                */
/* ------------------------------------------------------------------ */

static int mp4_format_is_audio_entry(const uint8_t type[4])
{
    return mp4_type_eq(type, "mp4a") || mp4_type_eq(type, ".mp3") ||
           mp4_type_eq(type, "soun") || mp4_type_eq(type, "ulaw") ||
           mp4_type_eq(type, "alaw") || mp4_type_eq(type, "ima4") ||
           mp4_type_eq(type, "lpcm") || mp4_type_eq(type, "sowt") ||
           mp4_type_eq(type, "twos") || mp4_type_eq(type, "in24") ||
           mp4_type_eq(type, "in32") || mp4_type_eq(type, "fl32") ||
           mp4_type_eq(type, "fl64") || mp4_type_eq(type, "mp3 ");
}

static fc_video_codec_t mp4_format_codec(const uint8_t type[4])
{
    if (mp4_type_eq(type, "avc1")) {
        return FC_VIDEO_CODEC_H264;
    }
    if (mp4_type_eq(type, "hev1") || mp4_type_eq(type, "hvc1")) {
        return FC_VIDEO_CODEC_H265;
    }
    if (mp4_type_eq(type, "vp08")) {
        return FC_VIDEO_CODEC_VP8;
    }
    if (mp4_type_eq(type, "vp09")) {
        return FC_VIDEO_CODEC_VP9;
    }
    if (mp4_type_eq(type, "av01")) {
        return FC_VIDEO_CODEC_AV1;
    }
    if (mp4_type_eq(type, "jpeg") || mp4_type_eq(type, "JPEG") || mp4_type_eq(type, "mjpg") ||
        mp4_type_eq(type, "MJPG")) {
        return FC_VIDEO_CODEC_MJPEG;
    }
    if (mp4_type_eq(type, "mp4v")) {
        return FC_VIDEO_CODEC_MPEG4;
    }
    return FC_VIDEO_CODEC_OTHER;
}

static int mp4_format_private_box(const uint8_t type[4], uint8_t expected[4])
{
    /* Maps a sample entry format to the name of its configuration box. */
    if (mp4_type_eq(type, "avc1")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling, bugprone-not-null-terminated-result)
        memcpy(expected, "avcC", 4u);
        return 1;
    }
    if (mp4_type_eq(type, "hev1") || mp4_type_eq(type, "hvc1")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling, bugprone-not-null-terminated-result)
        memcpy(expected, "hvcC", 4u);
        return 1;
    }
    if (mp4_type_eq(type, "vp08") || mp4_type_eq(type, "vp09")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling, bugprone-not-null-terminated-result)
        memcpy(expected, "vpcC", 4u);
        return 1;
    }
    if (mp4_type_eq(type, "av01")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling, bugprone-not-null-terminated-result)
        memcpy(expected, "av1C", 4u);
        return 1;
    }
    return 0;
}

/* ISO 14496-1 descriptor walk for esds (buffer is the esds payload, after
   its 4-byte version/flags). A descriptor is a 1-byte tag plus a length
   encoded in 1-4 expandable bytes (top bit = continuation, 7 payload bits
   each, big-endian). *pos is advanced past the descriptor on success;
   returns 0 on any truncation/overrun (caller then leaves codec_private
   empty rather than failing the parse). */
static int mp4_esds_read_descriptor(const uint8_t *data, size_t len, size_t *pos, uint8_t *tag,
                                    size_t *content_off, size_t *content_len)
{
    size_t idx = *pos + 1u;
    uint32_t dlen = 0;
    int count = 0;
    int terminated = 0;

    if (*pos >= len) {
        return 0;
    }
    *tag = data[*pos];
    while (idx < len && count < 4) {
        uint8_t b = data[idx++];

        count++;
        dlen = (dlen << 7) | (uint32_t)(b & 0x7Fu);
        if ((b & 0x80u) == 0u) {
            terminated = 1;
            break;
        }
    }
    if (!terminated || (uint64_t)dlen > (uint64_t)(len - idx)) {
        return 0;
    }
    *content_off = idx;
    *content_len = (size_t)dlen;
    *pos = idx + (size_t)dlen;
    return 1;
}

/* Inside a DecoderConfigDescriptor (tag 0x04): 13 fixed bytes (first is
   objectTypeIndication; 0x40 = AAC), then nested descriptors. Only an AAC
   DecoderSpecificInfo (tag 0x05) yields an AudioSpecificConfig. */
static int mp4_esds_asc_in_config(const uint8_t *data, size_t limit, size_t cfg_off,
                                  size_t cfg_len, const uint8_t **asc, size_t *asc_len)
{
    size_t pos = 0;
    size_t end = cfg_off + cfg_len;

    if (cfg_len < 13u || end > limit || data[cfg_off] != 0x40u) {
        return 0;
    }
    pos = cfg_off + 13u;
    while (pos < end) {
        uint8_t tag = 0;
        size_t coff = 0;
        size_t clen = 0;

        if (!mp4_esds_read_descriptor(data, end, &pos, &tag, &coff, &clen)) {
            return 0;
        }
        if (tag == 0x05u && clen > 0u) {
            *asc = data + coff;
            *asc_len = clen;
            return 1;
        }
    }
    return 0;
}

/* Extracts the AudioSpecificConfig from an esds payload: skip version/flags,
   walk the ES_Descriptor (0x03, honouring its optional-field flags), then
   its DecoderConfigDescriptor (0x04) / DecoderSpecificInfo (0x05). A bare
   top-level 0x04 is also accepted. Returns 1 only for AAC with a non-empty
   DecoderSpecificInfo; anything unparseable returns 0 (no hard error). */
static int mp4_esds_extract_aac_asc(const uint8_t *data, size_t len, const uint8_t **asc,
                                    size_t *asc_len)
{
    size_t pos = 0;

    *asc = NULL;
    *asc_len = 0;
    if (len < 4u) {
        return 0;
    }
    pos = 4u;
    while (pos < len) {
        uint8_t tag = 0;
        size_t coff = 0;
        size_t clen = 0;

        if (!mp4_esds_read_descriptor(data, len, &pos, &tag, &coff, &clen)) {
            return 0;
        }
        if (tag == 0x04u) {
            return mp4_esds_asc_in_config(data, len, coff, clen, asc, asc_len);
        }
        if (tag != 0x03u) {
            continue;
        }
        if (clen < 3u) {
            return 0;
        }
        {
            size_t end = coff + clen;
            size_t inner = coff + 3u;
            uint8_t flags = data[coff + 2u];

            if ((flags & 0x80u) != 0u) {
                if (end - inner < 2u) {
                    return 0;
                }
                inner += 2u;
            }
            if ((flags & 0x40u) != 0u) {
                size_t url_len = 0;

                if (inner >= end) {
                    return 0;
                }
                url_len = (size_t)data[inner++];
                if (url_len > end - inner) {
                    return 0;
                }
                inner += url_len;
            }
            if ((flags & 0x20u) != 0u) {
                if (end - inner < 2u) {
                    return 0;
                }
                inner += 2u;
            }
            while (inner < end) {
                uint8_t inner_tag = 0;
                size_t icoff = 0;
                size_t iclen = 0;

                if (!mp4_esds_read_descriptor(data, end, &inner, &inner_tag, &icoff, &iclen)) {
                    return 0;
                }
                if (inner_tag == 0x04u &&
                    mp4_esds_asc_in_config(data, len, icoff, iclen, asc, asc_len)) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static fc_status_t mp4_parse_stsd(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint32_t entry_count = 0;
    mp4_box_t entry;
    size_t next = 0;
    size_t entry_payload = 0;
    size_t entry_payload_len = 0;
    size_t fixed_len = 0;
    int handler_audio = 0;
    int is_audio = 0;
    uint8_t expected_private[4];
    int have_expected = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    entry_count = mp4_u32be(ctx->data + payload + 4u);
    if (entry_count == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = mp4_read_box(ctx, payload + 8u, box->end, &entry, &next);
    if (st != FC_OK) {
        return st;
    }
    (void)next;
    entry_payload = mp4_box_payload(&entry);
    entry_payload_len = entry.end - entry_payload;

    if (mp4_box_eq(&entry, "encv") || mp4_box_eq(&entry, "enca")) {
        return FC_ERR_UNSUPPORTED;
    }

    handler_audio = track->have_handler && mp4_type_eq(track->handler, "soun");
    is_audio = handler_audio || mp4_format_is_audio_entry(entry.type);

    track->codec = mp4_format_codec(entry.type);
    if (is_audio) {
        track->codec = FC_VIDEO_CODEC_OTHER;
    }
    track->format_is_audio = is_audio;
    track->width = 0;
    track->height = 0;
    track->sample_rate = 0;
    track->channels = 0;

    if (!is_audio) {
        /* VisualSampleEntry fixed part: reserved(6) + data_reference_index(2)
           + pre_defined(2) + reserved(2) + pre_defined(12) = 24 bytes, then
           width and height. Children start after the 78-byte fixed part. */
        if (entry_payload_len >= 28u) {
            track->width = (uint32_t)mp4_u16be(ctx->data + entry_payload + 24u);
            track->height = (uint32_t)mp4_u16be(ctx->data + entry_payload + 26u);
        }
        fixed_len = 78u;
    } else {
        /* AudioSampleEntry fixed part: reserved(6) + data_reference_index(2)
           + reserved(8) = 16 bytes, then channelcount(2), samplesize(2),
           pre_defined(2), reserved(2), samplerate (16.16 fixed point).
           Children (esds / wave / ...) start after 28 bytes. */
        if (entry_payload_len >= 28u) {
            track->channels = (uint32_t)mp4_u16be(ctx->data + entry_payload + 16u);
            track->sample_rate = mp4_u32be(ctx->data + entry_payload + 24u) >> 16;
        }
        fixed_len = 28u;
    }

    have_expected = mp4_format_private_box(entry.type, expected_private);
    track->codec_private = NULL;
    track->codec_private_size = 0;
    if (entry_payload_len > fixed_len) {
        size_t pos = entry_payload + fixed_len;

        while (pos < entry.end) {
            mp4_box_t child;
            size_t child_next = 0;

            st = mp4_read_box(ctx, pos, entry.end, &child, &child_next);
            if (st != FC_OK) {
                return st;
            }
            if (mp4_box_eq(&child, "sinf") || mp4_box_eq(&child, "encp")) {
                return FC_ERR_UNSUPPORTED;
            }
            if (mp4_box_eq(&child, "wave")) {
                /* MOV PCM wrapper inside mp4a: skip the whole box by size
                   and do not descend into it (no esds/ASC is taken from it). */
                pos = child_next;
                continue;
            }
            if (is_audio && track->codec_private == NULL && mp4_box_eq(&child, "esds") &&
                (mp4_type_eq(entry.type, "mp4a") || mp4_type_eq(entry.type, ".mp3") ||
                 mp4_type_eq(entry.type, "mp3 "))) {
                size_t child_payload = mp4_box_payload(&child);
                const uint8_t *asc = NULL;
                size_t asc_len = 0;

                /* Unparseable/non-AAC esds leaves codec_private empty. */
                if (mp4_esds_extract_aac_asc(ctx->data + child_payload,
                                             child.end - child_payload, &asc, &asc_len) &&
                    asc != NULL && asc_len > 0u) {
                    track->codec_private = asc;
                    track->codec_private_size = asc_len;
                }
            }
            if (have_expected && track->codec_private == NULL &&
                memcmp(child.type, expected_private, 4u) == 0) {
                size_t child_payload = mp4_box_payload(&child);

                track->codec_private = ctx->data + child_payload;
                track->codec_private_size = child.end - child_payload;
            }
            pos = child_next;
        }
    }
    track->have_stsd = 1;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Sample table boxes                                                 */
/* ------------------------------------------------------------------ */

static fc_status_t mp4_check_entries(size_t payload_len, size_t fixed_len, uint32_t count,
                                     size_t entry_size)
{
    size_t needed = 0;

    if (payload_len < fixed_len) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (fc_checked_mul_size((size_t)count, entry_size, &needed) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    if (needed > payload_len - fixed_len) {
        return FC_ERR_INVALID_FORMAT;
    }
    return FC_OK;
}

static fc_status_t mp4_parse_stts(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint32_t count = 0;
    uint32_t i = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    count = mp4_u32be(ctx->data + payload + 4u);
    st = mp4_check_entries(payload_len, 8u, count, 8u);
    if (st != FC_OK) {
        return st;
    }
    fc_mem_free(NULL, track->stts);
    track->stts = NULL;
    track->stts_count = 0;
    st = mp4_alloc_array((size_t)count, sizeof(mp4_stts_entry_t), (void **)&track->stts);
    if (st != FC_OK) {
        return st;
    }
    track->stts_count = (size_t)count;
    for (i = 0; i < count; i++) {
        const uint8_t *p = ctx->data + payload + 8u + (size_t)i * 8u;

        track->stts[i].count = mp4_u32be(p);
        track->stts[i].delta = mp4_u32be(p + 4u);
    }
    return FC_OK;
}

static fc_status_t mp4_parse_ctts(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint32_t count = 0;
    uint32_t i = 0;
    uint8_t version = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    version = ctx->data[payload];
    if (version > 1u) {
        return FC_ERR_INVALID_FORMAT;
    }
    count = mp4_u32be(ctx->data + payload + 4u);
    st = mp4_check_entries(payload_len, 8u, count, 8u);
    if (st != FC_OK) {
        return st;
    }
    fc_mem_free(NULL, track->ctts);
    track->ctts = NULL;
    track->ctts_count = 0;
    st = mp4_alloc_array((size_t)count, sizeof(mp4_ctts_entry_t), (void **)&track->ctts);
    if (st != FC_OK) {
        return st;
    }
    track->ctts_count = (size_t)count;
    for (i = 0; i < count; i++) {
        const uint8_t *p = ctx->data + payload + 8u + (size_t)i * 8u;
        uint32_t raw = mp4_u32be(p + 4u);

        track->ctts[i].count = mp4_u32be(p);
        if (version == 1u) {
            /* Signed offset, decoded without implementation-defined casts. */
            track->ctts[i].offset =
                (raw & 0x80000000u) ? (int64_t)raw - 4294967296LL : (int64_t)raw;
        } else {
            track->ctts[i].offset = (int64_t)raw;
        }
    }
    return FC_OK;
}

static fc_status_t mp4_parse_stss(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint32_t count = 0;
    uint32_t i = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    count = mp4_u32be(ctx->data + payload + 4u);
    st = mp4_check_entries(payload_len, 8u, count, 4u);
    if (st != FC_OK) {
        return st;
    }
    fc_mem_free(NULL, track->stss);
    track->stss = NULL;
    track->stss_count = 0;
    track->have_stss = 1;
    st = mp4_alloc_array((size_t)count, sizeof(uint32_t), (void **)&track->stss);
    if (st != FC_OK) {
        return st;
    }
    track->stss_count = (size_t)count;
    for (i = 0; i < count; i++) {
        track->stss[i] = mp4_u32be(ctx->data + payload + 8u + (size_t)i * 4u);
    }
    return FC_OK;
}

static fc_status_t mp4_parse_stsz(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint32_t sample_size = 0;
    uint32_t count = 0;
    uint32_t i = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 12u) {
        return FC_ERR_INVALID_FORMAT;
    }
    sample_size = mp4_u32be(ctx->data + payload + 4u);
    count = mp4_u32be(ctx->data + payload + 8u);
    fc_mem_free(NULL, track->sample_sizes);
    track->sample_sizes = NULL;
    track->constant_sample_size = sample_size;
    track->sample_count = count;
    track->have_stsz = 1;
    if (sample_size == 0u) {
        st = mp4_check_entries(payload_len, 12u, count, 4u);
        if (st != FC_OK) {
            return st;
        }
        st = mp4_alloc_array((size_t)count, sizeof(uint32_t), (void **)&track->sample_sizes);
        if (st != FC_OK) {
            return st;
        }
        for (i = 0; i < count; i++) {
            track->sample_sizes[i] = mp4_u32be(ctx->data + payload + 12u + (size_t)i * 4u);
        }
    }
    return FC_OK;
}

static fc_status_t mp4_parse_stsc(const mp4_ctx_t *ctx, const mp4_box_t *box, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    uint32_t count = 0;
    uint32_t i = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    count = mp4_u32be(ctx->data + payload + 4u);
    st = mp4_check_entries(payload_len, 8u, count, 12u);
    if (st != FC_OK) {
        return st;
    }
    fc_mem_free(NULL, track->stsc);
    track->stsc = NULL;
    track->stsc_count = 0;
    st = mp4_alloc_array((size_t)count, sizeof(mp4_stsc_entry_t), (void **)&track->stsc);
    if (st != FC_OK) {
        return st;
    }
    track->stsc_count = (size_t)count;
    for (i = 0; i < count; i++) {
        const uint8_t *p = ctx->data + payload + 8u + (size_t)i * 12u;

        track->stsc[i].first_chunk = mp4_u32be(p);
        track->stsc[i].samples_per_chunk = mp4_u32be(p + 4u);
        track->stsc[i].description_index = mp4_u32be(p + 8u);
    }
    return FC_OK;
}

static fc_status_t mp4_parse_chunk_offsets(const mp4_ctx_t *ctx, const mp4_box_t *box,
                                           int is64, mp4_track_t *track)
{
    size_t payload = mp4_box_payload(box);
    size_t payload_len = mp4_box_payload_len(box);
    size_t entry_size = is64 ? 8u : 4u;
    uint32_t count = 0;
    uint32_t i = 0;
    fc_status_t st = FC_OK;

    if (payload_len < 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    count = mp4_u32be(ctx->data + payload + 4u);
    st = mp4_check_entries(payload_len, 8u, count, entry_size);
    if (st != FC_OK) {
        return st;
    }
    fc_mem_free(NULL, track->chunk_offsets);
    track->chunk_offsets = NULL;
    track->chunk_count = 0;
    st = mp4_alloc_array((size_t)count, sizeof(uint64_t), (void **)&track->chunk_offsets);
    if (st != FC_OK) {
        return st;
    }
    track->chunk_count = (size_t)count;
    for (i = 0; i < count; i++) {
        const uint8_t *p = ctx->data + payload + 8u + (size_t)i * entry_size;

        track->chunk_offsets[i] = is64 ? mp4_u64be(p) : (uint64_t)mp4_u32be(p);
    }
    return FC_OK;
}

static fc_status_t mp4_parse_stbl(const mp4_ctx_t *ctx, const mp4_box_t *stbl, mp4_track_t *track)
{
    size_t pos = mp4_box_payload(stbl);
    fc_status_t st = FC_OK;

    while (pos < stbl->end) {
        mp4_box_t box;
        size_t next = 0;

        st = mp4_read_box(ctx, pos, stbl->end, &box, &next);
        if (st != FC_OK) {
            return st;
        }
        if (mp4_box_eq(&box, "stz2") || mp4_box_eq(&box, "senc")) {
            return FC_ERR_UNSUPPORTED;
        } else if (mp4_box_eq(&box, "stsd")) {
            st = mp4_parse_stsd(ctx, &box, track);
        } else if (mp4_box_eq(&box, "stts")) {
            st = mp4_parse_stts(ctx, &box, track);
        } else if (mp4_box_eq(&box, "ctts")) {
            st = mp4_parse_ctts(ctx, &box, track);
        } else if (mp4_box_eq(&box, "stss")) {
            st = mp4_parse_stss(ctx, &box, track);
        } else if (mp4_box_eq(&box, "stsz")) {
            st = mp4_parse_stsz(ctx, &box, track);
        } else if (mp4_box_eq(&box, "stsc")) {
            st = mp4_parse_stsc(ctx, &box, track);
        } else if (mp4_box_eq(&box, "stco")) {
            st = mp4_parse_chunk_offsets(ctx, &box, 0, track);
        } else if (mp4_box_eq(&box, "co64")) {
            st = mp4_parse_chunk_offsets(ctx, &box, 1, track);
        }
        /* Everything else (sgpd, sbgp, ...) is skipped. */
        if (st != FC_OK) {
            return st;
        }
        pos = next;
    }
    return FC_OK;
}

static fc_status_t mp4_parse_minf(const mp4_ctx_t *ctx, const mp4_box_t *minf, mp4_track_t *track)
{
    size_t pos = mp4_box_payload(minf);
    fc_status_t st = FC_OK;

    while (pos < minf->end) {
        mp4_box_t box;
        size_t next = 0;

        st = mp4_read_box(ctx, pos, minf->end, &box, &next);
        if (st != FC_OK) {
            return st;
        }
        if (mp4_box_eq(&box, "stbl")) {
            st = mp4_parse_stbl(ctx, &box, track);
            if (st != FC_OK) {
                return st;
            }
        }
        /* vmhd/smhd/dinf and anything else are skipped. */
        pos = next;
    }
    return FC_OK;
}

static fc_status_t mp4_parse_mdia(const mp4_ctx_t *ctx, const mp4_box_t *mdia, mp4_track_t *track)
{
    size_t pos = mp4_box_payload(mdia);
    fc_status_t st = FC_OK;

    while (pos < mdia->end) {
        mp4_box_t box;
        size_t next = 0;

        st = mp4_read_box(ctx, pos, mdia->end, &box, &next);
        if (st != FC_OK) {
            return st;
        }
        if (mp4_box_eq(&box, "mdhd")) {
            st = mp4_parse_mdhd(ctx, &box, track);
        } else if (mp4_box_eq(&box, "hdlr")) {
            st = mp4_parse_hdlr(ctx, &box, track);
        } else if (mp4_box_eq(&box, "minf")) {
            st = mp4_parse_minf(ctx, &box, track);
        }
        if (st != FC_OK) {
            return st;
        }
        pos = next;
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Sample generation                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t idx;
    uint32_t remaining;
    uint32_t delta;
} mp4_stts_cursor_t;

typedef struct {
    size_t idx;
    uint32_t remaining;
    int64_t offset;
} mp4_ctts_cursor_t;

static uint32_t mp4_stts_next(const mp4_track_t *track, mp4_stts_cursor_t *cursor)
{
    if (cursor->remaining == 0u) {
        while (cursor->idx < track->stts_count && track->stts[cursor->idx].count == 0u) {
            cursor->idx++;
        }
        if (cursor->idx >= track->stts_count) {
            cursor->delta = 0;
            return 0;
        }
        cursor->remaining = track->stts[cursor->idx].count;
        cursor->delta = track->stts[cursor->idx].delta;
        cursor->idx++;
    }
    if (cursor->remaining > 0u) {
        cursor->remaining--;
    }
    return cursor->delta;
}

static int64_t mp4_ctts_next(const mp4_track_t *track, mp4_ctts_cursor_t *cursor)
{
    if (cursor->remaining == 0u) {
        while (cursor->idx < track->ctts_count && track->ctts[cursor->idx].count == 0u) {
            cursor->idx++;
        }
        if (cursor->idx >= track->ctts_count) {
            cursor->offset = 0;
            return 0;
        }
        cursor->remaining = track->ctts[cursor->idx].count;
        cursor->offset = track->ctts[cursor->idx].offset;
        cursor->idx++;
    }
    if (cursor->remaining > 0u) {
        cursor->remaining--;
    }
    return cursor->offset;
}

static int mp4_stsc_cmp(const void *a, const void *b)
{
    const mp4_stsc_entry_t *ea = (const mp4_stsc_entry_t *)a;
    const mp4_stsc_entry_t *eb = (const mp4_stsc_entry_t *)b;

    if (ea->first_chunk < eb->first_chunk) {
        return -1;
    }
    if (ea->first_chunk > eb->first_chunk) {
        return 1;
    }
    return 0;
}

static int64_t mp4_track_fallback_duration_us(const mp4_track_t *track)
{
    if (track->have_mdhd && track->timescale != 0u) {
        return mp4_time_us_sat(track->mdhd_duration, track->timescale);
    }
    return -1;
}

static fc_status_t mp4_generate_samples(const mp4_ctx_t *ctx, const mp4_track_t *track,
                                        uint32_t stream_index)
{
    fc_parsed_stream_t *stream = &ctx->out->streams[stream_index];
    uint64_t sample_count = (uint64_t)track->sample_count;
    uint64_t implied = 0;
    size_t chunk = 0;
    uint64_t sample_index = 0;
    mp4_stts_cursor_t stts_cursor;
    mp4_ctts_cursor_t ctts_cursor;
    size_t stss_index = 0;
    uint64_t dts_raw = 0;
    int64_t last_pts_us = 0;
    uint32_t last_delta = 0;
    int have_last = 0;
    fc_status_t st = FC_OK;
    uint32_t *per_chunk_counts = NULL;
    mp4_stsc_entry_t *stsc_copy = NULL;

    stream->info.duration_us = mp4_track_fallback_duration_us(track);
    if (sample_count == 0u) {
        return FC_OK;
    }
    /* Each real sample occupies at least one byte (zero-size samples are a
       degenerate case the slack covers for tiny files), so a declared count
       far beyond the input size is a corrupt table, not a huge movie. */
    if (sample_count > (uint64_t)ctx->len + 1024u) {
        return FC_ERR_INVALID_FORMAT;
    }

    /* Precompute per-chunk sample counts once (sorted stsc cursor), so a
       corrupt stsc cannot drive an unbounded add loop and the mapping is
       linear instead of rescanning every entry per chunk. The implied
       total must match stsz exactly. */
    {
        const mp4_stsc_entry_t *stsc_sorted = track->stsc;
        size_t entry_i = 0;
        uint32_t cur = 0;
        int have_cur = 0;
        int sorted = 1;
        size_t i = 0;

        for (i = 1; i < track->stsc_count; i++) {
            if (track->stsc[i].first_chunk < track->stsc[i - 1].first_chunk) {
                sorted = 0;
                break;
            }
        }
        if (!sorted && track->stsc_count > 0u) {
            st = mp4_alloc_array(track->stsc_count, sizeof(mp4_stsc_entry_t),
                                 (void **)&stsc_copy);
            if (st != FC_OK) {
                return st;
            }
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(stsc_copy, track->stsc,
                   track->stsc_count * sizeof(mp4_stsc_entry_t));
            qsort(stsc_copy, track->stsc_count, sizeof(mp4_stsc_entry_t), mp4_stsc_cmp);
            stsc_sorted = stsc_copy;
        }
        st = mp4_alloc_array(track->chunk_count, sizeof(uint32_t),
                             (void **)&per_chunk_counts);
        if (st != FC_OK) {
            fc_mem_free(NULL, stsc_copy);
            return st;
        }
        for (chunk = 0; chunk < track->chunk_count; chunk++) {
            while (entry_i < track->stsc_count &&
                   (uint64_t)stsc_sorted[entry_i].first_chunk <= (uint64_t)chunk + 1u) {
                cur = stsc_sorted[entry_i].samples_per_chunk;
                have_cur = 1;
                entry_i++;
            }
            if (!have_cur) {
                fc_mem_free(NULL, per_chunk_counts);
                fc_mem_free(NULL, stsc_copy);
                return FC_ERR_INVALID_FORMAT;
            }
            per_chunk_counts[chunk] = cur;
            implied = mp4_add_sat_u64(implied, (uint64_t)cur);
            if (implied > sample_count) {
                fc_mem_free(NULL, per_chunk_counts);
                fc_mem_free(NULL, stsc_copy);
                return FC_ERR_INVALID_FORMAT;
            }
        }
        if (implied != sample_count) {
            fc_mem_free(NULL, per_chunk_counts);
            fc_mem_free(NULL, stsc_copy);
            return FC_ERR_INVALID_FORMAT;
        }
        /* per_chunk_counts and stsc_copy stay alive for the generation
           loop below; every exit path from here frees both. */
    }

    if (!track->format_is_audio && track->timescale != 0u) {
        size_t i = 0;

        for (i = 0; i < track->stts_count; i++) {
            if (track->stts[i].count != 0u && track->stts[i].delta != 0u) {
                stream->info.fps_num = track->timescale;
                stream->info.fps_den = track->stts[i].delta;
                break;
            }
        }
    }

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&stts_cursor, 0, sizeof(stts_cursor));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&ctts_cursor, 0, sizeof(ctts_cursor));
    for (chunk = 0; chunk < track->chunk_count; chunk++) {
        uint32_t per_chunk = 0;
        uint64_t offset = track->chunk_offsets[chunk];
        uint32_t s = 0;

        per_chunk = per_chunk_counts[chunk];
        for (s = 0; s < per_chunk; s++) {
            uint32_t size = 0;
            uint32_t delta = 0;
            int64_t offset_media = 0;
            int64_t dts_us = 0;
            int64_t pts_us = 0;
            int is_keyframe = 1;

            if (sample_index >= sample_count) {
                fc_mem_free(NULL, per_chunk_counts);
                fc_mem_free(NULL, stsc_copy);
                return FC_ERR_INVALID_FORMAT;
            }
            size = (track->constant_sample_size != 0u)
                       ? track->constant_sample_size
                       : track->sample_sizes[sample_index];
            if (offset > (uint64_t)ctx->len || (uint64_t)size > (uint64_t)ctx->len - offset) {
                fc_mem_free(NULL, per_chunk_counts);
                fc_mem_free(NULL, stsc_copy);
                return FC_ERR_INVALID_FORMAT;
            }

            delta = mp4_stts_next(track, &stts_cursor);
            offset_media = mp4_ctts_next(track, &ctts_cursor);
            dts_us = mp4_time_us_sat(dts_raw, track->timescale);
            pts_us = mp4_add_sat(
                dts_us, mp4_signed_time_us_sat(offset_media, track->timescale));

            if (track->have_stss) {
                uint64_t sample_number = sample_index + 1u;

                while (stss_index < track->stss_count &&
                       (uint64_t)track->stss[stss_index] < sample_number) {
                    stss_index++;
                }
                is_keyframe = (stss_index < track->stss_count &&
                               (uint64_t)track->stss[stss_index] == sample_number)
                                  ? 1
                                  : 0;
            }

            st = fc_parsed_add_sample(ctx->out, stream_index, offset, size, pts_us, dts_us,
                                      is_keyframe);
            if (st != FC_OK) {
                fc_mem_free(NULL, per_chunk_counts);
                fc_mem_free(NULL, stsc_copy);
                return st;
            }
            last_pts_us = pts_us;
            last_delta = delta;
            have_last = 1;
            sample_index++;
            dts_raw = mp4_add_sat_u64(dts_raw, (uint64_t)delta);
            if ((uint64_t)size > UINT64_MAX - offset) {
                fc_mem_free(NULL, per_chunk_counts);
                fc_mem_free(NULL, stsc_copy);
                return FC_ERR_INVALID_FORMAT;
            }
            offset += (uint64_t)size;
        }
    }
    if (sample_index != sample_count) {
        fc_mem_free(NULL, per_chunk_counts);
        fc_mem_free(NULL, stsc_copy);
        return FC_ERR_INVALID_FORMAT;
    }
    if (have_last && track->stts_count > 0u && track->timescale != 0u) {
        stream->info.duration_us =
            mp4_add_sat(last_pts_us, mp4_time_us_sat((uint64_t)last_delta, track->timescale));
    }
    fc_mem_free(NULL, per_chunk_counts);
    fc_mem_free(NULL, stsc_copy);
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* trak / moov / top level                                            */
/* ------------------------------------------------------------------ */

static fc_status_t mp4_parse_trak(const mp4_ctx_t *ctx, const mp4_box_t *trak)
{
    mp4_track_t track;
    size_t pos = mp4_box_payload(trak);
    fc_status_t st = FC_OK;
    uint32_t stream_index = 0;
    fc_parsed_stream_t *stream = NULL;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&track, 0, sizeof(track));
    while (pos < trak->end) {
        mp4_box_t box;
        size_t next = 0;

        st = mp4_read_box(ctx, pos, trak->end, &box, &next);
        if (st != FC_OK) {
            mp4_track_clear(&track);
            return st;
        }
        if (mp4_box_eq(&box, "mdia")) {
            st = mp4_parse_mdia(ctx, &box, &track);
            if (st != FC_OK) {
                mp4_track_clear(&track);
                return st;
            }
        }
        /* tkhd, edts/elst and udta are skipped. */
        pos = next;
    }

    if (track.have_handler && (mp4_type_eq(track.handler, "hint") ||
                               mp4_type_eq(track.handler, "meta"))) {
        mp4_track_clear(&track);
        return FC_OK;
    }
    if (!track.have_stsd) {
        mp4_track_clear(&track);
        return FC_ERR_INVALID_FORMAT;
    }
    if (ctx->out->stream_count >= FC_VIDEO_MAX_STREAMS) {
        mp4_track_clear(&track);
        return FC_ERR_INVALID_FORMAT;
    }
    if (track.sample_count != 0u &&
        (!track.have_stsz || track.stsc_count == 0u || track.chunk_count == 0u)) {
        mp4_track_clear(&track);
        return FC_ERR_INVALID_FORMAT;
    }

    stream_index = ctx->out->stream_count;
    ctx->out->stream_count = stream_index + 1u;
    stream = &ctx->out->streams[stream_index];
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&stream->info, 0, sizeof(stream->info));
    stream->info.codec = track.codec;
    stream->info.is_audio = track.format_is_audio ? 1 : 0;
    stream->info.width = track.format_is_audio ? 0u : track.width;
    stream->info.height = track.format_is_audio ? 0u : track.height;
    stream->info.sample_rate = track.format_is_audio ? track.sample_rate : 0u;
    stream->info.channels = track.format_is_audio ? track.channels : 0u;
    stream->info.duration_us = -1;
    stream->info.fps_num = 0;
    stream->info.fps_den = 0;

    if (track.codec_private_size > 0u) {
        st = fc_parsed_set_codec_private(ctx->out, stream_index, track.codec_private,
                                         track.codec_private_size);
        if (st != FC_OK) {
            mp4_track_clear(&track);
            return st;
        }
    }

    st = mp4_generate_samples(ctx, &track, stream_index);
    mp4_track_clear(&track);
    return st;
}

static fc_status_t mp4_parse_moov(const mp4_ctx_t *ctx, const mp4_box_t *moov)
{
    size_t pos = mp4_box_payload(moov);
    fc_status_t st = FC_OK;

    while (pos < moov->end) {
        mp4_box_t box;
        size_t next = 0;

        st = mp4_read_box(ctx, pos, moov->end, &box, &next);
        if (st != FC_OK) {
            return st;
        }
        if (mp4_box_eq(&box, "mvhd")) {
            st = mp4_parse_mvhd(ctx, &box);
        } else if (mp4_box_eq(&box, "trak")) {
            st = mp4_parse_trak(ctx, &box);
        }
        /* udta/meta and anything else are skipped whole. */
        if (st != FC_OK) {
            return st;
        }
        pos = next;
    }
    return FC_OK;
}

fc_status_t fc_mp4_parse_container(const uint8_t *data, size_t len, fc_parsed_container_t *out)
{
    mp4_ctx_t ctx;
    size_t pos = 0;
    int have_moov = 0;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_parsed_container_init(out);
    out->duration_us = -1;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        st = FC_ERR_TRUNCATED;
        goto fail;
    }
    ctx.data = data;
    ctx.len = len;
    ctx.out = out;

    while (pos < len) {
        mp4_box_t box;
        size_t next = 0;

        st = mp4_read_box(&ctx, pos, len, &box, &next);
        if (st != FC_OK) {
            goto fail;
        }
        if (mp4_box_eq(&box, "moof")) {
            st = FC_ERR_UNSUPPORTED;
            goto fail;
        }
        if (mp4_box_eq(&box, "moov")) {
            have_moov = 1;
            st = mp4_parse_moov(&ctx, &box);
            if (st != FC_OK) {
                goto fail;
            }
        }
        /* ftyp/styp, mdat, free/skip and unknown boxes are skipped by size;
           udta/meta at top level are skipped whole as well. */
        pos = next;
    }
    if (!have_moov || out->stream_count == 0u) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    return FC_OK;

fail:
    fc_parsed_container_free(out);
    fc_parsed_container_init(out);
    out->duration_us = -1;
    return st;
}
