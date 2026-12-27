#include "fc_container_internal.h"
#include "framecore/fc_error.h"
#include "framecore/fc_video.h"
#include <stdint.h>

#include <math.h>
#include <string.h>

/* EBML/Matroska/WebM parser producing the internal fc_parsed_container_t
   model. Samples borrow offsets into the caller's buffer.
   Notes:
   - CRC-32 elements (0xBF) are skipped without verification: the checksum
     covers following elements and verifying it is not worth the complexity.
   - Unknown data size is accepted only for Segment/Cluster (to parent end);
     on a leaf element it is FC_ERR_INVALID_FORMAT.
   - A SimpleBlock/Block track vint holds the TrackNumber directly (verified
     against ffmpeg output). If a block references undeclared track 0 while
     TrackNumber 1 exists, the file is treated as 0-based (value+1) from
     then on, for encoders that store TrackNumber-1. Samples for skipped or
     undeclared tracks are skipped, not errors (subtitle tracks etc.). */

#define FC_MKV_MAX_DEPTH 32
#define FC_MKV_MAX_TRACK_MAP 128u

#define FC_MKV_ID_EBML 0x1A45DFA3u
#define FC_MKV_ID_DOCTYPE 0x4282u
#define FC_MKV_ID_SEGMENT 0x18538067u
#define FC_MKV_ID_INFO 0x1549A966u
#define FC_MKV_ID_TIMESTAMP_SCALE 0x2AD7B1u
#define FC_MKV_ID_DURATION 0x4489u
#define FC_MKV_ID_TRACKS 0x1654AE6Bu
#define FC_MKV_ID_TRACK_ENTRY 0xAEu
#define FC_MKV_ID_TRACK_NUMBER 0xD7u
#define FC_MKV_ID_TRACK_TYPE 0x83u
#define FC_MKV_ID_DEFAULT_DURATION 0x23E383u
#define FC_MKV_ID_CODEC_ID 0x86u
#define FC_MKV_ID_CODEC_PRIVATE 0x63A2u
#define FC_MKV_ID_VIDEO 0xE0u
#define FC_MKV_ID_PIXEL_WIDTH 0xB0u
#define FC_MKV_ID_PIXEL_HEIGHT 0xBAu
#define FC_MKV_ID_AUDIO 0xE1u
#define FC_MKV_ID_SAMPLING_FREQUENCY 0xB5u
#define FC_MKV_ID_CHANNELS 0x9Fu
#define FC_MKV_ID_CLUSTER 0x1F43B675u
#define FC_MKV_ID_CLUSTER_TIMESTAMP 0xE7u
#define FC_MKV_ID_SIMPLE_BLOCK 0xA3u
#define FC_MKV_ID_BLOCK_GROUP 0xA0u
#define FC_MKV_ID_BLOCK 0xA1u

typedef struct {
    uint32_t id;
    uint64_t size; /* valid when unknown_size == 0 */
    int unknown_size;
    size_t data_start;
    size_t data_end;
    size_t next_pos;
} fc_mkv_elem_t;

typedef struct {
    uint64_t track_number;
    int32_t stream_index; /* -1: declared but skipped */
} fc_mkv_track_map_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    fc_parsed_container_t *out;
    uint64_t timescale_ns;
    double info_duration_units;
    int has_info_duration;
    fc_mkv_track_map_t track_map[FC_MKV_MAX_TRACK_MAP];
    size_t track_map_count;
    uint64_t track_entry_count;
    int track_zero_based;
    int64_t max_pts_us;
    int has_samples;
} fc_mkv_ctx_t;

typedef struct {
    uint64_t track_number;
    int has_track_number;
    uint64_t track_type;
    int has_track_type;
    uint64_t default_duration;
    int has_default_duration;
    char codec_id[64];
    size_t codec_id_len;
    const uint8_t *codec_private;
    size_t codec_private_len;
    uint32_t width;
    uint32_t height;
    double sample_frequency;
    int has_sample_frequency;
    uint32_t channels;
} fc_mkv_track_tmp_t;

/* ------------------------------------------------------------------ */
/* EBML low-level readers (all bounded by limit)                       */
/* ------------------------------------------------------------------ */

static int fc_mkv_vint_width(uint8_t first)
{
    int width = 1;
    uint8_t mask = 0x80u;

    if (first == 0u) {
        return 0;
    }
    while ((first & mask) == 0u) {
        width++;
        mask = (uint8_t)(mask >> 1u);
    }
    return width;
}

