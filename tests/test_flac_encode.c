#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_flac.h"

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

#define FC_TEST_PI 3.14159265358979323846

static void store_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void store_u24le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
}

static void store_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int32_t load_s16(const fc_audio_buffer_t *buf, uint64_t index)
{
    const uint8_t *p = buf->data + (size_t)index * 2u;
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
    return (u >= 32768u) ? (int32_t)u - 65536 : (int32_t)u;
}

static int32_t load_s24(const fc_audio_buffer_t *buf, uint64_t index)
{
    const uint8_t *p = buf->data + (size_t)index * 3u;
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    return (u >= 8388608u) ? (int32_t)u - 16777216 : (int32_t)u;
}

static int32_t load_s32(const fc_audio_buffer_t *buf, uint64_t index)
{
    const uint8_t *p = buf->data + (size_t)index * 4u;
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
                 ((uint32_t)p[3] << 24);
    return (u >= 2147483648u) ? (int32_t)((int64_t)u - 4294967296LL) : (int32_t)u;
}

static fc_status_t roundtrip(const fc_audio_buffer_t *src, fc_audio_buffer_t **dec_out,
                             fc_buffer_t *enc_out)
{
    fc_buffer_t enc;
    fc_status_t st = FC_OK;

    fc_buffer_init(&enc);
    st = fc_flac_encode(src, &enc);
    if (st == FC_OK) {
        st = fc_flac_decode(enc.data, enc.len, dec_out);
    }
    if (enc_out != NULL) {
        *enc_out = enc;
    } else {
        fc_buffer_free(&enc);
    }
    return st;
}

