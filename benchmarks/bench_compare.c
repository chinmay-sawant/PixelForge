#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

/* Decode (and FrameCore-encode) comparison harness: FrameCore vs stb_image.
 *
 * Usage: bench_compare <png_file> <jpeg_file> [repeats] [iters]
 *   defaults: repeats=5, iters=3 (1 untimed warmup per repeat before the
 *   timed iterations). Reported us/op is the median over the repeats;
 *   each repeat's us/op is its timed block divided by iters.
 *   MB/s = decoded output bytes (w*h*3, RGB) / time / 1e6. For the encode
 *   rows MB/s uses the raw RGB input bytes (512*512*3).
 *
 * stb_image rows are compiled only with -DFC_BENCH_HAVE_STB and a stb_image.h
 * on the include path (STB_IMAGE_IMPLEMENTATION provides the bodies):
 *   gcc -O2 -std=c17 -Wall -Wextra -DFC_BENCH_HAVE_STB -Iinclude \
 *       -I/tmp/stb/root/usr/include benchmarks/bench_compare.c \
 *       <build>/libframecore.a -lm -pthread -o bench_compare
 * Without that define the harness still runs and prints no stb rows.
 *
 * Encode rows time FrameCore on a deterministic 512x512 RGB24 gradient
 * (pixel = (x*255/511, y*255/511, (x+y)*255/1022)), the same image fed to
 * ffmpeg as rawvideo by the driver script. Decode rows use the files given
 * on the command line, decoded to RGB by both libraries
 * (stb: stbi_load_from_memory(..., req_comp=3)).
 *
 * Output lines (data lines, no leading '#'):
 *   <op> <impl> <repeats> <iters> <us_per_op> <MBps> <fnv> <out_bytes>
 * where <op> is png_decode|jpeg_decode|png_encode|jpeg_encode_q90, <impl>
 * is framecore|stb, <fnv> is FNV-1a64 of one output (decoded RGB or the
 * encoded bytes), and <out_bytes> is the decoded size for decode rows and
 * the encoded size for encode rows.
 */
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_png.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef FC_BENCH_HAVE_STB
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#endif

