#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "../src/video/fc_container_internal.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"

static int g_failures = 0;

static void check(int cond, const char *name)
{
    if (cond) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        g_failures += 1;
    }
}

#define APPEND(expr)                                                                           \
    do {                                                                                       \
        fc_status_t append_st_ = (expr);                                                       \
        if (append_st_ != FC_OK) {                                                             \
            return append_st_;                                                                 \
        }                                                                                      \
    } while (0)

/* Two fake JPEG-ish samples in mdat. */
static const uint8_t kSample0[] = {0xFFu, 0xD8u, 0xFFu, 0xE0u, 0x00u, 0x10u};
static const uint8_t kSample1[] = {0xFFu, 0xD8u, 0xFFu, 0xDBu, 0x00u,
                                   0x43u, 0x00u, 0xFFu, 0xD9u};
#define SAMPLE0_LEN (sizeof(kSample0) / sizeof(kSample0[0]))
#define SAMPLE1_LEN (sizeof(kSample1) / sizeof(kSample1[0]))

static const uint8_t kAvcC[] = {0x01u, 0x64u, 0x00u, 0x1Fu, 0xFFu, 0xE1u, 0x00u};
#define AVCC_LEN (sizeof(kAvcC) / sizeof(kAvcC[0]))

typedef struct {
    const char *handler;
    const char *format;
    int is_audio;
    uint16_t width;
    uint16_t height;
    uint32_t audio_rate;
    uint16_t audio_channels;
    uint32_t timescale;
    uint32_t delta;
    uint32_t mdhd_duration;
    int use_ctts;
    int32_t ctts_offsets[2];
    int have_stss;
    uint32_t stss[2];
    uint32_t stss_count;
    int append_moof;
    int use_stz2;
    int append_avcc;
    uint32_t constant_sample_size;
    int use_co64;
    int ctts_version;
    int append_audio_trak;
    int mdat_size_mode; /* 0 = normal, 1 = size 0 (to EOF), 2 = largesize */
} fixture_opts_t;

static fixture_opts_t default_opts(void)
{
    fixture_opts_t opts;

    memset(&opts, 0, sizeof(opts));
    opts.handler = "vide";
    opts.format = "jpeg";
    opts.width = 320u;
    opts.height = 240u;
    opts.timescale = 1000u;
    opts.delta = 1000u;
    opts.mdhd_duration = 2000u;
    return opts;
}

static fc_status_t put_box(fc_buffer_t *dst, const char *type, const fc_buffer_t *payload)
{
    APPEND(fc_buffer_append_u32be(dst, (uint32_t)(8u + payload->len)));
    APPEND(fc_buffer_append(dst, type, 4u));
    if (payload->len > 0u) {
        APPEND(fc_buffer_append(dst, payload->data, payload->len));
    }
    return FC_OK;
}

static fc_status_t put_fourcc(fc_buffer_t *dst, const char *fourcc)
{
    return fc_buffer_append(dst, fourcc, 4u);
}

static fc_status_t build_mvhd(fc_buffer_t *moov)
{
    fc_buffer_t payload;
    fc_status_t st = FC_OK;
    uint32_t i = 0;

    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u)); /* version 0 / flags */
    APPEND(fc_buffer_append_u32be(&payload, 0u)); /* creation */
    APPEND(fc_buffer_append_u32be(&payload, 0u)); /* modification */
    APPEND(fc_buffer_append_u32be(&payload, 1000u)); /* timescale */
    APPEND(fc_buffer_append_u32be(&payload, 2000u)); /* duration: 2 s */
    for (i = 0; i < 80u; i++) {
        APPEND(fc_buffer_append_u8(&payload, 0u));
    }
    st = put_box(moov, "mvhd", &payload);
    fc_buffer_free(&payload);
    return st;
}

