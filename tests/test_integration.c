#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "framecore/fc_alloc.h"
#include "framecore/fc_bmp.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_png.h"
#include "framecore/fc_ppm.h"
#include "framecore/fc_thread.h"
#include "framecore/fc_transform.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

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

#define IMG_W 32u
#define IMG_H 24u

/* Deterministic RGBA gradient + alpha pattern. */
static fc_pixel_t pattern_pixel(uint32_t x, uint32_t y)
{
    fc_pixel_t p;
    p.r = (uint8_t)(((x * 255u) / (IMG_W - 1u)));
    p.g = (uint8_t)(((y * 255u) / (IMG_H - 1u)));
    p.b = (uint8_t)(((x + y) * 255u) / (IMG_W + IMG_H - 2u));
    p.a = (uint8_t)(255u - (((x * 7u) + (y * 13u)) % 128u));
    return p;
}

static int images_pixels_equal(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->width != b->width || a->height != b->height) {
        return 0;
    }
    for (uint32_t y = 0; y < a->height; y++) {
        for (uint32_t x = 0; x < a->width; x++) {
            fc_pixel_t pa;
            fc_pixel_t pb;
            if (fc_image_get_pixel(a, x, y, &pa) != FC_OK ||
                fc_image_get_pixel(b, x, y, &pb) != FC_OK) {
                return 0;
            }
            if (pa.r != pb.r || pa.g != pb.g || pa.b != pb.b || pa.a != pb.a) {
                return 0;
            }
        }
    }
    return 1;
}

static int channel_diff(uint8_t a, uint8_t b)
{
    int d = (int)a - (int)b;
    return d < 0 ? -d : d;
}

/* Mean absolute difference over R,G,B channels (alpha ignored). */
static double mean_abs_diff_rgb(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->width != b->width || a->height != b->height) {
        return 1e9;
    }
    double sum = 0.0;
    uint64_t count = 0;
    for (uint32_t y = 0; y < a->height; y++) {
        for (uint32_t x = 0; x < a->width; x++) {
            fc_pixel_t pa;
            fc_pixel_t pb;
            if (fc_image_get_pixel(a, x, y, &pa) != FC_OK ||
                fc_image_get_pixel(b, x, y, &pb) != FC_OK) {
                return 1e9;
            }
            sum += (double)channel_diff(pa.r, pb.r);
            sum += (double)channel_diff(pa.g, pb.g);
            sum += (double)channel_diff(pa.b, pb.b);
            count += 3u;
        }
    }
    return count > 0u ? sum / (double)count : 1e9;
}

static void check_filters_survive(const fc_image_t *img, const char *label)
{
    char name[256];
    fc_image_t *out = NULL;

    fc_status_t st = fc_image_box_blur(img, 2u, &out);
    (void)snprintf(name, sizeof(name), "%s: box blur succeeds", label);
    check(st == FC_OK && out != NULL && out->width == img->width && out->height == img->height,
          name);
    fc_image_destroy(out);
    out = NULL;

    st = fc_image_gaussian_blur(img, 1.0, &out);
    (void)snprintf(name, sizeof(name), "%s: gaussian blur succeeds", label);
    check(st == FC_OK && out != NULL && out->width == img->width && out->height == img->height,
          name);
    fc_image_destroy(out);
    out = NULL;

    st = fc_image_edge_detect(img, &out);
    (void)snprintf(name, sizeof(name), "%s: edge detect succeeds", label);
    check(st == FC_OK && out != NULL && out->width == img->width && out->height == img->height,
          name);
    fc_image_destroy(out);
    out = NULL;

    st = fc_image_to_grayscale(img, &out);
    (void)snprintf(name, sizeof(name), "%s: grayscale succeeds", label);
    check(st == FC_OK && out != NULL && out->width == img->width && out->height == img->height,
          name);
    fc_image_destroy(out);
}

