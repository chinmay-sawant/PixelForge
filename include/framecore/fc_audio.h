#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

#define FC_AUDIO_MAX_CHANNELS 64u
#define FC_AUDIO_MAX_SAMPLE_RATE 768000u
#define FC_AUDIO_MAX_FRAMES (256ull * 1024ull * 1024ull)

typedef enum {
    FC_AUDIO_FMT_UNKNOWN = 0,
    FC_AUDIO_FMT_U8,
    FC_AUDIO_FMT_S16,
    FC_AUDIO_FMT_S24, /* packed 24-bit little-endian, 3 bytes per sample */
    FC_AUDIO_FMT_S32,
    FC_AUDIO_FMT_F32
} fc_audio_format_t;

typedef struct {
    uint32_t sample_rate;
    uint32_t channels;
    uint64_t frames; /* samples per channel */
    fc_audio_format_t format;
    uint8_t *data;
    size_t data_size; /* frames * channels * bytes_per_sample */
} fc_audio_buffer_t;

typedef struct {
    uint32_t sample_rate;
    uint32_t channels;
    uint64_t frames;
    fc_audio_format_t format;
    int bits_per_sample;
    double duration_seconds;
} fc_audio_info_t;

typedef struct {
    char title[128];
    char artist[128];
    char album[128];
    char comment[256];
    uint32_t year;
} fc_audio_metadata_t;

size_t fc_audio_bytes_per_sample(fc_audio_format_t format);
int fc_audio_bits_per_sample(fc_audio_format_t format);
void fc_audio_metadata_init(fc_audio_metadata_t *meta);
fc_status_t fc_audio_create(uint32_t sample_rate, uint32_t channels,
                            fc_audio_format_t format, uint64_t frames,
                            fc_audio_buffer_t **out);
void fc_audio_destroy(fc_audio_buffer_t *buf); /* NULL-safe */
fc_status_t fc_audio_clone(const fc_audio_buffer_t *src, fc_audio_buffer_t **out);
fc_status_t fc_audio_get_info(const fc_audio_buffer_t *buf, fc_audio_info_t *out);
/* Float sample access in [-1, 1] range semantics: integers scale to that
   range (U8 is unsigned biased at 128). Setting clamps to [-1, 1] for every
   format including F32. Out-of-range frame/channel returns FC_ERR_BOUNDS. */
fc_status_t fc_audio_get_sample_f32(const fc_audio_buffer_t *buf, uint64_t frame,
                                    uint32_t channel, float *out);
fc_status_t fc_audio_set_sample_f32(fc_audio_buffer_t *buf, uint64_t frame,
                                    uint32_t channel, float value);
fc_status_t fc_audio_convert(const fc_audio_buffer_t *src, fc_audio_format_t format,
                             fc_audio_buffer_t **out);

#ifdef __cplusplus
}
#endif
