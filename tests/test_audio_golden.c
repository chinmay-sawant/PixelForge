#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_audio_ops.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_fft.h"
#include "framecore/fc_wav.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        g_checks++;                                                                                \
        if (!(cond)) {                                                                             \
            g_failures++;                                                                          \
            printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);                               \
        }                                                                                          \
    } while (0)

#define FC_GOLDEN_PI 3.14159265358979323846

static float sample_or_nan(const fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel)
{
    float v = NAN;

    if (buf != NULL) {
        (void)fc_audio_get_sample_f32(buf, frame, channel, &v);
    }
    return v;
}

static uint16_t load_u16le(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8u));
}

static uint32_t load_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static void store_u16le(uint8_t *p, int16_t value)
{
    uint32_t u = (uint32_t)(uint16_t)value;

    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)((u >> 8u) & 0xFFu);
}

static fc_status_t make_constant(uint32_t rate, uint32_t channels, fc_audio_format_t format,
                                 uint64_t frames, float value, fc_audio_buffer_t **out)
{
    fc_audio_buffer_t *buf = NULL;
    fc_status_t st = FC_OK;
    uint64_t f = 0;
    uint32_t ch = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    st = fc_audio_create(rate, channels, format, frames, &buf);
    if (st != FC_OK) {
        return st;
    }
    for (f = 0; f < frames && st == FC_OK; f++) {
        for (ch = 0; ch < channels; ch++) {
            st = fc_audio_set_sample_f32(buf, f, ch, value);
            if (st != FC_OK) {
                break;
            }
        }
    }
    if (st != FC_OK) {
        fc_audio_destroy(buf);
        return st;
    }
    *out = buf;
    return FC_OK;
}

/* Sine via sinf, identical on every channel. */
static fc_status_t make_sine(uint32_t rate, uint32_t channels, fc_audio_format_t format,
                             uint64_t frames, double freq_hz, double amplitude,
                             fc_audio_buffer_t **out)
{
    fc_audio_buffer_t *buf = NULL;
    fc_status_t st = FC_OK;
    uint64_t f = 0;
    uint32_t ch = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    st = fc_audio_create(rate, channels, format, frames, &buf);
    if (st != FC_OK) {
        return st;
    }
    for (f = 0; f < frames && st == FC_OK; f++) {
        float phase = (float)(2.0 * FC_GOLDEN_PI * freq_hz * (double)f / (double)rate);
        float value = (float)(amplitude * (double)sinf(phase));

        for (ch = 0; ch < channels; ch++) {
            st = fc_audio_set_sample_f32(buf, f, ch, value);
            if (st != FC_OK) {
                break;
            }
        }
    }
    if (st != FC_OK) {
        fc_audio_destroy(buf);
        return st;
    }
    *out = buf;
    return FC_OK;
}

