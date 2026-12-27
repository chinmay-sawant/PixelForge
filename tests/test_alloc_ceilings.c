#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_aac.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_flac.h"
#include "framecore/fc_mp3.h"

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

/* Mirror of the internal ceiling in src/memory/fc_buffer.c. The define
 * is intentionally not exported in fc_buffer.h; keep the two in sync. */
#define FC_BUFFER_MAX_FOR_TEST ((size_t)1024u * 1024u * 1024u)

/* Silence fixture (mono, 4096 frames) copied from tests/test_flac.c,
 * which generated it with ffmpeg's FLAC encoder. */
static const uint8_t kFixtureSilence[] = {
    0x66, 0x4c, 0x61, 0x43, 0x00, 0x00, 0x00, 0x22, 0x12, 0x00, 0x12, 0x00,
    0x00, 0x00, 0x0b, 0x00, 0x00, 0x0b, 0x0a, 0xc4, 0x40, 0xf0, 0x00, 0x00,
    0x10, 0x00, 0x08, 0x29, 0xf7, 0x17, 0x40, 0xaa, 0xb1, 0xab, 0x98, 0xb3,
    0x3e, 0xae, 0x21, 0xde, 0xe1, 0x22, 0x84, 0x00, 0x00, 0x2c, 0x0c, 0x00,
    0x00, 0x00, 0x4c, 0x61, 0x76, 0x66, 0x36, 0x31, 0x2e, 0x31, 0x2e, 0x31,
    0x30, 0x30, 0x01, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x65, 0x6e,
    0x63, 0x6f, 0x64, 0x65, 0x72, 0x3d, 0x4c, 0x61, 0x76, 0x66, 0x36, 0x31,
    0x2e, 0x31, 0x2e, 0x31, 0x30, 0x30, 0xff, 0xf8, 0xc9, 0x08, 0x00, 0x95,
    0x00, 0x00, 0x00, 0x21, 0xbd};

static void test_buffer_ceiling(void)
{
    fc_buffer_t buf;
    size_t cap_before = 0;
    uint8_t byte = 0x41u;

    fc_buffer_init(&buf);
    /* A reserve past the ceiling fails before any allocation. */
    CHECK(fc_buffer_reserve(&buf, FC_BUFFER_MAX_FOR_TEST + 1u) == FC_ERR_OVERFLOW,
          "buffer reserve past ceiling is OVERFLOW");
    CHECK(buf.data == NULL && buf.len == 0u && buf.cap == 0u,
          "buffer reserve past ceiling allocates nothing");

    CHECK(fc_buffer_append(&buf, "abc", 3u) == FC_OK && buf.len == 3u && buf.cap >= 64u,
          "buffer normal append still works");
    cap_before = buf.cap;

    /* White-box: pretend len already sits at the ceiling. The struct
     * fields are public, and the ceiling checks fire before any byte
     * is touched, so no 1 GiB allocation happens here. */
    buf.len = FC_BUFFER_MAX_FOR_TEST;
    CHECK(fc_buffer_append(&buf, &byte, 1u) == FC_ERR_OVERFLOW,
          "buffer append past ceiling is OVERFLOW");
    CHECK(buf.len == FC_BUFFER_MAX_FOR_TEST && buf.cap == cap_before,
          "buffer append past ceiling leaves len/cap unchanged");
    CHECK(fc_buffer_reserve(&buf, 1u) == FC_ERR_OVERFLOW,
          "buffer reserve at ceiling +1 is OVERFLOW");
    CHECK(fc_buffer_append_fill(&buf, 0xAAu, 1u) == FC_ERR_OVERFLOW,
          "buffer append_fill past ceiling is OVERFLOW");
    CHECK(buf.cap == cap_before, "buffer ceiling failures leave cap unchanged");

    buf.len = 0u;
    CHECK(fc_buffer_append_u8(&buf, byte) == FC_OK && buf.len == 1u,
          "buffer usable again after len reset");
    fc_buffer_free(&buf);
    CHECK(buf.data == NULL && buf.len == 0u && buf.cap == 0u, "buffer free zeroes struct");
}

