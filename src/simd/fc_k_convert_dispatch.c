#include "fc_k_convert.h"

#include "framecore/fc_cpu.h"
#include <stdint.h>

/* fc_simd_current_backend() already falls back for a forced-but-
 * unsupported backend; the feature checks here are a second line of
 * defence so AVX2/AVX-512 code is never entered on a CPU without the
 * feature, and a forced SSSE3 backend uses the SSE2 kernel (this
 * kernel set has no separate SSSE3 backend). */

static fc_simd_backend_t cvt_resolved_backend(void)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();
    const fc_cpu_features_t *features = fc_cpu_features();

    if (backend == FC_SIMD_AVX512 && features->avx512f && features->avx512bw) {
        return FC_SIMD_AVX512;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) && features->avx2) {
        return FC_SIMD_AVX2;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_SSSE3 ||
         backend == FC_SIMD_SSE2) &&
        features->sse2) {
        return FC_SIMD_SSE2;
    }
    if (backend == FC_SIMD_NEON && features->neon) {
        return FC_SIMD_NEON;
    }
    return FC_SIMD_SCALAR;
}

void fc_k_rgba_to_rgb(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgba_to_rgb_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgba_to_rgb_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgba_to_rgb_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_rgba_to_rgb_neon(src, dst, count);
        return;
    default:
        fc_k_rgba_to_rgb_scalar(src, dst, count);
        return;
    }
}

void fc_k_rgb_to_rgba(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgb_to_rgba_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgb_to_rgba_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgb_to_rgba_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_rgb_to_rgba_neon(src, dst, count);
        return;
    default:
        fc_k_rgb_to_rgba_scalar(src, dst, count);
        return;
    }
}

void fc_k_bgra_to_rgb(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_bgra_to_rgb_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_bgra_to_rgb_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_bgra_to_rgb_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_bgra_to_rgb_neon(src, dst, count);
        return;
    default:
        fc_k_bgra_to_rgb_scalar(src, dst, count);
        return;
    }
}

void fc_k_rgb_to_bgr(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgb_to_bgr_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgb_to_bgr_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgb_to_bgr_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_rgb_to_bgr_neon(src, dst, count);
        return;
    default:
        fc_k_rgb_to_bgr_scalar(src, dst, count);
        return;
    }
}

void fc_k_bgr_to_rgba(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_bgr_to_rgba_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_bgr_to_rgba_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_bgr_to_rgba_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_bgr_to_rgba_neon(src, dst, count);
        return;
    default:
        fc_k_bgr_to_rgba_scalar(src, dst, count);
        return;
    }
}

void fc_k_rgba_to_bgra(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgba_to_bgra_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgba_to_bgra_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgba_to_bgra_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_rgba_to_bgra_neon(src, dst, count);
        return;
    default:
        fc_k_rgba_to_bgra_scalar(src, dst, count);
        return;
    }
}

void fc_k_gray_to_rgb(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_gray_to_rgb_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_gray_to_rgb_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_gray_to_rgb_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_gray_to_rgb_neon(src, dst, count);
        return;
    default:
        fc_k_gray_to_rgb_scalar(src, dst, count);
        return;
    }
}

void fc_k_gray_to_rgba(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_gray_to_rgba_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_gray_to_rgba_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_gray_to_rgba_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_gray_to_rgba_neon(src, dst, count);
        return;
    default:
        fc_k_gray_to_rgba_scalar(src, dst, count);
        return;
    }
}

void fc_k_gray_to_bgra(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_gray_to_bgra_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_gray_to_bgra_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_gray_to_bgra_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_gray_to_bgra_neon(src, dst, count);
        return;
    default:
        fc_k_gray_to_bgra_scalar(src, dst, count);
        return;
    }
}

void fc_k_rgb3_to_gray(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgb3_to_gray_avx512(src, dst, count, bgr_order);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgb3_to_gray_avx2(src, dst, count, bgr_order);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgb3_to_gray_sse2(src, dst, count, bgr_order);
        return;
    case FC_SIMD_NEON:
        fc_k_rgb3_to_gray_neon(src, dst, count, bgr_order);
        return;
    default:
        fc_k_rgb3_to_gray_scalar(src, dst, count, bgr_order);
        return;
    }
}

void fc_k_rgba4_to_gray(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgba4_to_gray_avx512(src, dst, count, bgr_order);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgba4_to_gray_avx2(src, dst, count, bgr_order);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgba4_to_gray_sse2(src, dst, count, bgr_order);
        return;
    case FC_SIMD_NEON:
        fc_k_rgba4_to_gray_neon(src, dst, count, bgr_order);
        return;
    default:
        fc_k_rgba4_to_gray_scalar(src, dst, count, bgr_order);
        return;
    }
}

void fc_k_grayalpha_to_gray(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_grayalpha_to_gray_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_grayalpha_to_gray_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_grayalpha_to_gray_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_grayalpha_to_gray_neon(src, dst, count);
        return;
    default:
        fc_k_grayalpha_to_gray_scalar(src, dst, count);
        return;
    }
}

void fc_k_gray_to_grayalpha(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_gray_to_grayalpha_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_gray_to_grayalpha_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_gray_to_grayalpha_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_gray_to_grayalpha_neon(src, dst, count);
        return;
    default:
        fc_k_gray_to_grayalpha_scalar(src, dst, count);
        return;
    }
}

void fc_k_rgba4_to_grayalpha(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_rgba4_to_grayalpha_avx512(src, dst, count, bgr_order);
        return;
    case FC_SIMD_AVX2:
        fc_k_rgba4_to_grayalpha_avx2(src, dst, count, bgr_order);
        return;
    case FC_SIMD_SSE2:
        fc_k_rgba4_to_grayalpha_sse2(src, dst, count, bgr_order);
        return;
    case FC_SIMD_NEON:
        fc_k_rgba4_to_grayalpha_neon(src, dst, count, bgr_order);
        return;
    default:
        fc_k_rgba4_to_grayalpha_scalar(src, dst, count, bgr_order);
        return;
    }
}

void fc_k_grayalpha_to_rgba(const uint8_t *src, uint8_t *dst, size_t count)
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_grayalpha_to_rgba_avx512(src, dst, count);
        return;
    case FC_SIMD_AVX2:
        fc_k_grayalpha_to_rgba_avx2(src, dst, count);
        return;
    case FC_SIMD_SSE2:
        fc_k_grayalpha_to_rgba_sse2(src, dst, count);
        return;
    case FC_SIMD_NEON:
        fc_k_grayalpha_to_rgba_neon(src, dst, count);
        return;
    default:
        fc_k_grayalpha_to_rgba_scalar(src, dst, count);
        return;
    }
}

void fc_k_fill_pixels(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4])
{
    switch (cvt_resolved_backend()) {
    case FC_SIMD_AVX512:
        fc_k_fill_pixels_avx512(dst, count, channels, pixel);
        return;
    case FC_SIMD_AVX2:
        fc_k_fill_pixels_avx2(dst, count, channels, pixel);
        return;
    case FC_SIMD_SSE2:
        fc_k_fill_pixels_sse2(dst, count, channels, pixel);
        return;
    case FC_SIMD_NEON:
        fc_k_fill_pixels_neon(dst, count, channels, pixel);
        return;
    default:
        fc_k_fill_pixels_scalar(dst, count, channels, pixel);
        return;
    }
}
