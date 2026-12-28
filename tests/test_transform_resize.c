#include "framecore/fc_transform.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_thread.h"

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

static fc_pixel_t pattern_pixel(uint32_t x, uint32_t y)
{
    fc_pixel_t pixel;
    pixel.r = (uint8_t)(20u + x * 50u + y * 15u);
    pixel.g = (uint8_t)(200u - x * 30u - y * 40u);
    pixel.b = (uint8_t)(5u + x * 11u + y * 70u);
    pixel.a = 255u;
    return pixel;
}

static int pixel_matches(const fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t expected)
{
    if (image == NULL || x >= image->width || y >= image->height) {
        return 0;
    }
    fc_pixel_t actual;
    if (fc_image_get_pixel(image, x, y, &actual) != FC_OK) {
        return 0;
    }
    return actual.r == expected.r && actual.g == expected.g && actual.b == expected.b;
}

static int raw_equal(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    if (a->width != b->width || a->height != b->height || a->format != b->format) {
        return 0;
    }
    if (a->data == NULL || b->data == NULL || a->data_size != b->data_size) {
        return 0;
    }
    return memcmp(a->data, b->data, a->data_size) == 0;
}

static uint8_t raw_channel(const fc_image_t *image, uint32_t x, uint32_t y, int channel)
{
    int channels = fc_image_num_channels(image->format);
    size_t offset = (size_t)y * image->stride + (size_t)x * (size_t)channels + (size_t)channel;
    return image->data[offset];
}

static fc_status_t make_pattern(fc_image_t **out)
{
    fc_image_t *image = NULL;
    fc_status_t status = fc_image_create(4u, 3u, FC_PIXFMT_RGB24, &image);
    if (status != FC_OK) {
        return status;
    }
    for (uint32_t y = 0u; y < image->height; y++) {
        for (uint32_t x = 0u; x < image->width; x++) {
            status = fc_image_set_pixel(image, x, y, pattern_pixel(x, y));
            if (status != FC_OK) {
                fc_image_destroy(image);
                return status;
            }
        }
    }
    *out = image;
    return FC_OK;
}

static void test_crop_and_flips(const fc_image_t *src)
{
    fc_image_t *out = NULL;
    int ok = 1;
    if (fc_image_crop(src, 1u, 1u, 2u, 2u, &out) != FC_OK || out == NULL) {
        ok = 0;
    } else {
        if (out->width != 2u || out->height != 2u || out->format != FC_PIXFMT_RGB24) {
            ok = 0;
        }
        for (uint32_t y = 0u; ok && y < 2u; y++) {
            for (uint32_t x = 0u; x < 2u; x++) {
                if (!pixel_matches(out, x, y, pattern_pixel(x + 1u, y + 1u))) {
                    ok = 0;
                }
            }
        }
    }
    check(ok, "crop subrect is pixel-exact");
    fc_image_destroy(out);
    out = NULL;

    ok = 1;
    fc_image_t *flip_h = NULL;
    fc_image_t *flip_v = NULL;
    fc_image_t *clone = NULL;
    if (fc_image_flip_horizontal(src, &flip_h) != FC_OK || flip_h == NULL) {
        ok = 0;
    } else {
        for (uint32_t y = 0u; ok && y < src->height; y++) {
            for (uint32_t x = 0u; x < src->width; x++) {
                if (!pixel_matches(flip_h, x, y, pattern_pixel(src->width - 1u - x, y))) {
                    ok = 0;
                }
            }
        }
    }
    if (fc_image_flip_vertical(src, &flip_v) != FC_OK || flip_v == NULL) {
        ok = 0;
    } else {
        for (uint32_t y = 0u; ok && y < src->height; y++) {
            for (uint32_t x = 0u; x < src->width; x++) {
                if (!pixel_matches(flip_v, x, y, pattern_pixel(x, src->height - 1u - y))) {
                    ok = 0;
                }
            }
        }
    }
    if (fc_image_clone(src, &clone) == FC_OK && clone != NULL) {
        if (fc_image_flip_horizontal_inplace(clone) != FC_OK || !raw_equal(clone, flip_h)) {
            ok = 0;
        }
        if (fc_image_flip_vertical_inplace(clone) != FC_OK) {
            ok = 0;
        }
        /* H then V inplace equals H followed by V applied to a clone of the
           H-flipped image; verify against flip_v of the H-flipped pixels. */
        fc_image_t *both = NULL;
        if (flip_h != NULL) {
            if (fc_image_flip_vertical(flip_h, &both) != FC_OK || !raw_equal(clone, both)) {
                ok = 0;
            }
        } else {
            ok = 0;
        }
        fc_image_destroy(both);
    } else {
        ok = 0;
    }
    check(ok, "flip_h/flip_v out-of-place and inplace are pixel-exact");
    fc_image_destroy(flip_h);
    fc_image_destroy(flip_v);
    fc_image_destroy(clone);

    /* Odd-width inplace: 3x1 row reverses, middle pixel stays put. */
    ok = 1;
    fc_image_t *row = NULL;
    if (fc_image_create(3u, 1u, FC_PIXFMT_RGB24, &row) != FC_OK || row == NULL) {
        ok = 0;
    } else {
        fc_pixel_t first = {10u, 20u, 30u, 255u};
        fc_pixel_t middle = {100u, 110u, 120u, 255u};
        fc_pixel_t last = {200u, 210u, 220u, 255u};
        if (fc_image_set_pixel(row, 0u, 0u, first) != FC_OK ||
            fc_image_set_pixel(row, 1u, 0u, middle) != FC_OK ||
            fc_image_set_pixel(row, 2u, 0u, last) != FC_OK) {
            ok = 0;
        }
        if (fc_image_flip_horizontal_inplace(row) != FC_OK) {
            ok = 0;
        }
        if (!pixel_matches(row, 0u, 0u, last) || !pixel_matches(row, 1u, 0u, middle) ||
            !pixel_matches(row, 2u, 0u, first)) {
            ok = 0;
        }
        if (fc_image_flip_horizontal_inplace(row) != FC_OK || !pixel_matches(row, 0u, 0u, first) ||
            !pixel_matches(row, 2u, 0u, last)) {
            ok = 0;
        }
    }
    check(ok, "flip_h inplace on odd-width 3x1 is exact");
    fc_image_destroy(row);
}

