#include "framecore/fc_alloc.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"

#include "../src/simd/fc_k_adjust.h"
#include "../src/simd/fc_k_alpha.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* Tolerance policy: SIMD kernels must match the scalar reference (and the
 * independent references below) within 1 per channel. Saturation 1.0 and
 * alpha opacity 0.0 (with dst alpha > 0) must be bitwise identity. */

static int failures = 0;
static int g_max_bc_diff = 0;
static int g_max_sat_diff = 0;
static int g_max_alpha_diff = 0;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        failures++;
    }
}

static uint32_t rng_state = 0u;

static uint8_t next_u8(void)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return (uint8_t)(rng_state >> 24);
}

static void fill_pattern(uint8_t *buf, size_t bytes, uint32_t seed)
{
    size_t i = 0;
    rng_state = seed;
    for (i = 0; i < bytes; i++) {
        buf[i] = next_u8();
    }
}

static int diff_u8(uint8_t a, uint8_t b)
{
    int ai = (int)a;
    int bi = (int)b;
    int d = ai > bi ? ai - bi : bi - ai;
    return d;
}

/* --- independent references ------------------------------------------- */

static uint8_t ref_clamp_round_double(double v)
{
    if (isnan(v)) {
        return 0u;
    }
    if (v <= 0.0) {
        return 0u;
    }
    if (v >= 255.0) {
        return 255u;
    }
    return (uint8_t)floor(v + 0.5);
}

static uint8_t ref_bc_channel(uint8_t v, int brightness, double contrast)
{
    double d = ((double)v / 255.0 - 0.5) * contrast + 0.5;
    double out = d * 255.0 + (double)brightness;
    return ref_clamp_round_double(out);
}

static uint8_t ref_clamp_round_f(float v)
{
    if (!(v > 0.0f)) {
        return 0u;
    }
    if (v >= 255.0f) {
        return 255u;
    }
    return (uint8_t)(v + 0.5f);
}

static void ref_saturation_pixel(uint8_t *p, float saturation)
{
    float r = (float)p[0];
    float g = (float)p[1];
    float b = (float)p[2];
    float luma = 0.299f * r + 0.587f * g + 0.114f * b;
    p[0] = ref_clamp_round_f(luma + saturation * (r - luma));
    p[1] = ref_clamp_round_f(luma + saturation * (g - luma));
    p[2] = ref_clamp_round_f(luma + saturation * (b - luma));
}

static void ref_alpha_pixel(uint8_t *dp, const uint8_t *sp, float opacity)
{
    float op = opacity;
    float fa = 0.0f;
    float ba = 0.0f;
    float oat = 0.0f;
    float ba_t = 0.0f;
    float oa = 0.0f;
    if (!(op >= 0.0f)) {
        op = 0.0f;
    } else if (op > 1.0f) {
        op = 1.0f;
    }
    fa = ((float)sp[3] / 255.0f) * op;
    ba = (float)dp[3] / 255.0f;
    oat = 1.0f - fa;
    ba_t = ba * oat;
    oa = fa + ba_t;
    if (!(oa > 0.0f)) {
        dp[0] = 0u;
        dp[1] = 0u;
        dp[2] = 0u;
        dp[3] = 0u;
        return;
    }
    dp[0] = ref_clamp_round_f(((float)sp[0] * fa + (float)dp[0] * ba_t) / oa);
    dp[1] = ref_clamp_round_f(((float)sp[1] * fa + (float)dp[1] * ba_t) / oa);
    dp[2] = ref_clamp_round_f(((float)sp[2] * fa + (float)dp[2] * ba_t) / oa);
    dp[3] = ref_clamp_round_f(oa * 255.0f);
}

/* --- buffer comparison ------------------------------------------------- */

/* Max per-byte diff over n bytes; when stride == 4, bytes at alpha_off are
 * compared exactly via *alpha_exact_out instead of counting toward diff. */
