#include "fc_k_alpha.h"

#include "framecore/fc_cpu.h"
#include <stdint.h>

/* fc_simd_current_backend() already falls back for a forced-but-
 * unsupported backend; the is_supported checks below are a second
 * line of defence before crossing into a native kernel. The NEON
 * kernel only exists on AArch64 (empty TU elsewhere), so that branch
 * is compiled out on other targets. */

void fc_k_alpha_blend_rgba32(uint8_t *dst_row, const uint8_t *src_row, size_t count, float opacity)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        fc_k_alpha_blend_rgba32_avx512(dst_row, src_row, count, opacity);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        fc_k_alpha_blend_rgba32_avx2(dst_row, src_row, count, opacity);
        return;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_SSSE3 ||
         backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        fc_k_alpha_blend_rgba32_sse2(dst_row, src_row, count, opacity);
        return;
    }
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        fc_k_alpha_blend_rgba32_neon(dst_row, src_row, count, opacity);
        return;
    }
#endif
    fc_k_alpha_blend_rgba32_scalar(dst_row, src_row, count, opacity);
}