static fc_status_t fc_mkv_read_id(const uint8_t *data, size_t limit, size_t *pos, uint32_t *out)
{
    uint8_t first = 0;
    int width = 0;
    int i = 0;
    uint32_t value = 0;

    if (*pos >= limit) {
        return FC_ERR_TRUNCATED;
    }
    first = data[*pos];
    width = fc_mkv_vint_width(first);
    if (width == 0 || width > 4) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (limit - *pos < (size_t)width) {
        return FC_ERR_TRUNCATED;
    }
    for (i = 0; i < width; i++) {
        value = (value << 8) | (uint32_t)data[*pos + (size_t)i];
    }
    *out = value;
    *pos += (size_t)width;
    return FC_OK;
}

static fc_status_t fc_mkv_read_vint(const uint8_t *data, size_t limit, size_t *pos,
                                    uint64_t *out_value, int *out_width)
{
    uint8_t first = 0;
    int width = 0;
    int i = 0;
    uint64_t value = 0;

    if (*pos >= limit) {
        return FC_ERR_TRUNCATED;
    }
    first = data[*pos];
    width = fc_mkv_vint_width(first);
    if (width == 0 || width > 8) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (limit - *pos < (size_t)width) {
        return FC_ERR_TRUNCATED;
    }
    value = (uint64_t)(first & (uint8_t)(width < 8 ? (uint8_t)((1u << (size_t)(8 - width)) - 1u)
                                                  : (uint8_t)0u));
    for (i = 1; i < width; i++) {
        value = (value << 8) | (uint64_t)data[*pos + (size_t)i];
    }
    *out_value = value;
    if (out_width != NULL) {
        *out_width = width;
    }
    *pos += (size_t)width;
    return FC_OK;
}

static fc_status_t fc_mkv_read_signed_vint(const uint8_t *data, size_t limit, size_t *pos,
                                           int64_t *out)
{
    uint64_t value = 0;
    int width = 0;
    uint64_t bias = 0;
    fc_status_t st = fc_mkv_read_vint(data, limit, pos, &value, &width);

    if (st != FC_OK) {
        return st;
    }
    /* Signed vint: bias by 2^(7*width-1)-1. */
    bias = (width >= 8) ? ((1ULL << 55) - 1ULL) : ((1ULL << (size_t)(7 * width - 1)) - 1ULL);
    *out = (int64_t)value - (int64_t)bias;
    return FC_OK;
}

/* Parses one element header at *pos within [0, limit). On success *pos is
   left at the element data start and elem describes the data range. */
static fc_status_t fc_mkv_parse_element(const uint8_t *data, size_t limit, size_t *pos,
                                        fc_mkv_elem_t *elem)
{
    size_t cursor = *pos;
    uint32_t id = 0;
    uint64_t size_value = 0;
    int size_width = 0;
    uint64_t all_ones = 0;
    int unknown = 0;
    fc_status_t st = FC_OK;

    st = fc_mkv_read_id(data, limit, &cursor, &id);
    if (st != FC_OK) {
        return st;
    }
    st = fc_mkv_read_vint(data, limit, &cursor, &size_value, &size_width);
    if (st != FC_OK) {
        return st;
    }
    all_ones = (size_width >= 8) ? ((1ULL << 56) - 1ULL)
                                 : ((1ULL << (size_t)(7 * size_width)) - 1ULL);
    unknown = (size_value == all_ones);

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(elem, 0, sizeof(*elem));
    elem->id = id;
    elem->size = size_value;
    elem->unknown_size = unknown;
    elem->data_start = cursor;
    if (unknown) {
        if (id != FC_MKV_ID_SEGMENT && id != FC_MKV_ID_CLUSTER) {
            return FC_ERR_INVALID_FORMAT;
        }
        elem->data_end = limit;
        elem->next_pos = limit;
    } else {
        if (size_value > (uint64_t)(limit - cursor)) {
            return FC_ERR_TRUNCATED;
        }
        elem->data_end = cursor + (size_t)size_value;
        elem->next_pos = elem->data_end;
    }
    *pos = cursor;
    return FC_OK;
}

