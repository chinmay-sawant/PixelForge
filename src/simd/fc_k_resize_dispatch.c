#include "fc_k_resize.h"

#include "framecore/fc_cpu.h"
#include <stdint.h>

/* Dispatchers: pick the backend via fc_simd_current_backend(), then
 * re-check the reported CPU features so an unsupported backend (for
 * example AVX-512 forced on a machine without it, if the effective
 * backend ever reported it) falls back AVX-512 -> AVX2 -> SSE2 ->
 * scalar, and SSSE3-class CPUs use the SSE2 backend. */

static fc_simd_backend_t fc_k_resize_resolve_backend(void)
{
    fc_simd_backend_t backend = fc_simd_current_backend();
    const fc_cpu_features_t *features = fc_cpu_features();

#if defined(__i386__) || defined(__x86_64__)
    if (backend == FC_SIMD_SCALAR) {
        return FC_SIMD_SCALAR;
    }
    if (backend == FC_SIMD_AVX512 && features->avx512f && features->avx512bw) {
        return FC_SIMD_AVX512;
    }
    if ((backend == FC_SIMD_AVX512 || backend == FC_SIMD_AVX2 || backend == FC_SIMD_NEON) &&
        features->avx2) {
        return FC_SIMD_AVX2;
    }
    if (backend != FC_SIMD_SCALAR && features->sse2) {
        return FC_SIMD_SSE2;
    }
    return FC_SIMD_SCALAR;
#elif (defined(__aarch64__) || defined(__arm__)) && defined(__ARM_NEON)
    if (backend == FC_SIMD_NEON && features->neon) {
        return FC_SIMD_NEON;
    }
    return FC_SIMD_SCALAR;
#else
    (void)backend;
    (void)features;
    return FC_SIMD_SCALAR;
#endif
}

void fc_k_resize_h_f32(const float *src, float *dst, size_t src_len, size_t dst_len, int kind)
{
    switch (fc_k_resize_resolve_backend()) {
#if defined(__i386__) || defined(__x86_64__)
    case FC_SIMD_AVX512:
        fc_k_resize_h_f32_avx512(src, dst, src_len, dst_len, kind);
        return;
    case FC_SIMD_AVX2:
        fc_k_resize_h_f32_avx2(src, dst, src_len, dst_len, kind);
        return;
    case FC_SIMD_SSE2:
    case FC_SIMD_SSSE3:
        fc_k_resize_h_f32_sse2(src, dst, src_len, dst_len, kind);
        return;
#elif (defined(__aarch64__) || defined(__arm__)) && defined(__ARM_NEON)
    case FC_SIMD_NEON:
        fc_k_resize_h_f32_neon(src, dst, src_len, dst_len, kind);
        return;
#endif
    default:
        fc_k_resize_h_f32_scalar(src, dst, src_len, dst_len, kind);
        return;
    }
}

void fc_k_resize_v_f32_range(const float *src, size_t width, size_t src_len, float *dst,
                             size_t dst_len, int kind, size_t dst_begin, size_t dst_end)
{
    switch (fc_k_resize_resolve_backend()) {
#if defined(__i386__) || defined(__x86_64__)
    case FC_SIMD_AVX512:
        fc_k_resize_v_f32_range_avx512(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
        return;
    case FC_SIMD_AVX2:
        fc_k_resize_v_f32_range_avx2(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
        return;
    case FC_SIMD_SSE2:
    case FC_SIMD_SSSE3:
        fc_k_resize_v_f32_range_sse2(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
        return;
#elif (defined(__aarch64__) || defined(__arm__)) && defined(__ARM_NEON)
    case FC_SIMD_NEON:
        fc_k_resize_v_f32_range_neon(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
        return;
#endif
    default:
        fc_k_resize_v_f32_range_scalar(src, width, src_len, dst, dst_len, kind, dst_begin, dst_end);
        return;
    }
}

void fc_k_resize_v_f32(const float *src, size_t width, size_t src_len, float *dst, size_t dst_len,
                       int kind)
{
    fc_k_resize_v_f32_range(src, width, src_len, dst, dst_len, kind, 0u, dst_len);
}

void fc_k_nearest_px4_row(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                          size_t dst_w)
{
    switch (fc_k_resize_resolve_backend()) {
#if defined(__i386__) || defined(__x86_64__)
    case FC_SIMD_AVX512:
        fc_k_nearest_px4_row_avx512(src_row, col_map, dst_row, dst_w);
        return;
    case FC_SIMD_AVX2:
        fc_k_nearest_px4_row_avx2(src_row, col_map, dst_row, dst_w);
        return;
    case FC_SIMD_SSE2:
    case FC_SIMD_SSSE3:
        fc_k_nearest_px4_row_sse2(src_row, col_map, dst_row, dst_w);
        return;
#elif (defined(__aarch64__) || defined(__arm__)) && defined(__ARM_NEON)
    case FC_SIMD_NEON:
        fc_k_nearest_px4_row_neon(src_row, col_map, dst_row, dst_w);
        return;
#endif
    default:
        fc_k_nearest_px4_row_scalar(src_row, col_map, dst_row, dst_w);
        return;
    }
}

void fc_k_nearest_px_row(const uint8_t *src_row, const uint32_t *col_map, uint8_t *dst_row,
                         size_t dst_w, size_t channels)
{
    if (channels == 4u) {
        fc_k_nearest_px4_row(src_row, col_map, dst_row, dst_w);
        return;
    }
    /* Generic 1..3 channel gather: scalar memcpy per pixel. */
    fc_k_nearest_px_row_scalar(src_row, col_map, dst_row, dst_w, channels);
}
