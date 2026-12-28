#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_video.h"

/* Internal model helpers are implemented in src/video/fc_video.c; test them
   directly the way other tests include fc_k internal headers. */
#include "../src/video/fc_container_internal.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        g_checks++;                                                                                \
        if (cond) {                                                                                \
            printf("PASS: %s\n", (msg));                                                           \
        } else {                                                                                   \
            g_failures++;                                                                          \
            printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);                               \
        }                                                                                          \
    } while (0)

static int mem_balanced(const fc_mem_stats_t *before)
{
    fc_mem_stats_t now;

    fc_mem_get_stats(&now);
    return now.live_allocations == before->live_allocations && now.live_bytes == before->live_bytes;
}

static void test_parsed_model(void)
{
    fc_mem_stats_t before;
    fc_parsed_container_t parsed;
    uint32_t i = 0;

    fc_mem_get_stats(&before);
    memset(&parsed, 0xFF, sizeof(parsed));
    fc_parsed_container_init(&parsed);
    CHECK(parsed.stream_count == 0u, "parsed init zeroes stream_count");
    CHECK(parsed.streams[0].samples == NULL && parsed.streams[0].sample_count == 0u &&
              parsed.streams[0].codec_private_owned == NULL,
          "parsed init zeroes stream storage");

    for (i = 0; i < 100u; i++) {
        uint32_t stream_index = i % 2u;
        int64_t pts = (int64_t)i * 1000;
        fc_status_t st = fc_parsed_add_sample(&parsed, stream_index, (uint64_t)(1000u + i),
                                              100u + i, pts, pts - 250, (i % 10u) == 0u);

        if (st != FC_OK) {
            CHECK(0, "add_sample succeeds for 100 samples");
            break;
        }
    }
    CHECK(parsed.streams[0].sample_count == 50u, "stream 0 holds 50 samples");
    CHECK(parsed.streams[1].sample_count == 50u, "stream 1 holds 50 samples");
    CHECK(parsed.streams[0].sample_capacity >= 50u, "sample array grew by doubling");
    CHECK(parsed.stream_count == 2u, "add_sample raises stream_count");
    if (parsed.streams[1].sample_count == 50u) {
        const fc_sample_entry_t *e = &parsed.streams[1].samples[49];

        CHECK(e->offset == 1099u && e->size == 199u, "last sample offset/size recorded");
        CHECK(e->pts_us == 99000 && e->dts_us == 98750, "last sample timestamps recorded");
        CHECK(e->is_keyframe == 0, "last sample is not a keyframe");
    }
    if (parsed.streams[0].sample_count == 50u) {
        const fc_sample_entry_t *e = &parsed.streams[0].samples[0];

        CHECK(e->pts_us == 0 && e->is_keyframe == 1, "first sample keyframe recorded");
    }
    CHECK(fc_parsed_add_sample(&parsed, FC_VIDEO_MAX_STREAMS, 0u, 1u, 0, 0, 0) == FC_ERR_BOUNDS,
          "add_sample rejects stream_index == MAX");
    CHECK(fc_parsed_add_sample(NULL, 0u, 0u, 1u, 0, 0, 0) == FC_ERR_INVALID_ARG,
          "add_sample rejects NULL parsed");

    fc_parsed_container_free(&parsed);
    CHECK(parsed.stream_count == 0u && parsed.streams[0].samples == NULL &&
              parsed.streams[0].sample_count == 0u,
          "parsed free zeroes the container");
    fc_parsed_container_free(&parsed);
    CHECK(mem_balanced(&before), "parsed model leaves no allocations behind");
}