static fc_status_t fc_mkv_elem_uint(const uint8_t *data, const fc_mkv_elem_t *elem, uint64_t *out)
{
    size_t n = elem->data_end - elem->data_start;
    size_t i = 0;
    uint64_t value = 0;

    if (n == 0u || n > 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    for (i = 0; i < n; i++) {
        value = (value << 8) | (uint64_t)data[elem->data_start + i];
    }
    *out = value;
    return FC_OK;
}

static fc_status_t fc_mkv_elem_sint(const uint8_t *data, const fc_mkv_elem_t *elem, int64_t *out)
{
    size_t n = elem->data_end - elem->data_start;
    size_t i = 0;
    uint64_t value = 0;

    if (n == 0u || n > 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    for (i = 0; i < n; i++) {
        value = (value << 8) | (uint64_t)data[elem->data_start + i];
    }
    if (n == 8u) {
        *out = (int64_t)value;
    } else {
        int bits = (int)(n * 8u);
        uint64_t sign_bit = 1ULL << (size_t)(bits - 1);
        if ((value & sign_bit) != 0u) {
            *out = (int64_t)value - (int64_t)(1ULL << (size_t)bits);
        } else {
            *out = (int64_t)value;
        }
    }
    return FC_OK;
}

static fc_status_t fc_mkv_elem_double(const uint8_t *data, const fc_mkv_elem_t *elem, double *out)
{
    size_t n = elem->data_end - elem->data_start;
    size_t i = 0;
    const uint8_t *p = data + elem->data_start;

    if (n == 4u) {
        uint32_t bits = 0;
        float f = 0.0f;
        for (i = 0; i < 4u; i++) {
            bits = (bits << 8) | (uint32_t)p[i];
        }
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(&f, &bits, sizeof(f));
        *out = (double)f;
        return FC_OK;
    }
    if (n == 8u) {
        uint64_t bits = 0;
        double d = 0.0;
        for (i = 0; i < 8u; i++) {
            bits = (bits << 8) | (uint64_t)p[i];
        }
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(&d, &bits, sizeof(d));
        *out = d;
        return FC_OK;
    }
    return FC_ERR_INVALID_FORMAT;
}

static int fc_mkv_elem_string_equals(const uint8_t *data, const fc_mkv_elem_t *elem,
                                     const char *expected)
{
    size_t n = elem->data_end - elem->data_start;
    size_t elen = strlen(expected);

    while (n > 0u && data[elem->data_start + n - 1u] == 0u) {
        n--;
    }
    if (n != elen) {
        return 0;
    }
    return memcmp(data + elem->data_start, expected, elen) == 0;
}

/* ------------------------------------------------------------------ */
/* Checked arithmetic and time conversion                              */
/* ------------------------------------------------------------------ */

static fc_status_t fc_mkv_mul_i64_u64(int64_t a, uint64_t b, int64_t *out)
{
    uint64_t mag = 0;
    uint64_t limit = 0;
    uint64_t prod = 0;

    if (a >= 0) {
        mag = (uint64_t)a;
        limit = (uint64_t)INT64_MAX;
    } else {
        mag = (uint64_t)(-(a + 1)) + 1u;
        limit = (uint64_t)INT64_MAX + 1u;
    }
    if (mag != 0u && b > limit / mag) {
        return FC_ERR_OVERFLOW;
    }
    prod = mag * b;
    if (a >= 0) {
        *out = (int64_t)prod;
    } else if (prod == (uint64_t)INT64_MAX + 1u) {
        *out = INT64_MIN;
    } else {
        *out = -(int64_t)prod;
    }
    return FC_OK;
}

static fc_status_t fc_mkv_add_i64(int64_t a, int64_t b, int64_t *out)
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

/* ticks * scale_ns / 1000 by decomposition: ticks*(scale/1000) +
   ticks*(scale%1000)/1000. Both terms share the sign of ticks, so the
   truncated decomposition equals the direct truncated quotient. */
static fc_status_t fc_mkv_ticks_to_us(int64_t ticks, uint64_t scale_ns, int64_t *out)
{
    uint64_t q = scale_ns / 1000u;
    uint64_t r = scale_ns % 1000u;
    int64_t part1 = 0;
    int64_t part2 = 0;
    fc_status_t st = fc_mkv_mul_i64_u64(ticks, q, &part1);

    if (st != FC_OK) {
        return st;
    }
    st = fc_mkv_mul_i64_u64(ticks, r, &part2);
    if (st != FC_OK) {
        return st;
    }
    part2 /= 1000;
    return fc_mkv_add_i64(part1, part2, out);
}

static uint64_t fc_mkv_gcd_u64(uint64_t a, uint64_t b)
{
    while (b != 0u) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* ------------------------------------------------------------------ */
/* Track number map                                                    */
/* ------------------------------------------------------------------ */

static void fc_mkv_track_map_add(fc_mkv_ctx_t *ctx, uint64_t track_number, int32_t stream_index)
{
    size_t i = 0;

    for (i = 0; i < ctx->track_map_count; i++) {
        if (ctx->track_map[i].track_number == track_number) {
            return; /* first declaration wins */
        }
    }
    if (ctx->track_map_count >= FC_MKV_MAX_TRACK_MAP) {
        return; /* further tracks: samples skipped */
    }
    ctx->track_map[ctx->track_map_count].track_number = track_number;
    ctx->track_map[ctx->track_map_count].stream_index = stream_index;
    ctx->track_map_count++;
}

static int fc_mkv_track_map_find(const fc_mkv_ctx_t *ctx, uint64_t track_number,
                                 int32_t *out_index)
{
    size_t i = 0;

    for (i = 0; i < ctx->track_map_count; i++) {
        if (ctx->track_map[i].track_number == track_number) {
            *out_index = ctx->track_map[i].stream_index;
            return 1;
        }
    }
    return 0;
}

static int32_t fc_mkv_lookup_block_track(fc_mkv_ctx_t *ctx, uint64_t track_value)
{
    int32_t index = -1;

    if (ctx->track_zero_based) {
        if (track_value < UINT64_MAX && fc_mkv_track_map_find(ctx, track_value + 1u, &index)) {
            return index;
        }
        if (fc_mkv_track_map_find(ctx, track_value, &index)) {
            return index;
        }
        return -1;
    }
    if (fc_mkv_track_map_find(ctx, track_value, &index)) {
        return index;
    }
    /* Fallback for 0-based track encoders: value+1 is the TrackNumber.
       Seeing undeclared value 0 with TrackNumber 1 declared switches the
       rest of the file to 0-based interpretation. */
    if (track_value < UINT64_MAX && fc_mkv_track_map_find(ctx, track_value + 1u, &index)) {
        if (track_value == 0u) {
            ctx->track_zero_based = 1;
        }
        return index;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Blocks                                                              */
/* ------------------------------------------------------------------ */

static fc_status_t fc_mkv_parse_block(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem,
                                      int64_t cluster_ticks)
{
    const uint8_t *data = ctx->data;
    size_t pos = elem->data_start;
    size_t end = elem->data_end;
    uint64_t track_value = 0;
    int vint_width = 0;
    uint16_t tc_u = 0;
    int32_t timecode = 0;
    uint8_t flags = 0;
    int is_keyframe = 0;
    int lacing = 0;
    size_t frame_count = 1;
    uint64_t lace_sizes[256];
    size_t i = 0;
    uint64_t sum_first = 0;
    uint64_t last_size = 0;
    size_t remaining = 0;
    size_t cursor = 0;
    int32_t stream_index = -1;
    int64_t pts_us = 0;
    fc_status_t st = FC_OK;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(lace_sizes, 0, sizeof(lace_sizes));

    st = fc_mkv_read_vint(data, end, &pos, &track_value, &vint_width);
    if (st != FC_OK) {
        return st;
    }
    if (end - pos < 3u) { /* int16 timecode + flags */
        return FC_ERR_TRUNCATED;
    }
    tc_u = (uint16_t)(((uint16_t)data[pos] << 8) | (uint16_t)data[pos + 1u]);
    pos += 2u;
    timecode = (tc_u >= 32768u) ? (int32_t)tc_u - 65536 : (int32_t)tc_u;
    flags = data[pos];
    pos++;
    is_keyframe = (flags & 0x80u) != 0u;
    lacing = (int)((flags & 0x06u) >> 1u);
    /* Invisible flag 0x08 is ignored. */

    if (lacing != 0) {
        uint8_t lace_count = 0;
        if (pos >= end) {
            return FC_ERR_TRUNCATED;
        }
        lace_count = data[pos];
        pos++;
        frame_count = (size_t)lace_count + 1u;
        if (frame_count > 1u) {
            if (lacing == 1) { /* Xiph */
                for (i = 0; i + 1u < frame_count; i++) {
                    uint64_t sz = 0;
                    for (;;) {
                        uint8_t b = 0;
                        if (pos >= end) {
                            return FC_ERR_TRUNCATED;
                        }
                        b = data[pos];
                        pos++;
                        if (sz > UINT64_MAX - (uint64_t)b) {
                            return FC_ERR_INVALID_FORMAT;
                        }
                        sz += (uint64_t)b;
                        if (b < 255u) {
                            break;
                        }
                    }
                    lace_sizes[i] = sz;
                }
            } else if (lacing == 2) { /* fixed-size */
                uint64_t first_size = 0;
                int w = 0;
                st = fc_mkv_read_vint(data, end, &pos, &first_size, &w);
                if (st != FC_OK) {
                    return st;
                }
                for (i = 0; i + 1u < frame_count; i++) {
                    lace_sizes[i] = first_size;
                }
            } else { /* EBML */
                uint64_t first_size = 0;
                int w = 0;
                st = fc_mkv_read_vint(data, end, &pos, &first_size, &w);
                if (st != FC_OK) {
                    return st;
                }
                lace_sizes[0] = first_size;
                for (i = 1; i + 1u < frame_count; i++) {
                    int64_t delta = 0;
                    int64_t prev = 0;
                    int64_t cur = 0;
                    st = fc_mkv_read_signed_vint(data, end, &pos, &delta);
                    if (st != FC_OK) {
                        return st;
                    }
                    if (lace_sizes[i - 1u] > (uint64_t)INT64_MAX) {
                        return FC_ERR_INVALID_FORMAT;
                    }
                    prev = (int64_t)lace_sizes[i - 1u];
                    st = fc_mkv_add_i64(prev, delta, &cur);
                    if (st != FC_OK) {
                        return FC_ERR_INVALID_FORMAT;
                    }
                    if (cur < 0) {
                        return FC_ERR_INVALID_FORMAT;
                    }
                    lace_sizes[i] = (uint64_t)cur;
                }
            }
        }
    }

    remaining = end - pos;
    for (i = 0; i + 1u < frame_count; i++) {
        if (lace_sizes[i] > (uint64_t)remaining - sum_first) {
            return FC_ERR_INVALID_FORMAT;
        }
        sum_first += lace_sizes[i];
    }
    last_size = (uint64_t)remaining - sum_first;

    stream_index = fc_mkv_lookup_block_track(ctx, track_value);

    if (stream_index >= 0) {
        int64_t total_ticks = 0;
        st = fc_mkv_add_i64(cluster_ticks, (int64_t)timecode, &total_ticks);
        if (st != FC_OK) {
            return st;
        }
        st = fc_mkv_ticks_to_us(total_ticks, ctx->timescale_ns, &pts_us);
        if (st != FC_OK) {
            return st;
        }
    }

    cursor = pos;
    for (i = 0; i < frame_count; i++) {
        uint64_t frame_size = (i + 1u < frame_count) ? lace_sizes[i] : last_size;
        if (stream_index >= 0) {
            if (frame_size > (uint64_t)UINT32_MAX) {
                return FC_ERR_INVALID_FORMAT;
            }
            st = fc_parsed_add_sample(ctx->out, (uint32_t)stream_index, (uint64_t)cursor,
                                      (uint32_t)frame_size, pts_us, pts_us,
                                      (is_keyframe && i == 0u) ? 1 : 0);
            if (st != FC_OK) {
                return st;
            }
            if (!ctx->has_samples || pts_us > ctx->max_pts_us) {
                ctx->max_pts_us = pts_us;
                ctx->has_samples = 1;
            }
        }
        cursor += (size_t)frame_size;
    }
    return FC_OK;
}

static fc_status_t fc_mkv_parse_block_group(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem,
                                            int64_t cluster_ticks, int depth)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    if (depth > FC_MKV_MAX_DEPTH) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_BLOCK) {
            st = fc_mkv_parse_block(ctx, &child, cluster_ticks);
            if (st != FC_OK) {
                return st;
            }
        }
        /* BlockDuration and others are ignored. */
        pos = child.next_pos;
    }
    return FC_OK;
}

static fc_status_t fc_mkv_parse_cluster(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem, int depth)
{
    size_t pos = elem->data_start;
    int64_t cluster_ticks = 0;
    fc_status_t st = FC_OK;

    if (depth > FC_MKV_MAX_DEPTH) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_CLUSTER_TIMESTAMP) {
            /* Signed integer of element-sized width (ffmpeg writes 1-2 bytes). */
            st = fc_mkv_elem_sint(ctx->data, &child, &cluster_ticks);
            if (st != FC_OK) {
                return st;
            }
        } else if (child.id == FC_MKV_ID_SIMPLE_BLOCK) {
            st = fc_mkv_parse_block(ctx, &child, cluster_ticks);
            if (st != FC_OK) {
                return st;
            }
        } else if (child.id == FC_MKV_ID_BLOCK_GROUP) {
            st = fc_mkv_parse_block_group(ctx, &child, cluster_ticks, depth + 1);
            if (st != FC_OK) {
                return st;
            }
        }
        /* Silence/position/CRC/unknown elements are skipped by size. */
        pos = child.next_pos;
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Info / EBML header                                                  */
/* ------------------------------------------------------------------ */

static fc_status_t fc_mkv_parse_info(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem, int depth)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    if (depth > FC_MKV_MAX_DEPTH) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_TIMESTAMP_SCALE) {
            uint64_t v = 0;
            st = fc_mkv_elem_uint(ctx->data, &child, &v);
            if (st != FC_OK) {
                return st;
            }
            if (v == 0u) {
                return FC_ERR_INVALID_FORMAT;
            }
            ctx->timescale_ns = v;
        } else if (child.id == FC_MKV_ID_DURATION) {
            double d = 0.0;
            st = fc_mkv_elem_double(ctx->data, &child, &d);
            if (st != FC_OK) {
                return st;
            }
            ctx->info_duration_units = d;
            ctx->has_info_duration = 1;
        }
        pos = child.next_pos;
    }
    return FC_OK;
}