static void test_rotate(const fc_image_t *src)
{
    int ok = 1;
    fc_image_t *cw = NULL;
    fc_image_t *back = NULL;
    fc_image_t *ccw = NULL;
    fc_image_t *r180 = NULL;
    fc_image_t *r180_twice = NULL;
    if (fc_image_rotate(src, FC_ROTATE_90_CW, &cw) != FC_OK || cw == NULL) {
        ok = 0;
    } else {
        if (cw->width != src->height || cw->height != src->width) {
            ok = 0;
        }
        /* CW: dst(0,0) is src(0,src_h-1); dst(dst_w-1,0) is src(0,0). */
        if (!pixel_matches(cw, 0u, 0u, pattern_pixel(0u, src->height - 1u)) ||
            !pixel_matches(cw, cw->width - 1u, 0u, pattern_pixel(0u, 0u)) ||
            !pixel_matches(cw, 0u, cw->height - 1u,
                           pattern_pixel(src->width - 1u, src->height - 1u))) {
            ok = 0;
        }
        if (fc_image_rotate(cw, FC_ROTATE_90_CCW, &back) != FC_OK || !raw_equal(back, src)) {
            ok = 0;
        }
    }
    if (fc_image_rotate(src, FC_ROTATE_90_CCW, &ccw) != FC_OK || ccw == NULL) {
        ok = 0;
    } else {
        if (ccw->width != src->height || ccw->height != src->width) {
            ok = 0;
        }
        /* CCW: dst(0,0) is src(src_w-1,0); dst(0,dst_h-1) is src(0,0). */
        if (!pixel_matches(ccw, 0u, 0u, pattern_pixel(src->width - 1u, 0u)) ||
            !pixel_matches(ccw, 0u, ccw->height - 1u, pattern_pixel(0u, 0u)) ||
            !pixel_matches(ccw, ccw->width - 1u, 0u,
                           pattern_pixel(src->width - 1u, src->height - 1u))) {
            ok = 0;
        }
    }
    if (fc_image_rotate(src, FC_ROTATE_180, &r180) != FC_OK || r180 == NULL) {
        ok = 0;
    } else {
        if (r180->width != src->width || r180->height != src->height ||
            !pixel_matches(r180, 0u, 0u, pattern_pixel(src->width - 1u, src->height - 1u))) {
            ok = 0;
        }
        if (fc_image_rotate(r180, FC_ROTATE_180, &r180_twice) != FC_OK ||
            !raw_equal(r180_twice, src)) {
            ok = 0;
        }
    }
    check(ok, "rotate CW/CCW round-trip, 180 twice identity, dims swap and corners");
    fc_image_destroy(cw);
    fc_image_destroy(back);
    fc_image_destroy(ccw);
    fc_image_destroy(r180);
    fc_image_destroy(r180_twice);
}

