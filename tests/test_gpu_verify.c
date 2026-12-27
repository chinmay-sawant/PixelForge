#include "framecore/fc_accel.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_device.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"
#include "framecore/fc_transform.h"

#include "../src/gpu/fc_accel_internal.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * GPU-vs-CPU equivalence harness for fc_accel_resize / fc_accel_box_blur.
 *
 * Tolerance policy (see docs/GPU_TOLERANCE.md):
 * - backend_used == CPU        -> bitwise identical to the plain API
 *                                 (memcmp over the whole image).
 * - backend_used == requested
 *   (non-CPU)                  -> max per-byte diff <= 2 and mean abs
 *                                 diff <= 0.5.
 * - backend_used anything else -> failure.
 *
 * Requested-backend rules, confirmed against src/gpu/fc_accel.c:
 * - CPU:      always the CPU path.
 * - VAAPI:    has no accel compute entry, must report CPU.
 * - invalid (99): fc_accel_backend_has_compute() finds no matching
 *   fc_device_enumerate() entry and returns 0, so the dispatch falls
 *   through to CPU. It does NOT error. Asserted as CPU below.
 * - VULKAN / METAL / D3D12: CPU (fallback) or the requested backend;
 *   either is accepted, with the tolerance above chosen by which one
 *   actually ran. A backend with no kernel for an op/filter/format
 *   returns FC_ERR_UNSUPPORTED internally and fc_accel_* falls back.
 */

#define FC_INVALID_BACKEND ((fc_device_backend_t)99)
#define FC_USED_UNSET ((fc_device_backend_t)77)
#define NB_BACKENDS 6u
#define NB_FILTERS 4u
#define NB_CORPUS 5u

static const fc_device_backend_t kBackends[NB_BACKENDS] = {
    FC_DEVICE_CPU, FC_DEVICE_VULKAN, FC_DEVICE_METAL,
    FC_DEVICE_D3D12, FC_DEVICE_VAAPI, FC_INVALID_BACKEND,
};
static const char *const kBackendLabels[NB_BACKENDS] = {
    "CPU", "VULKAN", "METAL", "D3D12", "VAAPI", "invalid-99",
};
static const fc_resize_filter_t kFilters[NB_FILTERS] = {
    FC_RESIZE_NEAREST, FC_RESIZE_BILINEAR, FC_RESIZE_BICUBIC, FC_RESIZE_LANCZOS,
};
static const char *const kFilterLabels[NB_FILTERS] = {
    "nearest", "bilinear", "bicubic", "lanczos",
};

typedef struct {
    size_t cases;
    size_t cpu_used;
    size_t gpu_used; /* backend_used == requested (non-CPU) */
    size_t other_used;
    size_t errors;
    int global_maxdiff;
    double worst_mean;
    unsigned long long total_abs;
    unsigned long long total_samples;
} agg_t;

static agg_t g_resize_agg[NB_BACKENDS];
static agg_t g_blur_agg[NB_BACKENDS];
static int g_failures = 0;
static size_t g_checks = 0;

static void check(int condition, const char *name)
{
    g_checks++;
    if (!condition) {
        printf("FAIL: %s\n", name);
        g_failures++;
    }
}

static uint8_t clamp_u8(double v)
{
    if (v < 0.0) {
        return 0u;
    }
    if (v > 255.0) {
        return 255u;
    }
    return (uint8_t)(v + 0.5);
}

static void compute_stats2(const fc_image_t *got, const fc_image_t *expected,
                           int *out_maxdiff, double *out_mean,
                           unsigned long long *out_sum)
{
    int maxdiff = 0;
    unsigned long long sum = 0u;
    size_t i;

    for (i = 0; i < expected->data_size; i++) {
        int d = (int)got->data[i] - (int)expected->data[i];
        if (d < 0) {
            d = -d;
        }
        if (d > maxdiff) {
            maxdiff = d;
        }
        sum += (unsigned long long)d;
    }
    *out_maxdiff = maxdiff;
    *out_sum = sum;
    *out_mean = (expected->data_size > 0u)
                    ? (double)sum / (double)expected->data_size
                    : 0.0;
}