static fc_status_t fc_mkv_parse_ebml_header(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_DOCTYPE) {
            if (!fc_mkv_elem_string_equals(ctx->data, &child, "matroska") &&
                !fc_mkv_elem_string_equals(ctx->data, &child, "webm")) {
                return FC_ERR_UNSUPPORTED;
            }
        }
        pos = child.next_pos;
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Tracks                                                              */
/* ------------------------------------------------------------------ */

static int fc_mkv_str_equals(const char *s, size_t len, const char *expected)
{
    size_t elen = strlen(expected);
    return len == elen && memcmp(s, expected, elen) == 0;
}

static fc_video_codec_t fc_mkv_video_codec(const fc_mkv_track_tmp_t *tmp)
{
    const char *s = tmp->codec_id;
    size_t n = tmp->codec_id_len;

    if (fc_mkv_str_equals(s, n, "V_MPEG4/ISO/AVC")) {
        return FC_VIDEO_CODEC_H264;
    }
    if (fc_mkv_str_equals(s, n, "V_MPEG4/ISO/SP") || fc_mkv_str_equals(s, n, "V_MPEG4/ISO/ASP")) {
        return FC_VIDEO_CODEC_MPEG4;
    }
    if (fc_mkv_str_equals(s, n, "V_MPEGH/ISO/HEVC")) {
        return FC_VIDEO_CODEC_H265;
    }
    if (fc_mkv_str_equals(s, n, "V_VP8")) {
        return FC_VIDEO_CODEC_VP8;
    }
    if (fc_mkv_str_equals(s, n, "V_VP9")) {
        return FC_VIDEO_CODEC_VP9;
    }
    if (fc_mkv_str_equals(s, n, "V_AV1")) {
        return FC_VIDEO_CODEC_AV1;
    }
    if (fc_mkv_str_equals(s, n, "V_MJPEG")) {
        return FC_VIDEO_CODEC_MJPEG;
    }
    return FC_VIDEO_CODEC_OTHER;
}

