#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "framecore/fc_audio.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"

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

static fc_audio_buffer_t g_sentinel;

static int near_f(float a, float b, float tol)
{
    float d = a - b;

    if (d < 0.0f) {
        d = -d;
    }
    return d <= tol;
}

static double clamp_d(double v, double lo, double hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

/* Expected float after set(v) then get, per the spec conversion formulas:
   clamp to [-1,1], round(v*scale) clamped to the integer range, then
   scale back (U8 biased by 128, F32 stored clamped as-is). */
static float expected_after_set(fc_audio_format_t fmt, float value)
{
    double d = clamp_d((double)value, -1.0, 1.0);
    double q = 0.0;

    switch (fmt) {
    case FC_AUDIO_FMT_U8:
        q = clamp_d(round(d * 128.0) + 128.0, 0.0, 255.0);
        return ((float)(uint32_t)q - 128.0f) / 128.0f;
    case FC_AUDIO_FMT_S16:
        q = clamp_d(round(d * 32768.0), -32768.0, 32767.0);
        return (float)(int32_t)q / 32768.0f;
    case FC_AUDIO_FMT_S24:
        q = clamp_d(round(d * 8388608.0), -8388608.0, 8388607.0);
        return (float)(int32_t)q / 8388608.0f;
    case FC_AUDIO_FMT_S32:
        q = clamp_d(round(d * 2147483648.0), -2147483648.0, 2147483647.0);
        return (float)(int32_t)q / 2147483648.0f;
    case FC_AUDIO_FMT_F32:
        return (float)d;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return 0.0f;
    }
}

static float tol_for(fc_audio_format_t fmt)
{
    switch (fmt) {
    case FC_AUDIO_FMT_U8:
        return 1.0f / 128.0f;
    case FC_AUDIO_FMT_S16:
        return 1.0f / 32768.0f;
    case FC_AUDIO_FMT_S24:
        return 1.0f / 8388608.0f;
    case FC_AUDIO_FMT_S32:
        return 1.0e-6f; /* float spacing near 1.0 dwarfs the 2^-31 LSB */
    case FC_AUDIO_FMT_F32:
        return 0.0f;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return 0.0f;
    }
}

static const char *fmt_name(fc_audio_format_t fmt)
{
    switch (fmt) {
    case FC_AUDIO_FMT_U8:
        return "U8";
    case FC_AUDIO_FMT_S16:
        return "S16";
    case FC_AUDIO_FMT_S24:
        return "S24";
    case FC_AUDIO_FMT_S32:
        return "S32";
    case FC_AUDIO_FMT_F32:
        return "F32";
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return "UNKNOWN";
    }
}

static void test_bytes_bits_metadata(void)
{
    fc_audio_metadata_t meta;
    char msg[96];

    CHECK(fc_audio_bytes_per_sample(FC_AUDIO_FMT_UNKNOWN) == 0, "bytes UNKNOWN=0");
    CHECK(fc_audio_bytes_per_sample(FC_AUDIO_FMT_U8) == 1, "bytes U8=1");
    CHECK(fc_audio_bytes_per_sample(FC_AUDIO_FMT_S16) == 2, "bytes S16=2");
    CHECK(fc_audio_bytes_per_sample(FC_AUDIO_FMT_S24) == 3, "bytes S24=3");
    CHECK(fc_audio_bytes_per_sample(FC_AUDIO_FMT_S32) == 4, "bytes S32=4");
    CHECK(fc_audio_bytes_per_sample(FC_AUDIO_FMT_F32) == 4, "bytes F32=4");
    CHECK(fc_audio_bytes_per_sample((fc_audio_format_t)999) == 0, "bytes invalid=0");

    CHECK(fc_audio_bits_per_sample(FC_AUDIO_FMT_UNKNOWN) == 0, "bits UNKNOWN=0");
    CHECK(fc_audio_bits_per_sample(FC_AUDIO_FMT_U8) == 8, "bits U8=8");
    CHECK(fc_audio_bits_per_sample(FC_AUDIO_FMT_S16) == 16, "bits S16=16");
    CHECK(fc_audio_bits_per_sample(FC_AUDIO_FMT_S24) == 24, "bits S24=24");
    CHECK(fc_audio_bits_per_sample(FC_AUDIO_FMT_S32) == 32, "bits S32=32");
    CHECK(fc_audio_bits_per_sample(FC_AUDIO_FMT_F32) == 32, "bits F32=32");
    CHECK(fc_audio_bits_per_sample((fc_audio_format_t)999) == 0, "bits invalid=0");

    memset(&meta, 0xFF, sizeof(meta));
    fc_audio_metadata_init(&meta);
    snprintf(msg, sizeof(msg), "metadata_init zeroes struct");
    CHECK(meta.title[0] == '\0' && meta.title[127] == '\0' && meta.artist[0] == '\0' &&
              meta.artist[127] == '\0' && meta.album[0] == '\0' && meta.album[127] == '\0' &&
              meta.comment[0] == '\0' && meta.comment[255] == '\0' && meta.year == 0,
          msg);
    fc_audio_metadata_init(NULL);
    CHECK(1, "metadata_init NULL safe");
}

static void test_create(void)
{
    static const fc_audio_format_t fmts[] = {FC_AUDIO_FMT_U8, FC_AUDIO_FMT_S16, FC_AUDIO_FMT_S24,
                                             FC_AUDIO_FMT_S32, FC_AUDIO_FMT_F32};
    size_t fi = 0;
    char msg[128];
    fc_audio_buffer_t *buf = NULL;
    fc_audio_buffer_t *out = NULL;
    size_t i = 0;
    int all_zero = 1;

    for (fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]); fi++) {
        fc_audio_format_t fmt = fmts[fi];

        /* Zero frames: allowed, data NULL, data_size 0. */
        buf = NULL;
        snprintf(msg, sizeof(msg), "create %s 0 frames ok, data NULL", fmt_name(fmt));
        CHECK(fc_audio_create(44100, 2, fmt, 0, &buf) == FC_OK && buf != NULL &&
                  buf->data == NULL && buf->data_size == 0 && buf->frames == 0 &&
                  buf->sample_rate == 44100 && buf->channels == 2 && buf->format == fmt,
              msg);
        fc_audio_destroy(buf);
        buf = NULL;

        /* Nonzero frames: zero-filled, data_size = frames*ch*bps. */
        snprintf(msg, sizeof(msg), "create %s 4x2 zero-filled, size", fmt_name(fmt));
        CHECK(fc_audio_create(48000, 2, fmt, 4, &buf) == FC_OK && buf != NULL &&
                  buf->data != NULL &&
                  buf->data_size == (size_t)4 * (size_t)2 * fc_audio_bytes_per_sample(fmt),
              msg);
        if (buf != NULL && buf->data != NULL) {
            all_zero = 1;
            for (i = 0; i < buf->data_size; i++) {
                if (buf->data[i] != 0) {
                    all_zero = 0;
                }
            }
            snprintf(msg, sizeof(msg), "create %s data zero-filled", fmt_name(fmt));
            CHECK(all_zero, msg);
        }
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Boundary accepts. */
    CHECK(fc_audio_create(1, 1, FC_AUDIO_FMT_S16, 0, &buf) == FC_OK && buf != NULL,
          "create rate=1 ch=1 ok");
    fc_audio_destroy(buf);
    buf = NULL;
    CHECK(fc_audio_create(FC_AUDIO_MAX_SAMPLE_RATE, FC_AUDIO_MAX_CHANNELS, FC_AUDIO_FMT_F32, 0,
                          &buf) == FC_OK &&
              buf != NULL,
          "create rate=max ch=max 0 frames ok");
    fc_audio_destroy(buf);
    buf = NULL;

    /* Rejects: error status and *out forced to NULL. */
    out = &g_sentinel;
    CHECK(fc_audio_create(0, 2, FC_AUDIO_FMT_S16, 1, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "create rate 0 rejected");
    out = &g_sentinel;
    CHECK(fc_audio_create(FC_AUDIO_MAX_SAMPLE_RATE + 1u, 2, FC_AUDIO_FMT_S16, 1, &out) ==
                  FC_ERR_INVALID_ARG &&
              out == NULL,
          "create rate over max rejected");
    out = &g_sentinel;
    CHECK(fc_audio_create(44100, 0, FC_AUDIO_FMT_S16, 1, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "create channels 0 rejected");
    out = &g_sentinel;
    CHECK(fc_audio_create(44100, FC_AUDIO_MAX_CHANNELS + 1u, FC_AUDIO_FMT_S16, 1, &out) ==
                  FC_ERR_INVALID_ARG &&
              out == NULL,
          "create channels 65 rejected");
    out = &g_sentinel;
    CHECK(fc_audio_create(44100, 64, FC_AUDIO_FMT_F32, FC_AUDIO_MAX_FRAMES + 1ull, &out) ==
                  FC_ERR_INVALID_ARG &&
              out == NULL,
          "create frames over cap rejected");
    out = &g_sentinel;
    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_UNKNOWN, 1, &out) == FC_ERR_INVALID_ARG &&
              out == NULL,
          "create UNKNOWN format rejected");
    out = &g_sentinel;
    CHECK(fc_audio_create(44100, 2, (fc_audio_format_t)999, 1, &out) == FC_ERR_INVALID_ARG &&
              out == NULL,
          "create invalid format rejected");
    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, 1, NULL) == FC_ERR_INVALID_ARG,
          "create NULL out rejected");

    fc_audio_destroy(NULL);
    CHECK(1, "destroy NULL safe");
}

