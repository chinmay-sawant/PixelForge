#include "fc_k_adler.h"

#include "framecore/fc_cpu.h"
#include <stdint.h>

/* fc_simd_current_backend() already falls back for a forced-but-
 * unsupported backend; the is_supported checks below are a second
 * line of defence before crossing into a native kernel. The AVX512
 * and NEON entry points are scalar-identical by design (see their
 * .c files), so selecting them is correct-but-not-faster; the SSSE3
 * backend maps to the _sse2 entry point, which is likewise
 * scalar-identical for adler. */

uint32_t fc_k_adler32(const uint8_t *data, size_t len, uint32_t adler)
{
    const fc_simd_backend_t backend = fc_simd_current_backend();

    if (backend == FC_SIMD_AVX512 && fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        return fc_k_adler32_avx512(data, len, adler);
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2) &&
        fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
        return fc_k_adler32_avx2(data, len, adler);
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_SSSE3 ||
         backend == FC_SIMD_SSE2) &&
        fc_simd_backend_is_supported(FC_SIMD_SSE2)) {
        return fc_k_adler32_sse2(data, len, adler);
    }
    if (backend == FC_SIMD_NEON && fc_simd_backend_is_supported(FC_SIMD_NEON)) {
        return fc_k_adler32_neon(data, len, adler);
    }
    return fc_k_adler32_scalar(data, len, adler);
}
