#include "fc_k_dct.h"

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)

#include <emmintrin.h>

#define FC_K_USE_FLOAT_TABLES 1
#include "fc_k_dct_tables.h"

#if defined(__GNUC__) || defined(__clang__)
#define FC_K_SSE2_FN __attribute__((target("sse2")))
#else
#define FC_K_SSE2_FN
#endif

/* Vector width is 4: outputs are held as two __m128 lanes halves
   (columns 0..3 and 4..7). Row pass accumulates over x in order with
   broadcast sample * transposed table row; column pass accumulates
   over y in order with table scalar * row vector. Separate mul+add
   (no FMA in SSE2). */

FC_K_SSE2_FN
void fc_k_fdct8x8_sse2(const float *src64, float *dst64)
{
    float tmp[64];
    int x;
    int y;
    int v;

    for (y = 0; y < 8; ++y) {
        __m128 acc0 = _mm_setzero_ps();
        __m128 acc1 = _mm_setzero_ps();
        for (x = 0; x < 8; ++x) {
            const __m128 b = _mm_set1_ps(src64[y * 8 + x]);
            acc0 = _mm_add_ps(acc0, _mm_mul_ps(b, _mm_loadu_ps(&fc_k_ct_t[x][0])));
            acc1 = _mm_add_ps(acc1, _mm_mul_ps(b, _mm_loadu_ps(&fc_k_ct_t[x][4])));
        }
        _mm_storeu_ps(&tmp[(size_t)y * 8u], acc0);
        _mm_storeu_ps(&tmp[y * 8 + 4], acc1);
    }
    for (v = 0; v < 8; ++v) {
        __m128 acc0 = _mm_setzero_ps();
        __m128 acc1 = _mm_setzero_ps();
        for (y = 0; y < 8; ++y) {
            const __m128 b = _mm_set1_ps(fc_k_ct[v][y]);
            acc0 = _mm_add_ps(acc0, _mm_mul_ps(_mm_loadu_ps(&tmp[(size_t)y * 8u]), b));
            acc1 = _mm_add_ps(acc1, _mm_mul_ps(_mm_loadu_ps(&tmp[y * 8 + 4]), b));
        }
        acc0 = _mm_mul_ps(acc0, _mm_loadu_ps(&fc_k_fdct_scale[v][0]));
        acc1 = _mm_mul_ps(acc1, _mm_loadu_ps(&fc_k_fdct_scale[v][4]));
        _mm_storeu_ps(&dst64[(size_t)v * 8u], acc0);
        _mm_storeu_ps(&dst64[v * 8 + 4], acc1);
    }
}

FC_K_SSE2_FN
void fc_k_idct8x8_sse2(const float *src64, float *dst64)
{
    float tmp[64];
    int u;
    int v;
    int y;

    for (v = 0; v < 8; ++v) {
        __m128 acc0 = _mm_setzero_ps();
        __m128 acc1 = _mm_setzero_ps();
        for (u = 0; u < 8; ++u) {
            const __m128 b = _mm_set1_ps(src64[v * 8 + u] * fc_k_cos_factor[u]);
            acc0 = _mm_add_ps(acc0, _mm_mul_ps(b, _mm_loadu_ps(&fc_k_ct[u][0])));
            acc1 = _mm_add_ps(acc1, _mm_mul_ps(b, _mm_loadu_ps(&fc_k_ct[u][4])));
        }
        _mm_storeu_ps(&tmp[(size_t)v * 8u], acc0);
        _mm_storeu_ps(&tmp[v * 8 + 4], acc1);
    }
    for (y = 0; y < 8; ++y) {
        __m128 acc0 = _mm_setzero_ps();
        __m128 acc1 = _mm_setzero_ps();
        const __m128 quarter = _mm_set1_ps(0.25f);
        for (v = 0; v < 8; ++v) {
            const __m128 b = _mm_set1_ps(fc_k_idct_col[v][y]);
            acc0 = _mm_add_ps(acc0, _mm_mul_ps(_mm_loadu_ps(&tmp[(size_t)v * 8u]), b));
            acc1 = _mm_add_ps(acc1, _mm_mul_ps(_mm_loadu_ps(&tmp[v * 8 + 4]), b));
        }
        _mm_storeu_ps(&dst64[(size_t)y * 8u], _mm_mul_ps(acc0, quarter));
        _mm_storeu_ps(&dst64[y * 8 + 4], _mm_mul_ps(acc1, quarter));
    }
}

#else /* non-x86: keep the symbol, fall back to scalar */

void fc_k_fdct8x8_sse2(const float *src64, float *dst64)
{
    fc_k_fdct8x8_scalar(src64, dst64);
}

void fc_k_idct8x8_sse2(const float *src64, float *dst64)
{
    fc_k_idct8x8_scalar(src64, dst64);
}

#endif
