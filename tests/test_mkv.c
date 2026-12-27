#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"

#include "../src/video/fc_container_internal.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        g_checks++;                                                                                \
        if (!(cond)) {                                                                             \
            g_failures++;                                                                          \
            printf("FAIL: %s (line %d)\n", (msg), __LINE__);                                       \
        }                                                                                          \
    } while (0)

/* ------------------------------------------------------------------ */
/* EBML builder helpers                                                */
/* ------------------------------------------------------------------ */

static fc_status_t append_id_bytes(fc_buffer_t *buf, uint32_t id, int width)
{
    int shift = 0;
    fc_status_t st = FC_OK;
    for (shift = (width - 1) * 8; shift >= 0 && st == FC_OK; shift -= 8) {
        st = fc_buffer_append_u8(buf, (uint8_t)((id >> (unsigned)shift) & 0xffu));
    }
    return st;
}

static fc_status_t append_vint_encoded(fc_buffer_t *buf, uint64_t value, int width)
{
    uint64_t coded = value | (1ULL << (unsigned)(7 * width));
    int shift = 0;
    fc_status_t st = FC_OK;
    for (shift = (width - 1) * 8; shift >= 0 && st == FC_OK; shift -= 8) {
        st = fc_buffer_append_u8(buf, (uint8_t)((coded >> (unsigned)shift) & 0xffu));
    }
    return st;
}

static fc_status_t append_size_vint(fc_buffer_t *buf, uint64_t value)
{
    int width = 1;
    while (width < 8 && value >= ((1ULL << (unsigned)(7 * width)) - 1ULL)) {
        width++;
    }
    return append_vint_encoded(buf, value, width);
}

static fc_status_t append_elem(fc_buffer_t *out, uint32_t id, int id_width, const uint8_t *payload,
                               size_t len)
{
    fc_status_t st = append_id_bytes(out, id, id_width);
    if (st == FC_OK) {
        st = append_size_vint(out, (uint64_t)len);
    }
    if (st == FC_OK && len > 0u) {
        st = fc_buffer_append(out, payload, len);
    }
    return st;
}

static fc_status_t append_elem_unknown_size(fc_buffer_t *out, uint32_t id, int id_width)
{
    fc_status_t st = append_id_bytes(out, id, id_width);
    if (st == FC_OK) {
        st = fc_buffer_append_u8(out, 0xFFu); /* width-1 vint, all data bits set */
    }
    return st;
}

static fc_status_t append_uint_elem(fc_buffer_t *out, uint32_t id, int id_width, uint64_t value,
                                    int value_bytes)
{
    uint8_t tmp[8];
    int i = 0;
    for (i = 0; i < value_bytes; i++) {
        int shift = (value_bytes - 1 - i) * 8;
        tmp[i] = (uint8_t)((value >> (unsigned)shift) & 0xffu);
    }
    return append_elem(out, id, id_width, tmp, (size_t)value_bytes);
}

static fc_status_t append_string_elem(fc_buffer_t *out, uint32_t id, int id_width, const char *s)
{
    return append_elem(out, id, id_width, (const uint8_t *)s, strlen(s));
}

static fc_status_t append_float64_elem(fc_buffer_t *out, uint32_t id, int id_width, double v)
{
    uint64_t bits = 0;
    uint8_t tmp[8];
    int i = 0;
    memcpy(&bits, &v, sizeof(bits));
    for (i = 0; i < 8; i++) {
        tmp[i] = (uint8_t)((bits >> (unsigned)((7 - i) * 8)) & 0xffu);
    }
    return append_elem(out, id, id_width, tmp, sizeof(tmp));
}

static fc_status_t append_float32_elem(fc_buffer_t *out, uint32_t id, int id_width, float v)
{
    uint32_t bits = 0;
    uint8_t tmp[4];
    int i = 0;
    memcpy(&bits, &v, sizeof(bits));
    for (i = 0; i < 4; i++) {
        tmp[i] = (uint8_t)((bits >> (unsigned)((3 - i) * 8)) & 0xffu);
    }
    return append_elem(out, id, id_width, tmp, sizeof(tmp));
}