static int resize_same_size_identity(const fc_image_t *src, fc_resize_filter_t filter)
{
    fc_image_t *out = NULL;
    if (fc_image_resize(src, src->width, src->height, filter, &out) != FC_OK || out == NULL) {
        fc_image_destroy(out);
        return 0;
    }
    int ok = raw_equal(out, src);
    fc_image_destroy(out);
    return ok;
}

static void test_resize_pattern(const fc_image_t *src)
{
    int ok = 1;
    fc_image_t *up = NULL;
    if (fc_image_resize(src, src->width * 2u, src->height * 2u, FC_RESIZE_NEAREST, &up) != FC_OK ||
        up == NULL) {
        ok = 0;
    } else {
        for (uint32_t y = 0u; ok && y < src->height; y++) {
            for (uint32_t x = 0u; ok && x < src->width; x++) {
                fc_pixel_t expected = pattern_pixel(x, y);
                for (uint32_t dy = 0u; dy < 2u; dy++) {
                    for (uint32_t dx = 0u; dx < 2u; dx++) {
                        if (!pixel_matches(up, x * 2u + dx, y * 2u + dy, expected)) {
                            ok = 0;
                        }
                    }
                }
            }
        }
    }
    check(ok, "resize nearest 2x upscale gives exact 2x2 blocks");
    fc_image_destroy(up);

    /* Aspect-changing nearest resize exercises the vertical-first separable
       pass: 4x3 -> 8x2 maps dst rows to src rows 0 and 2, cols in pairs. */
    ok = 1;
    fc_image_t *wide = NULL;
    if (fc_image_resize(src, 8u, 2u, FC_RESIZE_NEAREST, &wide) != FC_OK || wide == NULL) {
        ok = 0;
    } else {
        for (uint32_t dy = 0u; ok && dy < 2u; dy++) {
            uint32_t sy = dy == 0u ? 0u : 2u;
            for (uint32_t dx = 0u; dx < 8u; dx++) {
                if (!pixel_matches(wide, dx, dy, pattern_pixel(dx / 2u, sy))) {
                    ok = 0;
                }
            }
        }
    }
    check(ok, "resize nearest aspect-change 4x3 to 8x2 is pixel-exact");
    fc_image_destroy(wide);

    check(resize_same_size_identity(src, FC_RESIZE_BILINEAR),
          "resize bilinear same-size is exact identity");
    check(resize_same_size_identity(src, FC_RESIZE_BICUBIC),
          "resize bicubic same-size is exact identity");
    check(resize_same_size_identity(src, FC_RESIZE_LANCZOS),
          "resize lanczos same-size is exact identity");
    check(resize_same_size_identity(src, FC_RESIZE_NEAREST),
          "resize nearest same-size is exact identity");

    /* Bilinear downscale: two pixels to one stays in range near the mean,
       and a 4-pixel gradient downscaled to 2 stays monotonic. */
    ok = 1;
    fc_image_t *pair = NULL;
    fc_image_t *single = NULL;
    fc_image_t *gradient = NULL;
    fc_image_t *half = NULL;
    if (fc_image_create(2u, 1u, FC_PIXFMT_RGB24, &pair) != FC_OK || pair == NULL) {
        ok = 0;
    } else {
        fc_pixel_t black = {0u, 0u, 0u, 255u};
        fc_pixel_t white = {255u, 255u, 255u, 255u};
        if (fc_image_set_pixel(pair, 0u, 0u, black) != FC_OK ||
            fc_image_set_pixel(pair, 1u, 0u, white) != FC_OK) {
            ok = 0;
        }
        if (fc_image_resize(pair, 1u, 1u, FC_RESIZE_BILINEAR, &single) != FC_OK || single == NULL) {
            ok = 0;
        } else {
            uint8_t v = raw_channel(single, 0u, 0u, 0);
            if (v < 120u || v > 135u) {
                ok = 0;
            }
        }
    }
    if (fc_image_create(4u, 1u, FC_PIXFMT_RGB24, &gradient) != FC_OK || gradient == NULL) {
        ok = 0;
    } else {
        static const uint8_t values[4] = {0u, 85u, 170u, 255u};
        for (uint32_t x = 0u; x < 4u; x++) {
            fc_pixel_t pixel = {values[x], values[x], values[x], 255u};
            if (fc_image_set_pixel(gradient, x, 0u, pixel) != FC_OK) {
                ok = 0;
            }
        }
        if (fc_image_resize(gradient, 2u, 1u, FC_RESIZE_BILINEAR, &half) != FC_OK || half == NULL) {
            ok = 0;
        } else if (raw_channel(half, 1u, 0u, 0) <= raw_channel(half, 0u, 0u, 0)) {
            ok = 0;
        }
    }
    check(ok, "resize bilinear downscale stays in range and monotonic");
    fc_image_destroy(pair);
    fc_image_destroy(single);
    fc_image_destroy(gradient);
    fc_image_destroy(half);
}