static void evaluate_case(const char *op_label, agg_t *agg,
                          fc_device_backend_t requested, const char *requested_label,
                          fc_status_t status, fc_device_backend_t used,
                          const fc_image_t *got, const fc_image_t *expected,
                          const char *context)
{
    int maxdiff = 0;
    double mean = 0.0;
    unsigned long long sum = 0u;
    int must_cpu;
    int case_ok = 1;

    g_checks++;
    agg->cases++;

    if (status != FC_OK || got == NULL || expected == NULL) {
        agg->errors++;
        g_failures++;
        printf("FAIL: %s status=%d(%s) got=%p req=%s used=%s\n", context, (int)status,
               fc_status_str(status), (void *)got, requested_label,
               fc_device_backend_name(used));
        return;
    }

    if (got->width != expected->width || got->height != expected->height ||
        got->format != expected->format || got->stride != expected->stride ||
        got->data_size != expected->data_size || got->data == NULL ||
        expected->data == NULL) {
        agg->errors++;
        g_failures++;
        printf("FAIL: %s shape mismatch got=%ux%u fmt=%d stride=%zu bytes=%zu "
               "expected=%ux%u fmt=%d stride=%zu bytes=%zu req=%s used=%s\n",
               context, got->width, got->height, (int)got->format, got->stride,
               got->data_size, expected->width, expected->height,
               (int)expected->format, expected->stride, expected->data_size,
               requested_label, fc_device_backend_name(used));
        return;
    }

    compute_stats2(got, expected, &maxdiff, &mean, &sum);
    if (maxdiff > agg->global_maxdiff) {
        agg->global_maxdiff = maxdiff;
    }
    if (mean > agg->worst_mean) {
        agg->worst_mean = mean;
    }
    agg->total_abs += sum;
    agg->total_samples += (unsigned long long)expected->data_size;

    must_cpu = (requested == FC_DEVICE_CPU || requested == FC_DEVICE_VAAPI ||
                requested == FC_INVALID_BACKEND);

    if (used == FC_DEVICE_CPU) {
        agg->cpu_used++;
        if (maxdiff != 0 || memcmp(got->data, expected->data, expected->data_size) != 0) {
            case_ok = 0;
            printf("FAIL: %s CPU-used must be bitwise: maxdiff=%d mean=%.4f req=%s\n",
                   context, maxdiff, mean, requested_label);
        }
    } else if (!must_cpu && used == requested) {
        agg->gpu_used++;
        printf("GPU-CASE op=%s req=%s used=%s maxdiff=%d mean=%.4f %s\n", op_label,
               requested_label, fc_device_backend_name(used), maxdiff, mean, context);
        if (maxdiff > 2 || mean > 0.5) {
            case_ok = 0;
            printf("FAIL: %s GPU tolerance exceeded: maxdiff=%d (>2) mean=%.4f (>0.5) "
                   "req=%s used=%s\n",
                   context, maxdiff, mean, requested_label,
                   fc_device_backend_name(used));
        }
    } else {
        agg->other_used++;
        case_ok = 0;
        if (must_cpu) {
            printf("FAIL: %s must fall back to CPU (req=%s) but used=%s "
                   "maxdiff=%d mean=%.4f\n",
                   context, requested_label, fc_device_backend_name(used), maxdiff, mean);
        } else {
            printf("FAIL: %s backend_used=%s is neither requested (%s) nor CPU "
                   "maxdiff=%d mean=%.4f\n",
                   context, fc_device_backend_name(used), requested_label, maxdiff, mean);
        }
    }

    if (!case_ok) {
        g_failures++;
    }
}

typedef struct {
    const char *label;
    uint32_t width;
    uint32_t height;
} size_case_t;

static uint32_t at_least_one(uint32_t v)
{
    return v > 0u ? v : 1u;
}

static void run_resize_sizes(const fc_image_t *src, const char *src_name,
                             const size_case_t *sizes, size_t nsizes)
{
    size_t si;
    size_t fi;
    size_t bi;

    for (si = 0; si < nsizes; si++) {
        for (fi = 0; fi < NB_FILTERS; fi++) {
            fc_image_t *expected = NULL;
            char ctx[256];

            if (fc_image_resize(src, sizes[si].width, sizes[si].height, kFilters[fi],
                                &expected) != FC_OK ||
                expected == NULL) {
                g_checks++;
                g_failures++;
                printf("FAIL: plain resize reference %s -> %ux%u (%s) %s\n", src_name,
                       sizes[si].width, sizes[si].height, sizes[si].label,
                       kFilterLabels[fi]);
                fc_image_destroy(expected);
                continue;
            }

            for (bi = 0; bi < NB_BACKENDS; bi++) {
                fc_image_t *got = NULL;
                fc_device_backend_t used = FC_USED_UNSET;
                fc_status_t status;

                snprintf(ctx, sizeof(ctx), "resize %s %ux%u->%ux%u filter=%s size=%s",
                         src_name, src->width, src->height, sizes[si].width,
                         sizes[si].height, kFilterLabels[fi], sizes[si].label);
                status = fc_accel_resize(src, sizes[si].width, sizes[si].height,
                                         kFilters[fi], kBackends[bi], &got, &used);
                evaluate_case("resize", &g_resize_agg[bi], kBackends[bi],
                              kBackendLabels[bi], status, used, got, expected, ctx);
                fc_image_destroy(got);
            }
            fc_image_destroy(expected);
        }
    }
}

static void run_blur_sizes(const fc_image_t *src, const char *src_name)
{
    static const uint32_t radii[2] = {1u, 4u};
    size_t ri;
    size_t bi;

    for (ri = 0; ri < 2u; ri++) {
        fc_image_t *expected = NULL;
        char ctx[256];

        if (fc_image_box_blur(src, radii[ri], &expected) != FC_OK || expected == NULL) {
            g_checks++;
            g_failures++;
            printf("FAIL: plain box_blur reference %s radius=%u\n", src_name, radii[ri]);
            fc_image_destroy(expected);
            continue;
        }

        for (bi = 0; bi < NB_BACKENDS; bi++) {
            fc_image_t *got = NULL;
            fc_device_backend_t used = FC_USED_UNSET;
            fc_status_t status;

            snprintf(ctx, sizeof(ctx), "box_blur %s %ux%u radius=%u", src_name, src->width,
                     src->height, radii[ri]);
            status = fc_accel_box_blur(src, radii[ri], kBackends[bi], &got, &used);
            evaluate_case("box_blur", &g_blur_agg[bi], kBackends[bi], kBackendLabels[bi],
                          status, used, got, expected, ctx);
            fc_image_destroy(got);
        }
        fc_image_destroy(expected);
    }
}