static void test_roundtrip(void)
{
    static const fc_audio_format_t fmts[] = {FC_AUDIO_FMT_U8, FC_AUDIO_FMT_S16, FC_AUDIO_FMT_S24,
                                             FC_AUDIO_FMT_S32, FC_AUDIO_FMT_F32};
    static const float values[] = {-1.0f, -1.5f, -0.5f, -0.25f, -0.1f, 0.0f,
                                   0.1f,  0.25f, 0.5f,  1.0f,   1.5f};
    size_t nvals = sizeof(values) / sizeof(values[0]);
    size_t fi = 0;
    size_t i = 0;
    char msg[128];
    fc_audio_buffer_t *buf = NULL;
    float got = 0.0f;
    int ok = 1;

    for (fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]); fi++) {
        fc_audio_format_t fmt = fmts[fi];
        float tol = tol_for(fmt);

        /* F32 stores raw, so a small epsilon guards only float identity. */
        if (fmt == FC_AUDIO_FMT_F32) {
            tol = 1.0e-7f;
        }
        ok = 1;
        buf = NULL;
        if (fc_audio_create(44100, 1, fmt, (uint64_t)nvals, &buf) != FC_OK || buf == NULL) {
            snprintf(msg, sizeof(msg), "roundtrip %s buffer create", fmt_name(fmt));
            CHECK(0, msg);
            continue;
        }
        for (i = 0; i < nvals; i++) {
            if (fc_audio_set_sample_f32(buf, (uint64_t)i, 0, values[i]) != FC_OK) {
                ok = 0;
            }
        }
        for (i = 0; i < nvals; i++) {
            float want = expected_after_set(fmt, values[i]);

            got = 0.0f;
            if (fc_audio_get_sample_f32(buf, (uint64_t)i, 0, &got) != FC_OK ||
                !near_f(got, want, tol)) {
                ok = 0;
            }
        }
        snprintf(msg, sizeof(msg), "roundtrip %s within 1 LSB of spec formulas", fmt_name(fmt));
        CHECK(ok, msg);
        fc_audio_destroy(buf);
        buf = NULL;
    }
}

