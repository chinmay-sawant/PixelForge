#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

/* End-to-end FrameCore benchmark over the public API.
 *
 * Usage: bench [--json] [iterations] [repeats]   (defaults: 20 x 1)
 *   --json may appear anywhere on the command line.
 *
 * Deterministic inputs (no rand()/time-based data anywhere):
 *   - Source image: 512x512 RGB24 gradient, pixel (x, y) =
 *     (x*255/511, y*255/511, (x+y)*255/1022), integer division.
 *   - png_buf / jpeg_buf: the PNG and JPEG-q90 encodings of that image,
 *     produced once at setup and reused for every decode.
 *   Checksums are FNV-1a64 over output bytes (h = 14695981039346656037,
 *   per byte { h ^= b; h *= 1099511628211; }, wrapping u64), including any
 *   stride padding, which is zero because fc_image_create() callocs its
 *   pixel buffer.
 *
 * Timing discipline: 1 untimed warmup iteration per op per run, then
 * `iterations` timed iterations. With repeats > 1 the whole op set runs
 * `repeats` times and each op reports the median us/op across runs
 * (total_ms is then median_us_per_op * iterations / 1000). The final
 * human-mode "checksum" line sums every timed iteration of every repeat,
 * so it scales with repeats; the per-op JSON "checksum" is the sum over
 * one run's iterations (comparable across repeat counts), and the JSON
 * "fnv" is the single-output FNV-1a64 of the last timed iteration.
 *
 * Human output (default), env header lines first (all '#'-prefixed),
 * then one line per op: <op> <iterations> <total_ms> <us_per_op>,
 * then: checksum <sum>.
 *
 * JSON output (--json): JSON Lines. First line is a meta object
 * {"type":"meta", ...}; then one result object per op:
 * {"op","backend","iterations","us_per_op","checksum","fnv","note"}.
 * See docs/BENCHMARKING.md for the full schema.
 */
#include "framecore/fc_buffer.h"
#include "framecore/fc_cpu.h"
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
#define BENCH_DEFAULT_ITERS 20L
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
    const fc_image_t *image;
    const fc_buffer_t *encoded;
    fc_resize_filter_t filter;
} bench_ctx_t;

/* One iteration; *per_out = FNV-1a64 of this iteration's output. */
typedef fc_status_t (*bench_op_fn)(void *ctx, uint64_t *per_out);

static uint64_t fnv1a_bytes(const uint8_t *data, size_t len)
{
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint64_t)data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint64_t fnv_image(const fc_image_t *image)
{
    return fnv1a_bytes(image->data, image->data_size);
}