static int buffer_max_diff(const uint8_t *a, const uint8_t *b, size_t n, size_t stride,
                           size_t alpha_off, int *alpha_exact_out)
{
    size_t i = 0;
    int maxd = 0;
    int alpha_exact = 1;
    for (i = 0; i < n; i++) {
        int is_alpha = (stride == 4u) && ((i % stride) == alpha_off);
        int d = diff_u8(a[i], b[i]);
        if (is_alpha) {
            if (d != 0) {
                alpha_exact = 0;
            }
        } else if (d > maxd) {
            maxd = d;
        }
    }
    if (alpha_exact_out != NULL) {
        *alpha_exact_out = alpha_exact;
    }
    return maxd;
}

/* --- backend tables ---------------------------------------------------- */

typedef void (*fc_bc_fn)(uint8_t *row, size_t count, int brightness, float contrast);
typedef void (*fc_sat_fn)(uint8_t *row, size_t count, float saturation);
typedef void (*fc_alpha_fn)(uint8_t *dst_row, const uint8_t *src_row, size_t count, float opacity);

typedef struct {
    const char *name;
    fc_simd_backend_t backend;
    fc_bc_fn bc_rgb24;
    fc_bc_fn bc_rgba32;
    fc_bc_fn bc_gray8;
    fc_sat_fn sat_rgb24;
    fc_sat_fn sat_rgba32;
} adjust_backend_t;

typedef struct {
    const char *name;
    fc_simd_backend_t backend;
    fc_alpha_fn blend;
} alpha_backend_t;

static const adjust_backend_t adjust_backends[] = {
    {"scalar", FC_SIMD_SCALAR, fc_k_brightness_contrast_rgb24_scalar,
     fc_k_brightness_contrast_rgba32_scalar, fc_k_brightness_contrast_gray8_scalar,
     fc_k_saturation_rgb24_scalar, fc_k_saturation_rgba32_scalar},
    {"sse2", FC_SIMD_SSE2, fc_k_brightness_contrast_rgb24_sse2,
     fc_k_brightness_contrast_rgba32_sse2, fc_k_brightness_contrast_gray8_sse2,
     fc_k_saturation_rgb24_sse2, fc_k_saturation_rgba32_sse2},
    {"avx2", FC_SIMD_AVX2, fc_k_brightness_contrast_rgb24_avx2,
     fc_k_brightness_contrast_rgba32_avx2, fc_k_brightness_contrast_gray8_avx2,
     fc_k_saturation_rgb24_avx2, fc_k_saturation_rgba32_avx2},
    {"avx512", FC_SIMD_AVX512, fc_k_brightness_contrast_rgb24_avx512,
     fc_k_brightness_contrast_rgba32_avx512, fc_k_brightness_contrast_gray8_avx512,
     fc_k_saturation_rgb24_avx512, fc_k_saturation_rgba32_avx512},
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    {"neon", FC_SIMD_NEON, fc_k_brightness_contrast_rgb24_neon,
     fc_k_brightness_contrast_rgba32_neon, fc_k_brightness_contrast_gray8_neon,
     fc_k_saturation_rgb24_neon, fc_k_saturation_rgba32_neon},
#endif
};

static const alpha_backend_t alpha_backends[] = {
    {"scalar", FC_SIMD_SCALAR, fc_k_alpha_blend_rgba32_scalar},
    {"sse2", FC_SIMD_SSE2, fc_k_alpha_blend_rgba32_sse2},
    {"avx2", FC_SIMD_AVX2, fc_k_alpha_blend_rgba32_avx2},
    {"avx512", FC_SIMD_AVX512, fc_k_alpha_blend_rgba32_avx512},
#if defined(__aarch64__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    {"neon", FC_SIMD_NEON, fc_k_alpha_blend_rgba32_neon},
#endif
};

/* --- adjust tests ------------------------------------------------------- */