static fc_status_t build_sample_entry(const fixture_opts_t *opts, fc_buffer_t *entry_payload)
{
    uint32_t i = 0;

    if (opts->is_audio) {
        /* AudioSampleEntry: reserved(6), data_reference_index(2),
           reserved(8), channelcount(2), samplesize(2), pre_defined(2),
           reserved(2), samplerate 16.16. */
        for (i = 0; i < 6u; i++) {
            APPEND(fc_buffer_append_u8(entry_payload, 0u));
        }
        APPEND(fc_buffer_append_u16be(entry_payload, 1u));
        for (i = 0; i < 8u; i++) {
            APPEND(fc_buffer_append_u8(entry_payload, 0u));
        }
        APPEND(fc_buffer_append_u16be(entry_payload, opts->audio_channels));
        APPEND(fc_buffer_append_u16be(entry_payload, 16u));
        APPEND(fc_buffer_append_u16be(entry_payload, 0u));
        APPEND(fc_buffer_append_u16be(entry_payload, 0u));
        APPEND(fc_buffer_append_u32be(entry_payload, opts->audio_rate << 16));
    } else {
        /* VisualSampleEntry fixed part (78 bytes), width at payload +24. */
        for (i = 0; i < 6u; i++) {
            APPEND(fc_buffer_append_u8(entry_payload, 0u));
        }
        APPEND(fc_buffer_append_u16be(entry_payload, 1u));
        APPEND(fc_buffer_append_u16be(entry_payload, 0u));
        APPEND(fc_buffer_append_u16be(entry_payload, 0u));
        for (i = 0; i < 12u; i++) {
            APPEND(fc_buffer_append_u8(entry_payload, 0u));
        }
        APPEND(fc_buffer_append_u16be(entry_payload, opts->width));
        APPEND(fc_buffer_append_u16be(entry_payload, opts->height));
        APPEND(fc_buffer_append_u32be(entry_payload, 0x00480000u));
        APPEND(fc_buffer_append_u32be(entry_payload, 0x00480000u));
        APPEND(fc_buffer_append_u32be(entry_payload, 0u));
        APPEND(fc_buffer_append_u16be(entry_payload, 1u));
        for (i = 0; i < 32u; i++) {
            APPEND(fc_buffer_append_u8(entry_payload, 0u));
        }
        APPEND(fc_buffer_append_u16be(entry_payload, 0x0018u));
        APPEND(fc_buffer_append_u16be(entry_payload, 0xFFFFu));
        if (opts->append_avcc) {
            fc_buffer_t avcc;
            fc_status_t st = FC_OK;

            fc_buffer_init(&avcc);
            APPEND(fc_buffer_append(&avcc, kAvcC, AVCC_LEN));
            st = put_box(entry_payload, "avcC", &avcc);
            fc_buffer_free(&avcc);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

static fc_status_t build_leaf(fc_buffer_t *parent, const char *type, const uint8_t *bytes,
                              size_t len)
{
    fc_buffer_t payload;
    fc_status_t st = FC_OK;

    fc_buffer_init(&payload);
    if (len > 0u) {
        APPEND(fc_buffer_append(&payload, bytes, len));
    }
    st = put_box(parent, type, &payload);
    fc_buffer_free(&payload);
    return st;
}

static fc_status_t build_stbl(const fixture_opts_t *opts, fc_buffer_t *stbl)
{
    fc_buffer_t payload;
    fc_status_t st = FC_OK;
    uint32_t i = 0;

    /* stsd */
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 1u));
    {
        fc_buffer_t entry;

        fc_buffer_init(&entry);
        st = build_sample_entry(opts, &entry);
        if (st == FC_OK) {
            st = put_box(&payload, opts->format, &entry);
        }
        fc_buffer_free(&entry);
    }
    if (st == FC_OK) {
        st = put_box(stbl, "stsd", &payload);
    }
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        return st;
    }

    /* stts: one run, 2 samples of delta timescale units. */
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 1u));
    APPEND(fc_buffer_append_u32be(&payload, 2u));
    APPEND(fc_buffer_append_u32be(&payload, opts->delta));
    st = put_box(stbl, "stts", &payload);
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        return st;
    }

    if (opts->use_ctts) {
        fc_buffer_init(&payload);
        APPEND(fc_buffer_append_u32be(
            &payload, (uint32_t)opts->ctts_version << 24));
        APPEND(fc_buffer_append_u32be(&payload, 2u));
        APPEND(fc_buffer_append_u32be(&payload, 1u));
        APPEND(fc_buffer_append_u32be(&payload, (uint32_t)opts->ctts_offsets[0]));
        APPEND(fc_buffer_append_u32be(&payload, 1u));
        APPEND(fc_buffer_append_u32be(&payload, (uint32_t)opts->ctts_offsets[1]));
        st = put_box(stbl, "ctts", &payload);
        fc_buffer_free(&payload);
        if (st != FC_OK) {
            return st;
        }
    }

    if (opts->have_stss) {
        fc_buffer_init(&payload);
        APPEND(fc_buffer_append_u32be(&payload, 0u));
        APPEND(fc_buffer_append_u32be(&payload, opts->stss_count));
        for (i = 0; i < opts->stss_count; i++) {
            APPEND(fc_buffer_append_u32be(&payload, opts->stss[i]));
        }
        st = put_box(stbl, "stss", &payload);
        fc_buffer_free(&payload);
        if (st != FC_OK) {
            return st;
        }
    }

    if (opts->use_stz2) {
        const uint8_t zeros[12] = {0};

        st = build_leaf(stbl, "stz2", zeros, sizeof(zeros));
        if (st != FC_OK) {
            return st;
        }
    } else if (opts->constant_sample_size != 0u) {
        /* stsz: one constant size for all samples, no per-sample table. */
        fc_buffer_init(&payload);
        APPEND(fc_buffer_append_u32be(&payload, 0u));
        APPEND(fc_buffer_append_u32be(&payload, opts->constant_sample_size));
        APPEND(fc_buffer_append_u32be(&payload, 2u));
        st = put_box(stbl, "stsz", &payload);
        fc_buffer_free(&payload);
        if (st != FC_OK) {
            return st;
        }
    } else {
        /* stsz: variable sizes, 2 entries. */
        fc_buffer_init(&payload);
        APPEND(fc_buffer_append_u32be(&payload, 0u));
        APPEND(fc_buffer_append_u32be(&payload, 0u));
        APPEND(fc_buffer_append_u32be(&payload, 2u));
        APPEND(fc_buffer_append_u32be(&payload, (uint32_t)SAMPLE0_LEN));
        APPEND(fc_buffer_append_u32be(&payload, (uint32_t)SAMPLE1_LEN));
        st = put_box(stbl, "stsz", &payload);
        fc_buffer_free(&payload);
        if (st != FC_OK) {
            return st;
        }
    }

    /* stsc: a single chunk holding both samples. */
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 1u));
    APPEND(fc_buffer_append_u32be(&payload, 1u)); /* first_chunk */
    APPEND(fc_buffer_append_u32be(&payload, 2u)); /* samples_per_chunk */
    APPEND(fc_buffer_append_u32be(&payload, 1u)); /* description index */
    st = put_box(stbl, "stsc", &payload);
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        return st;
    }

    /* stco/co64: sentinel, patched to the mdat payload offset after assembly. */
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 1u));
    if (opts->use_co64) {
        APPEND(fc_buffer_append_u32be(&payload, 0u));
    }
    APPEND(fc_buffer_append_u32be(&payload, 0xDEADBEEFu));
    st = put_box(stbl, opts->use_co64 ? "co64" : "stco", &payload);
    fc_buffer_free(&payload);
    return st;
}

