#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

/* Thread-scaling benchmark over fc_parallel_for + one public op.
 *
 * Usage: bench_threads [--json] [iterations]   (default: 3)
 *   --json may appear anywhere on the command line.
 *
 * Why two workloads: public image ops (fc_image_box_blur etc.) take no
 * pool parameter; they call fc_parallel_for(NULL, ...) internally, i.e.
 * the shared default pool (hardware concurrency workers), and only when
 * height >= 32 (FC_FILTER_PARALLEL_MIN_ROWS in src/filter/fc_filter.c).
 * Worker count therefore cannot be swept through the public API. So:
 *
 *   A (primary scaling curve): synthetic 7-tap blur-lite over a
 *      1024x1024 float buffer, run through fc_parallel_for with an
 *      explicit fc_tpool_create(N) pool for N in {1,2,4,8} (pool reused
 *      across warmup + timed iterations; creation excluded), a direct
 *      serial loop baseline, and one fc_parallel_for(NULL, ...) mode
 *      (shared default pool). The range fn writes dst rows and reads
 *      src rows only (src flushed separately, never written), so each
 *      output row depends only on src and the result is bitwise
 *      identical for every worker count.
 *
 *   B (op-level sanity only): fc_image_box_blur(radius=4) on a
 *      1024x1024 RGB24 image (default-pool path, height >= 32) vs the
 *      same op on a 4096x24 image. The wide-short image has height
 *      24 < 32, so its row passes run serially; its median us/op is
 *      scaled by the pixel ratio (1024*1024)/(4096*24) = 10.6667 to a
 *      whole-image-equivalent serial estimate. Caveat: equal pixel
 *      count does not mean equal cache/scratch behaviour (row width
 *      4096 vs 1024, vertical pass is a single whole-plane kernel call
 *      either way), so B is a sanity check, not the scaling curve.
 *
 * Timing discipline (docs/BENCHMARKING.md): 1 untimed warmup per mode,
 * then `iterations` timed runs (default 3), reporting the median
 * us/op over those runs. Timed regions cover the kernel/op call only;
 * checksum (FNV-1a64 over output bytes) and, for B, output destroy are
 * outside the timed region. Inputs are closed-form (no rand()/time).
 *
 * Correctness: the synthetic fnv is computed once per mode after
 * timing and must be identical across serial/1/2/4/8/default (disjoint
 * ranges, fixed per-pixel arithmetic order). A mismatch is printed and
 * the program exits 1. B square vs wide fnvs are not comparable
 * (different images).
 *
 * Human output: '#'-prefixed env headers, then one line per mode:
 *   <op> workers=<n> iterations=<i> us_per_op=<us> checksum=<fnv> speedup=<x>
 * then a synthetic_checksum_equal= line.
 *
 * JSON output (--json): JSON Lines. First line is a meta object
 * {"type":"meta", ...}; then one result object per mode:
 * {"op","workers","iterations","us_per_op","checksum","fnv",
 *  "speedup_vs_serial","note"}, where checksum == fnv == the
 * single-output FNV-1a64 (not a sum over iterations, unlike fc_bench),
 * workers=0 means the serial path, and for the default-pool modes
 * workers is the default pool's actual worker count.
 */
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SYN_W 1024u
#define SYN_H 1024u
#define SYN_GRAIN 8u
#define BOX_RADIUS 4u
#define BOX_W 1024u
#define BOX_H 1024u
#define BOX_WIDE_W 4096u
#define BOX_WIDE_H 24u
#define BENCH_DEFAULT_ITERS 3L

#ifdef FC_GIT_HASH
#define FC_BENCH_STR2(x) #x
#define FC_BENCH_STR(x) FC_BENCH_STR2(x)
#define BENCH_GIT_HASH FC_BENCH_STR(FC_GIT_HASH)
#else
#define BENCH_GIT_HASH "unknown (no -DFC_GIT_HASH)"
#endif

typedef struct {
    const char *op;
    long workers;
    long iterations;
    double us_per_op;
    uint64_t fnv;
    double speedup_vs_serial;
    char note[256];
} result_t;

#define MAX_RESULTS 16

/* ------------------------------------------------------------------ */
/* Helpers (mirroring benchmarks/bench.c)                              */

