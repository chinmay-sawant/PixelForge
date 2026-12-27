#include "framecore/fc_transform.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_thread.h"
#include "../src/simd/fc_k_resize.h"

/* Kernel tests compare each forced backend against scalar-forced
 * dispatch on 0..255-valued float data. Tolerance: <= 0.5 absolute
 * (float); observed maxima are printed as INFO lines. Nearest kernels
 * must agree bitwise. Public resize checks cover same-size identity,
 * uniform preservation, lanczos downscale range, and parallel
 * determinism / scalar-vs-vector agreement on a 128-row image. */

static int failures = 0;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        failures++;
    }
}

static float pattern_float(size_t i)
{
    uint32_t v = (uint32_t)i * 2654435761u ^ ((uint32_t)i >> 3) * 40503u;
    return (float)((v >> 8) % 256u);
}

static const char *kind_name(int kind)
{
    if (kind == FC_K_RESIZE_BICUBIC) {
        return "bicubic";
    }
    if (kind == FC_K_RESIZE_LANCZOS) {
        return "lanczos";
    }
    return "bilinear";
}

static float max_abs_diff(const float *a, const float *b, size_t n)
{
    float worst = 0.0f;
    size_t i = 0;
    for (i = 0u; i < n; i++) {
        float d = a[i] - b[i];
        if (d < 0.0f) {
            d = -d;
        }
        if (d > worst) {
            worst = d;
        }
    }
    return worst;
}

#define MAX_DIM 100u
#define V_WIDTH 17u /* odd width exercises vector tails */

static float h_src[MAX_DIM];
static float h_ref[MAX_DIM];
static float h_out[MAX_DIM];
static float v_src[MAX_DIM * V_WIDTH];
static float v_ref[MAX_DIM * V_WIDTH];
static float v_out[MAX_DIM * V_WIDTH];

static void test_kernels(void)
{
    static const size_t combos[][2] = {{1u, 1u}, {4u, 4u},    {8u, 3u},
                                       {3u, 8u}, {100u, 37u}, {37u, 100u}};
    static const fc_simd_backend_t backends[] = {FC_SIMD_SCALAR, FC_SIMD_SSE2, FC_SIMD_SSSE3,
                                                 FC_SIMD_AVX2, FC_SIMD_AVX512};
    int ok = 1;
    size_t bi = 0;
    for (bi = 0u; bi < sizeof(backends) / sizeof(backends[0]); bi++) {
        fc_simd_backend_t backend = backends[bi];
        if (!fc_simd_backend_is_supported(backend)) {
            printf("INFO: backend %s unsupported on this CPU, skipped\n",
                   fc_simd_backend_name(backend));
            continue;
        }
        float worst_h[3] = {0.0f, 0.0f, 0.0f};
        float worst_v[3] = {0.0f, 0.0f, 0.0f};
        int kind = 0;
        for (kind = 0; kind < 3; kind++) {
            size_t ci = 0;
            for (ci = 0u; ci < sizeof(combos) / sizeof(combos[0]); ci++) {
                size_t src_len = combos[ci][0];
                size_t dst_len = combos[ci][1];
                size_t i = 0;
                for (i = 0u; i < src_len; i++) {
                    h_src[i] = pattern_float(i + 7u);
                }
                size_t j = 0;
                for (j = 0u; j < src_len * V_WIDTH; j++) {
                    v_src[j] = pattern_float(j + 13u);
                }
                fc_simd_force_backend(FC_SIMD_SCALAR);
                fc_k_resize_h_f32(h_src, h_ref, src_len, dst_len, kind);
                fc_k_resize_v_f32(v_src, V_WIDTH, src_len, v_ref, dst_len, kind);

                fc_simd_force_backend(backend);
                fc_k_resize_h_f32(h_src, h_out, src_len, dst_len, kind);
                fc_k_resize_v_f32(v_src, V_WIDTH, src_len, v_out, dst_len, kind);
                float dh = max_abs_diff(h_out, h_ref, dst_len);
                float dv = max_abs_diff(v_out, v_ref, dst_len * V_WIDTH);
                if (dh > worst_h[kind]) {
                    worst_h[kind] = dh;
                }
                if (dv > worst_v[kind]) {
                    worst_v[kind] = dv;
                }
                if (dh > 0.5f || dv > 0.5f) {
                    ok = 0;
                }
                /* Range form (used by the parallel integration) must
                   agree with the scalar whole-plane result on its rows. */
                if (dst_len >= 3u) {
                    size_t begin = dst_len / 3u;
                    size_t end = dst_len - 1u;
                    memset(v_out, 0, sizeof(v_out));
                    fc_k_resize_v_f32_range(v_src, V_WIDTH, src_len, v_out, dst_len, kind, begin,
                                            end);
                    size_t r = 0;
                    for (r = begin; r < end; r++) {
                        float dr = max_abs_diff(v_out + r * V_WIDTH, v_ref + r * V_WIDTH, V_WIDTH);
                        if (dr > worst_v[kind]) {
                            worst_v[kind] = dr;
                        }
                        if (dr > 0.5f) {
                            ok = 0;
                        }
                    }
                }
            }
            printf("INFO: backend=%s kind=%s max_h_diff=%.6f max_v_diff=%.6f\n",
                   fc_simd_backend_name(backend), kind_name(kind), (double)worst_h[kind],
                   (double)worst_v[kind]);
        }
    }
    fc_simd_force_backend(FC_SIMD_AUTO);
    check(ok, "h/v kernels match scalar-forced dispatch within 0.5 (all combos/kinds)");
}

