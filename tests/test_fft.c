#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include "framecore/fc_fft.h"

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

#define FC_TEST_TWO_PI 6.28318530717958647692

static uint32_t g_lcg_state = 0x12345678u;

static float lcg_float(void)
{
    g_lcg_state = g_lcg_state * 1664525u + 1013904223u;
    return (float)(((double)(g_lcg_state >> 8u) / 16777216.0) * 2.0 - 1.0);
}

static int close_to(float got, float expected, float tol)
{
    return fabsf(got - expected) <= tol;
}

static void naive_dft(const fc_complex_t *in, fc_complex_t *expected, size_t n, int inverse)
{
    size_t k = 0u;
    size_t j = 0u;
    double sign = inverse != 0 ? 1.0 : -1.0;
    for (k = 0u; k < n; k++) {
        double re = 0.0;
        double im = 0.0;
        for (j = 0u; j < n; j++) {
            double angle = sign * FC_TEST_TWO_PI * (double)(k * j) / (double)n;
            double c = cos(angle);
            double s = sin(angle);
            re += (double)in[j].re * c - (double)in[j].im * s;
            im += (double)in[j].re * s + (double)in[j].im * c;
        }
        if (inverse != 0) {
            re /= (double)n;
            im /= (double)n;
        }
        expected[k].re = (float)re;
        expected[k].im = (float)im;
    }
}

/* Returns max component error; *scale_out gets max |expected| magnitude. */
static double max_err_and_scale(const fc_complex_t *got, const fc_complex_t *expected, size_t n,
                                double *scale_out)
{
    double max_err = 0.0;
    double scale = 0.0;
    size_t i = 0u;
    for (i = 0u; i < n; i++) {
        double er = fabs((double)got[i].re - (double)expected[i].re);
        double ei = fabs((double)got[i].im - (double)expected[i].im);
        double mag = sqrt((double)expected[i].re * (double)expected[i].re +
                          (double)expected[i].im * (double)expected[i].im);
        if (er > max_err) {
            max_err = er;
        }
        if (ei > max_err) {
            max_err = ei;
        }
        if (mag > scale) {
            scale = mag;
        }
    }
    if (scale_out != NULL) {
        *scale_out = scale;
    }
    return max_err;
}

static void test_known(void)
{
    fc_complex_t in[8];
    fc_complex_t out[8];
    size_t i = 0u;
    int ok = 0;

    /* n = 1: copy, distinct and aliased. */
    in[0].re = 3.5f;
    in[0].im = -2.25f;
    CHECK(fc_fft(in, out, 1u, 0) == FC_OK && out[0].re == in[0].re && out[0].im == in[0].im,
          "n=1 copy to distinct out");
    CHECK(fc_fft(in, in, 1u, 1) == FC_OK && in[0].re == 3.5f && in[0].im == -2.25f,
          "n=1 aliased inverse is identity");

    /* n = 2: hardcoded DFT values. */
    in[0].re = 1.0f;
    in[0].im = 0.0f;
    in[1].re = 0.0f;
    in[1].im = 0.0f;
    ok = fc_fft(in, out, 2u, 0) == FC_OK && close_to(out[0].re, 1.0f, 1e-6f) &&
         close_to(out[0].im, 0.0f, 1e-6f) && close_to(out[1].re, 1.0f, 1e-6f) &&
         close_to(out[1].im, 0.0f, 1e-6f);
    CHECK(ok, "n=2 [1,0] -> [1,1]");

    in[0].re = 0.0f;
    in[0].im = 0.0f;
    in[1].re = 1.0f;
    in[1].im = 0.0f;
    ok = fc_fft(in, out, 2u, 0) == FC_OK && close_to(out[0].re, 1.0f, 1e-6f) &&
         close_to(out[0].im, 0.0f, 1e-6f) && close_to(out[1].re, -1.0f, 1e-6f) &&
         close_to(out[1].im, 0.0f, 1e-6f);
    CHECK(ok, "n=2 [0,1] -> [1,-1]");

    in[0].re = 1.0f;
    in[0].im = 2.0f;
    in[1].re = 3.0f;
    in[1].im = 4.0f;
    ok = fc_fft(in, out, 2u, 0) == FC_OK && close_to(out[0].re, 4.0f, 1e-5f) &&
         close_to(out[0].im, 6.0f, 1e-5f) && close_to(out[1].re, -2.0f, 1e-5f) &&
         close_to(out[1].im, -2.0f, 1e-5f);
    CHECK(ok, "n=2 complex [1+2i,3+4i] -> [4+6i,-2-2i]");

    /* Impulse -> all ones (n=8), aliased in place. */
    for (i = 0u; i < 8u; i++) {
        in[i].re = i == 0u ? 1.0f : 0.0f;
        in[i].im = 0.0f;
    }
    ok = fc_fft(in, in, 8u, 0) == FC_OK;
    for (i = 0u; i < 8u && ok; i++) {
        ok = close_to(in[i].re, 1.0f, 1e-5f) && close_to(in[i].im, 0.0f, 1e-5f);
    }
    CHECK(ok, "impulse n=8 (aliased) -> all ones");

    /* Constant -> DC only (n=8). */
    for (i = 0u; i < 8u; i++) {
        in[i].re = 1.0f;
        in[i].im = 0.0f;
    }
    ok = fc_fft(in, out, 8u, 0) == FC_OK && close_to(out[0].re, 8.0f, 1e-4f) &&
         close_to(out[0].im, 0.0f, 1e-4f);
    for (i = 1u; i < 8u && ok; i++) {
        ok = close_to(out[i].re, 0.0f, 1e-4f) && close_to(out[i].im, 0.0f, 1e-4f);
    }
    CHECK(ok, "constant n=8 -> DC only");
}

