#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_audio_ops.h"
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

#define FC_TEST_PI 3.14159265358979323846

static float sample_at(const fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel)
{
    float value = 0.0f;
    if (fc_audio_get_sample_f32(buf, frame, channel, &value) != FC_OK) {
        return NAN;
    }
    return value;
}

static void set_frame(fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel, float value)
{
    CHECK(fc_audio_set_sample_f32(buf, frame, channel, value) == FC_OK, "set_sample_f32 ok");
}

static uint64_t expected_out_frames(uint64_t frames, uint32_t src_rate, uint32_t target_rate)
{
    uint64_t out =
        (frames * (uint64_t)target_rate + (uint64_t)(src_rate / 2u)) / (uint64_t)src_rate;
    return out == 0 ? 1 : out;
}

static double buffer_rms(const fc_audio_buffer_t *buf, uint32_t channel)
{
    double sum = 0.0;
    for (uint64_t i = 0; i < buf->frames; i++) {
        double v = (double)sample_at(buf, i, channel);
        sum += v * v;
    }
    return buf->frames > 0 ? sqrt(sum / (double)buf->frames) : 0.0;
}

static double buffer_rms_error_vs_sine(const fc_audio_buffer_t *buf, double freq_hz, double amp,
                                       uint32_t rate)
{
    double sum = 0.0;
    for (uint64_t i = 0; i < buf->frames; i++) {
        double ideal = amp * sin(2.0 * FC_TEST_PI * freq_hz * (double)i / (double)rate);
        double diff = (double)sample_at(buf, i, 0) - ideal;
        sum += diff * diff;
    }
    return buf->frames > 0 ? sqrt(sum / (double)buf->frames) : 0.0;
}

static uint64_t zero_crossings(const fc_audio_buffer_t *buf, uint32_t channel)
{
    uint64_t crossings = 0;
    int last_sign = 0;
    for (uint64_t i = 0; i < buf->frames; i++) {
        float v = sample_at(buf, i, channel);
        int sign = 0;
        if (v > 0.0f) {
            sign = 1;
        } else if (v < 0.0f) {
            sign = -1;
        }
        if (sign != 0) {
            if (last_sign != 0 && sign != last_sign) {
                crossings++;
            }
            last_sign = sign;
        }
    }
    return crossings;
}

static void make_sine(fc_audio_buffer_t **out, uint32_t rate, uint64_t frames, double freq_hz,
                      double amp)
{
    fc_audio_buffer_t *buf = NULL;
    CHECK(fc_audio_create(rate, 1u, FC_AUDIO_FMT_F32, frames, &buf) == FC_OK && buf != NULL,
          "make_sine create");
    if (buf == NULL) {
        *out = NULL;
        return;
    }
    for (uint64_t i = 0; i < frames; i++) {
        double v = amp * sin(2.0 * FC_TEST_PI * freq_hz * (double)i / (double)rate);
        if (fc_audio_set_sample_f32(buf, i, 0u, (float)v) != FC_OK) {
            CHECK(0, "make_sine set sample");
            break;
        }
    }
    *out = buf;
}

