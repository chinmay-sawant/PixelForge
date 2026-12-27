#include "fc_k_dct.h"

#include "framecore/fc_cpu.h"

/* fc_simd_current_backend() already falls back for a forced-but-
   unsupported backend; the is_supported checks below are a second
   line of defence before crossing into a native kernel. */

void fc_k_fdct8x8(const float *src64, float *dst64)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_fdct8x8_avx512(src64, dst64);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_fdct8x8_avx2(src64, dst64);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_SSSE3 ||
         backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_fdct8x8_sse2(src64, dst64);
        return;
    }
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_fdct8x8_neon(src64, dst64);
        return;
    }
    fc_k_fdct8x8_scalar(src64, dst64);
}

void fc_k_idct8x8(const float *src64, float *dst64)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_idct8x8_avx512(src64, dst64);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_idct8x8_avx2(src64, dst64);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_SSSE3 ||
         backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_idct8x8_sse2(src64, dst64);
        return;
    }
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_idct8x8_neon(src64, dst64);
        return;
    }
    fc_k_idct8x8_scalar(src64, dst64);
}