/* Linear chirp (phase-integrated), identical on every channel. */
static fc_status_t make_chirp(uint32_t rate, uint32_t channels, fc_audio_format_t format,
                              uint64_t frames, double f0_hz, double f1_hz, double amplitude,
                              fc_audio_buffer_t **out)
{
    fc_audio_buffer_t *buf = NULL;
    fc_status_t st = FC_OK;
    uint64_t f = 0;
    uint32_t ch = 0;
    double phase = 0.0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    st = fc_audio_create(rate, channels, format, frames, &buf);
    if (st != FC_OK) {
        return st;
    }
    for (f = 0; f < frames && st == FC_OK; f++) {
        double frac = frames > 1u ? (double)f / (double)(frames - 1u) : 0.0;
        double freq = f0_hz + (f1_hz - f0_hz) * frac;
        float value = (float)(amplitude * sin(phase));

        for (ch = 0; ch < channels; ch++) {
            st = fc_audio_set_sample_f32(buf, f, ch, value);
            if (st != FC_OK) {
                break;
            }
        }
        phase += 2.0 * FC_GOLDEN_PI * freq / (double)rate;
    }
    if (st != FC_OK) {
        fc_audio_destroy(buf);
        return st;
    }
    *out = buf;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* 1. WAV golden                                                       */
/* ------------------------------------------------------------------ */

/* Independent S16 pattern over the flattened sample index. */
static int16_t wav_expected_sample(int64_t idx)
{
    int32_t v = 0;

    if (idx == 0) {
        return (int16_t)-32768;
    }
    if (idx == 1) {
        return (int16_t)32767;
    }
    if (idx == 2) {
        return (int16_t)0;
    }
    if (idx == 3) {
        return (int16_t)-1;
    }
    v = (int32_t)(((int64_t)idx * 7919) % 65535) - 32767;
    return (int16_t)v;
}

static void test_wav_golden(void)
{
    const uint32_t rate = 44100u;
    const uint32_t channels = 2u;
    const uint64_t frames = 1000u;
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    fc_audio_info_t info;
    uint8_t *p = NULL;
    uint64_t f = 0;
    uint32_t ch = 0;
    int ok = 1;
    int have_fmt = 0;
    int have_data = 0;
    uint32_t riff_size = 0;
    uint32_t fmt_rate = 0;
    uint32_t fmt_byte_rate = 0;
    uint32_t fmt_block_align = 0;
    uint32_t fmt_channels = 0;
    uint32_t fmt_bits = 0;
    uint32_t data_size_field = 0;
    size_t off = 12u;

    fc_buffer_init(&enc);
    CHECK(fc_audio_create(rate, channels, FC_AUDIO_FMT_S16, frames, &src) == FC_OK && src != NULL,
          "wav golden: create stereo S16 source");
    if (src == NULL) {
        fc_buffer_free(&enc);
        return;
    }
    p = src->data;
    for (f = 0; f < frames; f++) {
        for (ch = 0; ch < channels; ch++) {
            int64_t idx = (int64_t)(f * (uint64_t)channels + (uint64_t)ch);

            store_u16le(p, wav_expected_sample(idx));
            p += 2;
        }
    }

    CHECK(fc_wav_encode(src, &enc) == FC_OK && enc.len > 44u, "wav golden: encode succeeds");
    if (enc.len > 44u) {
        riff_size = load_u32le(enc.data + 4);
        CHECK(memcmp(enc.data, "RIFF", 4) == 0 && memcmp(enc.data + 8, "WAVE", 4) == 0,
              "wav golden: RIFF/WAVE magic");
        /* RIFF size field must equal total file size - 8. */
        CHECK((size_t)riff_size == enc.len - 8u, "wav golden: RIFF size == total-8");

        /* Walk chunks independently to find fmt /data. */
        while (off + 8u <= enc.len) {
            const uint8_t *id = enc.data + off;
            uint32_t csize = load_u32le(enc.data + off + 4u);
            size_t chunk_end = off + 8u + (size_t)csize;

            if (chunk_end > enc.len) {
                ok = 0;
                break;
            }
            if (memcmp(id, "fmt ", 4) == 0 && csize >= 16u) {
                const uint8_t *fmt = enc.data + off + 8u;

                have_fmt = 1;
                fmt_channels = (uint32_t)load_u16le(fmt + 2);
                fmt_rate = load_u32le(fmt + 4);
                fmt_byte_rate = load_u32le(fmt + 8);
                fmt_block_align = (uint32_t)load_u16le(fmt + 12);
                fmt_bits = (uint32_t)load_u16le(fmt + 14);
            } else if (memcmp(id, "data", 4) == 0) {
                have_data = 1;
                data_size_field = csize;
            }
            off = chunk_end + (size_t)(csize & 1u);
        }
        CHECK(ok && have_fmt && have_data, "wav golden: fmt and data chunks found");
        CHECK(fmt_rate == rate && fmt_channels == channels && fmt_bits == 16u,
              "wav golden: fmt rate/channels/bits");
        /* byteRate == rate * blockAlign, blockAlign == channels * 2. */
        CHECK(fmt_block_align == channels * 2u &&
                  fmt_byte_rate == rate * fmt_block_align &&
                  fmt_byte_rate == rate * channels * 2u,
              "wav golden: byteRate == rate*blockAlign");
        CHECK((size_t)data_size_field == (size_t)(frames * (uint64_t)channels * 2u),
              "wav golden: data chunk size == frames*channels*2");

        CHECK(fc_wav_decode(enc.data, enc.len, &dec) == FC_OK && dec != NULL,
              "wav golden: decode succeeds");
        if (dec != NULL) {
            CHECK(dec->sample_rate == rate && dec->channels == channels &&
                      dec->frames == frames && dec->format == FC_AUDIO_FMT_S16,
                  "wav golden: decoded fields");
            CHECK(dec->data_size == src->data_size &&
                      memcmp(dec->data, src->data, src->data_size) == 0,
                  "wav golden: decoded bytes bitwise equal to source");

            memset(&info, 0, sizeof(info));
            CHECK(fc_wav_probe(enc.data, enc.len, &info, NULL) == FC_OK &&
                      info.sample_rate == rate && info.channels == channels &&
                      info.frames == frames && info.format == FC_AUDIO_FMT_S16 &&
                      info.bits_per_sample == 16 &&
                      fabs(info.duration_seconds - (double)frames / (double)rate) <= 1e-9,
                  "wav golden: probe info matches");
        }
    }
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
    fc_buffer_free(&enc);
}

/* ------------------------------------------------------------------ */
/* 2. FFT / spectrum golden                                            */
/* ------------------------------------------------------------------ */

static void test_fft_golden(void)
{
    fc_complex_t in[16];
    fc_complex_t out[16];
    static float db[513];
    fc_audio_buffer_t *buf = NULL;
    double expected_db = 20.0 * log10(0.25); /* A/2 level for A=0.5, Hann. */
    size_t i = 0;
    size_t k = 0;
    size_t peak = 0;
    int ok = 1;
    int all_floor = 1;

    /* DFT of a unit impulse is all ones (independent theory). */
    for (i = 0; i < 16u; i++) {
        in[i].re = (i == 0u) ? 1.0f : 0.0f;
        in[i].im = 0.0f;
        out[i].re = 0.0f;
        out[i].im = 0.0f;
    }
    CHECK(fc_fft(in, out, 16u, 0) == FC_OK, "fft golden: impulse fc_fft succeeds");
    for (i = 0; i < 16u; i++) {
        if (fabsf(out[i].re - 1.0f) > 1e-5f || fabsf(out[i].im) > 1e-5f) {
            ok = 0;
            break;
        }
    }
    CHECK(ok, "fft golden: impulse -> all bins 1+0i");

    /* sr=8000, 1000 Hz, fft=1024: bin spacing 7.8125 Hz, peak bin 128. */
    CHECK(make_sine(8000u, 1u, FC_AUDIO_FMT_F32, 1024u, 1000.0, 0.5, &buf) == FC_OK &&
              buf != NULL,
          "fft golden: sine buffer created");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(buf, 1024u, db) == FC_OK, "fft golden: spectrum succeeds");
        peak = 0;
        for (k = 1; k <= 512u; k++) {
            if (db[k] > db[peak]) {
                peak = k;
            }
        }
        printf("INFO: spectrum sr=8000 1000Hz fft=1024 peak bin=%zu peak=%.3f dB expected=%.3f dB\n",
               peak, (double)db[peak], expected_db);
        CHECK(peak == 128u, "fft golden: peak bin exactly 128");
        CHECK(fabs((double)db[peak] - expected_db) <= 1.5,
              "fft golden: peak dB within 1.5 dB of theory -12.04");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Silence -> every bin exactly -120. */
    CHECK(make_constant(8000u, 1u, FC_AUDIO_FMT_F32, 1024u, 0.0f, &buf) == FC_OK && buf != NULL,
          "fft golden: silence buffer created");
    if (buf != NULL) {
        CHECK(fc_audio_spectrum_db(buf, 1024u, db) == FC_OK, "fft golden: silence spectrum ok");
        for (k = 0; k <= 512u; k++) {
            if (db[k] != -120.0f) {
                all_floor = 0;
                break;
            }
        }
        CHECK(all_floor, "fft golden: silence -> all bins -120 dB");
        fc_audio_destroy(buf);
    }
}

