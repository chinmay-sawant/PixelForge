#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_thread.h"

#include "../src/simd/fc_k_dct.h"

static int g_failures = 0;

static void check(int cond, const char *name)
{
    if (cond) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        g_failures += 1;
    }
}

static uint32_t g_lcg = 0x2545F491u;

static uint32_t lcg_next(void)
{
    g_lcg = g_lcg * 1664525u + 1013904223u;
    return g_lcg;
}

/* Random level-shifted block, integer samples in [-128, 127]. */
static void fill_random_int_block(float blk[64])
{
    int i;
    for (i = 0; i < 64; ++i) {
        blk[i] = (float)((int)((lcg_next() >> 16) & 0xFFu) - 128);
    }
}

/* Random level-shifted block, fractional samples in [-128, 127]. */
static void fill_random_float_block(float blk[64])
{
    int i;
    for (i = 0; i < 64; ++i) {
        double t = (double)(lcg_next() & 0xFFFFFFu) / 16777215.0;
        blk[i] = (float)(t * 255.0 - 128.0);
    }
}

typedef void (*fc_k_fn_t)(const float *src64, float *dst64);

typedef struct {
    const char *name;
    fc_simd_backend_t backend;
    fc_k_fn_t fdct;
    fc_k_fn_t idct;
} backend_entry_t;

static void diff_stats(const float *ref, const float *got, double *max_abs_out, double *max_rel_out)
{
    double max_abs = 0.0;
    double max_rel = 0.0;
    int i;
    for (i = 0; i < 64; ++i) {
        double d = fabs((double)got[i] - (double)ref[i]);
        double rel = d / (1.0 + fabs((double)ref[i]));
        if (d > max_abs) {
            max_abs = d;
        }
        if (rel > max_rel) {
            max_rel = rel;
        }
    }
    *max_abs_out = max_abs;
    *max_rel_out = max_rel;
}

static int abs_diff_int(int a, int b)
{
    int d = a - b;
    return (d < 0) ? -d : d;
}

static void fill_solid(fc_image_t *img, uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t x;
    uint32_t y;
    fc_pixel_t px;
    px.r = r;
    px.g = g;
    px.b = b;
    px.a = 255;
    for (y = 0; y < img->height; ++y) {
        for (x = 0; x < img->width; ++x) {
            (void)fc_image_set_pixel(img, x, y, px);
        }
    }
}

/* Same gradient shape as tests/test_jpeg.c (RGB24). */
static void fill_gradient(fc_image_t *img)
{
    uint32_t x;
    uint32_t y;
    for (y = 0; y < img->height; ++y) {
        for (x = 0; x < img->width; ++x) {
            fc_pixel_t px;
            uint32_t w = img->width;
            uint32_t h = img->height;
            uint32_t dw = (w > 1u) ? (w - 1u) : 1u;
            uint32_t dh = (h > 1u) ? (h - 1u) : 1u;
            uint32_t ds = ((w + h) > 2u) ? (w + h - 2u) : 1u;
            px.r = (uint8_t)((x * 255u) / dw);
            px.g = (uint8_t)((y * 255u) / dh);
            px.b = (uint8_t)(((x + y) * 255u) / ds);
            px.a = 255;
            (void)fc_image_set_pixel(img, x, y, px);
        }
    }
}

/* Encode src at quality, decode, return max channel error via out. */
static fc_status_t roundtrip_max(const fc_image_t *src, int quality, int *max_err_out)
{
    fc_buffer_t buf;
    fc_image_t *dec = NULL;
    fc_status_t st;
    int max_err = 0;
    uint32_t x;
    uint32_t y;

    fc_buffer_init(&buf);
    st = fc_jpeg_encode(src, &buf, quality);
    if (st != FC_OK) {
        fc_buffer_free(&buf);
        return st;
    }
    st = fc_jpeg_decode(buf.data, buf.len, &dec);
    fc_buffer_free(&buf);
    if (st != FC_OK) {
        return st;
    }
    if (dec->width != src->width || dec->height != src->height) {
        fc_image_destroy(dec);
        return FC_ERR_INVALID_FORMAT;
    }
    for (y = 0; y < src->height; ++y) {
        for (x = 0; x < src->width; ++x) {
            fc_pixel_t a;
            fc_pixel_t b;
            int er;
            int eg;
            int eb;
            st = fc_image_get_pixel(src, x, y, &a);
            if (st == FC_OK) {
                st = fc_image_get_pixel(dec, x, y, &b);
            }
            if (st != FC_OK) {
                fc_image_destroy(dec);
                return st;
            }
            er = abs_diff_int((int)a.r, (int)b.r);
            eg = abs_diff_int((int)a.g, (int)b.g);
            eb = abs_diff_int((int)a.b, (int)b.b);
            if (er > max_err) {
                max_err = er;
            }
            if (eg > max_err) {
                max_err = eg;
            }
            if (eb > max_err) {
                max_err = eb;
            }
        }
    }
    fc_image_destroy(dec);
    *max_err_out = max_err;
    return FC_OK;
}