static void test_errors(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    fc_audio_buffer_t empty;
    fc_audio_buffer_t *one = NULL;

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_F32, 4u, &src) == FC_OK && src != NULL,
          "errors: create src");

    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(NULL, 8000u, FC_RESAMPLE_LINEAR, &out) == FC_ERR_INVALID_ARG &&
              out == NULL,
          "errors: NULL src -> INVALID_ARG, out cleared");

    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(src, 8000u, FC_RESAMPLE_LINEAR, NULL) == FC_ERR_INVALID_ARG,
          "errors: NULL out -> INVALID_ARG");

    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(src, 0u, FC_RESAMPLE_LINEAR, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "errors: target rate 0 -> INVALID_ARG");

    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(src, FC_AUDIO_MAX_SAMPLE_RATE + 1u, FC_RESAMPLE_SINC, &out) ==
                  FC_ERR_INVALID_ARG &&
              out == NULL,
          "errors: target rate > max -> INVALID_ARG");

    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(src, 8000u, (fc_resample_method_t)99, &out) == FC_ERR_INVALID_ARG &&
              out == NULL,
          "errors: bad method 99 -> INVALID_ARG");

    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(src, 8000u, (fc_resample_method_t)-1, &out) == FC_ERR_INVALID_ARG &&
              out == NULL,
          "errors: bad method -1 -> INVALID_ARG");

    memset(&empty, 0, sizeof(empty));
    empty.sample_rate = 44100u;
    empty.channels = 1u;
    empty.frames = 0u;
    empty.format = FC_AUDIO_FMT_F32;
    empty.data = NULL;
    empty.data_size = 0u;
    out = (fc_audio_buffer_t *)(uintptr_t)1;
    CHECK(fc_audio_resample(&empty, 8000u, FC_RESAMPLE_LINEAR, &out) == FC_ERR_INVALID_ARG &&
              out == NULL,
          "errors: empty src -> INVALID_ARG");

    /* Boundary: max target rate is valid; at-least-1 frame rule. */
    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_F32, 1u, &one) == FC_OK && one != NULL,
          "errors: create 1-frame src");
    if (one != NULL) {
        set_frame(one, 0u, 0u, 0.5f);
        out = NULL;
        CHECK(fc_audio_resample(one, FC_AUDIO_MAX_SAMPLE_RATE, FC_RESAMPLE_LINEAR, &out) == FC_OK &&
                  out != NULL,
              "errors: target rate == max accepted");
        if (out != NULL) {
            CHECK(out->frames == expected_out_frames(1u, 44100u, FC_AUDIO_MAX_SAMPLE_RATE),
                  "errors: max-rate out frames match formula");
            fc_audio_destroy(out);
            out = NULL;
        }
        CHECK(fc_audio_resample(one, 1u, FC_RESAMPLE_LINEAR, &out) == FC_OK && out != NULL,
              "errors: target rate 1 accepted");
        if (out != NULL) {
            CHECK(out->frames == 1u, "errors: tiny ratio rounds up to at least 1 frame");
            CHECK(fabsf(sample_at(out, 0u, 0u) - 0.5f) < 1e-6f,
                  "errors: single frame value edge-held");
            fc_audio_destroy(out);
            out = NULL;
        }
        fc_audio_destroy(one);
    }
    fc_audio_destroy(src);
}

static void test_identity(void)
{
    static const int16_t pattern[8] = {0, 1000, -1000, 32767, -32768, 12345, -22222, 1};
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    int methods[2] = {FC_RESAMPLE_LINEAR, FC_RESAMPLE_SINC};
    const char *names[2] = {"identity LINEAR", "identity SINC"};

    CHECK(fc_audio_create(8000u, 1u, FC_AUDIO_FMT_S16, 8u, &src) == FC_OK && src != NULL,
          "identity: create S16 src");
    if (src == NULL) {
        return;
    }
    for (uint64_t i = 0; i < 8u; i++) {
        /* pattern / 2^15 is exact in float, so set stores it exactly. */
        CHECK(fc_audio_set_sample_f32(src, i, 0u, (float)pattern[i] / 32768.0f) == FC_OK,
              "identity: set S16 pattern");
    }
    for (int m = 0; m < 2; m++) {
        out = NULL;
        CHECK(fc_audio_resample(src, 8000u, (fc_resample_method_t)methods[m], &out) == FC_OK &&
                  out != NULL,
              names[m]);
        if (out == NULL) {
            continue;
        }
        CHECK(out != src && out->data != src->data, "identity: distinct clone storage");
        CHECK(out->sample_rate == 8000u && out->channels == 1u && out->frames == 8u &&
                  out->format == FC_AUDIO_FMT_S16,
              "identity: rate/channels/frames/format preserved");
        CHECK(out->data_size == src->data_size && memcmp(out->data, src->data, src->data_size) == 0,
              "identity: bitwise equal raw data (memcmp)");
        fc_audio_destroy(out);
        out = NULL;
    }
    fc_audio_destroy(src);
}

