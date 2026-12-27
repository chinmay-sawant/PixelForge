#include "fc_k_dct.h"

#define FC_K_USE_DOUBLE_TABLES 1
#include "fc_k_dct_tables.h"

/* Scalar reference: same double-precision math and same summation
   order as the original fc_jpeg.c fdct_quantize/idct_block, adapted
   to this interface (quantize / level-shift+clamp stay with caller).
   Inputs are float, widened to double exactly, so on integer sample
   or coefficient inputs this reproduces the original codec's
   intermediate values bit-for-bit before the final float cast. */

void fc_k_fdct8x8_scalar(const float *src64, float *dst64)
{
    double tmp[64];
    int u;
    int v;
    int x;
    int y;

    for (y = 0; y < 8; ++y) {
        for (u = 0; u < 8; ++u) {
            double s = 0.0;
            for (x = 0; x < 8; ++x) {
                s += (double)src64[y * 8 + x] * fc_k_ct_d[u][x];
            }
            tmp[y * 8 + u] = s;
        }
    }
    for (v = 0; v < 8; ++v) {
        for (u = 0; u < 8; ++u) {
            double s = 0.0;
            for (y = 0; y < 8; ++y) {
                s += tmp[y * 8 + u] * fc_k_ct_d[v][y];
            }
            dst64[v * 8 + u] = (float)(fc_k_cos_factor_d[u] * fc_k_cos_factor_d[v] * 0.25 * s);
        }
    }
}

void fc_k_idct8x8_scalar(const float *src64, float *dst64)
{
    double tmp[64];
    int u;
    int v;
    int x;
    int y;

    for (v = 0; v < 8; ++v) {
        for (x = 0; x < 8; ++x) {
            double s = 0.0;
            for (u = 0; u < 8; ++u) {
                s += fc_k_cos_factor_d[u] * (double)src64[v * 8 + u] * fc_k_ct_d[u][x];
            }
            tmp[v * 8 + x] = s;
        }
    }
    for (y = 0; y < 8; ++y) {
        for (x = 0; x < 8; ++x) {
            double s = 0.0;
            for (v = 0; v < 8; ++v) {
                s += fc_k_cos_factor_d[v] * tmp[v * 8 + x] * fc_k_ct_d[v][y];
            }
            dst64[y * 8 + x] = (float)(s * 0.25);
        }
    }
}