/* ------------------------------------------------------------------ */
/* 3. Fade golden                                                      */
/* ------------------------------------------------------------------ */

static void check_fades(uint64_t fade_in, uint64_t fade_out, const char *msg)
{
    const uint64_t frames = 8u;
    fc_audio_buffer_t *buf = NULL;
    uint64_t i = 0;
    int ok = 1;

    CHECK(make_constant(44100u, 1u, FC_AUDIO_FMT_F32, frames, 1.0f, &buf) == FC_OK && buf != NULL,
          "fade golden: constant buffer created");
    if (buf == NULL) {
        return;
    }
    CHECK(fc_audio_apply_fades(buf, fade_in, fade_out) == FC_OK, "fade golden: apply succeeds");
    for (i = 0; i < frames; i++) {
        /* Documented formulas: in = min(1,(i+1)/fade_in), out =
         * min(1,(frames-i)/fade_out), absent ramp = 1. */
        double in_f = 1.0;
        double out_f = 1.0;
        double expected = 0.0;
        float got = sample_or_nan(buf, i, 0u);

        if (fade_in > 0u) {
            in_f = (double)(i + 1u) / (double)fade_in;
            if (in_f > 1.0) {
                in_f = 1.0;
            }
        }
        if (fade_out > 0u) {
            out_f = (double)(frames - i) / (double)fade_out;
            if (out_f > 1.0) {
                out_f = 1.0;
            }
        }
        expected = in_f * out_f;
        if (!(fabs((double)got - expected) <= 1e-6)) {
            printf("INFO: fade mismatch frame=%llu got=%.9g expected=%.9g\n",
                   (unsigned long long)i, (double)got, expected);
            ok = 0;
            break;
        }
    }
    CHECK(ok, msg);
    fc_audio_destroy(buf);
}

static void test_fade_golden(void)
{
    check_fades(4u, 0u, "fade golden: fade_in=4 -> [0.25,0.5,0.75,1,1,...]");
    check_fades(0u, 4u, "fade golden: fade_out=4 -> [...,1,0.75,0.5,0.25]");
}

/* ------------------------------------------------------------------ */
/* 4. Mix golden                                                       */
/* ------------------------------------------------------------------ */