static void test_linear_known_values(void)
{
    static const float in4[4] = {0.0f, 0.5f, -0.5f, 1.0f};
    static const float expect_up[8] = {0.0f, 0.25f, 0.5f, 0.0f, -0.5f, 0.25f, 1.0f, 1.0f};
    static const float expect_down[4] = {0.0f, 0.25f, 0.5f, 0.75f};
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    int ok = 1;

    CHECK(fc_audio_create(4u, 1u, FC_AUDIO_FMT_F32, 4u, &src) == FC_OK && src != NULL,
          "linear: create 4->8 src (rates 4/8)");
    if (src != NULL) {
        for (uint64_t i = 0; i < 4u; i++) {
            set_frame(src, i, 0u, in4[i]);
        }
        CHECK(fc_audio_resample(src, 8u, FC_RESAMPLE_LINEAR, &out) == FC_OK && out != NULL,
              "linear: 4 -> 8 upsamples");
        if (out != NULL) {
            CHECK(out->frames == 8u, "linear: 4->8 out frames == 8");
            for (uint64_t i = 0; i < 8u; i++) {
                if (fabsf(sample_at(out, i, 0u) - expect_up[i]) > 1e-6f) {
                    ok = 0;
                }
            }
            CHECK(ok, "linear: 4->8 exact midpoints [0,.25,.5,0,-.5,.25,1,1 edge hold]");
            fc_audio_destroy(out);
            out = NULL;
        }
        fc_audio_destroy(src);
        src = NULL;
    }

    CHECK(fc_audio_create(8u, 1u, FC_AUDIO_FMT_F32, 8u, &src) == FC_OK && src != NULL,
          "linear: create 8->4 src");
    if (src != NULL) {
        for (uint64_t i = 0; i < 8u; i++) {
            set_frame(src, i, 0u, (float)i * 0.125f);
        }
        CHECK(fc_audio_resample(src, 4u, FC_RESAMPLE_LINEAR, &out) == FC_OK && out != NULL,
              "linear: 8 -> 4 downsamples");
        if (out != NULL) {
            ok = out->frames == 4u;
            for (uint64_t i = 0; ok && i < 4u; i++) {
                if (fabsf(sample_at(out, i, 0u) - expect_down[i]) > 1e-6f) {
                    ok = 0;
                }
            }
            CHECK(ok, "linear: 8->4 picks even indices [0,.25,.5,.75]");
            fc_audio_destroy(out);
            out = NULL;
        }
        fc_audio_destroy(src);
    }
}

static void test_sine_preservation(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *lin = NULL;
    fc_audio_buffer_t *sinc = NULL;
    double rms_orig = 0.0;
    double rms_lin = 0.0;
    double rms_sinc = 0.0;
    double err_lin = 0.0;
    double err_sinc = 0.0;
    uint64_t zc_orig = 0;
    uint64_t zc_lin = 0;
    uint64_t zc_sinc = 0;

    make_sine(&src, 44100u, 44100u, 440.0, 0.5);
    CHECK(src != NULL, "sine: created 440 Hz @44100 1s");
    if (src == NULL) {
        return;
    }
    CHECK(fc_audio_resample(src, 22050u, FC_RESAMPLE_LINEAR, &lin) == FC_OK && lin != NULL,
          "sine: linear 44100->22050");
    CHECK(fc_audio_resample(src, 22050u, FC_RESAMPLE_SINC, &sinc) == FC_OK && sinc != NULL,
          "sine: sinc 44100->22050");
    if (lin == NULL || sinc == NULL) {
        fc_audio_destroy(lin);
        fc_audio_destroy(sinc);
        fc_audio_destroy(src);
        return;
    }
    CHECK(lin->frames == expected_out_frames(44100u, 44100u, 22050u) && lin->frames == 22050u,
          "sine: linear out frames == 22050");
    CHECK(sinc->frames == 22050u, "sine: sinc out frames == 22050");

    rms_orig = buffer_rms(src, 0u);
    rms_lin = buffer_rms(lin, 0u);
    rms_sinc = buffer_rms(sinc, 0u);
    err_lin = buffer_rms_error_vs_sine(lin, 440.0, 0.5, 22050u);
    err_sinc = buffer_rms_error_vs_sine(sinc, 440.0, 0.5, 22050u);
    zc_orig = zero_crossings(src, 0u);
    zc_lin = zero_crossings(lin, 0u);
    zc_sinc = zero_crossings(sinc, 0u);

    printf("INFO: sine 440Hz@44100->22050 rms_orig=%.8f rms_linear=%.8f rms_sinc=%.8f\n", rms_orig,
           rms_lin, rms_sinc);
    printf("INFO: sine downsample rms_err_linear=%.3e rms_err_sinc=%.3e zc_orig=%llu "
           "zc_linear=%llu zc_sinc=%llu (expect ~880)\n",
           err_lin, err_sinc, (unsigned long long)zc_orig, (unsigned long long)zc_lin,
           (unsigned long long)zc_sinc);

    CHECK(rms_orig > 0.0 && fabs(rms_lin - rms_orig) / rms_orig < 0.02,
          "sine: linear RMS within 2% of original");
    CHECK(rms_orig > 0.0 && fabs(rms_sinc - rms_orig) / rms_orig < 0.02,
          "sine: sinc RMS within 2% of original");
    CHECK(zc_lin >= 876u && zc_lin <= 884u, "sine: linear zero crossings 880 +/-4");
    CHECK(zc_sinc >= 876u && zc_sinc <= 884u, "sine: sinc zero crossings 880 +/-4");
    /* NOTE: at this exact 2:1 ratio LINEAR samples the source at integer
       positions (frac == 0), i.e. plain decimation, so its error vs the
       ideal 22050 Hz sine is float-storage noise only. The sinc<linear
       comparison is therefore done on a genuinely interpolating ratio in
       test_sine_error_comparison(); here we only record both numbers. */
    CHECK(err_lin < 1e-4, "sine: 2:1 linear decimation error is float-noise scale (<1e-4)");

    fc_audio_destroy(lin);
    fc_audio_destroy(sinc);
    fc_audio_destroy(src);
}