static fc_status_t build_trak(const fixture_opts_t *opts, fc_buffer_t *trak)
{
    fc_buffer_t payload;
    fc_buffer_t body;
    fc_buffer_t mdia;
    fc_buffer_t minf;
    fc_buffer_t stbl;
    fc_status_t st = FC_OK;

    fc_buffer_init(&body);
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_fill(&payload, 0u, 84u)); /* tkhd, skipped */
    st = put_box(&body, "tkhd", &payload);
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        return st;
    }

    fc_buffer_init(&mdia);
    fc_buffer_init(&minf);
    fc_buffer_init(&stbl);

    /* mdhd (version 0) */
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, opts->timescale));
    APPEND(fc_buffer_append_u32be(&payload, opts->mdhd_duration));
    APPEND(fc_buffer_append_u16be(&payload, 0u));
    APPEND(fc_buffer_append_u16be(&payload, 0u));
    st = put_box(&mdia, "mdhd", &payload);
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        goto trak_done;
    }

    /* hdlr */
    fc_buffer_init(&payload);
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(fc_buffer_append_u32be(&payload, 0u));
    APPEND(put_fourcc(&payload, opts->handler));
    APPEND(fc_buffer_append_fill(&payload, 0u, 12u));
    APPEND(fc_buffer_append(&payload, "VideoHandler", 13u));
    st = put_box(&mdia, "hdlr", &payload);
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        goto trak_done;
    }

    st = build_stbl(opts, &stbl);
    if (st != FC_OK) {
        goto trak_done;
    }
    {
        const uint8_t zeros[12] = {0};

        st = build_leaf(&minf, "vmhd", zeros, sizeof(zeros));
    }
    if (st == FC_OK) {
        st = put_box(&minf, "stbl", &stbl);
    }
    if (st == FC_OK) {
        st = put_box(&mdia, "minf", &minf);
    }
    if (st == FC_OK) {
        st = put_box(&body, "mdia", &mdia);
    }
    if (st == FC_OK) {
        st = put_box(trak, "trak", &body);
    }

