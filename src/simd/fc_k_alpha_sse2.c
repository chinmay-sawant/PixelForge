#include "fc_k_alpha.h"
#include <stdint.h>
#include <stddef.h>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>

#define FC_K_ALPHA_SSE2_W 4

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

static __m128 blend_zero_sse2(__m128 mask, __m128 v)
{
    /* mask lanes are all-ones where oa == 0; select zero there. */
    return _mm_castsi128_ps(_mm_andnot_si128(_mm_castps_si128(mask), _mm_castps_si128(v)));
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

static void blend_planes_sse2(const float *sr, const float *sg, const float *sb, const float *sa,
                              const float *dr, const float *dg, const float *db, const float *da,
                              float *or_, float *og, float *ob, float *oa_out, float op)
{
    const __m128 v255 = _mm_set1_ps(255.0f);
    const __m128 one = _mm_set1_ps(1.0f);
    const __m128 zero = _mm_set1_ps(0.0f);
    const __m128 opv = _mm_set1_ps(op);
    __m128 fa = _mm_mul_ps(_mm_div_ps(_mm_loadu_ps(sa), v255), opv);
    __m128 ba = _mm_div_ps(_mm_loadu_ps(da), v255);
    __m128 oat = _mm_sub_ps(one, fa);
    __m128 ba_t = _mm_mul_ps(ba, oat);
    __m128 oa = _mm_add_ps(fa, ba_t);
    __m128 zmask = _mm_cmpeq_ps(oa, zero);
    __m128 safe_oa = blend_zero_sse2(zmask, oa);
    safe_oa = _mm_add_ps(safe_oa, _mm_and_ps(zmask, one));
    __m128 nr = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(sr), fa), _mm_mul_ps(_mm_loadu_ps(dr), ba_t));
    __m128 ng = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(sg), fa), _mm_mul_ps(_mm_loadu_ps(dg), ba_t));
    __m128 nb = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(sb), fa), _mm_mul_ps(_mm_loadu_ps(db), ba_t));
    _mm_storeu_ps(or_, blend_zero_sse2(zmask, _mm_div_ps(nr, safe_oa)));
    _mm_storeu_ps(og, blend_zero_sse2(zmask, _mm_div_ps(ng, safe_oa)));
    _mm_storeu_ps(ob, blend_zero_sse2(zmask, _mm_div_ps(nb, safe_oa)));
    _mm_storeu_ps(oa_out, _mm_mul_ps(blend_zero_sse2(zmask, oa), v255));
}

void fc_k_alpha_blend_rgba32_sse2(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                  float opacity)
{
    size_t i = 0;
    float op = 0.0f;
    if (dst_row == NULL || src_row == NULL) {
        return;
    }
    op = clamp_unit_f(opacity);
    for (i = 0; i + FC_K_ALPHA_SSE2_W <= count; i += FC_K_ALPHA_SSE2_W) {
        float sr[FC_K_ALPHA_SSE2_W];
        float sg[FC_K_ALPHA_SSE2_W];
        float sb[FC_K_ALPHA_SSE2_W];
        float sa[FC_K_ALPHA_SSE2_W];
        float dr[FC_K_ALPHA_SSE2_W];
        float dg[FC_K_ALPHA_SSE2_W];
        float db[FC_K_ALPHA_SSE2_W];
        float da[FC_K_ALPHA_SSE2_W];
        float or_[FC_K_ALPHA_SSE2_W];
        float og[FC_K_ALPHA_SSE2_W];
        float ob[FC_K_ALPHA_SSE2_W];
        float oa_out[FC_K_ALPHA_SSE2_W];
        size_t j = 0;
        for (j = 0; j < FC_K_ALPHA_SSE2_W; j++) {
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
        blend_planes_sse2(sr, sg, sb, sa, dr, dg, db, da, or_, og, ob, oa_out, op);
        for (j = 0; j < FC_K_ALPHA_SSE2_W; j++) {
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

#else
/* No sse2 on this target: delegate to the scalar reference. */
void fc_k_alpha_blend_rgba32_sse2(uint8_t *dst_row, const uint8_t *src_row, size_t count,
                                  float opacity)
{
    fc_k_alpha_blend_rgba32_scalar(dst_row, src_row, count, opacity);
}
#endif