static fc_status_t append_block_header(fc_buffer_t *buf, uint64_t track, int32_t timecode,
                                       uint8_t flags)
{
    int width = 1;
    fc_status_t st = FC_OK;
    while (track >= (1ULL << (unsigned)(7 * width))) {
        width++;
    }
    st = append_vint_encoded(buf, track, width);
    if (st == FC_OK) {
        st = fc_buffer_append_u16be(buf, (uint16_t)timecode);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u8(buf, flags);
    }
    return st;
}

static fc_status_t append_str(fc_buffer_t *buf, const char *s)
{
    return fc_buffer_append(buf, s, strlen(s));
}

#define BUILD(st, expr)                                                                            \
    do {                                                                                           \
        if ((st) == FC_OK) {                                                                       \
            (st) = (expr);                                                                         \
        }                                                                                          \
    } while (0)

/* Main file: Segment with unknown size, TimestampScale=1000000 (1ms),
   Info Duration=250 units, video track 1 (V_MJPEG 64x48, DefaultDuration
   40000000ns -> 25/1 fps, CodecPrivate {1,2,3,4}), audio track 2
   (A_AAC, 8000 Hz float32, 1 channel). Cluster ts=0 with an EBML-laced
   keyframe SimpleBlock on track 1 ("AAA","BBBB","CC") and a plain
   SimpleBlock on track 2 (tc=40). */
