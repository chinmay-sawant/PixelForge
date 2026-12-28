#include "framecore/fc_alloc.h"
#include "framecore/fc_color.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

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

static int diff_u8(uint8_t a, uint8_t b)
{
    int ai = (int)a;
    int bi = (int)b;
    return ai > bi ? ai - bi : bi - ai;
}

static int near_f(float a, float b, float tol)
{
    return fabsf(a - b) <= tol;
}

static fc_pixel_t get_px(const fc_image_t *img, uint32_t x, uint32_t y)
{
    fc_pixel_t p = {0u, 0u, 0u, 0u};
    if (img != NULL) {
        (void)fc_image_get_pixel(img, x, y, &p);
    }
    return p;
}

static fc_image_t *make_solid(uint32_t w, uint32_t h, fc_pixel_format_t fmt, fc_pixel_t color)
{
    fc_image_t *img = NULL;
    if (fc_image_create(w, h, fmt, &img) != FC_OK) {
        return NULL;
    }
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            (void)fc_image_set_pixel(img, x, y, color);
        }
    }
    return img;
}

static fc_image_t *make_impulse(uint32_t w, uint32_t h, uint32_t cx, uint32_t cy, uint8_t bg,
                                uint8_t center)
{
    fc_pixel_t bgpx = {bg, bg, bg, 255u};
    fc_image_t *img = make_solid(w, h, FC_PIXFMT_GRAY8, bgpx);
    if (img == NULL) {
        return NULL;
    }
    fc_pixel_t cpx = {center, center, center, 255u};
    (void)fc_image_set_pixel(img, cx, cy, cpx);
    return img;
}

static int images_data_equal(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->format != b->format || a->width != b->width ||
        a->height != b->height || a->data_size != b->data_size) {
        return 0;
    }
    return memcmp(a->data, b->data, a->data_size) == 0;
}

static int spread_of(fc_pixel_t p)
{
    int r = (int)p.r;
    int g = (int)p.g;
    int b = (int)p.b;
    int mx = r;
    int mn = r;
    if (g > mx) {
        mx = g;
    }
    if (b > mx) {
        mx = b;
    }
    if (g < mn) {
        mn = g;
    }
    if (b < mn) {
        mn = b;
    }
    return mx - mn;
}

