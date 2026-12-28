#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_h265.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"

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

/* Fixtures: ffmpeg libx265, 160x120, 25 fps, 0.4 s, yuv420p.
 * - kAnnexB: first 84 bytes of the raw HEVC Annex B stream, covering
 *   exactly the VPS, SPS and PPS NAL units (with start codes and
 *   emulation-prevention bytes intact).
 * - kHvcc: the hvcC box from the MP4 encode, trimmed to its
 *   VPS/SPS/PPS arrays (the 2292-byte SEI array was dropped; the
 *   header bytes, including lengthSizeMinusOne, are unchanged). */
static const uint8_t kAnnexB[] = {
    0x00,0x00,0x00,0x01,0x40,0x01,0x0c,0x01,0xff,0xff,0x01,0x60,0x00,0x00,0x03,0x00,
    0x90,0x00,0x00,0x03,0x00,0x00,0x03,0x00,0x1e,0x95,0x98,0x09,0x00,0x00,0x00,0x01,
    0x42,0x01,0x01,0x01,0x60,0x00,0x00,0x03,0x00,0x90,0x00,0x00,0x03,0x00,0x00,0x03,
    0x00,0x1e,0xa0,0x14,0x20,0x79,0x65,0x95,0x9a,0x49,0x32,0xbc,0x05,0xa0,0x20,0x00,
    0x00,0x03,0x00,0x20,0x00,0x00,0x03,0x03,0x21,0x00,0x00,0x00,0x01,0x44,0x01,0xc1,
    0x72,0xb4,0x62,0x40,
};
static const uint8_t kHvcc[] = {
    0x01,0x01,0x60,0x00,0x00,0x00,0x90,0x00,0x00,0x00,0x00,0x00,0x1e,0xf0,0x00,0xfc,
    0xfd,0xf8,0xf8,0x00,0x00,0x0f,0x03,0x20,0x00,0x01,0x00,0x18,0x40,0x01,0x0c,0x01,
    0xff,0xff,0x01,0x60,0x00,0x00,0x03,0x00,0x90,0x00,0x00,0x03,0x00,0x00,0x03,0x00,
    0x1e,0x95,0x98,0x09,0x21,0x00,0x01,0x00,0x29,0x42,0x01,0x01,0x01,0x60,0x00,0x00,
    0x03,0x00,0x90,0x00,0x00,0x03,0x00,0x00,0x03,0x00,0x1e,0xa0,0x14,0x20,0x79,0x65,
    0x95,0x9a,0x49,0x32,0xbc,0x05,0xa0,0x20,0x00,0x00,0x03,0x00,0x20,0x00,0x00,0x03,
    0x03,0x21,0x22,0x00,0x01,0x00,0x07,0x44,0x01,0xc1,0x72,0xb4,0x62,0x40,
};

static void check_probe(const char *label, const uint8_t *data, size_t len,
                        const uint8_t *cp, size_t cp_len)
{
    fc_video_stream_info_t info;
    fc_status_t st = fc_h265_probe(data, len, cp, cp_len, &info);
    char msg[128];
    snprintf(msg, sizeof(msg), "%s: probe succeeds", label);
    CHECK(st == FC_OK, msg);
    if (st != FC_OK) {
        printf("       status=%d (%s)\n", (int)st, fc_status_str(st));
        return;
    }
    snprintf(msg, sizeof(msg), "%s: codec H265, 160x120", label);
    CHECK(info.codec == FC_VIDEO_CODEC_H265 && info.width == 160 && info.height == 120, msg);
    if (!(info.width == 160 && info.height == 120)) {
        printf("       got %ux%u codec=%d\n", info.width, info.height, (int)info.codec);
    }
    snprintf(msg, sizeof(msg), "%s: fps 25/1 from VUI timing", label);
    CHECK(info.fps_num == 25 && info.fps_den == 1, msg);
    if (!(info.fps_num == 25 && info.fps_den == 1)) {
        printf("       got fps %u/%u\n", info.fps_num, info.fps_den);
    }
    snprintf(msg, sizeof(msg), "%s: duration -1, not audio", label);
    CHECK(info.duration_us == -1 && info.is_audio == 0, msg);
}

/* --- Regression tests: start-code scan at buffer end, SPS i+4 wrap. --- */

typedef struct {
    uint8_t buf[512];
    size_t bitpos;
} fc_test_bw_t;

static void fc_test_bw_put(fc_test_bw_t *bw, uint32_t value, uint32_t nbits)
{
    uint32_t k;
    for (k = nbits; k > 0; k--) {
        size_t byte = bw->bitpos / 8u;
        uint32_t bit = (value >> (k - 1u)) & 1u;
        if (bit != 0u) {
            bw->buf[byte] = (uint8_t)(bw->buf[byte] | (uint8_t)(0x80u >> (bw->bitpos % 8u)));
        }
        bw->bitpos++;
    }
}

