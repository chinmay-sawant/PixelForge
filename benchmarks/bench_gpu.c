#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

/* CPU-vs-Vulkan benchmark over the public fc_accel_* API only.
 *
 * Usage: bench_gpu [iterations]  (default 5)
 *
 * CAVEAT (also printed on every data line): on the measurement host
 * Vulkan resolves to lavapipe, Mesa's CPU-backed software ICD running
 * on the same CPU as the CPU baseline. These numbers measure dispatch,
 * format-conversion and transfer plumbing overhead on software Vulkan;
 * they are NOT GPU performance and must not be quoted as such. On a
 * machine with a real Vulkan device the same binary reports the real
 * backend_used=vulkan timings.
 *
 * Deterministic inputs (no rand()/time-based data): RGBA32 gradient,
 * pixel (x, y) = (x*255/(w-1), y*255/(h-1), (x+y)*255/(w+h-2),
 * alpha = red), integer division, except red/alpha add the non-linear
 * term ((x*y)>>4)&0xFF so bilinear and bicubic outputs differ (a purely
 * linear gradient is reproduced identically by both filters).
 * Checksums are FNV-1a64 over output
 * bytes (h = 14695981039346656037, per byte { h ^= b; h *= 1099511628211; },
 * wrapping u64), including stride padding (zero, fc_image_create callocs).
 *
 * Methodology: per op, one CPU reference run (FC_DEVICE_CPU) is kept
 * for maxdiff. For each requested backend {cpu, vulkan}: 1 untimed
 * warmup/probe run (captures backend_used), then `iterations` timed
 * runs individually clocked with CLOCK_MONOTONIC (fc_accel_* call
 * only; FNV and destroy are outside the timed region). The reported
 * us_per_op is the median of the per-iteration samples. <checksum>
 * is the sum over timed iterations of the per-iteration FNV-1a64.
 *
 * Vulkan gating: if the probe's backend_used is not FC_DEVICE_VULKAN,
 * the requested-Vulkan phase is skipped (no timing is reported as a
 * Vulkan number). The line prints "no-vulkan-execution" instead;
 * its fnv is the CPU-fallback probe output, for reference only.
 * (Bicubic is the expected case: the Vulkan kernels implement only
 * bilinear resize and box blur radius <= 8.)
 *
 * maxdiff: maximum absolute per-channel difference between one run
 * of the requested backend and the CPU reference run for that op
 * ("n/a" when Vulkan did not execute). Tolerance class per
 * fc_accel.h is +-2 per channel; the shipped kernels claim 0.
 *
 * Human output: '#'-prefixed env/header lines, then data lines:
 *   <op> <backend> <iters> <us_per_op|no-vulkan-execution>
 *        backend_used=<name> fnv=<u64> checksum=<u64> maxdiff=<int|n/a>
 *        caveat=lavapipe-plumbing-only-not-real-gpu
 */
#include "framecore/fc_accel.h"
#include "framecore/fc_device.h"
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_transform.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BENCH_DEFAULT_ITERS 5L

/* Git hash supplied at compile time (-DFC_GIT_HASH="..." or a bare token);
 * stringified so either form works. Same convention as bench_simd.c;
 * "unknown" is acceptable when no hash was supplied. */
#ifdef FC_GIT_HASH
#define FC_BENCH_STR2(x) #x
#define FC_BENCH_STR(x) FC_BENCH_STR2(x)
#define BENCH_GIT_HASH FC_BENCH_STR(FC_GIT_HASH)
#else
#define BENCH_GIT_HASH "unknown (no -DFC_GIT_HASH)"
#endif

typedef struct {
    const char *name;
    const fc_image_t *src;
    int is_blur; /* 0 = resize, 1 = box blur */
    uint32_t dw;
    uint32_t dh;
    fc_resize_filter_t filter; /* resize only */
    uint32_t radius;           /* blur only */
} bench_op_t;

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

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Median of n samples (sorts in place); mean of two middles for even n. */
static double median_of(double *values, long n)
{
    qsort(values, (size_t)n, sizeof(double), cmp_double);
    if (n % 2 != 0) {
        return values[n / 2];
    }
    return (values[n / 2 - 1] + values[n / 2]) / 2.0;
}

static fc_status_t run_op(const bench_op_t *op, fc_device_backend_t requested,
                          fc_image_t **out, fc_device_backend_t *backend_used)
{
    *backend_used = FC_DEVICE_CPU; /* sentinel; API sets it on success */
    if (op->is_blur) {
        return fc_accel_box_blur(op->src, op->radius, requested, out, backend_used);
    }
    return fc_accel_resize(op->src, op->dw, op->dh, op->filter, requested, out, backend_used);
}