static fc_status_t fc_mkv_parse_video_elem(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem,
                                           fc_mkv_track_tmp_t *tmp)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_PIXEL_WIDTH || child.id == FC_MKV_ID_PIXEL_HEIGHT) {
            uint64_t v = 0;
            st = fc_mkv_elem_uint(ctx->data, &child, &v);
            if (st != FC_OK) {
                return st;
            }
            if (v > (uint64_t)UINT32_MAX) {
                return FC_ERR_INVALID_FORMAT;
            }
            if (child.id == FC_MKV_ID_PIXEL_WIDTH) {
                tmp->width = (uint32_t)v;
            } else {
                tmp->height = (uint32_t)v;
            }
        }
        pos = child.next_pos;
    }
    return FC_OK;
}

static fc_status_t fc_mkv_parse_audio_elem(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem,
                                           fc_mkv_track_tmp_t *tmp)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_SAMPLING_FREQUENCY) {
            double f = 0.0;
            st = fc_mkv_elem_double(ctx->data, &child, &f);
            if (st != FC_OK) {
                return st;
            }
            tmp->sample_frequency = f;
            tmp->has_sample_frequency = 1;
        } else if (child.id == FC_MKV_ID_CHANNELS) {
            uint64_t v = 0;
            st = fc_mkv_elem_uint(ctx->data, &child, &v);
            if (st != FC_OK) {
                return st;
            }
            if (v > (uint64_t)UINT32_MAX) {
                return FC_ERR_INVALID_FORMAT;
            }
            tmp->channels = (uint32_t)v;
        }
        pos = child.next_pos;
    }
    return FC_OK;
}

