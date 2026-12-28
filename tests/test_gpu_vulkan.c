/* GPU verification test for the accel dispatch (fc_accel_resize /
 * fc_accel_box_blur), focused on the Vulkan backend.
 *
 * Verification policy (see docs/GPU_VERIFY.md):
 *  - CPU fallback must be bitwise identical to the plain CPU API
 *    (fc_image_resize / fc_image_box_blur). Checked with memcmp.
 *  - An accelerated backend may differ from the CPU result by at most
 *    +-2 per channel. Checked as a max per-byte difference.
 *  - Which rule applies is decided by *backend_used as reported by the
 *    accel call, not by what was requested. Requesting Vulkan therefore
 *    passes on the CPU fallback path when no Vulkan kernel runs (GPU
 *    build off, no Vulkan device, or no kernel for the op/format).
 *
 * The test runs every case for both FC_DEVICE_CPU and FC_DEVICE_VULKAN
 * requests and prints one summary line per case, for example:
 *   VULKAN resize backend_used=vulkan maxdiff=1 src=gradient dst=13x9
 * CI logs then show which backend actually ran and how far it drifted
 * from the CPU reference.
 */

#include "framecore/fc_accel.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_device.h"
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"
#include "framecore/fc_transform.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;

static int g_vulkan_entry_found = 0;
static int g_vulkan_available = 0;
static int g_saw_vulkan_used = 0;
static int g_saw_cpu_used = 0;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        failures++;
    }
}

/* Sentinel that is never a valid image; proves *out is reset to NULL on
 * error without dereferencing it. */
static fc_image_t *const kSentinel = (fc_image_t *)(uintptr_t)0x1u;
static const fc_device_backend_t kUnknownBackend = (fc_device_backend_t)99;
static const int kMaxGpuDiff = 2;

static fc_pixel_t pattern_pixel(uint32_t x, uint32_t y)
{
    fc_pixel_t pixel;
    pixel.r = (uint8_t)((x * 37u + y * 61u + 13u) & 0xffu);
    pixel.g = (uint8_t)((x * 91u + y * 17u + 200u) & 0xffu);
    pixel.b = (uint8_t)((x * 53u + y * 113u + 7u) & 0xffu);
    pixel.a = (uint8_t)(255u - ((x + y) & 0x3fu));
    return pixel;
}

typedef enum {
    PATTERN_GRADIENT_RGBA = 0, /* 31x17 RGBA32, varying colour per pixel */
    PATTERN_UNIFORM_GRAY,      /* 16x16 GRAY8, every byte 200 */
    PATTERN_IMPULSE_RGB,       /* 9x9 RGB24 black, one coloured centre pixel */
} pattern_kind_t;

typedef struct {
    const char *name;
    pattern_kind_t kind;
    uint32_t width;
    uint32_t height;
    fc_pixel_format_t format;
} pattern_t;

static fc_image_t *make_pattern(const pattern_t *pattern)
{
    fc_image_t *image = NULL;
    uint32_t x;
    uint32_t y;

    if (fc_image_create(pattern->width, pattern->height, pattern->format, &image) != FC_OK ||
        image == NULL || image->data == NULL) {
        fc_image_destroy(image);
        return NULL;
    }

    if (pattern->kind == PATTERN_GRADIENT_RGBA) {
        for (y = 0; y < image->height; y++) {
            for (x = 0; x < image->width; x++) {
                if (fc_image_set_pixel(image, x, y, pattern_pixel(x, y)) != FC_OK) {
                    fc_image_destroy(image);
                    return NULL;
                }
            }
        }
    } else if (pattern->kind == PATTERN_UNIFORM_GRAY) {
        memset(image->data, 200, image->data_size);
    } else { /* impulse */
        uint8_t *centre;
        memset(image->data, 0, image->data_size);
        centre = image->data + (size_t)(image->height / 2u) * image->stride +
                 (size_t)(image->width / 2u) * 3u;
        centre[0] = 255u;
        centre[1] = 64u;
        centre[2] = 128u;
    }
    return image;
}

static int raw_equal(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    if (a->width != b->width || a->height != b->height || a->format != b->format) {
        return 0;
    }
    if (a->stride != b->stride || a->data_size != b->data_size) {
        return 0;
    }
    if (a->data == NULL || b->data == NULL) {
        return 0;
    }
    return memcmp(a->data, b->data, a->data_size) == 0;
}

/* Max per-channel (per-byte) absolute difference over the packed pixels
 * of both images. Returns -1 when the images do not have matching
 * dimensions and format, so no difference value is meaningful. */
static int max_channel_diff(const fc_image_t *expected, const fc_image_t *got)
{
    int bits_per_pixel;
    size_t row_bytes;
    uint32_t y;
    size_t i;
    int max_diff = 0;

    if (expected == NULL || got == NULL) {
        return -1;
    }
    if (expected->width != got->width || expected->height != got->height ||
        expected->format != got->format) {
        return -1;
    }
    if (expected->data == NULL || got->data == NULL) {
        return -1;
    }
    bits_per_pixel = fc_image_bits_per_pixel(expected->format);
    if (bits_per_pixel <= 0 || (bits_per_pixel % 8) != 0) {
        return -1;
    }
    row_bytes = (size_t)expected->width * (size_t)(bits_per_pixel / 8);
    for (y = 0; y < expected->height; y++) {
        const uint8_t *erow = expected->data + (size_t)y * expected->stride;
        const uint8_t *grow = got->data + (size_t)y * got->stride;
        for (i = 0; i < row_bytes; i++) {
            int diff = (int)erow[i] - (int)grow[i];
            if (diff < 0) {
                diff = -diff;
            }
            if (diff > max_diff) {
                max_diff = diff;
            }
        }
    }
    return max_diff;
}

static const char *requested_label(fc_device_backend_t requested)
{
    return requested == FC_DEVICE_VULKAN ? "VULKAN" : "CPU";
}

/* Record the backend that actually ran, print the per-case summary line,
 * and check the result against the plain-API reference under the rule
 * for that backend: bitwise when the CPU ran, +-2 per channel otherwise. */