/* Max absolute per-channel diff between a and b; -1 if shapes differ. */
static int maxdiff_images(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->width != b->width || a->height != b->height ||
        a->format != b->format) {
        return -1;
    }
    int ch = fc_image_num_channels(a->format);
    int worst = 0;
    for (uint32_t y = 0; y < a->height; y++) {
        const uint8_t *ra = a->data + (size_t)y * a->stride;
        const uint8_t *rb = b->data + (size_t)y * b->stride;
        for (uint32_t x = 0; x < a->width; x++) {
            for (int c = 0; c < ch; c++) {
                int d = (int)ra[(size_t)x * (size_t)ch + (size_t)c] -
                        (int)rb[(size_t)x * (size_t)ch + (size_t)c];
                if (d < 0) {
                    d = -d;
                }
                if (d > worst) {
                    worst = d;
                }
            }
        }
    }
    return worst;
}

/* First "model name" value from /proc/cpuinfo; "unknown" when absent.
 * Same convention as bench_simd.c. */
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

static fc_status_t make_gradient(uint32_t w, uint32_t h, fc_image_t **out)
{
    fc_status_t st = fc_image_create(w, h, FC_PIXFMT_RGBA32, out);
    if (st != FC_OK) {
        return st;
    }
    fc_image_t *img = *out;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t off = (size_t)y * img->stride + (size_t)x * 4u;
            uint8_t r = (uint8_t)(((x * 255u) / (w - 1u)) + (((x * y) >> 4) & 0xFFu));
            img->data[off] = r;
            img->data[off + 1u] = (uint8_t)((y * 255u) / (h - 1u));
            img->data[off + 2u] = (uint8_t)(((x + y) * 255u) / ((w - 1u) + (h - 1u)));
            img->data[off + 3u] = r;
        }
    }
    return FC_OK;
}

static void run_phase(const bench_op_t *op, const char *label, fc_device_backend_t requested,
                      const fc_image_t *cpu_ref, long iters)
{
    /* Warmup/probe: untimed, captures the effective backend. */
    fc_image_t *img = NULL;
    fc_device_backend_t used = FC_DEVICE_CPU;
    fc_status_t st = run_op(op, requested, &img, &used);
    if (st != FC_OK) {
        printf("%s %s %ld no-vulkan-execution backend_used=%s fnv=0 checksum=0 maxdiff=n/a "
               "caveat=lavapipe-plumbing-only-not-real-gpu note=warmup-failed:%s\n",
               op->name, label, iters, fc_device_backend_name(used), fc_status_str(st));
        fflush(stdout);
        fc_image_destroy(img);
        return;
    }
    uint64_t probe_fnv = fnv_image(img);
    int probe_maxdiff = maxdiff_images(img, cpu_ref);
    fc_image_destroy(img);
    img = NULL;

    if (requested == FC_DEVICE_VULKAN && used != FC_DEVICE_VULKAN) {
        printf("%s vulkan %ld no-vulkan-execution backend_used=%s fnv=%" PRIu64
               " checksum=%" PRIu64 " maxdiff=n/a"
               " caveat=lavapipe-plumbing-only-not-real-gpu"
               " note=probe-fell-back-to-cpu-fnv-is-cpu-output\n",
               op->name, iters, fc_device_backend_name(used), probe_fnv, probe_fnv);
        fflush(stdout);
        return;
    }

    double *samples = (double *)malloc((size_t)iters * sizeof(double));
    if (samples == NULL) {
        fprintf(stderr, "bench_gpu: out of memory allocating %ld samples\n", iters);
        return;
    }
    uint64_t acc = 0;
    uint64_t first_fnv = 0;
    int first_maxdiff = probe_maxdiff;
    long done = 0;
    for (long i = 0; i < iters; i++) {
        fc_device_backend_t iter_used = FC_DEVICE_CPU;
        int64_t t0 = now_ns();
        st = run_op(op, requested, &img, &iter_used);
        int64_t elapsed = now_ns() - t0;
        if (st != FC_OK) {
            fprintf(stderr, "bench_gpu: %s iter %ld failed: %s\n", op->name, i,
                    fc_status_str(st));
            fc_image_destroy(img);
            img = NULL;
            break;
        }
        used = iter_used;
        samples[done++] = (double)elapsed / 1000.0;
        uint64_t per = fnv_image(img);
        acc += per;
        if (i == 0) {
            first_fnv = per;
            first_maxdiff = maxdiff_images(img, cpu_ref);
        }
        fc_image_destroy(img);
        img = NULL;
    }
    if (done == 0) {
        free(samples);
        printf("%s %s %ld no-vulkan-execution backend_used=%s fnv=0 checksum=0 maxdiff=n/a "
               "caveat=lavapipe-plumbing-only-not-real-gpu note=all-iters-failed\n",
               op->name, label, iters, fc_device_backend_name(used));
        fflush(stdout);
        return;
    }
    double us = median_of(samples, done);
    printf("%s %s %ld %.3f backend_used=%s fnv=%" PRIu64 " checksum=%" PRIu64
           " maxdiff=%d caveat=lavapipe-plumbing-only-not-real-gpu\n",
           op->name, label, iters, us, fc_device_backend_name(used), first_fnv, acc,
           first_maxdiff);
    fflush(stdout);
    free(samples);
}