static void make_uniform_raw(fc_image_t *image, const uint8_t *values, int channels)
{
    for (uint32_t y = 0u; y < image->height; y++) {
        for (uint32_t x = 0u; x < image->width; x++) {
            for (int c = 0; c < channels; c++) {
                image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels + (size_t)c] =
                    values[c];
            }
        }
    }
}

static void test_resize_uniform(void)
{
    static const fc_pixel_format_t formats[3] = {FC_PIXFMT_GRAY8, FC_PIXFMT_RGB24,
                                                 FC_PIXFMT_RGBA32};
    static const uint8_t gray_value[1] = {200u};
    static const uint8_t rgb_values[3] = {30u, 120u, 210u};
    static const uint8_t rgba_values[4] = {30u, 120u, 210u, 77u};
    static const fc_resize_filter_t filters[4] = {FC_RESIZE_NEAREST, FC_RESIZE_BILINEAR,
                                                  FC_RESIZE_BICUBIC, FC_RESIZE_LANCZOS};
    static const uint32_t sizes[3][2] = {{13u, 11u}, {3u, 2u}, {7u, 5u}};
    int ok = 1;
    for (size_t f = 0u; f < 3u; f++) {
        int channels = fc_image_num_channels(formats[f]);
        const uint8_t *values = gray_value;
        if (formats[f] == FC_PIXFMT_RGB24) {
            values = rgb_values;
        } else if (formats[f] == FC_PIXFMT_RGBA32) {
            values = rgba_values;
        }
        fc_image_t *image = NULL;
        if (fc_image_create(7u, 5u, formats[f], &image) != FC_OK || image == NULL) {
            ok = 0;
            continue;
        }
        make_uniform_raw(image, values, channels);
        for (size_t filter_index = 0u; filter_index < 4u; filter_index++) {
            for (size_t size_index = 0u; size_index < 3u; size_index++) {
                fc_image_t *out = NULL;
                if (fc_image_resize(image, sizes[size_index][0], sizes[size_index][1],
                                    filters[filter_index], &out) != FC_OK ||
                    out == NULL || out->format != formats[f]) {
                    ok = 0;
                    fc_image_destroy(out);
                    continue;
                }
                for (uint32_t y = 0u; y < out->height; y++) {
                    for (uint32_t x = 0u; x < out->width; x++) {
                        for (int c = 0; c < channels; c++) {
                            if (raw_channel(out, x, y, c) != values[c]) {
                                ok = 0;
                            }
                        }
                    }
                }
                fc_image_destroy(out);
            }
        }
        fc_image_destroy(image);
    }
    check(ok, "uniform image stays exactly uniform (gray8/rgb24/rgba32, all filters)");
}

