#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (cond) {                                                                                \
            printf("PASS: %s\n", (msg));                                                           \
        } else {                                                                                   \
            ++g_failures;                                                                          \
            printf("FAIL: %s (line %d)\n", (msg), __LINE__);                                       \
        }                                                                                          \
    } while (0)

static int pixel_eq(fc_pixel_t a, fc_pixel_t b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static int all_zero(const uint8_t *data, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        if (data[i] != 0) {
            return 0;
        }
    }
    return 1;
}

struct format_case {
    fc_pixel_format_t format;
    const char *name;
    int channels;
    fc_pixel_t fill;
    fc_pixel_t expected;
    uint8_t raw[4];
};

static void test_channels_and_stride(void)
{
    size_t stride = 0u;

    CHECK(fc_image_num_channels(FC_PIXFMT_GRAY8) == 1, "num_channels GRAY8");
    CHECK(fc_image_num_channels(FC_PIXFMT_GRAY_ALPHA8) == 2, "num_channels GRAY_ALPHA8");
    CHECK(fc_image_num_channels(FC_PIXFMT_RGB24) == 3, "num_channels RGB24");
    CHECK(fc_image_num_channels(FC_PIXFMT_BGR24) == 3, "num_channels BGR24");
    CHECK(fc_image_num_channels(FC_PIXFMT_RGBA32) == 4, "num_channels RGBA32");
    CHECK(fc_image_num_channels(FC_PIXFMT_BGRA32) == 4, "num_channels BGRA32");
    CHECK(fc_image_num_channels(FC_PIXFMT_UNKNOWN) == 0, "num_channels UNKNOWN is 0");
    CHECK(fc_image_num_channels((fc_pixel_format_t)999) == 0, "num_channels invalid is 0");

    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_GRAY8) == 8, "bpp GRAY8");
    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_GRAY_ALPHA8) == 16, "bpp GRAY_ALPHA8");
    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_RGB24) == 24, "bpp RGB24");
    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_BGR24) == 24, "bpp BGR24");
    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_RGBA32) == 32, "bpp RGBA32");
    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_BGRA32) == 32, "bpp BGRA32");
    CHECK(fc_image_bits_per_pixel(FC_PIXFMT_UNKNOWN) == 0, "bpp UNKNOWN is 0");
    CHECK(fc_image_bits_per_pixel((fc_pixel_format_t)999) == 0, "bpp invalid is 0");

    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_GRAY8, &stride) == FC_OK && stride == 4u,
          "stride GRAY8 width 4");
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_GRAY_ALPHA8, &stride) == FC_OK && stride == 8u,
          "stride GRAY_ALPHA8 width 4");
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_RGB24, &stride) == FC_OK && stride == 12u,
          "stride RGB24 width 4");
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_BGR24, &stride) == FC_OK && stride == 12u,
          "stride BGR24 width 4");
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_RGBA32, &stride) == FC_OK && stride == 16u,
          "stride RGBA32 width 4");
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_BGRA32, &stride) == FC_OK && stride == 16u,
          "stride BGRA32 width 4");
    CHECK(fc_image_stride_for_width(0u, FC_PIXFMT_RGB24, &stride) == FC_OK && stride == 0u,
          "stride width 0 is 0");
    stride = 99u;
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_UNKNOWN, &stride) == FC_ERR_INVALID_ARG &&
              stride == 0u,
          "stride UNKNOWN rejected and zeroed");
    CHECK(fc_image_stride_for_width(4u, FC_PIXFMT_RGB24, NULL) == FC_ERR_INVALID_ARG,
          "stride NULL out rejected");
}

static void test_validate_dimensions(void)
{
    CHECK(fc_image_validate_dimensions(1u, 1u) == FC_OK, "validate 1x1 ok");
    CHECK(fc_image_validate_dimensions(16384u, 4096u) == FC_OK, "validate exactly 64M pixels ok");
    CHECK(fc_image_validate_dimensions(0u, 10u) == FC_ERR_INVALID_ARG, "validate zero width");
    CHECK(fc_image_validate_dimensions(10u, 0u) == FC_ERR_INVALID_ARG, "validate zero height");
    CHECK(fc_image_validate_dimensions(16385u, 1u) == FC_ERR_INVALID_ARG,
          "validate width over max dimension");
    CHECK(fc_image_validate_dimensions(1u, 16385u) == FC_ERR_INVALID_ARG,
          "validate height over max dimension");
    CHECK(fc_image_validate_dimensions(16384u, 16384u) == FC_ERR_OVERFLOW,
          "validate pixels over max is overflow");
    CHECK(fc_image_validate_dimensions(0xFFFFFFFFu, 0xFFFFFFFFu) == FC_ERR_OVERFLOW,
          "validate huge product overflows");
}