static fc_status_t fill_corpus(fc_image_t *imgs[NB_CORPUS])
{
    uint32_t x;
    uint32_t y;
    uint32_t state;

    /* 0: gradient RGBA 63x41 */
    if (fc_image_create(63u, 41u, FC_PIXFMT_RGBA32, &imgs[0]) != FC_OK) {
        return FC_ERR_INTERNAL;
    }
    for (y = 0; y < imgs[0]->height; y++) {
        for (x = 0; x < imgs[0]->width; x++) {
            size_t off = (size_t)y * imgs[0]->stride + (size_t)x * 4u;
            imgs[0]->data[off + 0u] = (uint8_t)((x * 255u) / 62u);
            imgs[0]->data[off + 1u] = (uint8_t)((y * 255u) / 40u);
            imgs[0]->data[off + 2u] = (uint8_t)(((x + y) * 255u) / 102u);
            imgs[0]->data[off + 3u] = (uint8_t)(128u + (((x * 7u) + (y * 11u)) % 128u));
        }
    }

    /* 1: checkerboard RGB24 64x64 (8px cells) */
    if (fc_image_create(64u, 64u, FC_PIXFMT_RGB24, &imgs[1]) != FC_OK) {
        return FC_ERR_INTERNAL;
    }
    for (y = 0; y < imgs[1]->height; y++) {
        for (x = 0; x < imgs[1]->width; x++) {
            size_t off = (size_t)y * imgs[1]->stride + (size_t)x * 3u;
            int light = (int)(((x / 8u) + (y / 8u)) & 1u);
            imgs[1]->data[off + 0u] = (uint8_t)(light ? 235 : 25);
            imgs[1]->data[off + 1u] = (uint8_t)(light ? 45 : 55);
            imgs[1]->data[off + 2u] = (uint8_t)(light ? 75 : 205);
        }
    }

    /* 2: uniform GRAY8 17x17 */
    if (fc_image_create(17u, 17u, FC_PIXFMT_GRAY8, &imgs[2]) != FC_OK) {
        return FC_ERR_INTERNAL;
    }
    memset(imgs[2]->data, 177, imgs[2]->data_size);

    /* 3: random-deterministic RGBA 128x96 (LCG) */
    if (fc_image_create(128u, 96u, FC_PIXFMT_RGBA32, &imgs[3]) != FC_OK) {
        return FC_ERR_INTERNAL;
    }
    state = 0x12345678u;
    {
        size_t i;
        for (i = 0; i < imgs[3]->data_size; i++) {
            state = state * 1664525u + 1013904223u;
            imgs[3]->data[i] = (uint8_t)(state >> 24);
        }
    }

    /* 4: photo-like smooth 160x120 RGB (sum of sines) */
    if (fc_image_create(160u, 120u, FC_PIXFMT_RGB24, &imgs[4]) != FC_OK) {
        return FC_ERR_INTERNAL;
    }
    for (y = 0; y < imgs[4]->height; y++) {
        for (x = 0; x < imgs[4]->width; x++) {
            size_t off = (size_t)y * imgs[4]->stride + (size_t)x * 3u;
            double fx = (double)x;
            double fy = (double)y;
            imgs[4]->data[off + 0u] =
                clamp_u8(128.0 + 55.0 * sin(fx * 0.10) + 35.0 * cos(fy * 0.08 - fx * 0.03));
            imgs[4]->data[off + 1u] = clamp_u8(120.0 + 50.0 * sin(fy * 0.12 + 1.3) +
                                               35.0 * cos(fx * 0.05 + fy * 0.04));
            imgs[4]->data[off + 2u] =
                clamp_u8(130.0 + 55.0 * cos(fx * 0.07 - fy * 0.06) +
                         30.0 * sin((fx + fy) * 0.05));
        }
    }
    return FC_OK;
}

static fc_status_t make_extreme_source(fc_image_t **out)
{
    fc_image_t *img = NULL;
    uint32_t x;
    uint32_t y;

    if (fc_image_create(128u, 8u, FC_PIXFMT_RGBA32, &img) != FC_OK || img == NULL) {
        return FC_ERR_INTERNAL;
    }
    for (y = 0; y < img->height; y++) {
        for (x = 0; x < img->width; x++) {
            size_t off = (size_t)y * img->stride + (size_t)x * 4u;
            img->data[off + 0u] = (uint8_t)(x * 2u);
            img->data[off + 1u] = (uint8_t)(y * 36u);
            img->data[off + 2u] = (uint8_t)((x + y * 16u) & 0xffu);
            img->data[off + 3u] = 255u;
        }
    }
    *out = img;
    return FC_OK;
}