static void test_adjust_backend(const adjust_backend_t *be)
{
    static const size_t counts[] = {0u, 1u, 7u, 8u, 31u, 100u};
    static const int brightnesses[] = {-255, -10, 0, 37, 255};
    static const float contrasts[] = {0.0f, 0.5f, 1.0f, 1.7f, 3.0f};
    static const float saturations[] = {0.0f, 0.5f, 1.0f, 2.0f};
    uint8_t input[512];
    uint8_t expected[512];
    uint8_t work[512];
    int local_max_bc = 0;
    int local_max_sat = 0;
    int ok = 1;
    size_t ci = 0;
    size_t bi = 0;
    size_t ki = 0;
    size_t si = 0;

    if (be->backend != FC_SIMD_SCALAR && !fc_simd_backend_is_supported(be->backend)) {
        printf("SKIP: adjust backend %s unsupported\n", be->name);
        return;
    }

    for (ci = 0; ci < sizeof(counts) / sizeof(counts[0]); ci++) {
        size_t count = counts[ci];
        for (bi = 0; bi < sizeof(brightnesses) / sizeof(brightnesses[0]); bi++) {
            for (ki = 0; ki < sizeof(contrasts) / sizeof(contrasts[0]); ki++) {
                int brightness = brightnesses[bi];
                float contrast = contrasts[ki];
                double con = (double)contrast;
                size_t p = 0;
                int alpha_exact = 1;
                int d = 0;

                /* gray8 */
                fill_pattern(input, count, 1000u + (uint32_t)count);
                memcpy(expected, input, count);
                memcpy(work, input, count);
                for (p = 0; p < count; p++) {
                    expected[p] = ref_bc_channel(input[p], brightness, con);
                }
                be->bc_gray8(work, count, brightness, contrast);
                d = buffer_max_diff(work, expected, count, 1u, 0u, NULL);
                if (d > local_max_bc) {
                    local_max_bc = d;
                }
                if (d > 1) {
                    ok = 0;
                }

                /* rgb24 */
                fill_pattern(input, 3u * count, 2000u + (uint32_t)count);
                memcpy(expected, input, 3u * count);
                memcpy(work, input, 3u * count);
                for (p = 0; p < 3u * count; p++) {
                    expected[p] = ref_bc_channel(input[p], brightness, con);
                }
                be->bc_rgb24(work, count, brightness, contrast);
                d = buffer_max_diff(work, expected, 3u * count, 3u, 0u, NULL);
                if (d > local_max_bc) {
                    local_max_bc = d;
                }
                if (d > 1) {
                    ok = 0;
                }

                /* rgba32: alpha exact */
                fill_pattern(input, 4u * count, 3000u + (uint32_t)count);
                memcpy(expected, input, 4u * count);
                memcpy(work, input, 4u * count);
                for (p = 0; p < count; p++) {
                    size_t base = 4u * p;
                    expected[base + 0u] = ref_bc_channel(input[base + 0u], brightness, con);
                    expected[base + 1u] = ref_bc_channel(input[base + 1u], brightness, con);
                    expected[base + 2u] = ref_bc_channel(input[base + 2u], brightness, con);
                }
                be->bc_rgba32(work, count, brightness, contrast);
                d = buffer_max_diff(work, expected, 4u * count, 4u, 3u, &alpha_exact);
                if (d > local_max_bc) {
                    local_max_bc = d;
                }
                if (d > 1 || !alpha_exact) {
                    ok = 0;
                }
            }
        }

        for (si = 0; si < sizeof(saturations) / sizeof(saturations[0]); si++) {
            float saturation = saturations[si];
            size_t p = 0;
            int alpha_exact = 1;
            int d = 0;

            /* rgb24 */
            fill_pattern(input, 3u * count, 4000u + (uint32_t)count);
            memcpy(expected, input, 3u * count);
            memcpy(work, input, 3u * count);
            if (saturation != 1.0f) {
                for (p = 0; p < count; p++) {
                    ref_saturation_pixel(expected + 3u * p, saturation);
                }
            }
            be->sat_rgb24(work, count, saturation);
            if (saturation == 1.0f) {
                if (memcmp(work, input, 3u * count) != 0) {
                    ok = 0; /* bitwise identity required */
                }
            } else {
                d = buffer_max_diff(work, expected, 3u * count, 3u, 0u, NULL);
                if (d > local_max_sat) {
                    local_max_sat = d;
                }
                if (d > 1) {
                    ok = 0;
                }
                if (saturation == 0.0f) {
                    for (p = 0; p < count; p++) {
                        const uint8_t *wp = work + 3u * p;
                        if (diff_u8(wp[0], wp[1]) > 1 || diff_u8(wp[1], wp[2]) > 1) {
                            ok = 0; /* all channels must be the same luma byte (+-1) */
                        }
                    }
                }
            }

            /* rgba32: alpha exact, s=1 bitwise identity */
            fill_pattern(input, 4u * count, 5000u + (uint32_t)count);
            memcpy(expected, input, 4u * count);
            memcpy(work, input, 4u * count);
            if (saturation != 1.0f) {
                for (p = 0; p < count; p++) {
                    ref_saturation_pixel(expected + 4u * p, saturation);
                }
            }
            be->sat_rgba32(work, count, saturation);
            if (saturation == 1.0f) {
                if (memcmp(work, input, 4u * count) != 0) {
                    ok = 0;
                }
            } else {
                d = buffer_max_diff(work, expected, 4u * count, 4u, 3u, &alpha_exact);
                if (d > local_max_sat) {
                    local_max_sat = d;
                }
                if (d > 1 || !alpha_exact) {
                    ok = 0;
                }
                if (saturation == 0.0f) {
                    for (p = 0; p < count; p++) {
                        const uint8_t *wp = work + 4u * p;
                        if (diff_u8(wp[0], wp[1]) > 1 || diff_u8(wp[1], wp[2]) > 1) {
                            ok = 0;
                        }
                    }
                }
            }
        }
    }

    if (local_max_bc > g_max_bc_diff) {
        g_max_bc_diff = local_max_bc;
    }
    if (local_max_sat > g_max_sat_diff) {
        g_max_sat_diff = local_max_sat;
    }
    printf("%s: adjust backend=%s max_bc_diff=%d max_sat_diff=%d\n", ok ? "PASS" : "FAIL", be->name,
           local_max_bc, local_max_sat);
    if (!ok) {
        failures++;
    }
}

