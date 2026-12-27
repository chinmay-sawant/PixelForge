#include "fc_k_adjust.h"

#include "framecore/fc_cpu.h"
#include <stdint.h>

/* fc_simd_current_backend() already falls back for a forced-but-
 * unsupported backend; the is_supported checks below are a second
 * line of defence before crossing into a native kernel. The NEON
 * kernels only exist on AArch64 (empty TU elsewhere), so that branch
 * is compiled out on other targets. */

static fc_simd_backend_t fc_k_adjust_effective_backend(void)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        return FC_SIMD_AVX512;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        return FC_SIMD_AVX2;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_SSSE3 ||
         backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        return FC_SIMD_SSE2;
    }
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        return FC_SIMD_NEON;
    }
#endif
    return FC_SIMD_SCALAR;
}

void fc_k_brightness_contrast_rgb24(uint8_t *row, size_t count, int brightness, float contrast)
{
    switch (fc_k_adjust_effective_backend()) {
    case FC_SIMD_AVX512:
        fc_k_brightness_contrast_rgb24_avx512(row, count, brightness, contrast);
        return;
    case FC_SIMD_AVX2:
        fc_k_brightness_contrast_rgb24_avx2(row, count, brightness, contrast);
        return;
    case FC_SIMD_SSE2:
        fc_k_brightness_contrast_rgb24_sse2(row, count, brightness, contrast);
        return;
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    case FC_SIMD_NEON:
        fc_k_brightness_contrast_rgb24_neon(row, count, brightness, contrast);
        return;
#endif
    default:
        fc_k_brightness_contrast_rgb24_scalar(row, count, brightness, contrast);
        return;
    }
}

void fc_k_brightness_contrast_rgba32(uint8_t *row, size_t count, int brightness, float contrast)
{
    switch (fc_k_adjust_effective_backend()) {
    case FC_SIMD_AVX512:
        fc_k_brightness_contrast_rgba32_avx512(row, count, brightness, contrast);
        return;
    case FC_SIMD_AVX2:
        fc_k_brightness_contrast_rgba32_avx2(row, count, brightness, contrast);
        return;
    case FC_SIMD_SSE2:
        fc_k_brightness_contrast_rgba32_sse2(row, count, brightness, contrast);
        return;
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    case FC_SIMD_NEON:
        fc_k_brightness_contrast_rgba32_neon(row, count, brightness, contrast);
        return;
#endif
    default:
        fc_k_brightness_contrast_rgba32_scalar(row, count, brightness, contrast);
        return;
    }
}

void fc_k_brightness_contrast_gray8(uint8_t *row, size_t count, int brightness, float contrast)
{
    switch (fc_k_adjust_effective_backend()) {
    case FC_SIMD_AVX512:
        fc_k_brightness_contrast_gray8_avx512(row, count, brightness, contrast);
        return;
    case FC_SIMD_AVX2:
        fc_k_brightness_contrast_gray8_avx2(row, count, brightness, contrast);
        return;
    case FC_SIMD_SSE2:
        fc_k_brightness_contrast_gray8_sse2(row, count, brightness, contrast);
        return;
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    case FC_SIMD_NEON:
        fc_k_brightness_contrast_gray8_neon(row, count, brightness, contrast);
        return;
#endif
    default:
        fc_k_brightness_contrast_gray8_scalar(row, count, brightness, contrast);
        return;
    }
}

void fc_k_saturation_rgb24(uint8_t *row, size_t count, float saturation)
{
    switch (fc_k_adjust_effective_backend()) {
    case FC_SIMD_AVX512:
        fc_k_saturation_rgb24_avx512(row, count, saturation);
        return;
    case FC_SIMD_AVX2:
        fc_k_saturation_rgb24_avx2(row, count, saturation);
        return;
    case FC_SIMD_SSE2:
        fc_k_saturation_rgb24_sse2(row, count, saturation);
        return;
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    case FC_SIMD_NEON:
        fc_k_saturation_rgb24_neon(row, count, saturation);
        return;
#endif
    default:
        fc_k_saturation_rgb24_scalar(row, count, saturation);
        return;
    }
}

void fc_k_saturation_rgba32(uint8_t *row, size_t count, float saturation)
{
    switch (fc_k_adjust_effective_backend()) {
    case FC_SIMD_AVX512:
        fc_k_saturation_rgba32_avx512(row, count, saturation);
        return;
    case FC_SIMD_AVX2:
        fc_k_saturation_rgba32_avx2(row, count, saturation);
        return;
    case FC_SIMD_SSE2:
        fc_k_saturation_rgba32_sse2(row, count, saturation);
        return;
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    case FC_SIMD_NEON:
        fc_k_saturation_rgba32_neon(row, count, saturation);
        return;
#endif
    default:
        fc_k_saturation_rgba32_scalar(row, count, saturation);
        return;
    }
}