static void print_matrix_row(const char *op_label, const agg_t *agg,
                             const char *requested_label,
                             fc_device_backend_t requested)
{
    char used_set[64];
    double mean_abs = 0.0;

    if (agg->total_samples > 0u) {
        mean_abs = (double)agg->total_abs / (double)agg->total_samples;
    }
    if (agg->cpu_used > 0u && agg->gpu_used > 0u) {
        snprintf(used_set, sizeof(used_set), "CPU+%s", fc_device_backend_name(requested));
    } else if (agg->gpu_used > 0u) {
        snprintf(used_set, sizeof(used_set), "%s", fc_device_backend_name(requested));
    } else if (agg->cpu_used > 0u) {
        snprintf(used_set, sizeof(used_set), "CPU");
    } else {
        snprintf(used_set, sizeof(used_set), "-");
    }
    printf("MATRIX %-8s req=%-12s used=%-14s cases=%zu cpu=%zu gpu=%zu other=%zu "
           "errors=%zu maxdiff=%d mean_abs=%.4f worst_mean=%.4f\n",
           op_label, requested_label, used_set, agg->cases, agg->cpu_used, agg->gpu_used,
           agg->other_used, agg->errors, agg->global_maxdiff, mean_abs, agg->worst_mean);
}

static void print_matrix(void)
{
    size_t bi;

    printf("\n== GPU_VERIFY_MATRIX ==\n");
    printf("%-8s %-14s %-16s %6s %5s %5s %6s %7s %9s %10s %10s\n", "op", "requested", "used",
           "cases", "cpu", "gpu", "other", "errors", "maxdiff", "mean_abs", "worst_mean");
    for (bi = 0; bi < NB_BACKENDS; bi++) {
        print_matrix_row("resize", &g_resize_agg[bi], kBackendLabels[bi], kBackends[bi]);
    }
    for (bi = 0; bi < NB_BACKENDS; bi++) {
        print_matrix_row("box_blur", &g_blur_agg[bi], kBackendLabels[bi], kBackends[bi]);
    }
}

/* ---- Wave-6 additions (appended sections; bounded, see docs) ---- */

/* Valid tiny Annex B H.264 AU: SPS+PPS+IDR (16x16, baseline x264 via
 * ffmpeg/libx264, SEI stripped; 58 bytes). Generated in /tmp from a
 * 1-frame 16x16 colour source and verified decodable by ffmpeg. */
static const uint8_t kWave6H264Au[] = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x1e, 0xc0, 0x44,
    0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x03, 0x00, 0x08, 0x3c, 0x48,
    0x99, 0x20, 0x00, 0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00,
    0x00, 0x01, 0x65, 0x88, 0x84, 0x05, 0x7c, 0x46, 0x28, 0x00, 0x0b, 0x8c,
    0xc7, 0x00, 0x01, 0x3a, 0x18, 0xe0, 0x00, 0x36, 0x0d, 0x80,
};
static const uint8_t kWave6Garbage[] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab,
                                        0xcd, 0xef, 0x10, 0x32, 0x54, 0x76};

typedef fc_status_t (*wave6_decode_fn)(const uint8_t *, size_t, const uint8_t *, size_t,
                                       fc_image_t **);

typedef struct {
    const char *label;
    wave6_decode_fn fn;
    fc_status_t len0_status;    /* data!=NULL, len==0 */
    fc_status_t cpnull_status;  /* cp_len>0, codec_private==NULL */
    int data_null_clears_out;   /* 1: *out=NULLed; 0: *out left untouched */
} wave6_decode_entry_t;

/* Per-entry expectations read from the impls (fc_vaapi.c,
 * fc_d3d11va.c, fc_videotoolbox.c, fc_mediacodec.c) on this Linux host:
 * - vaapi (enabled or stub): out/data/len0/cpnull -> INVALID_ARG, *out
 *   cleared first; garbage/valid -> UNSUPPORTED (no SPS / no /dev/dri
 *   gate / probe-only stop).
 * - d3d11va (wave-6 rewrite of fc_d3d11va.c): now matches vaapi
 *   validation exactly -- out/data/len0/cpnull -> INVALID_ARG with
 *   *out cleared; garbage/valid -> UNSUPPORTED on Linux (Windows
 *   probe/decode path is _WIN32-only). An earlier wave-5-era version
 *   ignored len/cp and did not clear *out on NULL data; that is no
 *   longer the behaviour of the landed source.
 * - videotoolbox (Linux stub; Apple branch validates the same way):
 *   out/data/len0/cpnull -> INVALID_ARG (*out cleared).
 * - mediacodec (Linux stub): same validation as videotoolbox. The
 *   Android branch differs (len0 -> INVALID_FORMAT, cpnull ->
 *   INVALID_ARG); guarded below so the Android build asserts its
 *   own branch. */
static const wave6_decode_entry_t kWave6DecodeEntries[] = {
    {"vaapi", fc_gpu_vaapi_decode_frame, FC_ERR_INVALID_ARG, FC_ERR_INVALID_ARG, 1},
    {"d3d11va", fc_gpu_d3d11va_decode_frame, FC_ERR_INVALID_ARG, FC_ERR_INVALID_ARG, 1},
#if defined(__APPLE__)
    {"videotoolbox", fc_gpu_videotoolbox_decode_frame, FC_ERR_INVALID_ARG,
     FC_ERR_INVALID_ARG, 1},
#else
    {"videotoolbox", fc_gpu_videotoolbox_decode_frame, FC_ERR_INVALID_ARG,
     FC_ERR_INVALID_ARG, 1},
#endif
#if defined(__ANDROID__)
    {"mediacodec", fc_gpu_mediacodec_decode_frame, FC_ERR_INVALID_FORMAT,
     FC_ERR_INVALID_ARG, 1},
#else
    {"mediacodec", fc_gpu_mediacodec_decode_frame, FC_ERR_INVALID_ARG, FC_ERR_INVALID_ARG, 1},
#endif
};

