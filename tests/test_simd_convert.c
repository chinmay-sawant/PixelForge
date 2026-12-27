#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"

#include "../src/simd/fc_k_convert.h"

/* Kernel tests compare every backend against the scalar reference
 * bitwise; public-API tests compare fc_image_convert/fc_image_fill
 * against a get/set-pixel reference computed here, including a
 * parallel-sized (64-row) image. */

static int g_checks = 0;
static int g_failures = 0;
static uint8_t g_src[1024];
static uint8_t g_ref[1024];
static uint8_t g_out[1024];
static uint8_t g_expected[4096];
static uint32_t g_rng = 1u;
static int g_have_sse2 = 0;
static int g_have_avx2 = 0;
static int g_have_avx512 = 0;
static int g_have_neon = 0;

static void rng_seed(uint32_t seed)
{
    g_rng = seed != 0u ? seed : 1u;
}

static uint8_t rng_byte(void)
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return (uint8_t)(g_rng >> 24);
}

static void fill_pattern(uint8_t *buf, size_t nbytes, uint32_t seed)
{
    size_t i;
    rng_seed(seed);
    for (i = 0; i < nbytes; ++i) {
        buf[i] = rng_byte();
    }
}

static void check_true(const char *label, int cond)
{
    ++g_checks;
    if (!cond) {
        ++g_failures;
        printf("FAIL: %s\n", label);
    }
}

static void check_mem_eq(const char *label, const uint8_t *expected, const uint8_t *actual,
                         size_t nbytes)
{
    size_t i;

    ++g_checks;
    if (nbytes == 0u || memcmp(expected, actual, nbytes) == 0) {
        return;
    }
    ++g_failures;
    for (i = 0; i < nbytes; ++i) {
        if (expected[i] != actual[i]) {
            printf("FAIL: %s (first diff at byte %zu: expected %u got %u)\n", label, i,
                   (unsigned)expected[i], (unsigned)actual[i]);
            return;
        }
    }
}

typedef void (*cvt_simple_fn)(const uint8_t *src, uint8_t *dst, size_t count);
typedef void (*cvt_luma_fn)(const uint8_t *src, uint8_t *dst, size_t count, int bgr_order);
typedef void (*cvt_fill_fn)(uint8_t *dst, size_t count, size_t channels, const uint8_t pixel[4]);

struct forced_backend {
    fc_simd_backend_t backend;
    const char *name;
};

static const struct forced_backend g_forced[] = {
    {FC_SIMD_SCALAR, "scalar"}, {FC_SIMD_SSE2, "sse2"},     {FC_SIMD_SSSE3, "ssse3"},
    {FC_SIMD_AVX2, "avx2"},     {FC_SIMD_AVX512, "avx512"}, {FC_SIMD_NEON, "neon"},
    {FC_SIMD_AUTO, "auto"},
};

static void check_simple_source(const char *backend_name, cvt_simple_fn fn, const char *kernel,
                                size_t count, size_t dst_bytes)
{
    char label[192];
    memset(g_out, 0x3C, sizeof(g_out));
    fn(g_src, g_out, count);
    snprintf(label, sizeof(label), "%s %s count=%zu", backend_name, kernel, count);
    check_mem_eq(label, g_ref, g_out, dst_bytes);
}