static fc_status_t build_main_mkv_impl(fc_buffer_t *out, int zero_based_block_tracks)
{
    fc_buffer_t ebml_payload;
    fc_buffer_t info;
    fc_buffer_t video;
    fc_buffer_t audio;
    fc_buffer_t entry1;
    fc_buffer_t entry2;
    fc_buffer_t tracks;
    fc_buffer_t cluster;
    fc_buffer_t block;
    fc_buffer_t segment;
    fc_status_t st = FC_OK;
    static const uint8_t codec_private[] = {1u, 2u, 3u, 4u};
    static const uint8_t crc_bytes[] = {0xDEu, 0xADu, 0xBEu, 0xEFu};

    fc_buffer_init(&ebml_payload);
    fc_buffer_init(&info);
    fc_buffer_init(&video);
    fc_buffer_init(&audio);
    fc_buffer_init(&entry1);
    fc_buffer_init(&entry2);
    fc_buffer_init(&tracks);
    fc_buffer_init(&cluster);
    fc_buffer_init(&block);
    fc_buffer_init(&segment);

    BUILD(st, append_string_elem(&ebml_payload, 0x4282u, 2, "matroska"));

    BUILD(st, append_uint_elem(&info, 0x2AD7B1u, 3, 1000000ULL, 3));
    BUILD(st, append_float64_elem(&info, 0x4489u, 2, 250.0));

    BUILD(st, append_uint_elem(&video, 0xB0u, 1, 64ULL, 1));
    BUILD(st, append_uint_elem(&video, 0xBAu, 1, 48ULL, 1));

    BUILD(st, append_uint_elem(&entry1, 0xD7u, 1, 1ULL, 1));
    BUILD(st, append_uint_elem(&entry1, 0x83u, 1, 1ULL, 1));
    BUILD(st, append_string_elem(&entry1, 0x86u, 1, "V_MJPEG"));
    BUILD(st, append_uint_elem(&entry1, 0x23E383u, 3, 40000000ULL, 4));
    BUILD(st, append_elem(&entry1, 0x63A2u, 2, codec_private, sizeof(codec_private)));
    BUILD(st, append_elem(&entry1, 0xE0u, 1, video.data, video.len));

    BUILD(st, append_float32_elem(&audio, 0xB5u, 1, 8000.0f));
    BUILD(st, append_uint_elem(&audio, 0x9Fu, 1, 1ULL, 1));

    BUILD(st, append_uint_elem(&entry2, 0xD7u, 1, 2ULL, 1));
    BUILD(st, append_uint_elem(&entry2, 0x83u, 1, 2ULL, 1));
    BUILD(st, append_string_elem(&entry2, 0x86u, 1, "A_AAC"));
    BUILD(st, append_elem(&entry2, 0xE1u, 1, audio.data, audio.len));

    BUILD(st, append_elem(&tracks, 0xAEu, 1, entry1.data, entry1.len));
    BUILD(st, append_elem(&tracks, 0xAEu, 1, entry2.data, entry2.len));

    BUILD(st, append_uint_elem(&cluster, 0xE7u, 1, 0ULL, 1));

    /* EBML-laced keyframe block, track 1, tc 0: sizes 3,4,2. */
    BUILD(st, append_block_header(&block, (uint64_t)(zero_based_block_tracks ? 0u : 1u), 0,
                                  (uint8_t)0x86u));
    BUILD(st, fc_buffer_append_u8(&block, 2u)); /* 3 frames */
    BUILD(st, append_vint_encoded(&block, 3ULL, 1)); /* first size 3 */
    BUILD(st, fc_buffer_append_u8(&block, 0xC0u)); /* signed delta +1 -> size 4 */
    BUILD(st, append_str(&block, "AAA"));
    BUILD(st, append_str(&block, "BBBB"));
    BUILD(st, append_str(&block, "CC"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);

    /* Plain audio block, track 2, tc 40, keyframe flag set. */
    BUILD(st, append_block_header(&block, (uint64_t)(zero_based_block_tracks ? 1u : 2u), 40,
                                  (uint8_t)0x80u));
    BUILD(st, append_str(&block, "auau"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);

    BUILD(st, append_elem(&segment, 0xBFu, 1, crc_bytes, sizeof(crc_bytes))); /* CRC skipped */
    BUILD(st, append_elem(&segment, 0x1549A966u, 4, info.data, info.len));
    BUILD(st, append_elem(&segment, 0x1654AE6Bu, 4, tracks.data, tracks.len));
    BUILD(st, append_elem(&segment, 0x1F43B675u, 4, cluster.data, cluster.len));

    BUILD(st, append_elem(out, 0x1A45DFA3u, 4, ebml_payload.data, ebml_payload.len));
    BUILD(st, append_elem_unknown_size(out, 0x18538067u, 4));
    if (st == FC_OK && segment.len > 0u) {
        st = fc_buffer_append(out, segment.data, segment.len);
    }

    fc_buffer_free(&segment);
    fc_buffer_free(&block);
    fc_buffer_free(&cluster);
    fc_buffer_free(&tracks);
    fc_buffer_free(&entry2);
    fc_buffer_free(&entry1);
    fc_buffer_free(&audio);
    fc_buffer_free(&video);
    fc_buffer_free(&info);
    fc_buffer_free(&ebml_payload);
    return st;
}

static fc_status_t build_main_mkv(fc_buffer_t *out)
{
    return build_main_mkv_impl(out, 0);
}

/* Lacing variants file (WebM, default timescale, no Info/Duration so the
   container duration falls back to max sample pts): video track 1
   (V_VP9 32x24), subtitle track 3 (skipped), in a Cluster of unknown size
   at ts=10 (10000 us): Xiph-laced keyframe block (tc 5, "XX","YYYYY"),
   fixed-laced block (tc 6, "FFF","GGG","H"), plain block (tc 7, "ZZ"),
   a BlockGroup/Block (tc 8, "BG"), plus blocks for the skipped subtitle
   track and for undeclared track 9 (both must not produce samples). */
static fc_status_t build_lacing_mkv(fc_buffer_t *out)
{
    fc_buffer_t ebml_payload;
    fc_buffer_t video;
    fc_buffer_t entry1;
    fc_buffer_t entry3;
    fc_buffer_t tracks;
    fc_buffer_t cluster;
    fc_buffer_t block;
    fc_buffer_t group;
    fc_buffer_t segment;
    fc_status_t st = FC_OK;

    fc_buffer_init(&ebml_payload);
    fc_buffer_init(&video);
    fc_buffer_init(&entry1);
    fc_buffer_init(&entry3);
    fc_buffer_init(&tracks);
    fc_buffer_init(&cluster);
    fc_buffer_init(&block);
    fc_buffer_init(&group);
    fc_buffer_init(&segment);

    BUILD(st, append_string_elem(&ebml_payload, 0x4282u, 2, "webm"));

    BUILD(st, append_uint_elem(&video, 0xB0u, 1, 32ULL, 1));
    BUILD(st, append_uint_elem(&video, 0xBAu, 1, 24ULL, 1));

    BUILD(st, append_uint_elem(&entry1, 0xD7u, 1, 1ULL, 1));
    BUILD(st, append_uint_elem(&entry1, 0x83u, 1, 1ULL, 1));
    BUILD(st, append_string_elem(&entry1, 0x86u, 1, "V_VP9"));
    BUILD(st, append_elem(&entry1, 0xE0u, 1, video.data, video.len));

    BUILD(st, append_uint_elem(&entry3, 0xD7u, 1, 3ULL, 1));
    BUILD(st, append_uint_elem(&entry3, 0x83u, 1, 17ULL, 1)); /* subtitle type */
    BUILD(st, append_string_elem(&entry3, 0x86u, 1, "S_TEXT/UTF8"));

    BUILD(st, append_elem(&tracks, 0xAEu, 1, entry1.data, entry1.len));
    BUILD(st, append_elem(&tracks, 0xAEu, 1, entry3.data, entry3.len));

    BUILD(st, append_uint_elem(&cluster, 0xE7u, 1, 10ULL, 1)); /* 10000 us */

    /* Xiph lacing, keyframe, tc 5 -> 15000 us: frames 2 and 5 bytes. */
    BUILD(st, append_block_header(&block, 1ULL, 5, (uint8_t)0x82u));
    BUILD(st, fc_buffer_append_u8(&block, 1u)); /* 2 frames */
    BUILD(st, fc_buffer_append_u8(&block, 2u)); /* xiph size 2 */
    BUILD(st, append_str(&block, "XX"));
    BUILD(st, append_str(&block, "YYYYY"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);

    /* Fixed-size lacing, tc 6 -> 16000 us: first size 3, last = rest. */
    BUILD(st, append_block_header(&block, 1ULL, 6, (uint8_t)0x04u));
    BUILD(st, fc_buffer_append_u8(&block, 2u)); /* 3 frames */
    BUILD(st, append_vint_encoded(&block, 3ULL, 1));
    BUILD(st, append_str(&block, "FFF"));
    BUILD(st, append_str(&block, "GGG"));
    BUILD(st, append_str(&block, "H"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);

    /* No lacing, tc 7 -> 17000 us. */
    BUILD(st, append_block_header(&block, 1ULL, 7, (uint8_t)0x00u));
    BUILD(st, append_str(&block, "ZZ"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);

    /* BlockGroup with Block, tc 8 -> 18000 us, plus ignored BlockDuration. */
    BUILD(st, append_block_header(&block, 1ULL, 8, (uint8_t)0x00u));
    BUILD(st, append_str(&block, "BG"));
    BUILD(st, append_elem(&group, 0xA1u, 1, block.data, block.len));
    fc_buffer_reset(&block);
    BUILD(st, append_uint_elem(&group, 0x9Bu, 1, 33ULL, 1));
    BUILD(st, append_elem(&cluster, 0xA0u, 1, group.data, group.len));
    fc_buffer_reset(&group);

    /* Skipped subtitle track and undeclared track 9: no samples, and their
       late timestamps must not affect the duration fallback. */
    BUILD(st, append_block_header(&block, 3ULL, 100, (uint8_t)0x80u));
    BUILD(st, append_str(&block, "SUB"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);
    BUILD(st, append_block_header(&block, 9ULL, 200, (uint8_t)0x80u));
    BUILD(st, append_str(&block, "NOPE"));
    BUILD(st, append_elem(&cluster, 0xA3u, 1, block.data, block.len));
    fc_buffer_reset(&block);

    BUILD(st, append_elem(&segment, 0x1654AE6Bu, 4, tracks.data, tracks.len));
    BUILD(st, append_elem_unknown_size(&segment, 0x1F43B675u, 4));
    if (st == FC_OK && cluster.len > 0u) {
        st = fc_buffer_append(&segment, cluster.data, cluster.len);
    }

    BUILD(st, append_elem(out, 0x1A45DFA3u, 4, ebml_payload.data, ebml_payload.len));
    BUILD(st, append_elem(out, 0x18538067u, 4, segment.data, segment.len));

    fc_buffer_free(&segment);
    fc_buffer_free(&group);
    fc_buffer_free(&block);
    fc_buffer_free(&cluster);
    fc_buffer_free(&tracks);
    fc_buffer_free(&entry3);
    fc_buffer_free(&entry1);
    fc_buffer_free(&video);
    fc_buffer_free(&ebml_payload);
    return st;
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static fc_status_t parse_direct(const uint8_t *data, size_t len, fc_parsed_container_t *out)
{
    fc_status_t st = FC_OK;
    fc_parsed_container_init(out);
    st = fc_mkv_parse_container(data, len, out);
    if (st != FC_OK) {
        fc_parsed_container_free(out);
    }
    return st;
}

static size_t find_bytes(const uint8_t *data, size_t len, const char *needle)
{
    size_t nlen = strlen(needle);
    size_t i = 0;
    if (nlen == 0u || len < nlen) {
        return len;
    }
    for (i = 0; i + nlen <= len; i++) {
        if (memcmp(data + i, needle, nlen) == 0) {
            return i;
        }
    }
    return len;
}

static int sample_at(const fc_parsed_container_t *parsed, uint32_t stream, size_t idx,
                     const fc_sample_entry_t **out)
{
    if (stream >= parsed->stream_count || idx >= parsed->streams[stream].sample_count) {
        return 0;
    }
    *out = &parsed->streams[stream].samples[idx];
    return 1;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_main_file(void)
{
    fc_buffer_t file;
    fc_parsed_container_t parsed;
    const fc_sample_entry_t *s = NULL;
    size_t off_aaa = 0;
    size_t off_auau = 0;

    fc_buffer_init(&file);
    CHECK(build_main_mkv(&file) == FC_OK, "main build");
    CHECK(parse_direct(file.data, file.len, &parsed) == FC_OK, "main parse");

    CHECK(parsed.stream_count == 2u, "main stream count 2");
    if (parsed.stream_count >= 1u) {
        const fc_video_stream_info_t *v = &parsed.streams[0].info;
        CHECK(v->codec == FC_VIDEO_CODEC_MJPEG, "main video codec MJPEG");
        CHECK(v->is_audio == 0, "main video is_audio 0");
        CHECK(v->width == 64u && v->height == 48u, "main video dims 64x48");
        CHECK(v->fps_num == 25u && v->fps_den == 1u, "main video fps 25/1");
        CHECK(v->codec_private_size == 4u && v->codec_private != NULL &&
                  v->codec_private[0] == 1u && v->codec_private[3] == 4u,
              "main video codec_private copied");
    }
    if (parsed.stream_count >= 2u) {
        const fc_video_stream_info_t *a = &parsed.streams[1].info;
        CHECK(a->codec == FC_VIDEO_CODEC_OTHER, "main audio codec OTHER");
        CHECK(a->is_audio == 1, "main audio is_audio 1");
        CHECK(a->sample_rate == 8000u, "main audio rate 8000");
        CHECK(a->channels == 1u, "main audio channels 1");
    }

    CHECK(parsed.duration_us == 250000, "main duration from Info 250*1000us");

    CHECK(parsed.streams[0].sample_count == 3u, "main video samples 3 (EBML lacing)");
    CHECK(parsed.streams[1].sample_count == 1u, "main audio samples 1");

    off_aaa = find_bytes(file.data, file.len, "AAA");
    off_auau = find_bytes(file.data, file.len, "auau");
    CHECK(off_aaa < file.len, "main AAA payload found");
    CHECK(off_auau < file.len, "main auau payload found");

    CHECK(sample_at(&parsed, 0u, 0u, &s) && s->offset == (uint64_t)off_aaa && s->size == 3u &&
              s->pts_us == 0 && s->dts_us == 0 && s->is_keyframe == 1,
          "main lace0 AAA off/size/pts/key");
    CHECK(sample_at(&parsed, 0u, 1u, &s) && s->offset == (uint64_t)off_aaa + 3u &&
              s->size == 4u && s->pts_us == 0 && s->is_keyframe == 0 &&
              memcmp(file.data + (size_t)s->offset, "BBBB", 4u) == 0,
          "main lace1 BBBB off/size/pts/nonkey");
    CHECK(sample_at(&parsed, 0u, 2u, &s) && s->offset == (uint64_t)off_aaa + 7u &&
              s->size == 2u && s->pts_us == 0 && s->is_keyframe == 0 &&
              memcmp(file.data + (size_t)s->offset, "CC", 2u) == 0,
          "main lace2 CC off/size/pts/nonkey");
    CHECK(sample_at(&parsed, 1u, 0u, &s) && s->offset == (uint64_t)off_auau && s->size == 4u &&
              s->pts_us == 40000 && s->dts_us == 40000 && s->is_keyframe == 1,
          "main audio sample off/size/pts(40ms)/key");

    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);
}

static void test_lacing_variants(void)
{
    fc_buffer_t file;
    fc_parsed_container_t parsed;
    const fc_sample_entry_t *s = NULL;
    size_t off_xx = 0;
    static const uint32_t sizes[] = {2u, 5u, 3u, 3u, 1u, 2u, 2u};
    static const int64_t pts[] = {15000, 15000, 16000, 16000, 16000, 17000, 18000};
    static const int keys[] = {1, 0, 0, 0, 0, 0, 0};
    size_t i = 0;
    char msg[96];

    fc_buffer_init(&file);
    CHECK(build_lacing_mkv(&file) == FC_OK, "lacing build");
    CHECK(parse_direct(file.data, file.len, &parsed) == FC_OK, "lacing parse (webm doctype)");

    CHECK(parsed.stream_count == 1u, "lacing stream count 1 (subtitle skipped)");
    if (parsed.stream_count >= 1u) {
        const fc_video_stream_info_t *v = &parsed.streams[0].info;
        CHECK(v->codec == FC_VIDEO_CODEC_VP9, "lacing codec VP9");
        CHECK(v->is_audio == 0, "lacing is_audio 0");
        CHECK(v->width == 32u && v->height == 24u, "lacing dims 32x24");
        CHECK(v->fps_num == 0u && v->fps_den == 0u, "lacing fps unset");
    }

    CHECK(parsed.streams[0].sample_count == 7u, "lacing sample count 7");
    CHECK(parsed.duration_us == 18000, "lacing duration fallback max pts 18000");

    off_xx = find_bytes(file.data, file.len, "XX");
    CHECK(off_xx < file.len, "lacing XX payload found");
    for (i = 0; i < 7u; i++) {
        int ok = sample_at(&parsed, 0u, i, &s);
        snprintf(msg, sizeof(msg), "lacing sample %u exists", (unsigned)i);
        CHECK(ok, msg);
        if (ok) {
            snprintf(msg, sizeof(msg), "lacing sample %u size/pts/key", (unsigned)i);
            CHECK(s->size == sizes[i] && s->pts_us == pts[i] && s->dts_us == pts[i] &&
                      s->is_keyframe == keys[i],
                  msg);
        }
    }
    /* Offsets: frames are contiguous only within one block; locate each
       block payload by its unique bytes. */
    {
        size_t off_fff = find_bytes(file.data, file.len, "FFF");
        size_t off_zz = find_bytes(file.data, file.len, "ZZ");
        size_t off_bg = find_bytes(file.data, file.len, "BG");
        CHECK(off_fff < file.len && off_zz < file.len && off_bg < file.len,
              "lacing block payloads found");
        CHECK(sample_at(&parsed, 0u, 0u, &s) && s->offset == (uint64_t)off_xx, "lacing off0 XX");
        CHECK(sample_at(&parsed, 0u, 1u, &s) && s->offset == (uint64_t)off_xx + 2u,
              "lacing off1 contiguous");
        CHECK(sample_at(&parsed, 0u, 2u, &s) && s->offset == (uint64_t)off_fff, "lacing off2 FFF");
        CHECK(sample_at(&parsed, 0u, 3u, &s) && s->offset == (uint64_t)off_fff + 3u,
              "lacing off3 contiguous");
        CHECK(sample_at(&parsed, 0u, 4u, &s) && s->offset == (uint64_t)off_fff + 6u,
              "lacing off4 contiguous");
        CHECK(sample_at(&parsed, 0u, 5u, &s) && s->offset == (uint64_t)off_zz, "lacing off5 ZZ");
        CHECK(sample_at(&parsed, 0u, 6u, &s) && s->offset == (uint64_t)off_bg, "lacing off6 BG");
    }
    CHECK(sample_at(&parsed, 0u, 0u, &s) &&
              memcmp(file.data + (size_t)s->offset, "XX", 2u) == 0,
          "lacing sample0 XX bytes");
    CHECK(sample_at(&parsed, 0u, 1u, &s) &&
              memcmp(file.data + (size_t)s->offset, "YYYYY", 5u) == 0,
          "lacing sample1 YYYYY bytes");
    CHECK(sample_at(&parsed, 0u, 4u, &s) && s->size == 1u &&
              file.data[(size_t)s->offset] == (uint8_t)'H',
          "lacing fixed last frame H size1");
    CHECK(sample_at(&parsed, 0u, 6u, &s) &&
              memcmp(file.data + (size_t)s->offset, "BG", 2u) == 0,
          "lacing BlockGroup BG bytes");

    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);
}

/* Same layout as the main file, but block track vints store TrackNumber-1
   (0 for track 1, 1 for track 2): the parser's 0-based fallback must still
   route samples to the right streams. */
static void test_zero_based_block_tracks(void)
{
    fc_buffer_t file;
    fc_parsed_container_t parsed;
    const fc_sample_entry_t *s = NULL;

    fc_buffer_init(&file);
    CHECK(build_main_mkv_impl(&file, 1) == FC_OK, "zero-based build");
    CHECK(parse_direct(file.data, file.len, &parsed) == FC_OK, "zero-based parse");
    CHECK(parsed.stream_count == 2u, "zero-based stream count 2");
    CHECK(parsed.streams[0].sample_count == 3u, "zero-based video samples 3");
    CHECK(parsed.streams[1].sample_count == 1u, "zero-based audio samples 1");
    CHECK(sample_at(&parsed, 0u, 0u, &s) && s->size == 3u && s->pts_us == 0 &&
              s->is_keyframe == 1,
          "zero-based video sample0");
    CHECK(sample_at(&parsed, 1u, 0u, &s) && s->size == 4u && s->pts_us == 40000,
          "zero-based audio sample pts 40000");
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);
}

static void test_rejects(void)
{
    fc_buffer_t file;
    fc_parsed_container_t parsed;
    fc_buffer_t bad;
    fc_buffer_t ebml_payload;
    fc_status_t st = FC_OK;

    fc_buffer_init(&file);
    CHECK(build_main_mkv(&file) == FC_OK, "rejects build");

    /* Truncated: representative cuts inside element payloads. */
    CHECK(parse_direct(file.data, 0u, &parsed) == FC_ERR_TRUNCATED, "empty truncated");
    fc_parsed_container_free(&parsed);
    CHECK(parse_direct(file.data, 3u, &parsed) == FC_ERR_TRUNCATED, "3 bytes truncated");
    fc_parsed_container_free(&parsed);
    CHECK(parse_direct(file.data, 10u, &parsed) == FC_ERR_TRUNCATED, "10 bytes truncated");
    fc_parsed_container_free(&parsed);
    CHECK(parse_direct(file.data, file.len / 2u, &parsed) == FC_ERR_TRUNCATED,
          "half file truncated");
    fc_parsed_container_free(&parsed);
    CHECK(parse_direct(file.data, file.len - 1u, &parsed) == FC_ERR_TRUNCATED,
          "last byte missing truncated");
    fc_parsed_container_free(&parsed);

    /* Garbage magic. */
    {
        static const char garbage[] = "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX";
        CHECK(parse_direct((const uint8_t *)garbage, sizeof(garbage) - 1u, &parsed) ==
                  FC_ERR_INVALID_FORMAT,
              "garbage magic invalid format");
        fc_parsed_container_free(&parsed);
    }

    /* Bad DocType -> UNSUPPORTED. */
    fc_buffer_init(&bad);
    fc_buffer_init(&ebml_payload);
    st = append_string_elem(&ebml_payload, 0x4282u, 2, "avi");
    if (st == FC_OK) {
        st = append_elem(&bad, 0x1A45DFA3u, 4, ebml_payload.data, ebml_payload.len);
    }
    if (st == FC_OK) {
        st = append_elem_unknown_size(&bad, 0x18538067u, 4);
    }
    CHECK(st == FC_OK, "bad doctype build");
    CHECK(parse_direct(bad.data, bad.len, &parsed) == FC_ERR_UNSUPPORTED,
          "bad DocType unsupported");
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&ebml_payload);
    fc_buffer_free(&bad);

    /* NULL arguments. */
    CHECK(fc_mkv_parse_container(file.data, file.len, NULL) == FC_ERR_INVALID_ARG,
          "NULL out invalid arg");
    fc_parsed_container_init(&parsed);
    CHECK(fc_mkv_parse_container(NULL, 4u, &parsed) == FC_ERR_INVALID_ARG, "NULL data invalid arg");
    fc_parsed_container_free(&parsed);
    fc_parsed_container_init(&parsed);
    CHECK(fc_mkv_parse_container(NULL, 0u, &parsed) == FC_ERR_TRUNCATED, "NULL data len0 truncated");
    fc_parsed_container_free(&parsed);

    fc_buffer_free(&file);
}

/* Info Duration edge: TimestampScale=1000, so Duration units map 1:1 to
   microseconds. us == 2^63 must not be cast to int64 (out of range);
   the duration then stays at the -1 unset sentinel. The largest double
   below 2^63 (2^63 - 1024) must still convert exactly. */
static fc_status_t build_duration_edge_mkv(fc_buffer_t *out, double duration_units)
{
    fc_buffer_t ebml_payload;
    fc_buffer_t info;
    fc_buffer_t segment;
    fc_status_t st = FC_OK;

    fc_buffer_init(&ebml_payload);
    fc_buffer_init(&info);
    fc_buffer_init(&segment);

    BUILD(st, append_string_elem(&ebml_payload, 0x4282u, 2, "matroska"));
    BUILD(st, append_uint_elem(&info, 0x2AD7B1u, 3, 1000ULL, 2));
    BUILD(st, append_float64_elem(&info, 0x4489u, 2, duration_units));
    BUILD(st, append_elem(&segment, 0x1549A966u, 4, info.data, info.len));
    BUILD(st, append_elem(out, 0x1A45DFA3u, 4, ebml_payload.data, ebml_payload.len));
    BUILD(st, append_elem(out, 0x18538067u, 4, segment.data, segment.len));

    fc_buffer_free(&segment);
    fc_buffer_free(&info);
    fc_buffer_free(&ebml_payload);
    return st;
}

static void test_duration_double_edge(void)
{
    fc_buffer_t file;
    fc_parsed_container_t parsed;

    fc_buffer_init(&file);
    CHECK(build_duration_edge_mkv(&file, 9223372036854775808.0) == FC_OK, "duration edge build");
    CHECK(parse_direct(file.data, file.len, &parsed) == FC_OK, "duration edge parse");
    CHECK(parsed.duration_us == -1, "duration us==2^63 rejected, stays -1 (not INT64_MIN)");
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);

    fc_buffer_init(&file);
    CHECK(build_duration_edge_mkv(&file, 9223372036854774784.0) == FC_OK,
          "duration below-edge build");
    CHECK(parse_direct(file.data, file.len, &parsed) == FC_OK, "duration below-edge parse");
    CHECK(parsed.duration_us == 9223372036854774784LL, "duration us==2^63-1024 converts");
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);
}

int main(void)
{
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;

    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    test_main_file();
    test_lacing_variants();
    test_zero_based_block_tracks();
    test_rejects();
    test_duration_double_edge();

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    if (g_failures == 0) {
        printf("PASS (%d checks)\n", g_checks);
        return 0;
    }
    printf("FAIL (%d of %d checks failed)\n", g_failures, g_checks);
    return 1;
}