static agg_t g_wave6_resize_agg;
static agg_t g_wave6_blur_agg;
static agg_t g_wave6_bicubic_agg;

static fc_image_t *wave6_sentinel(void)
{
    return (fc_image_t *)(uintptr_t)0x1u;
}

static void wave6_decode_check(const char *entry_label, const char *scenario,
                               fc_status_t got_status, fc_status_t expect_status,
                               const fc_image_t *out_img, int expect_cleared)
{
    char text[256];

    printf("WAVE6-DECODE entry=%s scenario=%s status=%d(%s) expect=%d(%s) out=%s\n",
           entry_label, scenario, (int)got_status, fc_status_str(got_status),
           (int)expect_status, fc_status_str(expect_status),
           expect_cleared ? (out_img == NULL ? "null" : "non-null")
                          : (out_img == wave6_sentinel() ? "untouched" : "other"));
    snprintf(text, sizeof(text), "wave6 decode %s %s status", entry_label, scenario);
    check(got_status == expect_status, text);
    if (expect_cleared) {
        snprintf(text, sizeof(text), "wave6 decode %s %s *out NULL", entry_label, scenario);
        check(out_img == NULL, text);
    }
}

static void run_wave6_decode(void)
{
    size_t ei;

    printf("\n== WAVE6 video-decode entries ==\n");
    for (ei = 0; ei < sizeof(kWave6DecodeEntries) / sizeof(kWave6DecodeEntries[0]); ei++) {
        const wave6_decode_entry_t *e = &kWave6DecodeEntries[ei];
        fc_image_t *img = NULL;
        fc_status_t st;

        /* NULL out pointer. */
        st = e->fn(kWave6Garbage, sizeof(kWave6Garbage), NULL, 0u, NULL);
        printf("WAVE6-DECODE entry=%s scenario=null-out status=%d(%s)\n", e->label, (int)st,
               fc_status_str(st));
        check(st == FC_ERR_INVALID_ARG, "wave6 decode null-out -> INVALID_ARG");

        /* NULL data (nonzero len isolates the data check). */
        img = wave6_sentinel();
        st = e->fn(NULL, 4u, NULL, 0u, &img);
        if (!e->data_null_clears_out) {
            printf("WAVE6-DECODE-NOTE entry=%s null-data leaves *out untouched "
                   "(deviation from other entries)\n",
                   e->label);
        }
        wave6_decode_check(e->label, "null-data", st, FC_ERR_INVALID_ARG, img,
                           e->data_null_clears_out);
        if (!e->data_null_clears_out) {
            char text[256];
            snprintf(text, sizeof(text), "wave6 decode %s null-data *out untouched (actual)",
                     e->label);
            check(img == wave6_sentinel(), text);
        }
        if (img != NULL && img != wave6_sentinel()) {
            fc_image_destroy(img);
        }

        /* Zero length with a valid data pointer. */
        img = wave6_sentinel();
        st = e->fn(kWave6Garbage, 0u, NULL, 0u, &img);
        wave6_decode_check(e->label, "len0", st, e->len0_status, img, 1);
        if (img != NULL && img != wave6_sentinel()) {
            fc_image_destroy(img);
        }

        /* cp_len>0 with NULL codec_private. */
        img = wave6_sentinel();
        st = e->fn(kWave6Garbage, sizeof(kWave6Garbage), NULL, 3u, &img);
        wave6_decode_check(e->label, "cpnull", st, e->cpnull_status, img, 1);
        if (img != NULL && img != wave6_sentinel()) {
            fc_image_destroy(img);
        }

        /* Garbage bytes: no usable SPS / stub -> UNSUPPORTED here. */
        img = wave6_sentinel();
        st = e->fn(kWave6Garbage, sizeof(kWave6Garbage), NULL, 0u, &img);
        wave6_decode_check(e->label, "garbage", st, FC_ERR_UNSUPPORTED, img, 1);
        if (img != NULL && img != wave6_sentinel()) {
            fc_image_destroy(img);
        }

        /* Valid tiny Annex B AU: UNSUPPORTED on this host (no
         * /dev/dri, no Apple/Windows/Android; VAAPI is probe-only
         * even with a device) and *out NULL, no crash. */
        img = wave6_sentinel();
        st = e->fn(kWave6H264Au, sizeof(kWave6H264Au), NULL, 0u, &img);
        wave6_decode_check(e->label, "valid-au", st, FC_ERR_UNSUPPORTED, img, 1);
        if (img != NULL && img != wave6_sentinel()) {
            fc_image_destroy(img);
        }
    }
}

static fc_image_t *make_wave6_image(uint32_t w, uint32_t h, fc_pixel_format_t fmt)
{
    fc_image_t *img = NULL;
    uint32_t x;
    uint32_t y;
    int bpp;

    if (fc_image_create(w, h, fmt, &img) != FC_OK || img == NULL) {
        fc_image_destroy(img);
        return NULL;
    }
    bpp = fc_image_bits_per_pixel(fmt) / 8;
    if (bpp <= 0) {
        fc_image_destroy(img);
        return NULL;
    }
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint8_t *px = img->data + (size_t)y * img->stride + (size_t)x * (size_t)bpp;
            int c;
            for (c = 0; c < bpp; c++) {
                px[c] = (uint8_t)((x * 37u + y * 61u + (uint32_t)c * 101u + 13u) & 0xffu);
            }
        }
    }
    return img;
}