static void test_mix_golden(void)
{
    fc_audio_buffer_t *dst = NULL;
    fc_audio_buffer_t *src = NULL;
    const uint64_t dst_frames = 512u;
    const uint64_t src_frames = 256u;
    const uint64_t offset = 100u;
    double max_err = 0.0;
    uint64_t f = 0;
    int ok = 1;

    CHECK(make_constant(44100u, 1u, FC_AUDIO_FMT_S16, dst_frames, 0.0f, &dst) == FC_OK &&
              dst != NULL,
          "mix golden: silence dst created");
    CHECK(make_sine(44100u, 1u, FC_AUDIO_FMT_S16, src_frames, 440.0, 1.0, &src) == FC_OK &&
              src != NULL,
          "mix golden: sine src created");
    if (dst == NULL || src == NULL) {
        fc_audio_destroy(dst);
        fc_audio_destroy(src);
        return;
    }
    CHECK(fc_audio_mix_into(dst, src, offset, 0.5f) == FC_OK, "mix golden: mix_into succeeds");
    for (f = 0; f < dst_frames; f++) {
        float got = sample_or_nan(dst, f, 0u);
        double expected = 0.0;
        double err = 0.0;

        if (f >= offset && f < offset + src_frames) {
            uint64_t s = f - offset;

            expected = 0.5 * sin(2.0 * FC_GOLDEN_PI * 440.0 * (double)s / 44100.0);
            err = fabs((double)got - expected);
            if (err > max_err) {
                max_err = err;
            }
            /* Quantized src + mix store: < 1 S16 LSB from ideal. */
            if (!(err <= 1.0 / 32768.0 + 1e-6)) {
                ok = 0;
            }
        } else if (got != 0.0f) {
            ok = 0;
        }
    }
    printf("INFO: mix golden max err vs 0.5*sine = %.3g (1 LSB = %.3g)\n", max_err,
           1.0 / 32768.0);
    CHECK(ok, "mix golden: samples == 0.5*sine in region, untouched outside");
    fc_audio_destroy(dst);
    fc_audio_destroy(src);
}

/* ------------------------------------------------------------------ */
/* 4b. Gain golden (chirp through a power-of-two gain)                 */
/* ------------------------------------------------------------------ */

static void test_gain_golden(void)
{
    static float pre[800];
    fc_audio_buffer_t *buf = NULL;
    uint64_t f = 0;
    int ok = 1;

    CHECK(make_chirp(8000u, 1u, FC_AUDIO_FMT_F32, 800u, 200.0, 800.0, 0.6, &buf) == FC_OK &&
              buf != NULL,
          "gain golden: chirp created");
    if (buf != NULL) {
        for (f = 0; f < 800u; f++) {
            pre[f] = sample_or_nan(buf, f, 0u);
        }
        CHECK(fc_audio_apply_gain(buf, 0.25f) == FC_OK, "gain golden: apply_gain 0.25 succeeds");
        for (f = 0; f < 800u; f++) {
            if (fabs((double)sample_or_nan(buf, f, 0u) - (double)pre[f] * 0.25) > 1e-6) {
                ok = 0;
                break;
            }
        }
        CHECK(ok, "gain golden: chirp samples scaled by exactly 0.25");
        fc_audio_destroy(buf);
    }
}

/* ------------------------------------------------------------------ */
/* 5. Resample golden                                                  */
/* ------------------------------------------------------------------ */

