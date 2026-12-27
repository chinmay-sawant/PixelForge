#include "framecore/fc_audio_ops.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include <stddef.h>

#include <math.h>
#include <stdint.h>

/*
 * fc_audio_resample (the other fc_audio_ops.h functions live in
 * fc_audio_ops.c).
 *
 * Everything runs in the float domain through
 * fc_audio_get_sample_f32()/fc_audio_set_sample_f32(): integers scale by
 * 2^(bits-1) on read (U8 biased at 128) and storing clamps to [-1, 1] for
 * every format including F32. The destination keeps the source format and
 * channel count and is created at the target rate.
 *
 * Mapping: destination frame i samples the source at
 *   pos = i * (double)src_rate / target_rate.
 *
 * Frame count: round(frames * target_rate / src_rate), half rounded up,
 * at least 1. Computed exactly as
 *   whole = frames / src_rate, rem = frames % src_rate
 *   out = whole * target_rate + (rem * target_rate + src_rate/2) / src_rate
 * which equals (frames * target_rate + src_rate/2) / src_rate without ever
 * forming frames * target_rate. Both products go through checked u64
 * helpers (fc_checked.h has no u64 entry points; these mirror its
 * size_t helpers at fixed 64-bit width) and report FC_ERR_OVERFLOW.
 *
 * Same-rate fast path: target == src rate is a bitwise clone via
 * fc_audio_clone() for either method -- no float round-trip, so formats
 * whose float conversion is lossy (U8, S24) and any exotic bit patterns
 * survive exactly, and huge buffers cost one memcpy instead of a
 * per-sample loop.
 *
 * LINEAR: p0 = floor(pos), frac = pos - p0; indices clamped to
 * [0, frames-1] (edge hold); out = a + (b - a) * frac.
 *
 * SINC: windowed sinc. cutoff = min(1, target/src) provides anti-aliasing
 * when downsampling. Support S = ceil(16 / cutoff) source samples each
 * side of pos (16/cutoff-radius Blackman window).
 *   weight(x) = cutoff * sinc(cutoff * x) * blackman(x / S),
 *   sinc(t) = sin(pi*t)/(pi*t) (1 at t=0),
 *   blackman(u) = 0.42 + 0.5*cos(pi*u) + 0.08*cos(2*pi*u), u in [-1, 1].
 * Taps run k = ceil(pos-S) .. floor(pos+S); sample indices clamp to
 * [0, frames-1] (edge hold, as linear) and the weights are renormalized
 * to sum 1 over those taps, so DC passes through exactly and edges do
 * not fade toward zero. Accumulation is in double; the store clamps.
 * No per-channel allocation: weights are recomputed per tap per channel.
 */

#if defined(__has_builtin)
#if __has_builtin(__builtin_add_overflow)
#define FC_HAS_BUILTIN_OVERFLOW 1
#endif
#endif

static fc_status_t fc_checked_add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
#if defined(FC_HAS_BUILTIN_OVERFLOW)
    if (__builtin_add_overflow(a, b, out)) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
#else
    if (a > UINT64_MAX - b) {
        return FC_ERR_OVERFLOW;
    }
    *out = a + b;
    return FC_OK;
#endif
}

static fc_status_t fc_checked_mul_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
#if defined(FC_HAS_BUILTIN_OVERFLOW)
    if (__builtin_mul_overflow(a, b, out)) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
#else
    if (a != 0 && b > UINT64_MAX / a) {
        return FC_ERR_OVERFLOW;
    }
    *out = a * b;
    return FC_OK;
#endif
}

static fc_status_t fc_resample_out_frames(uint64_t src_frames, uint32_t src_rate,
                                          uint32_t target_rate, uint64_t *out)
{
    uint64_t whole = src_frames / (uint64_t)src_rate;
    uint64_t rem = src_frames % (uint64_t)src_rate;
    uint64_t main_part = 0;
    uint64_t rem_num = 0;
    uint64_t rem_part = 0;
    fc_status_t status = fc_checked_mul_u64(whole, (uint64_t)target_rate, &main_part);
    if (status != FC_OK) {
        return status;
    }
    status = fc_checked_mul_u64(rem, (uint64_t)target_rate, &rem_num);
    if (status != FC_OK) {
        return status;
    }
    status = fc_checked_add_u64(rem_num, (uint64_t)(src_rate / 2u), &rem_num);
    if (status != FC_OK) {
        return status;
    }
    rem_part = rem_num / (uint64_t)src_rate;
    status = fc_checked_add_u64(main_part, rem_part, out);
    if (status != FC_OK) {
        return status;
    }
    if (*out == 0) {
        *out = 1;
    }
    return FC_OK;
}

static uint64_t fc_clamp_index(int64_t idx, uint64_t frames)
{
    if (idx < 0) {
        return 0;
    }
    if ((uint64_t)idx >= frames) {
        return frames - 1u;
    }
    return (uint64_t)idx;
}