/* Build "fLaC" + a single last STREAMINFO block (44100 Hz, stereo,
 * 16-bit) declaring total_samples, with no audio frames after it. */
static void make_flac_header(uint64_t total_samples, uint8_t *data, size_t *len_out)
{
    uint8_t *blk = NULL;
    uint32_t rate = 44100u;

    memset(data, 0, 42u);
    memcpy(data, "fLaC", 4u);
    data[4] = 0x80u; /* last metadata block, type 0 (STREAMINFO) */
    data[7] = 34u;   /* STREAMINFO length */
    blk = data + 8;
    blk[0] = 0x10u; /* min blocksize 4096 */
    blk[2] = 0x10u; /* max blocksize 4096 */
    blk[10] = (uint8_t)((rate >> 12) & 0xFFu);
    blk[11] = (uint8_t)((rate >> 4) & 0xFFu);
    blk[12] = (uint8_t)(((rate & 0xFu) << 4) | (1u << 1) | ((16u - 1u) >> 4));
    blk[13] = (uint8_t)(((15u & 0xFu) << 4) | ((total_samples >> 32) & 0xFu));
    blk[14] = (uint8_t)((total_samples >> 24) & 0xFFu);
    blk[15] = (uint8_t)((total_samples >> 16) & 0xFFu);
    blk[16] = (uint8_t)((total_samples >> 8) & 0xFFu);
    blk[17] = (uint8_t)(total_samples & 0xFFu);
    *len_out = 42u;
}

static void test_flac_streaminfo_ceiling(void)
{
    uint8_t data[42];
    size_t len = 0;
    fc_audio_buffer_t *out = NULL;
    fc_status_t st = FC_OK;

    make_flac_header((uint64_t)FC_AUDIO_MAX_FRAMES + 1u, data, &len);
    st = fc_flac_decode(data, len, &out);
    CHECK(st == FC_ERR_OVERFLOW, "flac STREAMINFO total over ceiling is OVERFLOW");
    CHECK(out == NULL, "flac STREAMINFO over ceiling yields no output");

    /* Exactly at the ceiling passes the up-front check and fails later
     * on the missing frames instead: the boundary is not off by one. */
    make_flac_header((uint64_t)FC_AUDIO_MAX_FRAMES, data, &len);
    out = NULL;
    st = fc_flac_decode(data, len, &out);
    CHECK(st == FC_ERR_TRUNCATED, "flac STREAMINFO total at ceiling is not OVERFLOW");
    CHECK(out == NULL, "flac truncated stream yields no output");
}

static void test_garbage_is_not_overflow(void)
{
    static const uint8_t garbage[] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
        'n', 'o', 't', ' ', 'm', 'e', 'd', 'i', 'a'};
    fc_audio_buffer_t *out = NULL;
    fc_status_t st = FC_OK;

    st = fc_flac_decode(garbage, sizeof(garbage), &out);
    CHECK(st != FC_OK && st != FC_ERR_OVERFLOW && out == NULL,
          "flac garbage errors without OVERFLOW");

    st = fc_mp3_decode(garbage, sizeof(garbage), &out);
    CHECK(st != FC_OK && st != FC_ERR_OVERFLOW && out == NULL,
          "mp3 garbage errors without OVERFLOW");

    st = fc_aac_decode(garbage, sizeof(garbage), &out);
    CHECK(st != FC_OK && st != FC_ERR_OVERFLOW && out == NULL,
          "aac garbage errors without OVERFLOW");
}

static void test_valid_flac_still_decodes(void)
{
    fc_audio_buffer_t *out = NULL;

    CHECK(fc_flac_decode(kFixtureSilence, sizeof(kFixtureSilence), &out) == FC_OK,
          "valid tiny flac still decodes");
    CHECK(out != NULL && out->frames == 4096u && out->channels == 1u,
          "valid tiny flac shape unchanged");
    fc_audio_destroy(out);
}

int main(void)
{
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    test_buffer_ceiling();
    test_flac_streaminfo_ceiling();
    test_garbage_is_not_overflow();
    test_valid_flac_still_decodes();

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
