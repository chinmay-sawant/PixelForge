#pragma once
#include <stdint.h>
#include "fc_error.h"
#include "fc_audio.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FC_RESAMPLE_LINEAR = 0,
    FC_RESAMPLE_SINC = 1
} fc_resample_method_t;

/* Output keeps the source format and channel count. Frame count is
   round(src_frames * target_rate / src_rate), at least 1 for empty input
   handling: an empty source yields FC_ERR_INVALID_ARG. */
fc_status_t fc_audio_resample(const fc_audio_buffer_t *src, uint32_t target_rate,
                              fc_resample_method_t method, fc_audio_buffer_t **out);
/* Adds src*gain into dst starting at dst_frame, in the float domain, clipped
   on store. Sample rates and channel counts must match. Overrun past the
   end of dst is clipped silently. */
fc_status_t fc_audio_mix_into(fc_audio_buffer_t *dst, const fc_audio_buffer_t *src,
                              uint64_t dst_frame, float gain);
fc_status_t fc_audio_apply_gain(fc_audio_buffer_t *buf, float gain);
fc_status_t fc_audio_set_channel_volume(fc_audio_buffer_t *buf, uint32_t channel,
                                        float volume);
/* Stereo only. pan in [-1, 1]: -1 is hard left, 1 is hard right.
   Constant-power law. */
fc_status_t fc_audio_pan_stereo(fc_audio_buffer_t *buf, float pan);
/* Linear ramps applied in place. fade_in_frames and fade_out_frames may be
   0. If they overlap, the effect is the composition of both ramps and the
   call still succeeds; each ramp is clamped to the buffer length. */
fc_status_t fc_audio_apply_fades(fc_audio_buffer_t *buf, uint64_t fade_in_frames,
                                 uint64_t fade_out_frames);

#ifdef __cplusplus
}
#endif
