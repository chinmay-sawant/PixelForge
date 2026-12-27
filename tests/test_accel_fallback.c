#include "framecore/fc_alloc.h"
#include "framecore/fc_accel.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_thread.h"

#include <stddef.h>
#include <stdint.h>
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

static fc_pixel_t pattern_pixel(uint32_t x, uint32_t y)
{
    fc_pixel_t pixel;
    pixel.r = (uint8_t)((x * 37u + y * 61u + 13u) & 0xffu);
    pixel.g = (uint8_t)((x * 91u + y * 17u + 200u) & 0xffu);
    pixel.b = (uint8_t)((x * 53u + y * 113u + 7u) & 0xffu);
    pixel.a = (uint8_t)(255u - ((x + y) & 0x3fu));
    return pixel;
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

/* Max per-channel absolute difference (0..255 scale), or -1 on misuse. */
static int max_channel_diff(const fc_image_t *a, const fc_image_t *b)
{
    uint32_t x = 0;
    uint32_t y = 0;
    int worst = 0;
    if (a == NULL || b == NULL || a->width != b->width || a->height != b->height ||
        a->format != b->format) {
        return -1;
    }
    for (y = 0; y < a->height; y++) {
        for (x = 0; x < a->width; x++) {
            fc_pixel_t pa;
            fc_pixel_t pb;
            int d = 0;
            if (fc_image_get_pixel(a, x, y, &pa) != FC_OK ||
                fc_image_get_pixel(b, x, y, &pb) != FC_OK) {
                return -1;
            }
            d = (pa.r > pb.r) ? (int)(pa.r - pb.r) : (int)(pb.r - pa.r);
            if (d > worst) worst = d;
            d = (pa.g > pb.g) ? (int)(pa.g - pb.g) : (int)(pb.g - pa.g);
            if (d > worst) worst = d;
            d = (pa.b > pb.b) ? (int)(pa.b - pb.b) : (int)(pb.b - pa.b);
            if (d > worst) worst = d;
            d = (pa.a > pb.a) ? (int)(pa.a - pb.a) : (int)(pb.a - pa.a);
            if (d > worst) worst = d;
        }
    }
    return worst;
}

/* Sentinel that is never a valid image; used to prove *out is reset
   to NULL on error without dereferencing it. */
static fc_image_t *const kSentinel = (fc_image_t *)(uintptr_t)0x1u;

int main(void)
{
    static const fc_device_backend_t backends[] = {
        FC_DEVICE_CPU,
        FC_DEVICE_VULKAN,
        FC_DEVICE_METAL,
        FC_DEVICE_VAAPI,
        (fc_device_backend_t)99,
    };
    static const char *const backend_labels[] = {
        "CPU", "VULKAN", "METAL", "VAAPI", "unknown-99",
    };
    const size_t backend_count = sizeof(backends) / sizeof(backends[0]);
    const fc_resize_filter_t filters[] = {FC_RESIZE_BILINEAR, FC_RESIZE_BICUBIC};
    const char *const filter_labels[] = {"bilinear", "bicubic"};

    fc_image_t *src = NULL;
    fc_status_t status;
    size_t i;
    size_t f;
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    /* Enumerate sanity: CPU always available with compute; every
       non-CPU backend currently reports supports_compute == 0 (no
       accelerated kernels implemented), which is exactly why the
       accel ops must fall back to CPU for those requests. */
    {
        fc_device_info_t devices[8];
        size_t count = 0;
        int honest = 1;

        check(fc_device_enumerate(devices, 8, &count) == FC_OK, "enumerate returns FC_OK");
        check(count == 8, "enumerate reports 8 backends");
        check(devices[0].backend == FC_DEVICE_CPU && devices[0].available == 1 &&
                  devices[0].supports_compute == 1,
              "CPU entry available with supports_compute");
        for (i = 1; i < count && i < 8; i++) {
            if (devices[i].supports_compute != 0 || devices[i].name[0] == '\0') {
                honest = 0;
            }
        }
        check(honest, "non-CPU backends claim no compute support (no kernels yet)");
    }

    /* Patterned 31x17 RGBA source. */
    status = fc_image_create(31u, 17u, FC_PIXFMT_RGBA32, &src);
    check(status == FC_OK && src != NULL, "create 31x17 RGBA source");
    if (src == NULL) {
        printf("FAIL: cannot continue without source image\n");
        return 1;
    }
    for (uint32_t y = 0; y < src->height; y++) {
        for (uint32_t x = 0; x < src->width; x++) {
            status = fc_image_set_pixel(src, x, y, pattern_pixel(x, y));
            if (status != FC_OK) {
                break;
            }
        }
        if (status != FC_OK) {
            break;
        }
    }
    check(status == FC_OK, "fill patterned source");

    /* For every requested backend, accel resize (bilinear + bicubic,
       31x17 -> 13x9) and box blur r2 must match the plain API: bitwise
       when the CPU backend ran, within +-2 per channel when a real
       accelerated backend ran (e.g. Vulkan on lavapipe). */
    for (i = 0; i < backend_count; i++) {
        char label[128];

        for (f = 0; f < sizeof(filters) / sizeof(filters[0]); f++) {
            fc_image_t *expected = NULL;
            fc_image_t *got = NULL;
            fc_device_backend_t used = FC_DEVICE_VULKAN; /* preset: wrong on purpose */

            status = fc_image_resize(src, 13u, 9u, filters[f], &expected);
            snprintf(label, sizeof(label), "plain resize %s (%s) succeeds", filter_labels[f],
                     backend_labels[i]);
            check(status == FC_OK && expected != NULL, label);
            if (status != FC_OK || expected == NULL) {
                continue;
            }

            status = fc_accel_resize(src, 13u, 9u, filters[f], backends[i], &got, &used);
            snprintf(label, sizeof(label),
                     "accel resize %s (%s) succeeds, backend_used CPU-or-requested",
                     filter_labels[f], backend_labels[i]);
            check(status == FC_OK && got != NULL &&
                      (used == FC_DEVICE_CPU || used == backends[i]),
                  label);
            snprintf(label, sizeof(label), "accel resize %s (%s) matches plain resize",
                     filter_labels[f], backend_labels[i]);
            check(got != NULL &&
                      (used == FC_DEVICE_CPU ? raw_equal(got, expected)
                                             : max_channel_diff(got, expected) >= 0 &&
                                                  max_channel_diff(got, expected) <= 2),
                  label);

            fc_image_destroy(expected);
            fc_image_destroy(got);
        }

        {
            fc_image_t *expected = NULL;
            fc_image_t *got = NULL;
            fc_device_backend_t used = FC_DEVICE_VULKAN;

            status = fc_image_box_blur(src, 2u, &expected);
            snprintf(label, sizeof(label), "plain box blur r2 (%s) succeeds", backend_labels[i]);
            check(status == FC_OK && expected != NULL, label);
            if (status == FC_OK && expected != NULL) {
                status = fc_accel_box_blur(src, 2u, backends[i], &got, &used);
                snprintf(label, sizeof(label),
                         "accel box blur r2 (%s) succeeds, backend_used CPU-or-requested",
                         backend_labels[i]);
                check(status == FC_OK && got != NULL &&
                          (used == FC_DEVICE_CPU || used == backends[i]),
                      label);
                snprintf(label, sizeof(label),
                         "accel box blur r2 (%s) matches plain box blur", backend_labels[i]);
                check(got != NULL &&
                          (used == FC_DEVICE_CPU
                               ? raw_equal(got, expected)
                               : max_channel_diff(got, expected) >= 0 &&
                                     max_channel_diff(got, expected) <= 2),
                      label);
            }
            fc_image_destroy(expected);
            fc_image_destroy(got);
        }
    }

    /* backend_used == NULL is accepted and ignored. */
    {
        fc_image_t *expected = NULL;
        fc_image_t *got = NULL;

        check(fc_image_resize(src, 13u, 9u, FC_RESIZE_BILINEAR, &expected) == FC_OK,
              "plain resize for NULL backend_used case succeeds");
        check(fc_accel_resize(src, 13u, 9u, FC_RESIZE_BILINEAR, FC_DEVICE_VULKAN, &got,
                              NULL) == FC_OK &&
                  got != NULL && expected != NULL && raw_equal(got, expected),
              "accel resize with backend_used=NULL matches plain resize");
        fc_image_destroy(expected);
        fc_image_destroy(got);
        expected = NULL;
        got = NULL;

        check(fc_image_box_blur(src, 2u, &expected) == FC_OK,
              "plain box blur for NULL backend_used case succeeds");
        check(fc_accel_box_blur(src, 2u, FC_DEVICE_METAL, &got, NULL) == FC_OK && got != NULL &&
                  expected != NULL && raw_equal(got, expected),
              "accel box blur with backend_used=NULL matches plain box blur");
        fc_image_destroy(expected);
        fc_image_destroy(got);
    }

    /* Errors: same codes as the plain API, *out NULL on error, and
       *backend_used left unchanged. */
    {
        fc_image_t *out = NULL;
        fc_device_backend_t used = FC_DEVICE_VAAPI;
        fc_status_t plain_status;
        fc_status_t accel_status;

        out = kSentinel;
        plain_status = fc_image_resize(NULL, 13u, 9u, FC_RESIZE_BILINEAR, &out);
        check(out == NULL, "plain resize NULL src leaves *out NULL");
        out = kSentinel;
        accel_status = fc_accel_resize(NULL, 13u, 9u, FC_RESIZE_BILINEAR, FC_DEVICE_VULKAN, &out,
                                       &used);
        check(accel_status == plain_status && accel_status != FC_OK && out == NULL &&
                  used == FC_DEVICE_VAAPI,
              "accel resize NULL src: same code as plain, *out NULL, backend_used unchanged");

        out = kSentinel;
        plain_status = fc_image_resize(src, 0u, 9u, FC_RESIZE_BILINEAR, &out);
        out = kSentinel;
        accel_status = fc_accel_resize(src, 0u, 9u, FC_RESIZE_BILINEAR, FC_DEVICE_VAAPI, &out,
                                       &used);
        check(accel_status == plain_status && accel_status != FC_OK && out == NULL,
              "accel resize zero width: same code as plain, *out NULL");

        out = kSentinel;
        plain_status = fc_image_resize(src, 13u, 0u, FC_RESIZE_BICUBIC, &out);
        out = kSentinel;
        accel_status = fc_accel_resize(src, 13u, 0u, FC_RESIZE_BICUBIC,
                                       (fc_device_backend_t)99, &out, &used);
        check(accel_status == plain_status && accel_status != FC_OK && out == NULL,
              "accel resize zero height: same code as plain, *out NULL");

        out = kSentinel;
        plain_status = fc_image_box_blur(NULL, 2u, &out);
        out = kSentinel;
        accel_status = fc_accel_box_blur(NULL, 2u, FC_DEVICE_VULKAN, &out, &used);
        check(accel_status == plain_status && accel_status != FC_OK && out == NULL &&
                  used == FC_DEVICE_VAAPI,
              "accel box blur NULL src: same code as plain, *out NULL, backend_used unchanged");

        check(fc_accel_resize(src, 13u, 9u, FC_RESIZE_BILINEAR, FC_DEVICE_CPU, NULL, NULL) ==
                  fc_image_resize(src, 13u, 9u, FC_RESIZE_BILINEAR, NULL),
              "accel resize NULL out: same code as plain");
        check(fc_accel_box_blur(src, 2u, FC_DEVICE_CPU, NULL, NULL) ==
                  fc_image_box_blur(src, 2u, NULL),
              "accel box blur NULL out: same code as plain");
    }

    fc_image_destroy(src);

    fc_tpool_default_shutdown();
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    check(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    check(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