static void test_raw_bytes(void)
{
    fc_audio_buffer_t *buf = NULL;
    float got = 0.0f;

    /* U8 bias: 0.0 -> 128, -1.0 -> 0, 1.0 -> 255. */
    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_U8, 3, &buf) == FC_OK && buf != NULL,
          "U8 raw buffer create");
    if (buf != NULL) {
        CHECK(fc_audio_set_sample_f32(buf, 0, 0, 0.0f) == FC_OK && buf->data[0] == 128,
              "U8 set 0.0 stores 128");
        CHECK(fc_audio_set_sample_f32(buf, 1, 0, -1.0f) == FC_OK && buf->data[1] == 0,
              "U8 set -1.0 stores 0");
        CHECK(fc_audio_set_sample_f32(buf, 2, 0, 1.0f) == FC_OK && buf->data[2] == 255,
              "U8 set 1.0 stores 255 (clamped)");
        CHECK(fc_audio_get_sample_f32(buf, 0, 0, &got) == FC_OK && got == 0.0f,
              "U8 get 128 is 0.0");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* S24 packed LE: -1.0 -> -8388608 = 0x800000 -> bytes 00 00 80. */
    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S24, 3, &buf) == FC_OK && buf != NULL,
          "S24 raw buffer create");
    if (buf != NULL) {
        CHECK(fc_audio_set_sample_f32(buf, 0, 0, -1.0f) == FC_OK && buf->data[0] == 0x00 &&
                  buf->data[1] == 0x00 && buf->data[2] == 0x80,
              "S24 set -1.0 packs 00 00 80");
        CHECK(fc_audio_set_sample_f32(buf, 1, 0, 1.0f) == FC_OK && buf->data[3] == 0xFF &&
                  buf->data[4] == 0xFF && buf->data[5] == 0x7F,
              "S24 set 1.0 packs FF FF 7F");
        CHECK(fc_audio_set_sample_f32(buf, 2, 0, 0.5f) == FC_OK && buf->data[6] == 0x00 &&
                  buf->data[7] == 0x00 && buf->data[8] == 0x40,
              "S24 set 0.5 packs 00 00 40");
        CHECK(fc_audio_get_sample_f32(buf, 0, 0, &got) == FC_OK && got == -1.0f,
              "S24 get 00 00 80 is -1.0");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* S16 LE: -1.0 -> -32768 = 0x8000 -> bytes 00 80. */
    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S16, 1, &buf) == FC_OK && buf != NULL,
          "S16 raw buffer create");
    if (buf != NULL) {
        CHECK(fc_audio_set_sample_f32(buf, 0, 0, -1.0f) == FC_OK && buf->data[0] == 0x00 &&
                  buf->data[1] == 0x80,
              "S16 set -1.0 packs 00 80 LE");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* S32 LE: -1.0 -> INT32_MIN -> bytes 00 00 00 80. */
    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S32, 1, &buf) == FC_OK && buf != NULL,
          "S32 raw buffer create");
    if (buf != NULL) {
        CHECK(fc_audio_set_sample_f32(buf, 0, 0, -1.0f) == FC_OK && buf->data[0] == 0x00 &&
                  buf->data[1] == 0x00 && buf->data[2] == 0x00 && buf->data[3] == 0x80,
              "S32 set -1.0 packs 00 00 00 80 LE");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Multi-channel indexing: distinct values per channel stay put. */
    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, 2, &buf) == FC_OK && buf != NULL,
          "stereo buffer create");
    if (buf != NULL) {
        CHECK(fc_audio_set_sample_f32(buf, 0, 0, -0.5f) == FC_OK &&
                  fc_audio_set_sample_f32(buf, 0, 1, 0.5f) == FC_OK &&
                  fc_audio_set_sample_f32(buf, 1, 0, 0.25f) == FC_OK &&
                  fc_audio_set_sample_f32(buf, 1, 1, -0.25f) == FC_OK,
              "stereo sets ok");
        CHECK(fc_audio_get_sample_f32(buf, 0, 0, &got) == FC_OK && got == -0.5f,
              "stereo f0c0 = -0.5");
        CHECK(fc_audio_get_sample_f32(buf, 0, 1, &got) == FC_OK && got == 0.5f,
              "stereo f0c1 = 0.5");
        CHECK(fc_audio_get_sample_f32(buf, 1, 0, &got) == FC_OK && got == 0.25f,
              "stereo f1c0 = 0.25");
        CHECK(fc_audio_get_sample_f32(buf, 1, 1, &got) == FC_OK && got == -0.25f,
              "stereo f1c1 = -0.25");
        fc_audio_destroy(buf);
        buf = NULL;
    }
}