/* --- alpha tests -------------------------------------------------------- */

static void test_alpha_backend(const alpha_backend_t *be)
{
    static const size_t counts[] = {0u, 1u, 7u, 8u, 31u, 100u};
    static const float opacities[] = {0.0f, 0.25f, 1.0f};
    uint8_t src[512];
    uint8_t dst_in[512];
    uint8_t expected[512];
    uint8_t work[512];
    int local_max = 0;
    int ok = 1;
    size_t ci = 0;
    size_t oi = 0;

    if (be->backend != FC_SIMD_SCALAR && !fc_simd_backend_is_supported(be->backend)) {
        printf("SKIP: alpha backend %s unsupported\n", be->name);
        return;
    }

    for (ci = 0; ci < sizeof(counts) / sizeof(counts[0]); ci++) {
        size_t count = counts[ci];
        size_t p = 0;
        fill_pattern(src, 4u * count, 6000u + (uint32_t)count);
        fill_pattern(dst_in, 4u * count, 7000u + (uint32_t)count);
        /* deterministic alpha extremes: 0, 255, and a spread */
        for (p = 0; p < count; p++) {
            if ((p % 5u) == 0u) {
                src[4u * p + 3u] = 0u;
            } else if ((p % 7u) == 0u) {
                src[4u * p + 3u] = 255u;
            }
            if ((p % 4u) == 0u) {
                dst_in[4u * p + 3u] = 0u;
            } else if ((p % 6u) == 0u) {
                dst_in[4u * p + 3u] = 255u;
            }
        }
        for (oi = 0; oi < sizeof(opacities) / sizeof(opacities[0]); oi++) {
            float opacity = opacities[oi];
            int d = 0;
            memcpy(expected, dst_in, 4u * count);
            memcpy(work, dst_in, 4u * count);
            for (p = 0; p < count; p++) {
                ref_alpha_pixel(expected + 4u * p, src + 4u * p, opacity);
            }
            be->blend(work, src, count, opacity);
            d = buffer_max_diff(work, expected, 4u * count, 4u, 3u, NULL);
            if (d > local_max) {
                local_max = d;
            }
            if (d > 1) {
                ok = 0;
            }
        }

        /* opacity 0 with dst alpha > 0 everywhere: bitwise unchanged */
        {
            uint8_t dst_opaque[512];
            memcpy(dst_opaque, dst_in, 4u * count);
            for (p = 0; p < count; p++) {
                dst_opaque[4u * p + 3u] = (uint8_t)(dst_opaque[4u * p + 3u] | 1u);
            }
            memcpy(work, dst_opaque, 4u * count);
            be->blend(work, src, count, 0.0f);
            if (memcmp(work, dst_opaque, 4u * count) != 0) {
                ok = 0;
            }
        }
    }

    if (local_max > g_max_alpha_diff) {
        g_max_alpha_diff = local_max;
    }
    printf("%s: alpha backend=%s max_diff=%d\n", ok ? "PASS" : "FAIL", be->name, local_max);
    if (!ok) {
        failures++;
    }
}