static void test_sine_error_comparison(void)
{
    /* Genuinely interpolating ratio (22050 -> 44100, midpoints are real
       interpolations). 4000 Hz keeps linear error large and sinc error
       small, so the ordering is not float-noise dependent. Also records
       the 440 Hz upsample numbers for the report. */
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *lin = NULL;
    fc_audio_buffer_t *sinc = NULL;
    double err_lin = 0.0;
    double err_sinc = 0.0;

    make_sine(&src, 22050u, 22050u, 4000.0, 0.5);
    CHECK(src != NULL, "sine-err: created 4000 Hz @22050 1s");
    if (src == NULL) {
        return;
    }
    CHECK(fc_audio_resample(src, 44100u, FC_RESAMPLE_LINEAR, &lin) == FC_OK && lin != NULL,
          "sine-err: linear 22050->44100");
    CHECK(fc_audio_resample(src, 44100u, FC_RESAMPLE_SINC, &sinc) == FC_OK && sinc != NULL,
          "sine-err: sinc 22050->44100");
    if (lin != NULL && sinc != NULL) {
        err_lin = buffer_rms_error_vs_sine(lin, 4000.0, 0.5, 44100u);
        err_sinc = buffer_rms_error_vs_sine(sinc, 4000.0, 0.5, 44100u);
        printf("INFO: sine 4000Hz@22050->44100 rms_err_linear=%.3e rms_err_sinc=%.3e\n", err_lin,
               err_sinc);
        CHECK(err_sinc < err_lin, "sine-err: sinc RMS error < linear RMS error");
        CHECK(err_lin > 1e-3, "sine-err: linear error measurably above float noise");
    }
    fc_audio_destroy(lin);
    fc_audio_destroy(sinc);
    fc_audio_destroy(src);

    /* 440 Hz upsample figures (printed; same ordering expected). */
    src = NULL;
    lin = NULL;
    sinc = NULL;
    make_sine(&src, 22050u, 22050u, 440.0, 0.5);
    if (src != NULL) {
        if (fc_audio_resample(src, 44100u, FC_RESAMPLE_LINEAR, &lin) == FC_OK &&
            fc_audio_resample(src, 44100u, FC_RESAMPLE_SINC, &sinc) == FC_OK && lin != NULL &&
            sinc != NULL) {
            double e440_lin = buffer_rms_error_vs_sine(lin, 440.0, 0.5, 44100u);
            double e440_sinc = buffer_rms_error_vs_sine(sinc, 440.0, 0.5, 44100u);
            printf("INFO: sine 440Hz@22050->44100 rms_err_linear=%.3e rms_err_sinc=%.3e\n",
                   e440_lin, e440_sinc);
        }
    }
    fc_audio_destroy(lin);
    fc_audio_destroy(sinc);
    fc_audio_destroy(src);
}

