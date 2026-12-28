#include "fc_k_dct.h"

#define FC_K_USE_DOUBLE_TABLES 1
#include "fc_k_dct_tables.h"

/* Scalar reference: same double-precision math and same summation
   order as the original fc_jpeg.c fdct_quantize/idct_block, adapted
   to this interface (quantize / level-shift+clamp stay with caller).
   Inputs are float, widened to double exactly, so on integer sample
   or coefficient inputs this reproduces the original codec's
   intermediate values bit-for-bit before the final float cast.
   Wave 10 only hoisted row and table pointers out of the inner
   loops. Every product and sum keeps its original operand order,
   and no restrict was added: src and dst may alias (see
   fc_k_dct.h), with tmp still the barrier between the passes. */

void fc_k_fdct8x8_scalar(const float *src64, float *dst64)
{
    double tmp[64];
    int u;
    int v;
    int x;
    int y;

    for (y = 0; y < 8; ++y) {
        const float *src_row = src64 + y * 8;
        double *tmp_row = tmp + y * 8;

        for (u = 0; u < 8; ++u) {
            const double *ct_row = fc_k_ct_d[u];
            double s = 0.0;

            for (x = 0; x < 8; ++x) {
                s += (double)src_row[x] * ct_row[x];
            }
            tmp_row[u] = s;
        }
    }
    for (v = 0; v < 8; ++v) {
        const double *ct_row = fc_k_ct_d[v];
        float *dst_row = dst64 + v * 8;

        for (u = 0; u < 8; ++u) {
            const double *tmp_col = tmp + u;
            double s = 0.0;

            for (y = 0; y < 8; ++y) {
                s += tmp_col[y * 8] * ct_row[y];
            }
            dst_row[u] = (float)(fc_k_cos_factor_d[u] * fc_k_cos_factor_d[v] * 0.25 * s);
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
        const float *src_row = src64 + v * 8;
        double *tmp_row = tmp + v * 8;

        for (x = 0; x < 8; ++x) {
            double s = 0.0;

            for (u = 0; u < 8; ++u) {
                const double *ct_row = fc_k_ct_d[u];

                s += fc_k_cos_factor_d[u] * (double)src_row[u] * ct_row[x];
            }
            tmp_row[x] = s;
        }
    }
    for (y = 0; y < 8; ++y) {
        float *dst_row = dst64 + y * 8;

        for (x = 0; x < 8; ++x) {
            const double *tmp_col = tmp + x;
            double s = 0.0;

            for (v = 0; v < 8; ++v) {
                s += fc_k_cos_factor_d[v] * tmp_col[v * 8] * fc_k_ct_d[v][y];
            }
            dst_row[x] = (float)(s * 0.25);
        }
    }
}