static void test_nearest_kernels(void)
{
    static const fc_simd_backend_t backends[] = {FC_SIMD_SCALAR, FC_SIMD_SSE2, FC_SIMD_SSSE3,
                                                 FC_SIMD_AVX2, FC_SIMD_AVX512};
    uint8_t src_row[100 * 4];
    uint8_t ref_row[100 * 4];
    uint8_t out_row[100 * 4];
    uint32_t col_map[100];
    int ok = 1;
    size_t i = 0;
    for (i = 0u; i < sizeof(src_row); i++) {
        src_row[i] = (uint8_t)((i * 37u + 11u) % 256u);
    }
    size_t d = 0;
    for (d = 0u; d < 100u; d++) {
        col_map[d] = (uint32_t)((d * 37u) / 100u); /* valid arbitrary map into 37 px */
    }
    size_t bi = 0;
    for (bi = 0u; bi < sizeof(backends) / sizeof(backends[0]); bi++) {
        fc_simd_backend_t backend = backends[bi];
        if (!fc_simd_backend_is_supported(backend)) {
            continue;
        }
        fc_simd_force_backend(FC_SIMD_SCALAR);
        fc_k_nearest_px4_row(src_row, col_map, ref_row, 100u);
        fc_simd_force_backend(backend);
        memset(out_row, 0, sizeof(out_row));
        fc_k_nearest_px4_row(src_row, col_map, out_row, 100u);
        if (memcmp(out_row, ref_row, 100u * 4u) != 0) {
            ok = 0;
        }
        size_t channels = 1u;
        for (channels = 1u; channels <= 4u; channels++) {
            fc_simd_force_backend(FC_SIMD_SCALAR);
            fc_k_nearest_px_row(src_row, col_map, ref_row, 100u, channels);
            fc_simd_force_backend(backend);
            memset(out_row, 0, sizeof(out_row));
            fc_k_nearest_px_row(src_row, col_map, out_row, 100u, channels);
            if (memcmp(out_row, ref_row, 100u * channels) != 0) {
                ok = 0;
            }
        }
    }
    fc_simd_force_backend(FC_SIMD_AUTO);
    check(ok, "nearest px4/generic kernels bitwise-match scalar (backends, channels 1..4)");
}

static int raw_equal(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->width != b->width || a->height != b->height ||
        a->format != b->format || a->data == NULL || b->data == NULL ||
        a->data_size != b->data_size) {
        return 0;
    }
    return memcmp(a->data, b->data, a->data_size) == 0;
}

static int max_byte_diff(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->data_size != b->data_size) {
        return 256;
    }
    int worst = 0;
    size_t i = 0;
    for (i = 0u; i < a->data_size; i++) {
        int diff = (int)a->data[i] - (int)b->data[i];
        if (diff < 0) {
            diff = -diff;
        }
        if (diff > worst) {
            worst = diff;
        }
    }
    return worst;
}

