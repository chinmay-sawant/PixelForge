#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_thread.h"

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

static int abs_diff(int a, int b)
{
    int d = a - b;
    return (d < 0) ? -d : d;
}

/* Encode src at quality, decode, compare channel-wise. Returns max_err. */
static fc_status_t roundtrip(const fc_image_t *src, int quality, fc_image_t **decoded_out,
                             int *max_err_out, double *mean_err_out)
{
    fc_buffer_t buf;
    fc_image_t *dec = NULL;
    fc_status_t st;
    int max_err = 0;
    double sum = 0.0;
    size_t count = 0;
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
            int errs[3];
            int ci;
            st = fc_image_get_pixel(src, x, y, &a);
            if (st != FC_OK) {
                fc_image_destroy(dec);
                return st;
            }
            st = fc_image_get_pixel(dec, x, y, &b);
            if (st != FC_OK) {
                fc_image_destroy(dec);
                return st;
            }
            if (src->format == FC_PIXFMT_GRAY8) {
                errs[0] = abs_diff((int)a.r, (int)b.r);
                errs[1] = errs[0];
                errs[2] = errs[0];
            } else {
                errs[0] = abs_diff((int)a.r, (int)b.r);
                errs[1] = abs_diff((int)a.g, (int)b.g);
                errs[2] = abs_diff((int)a.b, (int)b.b);
            }
            for (ci = 0; ci < 3; ++ci) {
                if (errs[ci] > max_err) {
                    max_err = errs[ci];
                }
                sum += (double)errs[ci];
                count += 1u;
            }
        }
    }
    *max_err_out = max_err;
    *mean_err_out = (count != 0u) ? (sum / (double)count) : 0.0;
    *decoded_out = dec;
    return FC_OK;
}

