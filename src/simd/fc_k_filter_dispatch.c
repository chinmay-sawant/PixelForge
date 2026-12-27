#include "fc_k_filter.h"

#include "framecore/fc_cpu.h"
#include <stdint.h>

/* fc_simd_current_backend() already falls back for a forced-but-
 * unsupported backend; the is_supported checks below are a second
 * line of defence so an unsupported ISA is never executed (e.g. the
 * AVX-512 kernels are compile-only on this host and are skipped).
 * SSSE3 has no dedicated kernel here and maps to the SSE2 backend,
 * which uses SSE2 instructions only. The NEON branch is compiled out
 * off AArch64 (the _neon TU is empty there). */

void fc_k_box_h_plane(const uint8_t *src, uint8_t *dst, size_t width,
                      uint32_t radius, uint32_t *scratch)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_box_h_plane_avx512(src, dst, width, radius, scratch);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_box_h_plane_avx2(src, dst, width, radius, scratch);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 ||
         backend == FC_SIMD_SSSE3 || backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_box_h_plane_sse2(src, dst, width, radius, scratch);
        return;
    }
#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) && \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_box_h_plane_neon(src, dst, width, radius, scratch);
        return;
    }
#endif
    fc_k_box_h_plane_scalar(src, dst, width, radius, scratch);
}

void fc_k_box_v_plane(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                      uint32_t radius, uint32_t *scratch)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_box_v_plane_avx512(src, dst, width, height, radius, scratch);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_box_v_plane_avx2(src, dst, width, height, radius, scratch);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 ||
         backend == FC_SIMD_SSSE3 || backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_box_v_plane_sse2(src, dst, width, height, radius, scratch);
        return;
    }
#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) && \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_box_v_plane_neon(src, dst, width, height, radius, scratch);
        return;
    }
#endif
    fc_k_box_v_plane_scalar(src, dst, width, height, radius, scratch);
}

void fc_k_gauss_h_plane(const float *src, float *dst, size_t width,
                        const float *weights, size_t kernel_len)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_gauss_h_plane_avx512(src, dst, width, weights, kernel_len);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_gauss_h_plane_avx2(src, dst, width, weights, kernel_len);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 ||
         backend == FC_SIMD_SSSE3 || backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_gauss_h_plane_sse2(src, dst, width, weights, kernel_len);
        return;
    }
#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) && \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_gauss_h_plane_neon(src, dst, width, weights, kernel_len);
        return;
    }
#endif
    fc_k_gauss_h_plane_scalar(src, dst, width, weights, kernel_len);
}

void fc_k_gauss_v_plane(const float *src, float *dst, size_t width, size_t height,
                        const float *weights, size_t kernel_len, float *scratch_row)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_gauss_v_plane_avx512(src, dst, width, height, weights, kernel_len, scratch_row);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_gauss_v_plane_avx2(src, dst, width, height, weights, kernel_len, scratch_row);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 ||
         backend == FC_SIMD_SSSE3 || backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_gauss_v_plane_sse2(src, dst, width, height, weights, kernel_len, scratch_row);
        return;
    }
#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) && \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_gauss_v_plane_neon(src, dst, width, height, weights, kernel_len, scratch_row);
        return;
    }
#endif
    fc_k_gauss_v_plane_scalar(src, dst, width, height, weights, kernel_len, scratch_row);
}

void fc_k_sobel_plane(const uint8_t *gray, uint8_t *dst, size_t width, size_t height)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_sobel_plane_avx512(gray, dst, width, height);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_sobel_plane_avx2(gray, dst, width, height);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 ||
         backend == FC_SIMD_SSSE3 || backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_sobel_plane_sse2(gray, dst, width, height);
        return;
    }
#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) && \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_sobel_plane_neon(gray, dst, width, height);
        return;
    }
#endif
    fc_k_sobel_plane_scalar(gray, dst, width, height);
}