static void verify_result(const char *op_name, fc_device_backend_t requested,
                          fc_device_backend_t backend_used, const fc_image_t *expected,
                          const fc_image_t *got, const char *detail)
{
    char label[256];
    int diff = max_channel_diff(expected, got);

    if (backend_used == FC_DEVICE_VULKAN) {
        g_saw_vulkan_used = 1;
    } else if (backend_used == FC_DEVICE_CPU) {
        g_saw_cpu_used = 1;
    }

    /* Per-case summary line for CI logs. The requested backend comes
     * first, then the backend that actually ran and the drift from the
     * CPU reference (maxdiff=-1 means the metadata did not match). */
    printf("%s %s backend_used=%s maxdiff=%d %s\n", requested_label(requested), op_name,
           fc_device_backend_name(backend_used), diff, detail);

    snprintf(label, sizeof(label), "%s %s %s: dimensions and format match plain API",
             requested_label(requested), op_name, detail);
    check(expected != NULL && got != NULL && expected->width == got->width &&
              expected->height == got->height && expected->format == got->format,
          label);

    if (backend_used == FC_DEVICE_CPU) {
        snprintf(label, sizeof(label), "%s %s %s: CPU fallback is bitwise identical",
                 requested_label(requested), op_name, detail);
        check(raw_equal(got, expected), label);
    } else if (backend_used == FC_DEVICE_VULKAN) {
        snprintf(label, sizeof(label), "%s %s %s: max per-channel diff <= %d (got %d)",
                 requested_label(requested), op_name, detail, kMaxGpuDiff, diff);
        check(diff >= 0 && diff <= kMaxGpuDiff, label);
    } else {
        snprintf(label, sizeof(label), "%s %s %s: backend_used is CPU or Vulkan (got %s)",
                 requested_label(requested), op_name, detail,
                 fc_device_backend_name(backend_used));
        check(0, label);
    }

    if (requested == FC_DEVICE_CPU) {
        snprintf(label, sizeof(label), "%s %s %s: CPU request reports backend_used=cpu",
                 requested_label(requested), op_name, detail);
        check(backend_used == FC_DEVICE_CPU, label);
    }
}

static void run_resize_cases(const pattern_t *pattern, const fc_image_t *src)
{
    static const fc_device_backend_t requested_backends[] = {FC_DEVICE_CPU, FC_DEVICE_VULKAN};
    /* Fixed sizes, plus the same-size case appended per pattern below. */
    static const uint32_t fixed_sizes[][2] = {{13u, 9u}, {64u, 48u}, {1u, 1u}};
    size_t s;
    size_t b;

    for (s = 0; s <= sizeof(fixed_sizes) / sizeof(fixed_sizes[0]); s++) {
        uint32_t dst_w = s < sizeof(fixed_sizes) / sizeof(fixed_sizes[0]) ? fixed_sizes[s][0]
                                                                          : pattern->width;
        uint32_t dst_h = s < sizeof(fixed_sizes) / sizeof(fixed_sizes[0]) ? fixed_sizes[s][1]
                                                                          : pattern->height;
        for (b = 0; b < sizeof(requested_backends) / sizeof(requested_backends[0]); b++) {
            fc_device_backend_t requested = requested_backends[b];
            char detail[128];
            char label[256];
            fc_image_t *expected = NULL;
            fc_image_t *got = NULL;
            fc_device_backend_t used = kUnknownBackend;
            fc_status_t status;

            snprintf(detail, sizeof(detail), "src=%s dst=%ux%u", pattern->name,
                     (unsigned)dst_w, (unsigned)dst_h);

            status = fc_image_resize(src, dst_w, dst_h, FC_RESIZE_BILINEAR, &expected);
            snprintf(label, sizeof(label), "%s resize %s: plain bilinear resize succeeds",
                     requested_label(requested), detail);
            check(status == FC_OK && expected != NULL, label);
            if (status != FC_OK || expected == NULL) {
                fc_image_destroy(expected);
                continue;
            }

            status = fc_accel_resize(src, dst_w, dst_h, FC_RESIZE_BILINEAR, requested, &got,
                                     &used);
            snprintf(label, sizeof(label), "%s resize %s: accel resize succeeds",
                     requested_label(requested), detail);
            check(status == FC_OK && got != NULL, label);
            if (status == FC_OK && got != NULL) {
                verify_result("resize", requested, used, expected, got, detail);
            }

            fc_image_destroy(expected);
            fc_image_destroy(got);
        }
    }
}

static void run_blur_cases(const pattern_t *pattern, const fc_image_t *src)
{
    static const fc_device_backend_t requested_backends[] = {FC_DEVICE_CPU, FC_DEVICE_VULKAN};
    /* Radius 0 is the plain-API clone case. */
    static const uint32_t radii[] = {0u, 1u, 3u};
    size_t r;
    size_t b;

    for (r = 0; r < sizeof(radii) / sizeof(radii[0]); r++) {
        for (b = 0; b < sizeof(requested_backends) / sizeof(requested_backends[0]); b++) {
            fc_device_backend_t requested = requested_backends[b];
            char detail[128];
            char label[256];
            fc_image_t *expected = NULL;
            fc_image_t *got = NULL;
            fc_device_backend_t used = kUnknownBackend;
            fc_status_t status;

            snprintf(detail, sizeof(detail), "src=%s radius=%u", pattern->name,
                     (unsigned)radii[r]);

            status = fc_image_box_blur(src, radii[r], &expected);
            snprintf(label, sizeof(label), "%s box_blur %s: plain box blur succeeds",
                     requested_label(requested), detail);
            check(status == FC_OK && expected != NULL, label);
            if (status != FC_OK || expected == NULL) {
                fc_image_destroy(expected);
                continue;
            }

            status = fc_accel_box_blur(src, radii[r], requested, &got, &used);
            snprintf(label, sizeof(label), "%s box_blur %s: accel box blur succeeds",
                     requested_label(requested), detail);
            check(status == FC_OK && got != NULL, label);
            if (status == FC_OK && got != NULL) {
                verify_result("box_blur", requested, used, expected, got, detail);
            }

            fc_image_destroy(expected);
            fc_image_destroy(got);
        }
    }
}