typedef struct {
    const char *label;
    fc_pixel_format_t format;
} wave6_format_t;

static const wave6_format_t kWave6Formats[] = {
    {"GRAY8", FC_PIXFMT_GRAY8},
    {"RGB24", FC_PIXFMT_RGB24},
    {"RGBA32", FC_PIXFMT_RGBA32},
    {"BGRA32", FC_PIXFMT_BGRA32},
    {"GRAY_ALPHA8", FC_PIXFMT_GRAY_ALPHA8},
};

/* Vulkan entry format path (fc_vulkan_compute.c): RGBA32 native; every
 * other valid format is converted CPU-side to RGBA32 before dispatch
 * and back afterwards (fc_vkc_to_rgba32/from_rgba32). So all formats
 * below take the same disjunctive assertion via evaluate_case:
 * backend_used==CPU -> bitwise; ==VULKAN -> maxdiff<=2, mean<=0.5. */
static void run_wave6_accel_format_matrix(void)
{
    static const struct {
        const char *label;
        uint32_t sw, sh, dw, dh;
    } resize_sizes[] = {
        {"1x1->1x1", 1u, 1u, 1u, 1u},
        {"3x3->1x1", 3u, 3u, 1u, 1u},
        {"31x17->13x9", 31u, 17u, 13u, 9u},
    };
    size_t fi;
    size_t si;

    memset(&g_wave6_resize_agg, 0, sizeof(g_wave6_resize_agg));
    memset(&g_wave6_blur_agg, 0, sizeof(g_wave6_blur_agg));
    memset(&g_wave6_bicubic_agg, 0, sizeof(g_wave6_bicubic_agg));

    printf("\n== WAVE6 accel format matrix (requested=VULKAN, bilinear) ==\n");
    for (fi = 0; fi < sizeof(kWave6Formats) / sizeof(kWave6Formats[0]); fi++) {
        for (si = 0; si < sizeof(resize_sizes) / sizeof(resize_sizes[0]); si++) {
            fc_image_t *src = make_wave6_image(resize_sizes[si].sw, resize_sizes[si].sh,
                                               kWave6Formats[fi].format);
            fc_image_t *expected = NULL;
            fc_image_t *got = NULL;
            fc_device_backend_t used = FC_USED_UNSET;
            fc_status_t status;
            char ctx[256];

            check(src != NULL, "wave6 accel resize source created");
            if (src == NULL) {
                continue;
            }
            snprintf(ctx, sizeof(ctx), "wave6 resize fmt=%s %s filter=bilinear req=VULKAN",
                     kWave6Formats[fi].label, resize_sizes[si].label);
            if (fc_image_resize(src, resize_sizes[si].dw, resize_sizes[si].dh,
                                FC_RESIZE_BILINEAR, &expected) != FC_OK ||
                expected == NULL) {
                check(0, "wave6 accel resize plain reference");
                fc_image_destroy(src);
                fc_image_destroy(expected);
                continue;
            }
            status = fc_accel_resize(src, resize_sizes[si].dw, resize_sizes[si].dh,
                                     FC_RESIZE_BILINEAR, FC_DEVICE_VULKAN, &got, &used);
            printf("WAVE6-ACCEL resize fmt=%s %s used=%s status=%d\n",
                   kWave6Formats[fi].label, resize_sizes[si].label,
                   fc_device_backend_name(used), (int)status);
            evaluate_case("resize", &g_wave6_resize_agg, FC_DEVICE_VULKAN, "VULKAN", status,
                          used, got, expected, ctx);
            fc_image_destroy(expected);
            fc_image_destroy(got);
            fc_image_destroy(src);
        }
    }

    printf("== WAVE6 accel box_blur format matrix (requested=VULKAN, radius=1) ==\n");
    for (fi = 0; fi < sizeof(kWave6Formats) / sizeof(kWave6Formats[0]); fi++) {
        fc_image_t *src = make_wave6_image(31u, 17u, kWave6Formats[fi].format);
        fc_image_t *expected = NULL;
        fc_image_t *got = NULL;
        fc_device_backend_t used = FC_USED_UNSET;
        fc_status_t status;
        char ctx[256];

        check(src != NULL, "wave6 accel blur source created");
        if (src == NULL) {
            continue;
        }
        snprintf(ctx, sizeof(ctx), "wave6 box_blur fmt=%s 31x17 radius=1 req=VULKAN",
                 kWave6Formats[fi].label);
        if (fc_image_box_blur(src, 1u, &expected) != FC_OK || expected == NULL) {
            check(0, "wave6 accel blur plain reference");
            fc_image_destroy(src);
            fc_image_destroy(expected);
            continue;
        }
        status = fc_accel_box_blur(src, 1u, FC_DEVICE_VULKAN, &got, &used);
        printf("WAVE6-ACCEL box_blur fmt=%s 31x17 radius=1 used=%s status=%d\n",
               kWave6Formats[fi].label, fc_device_backend_name(used), (int)status);
        evaluate_case("box_blur", &g_wave6_blur_agg, FC_DEVICE_VULKAN, "VULKAN", status, used,
                      got, expected, ctx);
        fc_image_destroy(expected);
        fc_image_destroy(got);
        fc_image_destroy(src);
    }
    /* 1x1 blur edge (RGBA32 only, keeps the case count bounded). */
    {
        fc_image_t *src = make_wave6_image(1u, 1u, FC_PIXFMT_RGBA32);
        fc_image_t *expected = NULL;
        fc_image_t *got = NULL;
        fc_device_backend_t used = FC_USED_UNSET;
        fc_status_t status;

        check(src != NULL, "wave6 accel blur 1x1 source created");
        if (src != NULL &&
            fc_image_box_blur(src, 1u, &expected) == FC_OK && expected != NULL) {
            status = fc_accel_box_blur(src, 1u, FC_DEVICE_VULKAN, &got, &used);
            printf("WAVE6-ACCEL box_blur fmt=RGBA32 1x1 radius=1 used=%s status=%d\n",
                   fc_device_backend_name(used), (int)status);
            evaluate_case("box_blur", &g_wave6_blur_agg, FC_DEVICE_VULKAN, "VULKAN", status,
                          used, got, expected,
                          "wave6 box_blur fmt=RGBA32 1x1 radius=1 req=VULKAN");
        } else {
            check(0, "wave6 accel blur 1x1 plain reference");
        }
        fc_image_destroy(expected);
        fc_image_destroy(got);
        fc_image_destroy(src);
    }
}