static void test_resample_golden(void)
{
    fc_audio_buffer_t *dc = NULL;
    fc_audio_buffer_t *sine = NULL;
    fc_audio_buffer_t *out = NULL;
    const fc_resample_method_t methods[2] = {FC_RESAMPLE_LINEAR, FC_RESAMPLE_SINC};
    const char *names[2] = {"linear", "sinc"};
    int m = 0;
    uint64_t f = 0;
    double max_err = 0.0;
    int ok = 1;
    long crossings = 0;
    int last_sign = 0;

    CHECK(make_constant(44100u, 1u, FC_AUDIO_FMT_S16, 4410u, 0.25f, &dc) == FC_OK && dc != NULL,
          "resample golden: DC source created");
    if (dc != NULL) {
        for (m = 0; m < 2; m++) {
            char msg[128];

            out = NULL;
            snprintf(msg, sizeof(msg), "resample golden: DC %s 44100->22050 succeeds", names[m]);
            CHECK(fc_audio_resample(dc, 22050u, methods[m], &out) == FC_OK && out != NULL, msg);
            if (out == NULL) {
                continue;
            }
            max_err = 0.0;
            ok = 1;
            for (f = 0; f < out->frames; f++) {
                double err = fabs((double)sample_or_nan(out, f, 0u) - 0.25);

                if (err > max_err) {
                    max_err = err;
                }
                if (!(err <= 1.0 / 32768.0 + 1e-9)) {
                    ok = 0;
                }
            }
            printf("INFO: resample DC %s frames=%llu max_err=%.3g\n", names[m],
                   (unsigned long long)out->frames, max_err);
            snprintf(msg, sizeof(msg), "resample golden: DC %s within 1 LSB of 0.25", names[m]);
            CHECK(out->frames == 2205u && out->sample_rate == 22050u &&
                      out->format == FC_AUDIO_FMT_S16 && ok,
                  msg);
            fc_audio_destroy(out);
            out = NULL;
        }
        fc_audio_destroy(dc);
        dc = NULL;
    }

    /* 440 Hz for 1 s, linear downsample: ~880 zero crossings. */
    CHECK(make_sine(44100u, 1u, FC_AUDIO_FMT_S16, 44100u, 440.0, 0.8, &sine) == FC_OK &&
              sine != NULL,
          "resample golden: sine source created");
    if (sine != NULL) {
        CHECK(fc_audio_resample(sine, 22050u, FC_RESAMPLE_LINEAR, &out) == FC_OK && out != NULL,
              "resample golden: sine linear 44100->22050 succeeds");
        if (out != NULL) {
            for (f = 0; f < out->frames; f++) {
                float v = sample_or_nan(out, f, 0u);
                int sign = (v > 0.0f) ? 1 : ((v < 0.0f) ? -1 : 0);

                if (sign != 0) {
                    if (last_sign != 0 && sign != last_sign) {
                        crossings++;
                    }
                    last_sign = sign;
                }
            }
            printf("INFO: resample sine 440Hz linear crossings=%ld expected 880+-6 frames=%llu\n",
                   crossings, (unsigned long long)out->frames);
            CHECK(out->frames == 22050u && crossings >= 874 && crossings <= 886,
                  "resample golden: sine zero-crossings 880+-6");
        }
        fc_audio_destroy(out);
        fc_audio_destroy(sine);
    }

    /* Sinc impulse: peak within +/-2 output frames of the exact centre.
     * Source impulse at frame 4410 maps to 4410 * 22050 / 44100 = 2205. */
    {
        fc_audio_buffer_t *imp = NULL;
        fc_audio_buffer_t *imp_out = NULL;
        uint64_t peak = 0;
        float peak_val = -1.0f;

        CHECK(make_constant(44100u, 1u, FC_AUDIO_FMT_F32, 8820u, 0.0f, &imp) == FC_OK &&
                  imp != NULL,
              "resample golden: impulse source created");
        if (imp != NULL) {
            CHECK(fc_audio_set_sample_f32(imp, 4410u, 0u, 1.0f) == FC_OK,
                  "resample golden: impulse set at frame 4410");
            CHECK(fc_audio_resample(imp, 22050u, FC_RESAMPLE_SINC, &imp_out) == FC_OK &&
                      imp_out != NULL,
                  "resample golden: impulse sinc succeeds");
            if (imp_out != NULL) {
                for (f = 0; f < imp_out->frames; f++) {
                    float a = fabsf(sample_or_nan(imp_out, f, 0u));

                    if (a > peak_val) {
                        peak_val = a;
                        peak = f;
                    }
                }
                printf("INFO: resample impulse sinc peak frame=%llu expected=2205\n",
                       (unsigned long long)peak);
                CHECK(imp_out->frames == 4410u && peak >= 2203u && peak <= 2207u,
                      "resample golden: sinc impulse peak within +/-2 frames of centre 2205");
            }
            fc_audio_destroy(imp_out);
            fc_audio_destroy(imp);
        }
    }
}

/* ------------------------------------------------------------------ */
/* 6. Pan golden                                                       */
/* ------------------------------------------------------------------ */