static uint64_t fnv1a_bytes(const uint8_t *data, size_t len)
{
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint64_t)data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static int64_t now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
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

/* ------------------------------------------------------------------ */
/* Workload A: synthetic 7-tap blur-lite                               */
/* dst[y] = 0.75 * horizontal7(src[y]) + 0.25 * vertical3(src, y)     */
/* Edge-clamped (replicate). Reads src rows y-1/y/y+1 only.           */

typedef struct {
    const float *src;
    float *dst;
    size_t width;
    size_t height;
} syn_ctx_t;

static float syn_clamped(const float *row, long x, size_t width)
{
    if (x < 0) {
        x = 0;
    } else if (x >= (long)width) {
        x = (long)width - 1;
    }
    return row[x];
}

static void syn_range(void *ctxv, size_t begin, size_t end)
{
    const syn_ctx_t *ctx = (const syn_ctx_t *)ctxv;
    const size_t w = ctx->width;
    for (size_t y = begin; y < end; y++) {
        const size_t ym = (y > 0) ? y - 1 : 0;
        const size_t yp = (y + 1 < ctx->height) ? y + 1 : ctx->height - 1;
        const float *rm = ctx->src + ym * w;
        const float *r = ctx->src + y * w;
        const float *rp = ctx->src + yp * w;
        float *drow = ctx->dst + y * w;
        for (size_t x = 0; x < w; x++) {
            const long xi = (long)x;
            float h = syn_clamped(r, xi - 3, w) * 1.0f + syn_clamped(r, xi - 2, w) * 2.0f +
                      syn_clamped(r, xi - 1, w) * 3.0f + r[x] * 4.0f +
                      syn_clamped(r, xi + 1, w) * 3.0f + syn_clamped(r, xi + 2, w) * 2.0f +
                      syn_clamped(r, xi + 3, w) * 1.0f;
            h *= 0.0625f; /* 1/16: weights 1,2,3,4,3,2,1 sum to 16 */
            float v = (rm[x] + 2.0f * r[x] + rp[x]) * 0.25f;
            drow[x] = h * 0.75f + v * 0.25f;
        }
    }
}

enum syn_mode_kind { SYN_SERIAL, SYN_EXPLICIT_POOL, SYN_DEFAULT_POOL };

/* 1 untimed warmup, then `iters` timed runs; median us/run. Checksum
 * over dst is computed after timing (untimed). Returns 1 on success. */
static int time_synthetic(enum syn_mode_kind kind, fc_tpool_t *pool, syn_ctx_t *ctx, long iters,
                          double *median_us, uint64_t *fnv_out)
{
    double *samples = (double *)malloc((size_t)iters * sizeof(double));
    if (samples == NULL) {
        return 0;
    }
    for (int pass = 0; pass < 2; pass++) {
        const long runs = (pass == 0) ? 1 : iters; /* pass 0 = warmup */
        for (long i = 0; i < runs; i++) {
            fc_status_t st = FC_OK;
            int64_t t0 = 0;
            if (pass == 1) {
                t0 = now_ns();
            }
            switch (kind) {
            case SYN_SERIAL:
                syn_range(ctx, 0, ctx->height);
                break;
            case SYN_EXPLICIT_POOL:
                st = fc_parallel_for(pool, ctx->height, SYN_GRAIN, syn_range, ctx);
                break;
            case SYN_DEFAULT_POOL:
                st = fc_parallel_for(NULL, ctx->height, SYN_GRAIN, syn_range, ctx);
                break;
            }
            if (pass == 1) {
                samples[i] = (double)(now_ns() - t0) / 1000.0;
            }
            if (st != FC_OK) {
                fprintf(stderr, "bench_threads: synthetic run failed: %s\n", fc_status_str(st));
                free(samples);
                return 0;
            }
        }
    }
    *median_us = median_of(samples, iters);
    *fnv_out = fnv1a_bytes((const uint8_t *)ctx->dst, ctx->width * ctx->height * sizeof(float));
    free(samples);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Workload B: fc_image_box_blur                                       */

static fc_status_t make_gradient_image(uint32_t w, uint32_t h, fc_image_t **out)
{
    fc_status_t status = fc_image_create(w, h, FC_PIXFMT_RGB24, out);
    if (status != FC_OK) {
        return status;
    }
    fc_image_t *image = *out;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t off = (size_t)y * image->stride + (size_t)x * 3u;
            image->data[off] = (uint8_t)(((x * 255u) / (w - 1u)));
            image->data[off + 1u] = (uint8_t)(((y * 255u) / (h - 1u)));
            image->data[off + 2u] = (uint8_t)((((x + y) * 255u) / ((w - 1u) + (h - 1u))));
        }
    }
    return FC_OK;
}