static double fc_sinc(double x)
{
    const double pi = 3.14159265358979323846;
    double px = 0.0;
    if (x == 0.0) {
        return 1.0;
    }
    px = pi * x;
    return sin(px) / px;
}

static double fc_blackman(double u)
{
    const double pi = 3.14159265358979323846;
    return 0.42 + 0.5 * cos(pi * u) + 0.08 * cos(2.0 * pi * u);
}

static fc_status_t fc_resample_linear(const fc_audio_buffer_t *src, fc_audio_buffer_t *dst)
{
    double step = (double)src->sample_rate / (double)dst->sample_rate;
    for (uint64_t i = 0; i < dst->frames; i++) {
        double pos = (double)i * step;
        double p0_floor = floor(pos);
        int64_t p0_raw = (int64_t)p0_floor;
        double frac = pos - p0_floor;
        uint64_t p0 = fc_clamp_index(p0_raw, src->frames);
        uint64_t p1 = fc_clamp_index(p0_raw + 1, src->frames);
        for (uint32_t ch = 0; ch < src->channels; ch++) {
            float a = 0.0f;
            float b = 0.0f;
            double value = 0.0;
            fc_status_t status = fc_audio_get_sample_f32(src, p0, ch, &a);
            if (status != FC_OK) {
                return status;
            }
            status = fc_audio_get_sample_f32(src, p1, ch, &b);
            if (status != FC_OK) {
                return status;
            }
            value = (double)a + ((double)b - (double)a) * frac;
            status = fc_audio_set_sample_f32(dst, i, ch, (float)value);
            if (status != FC_OK) {
                return status;
            }
        }
    }
    return FC_OK;
}

static fc_status_t fc_resample_sinc(const fc_audio_buffer_t *src, fc_audio_buffer_t *dst)
{
    double ratio = (double)dst->sample_rate / (double)src->sample_rate;
    double cutoff = ratio < 1.0 ? ratio : 1.0;
    double support = ceil(16.0 / cutoff);
    double step = (double)src->sample_rate / (double)dst->sample_rate;
    for (uint64_t i = 0; i < dst->frames; i++) {
        double pos = (double)i * step;
        int64_t k_first = (int64_t)ceil(pos - support);
        int64_t k_last = (int64_t)floor(pos + support);
        for (uint32_t ch = 0; ch < src->channels; ch++) {
            double acc = 0.0;
            double wsum = 0.0;
            for (int64_t k = k_first; k <= k_last; k++) {
                double x = (double)k - pos;
                double w = cutoff * fc_sinc(cutoff * x) * fc_blackman(x / support);
                float sample = 0.0f;
                fc_status_t status =
                    fc_audio_get_sample_f32(src, fc_clamp_index(k, src->frames), ch, &sample);
                if (status != FC_OK) {
                    return status;
                }
                acc += w * (double)sample;
                wsum += w;
                if (k == k_last) {
                    break; /* avoid k++ overflow if k_last == INT64_MAX */
                }
            }
            {
                double value = (wsum != 0.0) ? acc / wsum : 0.0;
                fc_status_t status = fc_audio_set_sample_f32(dst, i, ch, (float)value);
                if (status != FC_OK) {
                    return status;
                }
            }
        }
    }
    return FC_OK;
}

fc_status_t fc_audio_resample(const fc_audio_buffer_t *src, uint32_t target_rate,
                              fc_resample_method_t method, fc_audio_buffer_t **out)
{
    uint64_t out_frames = 0;
    fc_audio_buffer_t *dst = NULL;
    fc_status_t status = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (src == NULL || src->data == NULL || src->frames == 0 || src->sample_rate == 0 ||
        src->sample_rate > FC_AUDIO_MAX_SAMPLE_RATE || src->channels == 0 ||
        src->channels > FC_AUDIO_MAX_CHANNELS || src->format == FC_AUDIO_FMT_UNKNOWN ||
        src->format > FC_AUDIO_FMT_F32 || target_rate == 0 ||
        target_rate > FC_AUDIO_MAX_SAMPLE_RATE ||
        (method != FC_RESAMPLE_LINEAR && method != FC_RESAMPLE_SINC)) {
        return FC_ERR_INVALID_ARG;
    }

    if (target_rate == src->sample_rate) {
        return fc_audio_clone(src, out);
    }

    status = fc_resample_out_frames(src->frames, src->sample_rate, target_rate, &out_frames);
    if (status != FC_OK) {
        return status;
    }
    status = fc_audio_create(target_rate, src->channels, src->format, out_frames, &dst);
    if (status != FC_OK) {
        return status;
    }

    if (method == FC_RESAMPLE_LINEAR) {
        status = fc_resample_linear(src, dst);
    } else {
        status = fc_resample_sinc(src, dst);
    }
    if (status != FC_OK) {
        fc_audio_destroy(dst);
        return status;
    }
    *out = dst;
    return FC_OK;
}