static void check_simple_dispatch(const char *kernel, cvt_simple_fn fn, size_t count,
                                  size_t dst_bytes)
{
    size_t f;

    for (f = 0u; f < sizeof(g_forced) / sizeof(g_forced[0]); ++f) {
        char label[192];
        check_true("force backend for dispatch",
                   fc_simd_force_backend(g_forced[f].backend) == FC_OK);
        memset(g_out, 0x3C, sizeof(g_out));
        fn(g_src, g_out, count);
        snprintf(label, sizeof(label), "dispatch[%s] %s count=%zu", g_forced[f].name, kernel,
                 count);
        check_mem_eq(label, g_ref, g_out, dst_bytes);
        check_true("force AUTO after dispatch", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
    }
}

struct simple_case {
    const char *name;
    size_t src_bpp;
    size_t dst_bpp;
    cvt_simple_fn scalar;
    cvt_simple_fn sse2;
    cvt_simple_fn avx2;
    cvt_simple_fn avx512;
    cvt_simple_fn neon;
    cvt_simple_fn pub;
};

static const struct simple_case g_simple_cases[] = {
    {"rgba_to_rgb", 4u, 3u, fc_k_rgba_to_rgb_scalar, fc_k_rgba_to_rgb_sse2, fc_k_rgba_to_rgb_avx2,
     fc_k_rgba_to_rgb_avx512, fc_k_rgba_to_rgb_neon, fc_k_rgba_to_rgb},
    {"rgb_to_rgba", 3u, 4u, fc_k_rgb_to_rgba_scalar, fc_k_rgb_to_rgba_sse2, fc_k_rgb_to_rgba_avx2,
     fc_k_rgb_to_rgba_avx512, fc_k_rgb_to_rgba_neon, fc_k_rgb_to_rgba},
    {"bgra_to_rgb", 4u, 3u, fc_k_bgra_to_rgb_scalar, fc_k_bgra_to_rgb_sse2, fc_k_bgra_to_rgb_avx2,
     fc_k_bgra_to_rgb_avx512, fc_k_bgra_to_rgb_neon, fc_k_bgra_to_rgb},
    {"rgb_to_bgr", 3u, 3u, fc_k_rgb_to_bgr_scalar, fc_k_rgb_to_bgr_sse2, fc_k_rgb_to_bgr_avx2,
     fc_k_rgb_to_bgr_avx512, fc_k_rgb_to_bgr_neon, fc_k_rgb_to_bgr},
    {"bgr_to_rgba", 3u, 4u, fc_k_bgr_to_rgba_scalar, fc_k_bgr_to_rgba_sse2, fc_k_bgr_to_rgba_avx2,
     fc_k_bgr_to_rgba_avx512, fc_k_bgr_to_rgba_neon, fc_k_bgr_to_rgba},
    {"rgba_to_bgra", 4u, 4u, fc_k_rgba_to_bgra_scalar, fc_k_rgba_to_bgra_sse2,
     fc_k_rgba_to_bgra_avx2, fc_k_rgba_to_bgra_avx512, fc_k_rgba_to_bgra_neon, fc_k_rgba_to_bgra},
    {"gray_to_rgb", 1u, 3u, fc_k_gray_to_rgb_scalar, fc_k_gray_to_rgb_sse2, fc_k_gray_to_rgb_avx2,
     fc_k_gray_to_rgb_avx512, fc_k_gray_to_rgb_neon, fc_k_gray_to_rgb},
    {"gray_to_rgba", 1u, 4u, fc_k_gray_to_rgba_scalar, fc_k_gray_to_rgba_sse2,
     fc_k_gray_to_rgba_avx2, fc_k_gray_to_rgba_avx512, fc_k_gray_to_rgba_neon, fc_k_gray_to_rgba},
    {"gray_to_bgra", 1u, 4u, fc_k_gray_to_bgra_scalar, fc_k_gray_to_bgra_sse2,
     fc_k_gray_to_bgra_avx2, fc_k_gray_to_bgra_avx512, fc_k_gray_to_bgra_neon, fc_k_gray_to_bgra},
    {"grayalpha_to_gray", 2u, 1u, fc_k_grayalpha_to_gray_scalar, fc_k_grayalpha_to_gray_sse2,
     fc_k_grayalpha_to_gray_avx2, fc_k_grayalpha_to_gray_avx512, fc_k_grayalpha_to_gray_neon,
     fc_k_grayalpha_to_gray},
    {"gray_to_grayalpha", 1u, 2u, fc_k_gray_to_grayalpha_scalar, fc_k_gray_to_grayalpha_sse2,
     fc_k_gray_to_grayalpha_avx2, fc_k_gray_to_grayalpha_avx512, fc_k_gray_to_grayalpha_neon,
     fc_k_gray_to_grayalpha},
};

struct luma_case {
    const char *name;
    size_t src_bpp;
    cvt_luma_fn scalar;
    cvt_luma_fn sse2;
    cvt_luma_fn avx2;
    cvt_luma_fn avx512;
    cvt_luma_fn neon;
    cvt_luma_fn pub;
};

static const struct luma_case g_luma_cases[] = {
    {"rgb3_to_gray", 3u, fc_k_rgb3_to_gray_scalar, fc_k_rgb3_to_gray_sse2, fc_k_rgb3_to_gray_avx2,
     fc_k_rgb3_to_gray_avx512, fc_k_rgb3_to_gray_neon, fc_k_rgb3_to_gray},
    {"rgba4_to_gray", 4u, fc_k_rgba4_to_gray_scalar, fc_k_rgba4_to_gray_sse2,
     fc_k_rgba4_to_gray_avx2, fc_k_rgba4_to_gray_avx512, fc_k_rgba4_to_gray_neon,
     fc_k_rgba4_to_gray},
};

static const size_t g_counts[] = {0u, 1u, 2u, 3u, 7u, 8u, 15u, 16u, 31u, 100u};

static void test_simple_cases(void)
{
    size_t ci;
    size_t ni;

    for (ci = 0u; ci < sizeof(g_simple_cases) / sizeof(g_simple_cases[0]); ++ci) {
        const struct simple_case *tc = &g_simple_cases[ci];
        for (ni = 0u; ni < sizeof(g_counts) / sizeof(g_counts[0]); ++ni) {
            const size_t count = g_counts[ni];
            const size_t dst_bytes = count * tc->dst_bpp;
            fill_pattern(g_src, count * tc->src_bpp,
                         (uint32_t)(0x1000u + ci * 7919u + count * 131u));
            memset(g_ref, 0xA5, sizeof(g_ref));
            tc->scalar(g_src, g_ref, count);
            if (g_have_sse2) {
                check_simple_source("sse2", tc->sse2, tc->name, count, dst_bytes);
            }
            if (g_have_avx2) {
                check_simple_source("avx2", tc->avx2, tc->name, count, dst_bytes);
            }
            if (g_have_avx512) {
                check_simple_source("avx512", tc->avx512, tc->name, count, dst_bytes);
            }
            if (g_have_neon) {
                check_simple_source("neon", tc->neon, tc->name, count, dst_bytes);
            }
            check_simple_dispatch(tc->name, tc->pub, count, dst_bytes);
        }
        printf("done simple kernel %s\n", tc->name);
    }
}

static void test_luma_cases(void)
{
    size_t ci;
    size_t ni;
    int bgr;

    for (ci = 0u; ci < sizeof(g_luma_cases) / sizeof(g_luma_cases[0]); ++ci) {
        const struct luma_case *tc = &g_luma_cases[ci];
        for (bgr = 0; bgr <= 1; ++bgr) {
            for (ni = 0u; ni < sizeof(g_counts) / sizeof(g_counts[0]); ++ni) {
                const size_t count = g_counts[ni];
                char label[192];
                size_t f;
                fill_pattern(
                    g_src, count * tc->src_bpp,
                    (uint32_t)(0x5000u + ci * 104729u + (uint32_t)bgr * 977u + count * 17u));
                memset(g_ref, 0xA5, sizeof(g_ref));
                tc->scalar(g_src, g_ref, count, bgr);
                if (g_have_sse2) {
                    memset(g_out, 0x3C, sizeof(g_out));
                    tc->sse2(g_src, g_out, count, bgr);
                    snprintf(label, sizeof(label), "sse2 %s bgr=%d count=%zu", tc->name, bgr,
                             count);
                    check_mem_eq(label, g_ref, g_out, count);
                }
                if (g_have_avx2) {
                    memset(g_out, 0x3C, sizeof(g_out));
                    tc->avx2(g_src, g_out, count, bgr);
                    snprintf(label, sizeof(label), "avx2 %s bgr=%d count=%zu", tc->name, bgr,
                             count);
                    check_mem_eq(label, g_ref, g_out, count);
                }
                if (g_have_avx512) {
                    memset(g_out, 0x3C, sizeof(g_out));
                    tc->avx512(g_src, g_out, count, bgr);
                    snprintf(label, sizeof(label), "avx512 %s bgr=%d count=%zu", tc->name, bgr,
                             count);
                    check_mem_eq(label, g_ref, g_out, count);
                }
                if (g_have_neon) {
                    memset(g_out, 0x3C, sizeof(g_out));
                    tc->neon(g_src, g_out, count, bgr);
                    snprintf(label, sizeof(label), "neon %s bgr=%d count=%zu", tc->name, bgr,
                             count);
                    check_mem_eq(label, g_ref, g_out, count);
                }
                for (f = 0u; f < sizeof(g_forced) / sizeof(g_forced[0]); ++f) {
                    check_true("force backend luma",
                               fc_simd_force_backend(g_forced[f].backend) == FC_OK);
                    memset(g_out, 0x3C, sizeof(g_out));
                    tc->pub(g_src, g_out, count, bgr);
                    snprintf(label, sizeof(label), "dispatch[%s] %s bgr=%d count=%zu",
                             g_forced[f].name, tc->name, bgr, count);
                    check_mem_eq(label, g_ref, g_out, count);
                    check_true("force AUTO luma", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
                }
            }
        }
        printf("done luma kernel %s\n", tc->name);
    }
}

static void test_known_luma_values(void)
{
    static const uint8_t rgb_pixels[12] = {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
    static const uint8_t expected[4] = {76, 150, 29, 255};
    static const uint8_t rgba_red[4] = {255, 0, 0, 128};
    static const uint8_t bgr_red[3] = {0, 0, 255};
    size_t f;

    memset(g_out, 0, sizeof(g_out));
    fc_k_rgb3_to_gray_scalar(rgb_pixels, g_out, 4u, 0);
    check_mem_eq("known luma scalar RGB primaries", expected, g_out, 4u);
    fc_k_rgba4_to_gray_scalar(rgba_red, g_out, 1u, 0);
    check_true("known luma scalar RGBA red", g_out[0] == 76);
    fc_k_rgb3_to_gray_scalar(bgr_red, g_out, 1u, 1);
    check_true("known luma scalar BGR-order red", g_out[0] == 76);
    fc_k_rgb3_to_gray_scalar(bgr_red, g_out, 1u, 0);
    check_true("known luma scalar blue in RGB order", g_out[0] == 29);

    for (f = 0u; f < sizeof(g_forced) / sizeof(g_forced[0]); ++f) {
        char label[128];
        check_true("force backend known luma", fc_simd_force_backend(g_forced[f].backend) == FC_OK);
        memset(g_out, 0, sizeof(g_out));
        fc_k_rgb3_to_gray(rgb_pixels, g_out, 4u, 0);
        snprintf(label, sizeof(label), "known luma dispatch[%s]", g_forced[f].name);
        check_mem_eq(label, expected, g_out, 4u);
        memset(g_out, 0, sizeof(g_out));
        fc_k_rgba4_to_gray(rgba_red, g_out, 1u, 0);
        check_true("known luma dispatch RGBA red 76", g_out[0] == 76);
        check_true("force AUTO known luma", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
    }
}

static void test_fill_cases(void)
{
    static const uint8_t pattern[4] = {9, 80, 200, 255};
    struct fill_case {
        const char *name;
        cvt_fill_fn fn;
    };
    const struct fill_case direct[] = {
        {"sse2", fc_k_fill_pixels_sse2},
        {"avx2", fc_k_fill_pixels_avx2},
        {"avx512", fc_k_fill_pixels_avx512},
        {"neon", fc_k_fill_pixels_neon},
    };
    size_t channels;
    size_t ni;
    size_t k;

    for (channels = 1u; channels <= 4u; ++channels) {
        for (ni = 0u; ni < sizeof(g_counts) / sizeof(g_counts[0]); ++ni) {
            const size_t count = g_counts[ni];
            const size_t dst_bytes = count * channels;
            size_t i;
            size_t c;
            memset(g_ref, 0xA5, sizeof(g_ref));
            fc_k_fill_pixels_scalar(g_ref, count, channels, pattern);
            memset(g_expected, 0xA5, sizeof(g_expected));
            for (i = 0; i < count; ++i) {
                for (c = 0; c < channels; ++c) {
                    g_expected[i * channels + c] = pattern[c];
                }
            }
            {
                char label[160];
                snprintf(label, sizeof(label), "fill scalar semantics ch=%zu count=%zu", channels,
                         count);
                check_mem_eq(label, g_expected, g_ref, dst_bytes);
            }
            for (k = 0u; k < sizeof(direct) / sizeof(direct[0]); ++k) {
                int supported = 0;
                char label[192];
                if (k == 0u) {
                    supported = g_have_sse2;
                } else if (k == 1u) {
                    supported = g_have_avx2;
                } else if (k == 2u) {
                    supported = g_have_avx512;
                } else {
                    supported = g_have_neon;
                }
                if (!supported) {
                    continue;
                }
                memset(g_out, 0x3C, sizeof(g_out));
                direct[k].fn(g_out, count, channels, pattern);
                snprintf(label, sizeof(label), "%s fill ch=%zu count=%zu", direct[k].name, channels,
                         count);
                check_mem_eq(label, g_ref, g_out, dst_bytes);
            }
            for (k = 0u; k < sizeof(g_forced) / sizeof(g_forced[0]); ++k) {
                char label[192];
                check_true("force backend fill",
                           fc_simd_force_backend(g_forced[k].backend) == FC_OK);
                memset(g_out, 0x3C, sizeof(g_out));
                fc_k_fill_pixels(g_out, count, channels, pattern);
                snprintf(label, sizeof(label), "dispatch[%s] fill ch=%zu count=%zu",
                         g_forced[k].name, channels, count);
                check_mem_eq(label, g_ref, g_out, dst_bytes);
                check_true("force AUTO fill", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
            }
        }
        printf("done fill channels=%zu\n", channels);
    }
}

static uint8_t ref_luma(fc_pixel_t px)
{
    uint32_t sum = 299u * (uint32_t)px.r + 587u * (uint32_t)px.g + 114u * (uint32_t)px.b + 500u;
    return (uint8_t)(sum / 1000u);
}

static void ref_encode(uint8_t *dst, fc_pixel_format_t format, fc_pixel_t px)
{
    switch (format) {
    case FC_PIXFMT_GRAY8:
        dst[0] = px.r;
        break;
    case FC_PIXFMT_GRAY_ALPHA8:
        dst[0] = px.r;
        dst[1] = px.a;
        break;
    case FC_PIXFMT_RGB24:
        dst[0] = px.r;
        dst[1] = px.g;
        dst[2] = px.b;
        break;
    case FC_PIXFMT_BGR24:
        dst[0] = px.b;
        dst[1] = px.g;
        dst[2] = px.r;
        break;
    case FC_PIXFMT_RGBA32:
        dst[0] = px.r;
        dst[1] = px.g;
        dst[2] = px.b;
        dst[3] = px.a;
        break;
    case FC_PIXFMT_BGRA32:
        dst[0] = px.b;
        dst[1] = px.g;
        dst[2] = px.r;
        dst[3] = px.a;
        break;
    case FC_PIXFMT_UNKNOWN:
    default:
        break;
    }
}

static const char *format_name(fc_pixel_format_t format)
{
    switch (format) {
    case FC_PIXFMT_GRAY8:
        return "GRAY8";
    case FC_PIXFMT_GRAY_ALPHA8:
        return "GRAY_ALPHA8";
    case FC_PIXFMT_RGB24:
        return "RGB24";
    case FC_PIXFMT_BGR24:
        return "BGR24";
    case FC_PIXFMT_RGBA32:
        return "RGBA32";
    case FC_PIXFMT_BGRA32:
        return "BGRA32";
    case FC_PIXFMT_UNKNOWN:
    default:
        return "UNKNOWN";
    }
}

static void test_public_convert_pairs(void)
{
    static const fc_pixel_format_t formats[] = {FC_PIXFMT_GRAY8,  FC_PIXFMT_GRAY_ALPHA8,
                                                FC_PIXFMT_RGB24,  FC_PIXFMT_BGR24,
                                                FC_PIXFMT_RGBA32, FC_PIXFMT_BGRA32};
    const uint32_t width = 17u;
    const uint32_t height = 9u;
    size_t si;
    size_t di;

    for (si = 0u; si < sizeof(formats) / sizeof(formats[0]); ++si) {
        fc_image_t *src = NULL;
        char label[192];
        snprintf(label, sizeof(label), "pairs create %s", format_name(formats[si]));
        check_true(label,
                   fc_image_create(width, height, formats[si], &src) == FC_OK && src != NULL);
        if (src == NULL) {
            continue;
        }
        fill_pattern(src->data, src->data_size, (uint32_t)(0xABC0u + si * 331u));
        for (di = 0u; di < sizeof(formats) / sizeof(formats[0]); ++di) {
            const fc_pixel_format_t dst_format = formats[di];
            const int dst_channels = fc_image_num_channels(dst_format);
            const int dst_is_gray =
                dst_format == FC_PIXFMT_GRAY8 || dst_format == FC_PIXFMT_GRAY_ALPHA8;
            fc_image_t *dst = NULL;
            uint32_t x;
            uint32_t y;
            snprintf(label, sizeof(label), "convert %s -> %s", format_name(formats[si]),
                     format_name(dst_format));
            check_true(label, fc_image_convert(src, dst_format, &dst) == FC_OK && dst != NULL);
            if (dst == NULL) {
                continue;
            }
            check_true("pair result dims/format",
                       dst->width == width && dst->height == height && dst->format == dst_format &&
                           dst->stride == (size_t)width * (size_t)dst_channels &&
                           dst->data_size == dst->stride * (size_t)height);
            memset(g_expected, 0xA5, sizeof(g_expected));
            for (y = 0u; y < height; ++y) {
                for (x = 0u; x < width; ++x) {
                    fc_pixel_t px;
                    size_t off = ((size_t)y * (size_t)width + (size_t)x) * (size_t)dst_channels;
                    check_true("pair ref get_pixel", fc_image_get_pixel(src, x, y, &px) == FC_OK);
                    if (dst_is_gray) {
                        uint8_t gray = ref_luma(px);
                        px.r = gray;
                        px.g = gray;
                        px.b = gray;
                    }
                    ref_encode(g_expected + off, dst_format, px);
                }
            }
            snprintf(label, sizeof(label), "pair bytes %s -> %s", format_name(formats[si]),
                     format_name(dst_format));
            check_mem_eq(label, g_expected, dst->data, dst->data_size);
            fc_image_destroy(dst);
        }
        fc_image_destroy(src);
        printf("done pairs from %s\n", format_name(formats[si]));
    }
}

static void test_parallel_sized_image(void)
{
    fc_image_t *src = NULL;
    fc_image_t *dst_scalar = NULL;
    fc_image_t *dst_auto = NULL;
    fc_image_t *gray_scalar = NULL;
    fc_image_t *gray_auto = NULL;
    fc_image_t *fill_a = NULL;
    fc_image_t *fill_b = NULL;
    const fc_pixel_t color = {10, 20, 30, 40};

    check_true("parallel setup create 64x64 RGBA",
               fc_image_create(64u, 64u, FC_PIXFMT_RGBA32, &src) == FC_OK && src != NULL);
    if (src == NULL) {
        return;
    }
    fill_pattern(src->data, src->data_size, 0x64u);

    check_true("parallel force scalar", fc_simd_force_backend(FC_SIMD_SCALAR) == FC_OK);
    check_true("parallel scalar convert BGRA",
               fc_image_convert(src, FC_PIXFMT_BGRA32, &dst_scalar) == FC_OK && dst_scalar != NULL);
    check_true("parallel scalar convert GRAY_ALPHA (fallback)",
               fc_image_convert(src, FC_PIXFMT_GRAY_ALPHA8, &gray_scalar) == FC_OK &&
                   gray_scalar != NULL);
    check_true("parallel force AUTO", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
    check_true("parallel auto convert BGRA (64 rows)",
               fc_image_convert(src, FC_PIXFMT_BGRA32, &dst_auto) == FC_OK && dst_auto != NULL);
    check_true("parallel auto convert GRAY_ALPHA (64 rows)",
               fc_image_convert(src, FC_PIXFMT_GRAY_ALPHA8, &gray_auto) == FC_OK &&
                   gray_auto != NULL);
    if (dst_scalar != NULL && dst_auto != NULL) {
        check_mem_eq("parallel convert equals scalar-backend convert", dst_scalar->data,
                     dst_auto->data, dst_auto->data_size);
    }
    if (gray_scalar != NULL && gray_auto != NULL) {
        check_mem_eq("parallel fallback convert equals scalar-backend convert", gray_scalar->data,
                     gray_auto->data, gray_auto->data_size);
    }
    fc_image_destroy(dst_auto);
    fc_image_destroy(dst_scalar);
    fc_image_destroy(gray_auto);
    fc_image_destroy(gray_scalar);

    check_true("parallel setup create fill BGR",
               fc_image_create(64u, 64u, FC_PIXFMT_BGR24, &fill_a) == FC_OK && fill_a != NULL);
    if (fill_a != NULL) {
        check_true("parallel setup clone fill BGR",
                   fc_image_clone(fill_a, &fill_b) == FC_OK && fill_b != NULL);
    }
    if (fill_a != NULL && fill_b != NULL) {
        check_true("parallel force scalar fill", fc_simd_force_backend(FC_SIMD_SCALAR) == FC_OK);
        check_true("parallel scalar fill", fc_image_fill(fill_a, color) == FC_OK);
        check_true("parallel force AUTO fill", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
        check_true("parallel auto fill", fc_image_fill(fill_b, color) == FC_OK);
        check_mem_eq("parallel fill equals scalar-backend fill", fill_a->data, fill_b->data,
                     fill_b->data_size);
    }
    fc_image_destroy(fill_b);
    fc_image_destroy(fill_a);
    fc_image_destroy(src);
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t end_stats;
    const fc_cpu_features_t *features = fc_cpu_features();

    fc_mem_get_stats(&base);
    g_have_sse2 = features->sse2;
    g_have_avx2 = features->avx2;
    g_have_avx512 = features->avx512f && features->avx512bw;
    g_have_neon = features->neon;
    printf("features: sse2=%d avx2=%d avx512=%d neon=%d\n", g_have_sse2, g_have_avx2, g_have_avx512,
           g_have_neon);

    test_simple_cases();
    test_luma_cases();
    test_known_luma_values();
    test_fill_cases();
    test_public_convert_pairs();
    test_parallel_sized_image();

    check_true("final force AUTO", fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK);
    fc_tpool_default_shutdown();
    fc_mem_get_stats(&end_stats);
    check_true("leak check: fc_mem live counters back to baseline",
               end_stats.live_allocations == base.live_allocations &&
                   end_stats.live_bytes == base.live_bytes);

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