static void fc_test_bw_ue(fc_test_bw_t *bw, uint32_t value)
{
    uint64_t vp = (uint64_t)value + 1u;
    uint32_t leading = 0;
    uint32_t k;
    while ((UINT64_C(1) << (leading + 1u)) <= vp) {
        leading++;
    }
    for (k = 0; k < leading; k++) {
        fc_test_bw_put(bw, 0u, 1u);
    }
    fc_test_bw_put(bw, 1u, 1u);
    if (leading > 0u) {
        fc_test_bw_put(bw, value - (uint32_t)((UINT64_C(1) << leading) - 1u), leading);
    }
}

static void test_h265_end_of_buffer_and_log2_wrap(void)
{
    fc_video_stream_info_t info;
    fc_status_t st;
    size_t cut;

    /* Truncations inside/just after the 4-byte SPS start code of kAnnexB
     * (start code at offsets 33..36, payload at 37): the start-code scan
     * must not read past the end and must return a clean error. */
    for (cut = 29; cut <= 40; cut++) {
        st = fc_h265_probe(kAnnexB, cut, NULL, 0, &info);
        if (st == FC_OK) {
            break;
        }
    }
    CHECK(cut > 40, "annexb truncations inside SPS start code: clean error, no crash");

    /* Partial/complete start codes ending exactly at the buffer end. */
    {
        static const uint8_t partial3[] = {0x00, 0x00, 0x00};
        static const uint8_t start3[] = {0x00, 0x00, 0x01};
        static const uint8_t start4[] = {0x00, 0x00, 0x00, 0x01};
        static const uint8_t tail_partial[] = {'x', 0x00, 0x00, 0x00};
        static const uint8_t tail_two[] = {'x', 'y', 0x00, 0x00};
        st = fc_h265_probe(partial3, sizeof(partial3), NULL, 0, &info);
        CHECK(st != FC_OK, "partial 4-byte start code at end: error");
        st = fc_h265_probe(start3, sizeof(start3), NULL, 0, &info);
        CHECK(st != FC_OK, "3-byte start code with no payload: error");
        st = fc_h265_probe(start4, sizeof(start4), NULL, 0, &info);
        CHECK(st != FC_OK, "4-byte start code with no payload: error");
        st = fc_h265_probe(tail_partial, sizeof(tail_partial), NULL, 0, &info);
        CHECK(st != FC_OK, "garbage + partial start code at end: error");
        st = fc_h265_probe(tail_two, sizeof(tail_two), NULL, 0, &info);
        CHECK(st != FC_OK, "garbage + two zero bytes at end: error");
    }

    /* Crafted SPS: log2_max_pic_order_cnt_lsb_minus4 = UINT32_MAX-1.
     * Unchecked i + 4 wraps to 2 and passes the <=16 check; the checked
     * parser must reject it with INVALID_FORMAT before that. The 0xFF
     * tail makes the unchecked path reach scaling-list parsing (which
     * returns UNSUPPORTED), so INVALID_FORMAT proves the early reject. */
    {
        fc_test_bw_t bw;
        size_t nals_len;
        memset(&bw, 0, sizeof(bw));
        /* Annex B 4-byte start code + SPS header (type 33). */
        bw.buf[0] = 0x00;
        bw.buf[1] = 0x00;
        bw.buf[2] = 0x00;
        bw.buf[3] = 0x01;
        bw.buf[4] = 0x42;
        bw.buf[5] = 0x01;
        bw.bitpos = 6u * 8u;
        fc_test_bw_put(&bw, 0u, 4u);          /* sps_video_parameter_set_id */
        fc_test_bw_put(&bw, 0u, 3u);          /* max_sub_layers_minus1 */
        fc_test_bw_put(&bw, 1u, 1u);          /* temporal_id_nesting_flag */
        fc_test_bw_put(&bw, 0xFFFFFFFFu, 32u); /* ptl profile, part 1 */
        fc_test_bw_put(&bw, 0xFFu, 8u);       /* ptl profile, part 2 (40 total) */
        fc_test_bw_put(&bw, 0xFFFFFFFFu, 32u); /* ptl constraints, part 1 */
        fc_test_bw_put(&bw, 0xFFFFu, 16u);    /* ptl constraints, part 2 (48 total) */
        fc_test_bw_put(&bw, 0xFFu, 8u);       /* general_level_idc */
        fc_test_bw_ue(&bw, 0u);               /* sps_seq_parameter_set_id */
        fc_test_bw_ue(&bw, 1u);               /* chroma_format_idc */
        fc_test_bw_ue(&bw, 160u);             /* pic_width_in_luma_samples */
        fc_test_bw_ue(&bw, 120u);             /* pic_height_in_luma_samples */
        fc_test_bw_put(&bw, 0u, 1u);          /* conformance_window_flag */
        fc_test_bw_ue(&bw, 0u);               /* bit_depth_luma_minus8 */
        fc_test_bw_ue(&bw, 0u);               /* bit_depth_chroma_minus8 */
        fc_test_bw_ue(&bw, 4294967294u);      /* log2_max_pic_order_cnt_lsb_minus4 */
        nals_len = (bw.bitpos + 7u) / 8u;
        memset(&bw.buf[nals_len], 0xFF, 16u);
        nals_len += 16u;
        st = fc_h265_probe(bw.buf, nals_len, NULL, 0, &info);
        CHECK(st == FC_ERR_INVALID_FORMAT,
              "SPS log2_minus4 near UINT32_MAX: INVALID_FORMAT (no i+4 wrap)");
        if (st != FC_ERR_INVALID_FORMAT) {
            printf("       status=%d (%s)\n", (int)st, fc_status_str(st));
        }
    }
}