/* Scalar kernel vs the existing fc_alpha_blend_pixel (double math): <= 1. */
static void test_alpha_vs_blend_pixel(void)
{
    uint8_t src[512];
    uint8_t dst_in[512];
    uint8_t work[512];
    size_t count = 100u;
    size_t p = 0;
    int ok = 1;
    int maxd = 0;
    fill_pattern(src, 4u * count, 8000u);
    fill_pattern(dst_in, 4u * count, 9000u);
    for (p = 0; p < count; p++) {
        fc_pixel_t fg;
        fc_pixel_t bg;
        fc_pixel_t want;
        if ((p % 5u) == 0u) {
            src[4u * p + 3u] = 0u;
        }
        if ((p % 4u) == 0u) {
            dst_in[4u * p + 3u] = 0u;
        }
        fg.r = src[4u * p + 0u];
        fg.g = src[4u * p + 1u];
        fg.b = src[4u * p + 2u];
        fg.a = src[4u * p + 3u];
        bg.r = dst_in[4u * p + 0u];
        bg.g = dst_in[4u * p + 1u];
        bg.b = dst_in[4u * p + 2u];
        bg.a = dst_in[4u * p + 3u];
        want = fc_alpha_blend_pixel(fg, bg, 1.0f);
        work[4u * p + 0u] = want.r;
        work[4u * p + 1u] = want.g;
        work[4u * p + 2u] = want.b;
        work[4u * p + 3u] = want.a;
    }
    {
        uint8_t got[512];
        memcpy(got, dst_in, 4u * count);
        fc_k_alpha_blend_rgba32_scalar(got, src, count, 1.0f);
        maxd = buffer_max_diff(got, work, 4u * count, 0u, 0u, NULL);
        if (maxd > 1) {
            ok = 0;
        }
    }
    printf("%s: alpha scalar vs fc_alpha_blend_pixel max_diff=%d\n", ok ? "PASS" : "FAIL", maxd);
    if (!ok) {
        failures++;
    }
}

/* --- dispatch tests ----------------------------------------------------- */