/* One error case: the accel call must return the same code as the plain
 * API for the same arguments, leave *out NULL, and leave *backend_used
 * unchanged, per the fc_accel.h contract. */
static void check_error_case(const char *label, fc_status_t plain_status, fc_status_t accel_status,
                             const fc_image_t *out, fc_device_backend_t used)
{
    char text[320];

    snprintf(text, sizeof(text), "%s: error code matches plain API", label);
    check(accel_status != FC_OK && accel_status == plain_status, text);
    snprintf(text, sizeof(text), "%s: *out is NULL on error", label);
    check(out == NULL, text);
    snprintf(text, sizeof(text), "%s: backend_used unchanged on error", label);
    check(used == FC_DEVICE_VAAPI, text);
}

static void run_error_cases(const fc_image_t *src)
{
    static const fc_device_backend_t requested_backends[] = {FC_DEVICE_CPU, FC_DEVICE_VULKAN};
    size_t b;

    for (b = 0; b < sizeof(requested_backends) / sizeof(requested_backends[0]); b++) {
        fc_device_backend_t requested = requested_backends[b];
        const char *who = requested_label(requested);
        char label[192];
        fc_image_t *out = NULL;
        fc_device_backend_t used = FC_DEVICE_VAAPI;
        fc_status_t plain_status;
        fc_status_t accel_status;

        out = kSentinel;
        plain_status = fc_image_resize(NULL, 13u, 9u, FC_RESIZE_BILINEAR, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status =
            fc_accel_resize(NULL, 13u, 9u, FC_RESIZE_BILINEAR, requested, &out, &used);
        snprintf(label, sizeof(label), "%s resize NULL src", who);
        check_error_case(label, plain_status, accel_status, out, used);

        out = kSentinel;
        plain_status = fc_image_resize(src, 0u, 9u, FC_RESIZE_BILINEAR, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status =
            fc_accel_resize(src, 0u, 9u, FC_RESIZE_BILINEAR, requested, &out, &used);
        snprintf(label, sizeof(label), "%s resize zero width", who);
        check_error_case(label, plain_status, accel_status, out, used);

        out = kSentinel;
        plain_status = fc_image_resize(src, 13u, 0u, FC_RESIZE_BILINEAR, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status =
            fc_accel_resize(src, 13u, 0u, FC_RESIZE_BILINEAR, requested, &out, &used);
        snprintf(label, sizeof(label), "%s resize zero height", who);
        check_error_case(label, plain_status, accel_status, out, used);

        out = kSentinel;
        plain_status = fc_image_box_blur(NULL, 2u, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status = fc_accel_box_blur(NULL, 2u, requested, &out, &used);
        snprintf(label, sizeof(label), "%s box_blur NULL src", who);
        check_error_case(label, plain_status, accel_status, out, used);
    }
}

/* ---- Wave 7 deep validation (appended cases; see
 * docs/GPU_VULKAN_KERNELS.md, "Wave 7 deep validation"). Exposure is
 * through the fc_accel_* public API only. Expected dispatch, read from
 * src/gpu/fc_vulkan_compute.c and src/gpu/fc_accel.c: the Vulkan entry
 * accepts bilinear (support <= 32) and bicubic (support <= 16), blur
 * radius 1..8 (radius 0 -> FC_ERR_UNSUPPORTED), converts every other
 * valid input format to RGBA32 internally via fc_image_convert, and
 * returns FC_ERR_UNSUPPORTED past the caps, which fc_accel_* turns
 * into the CPU fallback. Cases therefore assert disjunctively
 * (backend_used == CPU -> bitwise, == Vulkan -> maxdiff <= 2, via
 * verify_result) except over-cap / radius-0 cases, which must report
 * CPU in every build/host configuration. Sizes stay <= 256x256 so the
 * lavapipe run stays bounded. */

static int g_wave7_cases = 0;
static int g_wave7_cpu_used = 0;
static int g_wave7_vulkan_used = 0;
static int g_wave7_maxdiff_vulkan = 0;
static int g_wave7_maxdiff_cpu = 0;

static void wave7_verify_result(const char *op_name, fc_device_backend_t backend_used,
                                const fc_image_t *expected, const fc_image_t *got,
                                const char *detail, int expect_cpu)
{
    char label[320];
    int diff = max_channel_diff(expected, got);

    g_wave7_cases++;
    if (backend_used == FC_DEVICE_VULKAN) {
        g_wave7_vulkan_used++;
        if (diff > g_wave7_maxdiff_vulkan) {
            g_wave7_maxdiff_vulkan = diff;
        }
    } else if (backend_used == FC_DEVICE_CPU) {
        g_wave7_cpu_used++;
        if (diff > g_wave7_maxdiff_cpu) {
            g_wave7_maxdiff_cpu = diff;
        }
    }
    verify_result(op_name, FC_DEVICE_VULKAN, backend_used, expected, got, detail);
    if (expect_cpu) {
        snprintf(label, sizeof(label), "wave7 %s: over-cap reports backend_used=cpu (got %s)",
                 detail, fc_device_backend_name(backend_used));
        check(backend_used == FC_DEVICE_CPU, label);
    } else {
        snprintf(label, sizeof(label),
                 "wave7 %s: backend_used is vulkan-or-cpu (got %s)", detail,
                 fc_device_backend_name(backend_used));
        check(backend_used == FC_DEVICE_VULKAN || backend_used == FC_DEVICE_CPU, label);
    }
}

typedef fc_image_t *(*wave7_make_fn)(uint32_t width, uint32_t height);

static fc_image_t *wave7_make_gradient_rgba(uint32_t width, uint32_t height)
{
    fc_image_t *image = NULL;
    uint32_t x;
    uint32_t y;

    if (fc_image_create(width, height, FC_PIXFMT_RGBA32, &image) != FC_OK || image == NULL) {
        fc_image_destroy(image);
        return NULL;
    }
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            if (fc_image_set_pixel(image, x, y, pattern_pixel(x, y)) != FC_OK) {
                fc_image_destroy(image);
                return NULL;
            }
        }
    }
    return image;
}

static fc_image_t *wave7_make_checker_rgb24(uint32_t width, uint32_t height)
{
    fc_image_t *image = NULL;
    uint32_t x;
    uint32_t y;

    if (fc_image_create(width, height, FC_PIXFMT_RGB24, &image) != FC_OK || image == NULL ||
        image->data == NULL) {
        fc_image_destroy(image);
        return NULL;
    }
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            uint8_t *px = image->data + (size_t)y * image->stride + (size_t)x * 3u;
            int light = (int)(((x / 8u) + (y / 8u)) & 1u);
            px[0] = (uint8_t)(light ? 235 : 25);
            px[1] = (uint8_t)(light ? 45 : 55);
            px[2] = (uint8_t)(light ? 75 : 205);
        }
    }
    return image;
}

