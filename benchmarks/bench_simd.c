#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

/* Scalar-vs-AUTO SIMD benchmark over the public FrameCore API only.
 *
 * Usage: bench_simd [--json] [iterations] [repeats]  (defaults: 5 x 1)
 *   --json may appear anywhere on the command line.
 *
 * Deterministic inputs (no rand()/time-based data anywhere):
 *   - RGB image: 512x512 RGB24 gradient, pixel (x, y) =
 *     (x*255/511, y*255/511, (x+y)*255/1022), integer division.
 *   - RGBA image: same gradient in RGB with alpha = the red channel.
 *   - crc_buf: 1 MiB, crc_buf[i] = (i*31 + (i>>8)) & 0xFF.
 *   - zlib_buf: the first 256 KiB of crc_buf.
 *   - png_enc / jpeg_enc: PNG and JPEG-q90 encodings of the RGB image,
 *     produced once at setup and reused for every decode.
 *   Checksums are FNV-1a64 over output bytes (h = 14695981039346656037,
 *   per byte { h ^= b; h *= 1099511628211; }, wrapping u64), including any
 *   stride padding, which is zero because fc_image_create() callocs its
 *   pixel buffer.
 *
 * Timing discipline: 1 untimed warmup iteration per op per phase per run,
 * then `iterations` timed iterations. With repeats > 1 each op runs
 * `repeats` times per phase and reports the median us/op (even repeat
 * counts average the two middle values); <checksum> and fnv= are taken
 * from the first run, so they stay comparable across repeat counts.
 *
 * Human output (default): '#'-prefixed env/header lines, then data lines
 * (no leading '#'):
 *   <op> <backend> <iters> <us_per_op> <checksum> [fnv=<per-output FNV-1a64>]
 * where <backend> is "scalar" or "auto" (the forced mode; the effective
 * backend name is printed in the '#' header for each phase), <checksum> is
 * the sum over iterations of the per-iteration output FNV-1a64 (so runs with
 * the same iteration count are directly comparable), and fnv= (present for
 * the three ops also implemented in benchmarks/go and benchmarks/rust) is
 * the FNV-1a64 of a single output.
 * For crc32_1mib the per-iteration value is the fc_crc32 result.
 *
 * JSON output (--json): JSON Lines. First line is a meta object
 * {"type":"meta", ...}; then one result object per op per phase:
 * {"op","backend","iterations","us_per_op","checksum","fnv","note"},
 * where "fnv" is always present (human mode prints it only for the three
 * cross-language ops, for wave-2 format compatibility). See
 * docs/BENCHMARKING.md for the full schema.
 */
#include "framecore/fc_buffer.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_deflate.h"
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_png.h"
#include "framecore/fc_transform.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BENCH_W 512u
#define BENCH_H 512u
#define BENCH_DEFAULT_ITERS 5L
#define BENCH_DEFAULT_REPEATS 1L

/* Git hash supplied at compile time (-DFC_GIT_HASH="..." or a bare token);
 * stringified so either form works. No CMake wiring yet -- see
 * docs/BENCHMARKING.md for the snippet for the CMake owner. */
#ifdef FC_GIT_HASH
#define FC_BENCH_STR2(x) #x
#define FC_BENCH_STR(x) FC_BENCH_STR2(x)
#define BENCH_GIT_HASH FC_BENCH_STR(FC_GIT_HASH)
#else
#define BENCH_GIT_HASH "unknown (no -DFC_GIT_HASH)"
#endif

typedef struct {
    const fc_image_t *rgb;
    const fc_image_t *rgba;
    const fc_buffer_t *png_enc;
    const fc_buffer_t *jpeg_enc;
    const uint8_t *crc_buf;  /* 1 MiB */
    const uint8_t *zlib_buf; /* 256 KiB */
} bench_ctx_t;

/* One iteration; *per_out = FNV-1a64 (or crc32 value) of this output. */
typedef fc_status_t (*bench_op_fn)(const bench_ctx_t *ctx, uint64_t *per_out);

