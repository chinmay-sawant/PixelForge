/* Used only in the ARM-NEON block below; unused on this target. */
// NOLINTNEXTLINE(misc-include-cleaner)
#include "fc_k_resize.h"

/* Used only in the ARM-NEON block below; unused on this target. */
// NOLINTNEXTLINE(misc-include-cleaner)
#include <string.h>

#if (defined(__aarch64__) || defined(__arm__)) && defined(__ARM_NEON)
#include <arm_neon.h>

/* NEON backends. Bilinear horizontal gathers (scalar loads packed into
 * float32x4_t, then vfmaq) and vertical mul-accumulate over columns
 * (vld1q_f32/vfmaq_f32/vst1q_f32) are vectorised. Bicubic/lanczos
 * horizontal gathers have no cheap NEON equivalent, so those kinds
 * fall back to the scalar backend inside this file (documented
 * scalar tail); vertical bicubic/lanczos also use the scalar backend
 * for the same reason. This translation unit is empty off ARM. */

static uint32_t fc_k_neon_load_u32(const uint8_t *p)
{
    uint32_t v = 0u;
    memcpy(&v, p, sizeof(v));
    return v;
}

void fc_k_resize_h_f32_neon(const float *src, float *dst, size_t src_len, size_t dst_len, int kind)
{
    if (src == NULL || dst == NULL || src_len == 0u || dst_len == 0u) {
        return;
    }
    if (kind != FC_K_RESIZE_BILINEAR || src_len > dst_len) {
        fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
        return;
    }
    if (src_len == 1u) {
        size_t d = 0;
        for (d = 0u; d < dst_len; d++) {
            dst[d] = src[0];
        }
        return;
    }
    size_t d = 0u;
    for (; d + 4u <= dst_len; d += 4u) {
        float g0tmp[4];
        float g1tmp[4];
        float frac[4];
        float inv[4];
        size_t j = 0;
        for (j = 0u; j < 4u; j++) {
            size_t a = 0u;
            size_t b = 0u;
            float f = 0.0f;
            fc_k_resize_bilinear_lerp(d + j, src_len, dst_len, &a, &b, &f);
            g0tmp[j] = src[a];
            g1tmp[j] = src[b];
            frac[j] = f;
            inv[j] = 1.0f - f;
        }
        float32x4_t g0 = vld1q_f32(g0tmp);
        float32x4_t g1 = vld1q_f32(g1tmp);
        float32x4_t a = vld1q_f32(inv);
        float32x4_t b = vld1q_f32(frac);
        float32x4_t r = vfmaq_f32(vmulq_f32(a, g0), b, g1);
        vst1q_f32(dst + d, r);
    }
    for (; d < dst_len; d++) {
        size_t i0 = 0u;
        size_t i1 = 0u;
        float f = 0.0f;
        fc_k_resize_bilinear_lerp(d, src_len, dst_len, &i0, &i1, &f);
        dst[d] = (1.0f - f) * src[i0] + f * src[i1];
    }
}

void fc_k_resize_v_f32_range_neon(const float *src, size_t width, size_t src_len, float *dst,
                                  size_t dst_len, int kind, size_t dst_begin, size_t dst_end)
{
    if (src == NULL || dst == NULL || width == 0u || src_len == 0u || dst_len == 0u) {
        return;
    }
    if (kind != FC_K_RESIZE_BILINEAR) {
        fc_k_resize_v_f32_range_scalar(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
        return;
    }
    if (dst_begin > dst_len) {
        dst_begin = dst_len;
    }
    if (dst_end > dst_len) {
        dst_end = dst_len;
    }
    if (dst_begin >= dst_end) {
        return;
    }
    if (src_len == 1u) {
        size_t dy = 0;
        for (dy = dst_begin; dy < dst_end; dy++) {
            memcpy(dst + dy * width, src, width * sizeof(float));
        }
        return;
    }
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    size_t dy = 0;
    for (dy = dst_begin; dy < dst_end; dy++) {
        float *dst_row = dst + dy * width;
        double center = fc_k_resize_center(dy, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        double sum = 0.0;
        int64_t s = 0;
        for (s = first; s <= last; s++) {
            double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
            if (w != 0.0) {
                sum += w;
            }
        }
        double sum_abs = sum < 0.0 ? -sum : sum;
        if (sum_abs < 1e-12) {
            memcpy(dst_row, src + fc_k_resize_nearest_index(dy, src_len, dst_len) * width,
                   width * sizeof(float));
            continue;
        }
        memset(dst_row, 0, width * sizeof(float));
        for (s = first; s <= last; s++) {
            double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
            if (w == 0.0) {
                continue;
            }
            float wn = (float)(w / sum);
            const float *row = src + fc_k_resize_clamp_index(s, src_len) * width;
            float32x4_t wv = vdupq_n_f32(wn);
            size_t x = 0u;
            for (; x + 4u <= width; x += 4u) {
                float32x4_t acc = vld1q_f32(dst_row + x);
                float32x4_t v = vld1q_f32(row + x);
                acc = vfmaq_f32(acc, wv, v);
                vst1q_f32(dst_row + x, acc);
            }
            for (; x < width; x++) {
                dst_row[x] += wn * row[x];
            }
        }
    }
}

void fc_k_resize_v_f32_neon(const float *src, size_t width, size_t src_len, float *dst,
                            size_t dst_len, int kind)
{
    fc_k_resize_v_f32_range_neon(src, width, src_len, dst, dst_len, kind, 0u, dst_len);
}

void fc_k_nearest_px4_row_neon(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                               size_t dst_w)
{
    if (src_row == NULL || col_map == NULL || dst_row == NULL) {
        return;
    }
    size_t d = 0u;
    for (; d + 4u <= dst_w; d += 4u) {
        uint32_t gathered[4];
        uint32_t outtmp[4];
        size_t j = 0;
        for (j = 0u; j < 4u; j++) {
            gathered[j] = fc_k_neon_load_u32(src_row + (size_t)col_map[d + j] * 4u);
        }
        uint32x4_t v = vld1q_u32(gathered);
        vst1q_u32(outtmp, v);
        memcpy(dst_row + d * 4u, outtmp, sizeof(outtmp));
    }
    for (; d < dst_w; d++) {
        memcpy(dst_row + d * 4u, src_row + (size_t)col_map[d] * 4u, 4u);
    }
}
#endif