static void test_resize_lanczos_gradient(void)
{
    int ok = 1;
    fc_image_t *image = NULL;
    fc_image_t *out = NULL;
    if (fc_image_create(100u, 100u, FC_PIXFMT_RGB24, &image) != FC_OK || image == NULL) {
        ok = 0;
    } else {
        int channels = fc_image_num_channels(image->format);
        for (uint32_t y = 0u; y < image->height; y++) {
            for (uint32_t x = 0u; x < image->width; x++) {
                image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels + 0u] =
                    (uint8_t)(x * 255u / 99u);
                image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels + 1u] =
                    (uint8_t)(y * 255u / 99u);
                image->data[(size_t)y * image->stride + (size_t)x * (size_t)channels + 2u] =
                    (uint8_t)((x + y) * 255u / 198u);
            }
        }
        if (fc_image_resize(image, 10u, 10u, FC_RESIZE_LANCZOS, &out) != FC_OK || out == NULL) {
            ok = 0;
        } else {
            /* Bytes are inherently in [0,255] after clamping; also require the
               downscaled gradient to remain monotonic and span its range. */
            for (uint32_t y = 0u; y < out->height; y++) {
                for (uint32_t x = 1u; x < out->width; x++) {
                    if (raw_channel(out, x, y, 0) < raw_channel(out, x - 1u, y, 0)) {
                        ok = 0;
                    }
                }
            }
            for (uint32_t y = 1u; y < out->height; y++) {
                for (uint32_t x = 0u; x < out->width; x++) {
                    if (raw_channel(out, x, y, 1) < raw_channel(out, x, y - 1u, 1)) {
                        ok = 0;
                    }
                }
            }
            if (raw_channel(out, 0u, 0u, 0) > 40u || raw_channel(out, 9u, 0u, 0) < 200u ||
                raw_channel(out, 0u, 0u, 1) > 40u || raw_channel(out, 0u, 9u, 1) < 200u) {
                ok = 0;
            }
        }
    }
    check(ok, "resize lanczos 100x100 gradient to 10x10 stays in [0,255], monotonic");
    fc_image_destroy(image);
    fc_image_destroy(out);
}

static void test_invalid_args(const fc_image_t *src)
{
    int ok = 1;
    fc_image_t *out = NULL;
    if (fc_image_crop(src, 3u, 0u, 2u, 1u, &out) != FC_ERR_BOUNDS || out != NULL) {
        ok = 0;
    }
    if (fc_image_crop(src, 0u, 2u, 1u, 2u, &out) != FC_ERR_BOUNDS || out != NULL) {
        ok = 0;
    }
    if (fc_image_crop(src, 0u, 0u, 0u, 1u, &out) != FC_ERR_INVALID_ARG || out != NULL) {
        ok = 0;
    }
    if (fc_image_crop(src, 0u, 0u, 1u, 0u, &out) != FC_ERR_INVALID_ARG || out != NULL) {
        ok = 0;
    }
    if (fc_image_crop(src, UINT32_MAX, 0u, 2u, 1u, &out) != FC_ERR_BOUNDS || out != NULL) {
        ok = 0;
    }
    if (fc_image_crop(NULL, 0u, 0u, 1u, 1u, &out) != FC_ERR_INVALID_ARG || out != NULL) {
        ok = 0;
    }
    if (fc_image_crop(src, 0u, 0u, 1u, 1u, NULL) != FC_ERR_INVALID_ARG) {
        ok = 0;
    }
    if (fc_image_resize(src, 0u, 4u, FC_RESIZE_BILINEAR, &out) == FC_OK || out != NULL) {
        ok = 0;
    }
    if (fc_image_resize(src, 4u, 0u, FC_RESIZE_BILINEAR, &out) == FC_OK || out != NULL) {
        ok = 0;
    }
    if (fc_image_resize(src, 2u, 2u, (fc_resize_filter_t)99, &out) != FC_ERR_INVALID_ARG ||
        out != NULL) {
        ok = 0;
    }
    if (fc_image_resize(NULL, 2u, 2u, FC_RESIZE_BILINEAR, &out) != FC_ERR_INVALID_ARG ||
        out != NULL) {
        ok = 0;
    }
    if (fc_image_flip_horizontal(NULL, &out) != FC_ERR_INVALID_ARG || out != NULL) {
        ok = 0;
    }
    if (fc_image_flip_horizontal_inplace(NULL) != FC_ERR_INVALID_ARG) {
        ok = 0;
    }
    if (fc_image_rotate(src, (fc_rotation_t)99, &out) != FC_ERR_INVALID_ARG || out != NULL) {
        ok = 0;
    }
    fc_image_destroy(out);
    check(ok, "invalid args (crop OOB/zero, resize zero/bad filter, NULL) error");
}