static uint64_t fnv1a(const uint8_t *data, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv_image(const fc_image_t *img)
{
    return fnv1a(img->data, img->data_size);
}

static int64_t now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* --- ops producing a fresh image --- */
static fc_status_t finish_img(fc_status_t st, fc_image_t *img, uint64_t *per_out)
{
    if (st == FC_OK && img != NULL) {
        *per_out = fnv_image(img);
    }
    fc_image_destroy(img);
    return st;
}

static fc_status_t op_convert_rgba(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_convert(c->rgb, FC_PIXFMT_RGBA32, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_convert_gray(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_convert(c->rgb, FC_PIXFMT_GRAY8, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_grayscale(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_to_grayscale(c->rgb, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_box_r2(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_box_blur(c->rgb, 2u, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_box_r8(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_box_blur(c->rgb, 8u, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_gaussian(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_gaussian_blur(c->rgb, 2.0, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_sharpen(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_sharpen(c->rgb, 1.0f, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_edge(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_edge_detect(c->rgb, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_resize_bilinear(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_resize(c->rgb, 128u, 128u, FC_RESIZE_BILINEAR, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_resize_lanczos(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_resize(c->rgb, 128u, 128u, FC_RESIZE_LANCZOS, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_resize_nearest_up(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_resize(c->rgb, 1024u, 1024u, FC_RESIZE_NEAREST, &img);
    return finish_img(st, img, o);
}

/* --- in-place ops on a fresh clone (clone cost included; see RESULTS.md) --- */
static fc_status_t op_brightness(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_clone(c->rgb, &img);
    if (st == FC_OK) {
        st = fc_image_adjust_brightness_contrast(img, 20, 1.2f);
    }
    return finish_img(st, img, o);
}
static fc_status_t op_saturation(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_clone(c->rgb, &img);
    if (st == FC_OK) {
        st = fc_image_adjust_saturation(img, 1.5f);
    }
    return finish_img(st, img, o);
}
static fc_status_t op_alpha_composite(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_clone(c->rgba, &img);
    if (st == FC_OK) {
        st = fc_image_alpha_composite(img, c->rgba, 0, 0, 0.5f);
    }
    return finish_img(st, img, o);
}

/* --- codecs / raw --- */
static fc_status_t op_jpeg_encode(const bench_ctx_t *c, uint64_t *o)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = fc_jpeg_encode(c->rgb, &buf, 90);
    if (st == FC_OK) {
        *o = fnv1a(buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return st;
}
static fc_status_t op_jpeg_decode(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_jpeg_decode(c->jpeg_enc->data, c->jpeg_enc->len, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_png_encode(const bench_ctx_t *c, uint64_t *o)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = fc_png_encode(c->rgb, &buf);
    if (st == FC_OK) {
        *o = fnv1a(buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return st;
}
static fc_status_t op_png_decode(const bench_ctx_t *c, uint64_t *o)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_png_decode(c->png_enc->data, c->png_enc->len, &img);
    return finish_img(st, img, o);
}
static fc_status_t op_crc32(const bench_ctx_t *c, uint64_t *o)
{
    *o = (uint64_t)fc_crc32(c->crc_buf, 1024u * 1024u);
    return FC_OK;
}
static fc_status_t op_zlib(const bench_ctx_t *c, uint64_t *o)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = fc_zlib_compress(c->zlib_buf, 256u * 1024u, &buf);
    if (st == FC_OK) {
        *o = fnv1a(buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return st;
}

typedef struct {
    const char *name;
    bench_op_fn fn;
    int show_fnv; /* also implemented in Go/Rust */
} bench_op_t;

static const bench_op_t OPS[] = {
    {"convert_rgb_to_rgba", op_convert_rgba, 0},
    {"convert_to_gray", op_convert_gray, 0},
    {"grayscale", op_grayscale, 1},
    {"box_blur_r2", op_box_r2, 1},
    {"box_blur_r8", op_box_r8, 0},
    {"gaussian_sigma2", op_gaussian, 0},
    {"sharpen", op_sharpen, 0},
    {"edge_detect", op_edge, 0},
    {"resize_bilinear_512to128", op_resize_bilinear, 1},
    {"resize_lanczos_512to128", op_resize_lanczos, 0},
    {"resize_nearest_512to1024", op_resize_nearest_up, 0},
    {"brightness_contrast", op_brightness, 0},
    {"saturation", op_saturation, 0},
    {"alpha_composite", op_alpha_composite, 0},
    {"jpeg_encode_q90", op_jpeg_encode, 0},
    {"jpeg_decode", op_jpeg_decode, 0},
    {"png_encode", op_png_encode, 0},
    {"png_decode", op_png_decode, 0},
    {"crc32_1mib", op_crc32, 0},
    {"zlib_compress_256kib", op_zlib, 0},
};

/* First "model name" value from /proc/cpuinfo; "unknown" when absent. */
static void read_cpu_model(char *buf, size_t len)
{
    if (len == 0) {
        return;
    }
    buf[0] = '\0';
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f != NULL) {
        char line[512];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strncmp(line, "model name", 10) == 0) {
                const char *colon = strchr(line, ':');
                if (colon != NULL) {
                    const char *value = colon + 1;
                    while (*value == ' ' || *value == '\t') {
                        value++;
                    }
                    snprintf(buf, len, "%s", value);
                    size_t n = strlen(buf);
                    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                                     buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
                        buf[--n] = '\0';
                    }
                    break;
                }
            }
        }
        fclose(f);
    }
    if (buf[0] == '\0') {
        snprintf(buf, len, "unknown");
    }
}

/* Write s as a JSON string body (no surrounding quotes) to stdout. */
static void json_write_escaped(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        switch (*p) {
            case '"': fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            default:
                if (*p < 0x20) {
                    printf("\\u%04x", (unsigned)*p);
                } else {
                    fputc((int)*p, stdout);
                }
                break;
        }
    }
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Median of n samples (sorts values in place); mean of the two middle
 * values for even n. n >= 1. */
static double median_of(double *values, long n)
{
    qsort(values, (size_t)n, sizeof(double), cmp_double);
    if (n % 2 != 0) {
        return values[n / 2];
    }
    return (values[n / 2 - 1] + values[n / 2]) / 2.0;
}

/* One run of an op: 1 untimed warmup (checksum discarded), then `iters`
 * timed iterations. Returns 1 when a sample was recorded (a mid-run
 * failure still records a partial sample, as before), 0 when the warmup
 * failed and the op should be skipped. */
static int run_once(const bench_op_t *op, const bench_ctx_t *ctx, long iters, double *us_out,
                    uint64_t *acc_out, uint64_t *per_out)
{
    uint64_t per = 0;
    fc_status_t st = op->fn(ctx, &per); /* warmup */
    if (st != FC_OK) {
        fprintf(stderr, "bench_simd: %s warmup failed: %s\n", op->name, fc_status_str(st));
        return 0;
    }
    int64_t t0 = now_ns();
    long done = 0;
    uint64_t acc = 0;
    for (long i = 0; i < iters; i++) {
        st = op->fn(ctx, &per);
        if (st != FC_OK) {
            fprintf(stderr, "bench_simd: %s iter %ld failed: %s\n", op->name, i,
                    fc_status_str(st));
            break;
        }
        acc += per;
        done++;
    }
    int64_t elapsed = now_ns() - t0;
    *us_out = done > 0 ? (double)elapsed / 1000.0 / (double)done : 0.0;
    *acc_out = acc;
    *per_out = per;
    return 1;
}

static void run_phase(const char *label, fc_simd_backend_t forced, const bench_ctx_t *ctx,
                      long iters, long repeats, int json)
{
    if (fc_simd_force_backend(forced) != FC_OK) {
        fprintf(stderr, "bench_simd: fc_simd_force_backend(%s) failed\n", label);
        return;
    }
    char effective[32];
    snprintf(effective, sizeof(effective), "%s",
             fc_simd_backend_name(fc_simd_current_backend()));
    if (!json) {
        printf("# backend=%s effective=%s best=%s\n", label, effective,
               fc_simd_backend_name(fc_simd_best_backend()));
        fflush(stdout);
    }

    double *samples = (double *)malloc((size_t)repeats * sizeof(double));
    if (samples == NULL) {
        fprintf(stderr, "bench_simd: out of memory allocating %ld repeat samples\n", repeats);
        return;
    }

    char note[160];
    if (repeats > 1) {
        snprintf(note, sizeof(note), "effective=%s; median of %ld repeats", effective, repeats);
    } else {
        snprintf(note, sizeof(note), "effective=%s", effective);
    }

    for (size_t k = 0; k < sizeof(OPS) / sizeof(OPS[0]); k++) {
        const bench_op_t *op = &OPS[k];
        uint64_t acc = 0;
        uint64_t per = 0;
        long count = 0;
        for (long r = 0; r < repeats; r++) {
            double us = 0.0;
            uint64_t run_acc = 0;
            uint64_t run_per = 0;
            if (!run_once(op, ctx, iters, &us, &run_acc, &run_per)) {
                continue;
            }
            if (count == 0) {
                acc = run_acc;
                per = run_per;
            }
            samples[count++] = us;
        }
        if (count == 0) {
            continue;
        }
        double us = median_of(samples, count);
        if (json) {
            fputs("{\"op\":\"", stdout);
            json_write_escaped(op->name);
            fputs("\",\"backend\":\"", stdout);
            json_write_escaped(label);
            printf("\",\"iterations\":%ld,\"us_per_op\":%.3f,\"checksum\":%" PRIu64
                   ",\"fnv\":%" PRIu64 ",\"note\":\"",
                   iters, us, acc, per);
            json_write_escaped(note);
            fputs("\"}\n", stdout);
        } else if (op->show_fnv) {
            printf("%s %s %ld %.3f %" PRIu64 " fnv=%" PRIu64 "\n", op->name, label, iters, us, acc,
                   per);
        } else {
            printf("%s %s %ld %.3f %" PRIu64 "\n", op->name, label, iters, us, acc);
        }
        fflush(stdout);
    }
    free(samples);
}

static int parse_args(int argc, char **argv, long *iters, long *repeats, int *json)
{
    const char *prog = argc > 0 ? argv[0] : "bench_simd";
    *iters = BENCH_DEFAULT_ITERS;
    *repeats = BENCH_DEFAULT_REPEATS;
    *json = 0;
    long *targets[2] = {iters, repeats};
    int positional = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            *json = 1;
            continue;
        }
        if (positional >= 2) {
            fprintf(stderr, "usage: %s [--json] [iterations] [repeats]\n", prog);
            return 0;
        }
        char *end = NULL;
        long value = strtol(argv[i], &end, 10);
        if (end == argv[i] || *end != '\0' || value <= 0) {
            fprintf(stderr, "usage: %s [--json] [iterations] [repeats]\n", prog);
            return 0;
        }
        *targets[positional++] = value;
    }
    return 1;
}

static fc_status_t make_image(fc_pixel_format_t fmt, int with_alpha, fc_image_t **out)
{
    fc_status_t st = fc_image_create(BENCH_W, BENCH_H, fmt, out);
    if (st != FC_OK) {
        return st;
    }
    fc_image_t *img = *out;
    int ch = fc_image_num_channels(fmt);
    for (uint32_t y = 0; y < BENCH_H; y++) {
        for (uint32_t x = 0; x < BENCH_W; x++) {
            size_t off = (size_t)y * img->stride + (size_t)x * (size_t)ch;
            img->data[off] = (uint8_t)((x * 255u) / (BENCH_W - 1u));
            img->data[off + 1u] = (uint8_t)((y * 255u) / (BENCH_H - 1u));
            img->data[off + 2u] = (uint8_t)(((x + y) * 255u) / ((BENCH_W - 1u) + (BENCH_H - 1u)));
            if (with_alpha) {
                img->data[off + 3u] = (uint8_t)((x * 255u) / (BENCH_W - 1u));
            }
        }
    }
    return FC_OK;
}

int main(int argc, char **argv)
{
    long iters = BENCH_DEFAULT_ITERS;
    long repeats = BENCH_DEFAULT_REPEATS;
    int json = 0;
    if (!parse_args(argc, argv, &iters, &repeats, &json)) {
        return 2;
    }

    const fc_cpu_features_t *f = fc_cpu_features();
    char cpu_model[256];
    read_cpu_model(cpu_model, sizeof(cpu_model));
    char best_buf[32];
    snprintf(best_buf, sizeof(best_buf), "%s", fc_simd_backend_name(fc_simd_best_backend()));
    if (json) {
        fputs("{\"type\":\"meta\",\"program\":\"fc_bench_simd\",\"compiler\":\"", stdout);
        json_write_escaped(__VERSION__);
        fputs("\",\"cpu\":\"", stdout);
        json_write_escaped(cpu_model);
        fputs("\",\"git\":\"", stdout);
        json_write_escaped(BENCH_GIT_HASH);
        printf("\",\"best_backend\":\"%s\",\"iterations\":%ld,\"repeats\":%ld,\"warmup\":1}\n",
               best_buf, iters, repeats);
    } else {
        printf("# bench_simd compiler=%s\n", __VERSION__);
        printf("# cpu_model=%s\n", cpu_model);
        printf("# git=%s\n", BENCH_GIT_HASH);
        printf("# iterations=%ld repeats=%ld warmup=1\n", iters, repeats);
        printf("# cpu_features sse2=%d ssse3=%d sse41=%d avx=%d avx2=%d avx512f=%d avx512bw=%d "
               "neon=%d\n",
               f->sse2, f->ssse3, f->sse41, f->avx, f->avx2, f->avx512f, f->avx512bw, f->neon);
        printf("# best_backend=%s\n", best_buf);
        fflush(stdout);
    }

    bench_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    fc_buffer_t png_enc, jpeg_enc;
    fc_buffer_init(&png_enc);
    fc_buffer_init(&jpeg_enc);
    uint8_t *crc_buf = (uint8_t *)malloc(1024u * 1024u);
    uint8_t *zlib_buf = (uint8_t *)malloc(256u * 1024u);
    fc_image_t *rgb = NULL, *rgba = NULL;
    fc_status_t st = FC_ERR_OOM;
    if (crc_buf != NULL && zlib_buf != NULL) {
        for (size_t i = 0; i < 1024u * 1024u; i++) {
            crc_buf[i] = (uint8_t)((i * 31u + (i >> 8)) & 0xFFu);
        }
        memcpy(zlib_buf, crc_buf, 256u * 1024u);
        st = make_image(FC_PIXFMT_RGB24, 0, &rgb);
        if (st == FC_OK) {
            st = make_image(FC_PIXFMT_RGBA32, 1, &rgba);
        }
        if (st == FC_OK) {
            st = fc_png_encode(rgb, &png_enc);
        }
        if (st == FC_OK) {
            st = fc_jpeg_encode(rgb, &jpeg_enc, 90);
        }
    }
    if (st != FC_OK) {
        fprintf(stderr, "bench_simd: setup failed: %s\n", fc_status_str(st));
        free(crc_buf);
        free(zlib_buf);
        fc_buffer_free(&png_enc);
        fc_buffer_free(&jpeg_enc);
        fc_image_destroy(rgb);
        fc_image_destroy(rgba);
        return 1;
    }
    ctx.rgb = rgb;
    ctx.rgba = rgba;
    ctx.png_enc = &png_enc;
    ctx.jpeg_enc = &jpeg_enc;
    ctx.crc_buf = crc_buf;
    ctx.zlib_buf = zlib_buf;

    run_phase("scalar", FC_SIMD_SCALAR, &ctx, iters, repeats, json);
    run_phase("auto", FC_SIMD_AUTO, &ctx, iters, repeats, json);

    free(crc_buf);
    free(zlib_buf);
    fc_buffer_free(&png_enc);
    fc_buffer_free(&jpeg_enc);
    fc_image_destroy(rgb);
    fc_image_destroy(rgba);
    (void)fc_simd_force_backend(FC_SIMD_AUTO);
    return 0;
}
