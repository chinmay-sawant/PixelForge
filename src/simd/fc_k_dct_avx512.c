#include "fc_k_dct.h"

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include <immintrin.h>
#include <string.h>

#define FC_K_USE_FLOAT_TABLES 1
#include "fc_k_dct_tables.h"

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX512_FN __attribute__((target("avx512f,avx512bw")))
#else
#define FC_K_AVX512_FN
#endif

/* Compile-only on the wave-2 host (no AVX-512 silicon): the dispatcher
   only calls these when fc_simd_backend_is_supported(FC_SIMD_AVX512).
   One __m512 per row of 8 outputs: inputs and tables are padded to a
   16-wide stride (fc_k_*_512 tables, zero upper lanes), and only the
   low 256 bits are stored to the caller's float[64]. Same summation
   order and mul+add-only arithmetic as the AVX2 kernel. */

FC_K_AVX512_FN
void fc_k_fdct8x8_avx512(const float *src64, float *dst64)
{
    float inpad[8][16];
    float tmp[8][16];
    int x;
    int y;
    int v;

    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(inpad, 0, sizeof(inpad));
    for (y = 0; y < 8; ++y) {
        /* One 8-float row of src64 into its padded row. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(inpad[y], &src64[(size_t)y * 8u], 8u * sizeof(float));
    }
    for (y = 0; y < 8; ++y) {
        __m512 acc = _mm512_setzero_ps();
        for (x = 0; x < 8; ++x) {
            const __m512 b = _mm512_set1_ps(inpad[y][x]);
            acc = _mm512_add_ps(acc, _mm512_mul_ps(b, _mm512_loadu_ps(&fc_k_ct_t_512[x][0])));
        }
        _mm512_storeu_ps(&tmp[y][0], acc);
    }
    for (v = 0; v < 8; ++v) {
        __m512 acc = _mm512_setzero_ps();
        for (y = 0; y < 8; ++y) {
            const __m512 b = _mm512_set1_ps(fc_k_ct[v][y]);
            acc = _mm512_add_ps(acc, _mm512_mul_ps(_mm512_loadu_ps(&tmp[y][0]), b));
        }
        acc = _mm512_mul_ps(acc, _mm512_loadu_ps(&fc_k_fdct_scale_512[v][0]));
        _mm256_storeu_ps(&dst64[(size_t)v * 8u], _mm512_castps512_ps256(acc));
    }
}

FC_K_AVX512_FN
void fc_k_idct8x8_avx512(const float *src64, float *dst64)
{
    float inpad[8][16];
    float tmp[8][16];
    int u;
    int v;
    int y;

    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(inpad, 0, sizeof(inpad));
    for (v = 0; v < 8; ++v) {
        /* One 8-float row of src64 into its padded row. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(inpad[v], &src64[(size_t)v * 8u], 8u * sizeof(float));
    }
    for (v = 0; v < 8; ++v) {
        __m512 acc = _mm512_setzero_ps();
        for (u = 0; u < 8; ++u) {
            const __m512 b = _mm512_set1_ps(inpad[v][u] * fc_k_cos_factor[u]);
            acc = _mm512_add_ps(acc, _mm512_mul_ps(b, _mm512_loadu_ps(&fc_k_ct_512[u][0])));
        }
        _mm512_storeu_ps(&tmp[v][0], acc);
    }
    for (y = 0; y < 8; ++y) {
        __m512 acc = _mm512_setzero_ps();
        const __m512 quarter = _mm512_set1_ps(0.25f);
        for (v = 0; v < 8; ++v) {
            const __m512 b = _mm512_set1_ps(fc_k_idct_col_512[v][y]);
            acc = _mm512_add_ps(acc, _mm512_mul_ps(_mm512_loadu_ps(&tmp[v][0]), b));
        }
        _mm256_storeu_ps(&dst64[(size_t)y * 8u], _mm512_castps512_ps256(_mm512_mul_ps(acc, quarter)));
    }
}

#else /* non-x86: keep the symbol, fall back to scalar */

void fc_k_fdct8x8_avx512(const float *src64, float *dst64)
{
    fc_k_fdct8x8_scalar(src64, dst64);
}

void fc_k_idct8x8_avx512(const float *src64, float *dst64)
{
    fc_k_idct8x8_scalar(src64, dst64);
}

#endif