static fc_status_t make_image(uint32_t w, uint32_t h, fc_pixel_format_t fmt, fc_image_t **out)
{
    return fc_image_create(w, h, fmt, out);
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

static void fill_gradient(fc_image_t *img)
{
    uint32_t x;
    uint32_t y;
    for (y = 0; y < img->height; ++y) {
        for (x = 0; x < img->width; ++x) {
            fc_pixel_t px;
            uint32_t w = img->width;
            uint32_t h = img->height;
            if (img->format == FC_PIXFMT_GRAY8) {
                uint32_t dw = (w > 1u) ? (w - 1u) : 1u;
                uint32_t dh = (h > 1u) ? (h - 1u) : 1u;
                uint32_t v = (x * 255u) / dw / 2u + (y * 255u) / dh / 2u;
                if (v > 255u) {
                    v = 255u;
                }
                px.r = (uint8_t)v;
                px.g = (uint8_t)v;
                px.b = (uint8_t)v;
            } else {
                uint32_t dw = (w > 1u) ? (w - 1u) : 1u;
                uint32_t dh = (h > 1u) ? (h - 1u) : 1u;
                uint32_t ds = ((w + h) > 2u) ? (w + h - 2u) : 1u;
                px.r = (uint8_t)((x * 255u) / dw);
                px.g = (uint8_t)((y * 255u) / dh);
                px.b = (uint8_t)(((x + y) * 255u) / ds);
            }
            px.a = 255;
            (void)fc_image_set_pixel(img, x, y, px);
        }
    }
}

int main(void)
{
    fc_mem_stats_t base_stats;
    fc_mem_stats_t end_stats;
    fc_image_t *img = NULL;
    fc_image_t *dec = NULL;
    fc_status_t st;
    int max_err = 0;
    double mean_err = 0.0;
    char name[128];

    fc_mem_get_stats(&base_stats);

    /* Solid colors, 16x16, quality 90: max channel error <= 4. */
    {
        static const struct {
            const char *label;
            uint8_t r;
            uint8_t g;
            uint8_t b;
        } solids[4] = {
            {"black", 0, 0, 0},
            {"white", 255, 255, 255},
            {"red", 255, 0, 0},
            {"midblue", 30, 90, 200},
        };
        int i;
        for (i = 0; i < 4; ++i) {
            dec = NULL;
            max_err = 0;
            mean_err = 0.0;
            st = make_image(16u, 16u, FC_PIXFMT_RGB24, &img);
            if (st == FC_OK) {
                fill_solid(img, solids[i].r, solids[i].g, solids[i].b);
                st = roundtrip(img, 90, &dec, &max_err, &mean_err);
            }
            snprintf(name, sizeof(name), "solid %s 16x16 q90 max<=4 (max=%d mean=%.3f st=%d)",
                     solids[i].label, max_err, mean_err, (int)st);
            check(st == FC_OK && max_err <= 4, name);
            if (dec != NULL) {
                check(dec->format == FC_PIXFMT_RGB24 && dec->width == 16u && dec->height == 16u,
                      "solid decode format/dims");
                fc_image_destroy(dec);
            }
            if (img != NULL) {
                fc_image_destroy(img);
                img = NULL;
            }
        }
    }

    /* Smooth gradient 24x24 q90: max <= 6, mean small. */
    dec = NULL;
    max_err = 0;
    mean_err = 0.0;
    st = make_image(24u, 24u, FC_PIXFMT_RGB24, &img);
    if (st == FC_OK) {
        fill_gradient(img);
        st = roundtrip(img, 90, &dec, &max_err, &mean_err);
    }
    snprintf(name, sizeof(name), "gradient 24x24 q90 max<=6 (max=%d mean=%.3f st=%d)", max_err,
             mean_err, (int)st);
    check(st == FC_OK && max_err <= 6 && mean_err <= 2.0, name);
    if (dec != NULL) {
        fc_image_destroy(dec);
        dec = NULL;
    }
    if (img != NULL) {
        fc_image_destroy(img);
        img = NULL;
    }

    /* Odd / tiny sizes round-trip. */
    {
        static const struct {
            uint32_t w;
            uint32_t h;
            int tol;
        } sizes[3] = {{1u, 1u, 4}, {8u, 8u, 6}, {7u, 5u, 10}};
        int i;
        for (i = 0; i < 3; ++i) {
            dec = NULL;
            max_err = 0;
            mean_err = 0.0;
            st = make_image(sizes[i].w, sizes[i].h, FC_PIXFMT_RGB24, &img);
            if (st == FC_OK) {
                fill_gradient(img);
                st = roundtrip(img, 90, &dec, &max_err, &mean_err);
            }
            snprintf(name, sizeof(name), "size %ux%u q90 max<=%d (max=%d mean=%.3f st=%d)",
                     (unsigned)sizes[i].w, (unsigned)sizes[i].h, sizes[i].tol, max_err, mean_err,
                     (int)st);
            check(st == FC_OK && max_err <= sizes[i].tol, name);
            if (dec != NULL) {
                check(dec->width == sizes[i].w && dec->height == sizes[i].h,
                      "odd size dims preserved");
                fc_image_destroy(dec);
                dec = NULL;
            }
            if (img != NULL) {
                fc_image_destroy(img);
                img = NULL;
            }
        }
    }

    /* 1x1 solid keeps tolerance tight. */
    dec = NULL;
    max_err = 0;
    mean_err = 0.0;
    st = make_image(1u, 1u, FC_PIXFMT_RGB24, &img);
    if (st == FC_OK) {
        fill_solid(img, 200, 40, 90);
        st = roundtrip(img, 95, &dec, &max_err, &mean_err);
    }
    snprintf(name, sizeof(name), "1x1 solid q95 max<=4 (max=%d mean=%.3f st=%d)", max_err, mean_err,
             (int)st);
    check(st == FC_OK && max_err <= 4, name);
    if (dec != NULL) {
        fc_image_destroy(dec);
        dec = NULL;
    }
    if (img != NULL) {
        fc_image_destroy(img);
        img = NULL;
    }

    /* Grayscale source: encodes as gray, decodes as GRAY8. */
    dec = NULL;
    max_err = 0;
    mean_err = 0.0;
    st = make_image(16u, 16u, FC_PIXFMT_GRAY8, &img);
    if (st == FC_OK) {
        fill_gradient(img);
        st = roundtrip(img, 90, &dec, &max_err, &mean_err);
    }
    snprintf(name, sizeof(name), "gray8 gradient q90 max<=6 (max=%d mean=%.3f st=%d)", max_err,
             mean_err, (int)st);
    check(st == FC_OK && max_err <= 6, name);
    if (dec != NULL) {
        check(dec->format == FC_PIXFMT_GRAY8, "gray decode format is GRAY8");
        fc_image_destroy(dec);
        dec = NULL;
    }
    if (img != NULL) {
        fc_image_destroy(img);
        img = NULL;
    }

    /* RGBA source (alpha dropped) still encodes/decodes. */
    dec = NULL;
    max_err = 0;
    mean_err = 0.0;
    st = make_image(16u, 16u, FC_PIXFMT_RGBA32, &img);
    if (st == FC_OK) {
        fill_gradient(img);
        st = roundtrip(img, 90, &dec, &max_err, &mean_err);
    }
    snprintf(name, sizeof(name), "rgba source q90 max<=6 (max=%d mean=%.3f st=%d)", max_err,
             mean_err, (int)st);
    check(st == FC_OK && max_err <= 6, name);
    if (dec != NULL) {
        check(dec->format == FC_PIXFMT_RGB24, "rgba source decode format is RGB24");
        fc_image_destroy(dec);
        dec = NULL;
    }
    if (img != NULL) {
        fc_image_destroy(img);
        img = NULL;
    }

    /* Truncated stream rejected without crashing. */
    {
        fc_buffer_t buf;
        fc_image_t *tdec = NULL;
        fc_buffer_init(&buf);
        st = make_image(16u, 16u, FC_PIXFMT_RGB24, &img);
        if (st == FC_OK) {
            fill_gradient(img);
            st = fc_jpeg_encode(img, &buf, 90);
        }
        check(st == FC_OK && buf.len > 4u, "truncation setup encodes");
        if (st == FC_OK && buf.len > 4u) {
            st = fc_jpeg_decode(buf.data, buf.len / 2u, &tdec);
            check(st != FC_OK && tdec == NULL, "truncated stream rejected");
            if (tdec != NULL) {
                fc_image_destroy(tdec);
            }
        }
        fc_buffer_free(&buf);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }

    /* Garbage and short inputs rejected. */
    {
        static const uint8_t garbage[32] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                            0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
                                            0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
                                            0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x0F};
        static const uint8_t soi_only[2] = {0xFF, 0xD8};
        static const uint8_t one_byte[1] = {0xFF};
        fc_image_t *gdec = NULL;
        check(fc_jpeg_decode(garbage, sizeof(garbage), &gdec) != FC_OK && gdec == NULL,
              "garbage input rejected");
        check(fc_jpeg_decode(soi_only, sizeof(soi_only), &gdec) != FC_OK && gdec == NULL,
              "SOI-only input rejected");
        check(fc_jpeg_decode(one_byte, sizeof(one_byte), &gdec) != FC_OK && gdec == NULL,
              "1-byte input rejected");
        check(fc_jpeg_decode(garbage, 0u, &gdec) != FC_OK && gdec == NULL, "empty input rejected");
        check(fc_jpeg_decode(NULL, 0u, &gdec) == FC_ERR_INVALID_ARG && gdec == NULL,
              "NULL data rejected");
        check(fc_jpeg_decode(garbage, sizeof(garbage), NULL) == FC_ERR_INVALID_ARG,
              "NULL out rejected");
    }

    /* Invalid quality rejected. */
    {
        fc_buffer_t buf;
        fc_buffer_init(&buf);
        st = make_image(8u, 8u, FC_PIXFMT_RGB24, &img);
        if (st == FC_OK) {
            fill_solid(img, 10, 20, 30);
            check(fc_jpeg_encode(img, &buf, 0) == FC_ERR_INVALID_ARG, "quality 0 rejected");
            check(fc_jpeg_encode(img, &buf, 101) == FC_ERR_INVALID_ARG, "quality 101 rejected");
            check(fc_jpeg_encode(img, &buf, -5) == FC_ERR_INVALID_ARG, "quality -5 rejected");
            check(fc_jpeg_encode(NULL, &buf, 90) == FC_ERR_INVALID_ARG,
                  "NULL image encode rejected");
        } else {
            check(0, "quality setup image");
        }
        fc_buffer_free(&buf);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }

    /* SOF2 (progressive) patch -> FC_ERR_UNSUPPORTED. */
    {
        fc_buffer_t buf;
        fc_image_t *pdec = NULL;
        size_t i;
        size_t found = (size_t)-1;
        fc_buffer_init(&buf);
        st = make_image(16u, 16u, FC_PIXFMT_RGB24, &img);
        if (st == FC_OK) {
            fill_gradient(img);
            st = fc_jpeg_encode(img, &buf, 90);
        }
        check(st == FC_OK && buf.len > 4u, "SOF2 patch setup encodes");
        if (st == FC_OK) {
            for (i = 0; i + 1u < buf.len; ++i) {
                if (buf.data[i] == 0xFF && buf.data[i + 1u] == 0xC0) {
                    found = i;
                    break;
                }
            }
            check(found != (size_t)-1, "found SOF0 marker to patch");
            if (found != (size_t)-1) {
                buf.data[found + 1u] = 0xC2;
                st = fc_jpeg_decode(buf.data, buf.len, &pdec);
                snprintf(name, sizeof(name), "SOF2 patch -> UNSUPPORTED (st=%d)", (int)st);
                check(st == FC_ERR_UNSUPPORTED && pdec == NULL, name);
                if (pdec != NULL) {
                    fc_image_destroy(pdec);
                }
            }
        }
        fc_buffer_free(&buf);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }

    /* Quality extremes still round-trip a solid color. */
    {
        static const int qualities[2] = {1, 100};
        int i;
        for (i = 0; i < 2; ++i) {
            dec = NULL;
            max_err = 0;
            mean_err = 0.0;
            st = make_image(16u, 16u, FC_PIXFMT_RGB24, &img);
            if (st == FC_OK) {
                fill_solid(img, 128, 128, 128);
                st = roundtrip(img, qualities[i], &dec, &max_err, &mean_err);
            }
            snprintf(name, sizeof(name), "quality %d solid gray ok (max=%d st=%d)", qualities[i],
                     max_err, (int)st);
            check(st == FC_OK && max_err <= 16, name);
            if (dec != NULL) {
                fc_image_destroy(dec);
                dec = NULL;
            }
            if (img != NULL) {
                fc_image_destroy(img);
                img = NULL;
            }
        }
    }

    /* #5: SOF patched to 16384x16384 (268Mpx, over the 64Mpx cap)
       is rejected as OVERFLOW before any plane allocation. */
    {
        fc_buffer_t buf;
        fc_image_t *mdec = NULL;
        fc_mem_stats_t mstats;
        size_t i;
        size_t found = (size_t)-1;
        fc_buffer_init(&buf);
        st = make_image(16u, 16u, FC_PIXFMT_RGB24, &img);
        if (st == FC_OK) {
            fill_gradient(img);
            st = fc_jpeg_encode(img, &buf, 90);
        }
        check(st == FC_OK && buf.len > 8u, "max-dims patch setup encodes");
        if (st == FC_OK) {
            for (i = 0; i + 1u < buf.len; ++i) {
                if (buf.data[i] == 0xFF && buf.data[i + 1u] == 0xC0) {
                    found = i;
                    break;
                }
            }
            check(found != (size_t)-1, "found SOF0 marker for dims patch");
            if (found != (size_t)-1) {
                /* SOF payload after marker+len: precision, height BE,
                   width BE. Patch both dims to 16384. */
                buf.data[found + 5u] = 0x40;
                buf.data[found + 6u] = 0x00;
                buf.data[found + 7u] = 0x40;
                buf.data[found + 8u] = 0x00;
                fc_mem_reset_stats();
                st = fc_jpeg_decode(buf.data, buf.len, &mdec);
                fc_mem_get_stats(&mstats);
                snprintf(name, sizeof(name),
                         "16384x16384 patched header -> OVERFLOW, peak<500MiB (st=%d peak=%zu)",
                         (int)st, mstats.peak_live_bytes);
                check(st == FC_ERR_OVERFLOW && mdec == NULL &&
                          mstats.peak_live_bytes < (size_t)500u * 1024u * 1024u,
                      name);
                if (mdec != NULL) {
                    fc_image_destroy(mdec);
                    mdec = NULL;
                }
                /* #5 discriminating case: 16384x4096 is exactly the
                   64Mpx cap, so it passes dimension validation and the
                   768MiB ceiling (planes ~192MiB + output ~192MiB +
                   one MCU row of coefficients ~1.5MiB). The decoder
                   allocates the planes, then the tiny scan proves
                   truncated/invalid during the first MCU row. The old
                   full-frame coefficient buffer would have peaked at
                   ~960MiB (planes 192MiB + coeffs 768MiB); asserting
                   peak < 500MiB -- and > 100MiB, proving the planes
                   really were allocated -- proves it is gone. */
                buf.data[found + 5u] = 0x10;
                buf.data[found + 6u] = 0x00;
                buf.data[found + 7u] = 0x40;
                buf.data[found + 8u] = 0x00;
                fc_mem_reset_stats();
                st = fc_jpeg_decode(buf.data, buf.len, &mdec);
                fc_mem_get_stats(&mstats);
                snprintf(name, sizeof(name),
                         "16384x4096 patched header rejected, 100MiB<peak<500MiB (st=%d peak=%zu)",
                         (int)st, mstats.peak_live_bytes);
                check(st != FC_OK && mdec == NULL &&
                          mstats.peak_live_bytes > (size_t)100u * 1024u * 1024u &&
                          mstats.peak_live_bytes < (size_t)500u * 1024u * 1024u,
                      name);
                if (mdec != NULL) {
                    fc_image_destroy(mdec);
                }
            }
        }
        fc_buffer_free(&buf);
        if (img != NULL) {
            fc_image_destroy(img);
            img = NULL;
        }
    }

    /* #16: encoder rejects an image whose data_size does not cover
       every row it would read, before touching the pixels. */
    {
        fc_buffer_t buf;
        static uint8_t px[16u * 16u * 3u];
        static uint8_t gray_px[16u * 32u];
        fc_image_t fake;
        fc_buffer_init(&buf);
        memset(&fake, 0, sizeof(fake));
        memset(px, 0x7F, sizeof(px));
        fake.width = 16u;
        fake.height = 16u;
        fake.format = FC_PIXFMT_RGB24;
        fake.data = px;
        fake.stride = 48u;
        fake.data_size = 48u; /* first row only; needed is 48*15+48 */
        check(fc_jpeg_encode(&fake, &buf, 90) == FC_ERR_INVALID_ARG,
              "encoder short data_size rejected (rgb)");
        fake.data_size = 0u;
        check(fc_jpeg_encode(&fake, &buf, 90) == FC_ERR_INVALID_ARG,
              "encoder zero data_size rejected (rgb)");
        /* Grayscale reads the source directly (no convert step), so
           this is the path the row check guards most directly. */
        memset(gray_px, 0x40, sizeof(gray_px));
        fake.format = FC_PIXFMT_GRAY8;
        fake.data = gray_px;
        fake.stride = 16u;
        fake.data_size = 16u; /* needed is 16*15+16 */
        check(fc_jpeg_encode(&fake, &buf, 90) == FC_ERR_INVALID_ARG,
              "encoder short data_size rejected (gray)");
        /* Exact minimum passes: stride 32 with packed row 16 needs
           32*15+16 bytes; the last row's padding is never read. */
        fake.stride = 32u;
        fake.data_size = 32u * 15u + 16u;
        st = fc_jpeg_encode(&fake, &buf, 90);
        snprintf(name, sizeof(name),
                 "encoder exact-minimum data_size accepted (st=%d len=%zu)", (int)st, buf.len);
        check(st == FC_OK && buf.len > 0u, name);
        fc_buffer_free(&buf);
    }

    /* Wider image: 128px wide is 16 MCUs per row, which takes the
       parallel per-row IDCT path (all cases above are serial). */
    dec = NULL;
    max_err = 0;
    mean_err = 0.0;
    st = make_image(128u, 32u, FC_PIXFMT_RGB24, &img);
    if (st == FC_OK) {
        fill_gradient(img);
        st = roundtrip(img, 90, &dec, &max_err, &mean_err);
    }
    snprintf(name, sizeof(name), "gradient 128x32 q90 parallel-row max<=8 (max=%d mean=%.3f st=%d)",
             max_err, mean_err, (int)st);
    check(st == FC_OK && max_err <= 8, name);
    if (dec != NULL) {
        fc_image_destroy(dec);
        dec = NULL;
    }
    if (img != NULL) {
        fc_image_destroy(img);
        img = NULL;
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