static uint64_t fnv1a(const uint8_t *data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static int64_t now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

static double median_of(double *v, long n)
{
    qsort(v, (size_t)n, sizeof(double), cmp_double);
    if (n % 2 != 0) {
        return v[n / 2];
    }
    return (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

static uint8_t *read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len_out = (size_t)sz;
    return buf;
}

/* One implementation of one decode: returns 0 on success. */
typedef int (*decode_fn)(const uint8_t *data, size_t len, uint8_t **out_rgb,
                         int *w, int *h, size_t *out_len);

static int decode_fc_png(const uint8_t *d, size_t len, uint8_t **out, int *w, int *h,
                         size_t *out_len)
{
    fc_image_t *img = NULL;
    if (fc_png_decode(d, len, &img) != FC_OK) {
        return -1;
    }
    /* PNGs generated for this bench are RGB already; convert defensively. */
    if (img->format != FC_PIXFMT_RGB24) {
        fc_image_t *rgb = NULL;
        fc_status_t st = fc_image_convert(img, FC_PIXFMT_RGB24, &rgb);
        fc_image_destroy(img);
        if (st != FC_OK) {
            return -1;
        }
        img = rgb;
    }
    *w = (int)img->width;
    *h = (int)img->height;
    *out_len = img->data_size;
    *out = (uint8_t *)malloc(img->data_size);
    if (*out == NULL) {
        fc_image_destroy(img);
        return -1;
    }
    memcpy(*out, img->data, img->data_size);
    fc_image_destroy(img);
    return 0;
}

static int decode_fc_jpeg(const uint8_t *d, size_t len, uint8_t **out, int *w, int *h,
                          size_t *out_len)
{
    fc_image_t *img = NULL;
    if (fc_jpeg_decode(d, len, &img) != FC_OK) {
        return -1;
    }
    if (img->format != FC_PIXFMT_RGB24) {
        fc_image_t *rgb = NULL;
        fc_status_t st = fc_image_convert(img, FC_PIXFMT_RGB24, &rgb);
        fc_image_destroy(img);
        if (st != FC_OK) {
            return -1;
        }
        img = rgb;
    }
    *w = (int)img->width;
    *h = (int)img->height;
    *out_len = img->data_size;
    *out = (uint8_t *)malloc(img->data_size);
    if (*out == NULL) {
        fc_image_destroy(img);
        return -1;
    }
    memcpy(*out, img->data, img->data_size);
    fc_image_destroy(img);
    return 0;
}

#ifdef FC_BENCH_HAVE_STB
static int decode_stb(const uint8_t *d, size_t len, uint8_t **out, int *w, int *h,
                      size_t *out_len)
{
    int x = 0, y = 0, comp = 0;
    unsigned char *p = stbi_load_from_memory(d, (int)len, &x, &y, &comp, 3);
    if (p == NULL) {
        return -1;
    }
    *w = x;
    *h = y;
    *out_len = (size_t)x * (size_t)y * 3u;
    *out = p; /* released by the caller via stbi_image_free (stb_free) */
    return 0;
}
#endif

/* Generic decode bench: fn fills *out_rgb (fresh allocation each call).
 * free_fn releases it properly. */
typedef void (*free_fn)(void *);

static void bench_decode(const char *op, const char *impl, decode_fn fn, free_fn ff,
                         const uint8_t *data, size_t len, long repeats, long iters)
{
    double *samples = (double *)malloc((size_t)repeats * sizeof(double));
    if (samples == NULL) {
        fprintf(stderr, "bench_compare: oom\n");
        return;
    }
    uint64_t per = 0;
    size_t out_len = 0;
    int w = 0, h = 0;
    long count = 0;
    for (long r = 0; r < repeats; r++) {
        uint8_t *out = NULL;
        if (fn(data, len, &out, &w, &h, &out_len) != 0) {
            fprintf(stderr, "bench_compare: %s %s warmup failed\n", op, impl);
            free(samples);
            return;
        }
        if (r == 0) {
            per = fnv1a(out, out_len);
        }
        ff(out);
        int64_t t0 = now_ns();
        for (long i = 0; i < iters; i++) {
            uint8_t *o = NULL;
            int tw = 0, th = 0;
            size_t tl = 0;
            if (fn(data, len, &o, &tw, &th, &tl) != 0) {
                fprintf(stderr, "bench_compare: %s %s iter failed\n", op, impl);
                break;
            }
            /* Consume output so the decode cannot be elided. */
            volatile uint64_t sink = fnv1a(o, tl);
            (void)sink;
            ff(o);
        }
        int64_t el = now_ns() - t0;
        samples[count++] = (double)el / 1000.0 / (double)iters;
    }
    double us = median_of(samples, count);
    double mbps = out_len > 0 ? (double)out_len / (us * 1e-6) / 1e6 : 0.0;
    printf("%s %s %ld %ld %.3f %.3f %" PRIu64 " %zu\n", op, impl, repeats, iters, us, mbps, per,
           out_len);
    fflush(stdout);
    printf("# samples %s %s", op, impl);
    for (long i = 0; i < count; i++) {
        printf(" %.3f", samples[i]);
    }
    printf("\n");
    fflush(stdout);
    free(samples);
}

#ifdef FC_BENCH_HAVE_STB
static void stb_free(void *p)
{
    stbi_image_free(p);
}
#endif

/* Block-timed encode bench. */
static void bench_encode_fc_block(const fc_image_t *img, long repeats, long iters)
{
    struct {
        const char *op;
        int is_png;
    } rows[2] = {{"png_encode", 1}, {"jpeg_encode_q90", 0}};
    const size_t raw_bytes = (size_t)img->width * (size_t)img->height * 3u;
    for (int k = 0; k < 2; k++) {
        double *samples = (double *)malloc((size_t)repeats * sizeof(double));
        if (samples == NULL) {
            return;
        }
        uint64_t per = 0;
        size_t enc_len = 0;
        long count = 0;
        int failed = 0;
        for (long r = 0; r < repeats && !failed; r++) {
            /* warmup */
            {
                fc_buffer_t buf;
                fc_buffer_init(&buf);
                fc_status_t st = rows[k].is_png ? fc_png_encode(img, &buf)
                                                : fc_jpeg_encode(img, &buf, 90);
                if (st != FC_OK) {
                    failed = 1;
                } else if (r == 0) {
                    per = fnv1a(buf.data, buf.len);
                    enc_len = buf.len;
                }
                fc_buffer_free(&buf);
                if (failed) {
                    fprintf(stderr, "bench_compare: %s warmup failed: %s\n", rows[k].op,
                            fc_status_str(st));
                    break;
                }
            }
            int64_t t0 = now_ns();
            for (long i = 0; i < iters; i++) {
                fc_buffer_t buf;
                fc_buffer_init(&buf);
                fc_status_t st = rows[k].is_png ? fc_png_encode(img, &buf)
                                                : fc_jpeg_encode(img, &buf, 90);
                if (st != FC_OK) {
                    fprintf(stderr, "bench_compare: %s iter failed: %s\n", rows[k].op,
                            fc_status_str(st));
                    failed = 1;
                    fc_buffer_free(&buf);
                    break;
                }
                volatile uint64_t sink = fnv1a(buf.data, buf.len);
                (void)sink;
                fc_buffer_free(&buf);
            }
            int64_t el = now_ns() - t0;
            if (!failed) {
                samples[count++] = (double)el / 1000.0 / (double)iters;
            }
        }
        if (count > 0) {
            double us = median_of(samples, count);
            double mbps = (double)raw_bytes / (us * 1e-6) / 1e6;
            printf("%s framecore %ld %ld %.3f %.3f %" PRIu64 " %zu\n", rows[k].op, repeats,
                   iters, us, mbps, per, enc_len);
            printf("# samples %s framecore", rows[k].op);
            for (long i = 0; i < count; i++) {
                printf(" %.3f", samples[i]);
            }
            printf("\n");
            fflush(stdout);
        }
        free(samples);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 5) {
        fprintf(stderr, "usage: %s <png_file> <jpeg_file> [repeats] [iters]\n",
                argc > 0 ? argv[0] : "bench_compare");
        return 2;
    }
    long repeats = 5;
    long iters = 3;
    if (argc >= 4) {
        repeats = strtol(argv[3], NULL, 10);
    }
    if (argc >= 5) {
        iters = strtol(argv[4], NULL, 10);
    }
    if (repeats <= 0 || iters <= 0) {
        fprintf(stderr, "bench_compare: repeats/iters must be positive\n");
        return 2;
    }

    size_t png_len = 0, jpg_len = 0;
    uint8_t *png = read_file(argv[1], &png_len);
    uint8_t *jpg = read_file(argv[2], &jpg_len);
    if (png == NULL || jpg == NULL) {
        fprintf(stderr, "bench_compare: cannot read inputs\n");
        free(png);
        free(jpg);
        return 1;
    }
    printf("# bench_compare png_bytes=%zu jpeg_bytes=%zu repeats=%ld iters=%ld\n", png_len,
           jpg_len, repeats, iters);
#ifdef FC_BENCH_HAVE_STB
#ifdef STBI_VERSION_NUM_STRING
    printf("# stb_image version=%s\n", STBI_VERSION_NUM_STRING);
#else
    printf("# stb_image STBI_VERSION=%d\n", STBI_VERSION);
#endif
#else
    printf("# stb_image=not compiled in (rebuild with -DFC_BENCH_HAVE_STB)\n");
#endif

    bench_decode("png_decode", "framecore", decode_fc_png, free, png, png_len, repeats, iters);
#ifdef FC_BENCH_HAVE_STB
    bench_decode("png_decode", "stb", decode_stb, stb_free, png, png_len, repeats, iters);
#endif
    bench_decode("jpeg_decode", "framecore", decode_fc_jpeg, free, jpg, jpg_len, repeats, iters);
#ifdef FC_BENCH_HAVE_STB
    bench_decode("jpeg_decode", "stb", decode_stb, stb_free, jpg, jpg_len, repeats, iters);
#endif

    /* Deterministic 512x512 RGB24 gradient for the encode rows. */
    fc_image_t *img = NULL;
    if (fc_image_create(512, 512, FC_PIXFMT_RGB24, &img) != FC_OK) {
        fprintf(stderr, "bench_compare: cannot create encode image\n");
        free(png);
        free(jpg);
        return 1;
    }
    for (uint32_t y = 0; y < 512u; y++) {
        for (uint32_t x = 0; x < 512u; x++) {
            size_t off = (size_t)y * img->stride + (size_t)x * 3u;
            img->data[off] = (uint8_t)((x * 255u) / 511u);
            img->data[off + 1u] = (uint8_t)((y * 255u) / 511u);
            img->data[off + 2u] = (uint8_t)(((x + y) * 255u) / 1022u);
        }
    }
    bench_encode_fc_block(img, repeats, iters);
    fc_image_destroy(img);
    free(png);
    free(jpg);
    return 0;
}