static void test_bounds_null_nan(void)
{
    fc_audio_buffer_t *buf = NULL;
    fc_audio_buffer_t *empty = NULL;
    fc_audio_buffer_t *out = NULL;
    fc_audio_info_t info;
    float got = 0.0f;

    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, 2, &buf) == FC_OK && buf != NULL,
          "bounds buffer create");
    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, 0, &empty) == FC_OK && empty != NULL,
          "empty buffer create");
    if (buf == NULL || empty == NULL) {
        fc_audio_destroy(buf);
        fc_audio_destroy(empty);
        return;
    }

    CHECK(fc_audio_get_sample_f32(buf, 2, 0, &got) == FC_ERR_BOUNDS, "get frame==frames BOUNDS");
    CHECK(fc_audio_get_sample_f32(buf, UINT64_MAX, 0, &got) == FC_ERR_BOUNDS,
          "get frame huge BOUNDS");
    CHECK(fc_audio_get_sample_f32(buf, 0, 2, &got) == FC_ERR_BOUNDS,
          "get channel==channels BOUNDS");
    CHECK(fc_audio_get_sample_f32(empty, 0, 0, &got) == FC_ERR_BOUNDS,
          "get on 0-frame buffer BOUNDS");
    CHECK(fc_audio_get_sample_f32(NULL, 0, 0, &got) == FC_ERR_INVALID_ARG, "get NULL buf");
    CHECK(fc_audio_get_sample_f32(buf, 0, 0, NULL) == FC_ERR_INVALID_ARG, "get NULL out");

    CHECK(fc_audio_set_sample_f32(buf, 2, 0, 0.0f) == FC_ERR_BOUNDS, "set frame==frames BOUNDS");
    CHECK(fc_audio_set_sample_f32(buf, 0, 2, 0.0f) == FC_ERR_BOUNDS,
          "set channel==channels BOUNDS");
    CHECK(fc_audio_set_sample_f32(empty, 0, 0, 0.0f) == FC_ERR_BOUNDS,
          "set on 0-frame buffer BOUNDS");
    CHECK(fc_audio_set_sample_f32(NULL, 0, 0, 0.0f) == FC_ERR_INVALID_ARG, "set NULL buf");

    /* NaN rejected and leaves the previous sample untouched. */
    CHECK(fc_audio_set_sample_f32(buf, 0, 0, 0.25f) == FC_OK, "set 0.25 before NaN");
    CHECK(fc_audio_set_sample_f32(buf, 0, 0, NAN) == FC_ERR_INVALID_ARG, "set NaN INVALID_ARG");
    CHECK(fc_audio_get_sample_f32(buf, 0, 0, &got) == FC_OK && got == 0.25f,
          "NaN set leaves sample unchanged");

    CHECK(fc_audio_get_info(NULL, &info) == FC_ERR_INVALID_ARG, "get_info NULL buf");
    CHECK(fc_audio_get_info(buf, NULL) == FC_ERR_INVALID_ARG, "get_info NULL out");

    out = &g_sentinel;
    CHECK(fc_audio_clone(NULL, &out) == FC_ERR_INVALID_ARG && out == NULL, "clone NULL src");
    CHECK(fc_audio_clone(buf, NULL) == FC_ERR_INVALID_ARG, "clone NULL out");

    out = &g_sentinel;
    CHECK(fc_audio_convert(NULL, FC_AUDIO_FMT_F32, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "convert NULL src");
    CHECK(fc_audio_convert(buf, FC_AUDIO_FMT_F32, NULL) == FC_ERR_INVALID_ARG, "convert NULL out");
    out = &g_sentinel;
    CHECK(fc_audio_convert(buf, FC_AUDIO_FMT_UNKNOWN, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "convert UNKNOWN dest");
    out = &g_sentinel;
    CHECK(fc_audio_convert(buf, (fc_audio_format_t)999, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "convert invalid dest");

    fc_audio_destroy(buf);
    fc_audio_destroy(empty);
}

static void test_clone(void)
{
    fc_audio_buffer_t *buf = NULL;
    fc_audio_buffer_t *clone = NULL;
    fc_audio_buffer_t *empty = NULL;
    fc_audio_buffer_t *empty_clone = NULL;
    float got = 0.0f;
    int same = 0;

    CHECK(fc_audio_create(48000, 2, FC_AUDIO_FMT_S16, 4, &buf) == FC_OK && buf != NULL,
          "clone source create");
    if (buf == NULL) {
        return;
    }
    (void)fc_audio_set_sample_f32(buf, 0, 0, -0.5f);
    (void)fc_audio_set_sample_f32(buf, 1, 1, 0.5f);
    (void)fc_audio_set_sample_f32(buf, 3, 0, 0.25f);

    CHECK(fc_audio_clone(buf, &clone) == FC_OK && clone != NULL, "clone ok");
    if (clone != NULL) {
        same = clone->data != NULL && clone->data != buf->data &&
               clone->sample_rate == buf->sample_rate && clone->channels == buf->channels &&
               clone->frames == buf->frames && clone->format == buf->format &&
               clone->data_size == buf->data_size &&
               memcmp(clone->data, buf->data, buf->data_size) == 0;
        CHECK(same, "clone deep copy equal, distinct storage");
        CHECK(fc_audio_set_sample_f32(clone, 0, 0, 1.0f) == FC_OK &&
                  fc_audio_get_sample_f32(buf, 0, 0, &got) == FC_OK && got == -0.5f,
              "clone edit does not touch source");
        CHECK(fc_audio_set_sample_f32(buf, 1, 1, -1.0f) == FC_OK &&
                  fc_audio_get_sample_f32(clone, 1, 1, &got) == FC_OK && got == 0.5f,
              "source edit does not touch clone");
        fc_audio_destroy(clone);
        clone = NULL;
    }
    fc_audio_destroy(buf);
    buf = NULL;

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_F32, 0, &empty) == FC_OK && empty != NULL,
          "empty clone source");
    CHECK(fc_audio_clone(empty, &empty_clone) == FC_OK && empty_clone != NULL &&
              empty_clone->data == NULL && empty_clone->data_size == 0,
          "0-frame clone has NULL data");
    fc_audio_destroy(empty_clone);
    fc_audio_destroy(empty);
}