trak_done:
    fc_buffer_free(&body);
    fc_buffer_free(&stbl);
    fc_buffer_free(&minf);
    fc_buffer_free(&mdia);
    return st;
}

static fc_status_t build_fixture(const fixture_opts_t *opts, fc_buffer_t *out,
                                 size_t *mdat_payload_out)
{
    fc_buffer_t payload;
    fc_buffer_t moov;
    fc_status_t st = FC_OK;
    size_t i = 0;

    fc_buffer_init(&moov);
    fc_buffer_init(&payload);
    APPEND(put_fourcc(&payload, "isom"));
    APPEND(fc_buffer_append_u32be(&payload, 512u));
    APPEND(put_fourcc(&payload, "isom"));
    APPEND(put_fourcc(&payload, "iso2"));
    st = put_box(out, "ftyp", &payload);
    fc_buffer_free(&payload);
    if (st != FC_OK) {
        fc_buffer_free(&moov);
        return st;
    }

    st = build_mvhd(&moov);
    if (st == FC_OK) {
        st = build_trak(opts, &moov);
    }
    if (st == FC_OK && opts->append_audio_trak) {
        fixture_opts_t audio_opts = *opts;

        audio_opts.handler = "soun";
        audio_opts.format = "mp4a";
        audio_opts.is_audio = 1;
        audio_opts.audio_rate = 48000u;
        audio_opts.audio_channels = 2u;
        audio_opts.timescale = 48000u;
        audio_opts.delta = 1024u;
        audio_opts.mdhd_duration = 2048u;
        audio_opts.use_ctts = 0;
        audio_opts.have_stss = 0;
        st = build_trak(&audio_opts, &moov);
    }
    if (st == FC_OK) {
        st = put_box(out, "moov", &moov);
    }
    fc_buffer_free(&moov);
    if (st != FC_OK) {
        return st;
    }

    if (opts->mdat_size_mode == 1) {
        APPEND(fc_buffer_append_u32be(out, 0u)); /* size 0: extends to EOF */
        APPEND(fc_buffer_append(out, "mdat", 4u));
    } else if (opts->mdat_size_mode == 2) {
        uint64_t total = 16u + (uint64_t)SAMPLE0_LEN + (uint64_t)SAMPLE1_LEN;

        APPEND(fc_buffer_append_u32be(out, 1u)); /* largesize follows */
        APPEND(fc_buffer_append(out, "mdat", 4u));
        APPEND(fc_buffer_append_u32be(out, (uint32_t)(total >> 32)));
        APPEND(fc_buffer_append_u32be(out, (uint32_t)total));
    } else {
        APPEND(fc_buffer_append_u32be(out, (uint32_t)(8u + SAMPLE0_LEN + SAMPLE1_LEN)));
        APPEND(fc_buffer_append(out, "mdat", 4u));
    }
    *mdat_payload_out = out->len;
    APPEND(fc_buffer_append(out, kSample0, SAMPLE0_LEN));
    APPEND(fc_buffer_append(out, kSample1, SAMPLE1_LEN));

    if (opts->append_moof) {
        APPEND(fc_buffer_append_u32be(out, 16u));
        APPEND(fc_buffer_append(out, "moof", 4u));
        APPEND(fc_buffer_append_u32be(out, 0u));
        APPEND(fc_buffer_append_u32be(out, 0u));
    }

    /* Patch the stco sentinel with the absolute mdat payload offset. */
    for (i = 0; i + 4u <= out->len; i++) {
        if (out->data[i] == 0xDEu && out->data[i + 1u] == 0xADu && out->data[i + 2u] == 0xBEu &&
            out->data[i + 3u] == 0xEFu) {
            uint32_t offset = (uint32_t)*mdat_payload_out;

            out->data[i] = (uint8_t)(offset >> 24);
            out->data[i + 1u] = (uint8_t)(offset >> 16);
            out->data[i + 2u] = (uint8_t)(offset >> 8);
            out->data[i + 3u] = (uint8_t)offset;
            /* No break: a second trak carries its own sentinel. */
        }
    }
    return FC_OK;
}

