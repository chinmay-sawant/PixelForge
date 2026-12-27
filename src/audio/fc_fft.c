#include "framecore/fc_fft.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include <stdint.h>

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"

#define FC_FFT_TWO_PI 6.28318530717958647692

static int fc_fft_is_power_of_two(size_t n)
{
    return n != 0u && (n & (n - 1u)) == 0u;
}

fc_status_t fc_fft(const fc_complex_t *in, fc_complex_t *out, size_t n, int inverse)
{
    size_t i = 0u;
    size_t len = 0u;
    double sign = 0.0;

    if (in == NULL || out == NULL || !fc_fft_is_power_of_two(n)) {
        return FC_ERR_INVALID_ARG;
    }

    if (n == 1u) {
        if (in != out) {
            out[0] = in[0];
        }
        return FC_OK;
    }

    if (in != out) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(out, in, n * sizeof(out[0]));
    }

    /* Bit-reversal permutation in place. */
    {
        size_t j = 0u;
        for (i = 1u; i < n; i++) {
            size_t bit = n >> 1u;
            fc_complex_t tmp;
            for (; (j & bit) != 0u; bit >>= 1u) {
                j ^= bit;
            }
            j ^= bit;
            if (i < j) {
                tmp = out[i];
                out[i] = out[j];
                out[j] = tmp;
            }
        }
    }

    /* Iterative radix-2 decimation-in-time butterflies in place. Twiddles
       are evaluated directly with cosf/sinf per (stage, j) so no recurrence
       drift accumulates. Forward uses exp(-2*pi*i/len*j); inverse uses the
       conjugate sign and is scaled by 1/n at the end. */
    sign = inverse != 0 ? 1.0 : -1.0;
    for (len = 2u; len <= n; len <<= 1u) {
        size_t half = len >> 1u;
        size_t base = 0u;
        for (base = 0u; base < n; base += len) {
            for (i = 0u; i < half; i++) {
                double angle = sign * FC_FFT_TWO_PI * (double)i / (double)len;
                float wr = cosf((float)angle);
                float wi = sinf((float)angle);
                fc_complex_t u = out[base + i];
                fc_complex_t v = out[base + i + half];
                fc_complex_t t;
                t.re = v.re * wr - v.im * wi;
                t.im = v.re * wi + v.im * wr;
                out[base + i].re = u.re + t.re;
                out[base + i].im = u.im + t.im;
                out[base + i + half].re = u.re - t.re;
                out[base + i + half].im = u.im - t.im;
            }
        }
        if (len > n / 2u) {
            break;
        }
    }

    if (inverse != 0) {
        float scale = 1.0f / (float)n;
        for (i = 0u; i < n; i++) {
            out[i].re *= scale;
            out[i].im *= scale;
        }
    }

    return FC_OK;
}

/* Window/scaling choices (documented per fc_fft.h):
 * - Periodic Hann window over the segment actually used:
 *   w[i] = 0.5 - 0.5*cos(2*pi*i/segment_len) with
 *   segment_len = min(frames, fft_size); the segment is zero-padded to
 *   fft_size afterwards. When the buffer fills fft_size this is exactly a
 *   periodic Hann of length fft_size (denominator fft_size, sum fft_size/2,
 *   so a sine of amplitude A gives |X_peak| ~= A*fft_size/4). Windowing the
 *   available segment (rather than only the rising edge of an fft_size-long
 *   window) keeps the peak at the signal frequency for short buffers.
 * - Level is |X[k]| / (fft_size/2) for every bin, including DC and Nyquist:
 *   no special-casing for their different coherent gain.
 * - dB = 20*log10(level), clamped below at -120 (silence -> -120). */
fc_status_t fc_audio_spectrum_db(const fc_audio_buffer_t *buf, size_t fft_size, float *out_db)
{
    fc_complex_t *spectrum = NULL;
    size_t bytes = 0u;
    size_t frames_to_use = 0u;
    size_t i = 0u;
    size_t k = 0u;
    fc_status_t status = FC_OK;

    if (buf == NULL || out_db == NULL || fft_size < 2u || !fc_fft_is_power_of_two(fft_size)) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->channels == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->frames > 0u && buf->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    status = fc_checked_mul_size(fft_size, sizeof(spectrum[0]), &bytes);
    if (status != FC_OK) {
        return status;
    }

    spectrum = (fc_complex_t *)fc_mem_alloc(NULL, bytes);
    if (spectrum == NULL) {
        return FC_ERR_OOM;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(spectrum, 0, bytes);

    frames_to_use = buf->frames < (uint64_t)fft_size ? (size_t)buf->frames : fft_size;

    for (i = 0u; i < frames_to_use; i++) {
        double mono = 0.0;
        uint32_t ch = 0u;
        float window = 0.0f;
        for (ch = 0u; ch < buf->channels; ch++) {
            float sample = 0.0f;
            status = fc_audio_get_sample_f32(buf, (uint64_t)i, ch, &sample);
            if (status != FC_OK) {
                goto done;
            }
            mono += (double)sample;
        }
        mono /= (double)buf->channels;
        window = 0.5f - 0.5f * cosf((float)(FC_FFT_TWO_PI * (double)i / (double)frames_to_use));
        spectrum[i].re = (float)(mono * (double)window);
        spectrum[i].im = 0.0f;
    }

    status = fc_fft(spectrum, spectrum, fft_size, 0);
    if (status != FC_OK) {
        goto done;
    }

    {
        float denom = (float)fft_size / 2.0f;
        for (k = 0u; k <= fft_size / 2u; k++) {
            float mag = sqrtf(spectrum[k].re * spectrum[k].re + spectrum[k].im * spectrum[k].im);
            float level = mag / denom;
            float db = level > 0.0f ? 20.0f * log10f(level) : -120.0f;
            if (!(db >= -120.0f)) {
                /* Also catches NaN, which compares false against >=. */
                db = -120.0f;
            }
            out_db[k] = db;
        }
    }

done:
    fc_mem_free(NULL, spectrum);
    return status;
}