static fc_image_t *wave7_make_generic(uint32_t width, uint32_t height, fc_pixel_format_t format)
{
    fc_image_t *image = NULL;
    uint32_t x;
    uint32_t y;
    int bpp = fc_image_bits_per_pixel(format) / 8;

    if (bpp <= 0) {
        return NULL;
    }
    if (fc_image_create(width, height, format, &image) != FC_OK || image == NULL ||
        image->data == NULL) {
        fc_image_destroy(image);
        return NULL;
    }
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            uint8_t *px = image->data + (size_t)y * image->stride + (size_t)x * (size_t)bpp;
            int c;
            for (c = 0; c < bpp; c++) {
                px[c] = (uint8_t)((x * 37u + y * 61u + (uint32_t)c * 101u + 13u) & 0xffu);
            }
        }
    }
    return image;
}

typedef struct {
    const char *name;
    wave7_make_fn make;
} wave7_pattern_entry_t;

typedef struct {
    const char *label;
    uint32_t sw;
    uint32_t sh;
    uint32_t dw;
    uint32_t dh;
} wave7_size_t;

typedef struct {
    const char *name;
    fc_resize_filter_t filter;
    double max_support;
} wave7_filter_entry_t;

static void run_wave7_resize_cases(void)
{
    static const wave7_pattern_entry_t patterns[] = {
        {"gradientRGBA", wave7_make_gradient_rgba},
        {"checkerRGB24", wave7_make_checker_rgb24},
    };
    static const wave7_size_t sizes[] = {
        {"1x1->1x1", 1u, 1u, 1u, 1u},       {"1x1->7x5", 1u, 1u, 7u, 5u},
        {"7x5->1x1", 7u, 5u, 1u, 1u},       {"255x3->3x255", 255u, 3u, 3u, 255u},
        {"256x256->255x255", 256u, 256u, 255u, 255u},
        {"64x64->63x65", 64u, 64u, 63u, 65u},
    };
    static const wave7_filter_entry_t filters[] = {
        {"bilinear", FC_RESIZE_BILINEAR, 32.0},
        {"bicubic", FC_RESIZE_BICUBIC, 16.0},
    };
    size_t p;
    size_t s;
    size_t f;

    for (p = 0; p < sizeof(patterns) / sizeof(patterns[0]); p++) {
        for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            fc_image_t *src = patterns[p].make(sizes[s].sw, sizes[s].sh);
            char label[256];

            snprintf(label, sizeof(label), "wave7 create %s %ux%u source", patterns[p].name,
                     (unsigned)sizes[s].sw, (unsigned)sizes[s].sh);
            check(src != NULL, label);
            if (src == NULL) {
                continue;
            }
            for (f = 0; f < sizeof(filters) / sizeof(filters[0]); f++) {
                fc_image_t *expected = NULL;
                fc_image_t *got = NULL;
                fc_device_backend_t used = kUnknownBackend;
                fc_status_t plain_status;
                fc_status_t accel_status;
                char detail[192];
                double scale_x = (double)sizes[s].sw / (double)sizes[s].dw;
                double scale_y = (double)sizes[s].sh / (double)sizes[s].dh;
                int expect_cpu;

                if (scale_x < 1.0) {
                    scale_x = 1.0;
                }
                if (scale_y < 1.0) {
                    scale_y = 1.0;
                }
                expect_cpu = scale_x > filters[f].max_support || scale_y > filters[f].max_support;

                snprintf(detail, sizeof(detail), "wave7 resize src=%s %s filter=%s expect=%s",
                         patterns[p].name, sizes[s].label, filters[f].name,
                         expect_cpu ? "cpu" : "vulkan-or-cpu");

                plain_status =
                    fc_image_resize(src, sizes[s].dw, sizes[s].dh, filters[f].filter, &expected);
                snprintf(label, sizeof(label), "VULKAN resize %s: plain resize succeeds", detail);
                check(plain_status == FC_OK && expected != NULL, label);
                if (plain_status != FC_OK || expected == NULL) {
                    fc_image_destroy(expected);
                    continue;
                }
                accel_status = fc_accel_resize(src, sizes[s].dw, sizes[s].dh, filters[f].filter,
                                               FC_DEVICE_VULKAN, &got, &used);
                snprintf(label, sizeof(label), "VULKAN resize %s: accel resize succeeds", detail);
                check(accel_status == FC_OK && got != NULL, label);
                if (accel_status == FC_OK && got != NULL) {
                    wave7_verify_result("resize", used, expected, got, detail, expect_cpu);
                }
                fc_image_destroy(expected);
                fc_image_destroy(got);
            }
            fc_image_destroy(src);
        }
    }
}