static void test_convert(void)
{
    static const int32_t s16vals[] = {-32768, -16384, 0, 16384, 32767};
    static const uint8_t u8want[] = {0, 64, 128, 192, 255};
    size_t n = sizeof(s16vals) / sizeof(s16vals[0]);
    size_t i = 0;
    char msg[128];
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *f32 = NULL;
    fc_audio_buffer_t *back = NULL;
    fc_audio_buffer_t *u8 = NULL;
    fc_audio_buffer_t *same = NULL;
    fc_audio_buffer_t *empty = NULL;
    fc_audio_buffer_t *empty_conv = NULL;
    fc_audio_buffer_t *nanbuf = NULL;
    fc_audio_buffer_t *out = NULL;
    float got = 0.0f;
    int ok = 1;

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_S16, (uint64_t)n, &src) == FC_OK && src != NULL,
          "convert source create");
    if (src == NULL) {
        return;
    }
    for (i = 0; i < n; i++) {
        float v = (float)s16vals[i] / 32768.0f;

        if (fc_audio_set_sample_f32(src, (uint64_t)i, 0, v) != FC_OK) {
            ok = 0;
        }
    }
    CHECK(ok, "convert source sets ok");

    /* S16 -> F32: values exact as binary fractions. */
    CHECK(fc_audio_convert(src, FC_AUDIO_FMT_F32, &f32) == FC_OK && f32 != NULL &&
              f32->format == FC_AUDIO_FMT_F32 && f32->sample_rate == src->sample_rate &&
              f32->channels == src->channels && f32->frames == src->frames,
          "convert S16->F32 header");
    if (f32 != NULL) {
        ok = 1;
        for (i = 0; i < n; i++) {
            float want = (float)s16vals[i] / 32768.0f;

            got = 0.0f;
            if (fc_audio_get_sample_f32(f32, (uint64_t)i, 0, &got) != FC_OK || got != want) {
                ok = 0;
            }
        }
        CHECK(ok, "convert S16->F32 exact values");
    }

    /* F32 -> S16: identity round trip. */
    if (f32 != NULL) {
        CHECK(fc_audio_convert(f32, FC_AUDIO_FMT_S16, &back) == FC_OK && back != NULL,
              "convert F32->S16 ok");
    }
    if (back != NULL) {
        ok = 1;
        for (i = 0; i < n; i++) {
            float want = (float)s16vals[i] / 32768.0f;

            got = 0.0f;
            if (fc_audio_get_sample_f32(back, (uint64_t)i, 0, &got) != FC_OK || got != want) {
                ok = 0;
            }
        }
        CHECK(ok, "convert S16->F32->S16 identity");
        fc_audio_destroy(back);
        back = NULL;
    }
    fc_audio_destroy(f32);
    f32 = NULL;

    /* S16 -> U8 known values: -1->0, -0.5->64, 0->128, 0.5->192, max->255. */
    CHECK(fc_audio_convert(src, FC_AUDIO_FMT_U8, &u8) == FC_OK && u8 != NULL &&
              u8->format == FC_AUDIO_FMT_U8,
          "convert S16->U8 ok");
    if (u8 != NULL) {
        ok = 1;
        for (i = 0; i < n; i++) {
            if (u8->data[i] != u8want[i]) {
                ok = 0;
            }
        }
        snprintf(msg, sizeof(msg), "convert S16->U8 raw bytes {0,64,128,192,255}");
        CHECK(ok, msg);
        fc_audio_destroy(u8);
        u8 = NULL;
    }

    /* Same-format convert is a clone: equal bytes, distinct storage. */
    CHECK(fc_audio_convert(src, FC_AUDIO_FMT_S16, &same) == FC_OK && same != NULL,
          "convert same format ok");
    if (same != NULL) {
        CHECK(same->data != src->data && memcmp(same->data, src->data, src->data_size) == 0,
              "convert same format copies bytes");
        fc_audio_destroy(same);
        same = NULL;
    }
    fc_audio_destroy(src);
    src = NULL;

    /* 0-frame convert. */
    CHECK(fc_audio_create(22050, 1, FC_AUDIO_FMT_S16, 0, &empty) == FC_OK && empty != NULL,
          "convert empty source");
    CHECK(fc_audio_convert(empty, FC_AUDIO_FMT_F32, &empty_conv) == FC_OK && empty_conv != NULL &&
              empty_conv->format == FC_AUDIO_FMT_F32 && empty_conv->data == NULL,
          "convert 0-frame ok");
    fc_audio_destroy(empty_conv);
    fc_audio_destroy(empty);

    /* F32 NaN source -> S16: per-sample get->set rejects NaN, no leak/out. */
    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_F32, 1, &nanbuf) == FC_OK && nanbuf != NULL,
          "NaN convert source create");
    if (nanbuf != NULL) {
        (void)fc_audio_set_sample_f32(nanbuf, 0, 0, 0.5f);
        /* Write NaN bits directly: set_sample_f32 refuses NaN by design. */
        nanbuf->data[0] = 0x00;
        nanbuf->data[1] = 0x00;
        nanbuf->data[2] = 0xC0;
        nanbuf->data[3] = 0x7F;
        out = &g_sentinel;
        CHECK(fc_audio_convert(nanbuf, FC_AUDIO_FMT_S16, &out) == FC_ERR_INVALID_ARG && out == NULL,
              "convert F32 NaN -> S16 rejected");
        fc_audio_destroy(nanbuf);
        nanbuf = NULL;
    }
}