static void test_pan_golden(void)
{
    const float input = 0.8f;
    const double center_gain = sqrt(0.5); /* cos(pi/4), equal-power law. */
    fc_audio_buffer_t *buf = NULL;
    float vals[128];
    uint32_t lcg = 0x12345678u;
    double sum_in = 0.0;
    double sum_l = 0.0;
    double sum_r = 0.0;
    double max_err = 0.0;
    uint64_t f = 0;
    int ok = 1;

    /* pan = -1: hard left. */
    CHECK(make_constant(44100u, 2u, FC_AUDIO_FMT_F32, 64u, input, &buf) == FC_OK && buf != NULL,
          "pan golden: stereo constant created");
    if (buf != NULL) {
        CHECK(fc_audio_pan_stereo(buf, -1.0f) == FC_OK, "pan golden: pan=-1 succeeds");
        ok = 1;
        for (f = 0; f < buf->frames; f++) {
            if (fabs((double)sample_or_nan(buf, f, 0u) - (double)input) > 1e-6 ||
                fabs((double)sample_or_nan(buf, f, 1u)) > 1e-6) {
                ok = 0;
                break;
            }
        }
        CHECK(ok, "pan golden: pan=-1 left==input, right==0");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* pan = 0: both channels scaled by sqrt(1/2). */
    CHECK(make_constant(44100u, 2u, FC_AUDIO_FMT_F32, 64u, input, &buf) == FC_OK && buf != NULL,
          "pan golden: center buffer created");
    if (buf != NULL) {
        double expected = (double)input * center_gain;

        CHECK(fc_audio_pan_stereo(buf, 0.0f) == FC_OK, "pan golden: pan=0 succeeds");
        ok = 1;
        for (f = 0; f < buf->frames; f++) {
            if (fabs((double)sample_or_nan(buf, f, 0u) - expected) > 0.001 ||
                fabs((double)sample_or_nan(buf, f, 1u) - expected) > 0.001) {
                ok = 0;
                break;
            }
        }
        printf("INFO: pan golden center expected=%.9g\n", expected);
        CHECK(ok, "pan golden: pan=0 both == input*0.7071 +-0.001");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Deterministic LCG noise, identical channels: RMS ratio at pan=0. */
    for (f = 0; f < 128u; f++) {
        lcg = lcg * 1664525u + 1013904223u;
        vals[f] = (float)(((double)(lcg >> 8u) / 16777216.0) * 2.0 - 1.0);
        sum_in += (double)vals[f] * (double)vals[f];
    }
    CHECK(fc_audio_create(44100u, 2u, FC_AUDIO_FMT_F32, 128u, &buf) == FC_OK && buf != NULL,
          "pan golden: LCG stereo created");
    if (buf != NULL) {
        int st_ok = 1;

        for (f = 0; f < 128u; f++) {
            if (fc_audio_set_sample_f32(buf, f, 0u, vals[f]) != FC_OK ||
                fc_audio_set_sample_f32(buf, f, 1u, vals[f]) != FC_OK) {
                st_ok = 0;
                break;
            }
        }
        CHECK(st_ok, "pan golden: LCG stereo filled");
        CHECK(fc_audio_pan_stereo(buf, 0.0f) == FC_OK, "pan golden: LCG pan=0 succeeds");
        ok = 1;
        for (f = 0; f < 128u; f++) {
            double l = (double)sample_or_nan(buf, f, 0u);
            double r = (double)sample_or_nan(buf, f, 1u);
            double e = (double)vals[f] * center_gain;

            sum_l += l * l;
            sum_r += r * r;
            if (fabs(l - e) > max_err) {
                max_err = fabs(l - e);
            }
            if (fabs(r - e) > max_err) {
                max_err = fabs(r - e);
            }
            if (fabs(l - e) > 0.001 || fabs(r - e) > 0.001) {
                ok = 0;
            }
        }
        {
            double rms_in = sqrt(sum_in / 128.0);
            double rms_l = sqrt(sum_l / 128.0);
            double rms_r = sqrt(sum_r / 128.0);

            printf("INFO: pan golden LCG rms_in=%.6g rms_l=%.6g rms_r=%.6g max_err=%.3g\n",
                   rms_in, rms_l, rms_r, max_err);
            CHECK(ok && rms_in > 0.0 &&
                      fabs(rms_l / rms_in - center_gain) <= 0.001 &&
                      fabs(rms_r / rms_in - center_gain) <= 0.001,
                  "pan golden: LCG RMS ratio == 0.7071 +-0.001");
        }
        fc_audio_destroy(buf);
        buf = NULL;
    }

    /* Stereo sine at pan=0: channels equal, both scaled by cos(pi/4). */
    CHECK(make_sine(8000u, 2u, FC_AUDIO_FMT_F32, 800u, 440.0, 0.9, &buf) == FC_OK && buf != NULL,
          "pan golden: stereo sine created");
    if (buf != NULL) {
        double max_lr_diff = 0.0;
        double max_ratio_err = 0.0;
        size_t ratio_checks = 0;

        CHECK(fc_audio_pan_stereo(buf, 0.0f) == FC_OK, "pan golden: sine pan=0 succeeds");
        for (f = 0; f < buf->frames; f++) {
            double orig = 0.9 * sin(2.0 * FC_GOLDEN_PI * 440.0 * (double)f / 8000.0);
            double left = (double)sample_or_nan(buf, f, 0u);
            double right = (double)sample_or_nan(buf, f, 1u);
            double diff = fabs(left - right);

            if (diff > max_lr_diff) {
                max_lr_diff = diff;
            }
            if (fabs(orig) > 0.45) {
                double err = fabs(left / orig - center_gain);

                if (err > max_ratio_err) {
                    max_ratio_err = err;
                }
                ratio_checks++;
            }
        }
        printf("INFO: pan golden sine max_lr_diff=%.3g max_ratio_err=%.3g checks=%zu\n",
               max_lr_diff, max_ratio_err, ratio_checks);
        CHECK(max_lr_diff <= 1e-6, "pan golden: sine pan=0 channels equal");
        CHECK(ratio_checks > 0u && max_ratio_err <= 0.001,
              "pan golden: sine pan=0 scaled by 0.7071 +/- 0.001");
        fc_audio_destroy(buf);
        buf = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* 7. Conversion golden                                                */
/* ------------------------------------------------------------------ */

static void test_conversion_golden(void)
{
    static const int16_t s16_vals[5] = {16384, -32768, 0, 32767, -16384};
    static const uint8_t s24_expected[6] = {0x00, 0x00, 0x40, 0x00, 0x00, 0x80};
    fc_audio_buffer_t *s16 = NULL;
    fc_audio_buffer_t *f32 = NULL;
    fc_audio_buffer_t *src_f32 = NULL;
    fc_audio_buffer_t *s24 = NULL;
    uint64_t i = 0;
    int ok = 1;

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_S16, 5u, &s16) == FC_OK && s16 != NULL,
          "conversion golden: S16 source created");
    if (s16 != NULL) {
        for (i = 0; i < 5u; i++) {
            store_u16le(s16->data + (size_t)i * 2u, s16_vals[i]);
        }
        /* Exact float values: 16384/32768 = 0.5, -32768/32768 = -1, etc.
         * All are exactly representable binary fractions. */
        CHECK(sample_or_nan(s16, 0u, 0u) == 0.5f, "conversion golden: S16 16384 -> 0.5 exact");
        CHECK(sample_or_nan(s16, 1u, 0u) == -1.0f, "conversion golden: S16 -32768 -> -1 exact");
        CHECK(sample_or_nan(s16, 2u, 0u) == 0.0f, "conversion golden: S16 0 -> 0 exact");
        CHECK((double)sample_or_nan(s16, 3u, 0u) == 32767.0 / 32768.0,
              "conversion golden: S16 32767 -> 32767/32768 exact");
        CHECK(sample_or_nan(s16, 4u, 0u) == -0.5f, "conversion golden: S16 -16384 -> -0.5 exact");

        CHECK(fc_audio_convert(s16, FC_AUDIO_FMT_F32, &f32) == FC_OK && f32 != NULL,
              "conversion golden: S16->F32 succeeds");
        if (f32 != NULL) {
            ok = f32->format == FC_AUDIO_FMT_F32 && sample_or_nan(f32, 0u, 0u) == 0.5f &&
                 sample_or_nan(f32, 1u, 0u) == -1.0f && sample_or_nan(f32, 2u, 0u) == 0.0f &&
                 (double)sample_or_nan(f32, 3u, 0u) == 32767.0 / 32768.0 &&
                 sample_or_nan(f32, 4u, 0u) == -0.5f;
            CHECK(ok, "conversion golden: S16->F32 values exact");
        }
        fc_audio_destroy(f32);
        fc_audio_destroy(s16);
    }

    /* F32 0.5 -> S24 0x400000, -1.0 -> S24 0x800000 (LE packed). */
    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_F32, 2u, &src_f32) == FC_OK &&
              src_f32 != NULL,
          "conversion golden: F32 source created");
    if (src_f32 != NULL) {
        CHECK(fc_audio_set_sample_f32(src_f32, 0u, 0u, 0.5f) == FC_OK &&
                  fc_audio_set_sample_f32(src_f32, 1u, 0u, -1.0f) == FC_OK,
              "conversion golden: F32 source filled");
        CHECK(fc_audio_convert(src_f32, FC_AUDIO_FMT_S24, &s24) == FC_OK && s24 != NULL,
              "conversion golden: F32->S24 succeeds");
        if (s24 != NULL) {
            CHECK(s24->format == FC_AUDIO_FMT_S24 && s24->data_size == 6u &&
                      memcmp(s24->data, s24_expected, 6u) == 0,
                  "conversion golden: F32->S24 bytes {00,00,40,00,00,80}");
            CHECK(sample_or_nan(s24, 0u, 0u) == 0.5f && sample_or_nan(s24, 1u, 0u) == -1.0f,
                  "conversion golden: S24 readback 0.5/-1 exact");
        }
        fc_audio_destroy(s24);
        fc_audio_destroy(src_f32);
    }
}

