#include "fc_k_alpha.h"
#include <stdint.h>
#include <stddef.h>

/* Scalar reference: direct per-pixel float source-over blend matching
 * fc_alpha_blend_pixel (see fc_k_alpha.h for the exact math). */

static uint8_t clamp_round_f(float v)
{
    if (!(v > 0.0f)) {
        return 0u; /* also catches NaN, matching clamp_round_double */
    }
    if (v >= 255.0f) {
        return 255u;
    }
    return (uint8_t)(v + 0.5f);
}

static float clamp_unit_f(float v)
{
    if (!(v >= 0.0f)) {
        return 0.0f; /* also catches NaN */
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

void fc_k_alpha_blend_rgba32_scalar(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                    float opacity)
{
    size_t i = 0;
    float op = 0.0f;
    if (dst_row == NULL || src_row == NULL) {
        return;
    }
    op = clamp_unit_f(opacity);
    for (i = 0; i < count; i++) {
        uint8_t *dp = dst_row + 4u * i;
        const uint8_t *sp = src_row + 4u * i;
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
            continue;
        }
        dp[0] = clamp_round_f(((float)sp[0] * fa + (float)dp[0] * ba_t) / oa);
        dp[1] = clamp_round_f(((float)sp[1] * fa + (float)dp[1] * ba_t) / oa);
        dp[2] = clamp_round_f(((float)sp[2] * fa + (float)dp[2] * ba_t) / oa);
        dp[3] = clamp_round_f(oa * 255.0f);
    }
}