static int dc_f32_ok(uint32_t src_rate, uint32_t target_rate, fc_resample_method_t method,
                     float level)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    int ok = 0;
    if (fc_audio_create(src_rate, 2u, FC_AUDIO_FMT_F32, 128u, &src) != FC_OK || src == NULL) {
        return 0;
    }
    for (uint64_t i = 0; i < src->frames; i++) {
        for (uint32_t ch = 0; ch < src->channels; ch++) {
            if (fc_audio_set_sample_f32(src, i, ch, level) != FC_OK) {
                fc_audio_destroy(src);
                return 0;
            }
        }
    }
    if (fc_audio_resample(src, target_rate, method, &out) == FC_OK && out != NULL) {
        ok = out->frames == expected_out_frames(128u, src_rate, target_rate);
        for (uint64_t i = 0; ok && i < out->frames; i++) {
            for (uint32_t ch = 0; ch < out->channels; ch++) {
                if (fabsf(sample_at(out, i, ch) - level) > 1e-6f) {
                    ok = 0;
                }
            }
        }
    }
    fc_audio_destroy(out);
    fc_audio_destroy(src);
    return ok;
}

static void test_dc(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    int ok = 1;
    const double lsb = 1.0 / 32768.0;

    CHECK(dc_f32_ok(44100u, 22050u, FC_RESAMPLE_LINEAR, 0.25f), "dc: F32 0.25 44100->22050 linear");
    CHECK(dc_f32_ok(44100u, 22050u, FC_RESAMPLE_SINC, 0.25f), "dc: F32 0.25 44100->22050 sinc");
    CHECK(dc_f32_ok(8000u, 44100u, FC_RESAMPLE_SINC, 0.25f), "dc: F32 0.25 8000->44100 sinc");
    CHECK(dc_f32_ok(44100u, 48000u, FC_RESAMPLE_LINEAR, 0.25f), "dc: F32 0.25 44100->48000 linear");
    CHECK(dc_f32_ok(44100u, 48000u, FC_RESAMPLE_SINC, -0.25f), "dc: F32 -0.25 44100->48000 sinc");

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_S16, 256u, &src) == FC_OK && src != NULL,
          "dc: create S16 src");
    if (src != NULL) {
        for (uint64_t i = 0; i < src->frames; i++) {
            if (fc_audio_set_sample_f32(src, i, 0u, 0.25f) != FC_OK) {
                ok = 0;
            }
        }
        CHECK(ok, "dc: S16 fill 0.25");
        if (fc_audio_resample(src, 22050u, FC_RESAMPLE_SINC, &out) == FC_OK && out != NULL) {
            ok = 1;
            for (uint64_t i = 0; i < out->frames; i++) {
                if (fabs((double)sample_at(out, i, 0u) - 0.25) > lsb) {
                    ok = 0;
                }
            }
            CHECK(ok, "dc: S16 0.25 sinc stays within 1 LSB");
            fc_audio_destroy(out);
            out = NULL;
        } else {
            CHECK(0, "dc: S16 sinc resample ok");
        }
        if (fc_audio_resample(src, 48000u, FC_RESAMPLE_LINEAR, &out) == FC_OK && out != NULL) {
            ok = 1;
            for (uint64_t i = 0; i < out->frames; i++) {
                if (fabs((double)sample_at(out, i, 0u) - 0.25) > lsb) {
                    ok = 0;
                }
            }
            CHECK(ok, "dc: S16 0.25 linear stays within 1 LSB");
            fc_audio_destroy(out);
            out = NULL;
        } else {
            CHECK(0, "dc: S16 linear resample ok");
        }
        fc_audio_destroy(src);
    }
}

