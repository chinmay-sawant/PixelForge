/* Used only in the ARM-NEON block below; unused on this target. */
// NOLINTNEXTLINE(misc-include-cleaner)
#include "fc_k_alpha.h"

#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>

#define FC_K_ALPHA_NEON_W 4

static uint8_t clamp_round_f(float v)
{
    if (!(v > 0.0f)) {
        return 0u;
    }
    if (v >= 255.0f) {
        return 255u;
    }
    return (uint8_t)(v + 0.5f);
}

static float clamp_unit_f(float v)
{
    if (!(v >= 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

static void blend_pixel_scalar(uint8_t *dp, const uint8_t *sp, float op)
{
    float fa = ((float)sp[3] / 255.0f) * op;
    float ba = (float)dp[3] / 255.0f;
    float oat = 1.0f - fa;
    float ba_t = ba * oat;
    float oa = fa + ba_t;
    if (!(oa > 0.0f)) {
        dp[0] = 0u;
        dp[1] = 0u;
        dp[2] = 0u;
        dp[3] = 0u;
        return;
    }
    dp[0] = clamp_round_f(((float)sp[0] * fa + (float)dp[0] * ba_t) / oa);
    dp[1] = clamp_round_f(((float)sp[1] * fa + (float)dp[1] * ba_t) / oa);
    dp[2] = clamp_round_f(((float)sp[2] * fa + (float)dp[2] * ba_t) / oa);
    dp[3] = clamp_round_f(oa * 255.0f);
}

static void blend_planes_neon(const float *sr, const float *sg, const float *sb, const float *sa,
                              const float *dr, const float *dg, const float *db, const float *da,
                              float *or_, float *og, float *ob, float *oa_out, float op)
{
    const float32x4_t v255 = vdupq_n_f32(255.0f);
    const float32x4_t one = vdupq_n_f32(1.0f);
    const float32x4_t zero = vdupq_n_f32(0.0f);
    const float32x4_t opv = vdupq_n_f32(op);
    float32x4_t fa = vmulq_f32(vdivq_f32(vld1q_f32(sa), v255), opv);
    float32x4_t ba = vdivq_f32(vld1q_f32(da), v255);
    float32x4_t oat = vsubq_f32(one, fa);
    float32x4_t ba_t = vmulq_f32(ba, oat);
    float32x4_t oa = vaddq_f32(fa, ba_t);
    uint32x4_t zmask = vceqq_f32(oa, zero);
    float32x4_t safe_oa = vbslq_f32(zmask, one, oa);
    float32x4_t nr = vaddq_f32(vmulq_f32(vld1q_f32(sr), fa), vmulq_f32(vld1q_f32(dr), ba_t));
    float32x4_t ng = vaddq_f32(vmulq_f32(vld1q_f32(sg), fa), vmulq_f32(vld1q_f32(dg), ba_t));
    float32x4_t nb = vaddq_f32(vmulq_f32(vld1q_f32(sb), fa), vmulq_f32(vld1q_f32(db), ba_t));
    vst1q_f32(or_, vbslq_f32(zmask, zero, vdivq_f32(nr, safe_oa)));
    vst1q_f32(og, vbslq_f32(zmask, zero, vdivq_f32(ng, safe_oa)));
    vst1q_f32(ob, vbslq_f32(zmask, zero, vdivq_f32(nb, safe_oa)));
    vst1q_f32(oa_out, vmulq_f32(vbslq_f32(zmask, zero, oa), v255));
}

void fc_k_alpha_blend_rgba32_neon(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                  float opacity)
{
    size_t i = 0;
    float op = 0.0f;
    if (dst_row == NULL || src_row == NULL) {
        return;
    }
    op = clamp_unit_f(opacity);
    for (i = 0; i + FC_K_ALPHA_NEON_W <= count; i += FC_K_ALPHA_NEON_W) {
        float sr[FC_K_ALPHA_NEON_W];
        float sg[FC_K_ALPHA_NEON_W];
        float sb[FC_K_ALPHA_NEON_W];
        float sa[FC_K_ALPHA_NEON_W];
        float dr[FC_K_ALPHA_NEON_W];
        float dg[FC_K_ALPHA_NEON_W];
        float db[FC_K_ALPHA_NEON_W];
        float da[FC_K_ALPHA_NEON_W];
        float or_[FC_K_ALPHA_NEON_W];
        float og[FC_K_ALPHA_NEON_W];
        float ob[FC_K_ALPHA_NEON_W];
        float oa_out[FC_K_ALPHA_NEON_W];
        size_t j = 0;
        for (j = 0; j < FC_K_ALPHA_NEON_W; j++) {
            const uint8_t *sp = src_row + 4u * (i + j);
            const uint8_t *dp = dst_row + 4u * (i + j);
            sr[j] = (float)sp[0];
            sg[j] = (float)sp[1];
            sb[j] = (float)sp[2];
            sa[j] = (float)sp[3];
            dr[j] = (float)dp[0];
            dg[j] = (float)dp[1];
            db[j] = (float)dp[2];
            da[j] = (float)dp[3];
        }
        blend_planes_neon(sr, sg, sb, sa, dr, dg, db, da, or_, og, ob, oa_out, op);
        for (j = 0; j < FC_K_ALPHA_NEON_W; j++) {
            uint8_t *dp = dst_row + 4u * (i + j);
            dp[0] = clamp_round_f(or_[j]);
            dp[1] = clamp_round_f(og[j]);
            dp[2] = clamp_round_f(ob[j]);
            dp[3] = clamp_round_f(oa_out[j]);
        }
    }
    for (; i < count; i++) {
        blend_pixel_scalar(dst_row + 4u * i, src_row + 4u * i, op);
    }
}

#endif /* __aarch64__ + NEON: empty translation unit elsewhere */