static void test_codec_private(void)
{
    fc_mem_stats_t before;
    fc_parsed_container_t parsed;
    uint8_t source[4] = {0x01u, 0x02u, 0x03u, 0x04u};
    uint8_t replacement[2] = {0xAAu, 0xBBu};

    fc_mem_get_stats(&before);
    fc_parsed_container_init(&parsed);
    parsed.streams[0].info.codec = FC_VIDEO_CODEC_H264;

    CHECK(fc_parsed_set_codec_private(&parsed, 0u, source, sizeof(source)) == FC_OK,
          "set_codec_private succeeds");
    source[0] = 0xFFu;
    CHECK(parsed.streams[0].info.codec_private_size == 4u &&
              parsed.streams[0].info.codec_private != NULL &&
              parsed.streams[0].info.codec_private[0] == 0x01u &&
              parsed.streams[0].info.codec_private[3] == 0x04u,
          "set_codec_private copies bytes (source mutation invisible)");
    CHECK(parsed.streams[0].info.codec_private == parsed.streams[0].codec_private_owned,
          "info points at the owned copy");

    CHECK(fc_parsed_set_codec_private(&parsed, 0u, replacement, sizeof(replacement)) == FC_OK,
          "set_codec_private replaces");
    CHECK(parsed.streams[0].info.codec_private_size == 2u &&
              parsed.streams[0].info.codec_private[0] == 0xAAu,
          "replaced codec_private has new bytes");
    CHECK(fc_parsed_set_codec_private(&parsed, 0u, NULL, 0u) == FC_OK,
          "set_codec_private with size 0 clears");
    CHECK(parsed.streams[0].info.codec_private == NULL &&
              parsed.streams[0].info.codec_private_size == 0u &&
              parsed.streams[0].codec_private_owned == NULL,
          "cleared codec_private is fully reset");
    CHECK(fc_parsed_set_codec_private(&parsed, FC_VIDEO_MAX_STREAMS, replacement,
                                      sizeof(replacement)) == FC_ERR_BOUNDS,
          "set_codec_private rejects stream_index == MAX");
    CHECK(fc_parsed_set_codec_private(&parsed, 0u, NULL, 3u) == FC_ERR_INVALID_ARG,
          "set_codec_private rejects NULL data with size");
    CHECK(fc_parsed_set_codec_private(NULL, 0u, replacement, sizeof(replacement)) ==
              FC_ERR_INVALID_ARG,
          "set_codec_private rejects NULL parsed");

    fc_parsed_container_free(&parsed);
    CHECK(mem_balanced(&before), "codec_private path leaves no allocations behind");
}

static void test_probe_rejects(void)
{
    fc_mem_stats_t before;
    fc_video_info_t info;
    uint8_t garbage[16] = {0x00u, 0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u,
                           0x88u, 0x99u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0xFFu};
    uint8_t truncated_ftyp[8] = {0x00u, 0x00u, 0x00u, 0x10u, 'f', 't', 'y', 'p'};

    fc_mem_get_stats(&before);
    memset(&info, 0, sizeof(info));
    info.stream_count = 0xDEADBEEFu;
    CHECK(fc_video_probe(garbage, sizeof(garbage), &info) != FC_OK, "probe rejects garbage");
    CHECK(info.stream_count == 0xDEADBEEFu, "failed probe leaves *out untouched");
    CHECK(fc_video_probe(garbage, 0u, &info) != FC_OK, "probe rejects empty buffer");
    CHECK(fc_video_probe(truncated_ftyp, sizeof(truncated_ftyp), &info) != FC_OK,
          "probe rejects truncated ftyp header");
    CHECK(fc_video_probe(NULL, sizeof(garbage), &info) == FC_ERR_INVALID_ARG,
          "probe rejects NULL data");
    CHECK(fc_video_probe(garbage, sizeof(garbage), NULL) == FC_ERR_INVALID_ARG,
          "probe rejects NULL out");
    CHECK(mem_balanced(&before), "rejected probes do not leak");
}