static void test_impulse(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    double peak = -1.0;
    uint64_t argmax = 0;
    int finite = 1;
    int bounded = 1;

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_F32, 441u, &src) == FC_OK && src != NULL,
          "impulse: create src");
    if (src == NULL) {
        return;
    }
    for (uint64_t i = 0; i < src->frames; i++) {
        set_frame(src, i, 0u, i == 220u ? 1.0f : 0.0f);
    }
    CHECK(fc_audio_resample(src, 48000u, FC_RESAMPLE_SINC, &out) == FC_OK && out != NULL,
          "impulse: sinc 44100->48000");
    if (out != NULL) {
        CHECK(out->frames == expected_out_frames(441u, 44100u, 48000u),
              "impulse: out frames match formula");
        for (uint64_t i = 0; i < out->frames; i++) {
            double v = (double)sample_at(out, i, 0u);
            if (!isfinite(v)) {
                finite = 0;
            }
            if (v > 1.0 || v < -1.0) {
                bounded = 0;
            }
            if (v > peak) {
                peak = v;
                argmax = i;
            }
        }
        {
            uint64_t expect_peak = (220ull * 48000ull + 44100ull / 2ull) / 44100ull;
            printf("INFO: impulse sinc 44100->48000 peak=%.6f at frame %llu (expect ~%llu)\n", peak,
                   (unsigned long long)argmax, (unsigned long long)expect_peak);
            CHECK(finite, "impulse: no NaN/Inf in sinc output");
            CHECK(bounded, "impulse: sinc output within [-1, 1]");
            CHECK(peak > 0.5, "impulse: peak > 0.5");
            CHECK(argmax + 3u >= expect_peak && argmax <= expect_peak + 3u,
                  "impulse: peak near mapped centre (+/-3 frames)");
        }
        fc_audio_destroy(out);
    }
    fc_audio_destroy(src);
}

static void test_stereo_frames_math(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *out = NULL;
    int ok = 1;

    CHECK(fc_audio_create(44100u, 2u, FC_AUDIO_FMT_S16, 44100u, &src) == FC_OK && src != NULL,
          "stereo: create 1s S16 stereo src");
    if (src != NULL) {
        for (uint64_t i = 0; i < src->frames; i++) {
            if (fc_audio_set_sample_f32(src, i, 0u, 0.25f) != FC_OK ||
                fc_audio_set_sample_f32(src, i, 1u, -0.5f) != FC_OK) {
                ok = 0;
                break;
            }
        }
        CHECK(ok, "stereo: fill L=0.25 R=-0.5");
        CHECK(fc_audio_resample(src, 22050u, FC_RESAMPLE_LINEAR, &out) == FC_OK && out != NULL,
              "stereo: linear 44100->22050");
        if (out != NULL) {
            CHECK(out->channels == 2u && out->format == FC_AUDIO_FMT_S16 &&
                      out->sample_rate == 22050u,
                  "stereo: channels/format/rate preserved");
            CHECK(out->frames == expected_out_frames(44100u, 44100u, 22050u) &&
                      out->frames == 22050u,
                  "stereo: 44100 frames -> exact formula 22050");
            CHECK(fabs((double)sample_at(out, 11025u, 0u) - 0.25) <= 1.0 / 32768.0 &&
                      fabs((double)sample_at(out, 11025u, 1u) + 0.5) <= 1.0 / 32768.0,
                  "stereo: mid-frame channels preserved separately");
            fc_audio_destroy(out);
            out = NULL;
        }
        fc_audio_destroy(src);
        src = NULL;
    }

    /* Odd frame count: round(101 * 22050 / 44100) = round(50.5) = 51. */
    CHECK(fc_audio_create(44100u, 2u, FC_AUDIO_FMT_S16, 101u, &src) == FC_OK && src != NULL,
          "stereo: create 101-frame stereo src");
    if (src != NULL) {
        for (uint64_t i = 0; i < src->frames; i++) {
            (void)fc_audio_set_sample_f32(src, i, 0u, 0.125f);
            (void)fc_audio_set_sample_f32(src, i, 1u, 0.125f);
        }
        CHECK(fc_audio_resample(src, 22050u, FC_RESAMPLE_SINC, &out) == FC_OK && out != NULL,
              "stereo: sinc 101 frames 44100->22050");
        if (out != NULL) {
            CHECK(out->frames == expected_out_frames(101u, 44100u, 22050u) && out->frames == 51u,
                  "stereo: 101 frames -> exact formula 51 (half up)");
            fc_audio_destroy(out);
            out = NULL;
        }
        fc_audio_destroy(src);
    }
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t final_stats;

    fc_mem_get_stats(&base);

    test_errors();
    test_identity();
    test_linear_known_values();
    test_sine_preservation();
    test_sine_error_comparison();
    test_dc();
    test_impulse();
    test_stereo_frames_math();

    fc_mem_get_stats(&final_stats);
    CHECK(final_stats.live_allocations == base.live_allocations &&
              final_stats.live_bytes == base.live_bytes,
          "FINAL leak check: fc_mem live counters at baseline");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