/* Wave8 #3 regression coverage: both separable orderings must fully
 * produce their intermediate before the second pass reads it. (The OOM
 * itself cannot be injected through the public API, which always uses
 * the default allocator; the deterministic OOM PoC is external. These
 * cases exercise the horizontal-first and vertical-first paths from
 * both source orientations under ASan/MSan runs, with distinct channel
 * values so any plane mix-up or uninitialized read breaks uniformity.)
 * Ordering rule in fc_image_resize: horizontal-first unless
 * dst_h*src_w < src_h*dst_w (the vertical-first intermediate is smaller). */
static int resize_uniform_ok(const fc_image_t *image, const uint8_t *values, int channels,
                             uint32_t width, uint32_t height, fc_resize_filter_t filter)
{
    fc_image_t *out = NULL;
    if (fc_image_resize(image, width, height, filter, &out) != FC_OK || out == NULL) {
        fc_image_destroy(out);
        return 0;
    }
    int ok = out->width == width && out->height == height && out->format == image->format;
    for (uint32_t y = 0u; ok && y < out->height; y++) {
        for (uint32_t x = 0u; ok && x < out->width; x++) {
            for (int c = 0; c < channels; c++) {
                if (raw_channel(out, x, y, c) != values[c]) {
                    ok = 0;
                }
            }
        }
    }
    fc_image_destroy(out);
    return ok;
}

static void test_resize_both_orderings(void)
{
    static const uint8_t values[3] = {30u, 120u, 210u};
    static const fc_resize_filter_t filters[3] = {FC_RESIZE_BILINEAR, FC_RESIZE_BICUBIC,
                                                  FC_RESIZE_LANCZOS};
    int ok = 1;
    fc_image_t *wide_src = NULL;
    if (fc_image_create(16u, 4u, FC_PIXFMT_RGB24, &wide_src) != FC_OK || wide_src == NULL) {
        ok = 0;
    } else {
        make_uniform_raw(wide_src, values, 3);
        for (size_t f = 0u; f < 3u; f++) {
            /* 16x4 -> 4x16: horizontal-first (4*4=16 < 16*16=256). */
            ok &= resize_uniform_ok(wide_src, values, 3, 4u, 16u, filters[f]);
            /* 16x4 -> 32x2: vertical-first (2*16=32 < 4*32=128). */
            ok &= resize_uniform_ok(wide_src, values, 3, 32u, 2u, filters[f]);
        }
    }
    fc_image_destroy(wide_src);

    fc_image_t *tall_src = NULL;
    if (fc_image_create(4u, 16u, FC_PIXFMT_RGB24, &tall_src) != FC_OK || tall_src == NULL) {
        ok = 0;
    } else {
        make_uniform_raw(tall_src, values, 3);
        for (size_t f = 0u; f < 3u; f++) {
            /* 4x16 -> 16x4: vertical-first (4*4=16 < 16*16=256). */
            ok &= resize_uniform_ok(tall_src, values, 3, 16u, 4u, filters[f]);
            /* 4x16 -> 2x32: horizontal-first (16*2=32 < 32*4=128). */
            ok &= resize_uniform_ok(tall_src, values, 3, 2u, 32u, filters[f]);
        }
    }
    fc_image_destroy(tall_src);
    check(ok, "resize both orderings (horizontal-first & vertical-first) preserve uniform");
}

int main(void)
{
    fc_mem_stats_t baseline;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    fc_image_t *src = NULL;
    int created = (make_pattern(&src) == FC_OK && src != NULL);
    check(created, "build 4x3 RGB pattern via set_pixel");
    if (created) {
        test_crop_and_flips(src);
        test_rotate(src);
        test_resize_pattern(src);
        test_invalid_args(src);
    }
    test_resize_uniform();
    test_resize_lanczos_gradient();
    test_resize_both_orderings();
    fc_image_destroy(src);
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