static fc_status_t fc_mkv_parse_track_entry(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem, int depth)
{
    fc_mkv_track_tmp_t tmp;
    size_t pos = elem->data_start;
    uint64_t track_number = 0;
    int is_audio = 0;
    int skip_track = 0;
    int32_t stream_index = -1;
    fc_status_t st = FC_OK;

    if (depth > FC_MKV_MAX_DEPTH) {
        return FC_ERR_INVALID_FORMAT;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&tmp, 0, sizeof(tmp));

    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_TRACK_NUMBER) {
            st = fc_mkv_elem_uint(ctx->data, &child, &tmp.track_number);
            if (st != FC_OK) {
                return st;
            }
            tmp.has_track_number = 1;
        } else if (child.id == FC_MKV_ID_TRACK_TYPE) {
            st = fc_mkv_elem_uint(ctx->data, &child, &tmp.track_type);
            if (st != FC_OK) {
                return st;
            }
            tmp.has_track_type = 1;
        } else if (child.id == FC_MKV_ID_DEFAULT_DURATION) {
            st = fc_mkv_elem_uint(ctx->data, &child, &tmp.default_duration);
            if (st != FC_OK) {
                return st;
            }
            tmp.has_default_duration = 1;
        } else if (child.id == FC_MKV_ID_CODEC_ID) {
            size_t n = child.data_end - child.data_start;
            size_t stored = n < (sizeof(tmp.codec_id) - 1u) ? n : (sizeof(tmp.codec_id) - 1u);
            while (stored > 0u && ctx->data[child.data_start + stored - 1u] == 0u) {
                stored--;
            }
            if (stored > 0u) {
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(tmp.codec_id, ctx->data + child.data_start, stored);
            }
            tmp.codec_id[stored] = '\0';
            tmp.codec_id_len = stored;
        } else if (child.id == FC_MKV_ID_CODEC_PRIVATE) {
            tmp.codec_private = ctx->data + child.data_start;
            tmp.codec_private_len = child.data_end - child.data_start;
        } else if (child.id == FC_MKV_ID_VIDEO) {
            st = fc_mkv_parse_video_elem(ctx, &child, &tmp);
            if (st != FC_OK) {
                return st;
            }
        } else if (child.id == FC_MKV_ID_AUDIO) {
            st = fc_mkv_parse_audio_elem(ctx, &child, &tmp);
            if (st != FC_OK) {
                return st;
            }
        }
        /* ContentEncodings, CRC, etc. are skipped by size. */
        pos = child.next_pos;
    }

    track_number = tmp.has_track_number ? tmp.track_number : (ctx->track_entry_count + 1u);
    ctx->track_entry_count++;

    if (tmp.has_track_type) {
        if (tmp.track_type == 1u) {
            is_audio = 0;
        } else if (tmp.track_type == 2u) {
            is_audio = 1;
        } else {
            skip_track = 1;
        }
    } else if (tmp.codec_id_len >= 2u && memcmp(tmp.codec_id, "A_", 2u) == 0) {
        is_audio = 1;
    } else if (tmp.codec_id_len >= 2u && memcmp(tmp.codec_id, "V_", 2u) == 0) {
        is_audio = 0;
    } else {
        skip_track = 1;
    }

    if (skip_track) {
        fc_mkv_track_map_add(ctx, track_number, -1);
        return FC_OK;
    }

    if (ctx->out->stream_count < FC_VIDEO_MAX_STREAMS) {
        fc_parsed_stream_t *stream = NULL;
        fc_video_stream_info_t *info = NULL;

        stream_index = (int32_t)ctx->out->stream_count;
        ctx->out->stream_count++;
        stream = &ctx->out->streams[(size_t)stream_index];
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(stream, 0, sizeof(*stream));
        info = &stream->info;
        info->duration_us = -1;
        info->is_audio = is_audio;
        if (is_audio) {
            /* No AAC/Opus/... enum exists; audio codec is OTHER. */
            info->codec = FC_VIDEO_CODEC_OTHER;
            if (tmp.has_sample_frequency && isfinite(tmp.sample_frequency) &&
                tmp.sample_frequency > 0.0 && tmp.sample_frequency <= (double)UINT32_MAX) {
                info->sample_rate = (uint32_t)(tmp.sample_frequency + 0.5);
            }
            info->channels = tmp.channels;
        } else {
            info->codec = fc_mkv_video_codec(&tmp);
            info->width = tmp.width;
            info->height = tmp.height;
            if (tmp.has_default_duration && tmp.default_duration > 0u) {
                uint64_t g = fc_mkv_gcd_u64(1000000000ULL, tmp.default_duration);
                uint64_t num = 1000000000ULL / g;
                uint64_t den = tmp.default_duration / g;
                if (den <= (uint64_t)UINT32_MAX) {
                    info->fps_num = (uint32_t)num;
                    info->fps_den = (uint32_t)den;
                }
            }
        }
        if (tmp.codec_private_len > 0u) {
            st = fc_parsed_set_codec_private(ctx->out, (uint32_t)stream_index, tmp.codec_private,
                                             tmp.codec_private_len);
            if (st != FC_OK) {
                return st;
            }
        }
    }

    fc_mkv_track_map_add(ctx, track_number, stream_index);
    return FC_OK;
}