/* 1 untimed warmup, then `iters` timed fc_image_box_blur calls; median
 * us/call. FNV + destroy outside the timed region. Returns 1 on success. */
static int time_box_blur(const fc_image_t *src, long iters, double *median_us, uint64_t *fnv_out)
{
    double *samples = (double *)malloc((size_t)iters * sizeof(double));
    if (samples == NULL) {
        return 0;
    }
    uint64_t fnv = 0;
    for (int pass = 0; pass < 2; pass++) {
        const long runs = (pass == 0) ? 1 : iters;
        for (long i = 0; i < runs; i++) {
            fc_image_t *dst = NULL;
            int64_t t0 = now_ns();
            fc_status_t st = fc_image_box_blur(src, BOX_RADIUS, &dst);
            int64_t elapsed = now_ns() - t0;
            if (st != FC_OK || dst == NULL) {
                fprintf(stderr, "bench_threads: box_blur failed: %s\n", fc_status_str(st));
                fc_image_destroy(dst);
                free(samples);
                return 0;
            }
            if (pass == 1) {
                samples[i] = (double)elapsed / 1000.0;
                fnv = fnv1a_bytes(dst->data, dst->data_size);
            }
            fc_image_destroy(dst);
        }
    }
    *median_us = median_of(samples, iters);
    *fnv_out = fnv;
    free(samples);
    return 1;
}

/* ------------------------------------------------------------------ */

static int parse_args(int argc, char **argv, long *iters, int *json)
{
    const char *prog = argc > 0 ? argv[0] : "bench_threads";
    *iters = BENCH_DEFAULT_ITERS;
    *json = 0;
    int positional = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            *json = 1;
            continue;
        }
        if (positional >= 1) {
            fprintf(stderr, "usage: %s [--json] [iterations]\n", prog);
            return 0;
        }
        char *end = NULL;
        long value = strtol(argv[i], &end, 10);
        if (end == argv[i] || *end != '\0' || value <= 0) {
            fprintf(stderr, "usage: %s [--json] [iterations]\n", prog);
            return 0;
        }
        *iters = value;
        positional++;
    }
    return 1;
}