static int parse_args(int argc, char **argv, long *iters)
{
    const char *prog = argc > 0 ? argv[0] : "bench_gpu";
    *iters = BENCH_DEFAULT_ITERS;
    if (argc > 2) {
        fprintf(stderr, "usage: %s [iterations]\n", prog);
        return 0;
    }
    if (argc == 2) {
        char *end = NULL;
        long value = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end != '\0' || value <= 0) {
            fprintf(stderr, "usage: %s [iterations]\n", prog);
            return 0;
        }
        *iters = value;
    }
    return 1;
}

int main(int argc, char **argv)
{
    long iters = BENCH_DEFAULT_ITERS;
    if (!parse_args(argc, argv, &iters)) {
        return 2;
    }

    char cpu_model[256];
    read_cpu_model(cpu_model, sizeof(cpu_model));

    /* Enumerate once for the header: what does this host report? */
    fc_device_info_t devices[8];
    size_t dev_count = 0;
    char vulkan_line[256];
    vulkan_line[0] = '\0';
    if (fc_device_enumerate(devices, 8, &dev_count) == FC_OK) {
        if (dev_count > 8) {
            dev_count = 8;
        }
        for (size_t i = 0; i < dev_count; i++) {
            if (devices[i].backend == FC_DEVICE_VULKAN) {
                snprintf(vulkan_line, sizeof(vulkan_line),
                         "available=%d supports_compute=%d name=\"%s\"", devices[i].available,
                         devices[i].supports_compute, devices[i].name);
                break;
            }
        }
    }
    if (vulkan_line[0] == '\0') {
        snprintf(vulkan_line, sizeof(vulkan_line), "available=unknown (not enumerated)");
    }

    printf("# bench_gpu compiler=%s\n", __VERSION__);
    printf("# cpu_model=%s\n", cpu_model);
    printf("# git=%s\n", BENCH_GIT_HASH);
    printf("# iterations=%ld warmup=1 median-of-per-iter-samples\n", iters);
    printf("# caveat=lavapipe-is-cpu-backed-software-vulkan-numbers-measure-plumbing-only-not-real-gpu-performance\n");
    printf("# vulkan_device %s\n", vulkan_line);
    fflush(stdout);

    fc_image_t *img512 = NULL;
    fc_image_t *img1920 = NULL;
    fc_status_t st = make_gradient(512u, 512u, &img512);
    if (st == FC_OK) {
        st = make_gradient(1920u, 1080u, &img1920);
    }
    if (st != FC_OK) {
        fprintf(stderr, "bench_gpu: setup failed: %s\n", fc_status_str(st));
        fc_image_destroy(img512);
        fc_image_destroy(img1920);
        return 1;
    }

    /* Blur preserves size, so the 1920x1080 case is a blur on the full
     * frame plus a 1920x1080 -> 640x360 resize pair below. */
    const bench_op_t ops[] = {
        {"resize_bilinear_512x512_to_128x128", img512, 0, 128u, 128u, FC_RESIZE_BILINEAR, 0},
        {"resize_bicubic_512x512_to_128x128", img512, 0, 128u, 128u, FC_RESIZE_BICUBIC, 0},
        {"resize_bilinear_512x512_to_1024x1024", img512, 0, 1024u, 1024u, FC_RESIZE_BILINEAR, 0},
        {"resize_bicubic_512x512_to_1024x1024", img512, 0, 1024u, 1024u, FC_RESIZE_BICUBIC, 0},
        {"resize_bilinear_1920x1080_to_640x360", img1920, 0, 640u, 360u, FC_RESIZE_BILINEAR, 0},
        {"resize_bicubic_1920x1080_to_640x360", img1920, 0, 640u, 360u, FC_RESIZE_BICUBIC, 0},
        {"box_blur_r2_512x512", img512, 1, 0, 0, FC_RESIZE_BILINEAR, 2u},
        {"box_blur_r2_1920x1080", img1920, 1, 0, 0, FC_RESIZE_BILINEAR, 2u},
    };

    for (size_t k = 0; k < sizeof(ops) / sizeof(ops[0]); k++) {
        const bench_op_t *op = &ops[k];
        /* CPU reference for maxdiff (one untimed run). */
        fc_image_t *ref = NULL;
        fc_device_backend_t ref_used = FC_DEVICE_CPU;
        st = run_op(op, FC_DEVICE_CPU, &ref, &ref_used);
        if (st != FC_OK) {
            fprintf(stderr, "bench_gpu: %s cpu reference failed: %s\n", op->name,
                    fc_status_str(st));
            fc_image_destroy(ref);
            continue;
        }
        run_phase(op, "cpu", FC_DEVICE_CPU, ref, iters);
        run_phase(op, "vulkan", FC_DEVICE_VULKAN, ref, iters);
        fc_image_destroy(ref);
    }

    fc_image_destroy(img512);
    fc_image_destroy(img1920);
    return 0;
}