static void test_create_each_format(void)
{
    static const struct format_case cases[] = {
        {FC_PIXFMT_GRAY8, "GRAY8", 1, {77, 77, 77, 42}, {77, 77, 77, 255}, {77, 0, 0, 0}},
        {FC_PIXFMT_GRAY_ALPHA8,
         "GRAY_ALPHA8",
         2,
         {90, 90, 90, 33},
         {90, 90, 90, 33},
         {90, 33, 0, 0}},
        {FC_PIXFMT_RGB24, "RGB24", 3, {10, 20, 30, 99}, {10, 20, 30, 255}, {10, 20, 30, 0}},
        {FC_PIXFMT_BGR24, "BGR24", 3, {10, 20, 30, 99}, {10, 20, 30, 255}, {30, 20, 10, 0}},
        {FC_PIXFMT_RGBA32, "RGBA32", 4, {10, 20, 30, 40}, {10, 20, 30, 40}, {10, 20, 30, 40}},
        {FC_PIXFMT_BGRA32, "BGRA32", 4, {10, 20, 30, 40}, {10, 20, 30, 40}, {30, 20, 10, 40}},
    };
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct format_case *tc = &cases[i];
        fc_image_t *img = NULL;
        fc_image_info_t info;
        fc_pixel_t px = {0, 0, 0, 0};
        char msg[128];
        fc_status_t st = fc_image_create(3u, 2u, tc->format, &img);

        snprintf(msg, sizeof(msg), "create %s", tc->name);
        CHECK(st == FC_OK && img != NULL && img->data != NULL, msg);
        if (img == NULL || img->data == NULL) {
            fc_image_destroy(img);
            continue;
        }
        snprintf(msg, sizeof(msg), "create %s dims/stride/data_size", tc->name);
        CHECK(img->width == 3u && img->height == 2u && img->format == tc->format &&
                  img->stride == (size_t)3u * (size_t)tc->channels &&
                  img->data_size == img->stride * 2u,
              msg);
        snprintf(msg, sizeof(msg), "create %s data zeroed", tc->name);
        CHECK(all_zero(img->data, img->data_size), msg);

        snprintf(msg, sizeof(msg), "get_info %s", tc->name);
        CHECK(fc_image_get_info(img, &info) == FC_OK && info.width == 3u && info.height == 2u &&
                  info.format == tc->format && info.channels == tc->channels &&
                  info.bits_per_pixel == tc->channels * 8 && info.stride == img->stride &&
                  info.data_size == img->data_size,
              msg);

        snprintf(msg, sizeof(msg), "fill+get_pixel roundtrip %s", tc->name);
        CHECK(fc_image_fill(img, tc->fill) == FC_OK &&
                  fc_image_get_pixel(img, 1u, 1u, &px) == FC_OK && pixel_eq(px, tc->expected),
              msg);
        snprintf(msg, sizeof(msg), "fill %s raw byte order at (0,0)", tc->name);
        CHECK(memcmp(img->data, tc->raw, (size_t)tc->channels) == 0, msg);
        snprintf(msg, sizeof(msg), "fill %s reaches last pixel (2,1)", tc->name);
        px.r = 0;
        px.g = 0;
        px.b = 0;
        px.a = 0;
        CHECK(fc_image_get_pixel(img, 2u, 1u, &px) == FC_OK && pixel_eq(px, tc->expected), msg);

        fc_image_destroy(img);
    }
}