static void run_wave6_bicubic_vulkan(void)
{
    static const struct {
        const char *label;
        fc_pixel_format_t format;
        uint32_t sw, sh, dw, dh;
    } cases[] = {
        {"RGBA32", FC_PIXFMT_RGBA32, 31u, 17u, 13u, 9u},
        {"GRAY8", FC_PIXFMT_GRAY8, 31u, 17u, 13u, 9u},
        {"RGB24", FC_PIXFMT_RGB24, 3u, 3u, 1u, 1u},
    };
    size_t i;

    /* Disjunctive assertion (evaluate_case): backend_used==VULKAN ->
     * tolerance<=2/mean<=0.5; ==CPU -> bitwise. Wave-6 G1 landed a
     * Vulkan bicubic kernel (fc_spirv_resize_*_bicubic), so GPU-ON
     * is expected to report VULKAN; GPU-OFF stubs fall back to CPU.
     * Either consistent outcome passes. */
    printf("== WAVE6 bicubic via VULKAN (disjunctive) ==\n");
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        fc_image_t *src = make_wave6_image(cases[i].sw, cases[i].sh, cases[i].format);
        fc_image_t *expected = NULL;
        fc_image_t *got = NULL;
        fc_device_backend_t used = FC_USED_UNSET;
        fc_status_t status;
        char ctx[256];
        int maxdiff = -1;
        double mean = 0.0;
        unsigned long long sum = 0u;

        check(src != NULL, "wave6 bicubic source created");
        if (src == NULL) {
            continue;
        }
        snprintf(ctx, sizeof(ctx), "wave6 bicubic fmt=%s %ux%u->%ux%u req=VULKAN",
                 cases[i].label, cases[i].sw, cases[i].sh, cases[i].dw, cases[i].dh);
        if (fc_image_resize(src, cases[i].dw, cases[i].dh, FC_RESIZE_BICUBIC, &expected) !=
                FC_OK ||
            expected == NULL) {
            check(0, "wave6 bicubic plain reference");
            fc_image_destroy(src);
            fc_image_destroy(expected);
            continue;
        }
        status = fc_accel_resize(src, cases[i].dw, cases[i].dh, FC_RESIZE_BICUBIC,
                                 FC_DEVICE_VULKAN, &got, &used);
        if (status == FC_OK && got != NULL) {
            compute_stats2(got, expected, &maxdiff, &mean, &sum);
        }
        printf("WAVE6-BICUBIC fmt=%s %ux%u->%ux%u used=%s status=%d maxdiff=%d mean=%.4f\n",
               cases[i].label, cases[i].sw, cases[i].sh, cases[i].dw, cases[i].dh,
               fc_device_backend_name(used), (int)status, maxdiff, mean);
        evaluate_case("resize", &g_wave6_bicubic_agg, FC_DEVICE_VULKAN, "VULKAN", status, used,
                      got, expected, ctx);
        fc_image_destroy(expected);
        fc_image_destroy(got);
        fc_image_destroy(src);
    }
}

static void run_wave6_sections(void)
{
    run_wave6_decode();
    run_wave6_accel_format_matrix();
    run_wave6_bicubic_vulkan();
    printf("\n== WAVE6_MATRIX ==\n");
    print_matrix_row("resize", &g_wave6_resize_agg, "VULKAN", FC_DEVICE_VULKAN);
    print_matrix_row("box_blur", &g_wave6_blur_agg, "VULKAN", FC_DEVICE_VULKAN);
    print_matrix_row("bicubic", &g_wave6_bicubic_agg, "VULKAN", FC_DEVICE_VULKAN);
}

