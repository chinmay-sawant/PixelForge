#include "framecore/fc_audio_ops.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include <stdint.h>

#include <math.h>
#include <stddef.h>

/*
 * All operations here work in the float domain through
 * fc_audio_get_sample_f32()/fc_audio_set_sample_f32(), so they work for
 * every sample format. Storing clamps to [-1, 1] in every format
 * (including F32), so gains above 1.0 saturate rather than overflow.
 * No operation allocates.
 *
 * Scale factors of exactly 1.0 skip the read/write round-trip for the
 * affected samples, so e.g. a gain of 1.0 is a bit-exact identity even
 * for formats whose float conversion is lossy (U8, S24).
 */

static int gain_is_valid(float gain)
{
    /* Negative gain is rejected here; it is NOT phase inversion. Callers
       wanting inversion can negate samples themselves, or use gain 0
       plus their own sign flip. NaN and infinities are rejected too. */
    return isfinite((double)gain) && gain >= 0.0f;
}

/* Scales one frame: dst sample = sample * scale, per channel in
   [first_channel, channels). Returns the first get/set error seen. */
static fc_status_t scale_frame(fc_audio_buffer_t *buf, uint64_t frame, uint32_t first_channel,
                               uint32_t channels, float scale)
{
    if (scale == 1.0f) {
        return FC_OK;
    }
    for (uint32_t ch = first_channel; ch < channels; ch++) {
        float sample = 0.0f;
        fc_status_t status = fc_audio_get_sample_f32(buf, frame, ch, &sample);
        if (status != FC_OK) {
            return status;
        }
        status = fc_audio_set_sample_f32(buf, frame, ch, sample * scale);
        if (status != FC_OK) {
            return status;
        }
    }
    return FC_OK;
}

fc_status_t fc_audio_apply_gain(fc_audio_buffer_t *buf, float gain)
{
    if (buf == NULL || !gain_is_valid(gain)) {
        return FC_ERR_INVALID_ARG;
    }
    if (gain == 1.0f) {
        return FC_OK;
    }
    for (uint64_t frame = 0; frame < buf->frames; frame++) {
        fc_status_t status = scale_frame(buf, frame, 0u, buf->channels, gain);
        if (status != FC_OK) {
            return status;
        }
    }
    return FC_OK;
}

fc_status_t fc_audio_set_channel_volume(fc_audio_buffer_t *buf, uint32_t channel, float volume)
{
    if (buf == NULL || !gain_is_valid(volume)) {
        return FC_ERR_INVALID_ARG;
    }
    if (channel >= buf->channels) {
        return FC_ERR_BOUNDS;
    }
    for (uint64_t frame = 0; frame < buf->frames; frame++) {
        fc_status_t status = scale_frame(buf, frame, channel, channel + 1u, volume);
        if (status != FC_OK) {
            return status;
        }
    }
    return FC_OK;
}

fc_status_t fc_audio_pan_stereo(fc_audio_buffer_t *buf, float pan)
{
    if (buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->channels != 2u) {
        return FC_ERR_INVALID_ARG;
    }
    if (!isfinite((double)pan) || pan < -1.0f || pan > 1.0f) {
        return FC_ERR_INVALID_ARG;
    }

    /*
     * Textbook equal-power (constant-power) pan law, no compensation:
     *   angle       = (pan + 1) * pi / 4
     *   left_gain   = cos(angle)
     *   right_gain  = sin(angle)
     *   left^2 + right^2 = 1 for every pan position.
     * Consequences callers/tests must expect: pan=-1 is hard left
     * (left x1.0, right x0), pan=1 is hard right (mirror), and center
     * pan=0 scales BOTH channels by cos(pi/4) = 0.70710678 (-3 dB per
     * channel). There is deliberately no +3 dB makeup at center.
     */
    const double pi = 3.14159265358979323846;
    double angle = ((double)pan + 1.0) * pi / 4.0;
    float left_gain = (float)cos(angle);
    float right_gain = (float)sin(angle);

    for (uint64_t frame = 0; frame < buf->frames; frame++) {
        fc_status_t status = scale_frame(buf, frame, 0u, 1u, left_gain);
        if (status != FC_OK) {
            return status;
        }
        status = scale_frame(buf, frame, 1u, 2u, right_gain);
        if (status != FC_OK) {
            return status;
        }
    }
    return FC_OK;
}

fc_status_t fc_audio_apply_fades(fc_audio_buffer_t *buf, uint64_t fade_in_frames,
                                 uint64_t fade_out_frames)
{
    if (buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    /*
     * Linear ramps, applied per frame to every channel. For 0-indexed
     * frame i in a buffer of `frames` frames:
     *   fade-in factor  = fade_in  > 0 ? min(1, (i + 1) / fade_in)  : 1
     *   fade-out factor = fade_out > 0 ? min(1, (frames - i) / fade_out) : 1
     *   scale           = fade-in factor * fade-out factor
     * So the first fade-in frame is 1/fade_in (not 0) and the last
     * fade-in frame reaches exactly 1.0; symmetrically the final frame
     * of a fade-out is 1/fade_out. A fade longer than the buffer never
     * reaches 1.0 anywhere -- that is intended, each ramp just clamps
     * via the min(1, ...) above. Overlapping fades compose by product.
     */
    for (uint64_t frame = 0; frame < buf->frames; frame++) {
        double in_factor = 1.0;
        double out_factor = 1.0;
        if (fade_in_frames > 0u) {
            in_factor = (double)(frame + 1u) / (double)fade_in_frames;
            if (in_factor > 1.0) {
                in_factor = 1.0;
            }
        }
        if (fade_out_frames > 0u) {
            out_factor = (double)(buf->frames - frame) / (double)fade_out_frames;
            if (out_factor > 1.0) {
                out_factor = 1.0;
            }
        }
        double scale = in_factor * out_factor;
        if (scale == 1.0) {
            continue;
        }
        fc_status_t status = scale_frame(buf, frame, 0u, buf->channels, (float)scale);
        if (status != FC_OK) {
            return status;
        }
    }
    return FC_OK;
}

fc_status_t fc_audio_mix_into(fc_audio_buffer_t *dst, const fc_audio_buffer_t *src,
                              uint64_t dst_frame, float gain)
{
    if (dst == NULL || src == NULL || !gain_is_valid(gain)) {
        return FC_ERR_INVALID_ARG;
    }
    if (dst->sample_rate != src->sample_rate || dst->channels != src->channels) {
        return FC_ERR_INVALID_ARG;
    }
    if (dst_frame >= dst->frames || src->frames == 0u) {
        return FC_OK; /* Overrun (or empty source) clips silently. */
    }

    uint64_t remaining = dst->frames - dst_frame;
    uint64_t count = src->frames < remaining ? src->frames : remaining;
    for (uint64_t f = 0; f < count; f++) {
        uint64_t target = dst_frame + f;
        for (uint32_t ch = 0; ch < dst->channels; ch++) {
            float dst_sample = 0.0f;
            float src_sample = 0.0f;
            fc_status_t status = fc_audio_get_sample_f32(dst, target, ch, &dst_sample);
            if (status != FC_OK) {
                return status;
            }
            status = fc_audio_get_sample_f32(src, f, ch, &src_sample);
            if (status != FC_OK) {
                return status;
            }
            status = fc_audio_set_sample_f32(dst, target, ch, dst_sample + gain * src_sample);
            if (status != FC_OK) {
                return status;
            }
        }
    }
    return FC_OK;
}