int main(void)
{
    fc_video_stream_info_t info;
    fc_image_t *image = NULL;
    fc_status_t st;
    size_t cut;
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    /* Annex B data, no codec_private. */
    check_probe("annexb", kAnnexB, sizeof(kAnnexB), NULL, 0);

    /* hvcc codec_private, no sample data. */
    check_probe("hvcc-only", NULL, 0, kHvcc, sizeof(kHvcc));

    /* hvcc codec_private plus length-prefixed-style sample bytes: the
     * SPS comes from the hvcc, so the data content does not matter. */
    check_probe("hvcc+annexb-data", kAnnexB, sizeof(kAnnexB), kHvcc, sizeof(kHvcc));

    /* Decoding is not implemented, for either input form. */
    image = (fc_image_t *)(uintptr_t)1;
    st = fc_h265_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 0, &image);
    CHECK(st == FC_ERR_UNSUPPORTED && image == NULL, "decode annexb: UNSUPPORTED, out NULL");
    image = (fc_image_t *)(uintptr_t)1;
    st = fc_h265_decode_frame(NULL, 0, kHvcc, sizeof(kHvcc), &image);
    CHECK(st == FC_ERR_UNSUPPORTED && image == NULL, "decode hvcc: UNSUPPORTED, out NULL");
    st = fc_h265_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 0, NULL);
    CHECK(st == FC_ERR_INVALID_ARG, "decode NULL out: INVALID_ARG");

    /* Bad arguments. */
    CHECK(fc_h265_probe(kAnnexB, sizeof(kAnnexB), NULL, 0, NULL) == FC_ERR_INVALID_ARG,
          "probe NULL out: INVALID_ARG");
    CHECK(fc_h265_probe(NULL, 0, NULL, 0, &info) == FC_ERR_INVALID_ARG,
          "probe empty inputs: INVALID_ARG");
    CHECK(fc_h265_probe(NULL, 4, NULL, 0, &info) == FC_ERR_INVALID_ARG,
          "probe NULL data with len: INVALID_ARG");

    /* Garbage must error, not crash and not succeed. */
    {
        static const uint8_t garbage[] = {
            'n','o','t',' ','h','e','v','c',' ','a','t',' ','a','l','l','.',
        };
        st = fc_h265_probe(garbage, sizeof(garbage), NULL, 0, &info);
        CHECK(st != FC_OK, "garbage text: error");
    }
    {
        static const uint8_t zeros[64] = {0};
        st = fc_h265_probe(zeros, sizeof(zeros), NULL, 0, &info);
        CHECK(st != FC_OK, "zero-filled buffer: error");
        st = fc_h265_probe(zeros, sizeof(zeros), zeros, sizeof(zeros), &info);
        CHECK(st != FC_OK, "zero-filled hvcc: error");
    }

    /* Fuzz-lite: every truncation of both fixtures must be handled
     * without crashing. Truncations that keep a complete SPS are
     * allowed to succeed; short cuts (no complete SPS possible) must
     * error. */
    for (cut = 0; cut <= sizeof(kAnnexB); cut++) {
        st = fc_h265_probe(kAnnexB, cut, NULL, 0, &info);
        if (cut < 40 && st == FC_OK) {
            CHECK(0, "annexb short truncation: error");
            printf("       cut=%zu unexpectedly OK\n", cut);
            break;
        }
    }
    CHECK(1, "annexb truncations: no crash");
    for (cut = 0; cut <= sizeof(kHvcc); cut++) {
        st = fc_h265_probe(NULL, 0, kHvcc, cut, &info);
        if (cut < 40 && st == FC_OK) {
            CHECK(0, "hvcc short truncation: error");
            printf("       cut=%zu unexpectedly OK\n", cut);
            break;
        }
    }
    CHECK(1, "hvcc truncations: no crash");

    /* Bit flips in the SPS region must also be handled without
     * crashing (success is acceptable when the flipped bits still
     * describe a structurally readable SPS). */
    {
        uint8_t mutated[sizeof(kAnnexB)];
        uint32_t seed = 0x12345678u;
        int trial;
        for (trial = 0; trial < 200; trial++) {
            size_t at;
            memcpy(mutated, kAnnexB, sizeof(mutated));
            seed = seed * 1664525u + 1013904223u;
            at = (seed >> 16) % sizeof(mutated);
            mutated[at] = (uint8_t)(mutated[at] ^ (1u << ((seed >> 8) & 7u)));
            (void)fc_h265_probe(mutated, sizeof(mutated), NULL, 0, &info);
        }
        CHECK(1, "mutated annexb: no crash");
    }

    test_h265_end_of_buffer_and_log2_wrap();

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