/* ------------------------------------------------------------------ */
/* 8. Info golden                                                      */
/* ------------------------------------------------------------------ */

static void test_info_golden(void)
{
    static const fc_audio_format_t formats[5] = {FC_AUDIO_FMT_U8, FC_AUDIO_FMT_S16,
                                                 FC_AUDIO_FMT_S24, FC_AUDIO_FMT_S32,
                                                 FC_AUDIO_FMT_F32};
    static const int bits[5] = {8, 16, 24, 32, 32};
    fc_audio_buffer_t *buf = NULL;
    fc_audio_info_t info;
    size_t i = 0;
    int ok = 1;

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_S16, 44100u, &buf) == FC_OK && buf != NULL,
          "info golden: 44100-frame buffer created");
    if (buf != NULL) {
        memset(&info, 0, sizeof(info));
        CHECK(fc_audio_get_info(buf, &info) == FC_OK, "info golden: get_info succeeds");
        printf("INFO: info golden duration=%.15g\n", info.duration_seconds);
        CHECK(info.sample_rate == 44100u && info.frames == 44100u &&
                  info.format == FC_AUDIO_FMT_S16 && info.bits_per_sample == 16 &&
                  fabs(info.duration_seconds - 1.0) <= 1e-9,
              "info golden: 44100 frames @44100 -> duration 1.0, 16 bps");
        fc_audio_destroy(buf);
        buf = NULL;
    }

    for (i = 0; i < 5u; i++) {
        if (fc_audio_create(8000u, 1u, formats[i], 10u, &buf) != FC_OK || buf == NULL) {
            ok = 0;
            continue;
        }
        memset(&info, 0, sizeof(info));
        if (fc_audio_get_info(buf, &info) != FC_OK || info.bits_per_sample != bits[i] ||
            fc_audio_bits_per_sample(formats[i]) != bits[i]) {
            printf("INFO: info golden format %d bits got %d expected %d\n", (int)formats[i],
                   info.bits_per_sample, bits[i]);
            ok = 0;
        }
        fc_audio_destroy(buf);
        buf = NULL;
    }
    CHECK(ok, "info golden: bits_per_sample per format (8/16/24/32/32)");
}