static void test_random_vs_naive(size_t n)
{
    /* Static so the 1024-point case stays off the stack. */
    static fc_complex_t in[1024];
    static fc_complex_t out[1024];
    static fc_complex_t expected[1024];
    size_t i = 0u;
    double scale = 0.0;
    double err = 0.0;
    char msg[128];

    g_lcg_state = 0x12345678u + (uint32_t)n;
    for (i = 0u; i < n; i++) {
        in[i].re = lcg_float();
        in[i].im = lcg_float();
    }

    naive_dft(in, expected, n, 0);
    snprintf(msg, sizeof(msg), "random n=%zu fc_fft succeeds", n);
    CHECK(fc_fft(in, out, n, 0) == FC_OK, msg);

    err = max_err_and_scale(out, expected, n, &scale);
    printf("INFO: n=%zu forward max_err=%.3g scale=%.3g rel=%.3g\n", n, err, scale,
           scale > 0.0 ? err / scale : err);
    snprintf(msg, sizeof(msg), "random n=%zu vs naive DFT err < 1e-3*scale", n);
    CHECK(err < 1e-3 * (scale > 0.0 ? scale : 1.0), msg);

    /* Inverse against the naive inverse DFT too (cheap at these sizes is
       false for 1024 cos/sin pairs already paid once; do it for all). */
    naive_dft(in, expected, n, 1);
    snprintf(msg, sizeof(msg), "random n=%zu inverse fc_fft succeeds", n);
    CHECK(fc_fft(in, out, n, 1) == FC_OK, msg);
    err = max_err_and_scale(out, expected, n, &scale);
    printf("INFO: n=%zu inverse max_err=%.3g scale=%.3g rel=%.3g\n", n, err, scale,
           scale > 0.0 ? err / scale : err);
    snprintf(msg, sizeof(msg), "random n=%zu inverse vs naive DFT err < 1e-3*scale", n);
    CHECK(err < 1e-3 * (scale > 0.0 ? scale : 1.0), msg);
}

static void test_roundtrip(void)
{
    static fc_complex_t in[256];
    static fc_complex_t work[256];
    size_t i = 0u;
    double scale = 0.0;
    double err = 0.0;

    g_lcg_state = 0x00C0FFEEu;
    for (i = 0u; i < 256u; i++) {
        in[i].re = lcg_float();
        in[i].im = lcg_float();
    }

    CHECK(fc_fft(in, work, 256u, 0) == FC_OK, "roundtrip n=256 forward succeeds");
    CHECK(fc_fft(work, work, 256u, 1) == FC_OK, "roundtrip n=256 aliased inverse succeeds");
    err = max_err_and_scale(work, in, 256u, &scale);
    printf("INFO: roundtrip n=256 max_err=%.3g scale=%.3g\n", err, scale);
    CHECK(err < 1e-4, "inverse roundtrip n=256 err < 1e-4");
}

