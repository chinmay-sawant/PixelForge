#include "fc_k_dct.h"

#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) &&          \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))

#include <arm_neon.h>

#define FC_K_USE_FLOAT_TABLES 1
#include "fc_k_dct_tables.h"

/* Two float32x4 lanes halves (columns 0..3 and 4..7), mirroring the
   SSE2 kernel's order: accumulate over x/y/u/v ascending, vmulq then
   vaddq (no FMA contraction assumption). Compile-only on x86 hosts. */

void fc_k_fdct8x8_neon(const float *src64, float *dst64)
{
    float tmp[64];
    int x;
    int y;
    int v;

    for (y = 0; y < 8; ++y) {
        float32x4_t acc0 = vdupq_n_f32(0.0f);
        float32x4_t acc1 = vdupq_n_f32(0.0f);
        for (x = 0; x < 8; ++x) {
            const float32x4_t b = vdupq_n_f32(src64[y * 8 + x]);
            acc0 = vaddq_f32(acc0, vmulq_f32(b, vld1q_f32(&fc_k_ct_t[x][0])));
            acc1 = vaddq_f32(acc1, vmulq_f32(b, vld1q_f32(&fc_k_ct_t[x][4])));
        }
        vst1q_f32(&tmp[y * 8], acc0);
        vst1q_f32(&tmp[y * 8 + 4], acc1);
    }
    for (v = 0; v < 8; ++v) {
        float32x4_t acc0 = vdupq_n_f32(0.0f);
        float32x4_t acc1 = vdupq_n_f32(0.0f);
        for (y = 0; y < 8; ++y) {
            const float32x4_t b = vdupq_n_f32(fc_k_ct[v][y]);
            acc0 = vaddq_f32(acc0, vmulq_f32(vld1q_f32(&tmp[y * 8]), b));
            acc1 = vaddq_f32(acc1, vmulq_f32(vld1q_f32(&tmp[y * 8 + 4]), b));
        }
        vst1q_f32(&dst64[v * 8], vmulq_f32(acc0, vld1q_f32(&fc_k_fdct_scale[v][0])));
        vst1q_f32(&dst64[v * 8 + 4], vmulq_f32(acc1, vld1q_f32(&fc_k_fdct_scale[v][4])));
    }
}

void fc_k_idct8x8_neon(const float *src64, float *dst64)
{
    float tmp[64];
    int u;
    int v;
    int y;

    for (v = 0; v < 8; ++v) {
        float32x4_t acc0 = vdupq_n_f32(0.0f);
        float32x4_t acc1 = vdupq_n_f32(0.0f);
        for (u = 0; u < 8; ++u) {
            const float32x4_t b = vdupq_n_f32(src64[v * 8 + u] * fc_k_cos_factor[u]);
            acc0 = vaddq_f32(acc0, vmulq_f32(b, vld1q_f32(&fc_k_ct[u][0])));
            acc1 = vaddq_f32(acc1, vmulq_f32(b, vld1q_f32(&fc_k_ct[u][4])));
        }
        vst1q_f32(&tmp[v * 8], acc0);
        vst1q_f32(&tmp[v * 8 + 4], acc1);
    }
    for (y = 0; y < 8; ++y) {
        float32x4_t acc0 = vdupq_n_f32(0.0f);
        float32x4_t acc1 = vdupq_n_f32(0.0f);
        const float32x4_t quarter = vdupq_n_f32(0.25f);
        for (v = 0; v < 8; ++v) {
            const float32x4_t b = vdupq_n_f32(fc_k_idct_col[v][y]);
            acc0 = vaddq_f32(acc0, vmulq_f32(vld1q_f32(&tmp[v * 8]), b));
            acc1 = vaddq_f32(acc1, vmulq_f32(vld1q_f32(&tmp[v * 8 + 4]), b));
        }
        vst1q_f32(&dst64[y * 8], vmulq_f32(acc0, quarter));
        vst1q_f32(&dst64[y * 8 + 4], vmulq_f32(acc1, quarter));
    }
}

#else /* non-NEON: keep the symbol, fall back to scalar */

void fc_k_fdct8x8_neon(const float *src64, float *dst64)
{
    fc_k_fdct8x8_scalar(src64, dst64);
}

void fc_k_idct8x8_neon(const float *src64, float *dst64)
{
    fc_k_idct8x8_scalar(src64, dst64);
}

#endif