int main(void)
{
    fc_mem_stats_t base = {0u, 0u, 0u, 0u, 0u, 0u};
    fc_mem_get_stats(&base);

    /* HSV basics */
    {
        fc_hsv_t hsv = {0.0f, 0.0f, 0.0f};
        fc_rgb_to_hsv(255u, 0u, 0u, &hsv);
        check(near_f(hsv.h, 0.0f, 0.01f) && near_f(hsv.s, 1.0f, 0.001f) &&
                  near_f(hsv.v, 1.0f, 0.001f),
              "hsv red -> (0,1,1)");
        fc_rgb_to_hsv(0u, 255u, 0u, &hsv);
        check(near_f(hsv.h, 120.0f, 0.01f) && near_f(hsv.s, 1.0f, 0.001f) &&
                  near_f(hsv.v, 1.0f, 0.001f),
              "hsv green -> (120,1,1)");
        fc_rgb_to_hsv(0u, 0u, 255u, &hsv);
        check(near_f(hsv.h, 240.0f, 0.01f), "hsv blue -> (240,1,1)");
        fc_rgb_to_hsv(128u, 128u, 128u, &hsv);
        check(near_f(hsv.h, 0.0f, 0.001f) && near_f(hsv.s, 0.0f, 0.001f) &&
                  near_f(hsv.v, 128.0f / 255.0f, 0.001f),
              "hsv gray -> (0,0,g/255)");
        fc_rgb_to_hsv(0u, 0u, 0u, &hsv);
        check(near_f(hsv.h, 0.0f, 0.001f) && near_f(hsv.s, 0.0f, 0.001f) &&
                  near_f(hsv.v, 0.0f, 0.001f),
              "hsv black -> (0,0,0)");
    }

    /* HSV roundtrip grid */
    {
        static const uint8_t vals[] = {0u, 17u, 64u, 128u, 200u, 255u};
        const size_t n = sizeof(vals) / sizeof(vals[0]);
        int ok = 1;
        for (size_t i = 0; i < n; i++) {
            for (size_t j = 0; j < n; j++) {
                for (size_t k = 0; k < n; k++) {
                    fc_hsv_t hsv = {0.0f, 0.0f, 0.0f};
                    fc_pixel_t back = {0u, 0u, 0u, 0u};
                    fc_rgb_to_hsv(vals[i], vals[j], vals[k], &hsv);
                    if (!(hsv.h >= 0.0f && hsv.h < 360.0f && hsv.s >= 0.0f && hsv.s <= 1.0f &&
                          hsv.v >= 0.0f && hsv.v <= 1.0f)) {
                        ok = 0;
                    }
                    fc_hsv_to_rgb(&hsv, &back);
                    if (back.a != 255u || diff_u8(back.r, vals[i]) > 1 ||
                        diff_u8(back.g, vals[j]) > 1 || diff_u8(back.b, vals[k]) > 1) {
                        ok = 0;
                    }
                }
            }
        }
        check(ok, "rgb->hsv->rgb roundtrip grid within 1");
    }

    /* hsv_to_rgb clamping / wrapping */
    {
        fc_hsv_t hsv = {360.0f, 2.0f, 1.0f};
        fc_pixel_t p = {0u, 0u, 0u, 0u};
        fc_hsv_to_rgb(&hsv, &p);
        check(p.r == 255u && p.g == 0u && p.b == 0u && p.a == 255u,
              "hsv_to_rgb wraps h=360 and clamps s");
        hsv.h = -120.0f;
        hsv.s = 1.0f;
        fc_hsv_to_rgb(&hsv, &p);
        check(p.r == 0u && p.g == 0u && p.b == 255u, "hsv_to_rgb wraps negative h");
    }

    /* YUV */
    {
        fc_yuv_t yuv = {0.0f, 0.0f, 0.0f};
        fc_rgb_to_yuv(255u, 0u, 0u, &yuv);
        check(fabsf(yuv.y - 76.0f) <= 2.0f && fabsf(yuv.u - 85.0f) <= 2.0f &&
                  fabsf(yuv.v - 255.0f) <= 2.0f,
              "yuv pure red approx (76,85,255)");
        static const uint8_t vals[] = {0u, 17u, 64u, 128u, 200u, 255u};
        const size_t n = sizeof(vals) / sizeof(vals[0]);
        int ok = 1;
        for (size_t i = 0; i < n; i++) {
            for (size_t j = 0; j < n; j++) {
                for (size_t k = 0; k < n; k++) {
                    fc_yuv_t t = {0.0f, 0.0f, 0.0f};
                    fc_pixel_t back = {0u, 0u, 0u, 0u};
                    fc_rgb_to_yuv(vals[i], vals[j], vals[k], &t);
                    fc_yuv_to_rgb(&t, &back);
                    if (back.a != 255u || diff_u8(back.r, vals[i]) > 2 ||
                        diff_u8(back.g, vals[j]) > 2 || diff_u8(back.b, vals[k]) > 2) {
                        ok = 0;
                    }
                }
            }
        }
        check(ok, "rgb->yuv->rgb roundtrip grid within 2");
    }

    /* Grayscale values + format */
    {
        fc_pixel_t red = {255u, 0u, 0u, 255u};
        fc_image_t *src = make_solid(1u, 1u, FC_PIXFMT_RGB24, red);
        fc_image_t *gray = NULL;
        fc_status_t st = fc_image_to_grayscale(src, &gray);
        check(st == FC_OK && gray != NULL && gray->format == FC_PIXFMT_GRAY8 &&
                  diff_u8(get_px(gray, 0u, 0u).r, 76u) <= 1,
              "grayscale pure red = 76 (+-1), GRAY8");
        fc_image_destroy(gray);
        gray = NULL;

        fc_pixel_t green = {0u, 255u, 0u, 255u};
        fc_image_destroy(src);
        src = make_solid(1u, 1u, FC_PIXFMT_RGB24, green);
        st = fc_image_to_grayscale(src, &gray);
        check(st == FC_OK && gray != NULL && diff_u8(get_px(gray, 0u, 0u).r, 150u) <= 1,
              "grayscale pure green = 150 (+-1)");
        fc_image_destroy(gray);
        gray = NULL;

        fc_pixel_t blue = {0u, 0u, 255u, 255u};
        fc_image_destroy(src);
        src = make_solid(1u, 1u, FC_PIXFMT_RGB24, blue);
        st = fc_image_to_grayscale(src, &gray);
        check(st == FC_OK && gray != NULL && diff_u8(get_px(gray, 0u, 0u).r, 29u) <= 1,
              "grayscale pure blue = 29 (+-1)");
        fc_image_destroy(gray);
        fc_image_destroy(src);
        check(fc_image_to_grayscale(NULL, &gray) == FC_ERR_INVALID_ARG && gray == NULL,
              "grayscale NULL src invalid");
        check(fc_image_to_grayscale(src, NULL) == FC_ERR_INVALID_ARG, "grayscale NULL out invalid");
    }

    /* Box blur */
    {
        fc_pixel_t uni = {80u, 120u, 200u, 255u};
        fc_image_t *src = make_solid(8u, 8u, FC_PIXFMT_RGB24, uni);
        fc_image_t *out = NULL;
        fc_status_t st = fc_image_box_blur(src, 2u, &out);
        int ok = (st == FC_OK && out != NULL && out->format == FC_PIXFMT_RGB24);
        if (ok) {
            for (uint32_t y = 0; y < 8u && ok; y++) {
                for (uint32_t x = 0; x < 8u; x++) {
                    fc_pixel_t p = get_px(out, x, y);
                    if (p.r != uni.r || p.g != uni.g || p.b != uni.b) {
                        ok = 0;
                    }
                }
            }
        }
        check(ok, "box blur uniform unchanged exact (radius 2)");
        fc_image_destroy(out);
        out = NULL;

        st = fc_image_box_blur(src, 0u, &out);
        check(st == FC_OK && out != NULL && images_data_equal(src, out),
              "box blur radius 0 identity");
        fc_image_destroy(out);
        out = NULL;

        check(fc_image_box_blur(src, 1025u, &out) == FC_ERR_INVALID_ARG && out == NULL,
              "box blur radius >1024 invalid");
        fc_image_destroy(src);

        fc_image_t *imp = make_impulse(5u, 5u, 2u, 2u, 0u, 255u);
        st = fc_image_box_blur(imp, 1u, &out);
        ok = (st == FC_OK && out != NULL);
        int center = ok ? (int)get_px(out, 2u, 2u).r : 255;
        int neigh = ok ? (int)get_px(out, 2u, 1u).r : 0;
        int corner = ok ? (int)get_px(out, 0u, 0u).r : 99;
        check(ok && center < 100 && center > 0 && neigh > 0 && neigh < 100 && corner == 0,
              "box blur impulse center drops, neighbours rise");
        fc_image_destroy(out);
        fc_image_destroy(imp);
    }

    /* Gaussian blur */
    {
        fc_pixel_t uni = {200u, 60u, 30u, 255u};
        fc_image_t *src = make_solid(8u, 8u, FC_PIXFMT_RGB24, uni);
        fc_image_t *out = NULL;
        fc_status_t st = fc_image_gaussian_blur(src, 1.0, &out);
        int ok = (st == FC_OK && out != NULL && out->format == FC_PIXFMT_RGB24);
        if (ok) {
            for (uint32_t y = 0; y < 8u && ok; y++) {
                for (uint32_t x = 0; x < 8u; x++) {
                    fc_pixel_t p = get_px(out, x, y);
                    if (diff_u8(p.r, uni.r) > 1 || diff_u8(p.g, uni.g) > 1 ||
                        diff_u8(p.b, uni.b) > 1) {
                        ok = 0;
                    }
                }
            }
        }
        check(ok, "gaussian blur uniform unchanged");
        fc_image_destroy(out);
        out = NULL;
        fc_image_destroy(src);

        check(fc_image_gaussian_blur(NULL, 1.0, &out) == FC_ERR_INVALID_ARG && out == NULL,
              "gaussian NULL src invalid");

        fc_image_t *imp = make_impulse(9u, 9u, 4u, 4u, 0u, 255u);
        fc_image_t *box = NULL;
        fc_image_t *gau = NULL;
        st = fc_image_box_blur(imp, 1u, &box);
        fc_status_t st2 = fc_image_gaussian_blur(imp, 1.0, &gau);
        ok = (st == FC_OK && st2 == FC_OK && box != NULL && gau != NULL);
        int g_dist2 = ok ? (int)get_px(gau, 6u, 4u).r : 0;
        int b_dist2 = ok ? (int)get_px(box, 6u, 4u).r : 99;
        int g_center = ok ? (int)get_px(gau, 4u, 4u).r : 255;
        check(ok && g_dist2 > 0 && b_dist2 == 0 && g_center > 0 && g_center < 255,
              "gaussian impulse spreads wider than box radius 1");
        check(fc_image_gaussian_blur(imp, 0.0, &out) == FC_ERR_INVALID_ARG && out == NULL,
              "gaussian sigma 0 invalid");
        check(fc_image_gaussian_blur(imp, -1.0, &out) == FC_ERR_INVALID_ARG && out == NULL,
              "gaussian sigma negative invalid");
        fc_image_destroy(box);
        fc_image_destroy(gau);
        fc_image_destroy(imp);
    }

    /* Sharpen */
    {
        fc_image_t *imp = make_impulse(5u, 5u, 2u, 2u, 100u, 200u);
        fc_image_t *out = NULL;
        fc_status_t st = fc_image_sharpen(imp, 1.0f, &out);
        int ok = (st == FC_OK && out != NULL);
        int center = ok ? (int)get_px(out, 2u, 2u).r : 0;
        int neigh = ok ? (int)get_px(out, 2u, 1u).r : 200;
        check(ok && center > 200 && neigh < 100,
              "sharpen impulse center increases, neighbour decreases");
        fc_image_destroy(out);
        out = NULL;
        st = fc_image_sharpen(imp, 0.0f, &out);
        check(st == FC_OK && out != NULL && images_data_equal(imp, out),
              "sharpen amount 0 identity");
        fc_image_destroy(out);
        out = NULL;
        check(fc_image_sharpen(imp, -0.5f, &out) == FC_ERR_INVALID_ARG && out == NULL,
              "sharpen negative amount invalid");
        fc_image_destroy(imp);
    }

    /* Edge detect */
    {
        fc_image_t *img = NULL;
        fc_status_t st = fc_image_create(16u, 16u, FC_PIXFMT_RGB24, &img);
        check(st == FC_OK && img != NULL, "edge test image created");
        if (img != NULL) {
            fc_pixel_t black = {0u, 0u, 0u, 255u};
            fc_pixel_t white = {255u, 255u, 255u, 255u};
            for (uint32_t y = 0; y < 16u; y++) {
                for (uint32_t x = 0; x < 16u; x++) {
                    (void)fc_image_set_pixel(img, x, y, x < 8u ? black : white);
                }
            }
        }
        fc_image_t *out = NULL;
        st = fc_image_edge_detect(img, &out);
        int ok = (st == FC_OK && out != NULL && out->format == FC_PIXFMT_GRAY8);
        int e7 = ok ? (int)get_px(out, 7u, 8u).r : 0;
        int e8 = ok ? (int)get_px(out, 8u, 8u).r : 0;
        int flat_l = ok ? (int)get_px(out, 2u, 8u).r : 99;
        int flat_r = ok ? (int)get_px(out, 13u, 8u).r : 99;
        check(ok && e7 > 200 && e8 > 200 && flat_l == 0 && flat_r == 0,
              "edge detect vertical step bright, flats zero");
        fc_image_destroy(out);
        out = NULL;
        fc_image_destroy(img);

        fc_pixel_t flatc = {128u, 128u, 128u, 255u};
        fc_image_t *flat = make_solid(6u, 6u, FC_PIXFMT_RGB24, flatc);
        st = fc_image_edge_detect(flat, &out);
        ok = (st == FC_OK && out != NULL);
        if (ok) {
            for (uint32_t y = 0; y < 6u && ok; y++) {
                for (uint32_t x = 0; x < 6u; x++) {
                    if (get_px(out, x, y).r != 0u) {
                        ok = 0;
                    }
                }
            }
        }
        check(ok, "edge detect flat image all zero");
        fc_image_destroy(out);
        fc_image_destroy(flat);
    }

    /* Brightness / contrast */
    {
        fc_pixel_t c100 = {100u, 100u, 100u, 255u};
        fc_image_t *img = make_solid(2u, 1u, FC_PIXFMT_RGB24, c100);
        check(fc_image_adjust_brightness_contrast(img, 50, 1.0f) == FC_OK &&
                  get_px(img, 0u, 0u).r == 150u,
              "brightness +50 on 100 -> 150");
        fc_image_destroy(img);

        fc_pixel_t c250 = {250u, 10u, 10u, 255u};
        img = make_solid(1u, 1u, FC_PIXFMT_RGB24, c250);
        check(fc_image_adjust_brightness_contrast(img, 50, 1.0f) == FC_OK &&
                  get_px(img, 0u, 0u).r == 255u,
              "brightness clamps at 255");
        fc_image_destroy(img);

        fc_pixel_t cmix = {10u, 200u, 90u, 255u};
        img = make_solid(1u, 1u, FC_PIXFMT_RGB24, cmix);
        check(fc_image_adjust_brightness_contrast(img, 0, 0.0f) == FC_OK, "contrast 0 runs");
        {
            fc_pixel_t p = get_px(img, 0u, 0u);
            int mid = (p.r == 127u || p.r == 128u) && (p.g == 127u || p.g == 128u) &&
                      (p.b == 127u || p.b == 128u);
            check(mid, "contrast 0 -> all mid 127/128");
        }
        check(fc_image_adjust_brightness_contrast(img, 0, -1.0f) == FC_ERR_INVALID_ARG,
              "contrast negative invalid");
        check(fc_image_adjust_brightness_contrast(img, 256, 1.0f) == FC_ERR_INVALID_ARG,
              "brightness >255 invalid");
        check(fc_image_adjust_brightness_contrast(img, -256, 1.0f) == FC_ERR_INVALID_ARG,
              "brightness <-255 invalid");
        fc_image_destroy(img);

        fc_pixel_t c200 = {200u, 200u, 200u, 255u};
        img = make_solid(1u, 1u, FC_PIXFMT_RGB24, c200);
        check(fc_image_adjust_brightness_contrast(img, 0, 2.0f) == FC_OK &&
                  get_px(img, 0u, 0u).r >= 250u,
              "contrast 2 on 200 -> 255 clamp approx");
        fc_image_destroy(img);

        /* copy variant leaves source untouched */
        fc_pixel_t c50 = {50u, 50u, 50u, 255u};
        fc_image_t *src = make_solid(1u, 1u, FC_PIXFMT_RGB24, c50);
        fc_image_t *copy = NULL;
        fc_status_t st = fc_image_adjust_brightness_contrast_copy(src, 10, 1.0f, &copy);
        check(st == FC_OK && copy != NULL && get_px(copy, 0u, 0u).r == 60u &&
                  get_px(src, 0u, 0u).r == 50u,
              "brightness_contrast_copy applies to copy only");
        fc_image_destroy(copy);
        copy = NULL;
        check(fc_image_adjust_brightness_contrast_copy(src, 0, -1.0f, &copy) ==
                      FC_ERR_INVALID_ARG &&
                  copy == NULL,
              "brightness_contrast_copy invalid contrast");
        fc_image_destroy(src);

        /* alpha preserved on RGBA */
        fc_pixel_t rgba = {100u, 100u, 100u, 77u};
        img = make_solid(1u, 1u, FC_PIXFMT_RGBA32, rgba);
        check(fc_image_adjust_brightness_contrast(img, 50, 1.0f) == FC_OK &&
                  get_px(img, 0u, 0u).r == 150u && get_px(img, 0u, 0u).a == 77u,
              "brightness_contrast preserves alpha");
        fc_image_destroy(img);
    }

    /* Saturation */
    {
        fc_pixel_t muted = {170u, 130u, 130u, 255u};
        fc_image_t *img = make_solid(1u, 1u, FC_PIXFMT_RGB24, muted);
        check(fc_image_adjust_saturation(img, 0.0f) == FC_OK, "saturation 0 runs");
        {
            fc_pixel_t p = get_px(img, 0u, 0u);
            check(spread_of(p) <= 1, "saturation 0 -> r==g==b within 1");
        }
        fc_image_destroy(img);

        img = make_solid(1u, 1u, FC_PIXFMT_RGBA32, muted);
        {
            fc_pixel_t with_a = muted;
            with_a.a = 200u;
            fc_image_destroy(img);
            img = make_solid(1u, 1u, FC_PIXFMT_RGBA32, with_a);
        }
        fc_image_t *before = NULL;
        check(fc_image_clone(img, &before) == FC_OK, "saturation identity clone");
        check(fc_image_adjust_saturation(img, 1.0f) == FC_OK &&
                  diff_u8(get_px(img, 0u, 0u).r, muted.r) <= 1 &&
                  diff_u8(get_px(img, 0u, 0u).g, muted.g) <= 1 &&
                  diff_u8(get_px(img, 0u, 0u).b, muted.b) <= 1 && get_px(img, 0u, 0u).a == 200u,
              "saturation 1 identity within 1, alpha preserved");
        fc_image_destroy(before);
        fc_image_destroy(img);

        img = make_solid(1u, 1u, FC_PIXFMT_RGB24, muted);
        int before_spread = spread_of(get_px(img, 0u, 0u));
        check(fc_image_adjust_saturation(img, 2.0f) == FC_OK, "saturation 2 runs");
        check(spread_of(get_px(img, 0u, 0u)) > before_spread + 10,
              "saturation 2 on muted color increases spread");
        check(fc_image_adjust_saturation(img, -1.0f) == FC_ERR_INVALID_ARG,
              "saturation negative invalid");
        fc_image_destroy(img);

        /* copy variant */
        img = make_solid(1u, 1u, FC_PIXFMT_RGB24, muted);
        fc_image_t *copy = NULL;
        fc_status_t st = fc_image_adjust_saturation_copy(img, 0.0f, &copy);
        check(st == FC_OK && copy != NULL && spread_of(get_px(copy, 0u, 0u)) <= 1 &&
                  spread_of(get_px(img, 0u, 0u)) == before_spread,
              "saturation_copy applies to copy only");
        fc_image_destroy(copy);
        fc_image_destroy(img);
    }

    /* Alpha blend pixel */
    {
        fc_pixel_t fg = {255u, 255u, 255u, 128u};
        fc_pixel_t bg = {0u, 0u, 0u, 255u};
        fc_pixel_t out = fc_alpha_blend_pixel(fg, bg, 1.0f);
        check(diff_u8(out.r, 128u) <= 1 && diff_u8(out.g, 128u) <= 1 && diff_u8(out.b, 128u) <= 1 &&
                  out.a == 255u,
              "blend_pixel white a128 over black a255 -> 128ish");
        out = fc_alpha_blend_pixel(fg, bg, 0.0f);
        check(out.r == 0u && out.g == 0u && out.b == 0u && out.a == 255u,
              "blend_pixel opacity 0 -> bg");
        fc_pixel_t zero = {0u, 0u, 0u, 0u};
        out = fc_alpha_blend_pixel(zero, zero, 1.0f);
        check(out.r == 0u && out.g == 0u && out.b == 0u && out.a == 0u,
              "blend_pixel both transparent -> 0,0,0,0");
        fc_pixel_t opaque_red = {255u, 0u, 0u, 255u};
        fc_pixel_t blue255 = {0u, 0u, 255u, 255u};
        out = fc_alpha_blend_pixel(opaque_red, blue255, 0.5f);
        check(diff_u8(out.r, 128u) <= 1 && diff_u8(out.b, 128u) <= 1 && out.a == 255u,
              "blend_pixel red opacity 0.5 over blue -> mid");
    }

    /* Alpha composite */
    {
        fc_pixel_t blue = {0u, 0u, 255u, 255u};
        fc_pixel_t red = {255u, 0u, 0u, 255u};
        fc_image_t *dst = make_solid(6u, 6u, FC_PIXFMT_RGB24, blue);
        fc_image_t *src = make_solid(4u, 4u, FC_PIXFMT_RGB24, red);
        check(fc_image_alpha_composite(dst, src, 2, 1, 1.0f) == FC_OK, "composite runs");
        {
            fc_pixel_t in1 = get_px(dst, 2u, 1u);
            fc_pixel_t in2 = get_px(dst, 5u, 4u);
            fc_pixel_t out1 = get_px(dst, 1u, 1u);
            fc_pixel_t out2 = get_px(dst, 2u, 0u);
            check(in1.r == 255u && in1.b == 0u && in2.r == 255u && in2.b == 0u && out1.b == 255u &&
                      out2.b == 255u,
                  "composite opaque red at offset, blue outside");
        }
        fc_image_destroy(dst);
        fc_image_destroy(src);

        /* opacity 0 unchanged */
        dst = make_solid(4u, 4u, FC_PIXFMT_RGB24, blue);
        src = make_solid(4u, 4u, FC_PIXFMT_RGB24, red);
        check(fc_image_alpha_composite(dst, src, 0, 0, 0.0f) == FC_OK &&
                  get_px(dst, 0u, 0u).b == 255u && get_px(dst, 3u, 3u).b == 255u,
              "composite opacity 0 unchanged");
        check(fc_image_alpha_composite(dst, src, 0, 0, 1.5f) == FC_ERR_INVALID_ARG,
              "composite opacity >1 invalid");
        check(fc_image_alpha_composite(dst, src, 0, 0, -0.1f) == FC_ERR_INVALID_ARG,
              "composite opacity <0 invalid");
        check(fc_image_alpha_composite(NULL, src, 0, 0, 1.0f) == FC_ERR_INVALID_ARG,
              "composite NULL dst invalid");
        fc_image_destroy(dst);
        fc_image_destroy(src);

        /* negative offset clipping */
        dst = make_solid(4u, 4u, FC_PIXFMT_RGB24, blue);
        src = make_solid(4u, 4u, FC_PIXFMT_RGB24, red);
        check(fc_image_alpha_composite(dst, src, -2, -2, 1.0f) == FC_OK,
              "composite negative offset runs (clipped)");
        {
            fc_pixel_t c00 = get_px(dst, 0u, 0u);
            fc_pixel_t c11 = get_px(dst, 1u, 1u);
            fc_pixel_t c20 = get_px(dst, 2u, 0u);
            fc_pixel_t c02 = get_px(dst, 0u, 2u);
            check(c00.r == 255u && c11.r == 255u && c20.b == 255u && c02.b == 255u,
                  "composite negative offset correct corner");
        }
        /* partly past bottom-right edge */
        fc_image_destroy(dst);
        dst = make_solid(4u, 4u, FC_PIXFMT_RGB24, blue);
        check(fc_image_alpha_composite(dst, src, 3, 3, 1.0f) == FC_OK &&
                  get_px(dst, 3u, 3u).r == 255u && get_px(dst, 2u, 3u).b == 255u,
              "composite overflow offset clipped");
        /* fully outside: no-op */
        check(fc_image_alpha_composite(dst, src, 100, 100, 1.0f) == FC_OK &&
                  get_px(dst, 0u, 0u).b == 255u,
              "composite fully outside no-op");
        check(fc_image_alpha_composite(dst, src, -100, -100, 1.0f) == FC_OK,
              "composite fully negative outside no-op");
        fc_image_destroy(dst);
        fc_image_destroy(src);

        /* semi-transparent RGBA over opaque */
        fc_pixel_t rgba_fg = {255u, 255u, 255u, 128u};
        fc_pixel_t rgba_bg = {0u, 0u, 0u, 255u};
        dst = make_solid(1u, 1u, FC_PIXFMT_RGBA32, rgba_bg);
        src = make_solid(1u, 1u, FC_PIXFMT_RGBA32, rgba_fg);
        check(fc_image_alpha_composite(dst, src, 0, 0, 1.0f) == FC_OK &&
                  diff_u8(get_px(dst, 0u, 0u).r, 128u) <= 1 && get_px(dst, 0u, 0u).a == 255u,
              "composite semi-transparent white over black -> 128");
        fc_image_destroy(dst);
        fc_image_destroy(src);
    }

    /* image_valid checked arithmetic (#15): a packed row of 2^32 bytes
     * (0x40000000 px * 4 channels) wraps to 0 in unchecked 32-bit size_t
     * math; the checked stride computation must reject it instead of
     * letting the filter run. Likewise stride*(height-1) overflow. */
    {
        uint8_t backing[64];
        fc_image_t fake;
        memset(backing, 0xABu, sizeof(backing));
        memset(&fake, 0, sizeof(fake));
        fake.width = 0x40000000u;
        fake.height = 2u;
        fake.format = FC_PIXFMT_RGBA32;
        fake.data = backing;
        fake.stride = 64u;
        fake.data_size = sizeof(backing);
        check(fc_image_adjust_brightness_contrast(&fake, 10, 1.0f) == FC_ERR_INVALID_ARG &&
                  backing[0] == 0xABu && backing[sizeof(backing) - 1u] == 0xABu,
              "filter image_valid rejects 2^32 packed row, buffer untouched (#15)");

        memset(&fake, 0, sizeof(fake));
        fake.width = 1u;
        fake.height = 3u;
        fake.format = FC_PIXFMT_GRAY8;
        fake.data = backing;
        fake.stride = ((size_t)-1) / 2u + 1u;
        fake.data_size = (size_t)-1;
        check(fc_image_adjust_brightness_contrast(&fake, 10, 1.0f) == FC_ERR_INVALID_ARG &&
                  backing[0] == 0xABu,
              "filter image_valid rejects stride*(height-1) overflow (#15)");
    }

    /* Leak check */
    {
        fc_mem_stats_t now = {0u, 0u, 0u, 0u, 0u, 0u};
        fc_tpool_default_shutdown();
        fc_mem_get_stats(&now);
        check(now.live_allocations == base.live_allocations && now.live_bytes == base.live_bytes,
              "no leaks (live allocations/bytes back to baseline)");
        if (now.live_allocations != base.live_allocations || now.live_bytes != base.live_bytes) {
            printf("  baseline live=%zu bytes=%zu, now live=%zu bytes=%zu\n", base.live_allocations,
                   base.live_bytes, now.live_allocations, now.live_bytes);
        }
    }

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
