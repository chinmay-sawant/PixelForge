#pragma once
#include <stddef.h>
#include "fc_error.h"
#include "fc_audio.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float re;
    float im;
} fc_complex_t;

/* Iterative radix-2 FFT. n must be a power of two (>= 1). inverse != 0
   applies the inverse transform scaled by 1/n. in and out may alias only
   when they are the same array; otherwise both must hold n elements. */
fc_status_t fc_fft(const fc_complex_t *in, fc_complex_t *out, size_t n, int inverse);
/* Mono downmix of buf, first fft_size frames (zero-padded if shorter),
   Hann window, magnitude spectrum in dB relative to full scale:
   out_db[k] = 20*log10(|X[k]| / (fft_size/2)), clamped to >= -120.
   Writes fft_size/2 + 1 values. fft_size must be a power of two >= 2. */
fc_status_t fc_audio_spectrum_db(const fc_audio_buffer_t *buf, size_t fft_size,
                                 float *out_db);

#ifdef __cplusplus
}
#endif