static fc_status_t make_pattern(uint32_t w, uint32_t h, fc_pixel_format_t format, fc_image_t **out)
{
    fc_image_t *image = NULL;
    fc_status_t status = fc_image_create(w, h, format, &image);
    if (status != FC_OK) {
        return status;
    }
    int channels = fc_image_num_channels(format);
    uint32_t y = 0;
    for (y = 0u; y < h; y++) {
        uint32_t x = 0;
        for (x = 0u; x < w; x++) {
            int c = 0;
            for (c = 0; c < channels; c++) {
                size_t idx = (size_t)y * (size_t)w + (size_t)x;
                image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels + (size_t)c] =
                    (uint8_t)((pattern_float(idx * 4u + (size_t)c) * 1.0f) + 0.5f);
            }
        }
    }
    *out = image;
    return FC_OK;
}

static void test_public_identity_and_uniform(void)
{
    static const fc_pixel_format_t formats[3] = {FC_PIXFMT_GRAY8, FC_PIXFMT_RGB24,
                                                 FC_PIXFMT_RGBA32};
    static const fc_resize_filter_t filters[4] = {FC_RESIZE_NEAREST, FC_RESIZE_BILINEAR,
                                                  FC_RESIZE_BICUBIC, FC_RESIZE_LANCZOS};
    static const uint8_t values[3][4] = {
        {200u, 0u, 0u, 0u}, {30u, 120u, 210u, 0u}, {30u, 120u, 210u, 77u}};
    int ok = 1;
    size_t f = 0;
    for (f = 0u; f < 3u; f++) {
        fc_image_t *image = NULL;
        if (make_pattern(9u, 7u, formats[f], &image) != FC_OK || image == NULL) {
            ok = 0;
            continue;
        }
        size_t fi = 0;
        for (fi = 0u; fi < 4u; fi++) {
            fc_image_t *out = NULL;
            if (fc_image_resize(image, image->width, image->height, filters[fi], &out) != FC_OK ||
                out == NULL || !raw_equal(out, image)) {
                ok = 0;
            }
            fc_image_destroy(out);
        }
        fc_image_destroy(image);
    }
    check(ok, "public resize same-size identity exact (gray8/rgb24/rgba32, all filters)");

    ok = 1;
    for (f = 0u; f < 3u; f++) {
        int channels = fc_image_num_channels(formats[f]);
        fc_image_t *image = NULL;
        if (fc_image_create(7u, 5u, formats[f], &image) != FC_OK || image == NULL) {
            ok = 0;
            continue;
        }
        uint32_t y = 0;
        for (y = 0u; y < image->height; y++) {
            uint32_t x = 0;
            for (x = 0u; x < image->width; x++) {
                int c = 0;
                for (c = 0; c < channels; c++) {
                    image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels +
                                (size_t)c] = values[f][c];
                }
            }
        }
        size_t fi = 0;
        for (fi = 0u; fi < 4u; fi++) {
            fc_image_t *out = NULL;
            if (fc_image_resize(image, 13u, 11u, filters[fi], &out) != FC_OK || out == NULL) {
                ok = 0;
                fc_image_destroy(out);
                continue;
            }
            uint32_t oy = 0;
            for (oy = 0u; oy < out->height; oy++) {
                uint32_t ox = 0;
                for (ox = 0u; ox < out->width; ox++) {
                    int c = 0;
                    for (c = 0; c < channels; c++) {
                        if (out->data[(size_t)oy * out->stride + (size_t)ox * (size_t)channels +
                                      (size_t)c] != values[f][c]) {
                            ok = 0;
                        }
                    }
                }
            }
            fc_image_destroy(out);
        }
        fc_image_destroy(image);
    }
    check(ok, "public resize uniform stays exact (all formats/filters)");
}

static uint8_t raw_at(const fc_image_t *image, uint32_t x, uint32_t y, int channel)
{
    int channels = fc_image_num_channels(image->format);
    return image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels + (size_t)channel];
}