static void test_create_failures(void)
{
    fc_image_t dummy;
    fc_image_t *img = &dummy;
    fc_image_info_t info;

    CHECK(fc_image_create(0u, 5u, FC_PIXFMT_RGB24, &img) == FC_ERR_INVALID_ARG && img == NULL,
          "create zero width fails and nulls out");
    img = &dummy;
    CHECK(fc_image_create(5u, 0u, FC_PIXFMT_RGB24, &img) == FC_ERR_INVALID_ARG && img == NULL,
          "create zero height fails and nulls out");
    img = &dummy;
    CHECK(fc_image_create(5u, 5u, FC_PIXFMT_UNKNOWN, &img) == FC_ERR_INVALID_ARG && img == NULL,
          "create unknown format fails and nulls out");
    img = &dummy;
    CHECK(fc_image_create(16385u, 1u, FC_PIXFMT_RGB24, &img) == FC_ERR_INVALID_ARG && img == NULL,
          "create over max dimension fails and nulls out");
    img = &dummy;
    CHECK(fc_image_create(16384u, 16384u, FC_PIXFMT_RGBA32, &img) == FC_ERR_OVERFLOW && img == NULL,
          "create over max pixels fails and nulls out");
    CHECK(fc_image_create(4u, 4u, FC_PIXFMT_RGB24, NULL) == FC_ERR_INVALID_ARG,
          "create NULL out rejected");
    CHECK(fc_image_get_info(NULL, &info) == FC_ERR_INVALID_ARG, "get_info NULL image rejected");
    CHECK(fc_image_get_info(&dummy, NULL) == FC_ERR_INVALID_ARG, "get_info NULL out rejected");
}

static void test_pixel_bounds_and_gray_semantics(void)
{
    fc_image_t *img = NULL;
    fc_pixel_t px = {0, 0, 0, 0};
    fc_pixel_t color = {1, 2, 3, 4};

    CHECK(fc_image_create(2u, 2u, FC_PIXFMT_GRAY8, &img) == FC_OK && img != NULL,
          "bounds/gray setup create");
    if (img == NULL) {
        return;
    }
    /* set_pixel on gray stores r only, get expands with alpha 255. */
    CHECK(fc_image_set_pixel(img, 0u, 0u, (fc_pixel_t){55, 99, 200, 10}) == FC_OK &&
              fc_image_get_pixel(img, 0u, 0u, &px) == FC_OK &&
              pixel_eq(px, (fc_pixel_t){55, 55, 55, 255}),
          "gray set_pixel takes r, get alpha defaults 255");

    CHECK(fc_image_get_pixel(img, 2u, 0u, &px) == FC_ERR_BOUNDS, "get_pixel x==width bounds");
    CHECK(fc_image_get_pixel(img, 0u, 2u, &px) == FC_ERR_BOUNDS, "get_pixel y==height bounds");
    CHECK(fc_image_get_pixel(img, 0xFFFFFFFFu, 0xFFFFFFFFu, &px) == FC_ERR_BOUNDS,
          "get_pixel huge coords bounds");
    CHECK(fc_image_set_pixel(img, 2u, 0u, color) == FC_ERR_BOUNDS, "set_pixel x==width bounds");
    CHECK(fc_image_set_pixel(img, 0u, 2u, color) == FC_ERR_BOUNDS, "set_pixel y==height bounds");
    CHECK(fc_image_get_pixel(img, 0u, 0u, &px) == FC_OK &&
              pixel_eq(px, (fc_pixel_t){55, 55, 55, 255}),
          "failed out-of-bounds set_pixel left pixel unchanged");

    CHECK(fc_image_get_pixel(NULL, 0u, 0u, &px) == FC_ERR_INVALID_ARG, "get_pixel NULL image");
    CHECK(fc_image_get_pixel(img, 0u, 0u, NULL) == FC_ERR_INVALID_ARG, "get_pixel NULL out");
    CHECK(fc_image_set_pixel(NULL, 0u, 0u, color) == FC_ERR_INVALID_ARG, "set_pixel NULL image");
    CHECK(fc_image_fill(NULL, color) == FC_ERR_INVALID_ARG, "fill NULL image rejected");

    fc_image_destroy(img);
}