static void test_s16_stereo(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    uint64_t frames = 9000;
    uint64_t i = 0;
    uint32_t seed = 12345u;
    int exact = 1;

    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, frames, &src) == FC_OK, "s16 create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        double left = 12000.0 * sin(2.0 * FC_TEST_PI * 440.0 * (double)i / 44100.0);
        double right = 9000.0 * sin(2.0 * FC_TEST_PI * 554.0 * (double)i / 44100.0);
        int32_t lv = 0;
        int32_t rv = 0;
        seed = seed * 1664525u + 1013904223u;
        lv = (int32_t)left + (int32_t)(seed % 401u) - 200;
        seed = seed * 1664525u + 1013904223u;
        rv = (int32_t)right + (int32_t)(seed % 401u) - 200;
        store_u16le(src->data + (size_t)(i * 2u) * 2u, (uint16_t)lv);
        store_u16le(src->data + (size_t)(i * 2u + 1u) * 2u, (uint16_t)rv);
    }
    fc_buffer_init(&enc);
    CHECK(roundtrip(src, &dec, &enc) == FC_OK && dec != NULL, "s16 roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S16 && dec->channels == 2 && dec->frames == frames &&
                  dec->sample_rate == 44100,
              "s16 decoded info");
        for (i = 0; i < frames * 2u; i++) {
            if (load_s16(dec, i) != load_s16(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "s16 samples exact");
        CHECK(enc.len > 42u && enc.len < src->data_size, "s16 compressed smaller than PCM");
        printf("info: s16 stereo %llu frames: pcm %zu bytes, flac %zu bytes\n",
               (unsigned long long)frames, src->data_size, enc.len);
    }
    fc_buffer_free(&enc);
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_s24_mono(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    uint64_t frames = 3000;
    uint64_t i = 0;
    int exact = 1;

    CHECK(fc_audio_create(48000, 1, FC_AUDIO_FMT_S24, frames, &src) == FC_OK, "s24 create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        int32_t v = (int32_t)(7000000.0 * sin(2.0 * FC_TEST_PI * 330.0 * (double)i / 48000.0)) +
                    (int32_t)((i * 2654435761u) % 200000u) - 100000;
        if (i == 100u) {
            v = 8388607;
        } else if (i == 101u) {
            v = -8388608;
        } else if (i == 2500u) {
            v = 8388607;
        } else if (i == 2501u) {
            v = -8388608;
        }
        store_u24le(src->data + (size_t)i * 3u, (uint32_t)v);
    }
    CHECK(roundtrip(src, &dec, NULL) == FC_OK && dec != NULL, "s24 roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S24 && dec->channels == 1 && dec->frames == frames,
              "s24 decoded info");
        for (i = 0; i < frames; i++) {
            if (load_s24(dec, i) != load_s24(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "s24 samples exact");
    }
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_u8_and_md5_vector(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    uint64_t frames = 257;
    uint64_t i = 0;
    int exact = 1;
    /* U8 225,226,227 convert to signed 97,98,99: MD5 input bytes "abc". */
    static const uint8_t kAbcDigest[16] = {0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f, 0xb0,
                                           0xd6, 0x96, 0x3f, 0x7d, 0x28, 0xe1, 0x7f, 0x72};

    CHECK(fc_audio_create(22050, 1, FC_AUDIO_FMT_U8, frames, &src) == FC_OK, "u8 create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        src->data[i] = (uint8_t)(128 + (int32_t)(60.0 * sin(2.0 * FC_TEST_PI * 220.0 *
                                                            (double)i / 22050.0)));
    }
    src->data[0] = 0u;
    src->data[1] = 255u;
    fc_buffer_init(&enc);
    CHECK(roundtrip(src, &dec, &enc) == FC_OK && dec != NULL, "u8 roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S16 && dec->frames == frames, "u8 decoded info");
        for (i = 0; i < frames; i++) {
            int32_t want = ((int32_t)src->data[i] - 128) * 256;
            if (load_s16(dec, i) != want) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "u8 samples shifted into S16 exact");
    }
    fc_buffer_free(&enc);
    fc_audio_destroy(dec);
    fc_audio_destroy(src);

    /* MD5 known vector, observed through STREAMINFO bytes 18..33
       (file offset 4 + 4 + 18 = 26). */
    CHECK(fc_audio_create(8000, 1, FC_AUDIO_FMT_U8, 3, &src) == FC_OK, "md5 vector create");
    if (src == NULL) {
        return;
    }
    src->data[0] = 225u;
    src->data[1] = 226u;
    src->data[2] = 227u;
    fc_buffer_init(&enc);
    CHECK(fc_flac_encode(src, &enc) == FC_OK, "md5 vector encode");
    CHECK(enc.len >= 42u && memcmp(enc.data + 26, kAbcDigest, 16u) == 0,
          "STREAMINFO MD5 matches md5(abc) vector");
    dec = NULL;
    CHECK(fc_flac_decode(enc.data, enc.len, &dec) == FC_OK && dec != NULL, "md5 vector decode");
    if (dec != NULL && dec->frames == 3u) {
        CHECK(load_s16(dec, 0) == (97 << 8) && load_s16(dec, 1) == (98 << 8) &&
                  load_s16(dec, 2) == (99 << 8),
              "md5 vector samples");
    }
    fc_buffer_free(&enc);
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_f32(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    uint64_t frames = 2000;
    uint64_t i = 0;
    int near_ok = 1;

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_F32, frames, &src) == FC_OK, "f32 create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        float v = (float)(0.8 * sin(2.0 * FC_TEST_PI * 660.0 * (double)i / 44100.0));
        uint32_t u = 0;
        memcpy(&u, &v, sizeof(u));
        store_u32le(src->data + (size_t)i * 4u, u);
    }
    CHECK(roundtrip(src, &dec, NULL) == FC_OK && dec != NULL, "f32 roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S32 && dec->frames == frames, "f32 decoded info");
        for (i = 0; i < frames; i++) {
            float fv = 0.0f;
            uint32_t u = 0;
            double d = 0.0;
            int64_t want = 0;
            int64_t got = 0;
            int64_t diff = 0;
            memcpy(&u, src->data + (size_t)i * 4u, sizeof(u));
            memcpy(&fv, &u, sizeof(fv));
            d = (double)fv;
            if (d > 1.0) {
                d = 1.0;
            } else if (d < -1.0) {
                d = -1.0;
            }
            want = (int64_t)llround(d * 2147483647.0);
            got = (int64_t)load_s32(dec, i);
            diff = got - want;
            if (diff < 0) {
                diff = -diff;
            }
            if (diff > 2) {
                near_ok = 0;
                break;
            }
        }
        CHECK(near_ok, "f32 quantized within 2 LSB of S32");
    }
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_extremes_and_file(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    const char *path = "/tmp/fc_test_flac_encode.flac";
    uint64_t frames = 512;
    uint64_t i = 0;
    int exact = 1;

    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, frames, &src) == FC_OK, "extremes create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        int32_t lv = (i % 2u == 0u) ? 32767 : -32768;
        int32_t rv = (i % 2u == 0u) ? -32768 : 32767;
        store_u16le(src->data + (size_t)(i * 2u) * 2u, (uint16_t)lv);
        store_u16le(src->data + (size_t)(i * 2u + 1u) * 2u, (uint16_t)rv);
    }
    CHECK(fc_flac_encode_file(src, path) == FC_OK, "encode_file extremes");
    CHECK(fc_flac_decode_file(path, &dec) == FC_OK && dec != NULL, "decode_file extremes");
    if (dec != NULL) {
        for (i = 0; i < frames * 2u; i++) {
            if (load_s16(dec, i) != load_s16(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "alternating extremes exact");
    }
    CHECK(remove(path) == 0, "flac encode temp removed");
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_s32_extremes(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    uint64_t frames = 300;
    uint64_t i = 0;
    int exact = 1;

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S32, frames, &src) == FC_OK, "s32 create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        int32_t v = (i % 2u == 0u) ? (int32_t)(-2147483647 - 1) : 2147483647;
        if (i >= 100u && i < 200u) {
            v = (int32_t)(1000000000.0 * sin(2.0 * FC_TEST_PI * 440.0 * (double)i / 44100.0));
        }
        store_u32le(src->data + (size_t)i * 4u, (uint32_t)v);
    }
    CHECK(roundtrip(src, &dec, NULL) == FC_OK && dec != NULL, "s32 roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S32 && dec->frames == frames, "s32 decoded info");
        for (i = 0; i < frames; i++) {
            if (load_s32(dec, i) != load_s32(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "s32 extremes exact");
    }
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_many_frames_coded_number(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    /* 200 full 4096 blocks plus a short tail: frame indices >= 128 need
       the multi-byte coded-number encoding. Silence (U8 128) keeps the
       decode comparison simple. */
    uint64_t frames = 200u * 4096u + 10u;
    uint64_t i = 0;
    int exact = 1;

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_U8, frames, &src) == FC_OK, "many frames create");
    if (src == NULL) {
        return;
    }
    memset(src->data, 128, src->data_size);
    src->data[frames - 1u] = 200u;
    CHECK(roundtrip(src, &dec, NULL) == FC_OK && dec != NULL, "many frames roundtrip");
    if (dec != NULL) {
        CHECK(dec->frames == frames, "many frames count");
        for (i = 0; i < frames; i++) {
            int32_t want = (i == frames - 1u) ? (72 * 256) : 0;
            if (load_s16(dec, i) != want) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "many frames samples exact");
    }
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_errors(void)
{
    fc_audio_buffer_t *buf = NULL;
    fc_buffer_t out;
    fc_audio_buffer_t fake;
    uint8_t dummy[8];

    fc_buffer_init(&out);
    CHECK(fc_flac_encode(NULL, &out) == FC_ERR_INVALID_ARG, "encode NULL buf");
    CHECK(fc_flac_encode_file(NULL, "/tmp/fc_test_flac_encode.flac") == FC_ERR_INVALID_ARG,
          "encode_file NULL buf");

    CHECK(fc_audio_create(44100, 9, FC_AUDIO_FMT_S16, 10, &buf) == FC_OK, "9ch create");
    if (buf != NULL) {
        CHECK(fc_flac_encode(buf, &out) == FC_ERR_INVALID_ARG,
              "channels 9 rejected (FLAC max 8)");
        CHECK(fc_flac_encode_file(buf, "/tmp/fc_test_flac_encode.flac") == FC_ERR_INVALID_ARG,
              "encode_file channels 9 rejected");
        fc_audio_destroy(buf);
        buf = NULL;
    }
    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S16, 0, &buf) == FC_OK, "0 frames create");
    if (buf != NULL) {
        CHECK(fc_flac_encode(buf, &out) == FC_ERR_INVALID_ARG, "0 frames rejected");
        fc_audio_destroy(buf);
        buf = NULL;
    }
    CHECK(fc_audio_create(700000, 1, FC_AUDIO_FMT_S16, 10, &buf) == FC_OK, "700k create");
    if (buf != NULL) {
        CHECK(fc_flac_encode(buf, &out) == FC_ERR_INVALID_ARG, "rate over 655350 rejected");
        fc_audio_destroy(buf);
        buf = NULL;
    }
    memset(&fake, 0, sizeof(fake));
    memset(dummy, 0, sizeof(dummy));
    fake.sample_rate = 44100;
    fake.channels = 1;
    fake.frames = 1;
    fake.format = FC_AUDIO_FMT_UNKNOWN;
    fake.data = dummy;
    fake.data_size = sizeof(dummy);
    CHECK(fc_flac_encode(&fake, &out) == FC_ERR_INVALID_ARG, "UNKNOWN format rejected");

    /* frames = 2^32 with data_size 0: on a 32-bit size_t build the
       (size_t)frames cast in the size check would truncate to 0 and
       match data_size 0, passing validation before the cast guard. The
       guard must reject it as INVALID_ARG on every width (on 64-bit the
       data_size mismatch rejects it too). */
    memset(&fake, 0, sizeof(fake));
    fake.sample_rate = 44100;
    fake.channels = 1;
    fake.frames = 4294967296ULL;
    fake.format = FC_AUDIO_FMT_S16;
    fake.data = dummy;
    fake.data_size = 0;
    CHECK(fc_flac_encode(&fake, &out) == FC_ERR_INVALID_ARG && out.len == 0,
          "frames 2^32 / data_size 0 rejected (size_t cast guard)");

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S16, 4, &buf) == FC_OK, "null path create");
    if (buf != NULL) {
        CHECK(fc_flac_encode_file(buf, NULL) == FC_ERR_INVALID_ARG, "encode_file NULL path");
        CHECK(fc_flac_encode(buf, NULL) == FC_ERR_INVALID_ARG, "encode NULL out");
        fc_audio_destroy(buf);
        buf = NULL;
    }
    fc_buffer_free(&out);
}