static void test_probe_success_if_parser_accepts(void)
{
    /* A >=16-byte ftyp box: the standalone stub parser accepts it and builds
       a fake stream; a real parser may accept or reject this minimal file,
       so only no-crash + no-leak (and field sanity on success) is asserted. */
    fc_mem_stats_t before;
    fc_video_info_t info;
    uint8_t fake_mp4[32];

    memset(fake_mp4, 0, sizeof(fake_mp4));
    fake_mp4[3] = 0x20u;
    memcpy(fake_mp4 + 4, "ftyp", 4);
    memcpy(fake_mp4 + 8, "isom", 4);

    fc_mem_get_stats(&before);
    memset(&info, 0, sizeof(info));
    if (fc_video_probe(fake_mp4, sizeof(fake_mp4), &info) == FC_OK) {
        CHECK(info.stream_count >= 1u && info.stream_count <= FC_VIDEO_MAX_STREAMS,
              "successful probe reports a plausible stream_count");
        CHECK(info.streams[0].codec_private == NULL,
              "probe clears codec_private (no handle keeps it alive)");
        printf("INFO: probe accepted the fake ftyp buffer\n");
    } else {
        printf("INFO: probe rejected the fake ftyp buffer (real parser)\n");
    }
    CHECK(mem_balanced(&before), "probe leaves no allocations behind");
}

static void test_container_success_if_parser_accepts(void)
{
    /* Same conditional contract as the probe test: exercise the success
       path when the linked parser accepts the fake buffer, and only assert
       no-crash/no-leak when it does not. */
    fc_mem_stats_t before;
    fc_container_t *container = NULL;
    fc_video_info_t info;
    uint8_t fake_mp4[32];
    const char *fake_path = "/tmp/fc_video_core_fake.mp4";
    FILE *f = NULL;

    memset(fake_mp4, 0, sizeof(fake_mp4));
    fake_mp4[3] = 0x20u;
    memcpy(fake_mp4 + 4, "ftyp", 4);
    memcpy(fake_mp4 + 8, "isom", 4);

    fc_mem_get_stats(&before);
    if (fc_container_open(fake_mp4, sizeof(fake_mp4), &container) == FC_OK) {
        CHECK(container != NULL, "container_open succeeds on accepted buffer");
        CHECK(fc_container_info(container, &info) == FC_OK, "container_info succeeds");
        CHECK(info.stream_count >= 1u && info.stream_count <= FC_VIDEO_MAX_STREAMS,
              "container_info reports a plausible stream_count");
        CHECK(info.streams[0].codec_private_size == 0u || info.streams[0].codec_private != NULL,
              "container_info codec_private is consistent");
        fc_container_close(container);
        printf("INFO: container_open accepted the fake ftyp buffer\n");
    } else {
        CHECK(container == NULL, "rejected container_open still clears *out");
        printf("INFO: container_open rejected the fake ftyp buffer (real parser)\n");
    }
    CHECK(mem_balanced(&before), "container_open/close leaves no allocations behind");

    f = fopen(fake_path, "wb");
    CHECK(f != NULL, "fake mp4 fixture file created");
    if (f != NULL) {
        size_t written = fwrite(fake_mp4, 1, sizeof(fake_mp4), f);

        CHECK(written == sizeof(fake_mp4) && fclose(f) == 0, "fake mp4 fixture written");
        fc_mem_get_stats(&before);
        container = NULL;
        if (fc_container_open_file(fake_path, &container) == FC_OK) {
            CHECK(fc_container_info(container, &info) == FC_OK, "open_file container_info");
            fc_container_close(container);
            printf("INFO: open_file accepted the fake ftyp file (owned copy)\n");
        } else {
            printf("INFO: open_file rejected the fake ftyp file (real parser)\n");
        }
        CHECK(mem_balanced(&before), "open_file/close leaves no allocations behind");
        remove(fake_path);
    }
}

