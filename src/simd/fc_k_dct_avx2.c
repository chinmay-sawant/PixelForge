#include "fc_k_dct.h"

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include <immintrin.h>

#define FC_K_USE_FLOAT_TABLES 1
#include "fc_k_dct_tables.h"

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_AVX2_FN __attribute__((target("avx2")))
#else
#define FC_K_AVX2_FN
#endif

/* One __m256 holds all 8 outputs. Same summation order as the SSE2
   reference (ascending x/y/u/v per output lane). mul+add only: the
   target attribute enables AVX2 but not FMA, and fc_cpu_features has
   no FMA flag, so no fused multiply-add is emitted or assumed. */

FC_K_AVX2_FN
void fc_k_fdct8x8_avx2(const float *src64, float *dst64)
{
    float tmp[64];
    int x;
    int y;
    int v;

    for (y = 0; y < 8; ++y) {
        __m256 acc = _mm256_setzero_ps();
        for (x = 0; x < 8; ++x) {
            const __m256 b = _mm256_set1_ps(src64[y * 8 + x]);
            acc = _mm256_add_ps(acc, _mm256_mul_ps(b, _mm256_loadu_ps(&fc_k_ct_t[x][0])));
        }
        _mm256_storeu_ps(&tmp[(size_t)y * 8u], acc);
    }
    for (v = 0; v < 8; ++v) {
        __m256 acc = _mm256_setzero_ps();
        for (y = 0; y < 8; ++y) {
            const __m256 b = _mm256_set1_ps(fc_k_ct[v][y]);
            acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_loadu_ps(&tmp[(size_t)y * 8u]), b));
        }
        acc = _mm256_mul_ps(acc, _mm256_loadu_ps(&fc_k_fdct_scale[v][0]));
        _mm256_storeu_ps(&dst64[(size_t)v * 8u], acc);
    }
}

FC_K_AVX2_FN
void fc_k_idct8x8_avx2(const float *src64, float *dst64)
{
    float tmp[64];
    int u;
    int v;
    int y;

    for (v = 0; v < 8; ++v) {
        __m256 acc = _mm256_setzero_ps();
        for (u = 0; u < 8; ++u) {
            const __m256 b = _mm256_set1_ps(src64[v * 8 + u] * fc_k_cos_factor[u]);
            acc = _mm256_add_ps(acc, _mm256_mul_ps(b, _mm256_loadu_ps(&fc_k_ct[u][0])));
        }
        _mm256_storeu_ps(&tmp[(size_t)v * 8u], acc);
    }
    for (y = 0; y < 8; ++y) {
        __m256 acc = _mm256_setzero_ps();
        const __m256 quarter = _mm256_set1_ps(0.25f);
        for (v = 0; v < 8; ++v) {
            const __m256 b = _mm256_set1_ps(fc_k_idct_col[v][y]);
            acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_loadu_ps(&tmp[(size_t)v * 8u]), b));
        }
        _mm256_storeu_ps(&dst64[(size_t)y * 8u], _mm256_mul_ps(acc, quarter));
    }
}

#else /* non-x86: keep the symbol, fall back to scalar */

void fc_k_fdct8x8_avx2(const float *src64, float *dst64)
{
    fc_k_fdct8x8_scalar(src64, dst64);
}

void fc_k_idct8x8_avx2(const float *src64, float *dst64)
{
    fc_k_idct8x8_scalar(src64, dst64);
}

#endif
