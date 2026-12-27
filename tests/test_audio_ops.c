#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_audio_ops.h"

#include <math.h>
#include <stdio.h>

/*
 * Conventions under test (also documented in src/audio/fc_audio_ops.c):
 *
 * Pan law: textbook equal-power, NO makeup gain.
 *   angle = (pan + 1) * pi / 4; left *= cos(angle); right *= sin(angle).
 *   pan=-1: left x1.0, right x0. pan=1: mirror. pan=0: both x0.70710678.
 *
 * Fade formula, frame i (0-indexed) of `frames` frames:
 *   fade-in  = fade_in  > 0 ? min(1, (i + 1) / fade_in)  : 1
 *   fade-out = fade_out > 0 ? min(1, (frames - i) / fade_out) : 1
 *   scale = fade-in * fade-out
 * First fade-in frame is 1/fade_in; last fade-out frame is 1/fade_out.
 */

static int failures = 0;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        failures++;
    }
}

static int near_f(float a, float b, float tol)
{
    return fabsf(a - b) <= tol;
}

static fc_audio_buffer_t *make_buf(uint32_t rate, uint32_t channels, fc_audio_format_t format,
                                   uint64_t frames)
{
    fc_audio_buffer_t *buf = NULL;
    if (fc_audio_create(rate, channels, format, frames, &buf) != FC_OK) {
        return NULL;
    }
    return buf;
}

static int fill_all(fc_audio_buffer_t *buf, float value)
{
    if (buf == NULL) {
        return 0;
    }
    for (uint64_t f = 0; f < buf->frames; f++) {
        for (uint32_t ch = 0; ch < buf->channels; ch++) {
            if (fc_audio_set_sample_f32(buf, f, ch, value) != FC_OK) {
                return 0;
            }
        }
    }
    return 1;
}

static float sample_at(const fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel)
{
    float value = 999.0f;
    if (buf == NULL || fc_audio_get_sample_f32(buf, frame, channel, &value) != FC_OK) {
        return 999.0f;
    }
    return value;
}

static int frames_match(const fc_audio_buffer_t *buf, const float *expected, uint64_t frames,
                        uint32_t channel, float tol)
{
    if (buf == NULL || buf->frames != frames) {
        return 0;
    }
    for (uint64_t f = 0; f < frames; f++) {
        if (!near_f(sample_at(buf, f, channel), expected[f], tol)) {
            return 0;
        }
    }
    return 1;
}

/* Independent re-derivation of the documented fade formula. */
static double fade_expected(uint64_t i, uint64_t frames, uint64_t fade_in, uint64_t fade_out)
{
    double in_factor = 1.0;
    double out_factor = 1.0;
    if (fade_in > 0u) {
        in_factor = (double)(i + 1u) / (double)fade_in;
        if (in_factor > 1.0) {
            in_factor = 1.0;
        }
    }
    if (fade_out > 0u) {
        out_factor = (double)(frames - i) / (double)fade_out;
        if (out_factor > 1.0) {
            out_factor = 1.0;
        }
    }
    return in_factor * out_factor;
}