static void test_errors(void)
{
    fc_complex_t in[8];
    fc_complex_t out[8];
    float db[16];
    fc_audio_buffer_t *buf = NULL;

    memset(in, 0, sizeof(in));
    memset(out, 0, sizeof(out));

    CHECK(fc_fft(NULL, out, 8u, 0) == FC_ERR_INVALID_ARG, "fc_fft NULL in -> INVALID_ARG");
    CHECK(fc_fft(in, NULL, 8u, 0) == FC_ERR_INVALID_ARG, "fc_fft NULL out -> INVALID_ARG");
    CHECK(fc_fft(NULL, NULL, 8u, 0) == FC_ERR_INVALID_ARG, "fc_fft both NULL -> INVALID_ARG");
    CHECK(fc_fft(in, out, 0u, 0) == FC_ERR_INVALID_ARG, "fc_fft n=0 -> INVALID_ARG");
    CHECK(fc_fft(in, out, 3u, 0) == FC_ERR_INVALID_ARG, "fc_fft n=3 -> INVALID_ARG");
    CHECK(fc_fft(in, out, 6u, 0) == FC_ERR_INVALID_ARG, "fc_fft n=6 -> INVALID_ARG");
    CHECK(fc_fft(in, out, 6u, 1) == FC_ERR_INVALID_ARG, "fc_fft inverse n=6 -> INVALID_ARG");
    CHECK(fc_fft(in, out, 1000u, 0) == FC_ERR_INVALID_ARG, "fc_fft n=1000 -> INVALID_ARG");

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_S16, 16u, &buf) == FC_OK && buf != NULL,
          "spectrum error setup: create mono buffer");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(NULL, 16u, db) == FC_ERR_INVALID_ARG,
              "spectrum NULL buf -> INVALID_ARG");
        CHECK(fc_audio_spectrum_db(buf, 16u, NULL) == FC_ERR_INVALID_ARG,
              "spectrum NULL out_db -> INVALID_ARG");
        CHECK(fc_audio_spectrum_db(buf, 0u, db) == FC_ERR_INVALID_ARG,
              "spectrum fft_size=0 -> INVALID_ARG");
        CHECK(fc_audio_spectrum_db(buf, 1u, db) == FC_ERR_INVALID_ARG,
              "spectrum fft_size=1 -> INVALID_ARG");
        CHECK(fc_audio_spectrum_db(buf, 3u, db) == FC_ERR_INVALID_ARG,
              "spectrum fft_size=3 -> INVALID_ARG");
        CHECK(fc_audio_spectrum_db(buf, 6u, db) == FC_ERR_INVALID_ARG,
              "spectrum fft_size=6 -> INVALID_ARG");
        CHECK(fc_audio_spectrum_db(buf, 1000u, db) == FC_ERR_INVALID_ARG,
              "spectrum fft_size=1000 -> INVALID_ARG");
        fc_audio_destroy(buf);
    }
}