static int64_t now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static fc_status_t op_png_encode(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t status = fc_png_encode(c->image, &buf);
    if (status == FC_OK) {
        *per_out = fnv1a_bytes(buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return status;
}

static fc_status_t op_png_decode(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_image_t *image = NULL;
    fc_status_t status = fc_png_decode(c->encoded->data, c->encoded->len, &image);
    if (status == FC_OK && image != NULL) {
        *per_out = fnv_image(image);
    }
    fc_image_destroy(image);
    return status;
}

static fc_status_t op_jpeg_encode(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t status = fc_jpeg_encode(c->image, &buf, 90);
    if (status == FC_OK) {
        *per_out = fnv1a_bytes(buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return status;
}

static fc_status_t op_jpeg_decode(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_image_t *image = NULL;
    fc_status_t status = fc_jpeg_decode(c->encoded->data, c->encoded->len, &image);
    if (status == FC_OK && image != NULL) {
        *per_out = fnv_image(image);
    }
    fc_image_destroy(image);
    return status;
}

static fc_status_t op_resize(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_image_t *image = NULL;
    fc_status_t status = fc_image_resize(c->image, 128u, 128u, c->filter, &image);
    if (status == FC_OK && image != NULL) {
        *per_out = fnv_image(image);
    }
    fc_image_destroy(image);
    return status;
}

static fc_status_t op_gaussian_blur(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_image_t *image = NULL;
    fc_status_t status = fc_image_gaussian_blur(c->image, 2.0, &image);
    if (status == FC_OK && image != NULL) {
        *per_out = fnv_image(image);
    }
    fc_image_destroy(image);
    return status;
}

static fc_status_t op_box_blur(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_image_t *image = NULL;
    fc_status_t status = fc_image_box_blur(c->image, 4u, &image);
    if (status == FC_OK && image != NULL) {
        *per_out = fnv_image(image);
    }
    fc_image_destroy(image);
    return status;
}

static fc_status_t op_grayscale(void *ctx, uint64_t *per_out)
{
    bench_ctx_t *c = (bench_ctx_t *)ctx;
    fc_image_t *image = NULL;
    fc_status_t status = fc_image_to_grayscale(c->image, &image);
    if (status == FC_OK && image != NULL) {
        *per_out = fnv_image(image);
    }
    fc_image_destroy(image);
    return status;
}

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
static int run_once(const char *name, bench_op_fn op, void *ctx, long iters, double *us_out,
                    uint64_t *acc_out, uint64_t *per_out)
{
    uint64_t warmup_per = 0;
    fc_status_t status = op(ctx, &warmup_per);
    if (status != FC_OK) {
        fprintf(stderr, "bench: %s warmup failed: %s\n", name, fc_status_str(status));
        return 0;
    }
    int64_t start = now_ns();
    long done = 0;
    uint64_t acc = 0;
    uint64_t per = 0;
    for (long i = 0; i < iters; i++) {
        status = op(ctx, &per);
        if (status != FC_OK) {
            fprintf(stderr, "bench: %s iteration %ld failed: %s\n", name, i,
                    fc_status_str(status));
            break;
        }
        acc += per;
        done++;
    }
    int64_t elapsed_ns = now_ns() - start;
    *us_out = done > 0 ? (double)elapsed_ns / 1000.0 / (double)done : 0.0;
    *acc_out = acc;
    *per_out = per;
    return 1;
}

static fc_status_t make_gradient_image(fc_image_t **out)
{
    fc_status_t status = fc_image_create(BENCH_W, BENCH_H, FC_PIXFMT_RGB24, out);
    if (status != FC_OK) {
        return status;
    }
    fc_image_t *image = *out;
    for (uint32_t y = 0; y < BENCH_H; y++) {
        for (uint32_t x = 0; x < BENCH_W; x++) {
            size_t off = (size_t)y * image->stride + (size_t)x * 3u;
            image->data[off] = (uint8_t)(((x * 255u) / (BENCH_W - 1u)));
            image->data[off + 1u] = (uint8_t)(((y * 255u) / (BENCH_H - 1u)));
            image->data[off + 2u] =
                (uint8_t)((((x + y) * 255u) / ((BENCH_W - 1u) + (BENCH_H - 1u))));
        }
    }
    return FC_OK;
}

typedef struct {
    const char *name;
    bench_op_fn fn;
    const fc_buffer_t *encoded; /* decode source; unused by non-decode ops */
    fc_resize_filter_t filter;  /* decode/filter state; only resize reads it */
} bench_desc_t;

static int parse_args(int argc, char **argv, long *iters, long *repeats, int *json)
{
    const char *prog = argc > 0 ? argv[0] : "bench";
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

int main(int argc, char **argv)
{
    long iters = BENCH_DEFAULT_ITERS;
    long repeats = BENCH_DEFAULT_REPEATS;
    int json = 0;
    if (!parse_args(argc, argv, &iters, &repeats, &json)) {
        return 2;
    }

    char cpu_model[256];
    read_cpu_model(cpu_model, sizeof(cpu_model));
    char effective[32];
    char best[32];
    snprintf(effective, sizeof(effective), "%s",
             fc_simd_backend_name(fc_simd_current_backend()));
    snprintf(best, sizeof(best), "%s", fc_simd_backend_name(fc_simd_best_backend()));

    if (json) {
        fputs("{\"type\":\"meta\",\"program\":\"fc_bench\",\"compiler\":\"", stdout);
        json_write_escaped(__VERSION__);
        fputs("\",\"cpu\":\"", stdout);
        json_write_escaped(cpu_model);
        fputs("\",\"git\":\"", stdout);
        json_write_escaped(BENCH_GIT_HASH);
        fputs("\",\"backend_effective\":\"", stdout);
        json_write_escaped(effective);
        printf("\",\"iterations\":%ld,\"repeats\":%ld,\"warmup\":1}\n", iters, repeats);
    } else {
        printf("# bench compiler=%s\n", __VERSION__);
        printf("# cpu_model=%s\n", cpu_model);
        printf("# git=%s\n", BENCH_GIT_HASH);
        printf("# backend_effective=%s best=%s\n", effective, best);
        printf("# iterations=%ld repeats=%ld warmup=1\n", iters, repeats);
        fflush(stdout);
    }

    fc_image_t *image = NULL;
    fc_buffer_t png_buf;
    fc_buffer_t jpeg_buf;
    fc_buffer_init(&png_buf);
    fc_buffer_init(&jpeg_buf);

    fc_status_t status = make_gradient_image(&image);
    if (status == FC_OK) {
        status = fc_png_encode(image, &png_buf);
    }
    if (status == FC_OK) {
        status = fc_jpeg_encode(image, &jpeg_buf, 90);
    }
    if (status != FC_OK) {
        fprintf(stderr, "bench: setup failed: %s\n", fc_status_str(status));
        fc_buffer_free(&jpeg_buf);
        fc_buffer_free(&png_buf);
        fc_image_destroy(image);
        return 1;
    }

    bench_desc_t ops[] = {
        {"png_encode", op_png_encode, &png_buf, FC_RESIZE_BILINEAR},
        {"png_decode", op_png_decode, &png_buf, FC_RESIZE_BILINEAR},
        {"jpeg_encode", op_jpeg_encode, &jpeg_buf, FC_RESIZE_BILINEAR},
        {"jpeg_decode", op_jpeg_decode, &jpeg_buf, FC_RESIZE_BILINEAR},
        {"resize_bilinear", op_resize, &png_buf, FC_RESIZE_BILINEAR},
        {"resize_lanczos", op_resize, &png_buf, FC_RESIZE_LANCZOS},
        {"gaussian_blur", op_gaussian_blur, &png_buf, FC_RESIZE_BILINEAR},
        {"box_blur", op_box_blur, &png_buf, FC_RESIZE_BILINEAR},
        {"grayscale", op_grayscale, &png_buf, FC_RESIZE_BILINEAR},
    };
    const long nops = (long)(sizeof(ops) / sizeof(ops[0]));

    double *samples = (double *)malloc((size_t)nops * (size_t)repeats * sizeof(double));
    uint64_t *op_acc = (uint64_t *)calloc((size_t)nops, sizeof(uint64_t));
    uint64_t *op_fnv = (uint64_t *)calloc((size_t)nops, sizeof(uint64_t));
    long *op_count = (long *)calloc((size_t)nops, sizeof(long));
    if (samples == NULL || op_acc == NULL || op_fnv == NULL || op_count == NULL) {
        fprintf(stderr, "bench: out of memory allocating %ld repeat samples\n", repeats);
        free(samples);
        free(op_acc);
        free(op_fnv);
        free(op_count);
        fc_buffer_free(&jpeg_buf);
        fc_buffer_free(&png_buf);
        fc_image_destroy(image);
        return 1;
    }

    bench_ctx_t ctx;
    ctx.image = image;
    ctx.encoded = &png_buf;
    ctx.filter = FC_RESIZE_BILINEAR;

    uint64_t checksum = 0;
    for (long r = 0; r < repeats; r++) {
        for (long k = 0; k < nops; k++) {
            ctx.encoded = ops[k].encoded;
            ctx.filter = ops[k].filter;
            double us = 0.0;
            uint64_t acc = 0;
            uint64_t per = 0;
            if (!run_once(ops[k].name, ops[k].fn, &ctx, iters, &us, &acc, &per)) {
                continue;
            }
            if (op_count[k] == 0) {
                op_acc[k] = acc;
                op_fnv[k] = per;
            }
            samples[(size_t)k * (size_t)repeats + (size_t)op_count[k]] = us;
            op_count[k]++;
            checksum += acc;
        }
    }

    char note[160];
    if (repeats > 1) {
        snprintf(note, sizeof(note), "effective=%s (not forced by fc_bench); median of %ld repeats",
                 effective, repeats);
    } else {
        snprintf(note, sizeof(note), "effective=%s (not forced by fc_bench)", effective);
    }

    for (long k = 0; k < nops; k++) {
        if (op_count[k] == 0) {
            continue;
        }
        double us = median_of(&samples[(size_t)k * (size_t)repeats], op_count[k]);
        if (json) {
            fputs("{\"op\":\"", stdout);
            json_write_escaped(ops[k].name);
            fputs("\",\"backend\":\"", stdout);
            json_write_escaped(effective);
            printf("\",\"iterations\":%ld,\"us_per_op\":%.3f,\"checksum\":%" PRIu64
                   ",\"fnv\":%" PRIu64 ",\"note\":\"",
                   iters, us, op_acc[k], op_fnv[k]);
            json_write_escaped(note);
            fputs("\"}\n", stdout);
        } else {
            double total_ms = us * (double)iters / 1000.0;
            printf("%s %ld %.3f %.3f\n", ops[k].name, iters, total_ms, us);
        }
    }
    if (!json) {
        printf("checksum %" PRIu64 "\n", checksum);
    }

    free(samples);
    free(op_acc);
    free(op_fnv);
    free(op_count);
    fc_buffer_free(&jpeg_buf);
    fc_buffer_free(&png_buf);
    fc_image_destroy(image);
    return 0;
}