/* ------------------------------------------------------------------ */
/* 9. FNV golden                                                       */
/* ------------------------------------------------------------------ */

/* Independent pattern: edge values first, then ((i*1031) % 40001) - 20000. */
static int16_t fnv_expected_sample(uint64_t i)
{
    int32_t v = 0;

    if (i == 0u) {
        return (int16_t)-32768;
    }
    if (i == 1u) {
        return (int16_t)32767;
    }
    if (i == 2u) {
        return (int16_t)0;
    }
    if (i == 3u) {
        return (int16_t)-1;
    }
    if (i == 4u) {
        return (int16_t)1;
    }
    v = (int32_t)(((uint64_t)i * 1031u) % 40001u) - 20000;
    return (int16_t)v;
}

static uint64_t fnv1a64(const uint8_t *data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i = 0;

    for (i = 0; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void test_fnv_golden(void)
{
    /* FNV-1a64 of the little-endian pattern above, computed independently
     * from the formula (not from any decoder output). */
    const uint64_t fnv_expected_constant = 0x31804f8764e25aa6ULL;
    static uint8_t expected_bytes[512u * 2u];
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t enc;
    uint64_t i = 0;
    uint64_t hash_expected = 0;
    uint64_t hash_decoded = 0;

    fc_buffer_init(&enc);
    for (i = 0; i < 512u; i++) {
        store_u16le(expected_bytes + (size_t)i * 2u, fnv_expected_sample(i));
    }
    hash_expected = fnv1a64(expected_bytes, sizeof(expected_bytes));
    printf("INFO: fnv golden independent-pattern hash = 0x%016llx\n",
           (unsigned long long)hash_expected);
    CHECK(hash_expected == fnv_expected_constant,
          "fnv golden: independent pattern hash == hardcoded constant");

    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_S16, 512u, &src) == FC_OK && src != NULL,
          "fnv golden: source created");
    if (src == NULL) {
        fc_buffer_free(&enc);
        return;
    }
    memcpy(src->data, expected_bytes, sizeof(expected_bytes));

    CHECK(fc_wav_encode(src, &enc) == FC_OK && enc.len > 0u, "fnv golden: wav encode succeeds");
    if (enc.len > 0u) {
        CHECK(fc_wav_decode(enc.data, enc.len, &dec) == FC_OK && dec != NULL,
              "fnv golden: wav decode succeeds");
    }
    if (dec != NULL) {
        hash_decoded = fnv1a64(dec->data, dec->data_size);
        printf("INFO: fnv golden wav-decoded hash = 0x%016llx\n",
               (unsigned long long)hash_decoded);
        CHECK(dec->data_size == sizeof(expected_bytes) &&
                  memcmp(dec->data, expected_bytes, sizeof(expected_bytes)) == 0,
              "fnv golden: decoded bytes == independent pattern");
        CHECK(hash_decoded == hash_expected && hash_decoded == fnv_expected_constant,
              "fnv golden: decoded hash == independent hash == hardcoded constant");
    }
    fc_audio_destroy(dec);
    fc_audio_destroy(src);
    fc_buffer_free(&enc);
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t now;

    fc_mem_get_stats(&base);

    test_wav_golden();
    test_fft_golden();
    test_fade_golden();
    test_mix_golden();
    test_gain_golden();
    test_resample_golden();
    test_pan_golden();
    test_conversion_golden();
    test_info_golden();
    test_fnv_golden();

    fc_mem_get_stats(&now);
    printf("INFO: fc_mem live baseline=%zu/%zu bytes now=%zu/%zu bytes\n", base.live_allocations,
           base.live_bytes, now.live_allocations, now.live_bytes);
    CHECK(now.live_allocations == base.live_allocations && now.live_bytes == base.live_bytes,
          "fc_mem live counters back to baseline (no leaks)");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    printf("%s\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