int main(void)
{
    fc_mem_stats_t baseline;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    fc_image_t *src = NULL;
    fc_image_t *rgb = NULL;
    fc_image_t *gray = NULL;
    fc_image_t *decoded = NULL;

    /* Build the deterministic 32x24 RGBA pattern. */
    fc_status_t st = fc_image_create(IMG_W, IMG_H, FC_PIXFMT_RGBA32, &src);
    check(st == FC_OK && src != NULL, "create 32x24 RGBA32 image");
    int fill_ok = (st == FC_OK && src != NULL);
    if (fill_ok) {
        for (uint32_t y = 0; y < IMG_H && fill_ok; y++) {
            for (uint32_t x = 0; x < IMG_W; x++) {
                if (fc_image_set_pixel(src, x, y, pattern_pixel(x, y)) != FC_OK) {
                    fill_ok = 0;
                    break;
                }
            }
        }
    }
    check(fill_ok, "fill deterministic RGBA pattern");

    /* RGBA -> RGB24 -> GRAY8 conversion sanity. */
    st = fc_image_convert(src, FC_PIXFMT_RGB24, &rgb);
    check(st == FC_OK && rgb != NULL, "convert RGBA32 -> RGB24");
    if (rgb != NULL) {
        fc_pixel_t got;
        fc_pixel_t want = pattern_pixel(10u, 10u);
        int ok = fc_image_get_pixel(rgb, 10u, 10u, &got) == FC_OK && got.r == want.r &&
                 got.g == want.g && got.b == want.b;
        check(ok, "RGB24 pixel preserves RGB channels");
    }

    st = fc_image_convert(rgb, FC_PIXFMT_GRAY8, &gray);
    check(st == FC_OK && gray != NULL, "convert RGB24 -> GRAY8");
    if (gray != NULL) {
        fc_pixel_t got;
        fc_pixel_t want = pattern_pixel(10u, 10u);
        double luma = 0.299 * (double)want.r + 0.587 * (double)want.g + 0.114 * (double)want.b;
        int expected = (int)(luma + 0.5);
        int ok = fc_image_get_pixel(gray, 10u, 10u, &got) == FC_OK &&
                 channel_diff(got.r, (uint8_t)expected) <= 1 && got.r == got.g && got.g == got.b;
        check(ok, "GRAY8 pixel matches BT.601 luma within 1");
    }

    /* Exact roundtrip: binary PPM on the RGB24 image. */
    {
        fc_buffer_t buf;
        fc_buffer_init(&buf);
        st = fc_ppm_encode(rgb, &buf);
        check(st == FC_OK && buf.len > 2u && buf.data[0] == 'P' && buf.data[1] == '6',
              "PPM encode produces binary P6");
        st = (st == FC_OK) ? fc_ppm_decode(buf.data, buf.len, &decoded) : st;
        check(st == FC_OK && decoded != NULL, "PPM decode succeeds");
        check(images_pixels_equal(rgb, decoded), "PPM roundtrip is pixel-exact");
        fc_image_destroy(decoded);
        decoded = NULL;
        fc_buffer_free(&buf);
    }

    /* Exact roundtrip: PNG on the RGBA image (alpha preserved). */
    {
        fc_buffer_t buf;
        fc_buffer_init(&buf);
        st = fc_png_encode(src, &buf);
        check(st == FC_OK && buf.len > 0u, "PNG encode succeeds");
        st = (st == FC_OK) ? fc_png_decode(buf.data, buf.len, &decoded) : st;
        check(st == FC_OK && decoded != NULL, "PNG decode succeeds");
        check(images_pixels_equal(src, decoded), "PNG roundtrip is pixel-exact (incl. alpha)");
        fc_image_destroy(decoded);
        decoded = NULL;
        fc_buffer_free(&buf);
    }

    /* Exact roundtrip: BMP 32bpp keeps alpha. */
    {
        fc_buffer_t buf;
        fc_buffer_init(&buf);
        st = fc_bmp_encode(src, &buf);
        check(st == FC_OK && buf.len > 0u, "BMP encode succeeds");
        st = (st == FC_OK) ? fc_bmp_decode(buf.data, buf.len, &decoded) : st;
        check(st == FC_OK && decoded != NULL, "BMP decode succeeds");
        check(images_pixels_equal(src, decoded), "BMP roundtrip is pixel-exact (incl. alpha)");
        fc_image_destroy(decoded);
        decoded = NULL;
        fc_buffer_free(&buf);
    }

    /* JPEG quality 92: lossy but within mean-abs tolerance 3. */
    {
        fc_buffer_t buf;
        fc_buffer_init(&buf);
        st = fc_jpeg_encode(src, &buf, 92);
        check(st == FC_OK && buf.len > 0u, "JPEG encode (q92) succeeds");
        st = (st == FC_OK) ? fc_jpeg_decode(buf.data, buf.len, &decoded) : st;
        check(st == FC_OK && decoded != NULL, "JPEG decode succeeds");
        double mean = mean_abs_diff_rgb(src, decoded);
        printf("INFO: JPEG q92 mean abs diff = %.4f (tolerance 3.0)\n", mean);
        check(mean <= 3.0, "JPEG q92 mean abs diff <= 3");
        fc_image_destroy(decoded);
        decoded = NULL;
        fc_buffer_free(&buf);
    }

    /* Pipeline: clone -> crop -> resize bilinear -> gaussian blur -> edge detect. */
    {
        fc_image_t *clone = NULL;
        fc_image_t *cropped = NULL;
        fc_image_t *resized = NULL;
        fc_image_t *blurred = NULL;
        fc_image_t *edge = NULL;

        st = fc_image_clone(src, &clone);
        check(st == FC_OK && clone != NULL && clone->width == IMG_W && clone->height == IMG_H,
              "pipeline: clone succeeds with source dims");

        st = (clone != NULL) ? fc_image_crop(clone, 4u, 4u, 16u, 12u, &cropped) : FC_ERR_INTERNAL;
        check(st == FC_OK && cropped != NULL && cropped->width == 16u && cropped->height == 12u,
              "pipeline: crop(4,4,16,12) succeeds, dims 16x12");

        st = (cropped != NULL) ? fc_image_resize(cropped, 64u, 48u, FC_RESIZE_BILINEAR, &resized)
                               : FC_ERR_INTERNAL;
        check(st == FC_OK && resized != NULL && resized->width == 64u && resized->height == 48u,
              "pipeline: bilinear resize to 64x48 succeeds");

        st = (resized != NULL) ? fc_image_gaussian_blur(resized, 1.0, &blurred) : FC_ERR_INTERNAL;
        check(st == FC_OK && blurred != NULL && blurred->width == 64u && blurred->height == 48u,
              "pipeline: gaussian blur sigma 1 succeeds, dims kept");

        st = (blurred != NULL) ? fc_image_edge_detect(blurred, &edge) : FC_ERR_INTERNAL;
        check(st == FC_OK && edge != NULL && edge->width == 64u && edge->height == 48u,
              "pipeline: edge detect succeeds, dims kept");

        fc_image_destroy(edge);
        fc_image_destroy(blurred);
        fc_image_destroy(resized);
        fc_image_destroy(cropped);
        fc_image_destroy(clone);
    }

    /* Filters must survive on both gray8 and rgba32 inputs. */
    check_filters_survive(gray, "GRAY8");
    check_filters_survive(src, "RGBA32");

    /* FILE-variant roundtrips through /tmp with unique names. */
    {
        char png_path[256];
        char ppm_path[256];
        (void)snprintf(png_path, sizeof(png_path), "/tmp/fc_integration_%ld.png", (long)getpid());
        (void)snprintf(ppm_path, sizeof(ppm_path), "/tmp/fc_integration_%ld.ppm", (long)getpid());

        st = fc_png_encode_file(src, png_path);
        check(st == FC_OK, "PNG encode to file succeeds");
        st = (st == FC_OK) ? fc_png_decode_file(png_path, &decoded) : st;
        check(st == FC_OK && decoded != NULL, "PNG decode from file succeeds");
        check(images_pixels_equal(src, decoded), "PNG file roundtrip is pixel-exact");
        fc_image_destroy(decoded);
        decoded = NULL;
        check(remove(png_path) == 0, "remove temp PNG file");

        st = fc_ppm_encode_file(rgb, ppm_path);
        check(st == FC_OK, "PPM encode to file succeeds");
        st = (st == FC_OK) ? fc_ppm_decode_file(ppm_path, &decoded) : st;
        check(st == FC_OK && decoded != NULL, "PPM decode from file succeeds");
        check(images_pixels_equal(rgb, decoded), "PPM file roundtrip is pixel-exact");
        fc_image_destroy(decoded);
        decoded = NULL;
        check(remove(ppm_path) == 0, "remove temp PPM file");
    }

    fc_image_destroy(gray);
    fc_image_destroy(rgb);
    fc_image_destroy(src);
    fc_image_destroy(decoded);

    /* Leak check against the baseline snapshot. The shared default pool
       holds allocations by design; shut it down first. */
    fc_tpool_default_shutdown();
    fc_mem_stats_t now;
    memset(&now, 0, sizeof(now));
    fc_mem_get_stats(&now);
    printf("INFO: live allocations baseline=%zu final=%zu\n", baseline.live_allocations,
           now.live_allocations);
    check(now.live_allocations == baseline.live_allocations,
          "live allocations returned to baseline (no leaks)");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