int main(void)
{
    fc_mem_stats_t base = {0u, 0u, 0u, 0u, 0u, 0u};
    fc_mem_get_stats(&base);

    /* Runtime NaN/Inf (volatile divisor avoids compile-time FP warnings). */
    volatile float zero = 0.0f;
    float nan_value = zero / zero;
    float inf_value = 1.0f / zero;

    /* ---- apply_gain ---- */
    {
        fc_audio_buffer_t *buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        check(buf != NULL && fill_all(buf, 0.0f), "gain setup created");
        if (buf != NULL) {
            static const float in[4] = {0.8f, -0.4f, 0.2f, 0.0f};
            static const float half[4] = {0.4f, -0.2f, 0.1f, 0.0f};
            for (uint64_t f = 0; f < 4u; f++) {
                (void)fc_audio_set_sample_f32(buf, f, 0u, in[f]);
            }
            check(fc_audio_apply_gain(buf, 0.5f) == FC_OK && frames_match(buf, half, 4u, 0u, 1e-6f),
                  "gain 0.5 scales known values");
            check(fc_audio_apply_gain(buf, 0.0f) == FC_OK, "gain 0 runs");
            check(sample_at(buf, 0u, 0u) == 0.0f && sample_at(buf, 1u, 0u) == 0.0f &&
                      sample_at(buf, 2u, 0u) == 0.0f && sample_at(buf, 3u, 0u) == 0.0f,
                  "gain 0 -> exact silence");
        }
        fc_audio_destroy(buf);
    }
    {
        fc_audio_buffer_t *buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        if (buf != NULL) {
            (void)fc_audio_set_sample_f32(buf, 0u, 0u, 0.8f);
            (void)fc_audio_set_sample_f32(buf, 1u, 0u, -0.8f);
            check(fc_audio_apply_gain(buf, 2.0f) == FC_OK && sample_at(buf, 0u, 0u) == 1.0f &&
                      sample_at(buf, 1u, 0u) == -1.0f,
                  "gain 2 on +-0.8 clips to +-1.0 on store");
            (void)fc_audio_set_sample_f32(buf, 0u, 0u, 0.8f);
            check(fc_audio_apply_gain(buf, -1.0f) == FC_ERR_INVALID_ARG &&
                      sample_at(buf, 0u, 0u) == 0.8f,
                  "negative gain rejected (not phase inversion), buffer unchanged");
            check(fc_audio_apply_gain(buf, nan_value) == FC_ERR_INVALID_ARG &&
                      sample_at(buf, 0u, 0u) == 0.8f,
                  "NaN gain rejected, buffer unchanged");
            check(fc_audio_apply_gain(buf, inf_value) == FC_ERR_INVALID_ARG &&
                      sample_at(buf, 0u, 0u) == 0.8f,
                  "infinite gain rejected, buffer unchanged");
            check(fc_audio_apply_gain(NULL, 1.0f) == FC_ERR_INVALID_ARG, "gain NULL buf invalid");
        }
        fc_audio_destroy(buf);
    }
    {
        fc_audio_buffer_t *buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 0u);
        check(buf != NULL && fc_audio_apply_gain(buf, 0.5f) == FC_OK,
              "gain on empty buffer is ok no-op");
        check(buf != NULL && fc_audio_apply_gain(buf, -1.0f) == FC_ERR_INVALID_ARG,
              "negative gain rejected even on empty buffer");
        fc_audio_destroy(buf);
    }

    /* ---- set_channel_volume ---- */
    {
        fc_audio_buffer_t *buf = make_buf(44100u, 2u, FC_AUDIO_FMT_F32, 2u);
        check(buf != NULL && fill_all(buf, 0.0f), "channel volume setup created");
        if (buf != NULL) {
            for (uint64_t f = 0; f < 2u; f++) {
                (void)fc_audio_set_sample_f32(buf, f, 0u, 0.8f);
                (void)fc_audio_set_sample_f32(buf, f, 1u, -0.6f);
            }
            check(fc_audio_set_channel_volume(buf, 1u, 0.0f) == FC_OK &&
                      sample_at(buf, 0u, 1u) == 0.0f && sample_at(buf, 1u, 1u) == 0.0f &&
                      near_f(sample_at(buf, 0u, 0u), 0.8f, 1e-6f) &&
                      near_f(sample_at(buf, 1u, 0u), 0.8f, 1e-6f),
                  "channel 1 volume 0 silences right only");
            check(fc_audio_set_channel_volume(buf, 0u, 0.5f) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), 0.4f, 1e-6f) && sample_at(buf, 0u, 1u) == 0.0f,
                  "channel 0 volume 0.5 scales left only");
            check(fc_audio_set_channel_volume(buf, 2u, 1.0f) == FC_ERR_BOUNDS,
                  "channel == channels is bounds error");
            check(fc_audio_set_channel_volume(buf, 0u, -0.5f) == FC_ERR_INVALID_ARG &&
                      near_f(sample_at(buf, 0u, 0u), 0.4f, 1e-6f),
                  "negative volume rejected, buffer unchanged");
            check(fc_audio_set_channel_volume(buf, 0u, nan_value) == FC_ERR_INVALID_ARG,
                  "NaN volume rejected");
            check(fc_audio_set_channel_volume(NULL, 0u, 1.0f) == FC_ERR_INVALID_ARG,
                  "channel volume NULL buf invalid");
        }
        fc_audio_destroy(buf);
    }

    /* ---- pan_stereo ---- */
    {
        /* Distinct L/R values (0.8 / 0.6) so per-channel gains are visible. */
        fc_audio_buffer_t *buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 1u);
        check(buf != NULL, "pan setup created");
        if (buf != NULL) {
            (void)fc_audio_set_sample_f32(buf, 0u, 0u, 0.8f);
            (void)fc_audio_set_sample_f32(buf, 0u, 1u, 0.6f);
            check(fc_audio_pan_stereo(buf, -1.0f) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), 0.8f, 1e-6f) && sample_at(buf, 0u, 1u) == 0.0f,
                  "pan -1 hard left: left x1.0, right x0");
        }
        fc_audio_destroy(buf);
        buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 1u);
        if (buf != NULL) {
            (void)fc_audio_set_sample_f32(buf, 0u, 0u, 0.8f);
            (void)fc_audio_set_sample_f32(buf, 0u, 1u, 0.6f);
            check(fc_audio_pan_stereo(buf, 1.0f) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), 0.0f, 1e-4f) &&
                      near_f(sample_at(buf, 0u, 1u), 0.6f, 1e-6f),
                  "pan 1 hard right: left x0, right x1.0");
        }
        fc_audio_destroy(buf);
        buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 1u);
        if (buf != NULL) {
            (void)fc_audio_set_sample_f32(buf, 0u, 0u, 0.8f);
            (void)fc_audio_set_sample_f32(buf, 0u, 1u, 0.6f);
            /* Center: no makeup gain, both channels x cos(pi/4). */
            check(fc_audio_pan_stereo(buf, 0.0f) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), 0.8f * 0.70710678f, 1e-4f) &&
                      near_f(sample_at(buf, 0u, 1u), 0.6f * 0.70710678f, 1e-4f),
                  "pan 0 center: both x0.70710678 (no compensation)");
        }
        fc_audio_destroy(buf);
        buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 1u);
        if (buf != NULL) {
            (void)fc_audio_set_sample_f32(buf, 0u, 0u, 1.0f);
            (void)fc_audio_set_sample_f32(buf, 0u, 1u, 1.0f);
            double angle = (-0.5 + 1.0) * 3.14159265358979323846 / 4.0;
            float want_l = (float)(cos(angle) * 1.0);
            float want_r = (float)(sin(angle) * 1.0);
            check(fc_audio_pan_stereo(buf, -0.5f) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), want_l, 1e-4f) &&
                      near_f(sample_at(buf, 0u, 1u), want_r, 1e-4f),
                  "pan -0.5 matches cos/sin equal-power law");
            check(fc_audio_pan_stereo(buf, 1.5f) == FC_ERR_INVALID_ARG, "pan 1.5 rejected");
            check(fc_audio_pan_stereo(buf, -1.5f) == FC_ERR_INVALID_ARG, "pan -1.5 rejected");
            check(fc_audio_pan_stereo(buf, nan_value) == FC_ERR_INVALID_ARG, "pan NaN rejected");
        }
        fc_audio_destroy(buf);
        check(fc_audio_pan_stereo(NULL, 0.0f) == FC_ERR_INVALID_ARG, "pan NULL buf invalid");

        fc_audio_buffer_t *mono = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 1u);
        check(mono != NULL && fc_audio_pan_stereo(mono, 0.0f) == FC_ERR_INVALID_ARG,
              "pan on mono rejected");
        fc_audio_destroy(mono);
        fc_audio_buffer_t *tri = make_buf(48000u, 3u, FC_AUDIO_FMT_F32, 1u);
        check(tri != NULL && fc_audio_pan_stereo(tri, 0.0f) == FC_ERR_INVALID_ARG,
              "pan on 3 channels rejected");
        fc_audio_destroy(tri);
        fc_audio_buffer_t *empty = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 0u);
        check(empty != NULL && fc_audio_pan_stereo(empty, 0.0f) == FC_OK,
              "pan on empty stereo buffer ok no-op");
        fc_audio_destroy(empty);
    }

    /* ---- apply_fades ---- */
    {
        fc_audio_buffer_t *buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 8u);
        check(buf != NULL && fill_all(buf, 1.0f), "fade-in setup created");
        if (buf != NULL) {
            static const float expected[8] = {0.25f, 0.5f, 0.75f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
            check(fc_audio_apply_fades(buf, 4u, 0u) == FC_OK &&
                      frames_match(buf, expected, 8u, 0u, 1e-6f),
                  "fade-in 4 on constant 1.0: [0.25,0.5,0.75,1,1,...]");
        }
        fc_audio_destroy(buf);

        buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 8u);
        if (buf != NULL) {
            (void)fill_all(buf, 1.0f);
            static const float expected[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.75f, 0.5f, 0.25f};
            check(fc_audio_apply_fades(buf, 0u, 4u) == FC_OK &&
                      frames_match(buf, expected, 8u, 0u, 1e-6f),
                  "fade-out 4 tail: [...,1,0.75,0.5,0.25]");
        }
        fc_audio_destroy(buf);

        /* Overlapping fades that are both < 1 on the same frames. */
        buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        if (buf != NULL) {
            (void)fill_all(buf, 1.0f);
            static const float expected[4] = {0.25f, 0.375f, 0.375f, 0.25f};
            int ok = fc_audio_apply_fades(buf, 4u, 4u) == FC_OK &&
                     frames_match(buf, expected, 4u, 0u, 1e-6f);
            for (uint64_t f = 0; f < 4u && ok; f++) {
                ok = near_f(sample_at(buf, f, 0u), (float)fade_expected(f, 4u, 4u, 4u), 1e-6f);
            }
            check(ok, "overlapping fades compose as product (0.5*0.75=0.375 etc.)");
        }
        fc_audio_destroy(buf);

        /* Generalized: every frame matches the formula re-derived above. */
        buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 16u);
        if (buf != NULL) {
            (void)fill_all(buf, 0.9f);
            int ok = fc_audio_apply_fades(buf, 5u, 7u) == FC_OK;
            for (uint64_t f = 0; f < 16u && ok; f++) {
                float want = (float)(0.9 * fade_expected(f, 16u, 5u, 7u));
                ok = near_f(sample_at(buf, f, 0u), want, 1e-6f);
            }
            check(ok, "fade-in 5 + fade-out 7 on 16 frames matches formula per frame");
        }
        fc_audio_destroy(buf);

        /* Fades longer than the buffer never reach 1.0. */
        buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        if (buf != NULL) {
            (void)fill_all(buf, 1.0f);
            static const float expected_in[4] = {0.1f, 0.2f, 0.3f, 0.4f};
            check(fc_audio_apply_fades(buf, 10u, 0u) == FC_OK &&
                      frames_match(buf, expected_in, 4u, 0u, 1e-6f),
                  "fade-in 10 on 4 frames: [0.1,0.2,0.3,0.4], never reaches 1");
        }
        fc_audio_destroy(buf);
        buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        if (buf != NULL) {
            (void)fill_all(buf, 1.0f);
            static const float expected_out[4] = {0.4f, 0.3f, 0.2f, 0.1f};
            check(fc_audio_apply_fades(buf, 0u, 10u) == FC_OK &&
                      frames_match(buf, expected_out, 4u, 0u, 1e-6f),
                  "fade-out 10 on 4 frames: [0.4,0.3,0.2,0.1]");
        }
        fc_audio_destroy(buf);

        /* Both zero: no-op. Zero fades on empty: ok. */
        buf = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        if (buf != NULL) {
            (void)fill_all(buf, 0.7f);
            check(fc_audio_apply_fades(buf, 0u, 0u) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), 0.7f, 1e-6f) &&
                      near_f(sample_at(buf, 1u, 0u), 0.7f, 1e-6f),
                  "fade 0/0 is a no-op");
        }
        fc_audio_destroy(buf);
        buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 0u);
        check(buf != NULL && fc_audio_apply_fades(buf, 4u, 4u) == FC_OK,
              "fades on empty buffer ok no-op");
        fc_audio_destroy(buf);
        check(fc_audio_apply_fades(NULL, 1u, 1u) == FC_ERR_INVALID_ARG, "fades NULL buf invalid");

        /* All channels get the same per-frame scale. */
        buf = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 2u);
        if (buf != NULL) {
            for (uint64_t f = 0; f < 2u; f++) {
                (void)fc_audio_set_sample_f32(buf, f, 0u, 0.8f);
                (void)fc_audio_set_sample_f32(buf, f, 1u, -0.4f);
            }
            check(fc_audio_apply_fades(buf, 2u, 0u) == FC_OK &&
                      near_f(sample_at(buf, 0u, 0u), 0.4f, 1e-6f) &&
                      near_f(sample_at(buf, 0u, 1u), -0.2f, 1e-6f) &&
                      near_f(sample_at(buf, 1u, 0u), 0.8f, 1e-6f) &&
                      near_f(sample_at(buf, 1u, 1u), -0.4f, 1e-6f),
                  "fade applies to every channel");
        }
        fc_audio_destroy(buf);
    }

    /* ---- mix_into ---- */
    {
        fc_audio_buffer_t *dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 8u);
        fc_audio_buffer_t *src = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        check(dst != NULL && src != NULL && fill_all(dst, 0.0f) && fill_all(src, 0.5f),
              "mix setup created");
        if (dst != NULL && src != NULL) {
            static const float expected[8] = {0.0f, 0.0f, 0.25f, 0.25f, 0.25f, 0.25f, 0.0f, 0.0f};
            check(fc_audio_mix_into(dst, src, 2u, 0.5f) == FC_OK &&
                      frames_match(dst, expected, 8u, 0u, 1e-6f),
                  "mix src 0.5 gain 0.5 at offset 2 -> 0.25 region");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);

        /* Clipping in both polarities. */
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        src = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        if (dst != NULL && src != NULL) {
            (void)fc_audio_set_sample_f32(dst, 0u, 0u, 0.8f);
            (void)fc_audio_set_sample_f32(dst, 1u, 0u, -0.8f);
            (void)fill_all(src, 0.8f);
            (void)fc_audio_set_sample_f32(src, 1u, 0u, -0.8f);
            check(fc_audio_mix_into(dst, src, 0u, 1.0f) == FC_OK &&
                      sample_at(dst, 0u, 0u) == 1.0f && sample_at(dst, 1u, 0u) == -1.0f,
                  "mix clips at +-1.0 on store");
            check(fc_audio_mix_into(dst, src, 0u, 0.0f) == FC_OK && sample_at(dst, 0u, 0u) == 1.0f,
                  "mix gain 0 leaves dst unchanged");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);

        /* Partial overrun clipped silently; fully past end is ok no-op. */
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        src = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        if (dst != NULL && src != NULL) {
            (void)fill_all(dst, 0.0f);
            (void)fill_all(src, 0.5f);
            static const float expected[4] = {0.0f, 0.0f, 0.5f, 0.5f};
            check(fc_audio_mix_into(dst, src, 2u, 1.0f) == FC_OK &&
                      frames_match(dst, expected, 4u, 0u, 1e-6f),
                  "mix partial overrun clipped to dst end");
            check(fc_audio_mix_into(dst, src, 4u, 1.0f) == FC_OK &&
                      frames_match(dst, expected, 4u, 0u, 1e-6f),
                  "mix at dst end is ok no-op");
            check(fc_audio_mix_into(dst, src, 1000u, 1.0f) == FC_OK &&
                      frames_match(dst, expected, 4u, 0u, 1e-6f),
                  "mix past dst end is ok no-op");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);

        /* Validation: mismatched rate/channels, bad gain, NULLs. */
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        src = make_buf(44100u, 1u, FC_AUDIO_FMT_F32, 2u);
        if (dst != NULL && src != NULL) {
            (void)fill_all(dst, 0.3f);
            (void)fill_all(src, 0.5f);
            check(fc_audio_mix_into(dst, src, 0u, 1.0f) == FC_ERR_INVALID_ARG &&
                      near_f(sample_at(dst, 0u, 0u), 0.3f, 1e-6f),
                  "mix mismatched sample rate rejected, dst unchanged");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        src = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 2u);
        if (dst != NULL && src != NULL) {
            (void)fill_all(dst, 0.3f);
            check(fc_audio_mix_into(dst, src, 0u, 1.0f) == FC_ERR_INVALID_ARG &&
                      near_f(sample_at(dst, 0u, 0u), 0.3f, 1e-6f),
                  "mix mismatched channels rejected, dst unchanged");
            check(fc_audio_mix_into(dst, src, 0u, -1.0f) == FC_ERR_INVALID_ARG,
                  "mix negative gain rejected");
            check(fc_audio_mix_into(dst, src, 0u, nan_value) == FC_ERR_INVALID_ARG,
                  "mix NaN gain rejected");
            check(fc_audio_mix_into(NULL, src, 0u, 1.0f) == FC_ERR_INVALID_ARG,
                  "mix NULL dst invalid");
            check(fc_audio_mix_into(dst, NULL, 0u, 1.0f) == FC_ERR_INVALID_ARG,
                  "mix NULL src invalid");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);

        /* Stereo mix keeps channels independent. */
        dst = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 1u);
        src = make_buf(48000u, 2u, FC_AUDIO_FMT_F32, 1u);
        if (dst != NULL && src != NULL) {
            (void)fc_audio_set_sample_f32(dst, 0u, 0u, 0.1f);
            (void)fc_audio_set_sample_f32(dst, 0u, 1u, -0.2f);
            (void)fc_audio_set_sample_f32(src, 0u, 0u, 0.4f);
            (void)fc_audio_set_sample_f32(src, 0u, 1u, 0.5f);
            check(fc_audio_mix_into(dst, src, 0u, 0.5f) == FC_OK &&
                      near_f(sample_at(dst, 0u, 0u), 0.3f, 1e-6f) &&
                      near_f(sample_at(dst, 0u, 1u), 0.05f, 1e-6f),
                  "stereo mix adds per channel");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);

        /* Empty src / empty dst: ok no-op. */
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        src = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 0u);
        check(dst != NULL && src != NULL && fc_audio_mix_into(dst, src, 0u, 1.0f) == FC_OK,
              "mix empty src ok no-op");
        fc_audio_destroy(dst);
        fc_audio_destroy(src);
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 0u);
        src = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 2u);
        check(dst != NULL && src != NULL && fc_audio_mix_into(dst, src, 0u, 1.0f) == FC_OK,
              "mix into empty dst ok no-op");
        fc_audio_destroy(dst);
        fc_audio_destroy(src);
    }

    /* ---- cross-format mix ---- */
    {
        /* dst S16, src F32: 0.5 * 0.5 = 0.25, within 1 LSB (1/32768). */
        fc_audio_buffer_t *dst = make_buf(48000u, 1u, FC_AUDIO_FMT_S16, 4u);
        fc_audio_buffer_t *src = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        check(dst != NULL && src != NULL && fill_all(dst, 0.0f) && fill_all(src, 0.5f),
              "cross-format setup created");
        if (dst != NULL && src != NULL) {
            float tol = 1.5f / 32768.0f;
            check(fc_audio_mix_into(dst, src, 1u, 0.5f) == FC_OK &&
                      near_f(sample_at(dst, 0u, 0u), 0.0f, tol) &&
                      near_f(sample_at(dst, 1u, 0u), 0.25f, tol) &&
                      near_f(sample_at(dst, 2u, 0u), 0.25f, tol) &&
                      near_f(sample_at(dst, 3u, 0u), 0.25f, tol),
                  "mix dst S16 src F32 within 1 LSB");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);

        /* dst F32, src S16: same values in the other direction. */
        dst = make_buf(48000u, 1u, FC_AUDIO_FMT_F32, 4u);
        src = make_buf(48000u, 1u, FC_AUDIO_FMT_S16, 4u);
        if (dst != NULL && src != NULL) {
            (void)fill_all(dst, 0.0f);
            (void)fill_all(src, 0.5f);
            check(fc_audio_mix_into(dst, src, 1u, 0.5f) == FC_OK &&
                      near_f(sample_at(dst, 0u, 0u), 0.0f, 1e-6f) &&
                      near_f(sample_at(dst, 1u, 0u), 0.25f, 1e-6f) &&
                      near_f(sample_at(dst, 3u, 0u), 0.25f, 1e-6f),
                  "mix dst F32 src S16 within 1 LSB");
        }
        fc_audio_destroy(dst);
        fc_audio_destroy(src);
    }

    /* ---- leak check (ops must not allocate) ---- */
    {
        fc_mem_stats_t now = {0u, 0u, 0u, 0u, 0u, 0u};
        fc_mem_get_stats(&now);
        check(now.live_allocations == base.live_allocations && now.live_bytes == base.live_bytes,
              "no leaks (live allocations/bytes back to baseline)");
        if (now.live_allocations != base.live_allocations || now.live_bytes != base.live_bytes) {
            printf("  baseline live=%zu bytes=%zu, now live=%zu bytes=%zu\n", base.live_allocations,
                   base.live_bytes, now.live_allocations, now.live_bytes);
        }
    }

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