static void test_get_info(void)
{
    fc_audio_buffer_t *buf = NULL;
    fc_audio_info_t info;

    CHECK(fc_audio_create(44100, 2, FC_AUDIO_FMT_S16, 44100, &buf) == FC_OK && buf != NULL,
          "get_info buffer create");
    if (buf != NULL) {
        memset(&info, 0xFF, sizeof(info));
        CHECK(fc_audio_get_info(buf, &info) == FC_OK && info.sample_rate == 44100 &&
                  info.channels == 2 && info.frames == 44100 && info.format == FC_AUDIO_FMT_S16 &&
                  info.bits_per_sample == 16,
              "get_info fields");
        CHECK(fabs(info.duration_seconds - 1.0) < 1.0e-12, "get_info duration 44100f@44100 = 1.0");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    CHECK(fc_audio_create(48000, 1, FC_AUDIO_FMT_U8, 44100, &buf) == FC_OK && buf != NULL,
          "get_info fractional buffer");
    if (buf != NULL) {
        CHECK(fc_audio_get_info(buf, &info) == FC_OK && info.bits_per_sample == 8 &&
                  fabs(info.duration_seconds - 0.91875) < 1.0e-12,
              "get_info duration 44100f@48000 = 0.91875");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    CHECK(fc_audio_create(44100, 1, FC_AUDIO_FMT_F32, 0, &buf) == FC_OK && buf != NULL,
          "get_info empty buffer");
    if (buf != NULL) {
        CHECK(fc_audio_get_info(buf, &info) == FC_OK && info.frames == 0 &&
                  info.duration_seconds == 0.0,
              "get_info 0 frames duration 0");
        fc_audio_destroy(buf);
        buf = NULL;
    }
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t final_stats;

    fc_mem_get_stats(&base);

    test_bytes_bits_metadata();
    test_create();
    test_roundtrip();
    test_raw_bytes();
    test_bounds_null_nan();
    test_clone();
    test_convert();
    test_get_info();

    fc_mem_get_stats(&final_stats);
    CHECK(final_stats.live_allocations == base.live_allocations &&
              final_stats.live_bytes == base.live_bytes,
          "FINAL leak check: live counters at baseline");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