static void test_dispatch(void)
{
    static const fc_simd_backend_t forced[] = {FC_SIMD_SCALAR, FC_SIMD_SSE2,   FC_SIMD_SSSE3,
                                               FC_SIMD_AVX2,   FC_SIMD_AVX512, FC_SIMD_NEON,
                                               FC_SIMD_AUTO};
    static const size_t counts[] = {0u, 1u, 7u, 31u, 100u};
    uint8_t input[512];
    uint8_t expected[512];
    uint8_t work[512];
    uint8_t src[512];
    int ok = 1;
    size_t fi = 0;

    for (fi = 0; fi < sizeof(forced) / sizeof(forced[0]); fi++) {
        size_t ci = 0;
        (void)fc_simd_force_backend(forced[fi]);
        for (ci = 0; ci < sizeof(counts) / sizeof(counts[0]); ci++) {
            size_t count = counts[ci];
            size_t p = 0;
            int d = 0;

            fill_pattern(input, 3u * count, 11000u + (uint32_t)count);
            memcpy(expected, input, 3u * count);
            memcpy(work, input, 3u * count);
            for (p = 0; p < 3u * count; p++) {
                expected[p] = ref_bc_channel(input[p], 37, 1.7);
            }
            fc_k_brightness_contrast_rgb24(work, count, 37, 1.7f);
            d = buffer_max_diff(work, expected, 3u * count, 3u, 0u, NULL);
            if (d > 1) {
                ok = 0;
            }

            fill_pattern(input, 4u * count, 12000u + (uint32_t)count);
            memcpy(expected, input, 4u * count);
            memcpy(work, input, 4u * count);
            for (p = 0; p < count; p++) {
                ref_saturation_pixel(expected + 4u * p, 0.5f);
            }
            fc_k_saturation_rgba32(work, count, 0.5f);
            d = buffer_max_diff(work, expected, 4u * count, 4u, 3u, NULL);
            if (d > 1) {
                ok = 0;
            }

            fill_pattern(src, 4u * count, 13000u + (uint32_t)count);
            fill_pattern(input, 4u * count, 14000u + (uint32_t)count);
            memcpy(expected, input, 4u * count);
            memcpy(work, input, 4u * count);
            for (p = 0; p < count; p++) {
                ref_alpha_pixel(expected + 4u * p, src + 4u * p, 0.25f);
            }
            fc_k_alpha_blend_rgba32(work, src, count, 0.25f);
            d = buffer_max_diff(work, expected, 4u * count, 4u, 3u, NULL);
            if (d > 1) {
                ok = 0;
            }
        }
    }
    (void)fc_simd_force_backend(FC_SIMD_AUTO);
    printf("%s: dispatch via fc_simd_force_backend x {scalar,sse2,ssse3,avx2,avx512,neon,auto}\n",
           ok ? "PASS" : "FAIL");
    if (!ok) {
        failures++;
    }
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t now;
    size_t i = 0;

    memset(&base, 0, sizeof(base));
    memset(&now, 0, sizeof(now));
    fc_mem_get_stats(&base);

    printf("current backend=%s best=%s\n", fc_simd_backend_name(fc_simd_current_backend()),
           fc_simd_backend_name(fc_simd_best_backend()));

    for (i = 0; i < sizeof(adjust_backends) / sizeof(adjust_backends[0]); i++) {
        test_adjust_backend(&adjust_backends[i]);
    }
    for (i = 0; i < sizeof(alpha_backends) / sizeof(alpha_backends[0]); i++) {
        test_alpha_backend(&alpha_backends[i]);
    }
    test_alpha_vs_blend_pixel();
    test_dispatch();

    /* NULL / zero-count no-ops must not crash */
    fc_k_brightness_contrast_rgb24(NULL, 0u, 0, 1.0f);
    fc_k_brightness_contrast_rgba32(NULL, 5u, 0, 1.0f);
    fc_k_saturation_rgb24(NULL, 3u, 0.5f);
    fc_k_alpha_blend_rgba32(NULL, NULL, 3u, 0.5f);
    check(1, "NULL row kernels are no-ops (no crash)");

    fc_mem_get_stats(&now);
    check(now.live_allocations == base.live_allocations && now.live_bytes == base.live_bytes,
          "no leaks (live allocations/bytes back to baseline)");
    if (now.live_allocations != base.live_allocations || now.live_bytes != base.live_bytes) {
        printf("  baseline live=%zu bytes=%zu, now live=%zu bytes=%zu\n", base.live_allocations,
               base.live_bytes, now.live_allocations, now.live_bytes);
    }

    printf("observed maxima: brightness_contrast=%d saturation=%d alpha=%d (tolerance 1)\n",
           g_max_bc_diff, g_max_sat_diff, g_max_alpha_diff);

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