int main(int argc, char **argv)
{
    long iters = BENCH_DEFAULT_ITERS;
    int json = 0;
    if (!parse_args(argc, argv, &iters, &json)) {
        return 2;
    }

    char cpu_model[256];
    read_cpu_model(cpu_model, sizeof(cpu_model));
    const size_t hw = fc_thread_hardware_concurrency();

    if (json) {
        fputs("{\"type\":\"meta\",\"program\":\"fc_bench_threads\",\"compiler\":\"", stdout);
        json_write_escaped(__VERSION__);
        fputs("\",\"cpu\":\"", stdout);
        json_write_escaped(cpu_model);
        fputs("\",\"git\":\"", stdout);
        json_write_escaped(BENCH_GIT_HASH);
        printf("\",\"hardware_concurrency\":%zu,\"iterations\":%ld,\"warmup\":1}\n", hw, iters);
        fflush(stdout);
    } else {
        printf("# bench_threads compiler=%s\n", __VERSION__);
        printf("# cpu_model=%s\n", cpu_model);
        printf("# git=%s\n", BENCH_GIT_HASH);
        printf("# hardware_concurrency=%zu\n", hw);
        printf("# iterations=%ld warmup=1 (median of iterations runs)\n", iters);
        fflush(stdout);
    }

    /* --- Workload A setup: closed-form float src, zeroed dst. --- */
    const size_t syn_n = (size_t)SYN_W * (size_t)SYN_H;
    float *syn_src = (float *)malloc(syn_n * sizeof(float));
    float *syn_dst = (float *)calloc(syn_n, sizeof(float));
    if (syn_src == NULL || syn_dst == NULL) {
        fprintf(stderr, "bench_threads: out of memory for synthetic buffer\n");
        free(syn_src);
        free(syn_dst);
        return 1;
    }
    for (size_t i = 0; i < syn_n; i++) {
        uint32_t v = ((uint32_t)i * 31u + ((uint32_t)i >> 8)) & 0xFFu;
        syn_src[i] = (float)v * (1.0f / 255.0f);
    }
    syn_ctx_t syn_ctx;
    syn_ctx.src = syn_src;
    syn_ctx.dst = syn_dst;
    syn_ctx.width = SYN_W;
    syn_ctx.height = SYN_H;

    result_t results[MAX_RESULTS];
    long nresults = 0;

    /* Serial baseline first (reference fnv + speedup denominator). */
    {
        double us = 0.0;
        uint64_t fnv = 0;
        if (!time_synthetic(SYN_SERIAL, NULL, &syn_ctx, iters, &us, &fnv)) {
            free(syn_src);
            free(syn_dst);
            return 1;
        }
        result_t *r = &results[nresults++];
        r->op = "synthetic_blur_serial";
        r->workers = 0;
        r->iterations = iters;
        r->us_per_op = us;
        r->fnv = fnv;
        r->speedup_vs_serial = 1.0;
        snprintf(r->note, sizeof(r->note), "%s",
                 "direct serial loop over same range fn; no pool (baseline)");
    }

    /* Explicit pools 1/2/4/8, each created once and reused across
     * warmup + timed runs (creation time excluded by design). */
    static const long pool_sizes[] = {1, 2, 4, 8};
    for (size_t p = 0; p < sizeof(pool_sizes) / sizeof(pool_sizes[0]); p++) {
        const long n = pool_sizes[p];
        fc_tpool_t *pool = NULL;
        fc_status_t st = fc_tpool_create((size_t)n, &pool);
        if (st != FC_OK || pool == NULL) {
            fprintf(stderr, "bench_threads: fc_tpool_create(%ld) failed: %s\n", n,
                    fc_status_str(st));
            free(syn_src);
            free(syn_dst);
            return 1;
        }
        double us = 0.0;
        uint64_t fnv = 0;
        int ok = time_synthetic(SYN_EXPLICIT_POOL, pool, &syn_ctx, iters, &us, &fnv);
        fc_tpool_destroy(pool);
        if (!ok) {
            free(syn_src);
            free(syn_dst);
            return 1;
        }
        result_t *r = &results[nresults++];
        r->op = (n == 1)   ? "synthetic_blur_w1"
              : (n == 2)   ? "synthetic_blur_w2"
              : (n == 4)   ? "synthetic_blur_w4"
                           : "synthetic_blur_w8";
        r->workers = n;
        r->iterations = iters;
        r->us_per_op = us;
        r->fnv = fnv;
        r->speedup_vs_serial = results[0].us_per_op / us;
        snprintf(r->note, sizeof(r->note), "%s",
                 "fc_parallel_for(explicit pool,1024,grain=8); pool reused across runs, "
                 "creation excluded");
    }

    /* Default-pool mode: fc_parallel_for(NULL,...) uses the shared
     * default pool (hardware-count workers, created lazily once, NOT
     * recreated per call -- the shared-pool fix for the wave-2
     * per-call pool-creation overhead). */
    long default_workers = 0;
    {
        fc_tpool_t *def = fc_tpool_default();
        if (def != NULL) {
            default_workers = (long)fc_tpool_workers(def);
        }
        double us = 0.0;
        uint64_t fnv = 0;
        if (!time_synthetic(SYN_DEFAULT_POOL, NULL, &syn_ctx, iters, &us, &fnv)) {
            free(syn_src);
            free(syn_dst);
            return 1;
        }
        result_t *r = &results[nresults++];
        r->op = "synthetic_blur_default_pool";
        r->workers = default_workers;
        r->iterations = iters;
        r->us_per_op = us;
        r->fnv = fnv;
        r->speedup_vs_serial = results[0].us_per_op / us;
        snprintf(r->note, sizeof(r->note),
                 "fc_parallel_for(NULL,1024,grain=8) shared default pool workers=%ld; "
                 "pool reused/amortized, not recreated per call",
                 default_workers);
    }

    const long n_synthetic = nresults;
    const uint64_t syn_expected_fnv = results[0].fnv;

    /* --- Workload B setup. --- */
    fc_image_t *box_img = NULL;
    fc_image_t *box_wide_img = NULL;
    fc_status_t st = make_gradient_image(BOX_W, BOX_H, &box_img);
    if (st == FC_OK) {
        st = make_gradient_image(BOX_WIDE_W, BOX_WIDE_H, &box_wide_img);
    }
    if (st != FC_OK) {
        fprintf(stderr, "bench_threads: box_blur setup failed: %s\n", fc_status_str(st));
        fc_image_destroy(box_img);
        fc_image_destroy(box_wide_img);
        free(syn_src);
        free(syn_dst);
        return 1;
    }

    const double pixel_ratio = ((double)BOX_W * (double)BOX_H) /
                               ((double)BOX_WIDE_W * (double)BOX_WIDE_H);
    double box_us = 0.0;
    uint64_t box_fnv = 0;
    double wide_raw_us = 0.0;
    uint64_t wide_fnv = 0;
    int ok = time_box_blur(box_img, iters, &box_us, &box_fnv);
    if (ok) {
        ok = time_box_blur(box_wide_img, iters, &wide_raw_us, &wide_fnv);
    }
    fc_image_destroy(box_img);
    fc_image_destroy(box_wide_img);
    if (!ok) {
        free(syn_src);
        free(syn_dst);
        return 1;
    }
    const double wide_scaled_us = wide_raw_us * pixel_ratio;

    {
        result_t *r = &results[nresults++];
        r->op = "box_blur_1024x1024_default_pool";
        r->workers = default_workers;
        r->iterations = iters;
        r->us_per_op = box_us;
        r->fnv = box_fnv;
        r->speedup_vs_serial = wide_scaled_us / box_us;
        snprintf(r->note, sizeof(r->note), "%s",
                 "fc_image_box_blur radius=4 1024x1024 RGB24 via shared default pool "
                 "(height>=32 parallel path); fnv/destroy outside timed region");
    }
    {
        result_t *r = &results[nresults++];
        r->op = "box_blur_4096x24_serial_scaled";
        r->workers = 0;
        r->iterations = iters;
        r->us_per_op = wide_scaled_us;
        r->fnv = wide_fnv;
        r->speedup_vs_serial = 1.0;
        snprintf(r->note, sizeof(r->note),
                 "fc_image_box_blur radius=4 4096x24 RGB24 serial path (height 24<32); "
                 "us_per_op = raw %.3f us * pixel ratio %.4f (1024x1024)/(4096x24); "
                 "cache/scratch caveat, sanity reference only",
                 wide_raw_us, pixel_ratio);
    }

    /* --- Correctness: synthetic fnv must match serial for every mode. */
    int syn_equal = 1;
    for (long i = 0; i < n_synthetic; i++) {
        if (results[i].fnv != syn_expected_fnv) {
            syn_equal = 0;
        }
    }

    /* --- Report. --- */
    for (long i = 0; i < nresults; i++) {
        const result_t *r = &results[i];
        if (json) {
            fputs("{\"op\":\"", stdout);
            json_write_escaped(r->op);
            printf("\",\"workers\":%ld,\"iterations\":%ld,\"us_per_op\":%.3f,"
                   "\"checksum\":%" PRIu64 ",\"fnv\":%" PRIu64
                   ",\"speedup_vs_serial\":%.3f,\"note\":\"",
                   r->workers, r->iterations, r->us_per_op, r->fnv, r->fnv,
                   r->speedup_vs_serial);
            json_write_escaped(r->note);
            fputs("\"}\n", stdout);
        } else {
            printf("%s workers=%ld iterations=%ld us_per_op=%.3f checksum=%" PRIu64
                   " speedup=%.3f\n",
                   r->op, r->workers, r->iterations, r->us_per_op, r->fnv,
                   r->speedup_vs_serial);
        }
    }
    if (!json) {
        printf("# synthetic_checksum_equal=%d expected_fnv=%" PRIu64 "\n", syn_equal,
               syn_expected_fnv);
    }

    fc_tpool_default_shutdown();
    free(syn_src);
    free(syn_dst);

    if (!syn_equal) {
        fprintf(stderr,
                "bench_threads: CHECKSUM MISMATCH synthetic fnv != serial fnv %" PRIu64 "\n",
                syn_expected_fnv);
        return 1;
    }
    return 0;
}