static void run_wave7_blur_cases(void)
{
    static const uint32_t radii[] = {0u, 1u, 8u};
    fc_image_t *src = wave7_make_gradient_rgba(100u, 100u);
    size_t r;

    check(src != NULL, "wave7 create gradientRGBA 100x100 blur source");
    if (src == NULL) {
        return;
    }
    for (r = 0; r < sizeof(radii) / sizeof(radii[0]); r++) {
        fc_image_t *expected = NULL;
        fc_image_t *got = NULL;
        fc_device_backend_t used = kUnknownBackend;
        fc_status_t plain_status;
        fc_status_t accel_status;
        char detail[160];
        char label[256];
        int expect_cpu = radii[r] == 0u;

        snprintf(detail, sizeof(detail),
                 "wave7 box_blur src=gradientRGBA 100x100 radius=%u expect=%s",
                 (unsigned)radii[r], expect_cpu ? "cpu" : "vulkan-or-cpu");
        plain_status = fc_image_box_blur(src, radii[r], &expected);
        snprintf(label, sizeof(label), "VULKAN box_blur %s: plain blur succeeds", detail);
        check(plain_status == FC_OK && expected != NULL, label);
        if (plain_status != FC_OK || expected == NULL) {
            fc_image_destroy(expected);
            continue;
        }
        accel_status = fc_accel_box_blur(src, radii[r], FC_DEVICE_VULKAN, &got, &used);
        snprintf(label, sizeof(label), "VULKAN box_blur %s: accel blur succeeds", detail);
        check(accel_status == FC_OK && got != NULL, label);
        if (accel_status == FC_OK && got != NULL) {
            wave7_verify_result("box_blur", used, expected, got, detail, expect_cpu);
        }
        fc_image_destroy(expected);
        fc_image_destroy(got);
    }
    fc_image_destroy(src);
}

static void run_wave7_format_cases(void)
{
    static const struct {
        const char *label;
        fc_pixel_format_t format;
    } formats[] = {
        {"GRAY8", FC_PIXFMT_GRAY8},
        {"RGB24", FC_PIXFMT_RGB24},
        {"BGRA32", FC_PIXFMT_BGRA32},
        {"GRAY_ALPHA8", FC_PIXFMT_GRAY_ALPHA8},
    };
    size_t f;

    for (f = 0; f < sizeof(formats) / sizeof(formats[0]); f++) {
        fc_image_t *src = wave7_make_generic(31u, 17u, formats[f].format);
        fc_image_t *expected = NULL;
        fc_image_t *got = NULL;
        fc_device_backend_t used = kUnknownBackend;
        fc_status_t plain_status;
        fc_status_t accel_status;
        char detail[160];
        char label[256];

        check(src != NULL, "wave7 create format-sweep source");
        if (src == NULL) {
            continue;
        }
        snprintf(detail, sizeof(detail),
                 "wave7 resize src=%s 31x17->13x9 filter=bilinear expect=vulkan-or-cpu",
                 formats[f].label);
        plain_status = fc_image_resize(src, 13u, 9u, FC_RESIZE_BILINEAR, &expected);
        snprintf(label, sizeof(label), "VULKAN resize %s: plain resize succeeds", detail);
        check(plain_status == FC_OK && expected != NULL, label);
        if (plain_status == FC_OK && expected != NULL) {
            accel_status = fc_accel_resize(src, 13u, 9u, FC_RESIZE_BILINEAR, FC_DEVICE_VULKAN,
                                           &got, &used);
            snprintf(label, sizeof(label), "VULKAN resize %s: accel resize succeeds", detail);
            check(accel_status == FC_OK && got != NULL, label);
            if (accel_status == FC_OK && got != NULL) {
                wave7_verify_result("resize", used, expected, got, detail, 0);
            }
        }
        fc_image_destroy(expected);
        fc_image_destroy(got);
        expected = NULL;
        got = NULL;

        snprintf(detail, sizeof(detail),
                 "wave7 box_blur src=%s 31x17 radius=2 expect=vulkan-or-cpu", formats[f].label);
        plain_status = fc_image_box_blur(src, 2u, &expected);
        snprintf(label, sizeof(label), "VULKAN box_blur %s: plain blur succeeds", detail);
        check(plain_status == FC_OK && expected != NULL, label);
        if (plain_status == FC_OK && expected != NULL) {
            used = kUnknownBackend;
            accel_status = fc_accel_box_blur(src, 2u, FC_DEVICE_VULKAN, &got, &used);
            snprintf(label, sizeof(label), "VULKAN box_blur %s: accel blur succeeds", detail);
            check(accel_status == FC_OK && got != NULL, label);
            if (accel_status == FC_OK && got != NULL) {
                wave7_verify_result("box_blur", used, expected, got, detail, 0);
            }
        }
        fc_image_destroy(expected);
        fc_image_destroy(got);
        fc_image_destroy(src);
    }
}