int main(void)
{
    static const backend_entry_t backends[] = {
        {"scalar", FC_SIMD_SCALAR, fc_k_fdct8x8_scalar, fc_k_idct8x8_scalar},
        {"sse2", FC_SIMD_SSE2, fc_k_fdct8x8_sse2, fc_k_idct8x8_sse2},
        {"avx2", FC_SIMD_AVX2, fc_k_fdct8x8_avx2, fc_k_idct8x8_avx2},
        {"avx512", FC_SIMD_AVX512, fc_k_fdct8x8_avx512, fc_k_idct8x8_avx512},
        {"neon", FC_SIMD_NEON, fc_k_fdct8x8_neon, fc_k_idct8x8_neon},
    };
    fc_mem_stats_t base_stats;
    fc_mem_stats_t end_stats;
    char name[256];
    int bi;
    int t;

    fc_mem_get_stats(&base_stats);

    /* Constant block: DC = 8*value under this scaling, AC ~ 0. */
    {
        float blk[64];
        float coeff[64];
        double max_ac = 0.0;
        int i;
        for (i = 0; i < 64; ++i) {
            blk[i] = 37.0f;
        }
        fc_k_fdct8x8_scalar(blk, coeff);
        for (i = 1; i < 64; ++i) {
            double a = fabs((double)coeff[i]);
            if (a > max_ac) {
                max_ac = a;
            }
        }
        snprintf(name, sizeof(name), "scalar fdct constant: DC=8*v (dc=%.6f) AC~0 (max_ac=%.3g)",
                 (double)coeff[0], max_ac);
        check(fabs((double)coeff[0] - 8.0 * 37.0) <= 1e-3 && max_ac <= 1e-3, name);
    }

    /* fdct->idct roundtrip on random integer blocks, scalar and
       dispatcher (best backend). */
    {
        double worst_scalar = 0.0;
        double worst_disp = 0.0;
        for (t = 0; t < 32; ++t) {
            float blk[64];
            float coeff[64];
            float back[64];
            int i;
            fill_random_int_block(blk);
            fc_k_fdct8x8_scalar(blk, coeff);
            fc_k_idct8x8_scalar(coeff, back);
            for (i = 0; i < 64; ++i) {
                double e = fabs((double)back[i] - (double)blk[i]);
                if (e > worst_scalar) {
                    worst_scalar = e;
                }
            }
            fc_k_fdct8x8(blk, coeff);
            fc_k_idct8x8(coeff, back);
            for (i = 0; i < 64; ++i) {
                double e = fabs((double)back[i] - (double)blk[i]);
                if (e > worst_disp) {
                    worst_disp = e;
                }
            }
        }
        snprintf(name, sizeof(name),
                 "fdct/idct roundtrip <0.01 (scalar max=%.3g, dispatch max=%.3g)", worst_scalar,
                 worst_disp);
        check(worst_scalar < 0.01 && worst_disp < 0.01, name);
    }

    /* Backend equality against the scalar reference: relative error
       measured as |got-ref|/(1+|ref|), must be <= 1e-3. */
    for (bi = 0; bi < (int)(sizeof(backends) / sizeof(backends[0])); ++bi) {
        double worst_f_abs = 0.0;
        double worst_f_rel = 0.0;
        double worst_i_abs = 0.0;
        double worst_i_rel = 0.0;
        if (!fc_simd_backend_is_supported(backends[bi].backend)) {
            printf("SKIP: backend %s unsupported on this host\n", backends[bi].name);
            continue;
        }
        for (t = 0; t < 16; ++t) {
            float blk[64];
            float ref_f[64];
            float got_f[64];
            float ref_i[64];
            float got_i[64];
            double fa;
            double fr;
            double ia;
            double ir;
            int i;
            if (t == 0) {
                for (i = 0; i < 64; ++i) {
                    blk[i] = -53.0f;
                }
            } else if ((t & 1) != 0) {
                fill_random_int_block(blk);
            } else {
                fill_random_float_block(blk);
            }
            fc_k_fdct8x8_scalar(blk, ref_f);
            backends[bi].fdct(blk, got_f);
            diff_stats(ref_f, got_f, &fa, &fr);
            if (fa > worst_f_abs) {
                worst_f_abs = fa;
            }
            if (fr > worst_f_rel) {
                worst_f_rel = fr;
            }
            fc_k_idct8x8_scalar(ref_f, ref_i);
            backends[bi].idct(ref_f, got_i);
            diff_stats(ref_i, got_i, &ia, &ir);
            if (ia > worst_i_abs) {
                worst_i_abs = ia;
            }
            if (ir > worst_i_rel) {
                worst_i_rel = ir;
            }
        }
        snprintf(name, sizeof(name),
                 "backend %s vs scalar <=1e-3 rel (fdct max_rel=%.3g max_abs=%.3g; idct "
                 "max_rel=%.3g max_abs=%.3g)",
                 backends[bi].name, worst_f_rel, worst_f_abs, worst_i_rel, worst_i_abs);
        check(worst_f_rel <= 1e-3 && worst_i_rel <= 1e-3, name);
    }

    /* Dispatcher honours a forced backend. */
    {
        float blk[64];
        float ref[64];
        float got[64];
        int i;
        for (i = 0; i < 64; ++i) {
            blk[i] = (float)i - 32.0f;
        }
        (void)fc_simd_force_backend(FC_SIMD_SCALAR);
        fc_k_fdct8x8_scalar(blk, ref);
        fc_k_fdct8x8(blk, got);
        check(memcmp(ref, got, sizeof(ref)) == 0,
              "dispatcher forced scalar matches scalar exactly");
        if (fc_simd_backend_is_supported(FC_SIMD_AVX2)) {
            (void)fc_simd_force_backend(FC_SIMD_AVX2);
            fc_k_fdct8x8_avx2(blk, ref);
            fc_k_fdct8x8(blk, got);
            check(memcmp(ref, got, sizeof(ref)) == 0,
                  "dispatcher forced avx2 matches avx2 exactly");
        } else {
            printf("SKIP: avx2 forced-backend check unsupported\n");
        }
        (void)fc_simd_force_backend(FC_SIMD_AUTO);
    }

    /* Public JPEG roundtrips within the test_jpeg tolerances. */
    {
        fc_image_t *img = NULL;
        int max_err = 0;
        fc_status_t st = fc_image_create(16u, 16u, FC_PIXFMT_RGB24, &img);
        if (st == FC_OK) {
            fill_solid(img, 255, 0, 0);
            st = roundtrip_max(img, 90, &max_err);
        }
        snprintf(name, sizeof(name), "jpeg solid red 16x16 q90 max<=4 (max=%d st=%d)", max_err,
                 (int)st);
        check(st == FC_OK && max_err <= 4, name);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }
    {
        fc_image_t *img = NULL;
        int max_err = 0;
        fc_status_t st = fc_image_create(24u, 24u, FC_PIXFMT_RGB24, &img);
        if (st == FC_OK) {
            fill_gradient(img);
            st = roundtrip_max(img, 90, &max_err);
        }
        snprintf(name, sizeof(name), "jpeg gradient 24x24 q90 max<=6 (max=%d st=%d)", max_err,
                 (int)st);
        check(st == FC_OK && max_err <= 6, name);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }

    /* Parallel determinism: 64x64 (>= 4 MCU rows) encoded twice must
       be byte-identical, and must decode (parallel IDCT path). */
    {
        fc_image_t *img = NULL;
        fc_image_t *dec = NULL;
        fc_buffer_t buf1;
        fc_buffer_t buf2;
        fc_status_t st1 = FC_ERR_INVALID_FORMAT;
        fc_status_t st2 = FC_ERR_INVALID_FORMAT;
        int identical = 0;
        fc_buffer_init(&buf1);
        fc_buffer_init(&buf2);
        st1 = fc_image_create(64u, 64u, FC_PIXFMT_RGB24, &img);
        if (st1 == FC_OK) {
            fill_gradient(img);
            st1 = fc_jpeg_encode(img, &buf1, 90);
        }
        if (st1 == FC_OK) {
            st2 = fc_jpeg_encode(img, &buf2, 90);
        }
        if (st1 == FC_OK && st2 == FC_OK && buf1.len == buf2.len && buf1.len > 0u) {
            identical = (memcmp(buf1.data, buf2.data, buf1.len) == 0);
        }
        snprintf(name, sizeof(name), "parallel encode 64x64 deterministic (len=%zu/%zu st=%d/%d)",
                 buf1.len, buf2.len, (int)st1, (int)st2);
        check(identical, name);
        if (st1 == FC_OK) {
            st2 = fc_jpeg_decode(buf1.data, buf1.len, &dec);
            snprintf(name, sizeof(name), "parallel decode 64x64 dims (st=%d)", (int)st2);
            check(st2 == FC_OK && dec != NULL && dec->width == 64u && dec->height == 64u, name);
            if (dec != NULL) {
                fc_image_destroy(dec);
                dec = NULL;
            }
        }
        fc_buffer_free(&buf1);
        fc_buffer_free(&buf2);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }

    fc_tpool_default_shutdown();
    fc_mem_get_stats(&end_stats);
    snprintf(name, sizeof(name), "no leaked allocations (baseline live=%zu/%zu, end live=%zu/%zu)",
             base_stats.live_allocations, base_stats.live_bytes, end_stats.live_allocations,
             end_stats.live_bytes);
    check(end_stats.live_allocations == base_stats.live_allocations &&
              end_stats.live_bytes == base_stats.live_bytes,
          name);

    if (g_failures == 0) {
        printf("ALL PASS\n");
        return EXIT_SUCCESS;
    }
    printf("%d FAILURES\n", g_failures);
    return EXIT_FAILURE;
}