int main(void)
{
    static const char *const corpus_names[NB_CORPUS] = {
        "gradientRGBA63x41", "checkerRGB24_64x64", "uniformGRAY8_17x17",
        "lcgRandomRGBA128x96", "photoSinesRGB160x120",
    };
    fc_mem_stats_t baseline;
    fc_image_t *corpus[NB_CORPUS];
    fc_image_t *extreme = NULL;
    size_t ci;
    size_t bi;
    int corpus_ok;

    memset(&baseline, 0, sizeof(baseline));
    memset(corpus, 0, sizeof(corpus));
    memset(g_resize_agg, 0, sizeof(g_resize_agg));
    memset(g_blur_agg, 0, sizeof(g_blur_agg));
    fc_mem_get_stats(&baseline);

    /* Device enumeration evidence for the log. */
    {
        fc_device_info_t devices[8];
        size_t count = 0;
        size_t i;

        check(fc_device_enumerate(devices, 8u, &count) == FC_OK && count == 8u,
              "enumerate 8 backends");
        printf("== devices ==\n");
        for (i = 0; i < count && i < 8u; i++) {
            printf("DEVICE backend=%s available=%d supports_compute=%d name=%s\n",
                   fc_device_backend_name(devices[i].backend), devices[i].available,
                   devices[i].supports_compute, devices[i].name);
        }
    }

    corpus_ok = (fill_corpus(corpus) == FC_OK);
    check(corpus_ok, "build 5-image corpus");
    if (corpus_ok) {
        for (ci = 0; ci < NB_CORPUS; ci++) {
            if (corpus[ci] == NULL || corpus[ci]->data == NULL) {
                corpus_ok = 0;
            }
        }
        check(corpus_ok, "corpus images have data");
    }

    if (corpus_ok) {
        for (ci = 0; ci < NB_CORPUS; ci++) {
            const fc_image_t *img = corpus[ci];
            size_case_t sizes[5];
            sizes[0].label = "same";
            sizes[0].width = img->width;
            sizes[0].height = img->height;
            sizes[1].label = "down1/2";
            sizes[1].width = at_least_one(img->width / 2u);
            sizes[1].height = at_least_one(img->height / 2u);
            sizes[2].label = "down1/4";
            sizes[2].width = at_least_one(img->width / 4u);
            sizes[2].height = at_least_one(img->height / 4u);
            sizes[3].label = "up2x";
            sizes[3].width = img->width * 2u;
            sizes[3].height = img->height * 2u;
            sizes[4].label = "extreme8x128";
            sizes[4].width = 8u;
            sizes[4].height = 128u;

            run_resize_sizes(img, corpus_names[ci], sizes, 5u);
            run_blur_sizes(img, corpus_names[ci]);
        }

        /* Literal extreme-aspect case: 128x8 -> 8x128, all filters/backends. */
        check(make_extreme_source(&extreme) == FC_OK && extreme != NULL,
              "build extreme-aspect 128x8 source");
        if (extreme != NULL) {
            static const size_case_t extreme_sizes[1] = {{"extreme8x128", 8u, 128u}};
            run_resize_sizes(extreme, "extremeGradientRGBA128x8", extreme_sizes, 1u);
            run_blur_sizes(extreme, "extremeGradientRGBA128x8");
        }
    }

    for (ci = 0; ci < NB_CORPUS; ci++) {
        fc_image_destroy(corpus[ci]);
        corpus[ci] = NULL;
    }
    fc_image_destroy(extreme);
    extreme = NULL;

    /* Wave-6 appended sections (decode entries, format matrix, bicubic);
     * run before the pool shutdown/leak check below. */
    run_wave6_sections();

    /* Wave-2 lesson: shut the lazily created default pool down before
       the final leak stats so its allocations are not counted live. */
    fc_tpool_default_shutdown();

    {
        size_t total_gpu = 0u;
        size_t total_cases = 0u;

        for (bi = 0; bi < NB_BACKENDS; bi++) {
            total_gpu += g_resize_agg[bi].gpu_used + g_blur_agg[bi].gpu_used;
            total_cases += g_resize_agg[bi].cases + g_blur_agg[bi].cases;
        }
        print_matrix();
        if (total_gpu == 0u) {
            printf("NOTE: no non-CPU backend_used observed (%zu cases); every "
                   "successful accel request exercised the CPU fallback path "
                   "bitwise (any hard backend errors are counted in the matrix "
                   "and FAIL lines above). A GPU kernel is absent, unsupported "
                   "for this op/filter/format, or its backend is unavailable "
                   "in this build/host; this run asserts fallback behaviour "
                   "for the cases that ran.\n",
                   total_cases);
        } else {
            printf("NOTE: GPU path exercised in %zu case(s) with non-CPU "
                   "backend_used; see GPU-CASE lines and matrix above.\n",
                   total_gpu);
        }
    }

    {
        fc_mem_stats_t end;

        memset(&end, 0, sizeof(end));
        fc_mem_get_stats(&end);
        check(end.live_allocations == baseline.live_allocations &&
                  end.live_bytes == baseline.live_bytes,
              "no leaks (fc_mem live allocations/bytes back to baseline)");
        printf("MEM baseline live=%zu/%zu end live=%zu/%zu\n", baseline.live_allocations,
               baseline.live_bytes, end.live_allocations, end.live_bytes);
    }

    printf("SUMMARY checks=%zu failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        printf("FAIL: %d check(s) failed\n", g_failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