static void run_wave7_error_cases(const fc_image_t *src)
{
    static const fc_device_backend_t requested_backends[] = {FC_DEVICE_CPU, FC_DEVICE_VULKAN};
    size_t b;

    for (b = 0; b < sizeof(requested_backends) / sizeof(requested_backends[0]); b++) {
        fc_device_backend_t requested = requested_backends[b];
        const char *who = requested_label(requested);
        char label[192];
        fc_image_t *out = NULL;
        fc_device_backend_t used = FC_DEVICE_VAAPI;
        fc_status_t plain_status;
        fc_status_t accel_status;

        out = kSentinel;
        plain_status = fc_image_resize(src, 13u, 9u, (fc_resize_filter_t)99, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status = fc_accel_resize(src, 13u, 9u, (fc_resize_filter_t)99, requested, &out,
                                       &used);
        snprintf(label, sizeof(label), "%s wave7 resize invalid filter 99", who);
        check_error_case(label, plain_status, accel_status, out, used);
        if (out != NULL && out != kSentinel) {
            fc_image_destroy(out);
        }

        out = kSentinel;
        plain_status = fc_image_resize(NULL, 13u, 9u, FC_RESIZE_BICUBIC, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status =
            fc_accel_resize(NULL, 13u, 9u, FC_RESIZE_BICUBIC, requested, &out, &used);
        snprintf(label, sizeof(label), "%s wave7 resize NULL src bicubic", who);
        check_error_case(label, plain_status, accel_status, out, used);
        if (out != NULL && out != kSentinel) {
            fc_image_destroy(out);
        }

        out = kSentinel;
        plain_status = fc_image_resize(src, 0u, 9u, FC_RESIZE_BICUBIC, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status =
            fc_accel_resize(src, 0u, 9u, FC_RESIZE_BICUBIC, requested, &out, &used);
        snprintf(label, sizeof(label), "%s wave7 resize zero width bicubic", who);
        check_error_case(label, plain_status, accel_status, out, used);
        if (out != NULL && out != kSentinel) {
            fc_image_destroy(out);
        }

        out = kSentinel;
        plain_status = fc_image_resize(src, 13u, 0u, FC_RESIZE_BICUBIC, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status =
            fc_accel_resize(src, 13u, 0u, FC_RESIZE_BICUBIC, requested, &out, &used);
        snprintf(label, sizeof(label), "%s wave7 resize zero height bicubic", who);
        check_error_case(label, plain_status, accel_status, out, used);
        if (out != NULL && out != kSentinel) {
            fc_image_destroy(out);
        }

        out = kSentinel;
        plain_status = fc_image_box_blur(NULL, 8u, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status = fc_accel_box_blur(NULL, 8u, requested, &out, &used);
        snprintf(label, sizeof(label), "%s wave7 box_blur NULL src radius=8", who);
        check_error_case(label, plain_status, accel_status, out, used);
        if (out != NULL && out != kSentinel) {
            fc_image_destroy(out);
        }
    }
}

static void run_wave7_cases(void)
{
    fc_image_t *src = NULL;

    printf("\n== WAVE7 deep validation ==\n");
    run_wave7_resize_cases();
    run_wave7_blur_cases();
    run_wave7_format_cases();
    check(fc_image_create(8u, 8u, FC_PIXFMT_RGBA32, &src) == FC_OK && src != NULL,
          "wave7 create source for error cases");
    if (src != NULL) {
        run_wave7_error_cases(src);
        fc_image_destroy(src);
    }
    printf("WAVE7-SUMMARY cases=%d cpu_used=%d vulkan_used=%d maxdiff_vulkan=%d "
           "maxdiff_cpu=%d\n",
           g_wave7_cases, g_wave7_cpu_used, g_wave7_vulkan_used, g_wave7_maxdiff_vulkan,
           g_wave7_maxdiff_cpu);
}

/* ---- Wave 10 test expansion (compile-only this wave; see
 * docs/GPU_VULKAN_KERNELS.md, "Wave 10 test expansion"). Bicubic is
 * implemented in the Vulkan entry (wave 6 kernels, caps in
 * src/gpu/fc_vulkan_compute.c: bilinear support <= 32, bicubic
 * support <= 16, blur radius 1..8). These cases pin the bicubic
 * bands wave 7 left loose, odd sizes and 1xN / Nx1 strips, the two
 * converted formats GRAY_ALPHA8 and BGRA32, and the blur radius 9
 * and radius 0 boundary. Assertions mirror wave 7: backend_used CPU
 * means bitwise, Vulkan means maxdiff <= 2 (both via verify_result),
 * except over-cap and radius-0 cases which must report CPU in every
 * build. In-cap cases stay disjunctive so the GPU-OFF build passes.
 * Runs before the thread-pool shutdown and leak check in main. */

static int g_wave10_cases = 0;
static int g_wave10_cpu_used = 0;
static int g_wave10_vulkan_used = 0;
static int g_wave10_maxdiff_vulkan = 0;
static int g_wave10_maxdiff_cpu = 0;

static void wave10_verify_result(const char *op_name, fc_device_backend_t backend_used,
                                 const fc_image_t *expected, const fc_image_t *got,
                                 const char *detail, int expect_cpu)
{
    char label[320];
    int diff = max_channel_diff(expected, got);

    g_wave10_cases++;
    if (backend_used == FC_DEVICE_VULKAN) {
        g_wave10_vulkan_used++;
        if (diff > g_wave10_maxdiff_vulkan) {
            g_wave10_maxdiff_vulkan = diff;
        }
    } else if (backend_used == FC_DEVICE_CPU) {
        g_wave10_cpu_used++;
        if (diff > g_wave10_maxdiff_cpu) {
            g_wave10_maxdiff_cpu = diff;
        }
    }
    verify_result(op_name, FC_DEVICE_VULKAN, backend_used, expected, got, detail);
    if (expect_cpu) {
        snprintf(label, sizeof(label), "wave10 %s: over-cap reports backend_used=cpu (got %s)",
                 detail, fc_device_backend_name(backend_used));
        check(backend_used == FC_DEVICE_CPU, label);
    } else {
        snprintf(label, sizeof(label),
                 "wave10 %s: backend_used is vulkan-or-cpu (got %s)", detail,
                 fc_device_backend_name(backend_used));
        check(backend_used == FC_DEVICE_VULKAN || backend_used == FC_DEVICE_CPU, label);
    }
}

static void wave10_check_resize(const fc_image_t *src, uint32_t dw, uint32_t dh,
                                fc_resize_filter_t filter, const char *detail, int expect_cpu)
{
    fc_image_t *expected = NULL;
    fc_image_t *got = NULL;
    fc_device_backend_t used = kUnknownBackend;
    fc_status_t plain_status;
    fc_status_t accel_status;
    char label[256];

    plain_status = fc_image_resize(src, dw, dh, filter, &expected);
    snprintf(label, sizeof(label), "VULKAN resize %s: plain resize succeeds", detail);
    check(plain_status == FC_OK && expected != NULL, label);
    if (plain_status != FC_OK || expected == NULL) {
        fc_image_destroy(expected);
        return;
    }
    accel_status = fc_accel_resize(src, dw, dh, filter, FC_DEVICE_VULKAN, &got, &used);
    snprintf(label, sizeof(label), "VULKAN resize %s: accel resize succeeds", detail);
    check(accel_status == FC_OK && got != NULL, label);
    if (accel_status == FC_OK && got != NULL) {
        wave10_verify_result("resize", used, expected, got, detail, expect_cpu);
    }
    fc_image_destroy(expected);
    fc_image_destroy(got);
}

static void wave10_check_blur(const fc_image_t *src, uint32_t radius, const char *detail,
                              int expect_cpu)
{
    fc_image_t *expected = NULL;
    fc_image_t *got = NULL;
    fc_device_backend_t used = kUnknownBackend;
    fc_status_t plain_status;
    fc_status_t accel_status;
    char label[256];

    plain_status = fc_image_box_blur(src, radius, &expected);
    snprintf(label, sizeof(label), "VULKAN box_blur %s: plain blur succeeds", detail);
    check(plain_status == FC_OK && expected != NULL, label);
    if (plain_status != FC_OK || expected == NULL) {
        fc_image_destroy(expected);
        return;
    }
    accel_status = fc_accel_box_blur(src, radius, FC_DEVICE_VULKAN, &got, &used);
    snprintf(label, sizeof(label), "VULKAN box_blur %s: accel blur succeeds", detail);
    check(accel_status == FC_OK && got != NULL, label);
    if (accel_status == FC_OK && got != NULL) {
        wave10_verify_result("box_blur", used, expected, got, detail, expect_cpu);
    }
    fc_image_destroy(expected);
    fc_image_destroy(got);
}

static void run_wave10_error_cases(const fc_image_t *src)
{
    static const fc_device_backend_t requested_backends[] = {FC_DEVICE_CPU, FC_DEVICE_VULKAN};
    size_t b;

    for (b = 0; b < sizeof(requested_backends) / sizeof(requested_backends[0]); b++) {
        fc_device_backend_t requested = requested_backends[b];
        char label[192];
        fc_image_t *out = kSentinel;
        fc_device_backend_t used = FC_DEVICE_VAAPI;
        fc_status_t plain_status;
        fc_status_t accel_status;

        plain_status = fc_image_resize(src, 13u, 9u, (fc_resize_filter_t)99, &out);
        out = kSentinel;
        used = FC_DEVICE_VAAPI;
        accel_status = fc_accel_resize(src, 13u, 9u, (fc_resize_filter_t)99, requested, &out,
                                       &used);
        snprintf(label, sizeof(label), "%s wave10 resize invalid filter 99",
                 requested_label(requested));
        check_error_case(label, plain_status, accel_status, out, used);
        if (out != NULL && out != kSentinel) {
            fc_image_destroy(out);
        }
    }
}

static void run_wave10_cases(void)
{
    fc_image_t *down4_src = wave7_make_gradient_rgba(128u, 128u);
    fc_image_t *small_src = wave7_make_gradient_rgba(32u, 32u);
    fc_image_t *odd_src = wave7_make_gradient_rgba(63u, 65u);
    fc_image_t *strip_h = wave7_make_gradient_rgba(64u, 1u);
    fc_image_t *strip_v = wave7_make_gradient_rgba(1u, 64u);
    fc_image_t *gray_alpha_src = wave7_make_generic(31u, 17u, FC_PIXFMT_GRAY_ALPHA8);
    fc_image_t *bgra_src = wave7_make_generic(31u, 17u, FC_PIXFMT_BGRA32);
    fc_image_t *err_src = NULL;

    printf("\n== WAVE10 test expansion ==\n");
    check(down4_src != NULL, "wave10 create gradientRGBA 128x128 bicubic source");
    check(small_src != NULL, "wave10 create gradientRGBA 32x32 source");
    check(odd_src != NULL, "wave10 create gradientRGBA 63x65 source");
    check(strip_h != NULL, "wave10 create gradientRGBA 64x1 strip source");
    check(strip_v != NULL, "wave10 create gradientRGBA 1x64 strip source");
    check(gray_alpha_src != NULL, "wave10 create GRAY_ALPHA8 31x17 source");
    check(bgra_src != NULL, "wave10 create BGRA32 31x17 source");

    if (down4_src != NULL) {
        /* 4x downscale: support 4 <= 16, Vulkan expected when present. */
        wave10_check_resize(down4_src, 32u, 32u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=gradientRGBA 128x128->32x32 filter=bicubic "
                            "support=4 expect=vulkan-or-cpu",
                            0);
        /* 32x downscale: support 32 > 16 bicubic cap, CPU in every build. */
        wave10_check_resize(down4_src, 4u, 4u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=gradientRGBA 128x128->4x4 filter=bicubic "
                            "support=32 expect=cpu",
                            1);
    }
    if (small_src != NULL) {
        /* 0.5x upscale: scale 0.5, support max(0.5, 1) = 1. */
        wave10_check_resize(small_src, 64u, 64u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=gradientRGBA 32x32->64x64 filter=bicubic "
                            "support=1 expect=vulkan-or-cpu",
                            0);
        /* Radius 9 is over the Vulkan cap of 8. CPU fallback must succeed. */
        wave10_check_blur(small_src, 9u,
                          "wave10 box_blur src=gradientRGBA 32x32 radius=9 expect=cpu", 1);
        /* Radius 0 is the plain-API clone case. CPU in every build. */
        wave10_check_blur(small_src, 0u,
                          "wave10 box_blur src=gradientRGBA 32x32 radius=0 expect=cpu", 1);
    }
    if (odd_src != NULL) {
        wave10_check_resize(odd_src, 64u, 64u, FC_RESIZE_BILINEAR,
                            "wave10 resize src=gradientRGBA 63x65->64x64 filter=bilinear "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_resize(odd_src, 64u, 64u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=gradientRGBA 63x65->64x64 filter=bicubic "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_blur(odd_src, 3u,
                          "wave10 box_blur src=gradientRGBA 63x65 radius=3 "
                          "expect=vulkan-or-cpu",
                          0);
    }
    if (strip_v != NULL) {
        wave10_check_resize(strip_v, 16u, 32u, FC_RESIZE_BILINEAR,
                            "wave10 resize src=gradientRGBA 1x64->16x32 filter=bilinear "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_resize(strip_v, 16u, 32u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=gradientRGBA 1x64->16x32 filter=bicubic "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_blur(strip_v, 2u,
                          "wave10 box_blur src=gradientRGBA 1x64 radius=2 expect=vulkan-or-cpu",
                          0);
    }
    if (strip_h != NULL) {
        wave10_check_resize(strip_h, 32u, 16u, FC_RESIZE_BILINEAR,
                            "wave10 resize src=gradientRGBA 64x1->32x16 filter=bilinear "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_resize(strip_h, 32u, 16u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=gradientRGBA 64x1->32x16 filter=bicubic "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_blur(strip_h, 2u,
                          "wave10 box_blur src=gradientRGBA 64x1 radius=2 expect=vulkan-or-cpu",
                          0);
    }
    if (gray_alpha_src != NULL) {
        wave10_check_resize(gray_alpha_src, 13u, 9u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=GRAY_ALPHA8 31x17->13x9 filter=bicubic "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_blur(gray_alpha_src, 2u,
                          "wave10 box_blur src=GRAY_ALPHA8 31x17 radius=2 expect=vulkan-or-cpu",
                          0);
    }
    if (bgra_src != NULL) {
        wave10_check_resize(bgra_src, 13u, 9u, FC_RESIZE_BICUBIC,
                            "wave10 resize src=BGRA32 31x17->13x9 filter=bicubic "
                            "expect=vulkan-or-cpu",
                            0);
        wave10_check_blur(bgra_src, 2u,
                          "wave10 box_blur src=BGRA32 31x17 radius=2 expect=vulkan-or-cpu",
                          0);
    }

    check(fc_image_create(8u, 8u, FC_PIXFMT_RGBA32, &err_src) == FC_OK && err_src != NULL,
          "wave10 create source for error cases");
    if (err_src != NULL) {
        run_wave10_error_cases(err_src);
        fc_image_destroy(err_src);
    }

    fc_image_destroy(down4_src);
    fc_image_destroy(small_src);
    fc_image_destroy(odd_src);
    fc_image_destroy(strip_h);
    fc_image_destroy(strip_v);
    fc_image_destroy(gray_alpha_src);
    fc_image_destroy(bgra_src);
    printf("WAVE10-SUMMARY cases=%d cpu_used=%d vulkan_used=%d maxdiff_vulkan=%d "
           "maxdiff_cpu=%d\n",
           g_wave10_cases, g_wave10_cpu_used, g_wave10_vulkan_used, g_wave10_maxdiff_vulkan,
           g_wave10_maxdiff_cpu);
}

int main(void)
{
    static const pattern_t patterns[] = {
        {"gradient", PATTERN_GRADIENT_RGBA, 31u, 17u, FC_PIXFMT_RGBA32},
        {"uniform", PATTERN_UNIFORM_GRAY, 16u, 16u, FC_PIXFMT_GRAY8},
        {"impulse", PATTERN_IMPULSE_RGB, 9u, 9u, FC_PIXFMT_RGB24},
    };
    fc_mem_stats_t baseline;
    fc_mem_stats_t now;
    size_t p;

    fc_mem_get_stats(&baseline);

    /* Enumeration sanity. CPU must be present and the total count must
     * be 8. Vulkan availability is reported but not asserted: CI hosts
     * differ (no GPU build, no Vulkan loader, no device). Consistency
     * is asserted at the end instead: if any op reports it ran on
     * Vulkan, the Vulkan entry must say available. */
    {
        fc_device_info_t devices[8];
        size_t count = 0;
        size_t i;
        int cpu_found = 0;
        int cpu_available = 0;

        check(fc_device_enumerate(devices, 8, &count) == FC_OK, "enumerate returns FC_OK");
        check(count == 8, "enumerate reports total count 8");
        for (i = 0; i < count && i < 8; i++) {
            if (devices[i].backend == FC_DEVICE_CPU) {
                cpu_found = 1;
                cpu_available = devices[i].available != 0;
            } else if (devices[i].backend == FC_DEVICE_VULKAN) {
                g_vulkan_entry_found = 1;
                g_vulkan_available = devices[i].available != 0;
                printf("enumerate: vulkan_available=%d vulkan_name=\"%s\" "
                       "vulkan_supports_compute=%d\n",
                       devices[i].available, devices[i].name, devices[i].supports_compute);
            }
        }
        check(cpu_found && cpu_available, "enumerate has a present CPU entry");
        check(g_vulkan_entry_found, "enumerate has a Vulkan entry");
        if (!g_vulkan_entry_found) {
            printf("enumerate: vulkan entry missing; vulkan_available=0\n");
        }
    }

    for (p = 0; p < sizeof(patterns) / sizeof(patterns[0]); p++) {
        char label[192];
        fc_image_t *src = make_pattern(&patterns[p]);

        snprintf(label, sizeof(label), "create %s pattern source", patterns[p].name);
        check(src != NULL, label);
        if (src == NULL) {
            continue;
        }
        run_resize_cases(&patterns[p], src);
        run_blur_cases(&patterns[p], src);
        fc_image_destroy(src);
    }

    /* Error propagation uses a small valid source for the zero-size cases. */
    {
        fc_image_t *src = NULL;

        check(fc_image_create(8u, 8u, FC_PIXFMT_RGBA32, &src) == FC_OK && src != NULL,
              "create source for error cases");
        if (src != NULL) {
            run_error_cases(src);
            fc_image_destroy(src);
        }
    }

    /* Wave 7 deep validation: edge sizes/aspect ratios, blur cap
     * boundary, format sweep and invalid-filter error path. Runs before
     * the pool shutdown / leak check below. */
    run_wave7_cases();

    /* Wave 10 expansion: bicubic bands, odd sizes and strips, GRAY_ALPHA8
     * and BGRA32, blur radius 9 and 0, invalid filter 99. Also runs
     * before the pool shutdown / leak check below. */
    run_wave10_cases();

    /* Consistency: a Vulkan result with no available Vulkan device in
     * the enumeration would mean backend_used does not describe reality. */
    check(!g_saw_vulkan_used || (g_vulkan_entry_found && g_vulkan_available),
          "backend_used=vulkan implies enumerate reports Vulkan available");
    printf("observed backends: cpu=%d vulkan=%d\n", g_saw_cpu_used, g_saw_vulkan_used);

    /* CPU resize/blur may run work on the shared default thread pool,
     * which holds fc_mem allocations until shut down. Shut it down
     * before the leak check so pool storage is not counted as leaked. */
    fc_tpool_default_shutdown();
    fc_mem_get_stats(&now);
    printf("fc_mem live: baseline allocations=%zu bytes=%zu, final allocations=%zu bytes=%zu\n",
           baseline.live_allocations, baseline.live_bytes, now.live_allocations, now.live_bytes);
    check(now.live_allocations == baseline.live_allocations && now.live_bytes == baseline.live_bytes,
          "no leaked fc_mem allocations");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
