/*
 * example_audio_pipeline: synthesize a tone and process it, or analyze
 * an existing WAV/FLAC file.
 *
 * Build (from the repo root, after building the library):
 *   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
 *   cmake --build build --parallel
 *   cc -O2 -Iinclude examples/example_audio_pipeline.c build/libframecore.a -lm -pthread -o /tmp/example_audio_pipeline
 * Run:
 *   /tmp/example_audio_pipeline
 *     Synthesizes 0.5s of 440 Hz stereo sine (S16, 44100 Hz), applies
 *     gain 0.5 and a 10 ms fade in/out, resamples to 22050 Hz linear,
 *     and writes tone_out.wav in the current directory.
 *   /tmp/example_audio_pipeline input.wav|input.flac
 *     Decodes the file (detected by magic bytes) and prints its info,
 *     RMS level, and the FFT spectrum peak.
 */
#include "framecore/fc_audio.h"
#include "framecore/fc_audio_ops.h"
#include "framecore/fc_error.h"
#include "framecore/fc_fft.h"
#include "framecore/fc_flac.h"
#include "framecore/fc_wav.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FFT_SIZE 4096u
#define PI_D 3.141592653589793

static fc_status_t synth_tone(fc_audio_buffer_t **out)
{
    const uint32_t rate = 44100u;
    const uint64_t frames = rate / 2u; /* 0.5s */
    fc_status_t status = fc_audio_create(rate, 2u, FC_AUDIO_FMT_S16, frames, out);
    if (status != FC_OK) {
        return status;
    }
    for (uint64_t f = 0; f < frames; f++) {
        float v = 0.8f * (float)sin(2.0 * PI_D * 440.0 * (double)f / (double)rate);
        for (uint32_t ch = 0; ch < 2u; ch++) {
            status = fc_audio_set_sample_f32(*out, f, ch, v);
            if (status != FC_OK) {
                return status;
            }
        }
    }
    return FC_OK;
}

static int run_synth(const char *out_path)
{
    fc_audio_buffer_t *buf = NULL;
    fc_audio_buffer_t *resampled = NULL;
    fc_audio_info_t info;
    fc_status_t status = synth_tone(&buf);
    if (status == FC_OK) {
        status = fc_audio_apply_gain(buf, 0.5f);
    }
    if (status == FC_OK) {
        /* 10 ms fades at 44100 Hz. */
        status = fc_audio_apply_fades(buf, 441u, 441u);
    }
    if (status == FC_OK) {
        status = fc_audio_resample(buf, 22050u, FC_RESAMPLE_LINEAR, &resampled);
    }
    fc_audio_destroy(buf);
    buf = resampled;
    if (status == FC_OK) {
        status = fc_audio_get_info(buf, &info);
    }
    if (status == FC_OK) {
        status = fc_wav_encode_file(buf, out_path);
    }
    if (status != FC_OK) {
        fprintf(stderr, "example_audio_pipeline: %s\n", fc_status_str(status));
        fc_audio_destroy(buf);
        return 1;
    }
    printf("example_audio_pipeline: wrote %s: rate=%u channels=%u frames=%llu "
           "format=%d duration=%.3fs\n",
           out_path, info.sample_rate, info.channels,
           (unsigned long long)info.frames, (int)info.format,
           info.duration_seconds);
    fc_audio_destroy(buf);
    return 0;
}

/* Detect WAV/FLAC by magic bytes (RIFF/WAVE or fLaC); if neither matches,
 * fall back to trying WAV then FLAC. */
static fc_status_t decode_audio(const char *path, fc_audio_buffer_t **out)
{
    uint8_t head[12] = {0};
    size_t n = 0;
    FILE *fp = fopen(path, "rb");
    if (fp != NULL) {
        n = fread(head, 1, sizeof(head), fp);
        fclose(fp);
    }
    if (n >= 4 && memcmp(head, "fLaC", 4) == 0) {
        return fc_flac_decode_file(path, out);
    }
    if (n >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WAVE", 4) == 0) {
        return fc_wav_decode_file(path, out);
    }
    fc_status_t status = fc_wav_decode_file(path, out);
    if (status != FC_OK) {
        status = fc_flac_decode_file(path, out);
    }
    return status;
}

static fc_status_t compute_rms(const fc_audio_buffer_t *buf, double *out_rms)
{
    fc_audio_info_t info;
    fc_status_t status = fc_audio_get_info(buf, &info);
    if (status != FC_OK) {
        return status;
    }
    double sum_sq = 0.0;
    uint64_t count = info.frames * info.channels;
    for (uint64_t f = 0; f < info.frames; f++) {
        for (uint32_t ch = 0; ch < info.channels; ch++) {
            float v = 0.0f;
            status = fc_audio_get_sample_f32(buf, f, ch, &v);
            if (status != FC_OK) {
                return status;
            }
            sum_sq += (double)v * (double)v;
        }
    }
    *out_rms = count > 0 ? sqrt(sum_sq / (double)count) : 0.0;
    return FC_OK;
}

static int run_analyze(const char *path)
{
    fc_audio_buffer_t *buf = NULL;
    fc_audio_info_t info;
    float *spectrum = NULL;
    double rms = 0.0;
    fc_status_t status = decode_audio(path, &buf);
    if (status == FC_OK) {
        status = fc_audio_get_info(buf, &info);
    }
    if (status == FC_OK) {
        status = compute_rms(buf, &rms);
    }
    if (status == FC_OK) {
        spectrum = (float *)malloc((FFT_SIZE / 2u + 1u) * sizeof(float));
        if (spectrum == NULL) {
            status = FC_ERR_OOM;
        } else {
            status = fc_audio_spectrum_db(buf, FFT_SIZE, spectrum);
        }
    }
    if (status != FC_OK) {
        fprintf(stderr, "example_audio_pipeline: '%s': %s\n", path,
                fc_status_str(status));
        free(spectrum);
        fc_audio_destroy(buf);
        return 1;
    }
    size_t peak_bin = 0;
    for (size_t k = 1; k <= FFT_SIZE / 2u; k++) {
        if (spectrum[k] > spectrum[peak_bin]) {
            peak_bin = k;
        }
    }
    double peak_hz = (double)peak_bin * (double)info.sample_rate / (double)FFT_SIZE;
    printf("example_audio_pipeline: %s: rate=%u channels=%u frames=%llu "
           "format=%d duration=%.3fs rms=%.6f\n",
           path, info.sample_rate, info.channels,
           (unsigned long long)info.frames, (int)info.format,
           info.duration_seconds, rms);
    printf("example_audio_pipeline: spectrum peak bin=%zu (%.1f dB) est=%.1f Hz "
           "(fft_size=%u)\n",
           peak_bin, (double)spectrum[peak_bin], peak_hz, FFT_SIZE);
    free(spectrum);
    fc_audio_destroy(buf);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [input.wav|input.flac]\n",
                argc > 0 ? argv[0] : "example_audio_pipeline");
        return 2;
    }
    if (argc == 2) {
        return run_analyze(argv[1]);
    }
    return run_synth("tone_out.wav");
}