/* Build a sine buffer; amplitude applies to every channel identically. */
static fc_status_t make_sine_buffer(uint64_t frames, uint32_t channels, double freq_hz,
                                    double sample_rate, double amplitude, int silence,
                                    fc_audio_buffer_t **out_buf)
{
    fc_audio_buffer_t *buf = NULL;
    uint64_t i = 0u;
    uint32_t ch = 0u;
    fc_status_t status = FC_OK;

    if (out_buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out_buf = NULL;
    status = fc_audio_create((uint32_t)sample_rate, channels, FC_AUDIO_FMT_S16, frames, &buf);
    if (status != FC_OK) {
        return status;
    }
    for (i = 0u; i < frames; i++) {
        double value =
            silence ? 0.0 : amplitude * sin(FC_TEST_TWO_PI * freq_hz * (double)i / sample_rate);
        for (ch = 0u; ch < channels; ch++) {
            status = fc_audio_set_sample_f32(buf, i, ch, (float)value);
            if (status != FC_OK) {
                fc_audio_destroy(buf);
                return status;
            }
        }
    }
    *out_buf = buf;
    return FC_OK;
}

static size_t peak_bin(const float *db, size_t count)
{
    size_t best = 0u;
    size_t k = 0u;
    for (k = 1u; k < count; k++) {
        if (db[k] > db[best]) {
            best = k;
        }
    }
    return best;
}

static void test_spectrum(void)
{
    static float db[2049];
    fc_audio_buffer_t *buf = NULL;
    size_t peak = 0u;
    size_t k = 0u;
    int all_floor = 1;
    double expected_db = -12.04; /* 20*log10(0.25) for A=0.5, periodic Hann. */

    /* Mono 440 Hz, amplitude 0.5, 4096 frames at 44100 Hz -> bin 41 area.
       |X_peak| ~= A*n/4, level = |X|/(n/2) = A/2 = 0.25 -> -12.04 dB. */
    CHECK(make_sine_buffer(4096u, 1u, 440.0, 44100.0, 0.5, 0, &buf) == FC_OK && buf != NULL,
          "spectrum mono sine buffer created");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(buf, 4096u, db) == FC_OK, "spectrum mono 4096 succeeds");
        peak = peak_bin(db, 4096u / 2u + 1u);
        printf("INFO: mono 440Hz fft=4096 peak bin=%zu (%.1f Hz) peak=%.2f dB expected=%.2f dB\n",
               peak, (double)peak * 44100.0 / 4096.0, (double)db[peak], expected_db);
        CHECK(peak >= 40u && peak <= 42u, "spectrum mono peak bin in [40,42]");
        CHECK(fabs((double)db[peak] - expected_db) <= 1.5,
              "spectrum mono peak dB within 1.5 dB of -12.04");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Silence -> every bin exactly -120 dB. */
    CHECK(make_sine_buffer(4096u, 1u, 440.0, 44100.0, 0.5, 1, &buf) == FC_OK && buf != NULL,
          "spectrum silence buffer created");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(buf, 4096u, db) == FC_OK, "spectrum silence succeeds");
        for (k = 0u; k <= 4096u / 2u; k++) {
            if (db[k] != -120.0f) {
                all_floor = 0;
                break;
            }
        }
        CHECK(all_floor, "spectrum silence -> all bins -120 dB");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Short buffer: Hann over the 100 available frames, then zero-padded
       to 1024 (see fc_fft.c). Nearest bin to 440 Hz at 44100/1024 =
       43.07 Hz spacing is bin 10 (430.7 Hz); allow +/-1. */
    CHECK(make_sine_buffer(100u, 1u, 440.0, 44100.0, 0.5, 0, &buf) == FC_OK && buf != NULL,
          "spectrum short buffer created");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(buf, 1024u, db) == FC_OK, "spectrum short buffer succeeds");
        peak = peak_bin(db, 1024u / 2u + 1u);
        printf("INFO: short 440Hz fft=1024 peak bin=%zu (%.1f Hz) peak=%.2f dB\n", peak,
               (double)peak * 44100.0 / 1024.0, (double)db[peak]);
        CHECK(peak >= 9u && peak <= 11u, "spectrum short buffer peak bin in [9,11]");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Stereo with identical channels: downmix must give the same peak. */
    CHECK(make_sine_buffer(4096u, 2u, 440.0, 44100.0, 0.5, 0, &buf) == FC_OK && buf != NULL,
          "spectrum stereo buffer created");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(buf, 4096u, db) == FC_OK, "spectrum stereo succeeds");
        peak = peak_bin(db, 4096u / 2u + 1u);
        printf("INFO: stereo 440Hz fft=4096 peak bin=%zu peak=%.2f dB\n", peak, (double)db[peak]);
        CHECK(peak >= 40u && peak <= 42u, "spectrum stereo peak bin in [40,42]");
        CHECK(fabs((double)db[peak] - expected_db) <= 1.5,
              "spectrum stereo peak dB within 1.5 dB of -12.04");
        fc_audio_destroy(buf);
        buf = NULL;
    }
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t now;

    fc_mem_get_stats(&base);

    test_known();
    test_random_vs_naive(8u);
    test_random_vs_naive(64u);
    test_random_vs_naive(1024u);
    test_roundtrip();
    test_errors();
    test_spectrum();

    fc_mem_get_stats(&now);
    printf("INFO: fc_mem live baseline=%zu/%zu bytes now=%zu/%zu bytes\n", base.live_allocations,
           base.live_bytes, now.live_allocations, now.live_bytes);
    CHECK(now.live_allocations == base.live_allocations && now.live_bytes == base.live_bytes,
          "fc_mem live counters back to baseline (no leaks)");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