static void test_clone_independence(void)
{
    fc_image_t *src = NULL;
    fc_image_t *clone = NULL;
    fc_image_t dummy;
    fc_image_t *out = &dummy;
    fc_pixel_t a = {10, 20, 30, 40};
    fc_pixel_t px = {0, 0, 0, 0};

    CHECK(fc_image_create(3u, 2u, FC_PIXFMT_RGBA32, &src) == FC_OK && src != NULL,
          "clone setup create");
    if (src == NULL) {
        return;
    }
    CHECK(fc_image_fill(src, a) == FC_OK, "clone setup fill");
    CHECK(fc_image_clone(src, &clone) == FC_OK && clone != NULL && clone != src &&
              clone->data != src->data,
          "clone creates distinct buffer");
    if (clone != NULL) {
        CHECK(fc_image_get_pixel(clone, 2u, 1u, &px) == FC_OK && pixel_eq(px, a),
              "clone copies pixels");
        CHECK(fc_image_set_pixel(clone, 1u, 0u, (fc_pixel_t){200, 100, 50, 25}) == FC_OK,
              "clone mutate");
        px.r = 0;
        px.g = 0;
        px.b = 0;
        px.a = 0;
        CHECK(fc_image_get_pixel(src, 1u, 0u, &px) == FC_OK && pixel_eq(px, a),
              "clone mutation leaves original unchanged");
        CHECK(fc_image_get_pixel(clone, 1u, 0u, &px) == FC_OK &&
                  pixel_eq(px, (fc_pixel_t){200, 100, 50, 25}),
              "clone mutation visible in clone");
    }
    CHECK(fc_image_clone(NULL, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "clone NULL src fails and nulls out");
    CHECK(fc_image_clone(src, NULL) == FC_ERR_INVALID_ARG, "clone NULL out rejected");

    fc_image_destroy(clone);
    fc_image_destroy(src);
}

static void test_convert(void)
{
    fc_image_t *src = NULL;
    fc_image_t *dst = NULL;
    fc_image_t *dst2 = NULL;
    fc_image_t dummy;
    fc_image_t *out = &dummy;
    fc_pixel_t px = {0, 0, 0, 0};

    /* RGBA -> GRAY8 uses BT.601: pure red 255,0,0 -> 76. */
    CHECK(fc_image_create(2u, 1u, FC_PIXFMT_RGBA32, &src) == FC_OK && src != NULL,
          "convert setup create RGBA");
    if (src == NULL) {
        return;
    }
    CHECK(fc_image_set_pixel(src, 0u, 0u, (fc_pixel_t){255, 0, 0, 255}) == FC_OK &&
              fc_image_set_pixel(src, 1u, 0u, (fc_pixel_t){255, 255, 255, 128}) == FC_OK,
          "convert setup set pixels");
    CHECK(fc_image_convert(src, FC_PIXFMT_GRAY8, &dst) == FC_OK && dst != NULL &&
              dst->format == FC_PIXFMT_GRAY8,
          "convert RGBA->GRAY8");
    if (dst != NULL) {
        CHECK(fc_image_get_pixel(dst, 0u, 0u, &px) == FC_OK &&
                  pixel_eq(px, (fc_pixel_t){76, 76, 76, 255}),
              "convert pure red to gray 76 (BT.601)");
        CHECK(fc_image_get_pixel(dst, 1u, 0u, &px) == FC_OK &&
                  pixel_eq(px, (fc_pixel_t){255, 255, 255, 255}),
              "convert white to gray 255");
    }
    fc_image_destroy(dst);
    dst = NULL;

    /* GRAY8 -> RGBA32 expands gray and defaults alpha to 255. */
    fc_image_destroy(src);
    src = NULL;
    CHECK(fc_image_create(1u, 1u, FC_PIXFMT_GRAY8, &src) == FC_OK && src != NULL,
          "convert setup create GRAY8");
    if (src == NULL) {
        return;
    }
    CHECK(fc_image_set_pixel(src, 0u, 0u, (fc_pixel_t){123, 123, 123, 0}) == FC_OK,
          "convert setup gray pixel");
    CHECK(fc_image_convert(src, FC_PIXFMT_RGBA32, &dst) == FC_OK && dst != NULL,
          "convert GRAY8->RGBA32");
    if (dst != NULL) {
        CHECK(fc_image_get_pixel(dst, 0u, 0u, &px) == FC_OK &&
                  pixel_eq(px, (fc_pixel_t){123, 123, 123, 255}),
              "convert gray to RGBA alpha 255");
    }
    fc_image_destroy(dst);
    dst = NULL;
    fc_image_destroy(src);
    src = NULL;

    /* RGB24 -> BGR24 swaps byte order, logical pixel unchanged. */
    CHECK(fc_image_create(1u, 1u, FC_PIXFMT_RGB24, &src) == FC_OK && src != NULL,
          "convert setup create RGB24");
    if (src == NULL) {
        return;
    }
    CHECK(fc_image_set_pixel(src, 0u, 0u, (fc_pixel_t){10, 20, 30, 255}) == FC_OK,
          "convert setup RGB pixel");
    CHECK(fc_image_convert(src, FC_PIXFMT_BGR24, &dst) == FC_OK && dst != NULL,
          "convert RGB24->BGR24");
    if (dst != NULL) {
        static const uint8_t swapped[3] = {30, 20, 10};
        CHECK(fc_image_get_pixel(dst, 0u, 0u, &px) == FC_OK &&
                  pixel_eq(px, (fc_pixel_t){10, 20, 30, 255}),
              "convert RGB->BGR logical pixel unchanged");
        CHECK(memcmp(dst->data, swapped, sizeof(swapped)) == 0,
              "convert RGB->BGR raw bytes swapped");
        CHECK(fc_image_convert(dst, FC_PIXFMT_RGB24, &dst2) == FC_OK && dst2 != NULL &&
                  memcmp(dst2->data, src->data, src->data_size) == 0,
              "convert BGR->RGB roundtrip restores bytes");
    }
    fc_image_destroy(dst2);
    dst2 = NULL;
    fc_image_destroy(dst);
    dst = NULL;
    fc_image_destroy(src);
    src = NULL;

    /* RGBA -> GRAY_ALPHA8 keeps alpha, gray is luma. Same-format identity. */
    CHECK(fc_image_create(1u, 1u, FC_PIXFMT_RGBA32, &src) == FC_OK && src != NULL,
          "convert setup create RGBA again");
    if (src == NULL) {
        return;
    }
    CHECK(fc_image_set_pixel(src, 0u, 0u, (fc_pixel_t){255, 0, 0, 77}) == FC_OK,
          "convert setup RGBA alpha pixel");
    CHECK(fc_image_convert(src, FC_PIXFMT_GRAY_ALPHA8, &dst) == FC_OK && dst != NULL &&
              fc_image_get_pixel(dst, 0u, 0u, &px) == FC_OK &&
              pixel_eq(px, (fc_pixel_t){76, 76, 76, 77}),
          "convert RGBA->GRAY_ALPHA8 luma plus alpha");
    fc_image_destroy(dst);
    dst = NULL;
    CHECK(fc_image_convert(src, FC_PIXFMT_RGBA32, &dst) == FC_OK && dst != NULL &&
              dst->data_size == src->data_size && memcmp(dst->data, src->data, src->data_size) == 0,
          "convert same format is identity");
    fc_image_destroy(dst);
    dst = NULL;

    CHECK(fc_image_convert(NULL, FC_PIXFMT_RGB24, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "convert NULL src fails and nulls out");
    out = &dummy;
    CHECK(fc_image_convert(src, FC_PIXFMT_UNKNOWN, &out) == FC_ERR_INVALID_ARG && out == NULL,
          "convert unknown dest fails and nulls out");
    CHECK(fc_image_convert(src, FC_PIXFMT_RGB24, NULL) == FC_ERR_INVALID_ARG,
          "convert NULL out rejected");

    fc_image_destroy(src);
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t end_stats;

    fc_mem_get_stats(&base);

    test_channels_and_stride();
    test_validate_dimensions();
    test_create_each_format();
    test_create_failures();
    test_pixel_bounds_and_gray_semantics();
    test_clone_independence();
    test_convert();

    fc_image_destroy(NULL);
    CHECK(1, "destroy(NULL) is safe");

    fc_tpool_default_shutdown();
    fc_mem_get_stats(&end_stats);
    CHECK(end_stats.live_allocations == base.live_allocations &&
              end_stats.live_bytes == base.live_bytes,
          "leak check: fc_mem live counters back to baseline");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