static fc_status_t parse_fixture(const fixture_opts_t *opts, fc_parsed_container_t *parsed,
                                 size_t *mdat_payload_out)
{
    fc_buffer_t buf;
    fc_status_t st = FC_OK;

    fc_buffer_init(&buf);
    st = build_fixture(opts, &buf, mdat_payload_out);
    if (st == FC_OK) {
        st = fc_mp4_parse_container(buf.data, buf.len, parsed);
    }
    fc_buffer_free(&buf);
    return st;
}

int main(void)
{
    fc_parsed_container_t parsed;
    fixture_opts_t opts;
    size_t mdat_payload = 0;
    fc_status_t st = FC_OK;
    const fc_video_stream_info_t *info = NULL;
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    /* ---- Handcrafted MJPEG video track, exact values. ---- */
    opts = default_opts();
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "mjpeg fixture parses");
    if (st == FC_OK) {
        check(parsed.stream_count == 1u, "mjpeg stream_count == 1");
        check(parsed.duration_us == 2000000, "container duration_us == 2000000 (mvhd)");
        info = &parsed.streams[0].info;
        check(info->codec == FC_VIDEO_CODEC_MJPEG, "codec == MJPEG");
        check(info->is_audio == 0, "mjpeg is_audio == 0");
        check(info->width == 320u && info->height == 240u, "mjpeg 320x240");
        check(info->fps_num == 1000u && info->fps_den == 1000u, "mjpeg fps 1000/1000");
        check(info->sample_rate == 0u && info->channels == 0u, "mjpeg no audio fields");
        check(info->duration_us == 2000000, "mjpeg stream duration_us == 2000000");
        check(info->codec_private == NULL && info->codec_private_size == 0u,
              "mjpeg no codec_private");
        check(parsed.streams[0].sample_count == 2u, "mjpeg sample_count == 2");
        if (parsed.streams[0].sample_count == 2u) {
            const fc_sample_entry_t *s0 = &parsed.streams[0].samples[0];
            const fc_sample_entry_t *s1 = &parsed.streams[0].samples[1];

            check(s0->offset == (uint64_t)mdat_payload, "sample0 offset == mdat payload");
            check(s0->size == (uint32_t)SAMPLE0_LEN, "sample0 size == 6");
            check(s0->pts_us == 0 && s0->dts_us == 0, "sample0 pts/dts == 0");
            check(s0->is_keyframe == 1, "sample0 keyframe (no stss)");
            check(s1->offset == (uint64_t)mdat_payload + (uint64_t)SAMPLE0_LEN,
                  "sample1 offset == payload + 6");
            check(s1->size == (uint32_t)SAMPLE1_LEN, "sample1 size == 9");
            check(s1->pts_us == 1000000 && s1->dts_us == 1000000,
                  "sample1 pts/dts == 1000000");
            check(s1->is_keyframe == 1, "sample1 keyframe (no stss)");
        }
    }
    fc_parsed_container_free(&parsed);

    /* ---- H.264 with avcC codec_private. ---- */
    opts = default_opts();
    opts.format = "avc1";
    opts.append_avcc = 1;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "avc1 fixture parses");
    if (st == FC_OK) {
        info = &parsed.streams[0].info;
        check(info->codec == FC_VIDEO_CODEC_H264, "avc1 codec == H264");
        check(info->codec_private_size == AVCC_LEN && info->codec_private != NULL &&
                  memcmp(info->codec_private, kAvcC, AVCC_LEN) == 0,
              "avcC payload copied to codec_private");
    }
    fc_parsed_container_free(&parsed);

    /* ---- ctts version 1 (signed) + stss keyframe set. ---- */
    opts = default_opts();
    opts.use_ctts = 1;
    opts.ctts_version = 1;
    opts.ctts_offsets[0] = 500;
    opts.ctts_offsets[1] = -250;
    opts.have_stss = 1;
    opts.stss[0] = 1u;
    opts.stss_count = 1u;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "ctts/stss fixture parses");
    if (st == FC_OK && parsed.streams[0].sample_count == 2u) {
        const fc_sample_entry_t *s0 = &parsed.streams[0].samples[0];
        const fc_sample_entry_t *s1 = &parsed.streams[0].samples[1];

        check(s0->pts_us == 500000 && s0->dts_us == 0, "ctts sample0 pts == 500000");
        check(s1->pts_us == 750000 && s1->dts_us == 1000000,
              "ctts v1 sample1 pts == 750000 (signed offset)");
        check(s0->is_keyframe == 1 && s1->is_keyframe == 0, "stss {1} keyframes");
        check(parsed.streams[0].info.duration_us == 1750000,
              "ctts stream duration == last pts + last delta");
    } else {
        check(0, "ctts/stss fixture parses with 2 samples");
    }
    fc_parsed_container_free(&parsed);

    /* ---- AAC-style audio track (mp4a): codec has no AAC enum, so OTHER. ---- */
    opts = default_opts();
    opts.handler = "soun";
    opts.format = "mp4a";
    opts.is_audio = 1;
    opts.audio_rate = 48000u;
    opts.audio_channels = 2u;
    opts.timescale = 48000u;
    opts.delta = 1024u;
    opts.mdhd_duration = 2048u;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "mp4a fixture parses");
    if (st == FC_OK) {
        info = &parsed.streams[0].info;
        check(info->is_audio == 1, "mp4a is_audio == 1");
        check(info->codec == FC_VIDEO_CODEC_OTHER, "mp4a codec == OTHER (no AAC enum)");
        check(info->sample_rate == 48000u, "mp4a sample_rate == 48000");
        check(info->channels == 2u, "mp4a channels == 2");
        check(info->fps_num == 0u && info->fps_den == 0u, "audio fps stays 0/0");
        check(info->duration_us == 42666, "mp4a stream duration_us == 42666");
        check(parsed.streams[0].sample_count == 2u &&
                  parsed.streams[0].samples[1].dts_us == 21333,
              "mp4a sample1 dts_us == 21333");
    }
    fc_parsed_container_free(&parsed);

    /* ---- Constant stsz size + co64 chunk offsets. ---- */
    opts = default_opts();
    opts.constant_sample_size = 4u;
    opts.use_co64 = 1;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "constant-stsz/co64 fixture parses");
    if (st == FC_OK && parsed.streams[0].sample_count == 2u) {
        check(parsed.streams[0].samples[0].size == 4u &&
                  parsed.streams[0].samples[1].size == 4u,
              "constant sample size 4 for both samples");
        check(parsed.streams[0].samples[0].offset == (uint64_t)mdat_payload &&
                  parsed.streams[0].samples[1].offset == (uint64_t)mdat_payload + 4u,
              "co64 offsets pace samples by constant size");
    } else {
        check(0, "constant-stsz/co64 fixture has 2 samples");
    }
    fc_parsed_container_free(&parsed);

    /* ---- ctts version 0 (unsigned offsets). ---- */
    opts = default_opts();
    opts.use_ctts = 1;
    opts.ctts_version = 0;
    opts.ctts_offsets[0] = 250;
    opts.ctts_offsets[1] = 250;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "ctts v0 fixture parses");
    if (st == FC_OK && parsed.streams[0].sample_count == 2u) {
        check(parsed.streams[0].samples[0].pts_us == 250000 &&
                  parsed.streams[0].samples[1].pts_us == 1250000,
              "ctts v0 pts values");
    } else {
        check(0, "ctts v0 fixture has 2 samples");
    }
    fc_parsed_container_free(&parsed);

    /* ---- Two tracks: video first, then an appended audio trak. ---- */
    opts = default_opts();
    opts.append_audio_trak = 1;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "two-track fixture parses");
    if (st == FC_OK) {
        check(parsed.stream_count == 2u, "two-track stream_count == 2");
        check(parsed.streams[0].info.codec == FC_VIDEO_CODEC_MJPEG &&
                  parsed.streams[0].info.is_audio == 0,
              "two-track stream0 is MJPEG video");
        check(parsed.streams[1].info.is_audio == 1 &&
                  parsed.streams[1].info.sample_rate == 48000u &&
                  parsed.streams[1].info.channels == 2u,
              "two-track stream1 is 48kHz stereo audio");
        check(parsed.streams[1].sample_count == 2u &&
                  parsed.streams[1].samples[0].offset == (uint64_t)mdat_payload,
              "two-track stream1 samples located via its own stco");
    }
    fc_parsed_container_free(&parsed);

    /* ---- Unknown visual format still counts, codec OTHER. ---- */
    opts = default_opts();
    opts.format = "xxxx";
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK, "unknown-format fixture parses");
    if (st == FC_OK) {
        check(parsed.streams[0].info.codec == FC_VIDEO_CODEC_OTHER &&
                  parsed.streams[0].info.width == 320u,
              "unknown format -> OTHER with width still read");
    }
    fc_parsed_container_free(&parsed);

    /* ---- mdat size 0 (to EOF) and mdat largesize. ---- */
    opts = default_opts();
    opts.mdat_size_mode = 1;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK && parsed.streams[0].sample_count == 2u &&
              parsed.streams[0].samples[0].offset == (uint64_t)mdat_payload,
          "mdat size-0-to-EOF parses");
    fc_parsed_container_free(&parsed);

    opts = default_opts();
    opts.mdat_size_mode = 2;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_OK && parsed.streams[0].sample_count == 2u &&
              parsed.streams[0].samples[0].offset == (uint64_t)mdat_payload,
          "mdat largesize parses");
    fc_parsed_container_free(&parsed);

    /* ---- Fragmented (moof), encrypted (encv) and stz2 rejection. ---- */
    opts = default_opts();
    opts.append_moof = 1;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_ERR_UNSUPPORTED, "top-level moof -> FC_ERR_UNSUPPORTED");
    fc_parsed_container_free(&parsed);

    opts = default_opts();
    opts.format = "encv";
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_ERR_UNSUPPORTED, "encv entry -> FC_ERR_UNSUPPORTED");
    fc_parsed_container_free(&parsed);

    opts = default_opts();
    opts.use_stz2 = 1;
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_ERR_UNSUPPORTED, "stz2 -> FC_ERR_UNSUPPORTED");
    fc_parsed_container_free(&parsed);

    /* ---- Hint track is not counted: a hint-only file has no streams. ---- */
    opts = default_opts();
    opts.handler = "hint";
    opts.format = "avc1";
    st = parse_fixture(&opts, &parsed, &mdat_payload);
    check(st == FC_ERR_INVALID_FORMAT, "hint-only trak -> skipped, no streams");
    check(parsed.stream_count == 0u, "error path leaves parsed zeroed");
    fc_parsed_container_free(&parsed);

    /* ---- Invalid arguments. ---- */
    fc_parsed_container_init(&parsed);
    check(fc_mp4_parse_container(NULL, 16u, &parsed) == FC_ERR_INVALID_ARG, "NULL data");
    check(fc_mp4_parse_container((const uint8_t *)"x", 1u, NULL) == FC_ERR_INVALID_ARG,
          "NULL out");
    fc_parsed_container_free(&parsed);

    /* ---- Truncated variants: every cut must error, never crash. ---- */
    {
        fc_buffer_t buf;
        static const size_t cuts[] = {0u, 1u, 7u, 8u, 15u, 24u, 48u, 96u, 192u};
        size_t ci = 0;
        size_t cut = 0;

        fc_buffer_init(&buf);
        opts = default_opts();
        st = build_fixture(&opts, &buf, &mdat_payload);
        check(st == FC_OK && buf.len > 192u, "truncation fixture builds");
        for (ci = 0; ci < sizeof(cuts) / sizeof(cuts[0]); ci++) {
            fc_parsed_container_t cut_parsed;
            fc_status_t cut_st = FC_OK;

            cut = cuts[ci];
            if (cut >= buf.len) {
                continue;
            }
            cut_st = fc_mp4_parse_container(buf.data, cut, &cut_parsed);
            check(cut_st != FC_OK && cut_parsed.stream_count == 0u, "truncated cut errors");
            fc_parsed_container_free(&cut_parsed);
        }
        {
            fc_parsed_container_t cut_parsed;
            fc_status_t cut_st =
                fc_mp4_parse_container(buf.data, buf.len - 1u, &cut_parsed);

            check(cut_st != FC_OK, "cut at len-1 errors");
            fc_parsed_container_free(&cut_parsed);
        }
        fc_buffer_free(&buf);
    }

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    check(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    check(after.live_bytes == baseline.live_bytes, "leak: live bytes");
    printf("%s (%d failures)\n", (g_failures == 0) ? "ALL PASS" : "FAILURES", g_failures);
    return (g_failures == 0) ? 0 : 1;
}