/* Strongly correlated stereo: shared sine + shared noise, only a small
   independent dither differs per channel, so a decorrelation mode (side
   near zero) must beat independent coding by a wide margin. */
static void test_s16_stereo_correlated(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    uint64_t frames = 8192;
    uint64_t i = 0;
    uint32_t seed = 99991u;
    int exact = 1;

    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, frames, &src) == FC_OK, "s16 corr create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        double base = 11000.0 * sin(2.0 * FC_TEST_PI * 440.0 * (double)i / 44100.0) +
                      4000.0 * sin(2.0 * FC_TEST_PI * 880.0 * (double)i / 44100.0);
        int32_t shared = 0;
        int32_t small_l = 0;
        int32_t small_r = 0;
        int32_t lv = 0;
        int32_t rv = 0;
        seed = seed * 1664525u + 1013904223u;
        shared = (int32_t)(seed % 1601u) - 800;
        seed = seed * 1664525u + 1013904223u;
        small_l = (int32_t)(seed % 41u) - 20;
        seed = seed * 1664525u + 1013904223u;
        small_r = (int32_t)(seed % 41u) - 20;
        lv = (int32_t)base + shared + small_l;
        rv = (int32_t)base + shared + small_r;
        store_u16le(src->data + (size_t)(i * 2u) * 2u, (uint16_t)lv);
        store_u16le(src->data + (size_t)(i * 2u + 1u) * 2u, (uint16_t)rv);
    }
    fc_buffer_init(&enc);
    CHECK(roundtrip(src, &dec, &enc) == FC_OK && dec != NULL, "s16 corr roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S16 && dec->channels == 2 && dec->frames == frames &&
                  dec->sample_rate == 44100,
              "s16 corr decoded info");
        for (i = 0; i < frames * 2u; i++) {
            if (load_s16(dec, i) != load_s16(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "s16 corr samples exact");
        /* Measured with the LPC/decorrelation encoder; +10% margin. The
           fixed-only independent encoder is far above this bound. */
        CHECK(enc.len <= 20100u, "s16 corr size bound (decorrelation+LPC)");
        CHECK(enc.len < src->data_size, "s16 corr compressed smaller than PCM");
        printf("info: s16 correlated stereo %llu frames: pcm %zu bytes, flac %zu bytes\n",
               (unsigned long long)frames, src->data_size, enc.len);
    }
    fc_buffer_free(&enc);
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

static void test_s24_stereo_correlated(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    uint64_t frames = 4096;
    uint64_t i = 0;
    uint32_t seed = 424243u;
    int exact = 1;

    CHECK(fc_audio_create(48000, 2, FC_AUDIO_FMT_S24, frames, &src) == FC_OK, "s24 corr create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        double base = 7000000.0 * sin(2.0 * FC_TEST_PI * 330.0 * (double)i / 48000.0) +
                      2000000.0 * sin(2.0 * FC_TEST_PI * 990.0 * (double)i / 48000.0);
        int32_t shared = 0;
        int32_t small_l = 0;
        int32_t small_r = 0;
        int32_t lv = 0;
        int32_t rv = 0;
        seed = seed * 1664525u + 1013904223u;
        shared = (int32_t)(seed % 200001u) - 100000;
        seed = seed * 1664525u + 1013904223u;
        small_l = (int32_t)(seed % 4001u) - 2000;
        seed = seed * 1664525u + 1013904223u;
        small_r = (int32_t)(seed % 4001u) - 2000;
        lv = (int32_t)base + shared + small_l;
        rv = (int32_t)base + shared + small_r;
        if (i == 100u) {
            lv = 8388607;
            rv = -8388608;
        } else if (i == 101u) {
            lv = -8388608;
            rv = 8388607;
        }
        store_u24le(src->data + (size_t)(i * 2u) * 3u, (uint32_t)lv);
        store_u24le(src->data + (size_t)(i * 2u + 1u) * 3u, (uint32_t)rv);
    }
    fc_buffer_init(&enc);
    CHECK(roundtrip(src, &dec, &enc) == FC_OK && dec != NULL, "s24 corr roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S24 && dec->channels == 2 && dec->frames == frames &&
                  dec->sample_rate == 48000,
              "s24 corr decoded info");
        for (i = 0; i < frames * 2u; i++) {
            if (load_s24(dec, i) != load_s24(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "s24 corr samples exact (incl. full-range side pairs)");
        CHECK(enc.len <= 18247u, "s24 corr size bound (decorrelation+LPC)");
        printf("info: s24 correlated stereo %llu frames: pcm %zu bytes, flac %zu bytes\n",
               (unsigned long long)frames, src->data_size, enc.len);
    }
    fc_buffer_free(&enc);
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

/* High-frequency mono sine: fixed predictors leave large residuals here,
   while the exact order-2 sine recurrence is an LPC fit, so the LPC
   candidates must win by a wide margin. */
static void test_s16_mono_lpc_sine(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    uint64_t frames = 8192;
    uint64_t i = 0;
    int exact = 1;

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S16, frames, &src) == FC_OK, "lpc sine create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < frames; i++) {
        int32_t v = (int32_t)(12000.0 * sin(2.0 * FC_TEST_PI * 6000.0 * (double)i / 44100.0));
        store_u16le(src->data + (size_t)i * 2u, (uint16_t)v);
    }
    fc_buffer_init(&enc);
    CHECK(roundtrip(src, &dec, &enc) == FC_OK && dec != NULL, "lpc sine roundtrip decode");
    if (dec != NULL) {
        CHECK(dec->format == FC_AUDIO_FMT_S16 && dec->channels == 1 && dec->frames == frames,
              "lpc sine decoded info");
        for (i = 0; i < frames; i++) {
            if (load_s16(dec, i) != load_s16(src, i)) {
                exact = 0;
                break;
            }
        }
        CHECK(exact, "lpc sine samples exact");
        CHECK(enc.len <= 3085u, "lpc sine size bound (LPC order 2 sine recurrence)");
        printf("info: s16 mono 6000 Hz sine %llu frames: pcm %zu bytes, flac %zu bytes\n",
               (unsigned long long)frames, src->data_size, enc.len);
    }
    fc_buffer_free(&enc);
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
}

int main(void)
{
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    test_s16_stereo();
    test_s24_mono();
    test_u8_and_md5_vector();
    test_f32();
    test_extremes_and_file();
    test_s32_extremes();
    test_many_frames_coded_number();
    test_s16_stereo_correlated();
    test_s24_stereo_correlated();
    test_s16_mono_lpc_sine();
    test_errors();
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