static void test_container_rejects(void)
{
    fc_container_t *container = NULL;
    fc_video_info_t info;
    uint8_t garbage[16] = {0x10u, 0x20u, 0x30u, 0x40u, 0x50u, 0x60u, 0x70u, 0x7Fu,
                           0x11u, 0x22u, 0x33u, 0x44u, 0x55u, 0x66u, 0x77u, 0x18u};

    container = (fc_container_t *)(uintptr_t)0x1;
    CHECK(fc_container_open(garbage, sizeof(garbage), &container) != FC_OK,
          "container_open rejects garbage");
    CHECK(container == NULL, "failed container_open sets *out to NULL");
    CHECK(fc_container_open(NULL, sizeof(garbage), &container) == FC_ERR_INVALID_ARG &&
              container == NULL,
          "container_open rejects NULL data and clears *out");
    CHECK(fc_container_open(garbage, sizeof(garbage), NULL) == FC_ERR_INVALID_ARG,
          "container_open rejects NULL out");
    CHECK(fc_container_info(NULL, &info) == FC_ERR_INVALID_ARG, "container_info rejects NULL");
    fc_container_close(NULL);
    CHECK(1, "container_close(NULL) is safe");
}

static void test_open_file(void)
{
    fc_container_t *container = (fc_container_t *)(uintptr_t)0x1;
    const char *garbage_path = "/tmp/fc_video_core_garbage.bin";
    uint8_t garbage[16] = {0xDEu, 0xADu, 0xBEu, 0xEFu, 0x00u, 0x01u, 0x02u, 0x03u,
                           0x04u, 0x05u, 0x06u, 0x07u, 0x08u, 0x09u, 0x0Au, 0x0Bu};
    FILE *f = fopen(garbage_path, "wb");

    CHECK(fc_container_open_file("/tmp/fc_video_core_no_such_file.mp4", &container) ==
              FC_ERR_NOT_FOUND,
          "open_file on a missing path returns FC_ERR_NOT_FOUND");
    CHECK(container == NULL, "failed open_file sets *out to NULL");
    CHECK(fc_container_open_file(NULL, &container) == FC_ERR_INVALID_ARG,
          "open_file rejects NULL path");
    CHECK(fc_container_open_file(garbage_path, NULL) == FC_ERR_INVALID_ARG,
          "open_file rejects NULL out");

    CHECK(f != NULL, "garbage fixture file created");
    if (f != NULL) {
        size_t written = fwrite(garbage, 1, sizeof(garbage), f);

        CHECK(written == sizeof(garbage) && fclose(f) == 0, "garbage fixture written");
        container = (fc_container_t *)(uintptr_t)0x1;
        CHECK(fc_container_open_file(garbage_path, &container) != FC_OK,
              "open_file rejects a garbage file");
        CHECK(container == NULL, "rejected open_file sets *out to NULL");
        remove(garbage_path);
    }
}

static void test_av_sync(void)
{
    fc_av_sync_t sync;
    int64_t out = -1;

    fc_av_sync_init(NULL, 1000, 2000);
    CHECK(1, "av_sync_init(NULL) is safe");
    fc_av_sync_init(&sync, 1000, 2000);
    CHECK(sync.audio_start_us == 1000 && sync.video_start_us == 2000, "av_sync_init stores both");

    CHECK(fc_av_sync_audio_time(&sync, 2500, &out) == FC_OK && out == 1500,
          "audio_time(2500) == 1500 for audio=1000 video=2000");
    CHECK(fc_av_sync_video_time(&sync, 1500, &out) == FC_OK && out == 2500,
          "video_time(1500) == 2500 for audio=1000 video=2000");
    CHECK(fc_av_sync_audio_time(&sync, 2000, &out) == FC_OK && out == 1000,
          "audio_time at video start equals audio start");
    CHECK(fc_av_sync_audio_time(NULL, 2500, &out) == FC_ERR_INVALID_ARG,
          "audio_time rejects NULL sync");
    CHECK(fc_av_sync_audio_time(&sync, 2500, NULL) == FC_ERR_INVALID_ARG,
          "audio_time rejects NULL out");
    CHECK(fc_av_sync_video_time(NULL, 1500, &out) == FC_ERR_INVALID_ARG,
          "video_time rejects NULL sync");
    CHECK(fc_av_sync_video_time(&sync, 1500, NULL) == FC_ERR_INVALID_ARG,
          "video_time rejects NULL out");

    fc_av_sync_init(&sync, 1000, 0);
    out = -777;
    CHECK(fc_av_sync_audio_time(&sync, INT64_MAX, &out) == FC_ERR_OVERFLOW && out == -777,
          "audio_time addition overflow near INT64_MAX");
    fc_av_sync_init(&sync, 2000, 0);
    CHECK(fc_av_sync_video_time(&sync, INT64_MIN, &out) == FC_ERR_OVERFLOW && out == -777,
          "video_time subtraction overflow near INT64_MIN");

    fc_av_sync_init(&sync, 0, -5000);
    CHECK(fc_av_sync_audio_time(&sync, INT64_MAX, &out) == FC_ERR_OVERFLOW,
          "audio_time subtraction overflow");
    fc_av_sync_init(&sync, 5000, 0);
    CHECK(fc_av_sync_video_time(&sync, INT64_MIN, &out) == FC_ERR_OVERFLOW,
          "video_time subtraction overflow");
}