static fc_status_t fc_mkv_parse_tracks(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem, int depth)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    if (depth > FC_MKV_MAX_DEPTH) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (child.id == FC_MKV_ID_TRACK_ENTRY) {
            st = fc_mkv_parse_track_entry(ctx, &child, depth + 1);
            if (st != FC_OK) {
                return st;
            }
        }
        pos = child.next_pos;
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Segment (two passes: info/tracks first, then clusters, so element   */
/* order in the file does not matter)                                  */
/* ------------------------------------------------------------------ */

static fc_status_t fc_mkv_parse_segment_pass(fc_mkv_ctx_t *ctx, const fc_mkv_elem_t *elem,
                                             int pass, int depth)
{
    size_t pos = elem->data_start;
    fc_status_t st = FC_OK;

    if (depth > FC_MKV_MAX_DEPTH) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < elem->data_end) {
        fc_mkv_elem_t child;
        st = fc_mkv_parse_element(ctx->data, elem->data_end, &pos, &child);
        if (st != FC_OK) {
            return st;
        }
        if (pass == 1) {
            if (child.id == FC_MKV_ID_INFO) {
                st = fc_mkv_parse_info(ctx, &child, depth + 1);
            } else if (child.id == FC_MKV_ID_TRACKS) {
                st = fc_mkv_parse_tracks(ctx, &child, depth + 1);
            } else if (child.id == FC_MKV_ID_TIMESTAMP_SCALE) {
                uint64_t v = 0;
                st = fc_mkv_elem_uint(ctx->data, &child, &v);
                if (st == FC_OK) {
                    if (v == 0u) {
                        st = FC_ERR_INVALID_FORMAT;
                    } else {
                        ctx->timescale_ns = v;
                    }
                }
            }
        } else {
            if (child.id == FC_MKV_ID_CLUSTER) {
                st = fc_mkv_parse_cluster(ctx, &child, depth + 1);
            }
        }
        if (st != FC_OK) {
            return st;
        }
        /* SeekHead/Info/Cues/Chapters/Tags/Attachments/CRC/Void and, in the
           pass that does not handle them, Info/Tracks/Cluster elements are
           skipped by size. */
        pos = child.next_pos;
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Entry point                                                         */
/* ------------------------------------------------------------------ */

fc_status_t fc_mkv_parse_container(const uint8_t *data, size_t len, fc_parsed_container_t *out)
{
    static const uint8_t kEbmlMagic[4] = {0x1Au, 0x45u, 0xDFu, 0xA3u};
    fc_mkv_ctx_t ctx;
    size_t pos = 0;
    int seen_segment = 0;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_parsed_container_init(out);
    out->duration_us = -1;
    if (data == NULL) {
        return (len == 0u) ? FC_ERR_TRUNCATED : FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    if (len < 4u) {
        return FC_ERR_TRUNCATED;
    }
    if (memcmp(data, kEbmlMagic, sizeof(kEbmlMagic)) != 0) {
        return FC_ERR_INVALID_FORMAT;
    }

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&ctx, 0, sizeof(ctx));
    ctx.data = data;
    ctx.len = len;
    ctx.out = out;
    ctx.timescale_ns = 1000000ULL;

    while (pos < len) {
        fc_mkv_elem_t elem;
        st = fc_mkv_parse_element(data, len, &pos, &elem);
        if (st != FC_OK) {
            goto fail;
        }
        if (elem.id == FC_MKV_ID_EBML) {
            st = fc_mkv_parse_ebml_header(&ctx, &elem);
            if (st != FC_OK) {
                goto fail;
            }
        } else if (elem.id == FC_MKV_ID_SEGMENT) {
            seen_segment = 1;
            st = fc_mkv_parse_segment_pass(&ctx, &elem, 1, 1);
            if (st != FC_OK) {
                goto fail;
            }
            st = fc_mkv_parse_segment_pass(&ctx, &elem, 2, 1);
            if (st != FC_OK) {
                goto fail;
            }
        }
        /* Other top-level elements (Void, CRC, ...) are skipped by size. */
        pos = elem.next_pos;
    }

    if (!seen_segment) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }

    if (ctx.has_info_duration) {
        double us = ctx.info_duration_units * (double)ctx.timescale_ns / 1000.0;
        /* (double)INT64_MAX rounds to 2^63, so a <= test would admit
           us == 2^63 and the cast below would overflow int64. Use a
           strict < 2^63 test: the largest double below it converts
           safely. */
        if (isfinite(us) && us >= 0.0 && us < 9223372036854775808.0) {
            out->duration_us = (int64_t)us;
        } else if (ctx.has_samples) {
            out->duration_us = ctx.max_pts_us;
        }
    } else if (ctx.has_samples) {
        out->duration_us = ctx.max_pts_us;
    }
    return FC_OK;

fail:
    fc_parsed_container_free(out);
    fc_parsed_container_init(out);
    return st;
}