static void test_public_lanczos_and_parallel(void)
{
    int ok = 1;
    fc_image_t *image = NULL;
    if (fc_image_create(100u, 100u, FC_PIXFMT_RGB24, &image) != FC_OK || image == NULL) {
        check(0, "build 100x100 gradient");
        return;
    }
    uint32_t y = 0;
    for (y = 0u; y < 100u; y++) {
        uint32_t x = 0;
        for (x = 0u; x < 100u; x++) {
            image->data[(size_t)y * image->stride + (size_t)x * 3u + 0u] =
                (uint8_t)(x * 255u / 99u);
            image->data[(size_t)y * image->stride + (size_t)x * 3u + 1u] =
                (uint8_t)(y * 255u / 99u);
            image->data[(size_t)y * image->stride + (size_t)x * 3u + 2u] =
                (uint8_t)((x + y) * 255u / 198u);
        }
    }
    fc_image_t *small = NULL;
    if (fc_image_resize(image, 10u, 10u, FC_RESIZE_LANCZOS, &small) != FC_OK || small == NULL) {
        ok = 0;
    } else {
        for (y = 0u; y < small->height; y++) {
            uint32_t x = 1u;
            for (x = 1u; x < small->width; x++) {
                if (raw_at(small, x, y, 0) < raw_at(small, x - 1u, y, 0)) {
                    ok = 0;
                }
            }
        }
        if (raw_at(small, 0u, 0u, 0) > 40u || raw_at(small, 9u, 0u, 0) < 200u) {
            ok = 0;
        }
    }
    check(ok, "public lanczos 100x100 -> 10x10 in range, monotonic");
    fc_image_destroy(small);
    fc_image_destroy(image);

    /* Parallel (128 rows >= 32) determinism and scalar-vs-best-backend
       agreement. Rows are independent so parallel==serial per backend;
       across kernels only the +-1 float tolerance is claimed. */
    fc_image_t *big = NULL;
    if (make_pattern(128u, 128u, FC_PIXFMT_RGBA32, &big) != FC_OK || big == NULL) {
        check(0, "build 128x128 pattern");
        return;
    }
    ok = 1;
    fc_image_t *scalar_a = NULL;
    fc_image_t *scalar_b = NULL;
    fc_image_t *best_a = NULL;
    fc_image_t *best_b = NULL;
    fc_simd_force_backend(FC_SIMD_SCALAR);
    if (fc_image_resize(big, 96u, 64u, FC_RESIZE_BILINEAR, &scalar_a) != FC_OK ||
        fc_image_resize(big, 96u, 64u, FC_RESIZE_BILINEAR, &scalar_b) != FC_OK) {
        ok = 0;
    }
    fc_simd_force_backend(FC_SIMD_AUTO);
    if (fc_image_resize(big, 96u, 64u, FC_RESIZE_BILINEAR, &best_a) != FC_OK ||
        fc_image_resize(big, 96u, 64u, FC_RESIZE_BILINEAR, &best_b) != FC_OK) {
        ok = 0;
    }
    if (scalar_a == NULL || scalar_b == NULL || best_a == NULL || best_b == NULL ||
        !raw_equal(scalar_a, scalar_b) || !raw_equal(best_a, best_b)) {
        ok = 0;
    }
    int cross = max_byte_diff(scalar_a, best_a);
    printf("INFO: public 128-row bilinear scalar-vs-best max byte diff=%d (backend %s)\n", cross,
           fc_simd_backend_name(fc_simd_current_backend()));
    if (cross > 1) {
        ok = 0;
    }
    check(ok, "public 128-row bilinear parallel deterministic, scalar vs best within 1");
    fc_image_destroy(scalar_a);
    fc_image_destroy(scalar_b);
    fc_image_destroy(best_a);
    fc_image_destroy(best_b);
    fc_image_destroy(big);
    fc_simd_force_backend(FC_SIMD_AUTO);
}

int main(void)
{
    fc_mem_stats_t baseline;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    test_kernels();
    test_nearest_kernels();
    test_public_identity_and_uniform();
    test_public_lanczos_and_parallel();
    fc_simd_force_backend(FC_SIMD_AUTO);
    fc_tpool_default_shutdown();

    fc_mem_stats_t end;
    memset(&end, 0, sizeof(end));
    fc_mem_get_stats(&end);
    check(end.live_allocations == baseline.live_allocations &&
              end.live_bytes == baseline.live_bytes,
          "no leaks (fc_mem live allocations/bytes back to baseline)");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