/* Regression (#19): fc_container_open_file hands its read buffer to
   fc_container_wrap with data_owned=1. On a parse failure wrap must free the
   buffer itself (and open_file must not free it again), so the fc_mem
   baseline must be unchanged and *out NULL. OOM of the container allocation
   inside wrap cannot be injected through the public API (fc_mem_alloc(NULL)
   uses the default allocator), so that path is covered by an external
   malloc-failure harness; these cases pin the owned parse-failure path. */
static void test_open_file_owned_parse_failure_no_leak(void)
{
    static const uint8_t garbage[16] = {0xDEu, 0xADu, 0xBEu, 0xEFu, 0x00u, 0x01u, 0x02u, 0x03u,
                                        0x04u, 0x05u, 0x06u, 0x07u, 0x08u, 0x09u, 0x0Au, 0x0Bu};
    /* RIFF/AVI magic only: sniffed as AVI, then the parser fails (no hdrl). */
    static const uint8_t truncated_avi[12] = {'R', 'I', 'F', 'F', 0x04u, 0x00u,
                                              0x00u, 0x00u, 'A', 'V', 'I', ' '};
    const char *paths[3] = {"/tmp/fc_video_core_owned_garbage.bin",
                            "/tmp/fc_video_core_owned_trunc.avi", "/tmp/fc_video_core_owned_empty.bin"};
    const uint8_t *blobs[3] = {garbage, truncated_avi, garbage};
    const size_t lens[3] = {sizeof(garbage), sizeof(truncated_avi), 0u};
    int k = 0;

    for (k = 0; k < 3; k++) {
        fc_mem_stats_t before;
        fc_container_t *container = (fc_container_t *)(uintptr_t)0x1;
        FILE *f = fopen(paths[k], "wb");

        CHECK(f != NULL, "owned-failure fixture file created");
        if (f == NULL) {
            continue;
        }
        CHECK((lens[k] == 0u || fwrite(blobs[k], 1, lens[k], f) == lens[k]) && fclose(f) == 0,
              "owned-failure fixture written");
        fc_mem_get_stats(&before);
        CHECK(fc_container_open_file(paths[k], &container) != FC_OK,
              "open_file rejects unparseable file (owned path)");
        CHECK(container == NULL, "rejected owned open_file sets *out to NULL");
        CHECK(mem_balanced(&before), "owned parse-failure path leaves no allocations behind");
        remove(paths[k]);
    }
}

int main(void)
{
    test_parsed_model();
    test_codec_private();
    test_probe_rejects();
    test_probe_success_if_parser_accepts();
    test_container_success_if_parser_accepts();
    test_container_rejects();
    test_open_file();
    test_open_file_owned_parse_failure_no_leak();
    test_av_sync();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
