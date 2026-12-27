#include "framecore/fc_alloc.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"

#include "../src/simd/fc_k_filter.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

static uint8_t pattern_byte(size_t x, size_t y, size_t seed)
{
    size_t v = x * 73u + y * 149u + x * y * 7u + seed * 31u + (x ^ (y * 3u));
    return (uint8_t)(v & 0xffu);
}

static size_t clamp_index_ref(int64_t v, size_t dim)
{
    if (v < 0) {
        return 0u;
    }
    if (v >= (int64_t)dim) {
        return dim - 1u;
    }
    return (size_t)v;
}

static uint8_t clamp_round_ref(double v)
{
    if (isnan(v) || v <= 0.0) {
        return 0u;
    }
    if (v >= 255.0) {
        return 255u;
    }
    return (uint8_t)floor(v + 0.5);
}

/* Direct-tap references (independent of the kernel algorithms). */
static void ref_box_h_row(const uint8_t *src, uint8_t *dst, size_t width, uint32_t radius)
{
    uint64_t count = 2u * (uint64_t)radius + 1u;
    size_t x = 0u;
    for (x = 0u; x < width; x++) {
        uint64_t sum = 0u;
        int64_t k = 0;
        int64_t rad = (int64_t)radius;
        for (k = -rad; k <= rad; k++) {
            sum += (uint64_t)src[clamp_index_ref((int64_t)x + k, width)];
        }
        dst[x] = (uint8_t)((sum + count / 2u) / count);
    }
}

static void ref_box_v_plane(const uint8_t *src, uint8_t *dst, size_t width, size_t height,
                            uint32_t radius)
{
    uint64_t count = 2u * (uint64_t)radius + 1u;
    size_t x = 0u;
    size_t y = 0u;
    for (y = 0u; y < height; y++) {
        for (x = 0u; x < width; x++) {
            uint64_t sum = 0u;
            int64_t k = 0;
            int64_t rad = (int64_t)radius;
            for (k = -rad; k <= rad; k++) {
                size_t yy = clamp_index_ref((int64_t)y + k, height);
                sum += (uint64_t)src[yy * width + x];
            }
            dst[y * width + x] = (uint8_t)((sum + count / 2u) / count);
        }
    }
}

static void ref_box_plane(const uint8_t *src, uint8_t *dst, uint8_t *tmp, size_t width,
                          size_t height, uint32_t radius)
{
    size_t y = 0u;
    for (y = 0u; y < height; y++) {
        ref_box_h_row(src + y * width, tmp + y * width, width, radius);
    }
    ref_box_v_plane(tmp, dst, width, height, radius);
}

static double ref_gauss_pixel_h(const double *src, size_t width, const double *weights,
                                size_t kernel_len, size_t x)
{
    int64_t centre = (int64_t)(kernel_len / 2u);
    double acc = 0.0;
    size_t k = 0u;
    for (k = 0u; k < kernel_len; k++) {
        size_t xs = clamp_index_ref((int64_t)x + (int64_t)k - centre, width);
        acc += weights[k] * src[xs];
    }
    return acc;
}

static double ref_gauss_pixel_v(const double *src, size_t width, size_t height,
                                const double *weights, size_t kernel_len, size_t x, size_t y)
{
    int64_t centre = (int64_t)(kernel_len / 2u);
    double acc = 0.0;
    size_t k = 0u;
    for (k = 0u; k < kernel_len; k++) {
        size_t ys = clamp_index_ref((int64_t)y + (int64_t)k - centre, height);
        acc += weights[k] * src[ys * width + x];
    }
    return acc;
}

static void ref_sobel_plane(const uint8_t *gray, uint8_t *dst, size_t width, size_t height)
{
    size_t x = 0u;
    size_t y = 0u;
    for (y = 0u; y < height; y++) {
        for (x = 0u; x < width; x++) {
            size_t xm = clamp_index_ref((int64_t)x - 1, width);
            size_t xp = clamp_index_ref((int64_t)x + 1, width);
            size_t ym = clamp_index_ref((int64_t)y - 1, height);
            size_t yp = clamp_index_ref((int64_t)y + 1, height);
            double tl = (double)gray[ym * width + xm];
            double tc = (double)gray[ym * width + x];
            double tr = (double)gray[ym * width + xp];
            double ml = (double)gray[y * width + xm];
            double mr = (double)gray[y * width + xp];
            double bl = (double)gray[yp * width + xm];
            double bc = (double)gray[yp * width + x];
            double br = (double)gray[yp * width + xp];
            double gx = -tl - 2.0 * ml - bl + tr + 2.0 * mr + br;
            double gy = -tl - 2.0 * tc - tr + bl + 2.0 * bc + br;
            dst[y * width + x] = clamp_round_ref(sqrt(gx * gx + gy * gy));
        }
    }
}

static int diff_i(int a, int b)
{
    int d = a - b;
    return d < 0 ? -d : d;
}

/* Kernel-level box tests for one size/radius. Returns 1 on any mismatch
 * (and prints the first one). */
static int box_kernel_mismatch(size_t width, size_t height, uint32_t radius)
{
    size_t count = width * height;
    uint8_t *src = (uint8_t *)malloc(count);
    uint8_t *got = (uint8_t *)malloc(count);
    uint8_t *dst = (uint8_t *)malloc(count);
    uint8_t *refrow = (uint8_t *)malloc(width);
    uint32_t *scratch_h = (uint32_t *)malloc((width + 1u) * sizeof(uint32_t));
    uint32_t *scratch_v = (uint32_t *)malloc(width * sizeof(uint32_t));
    size_t i = 0u;
    size_t y = 0u;
    int bad = 0;

    if (src == NULL || got == NULL || dst == NULL || refrow == NULL || scratch_h == NULL ||
        scratch_v == NULL) {
        printf("  alloc failure w=%zu h=%zu r=%u\n", width, height, radius);
        free(src);
        free(got);
        free(dst);
        free(refrow);
        free(scratch_h);
        free(scratch_v);
        return 1;
    }
    for (y = 0u; y < height; y++) {
        for (i = 0u; i < width; i++) {
            src[y * width + i] = pattern_byte(i, y, radius + width + height);
        }
    }
    for (y = 0u; y < height && !bad; y++) {
        ref_box_h_row(src + y * width, refrow, width, radius);
        fc_k_box_h_plane(src + y * width, got + y * width, width, radius, scratch_h);
        if (memcmp(got + y * width, refrow, width) != 0) {
            size_t x = 0u;
            for (x = 0u; x < width; x++) {
                if (got[y * width + x] != refrow[x]) {
                    printf("  box_h mismatch w=%zu h=%zu r=%u at (%zu,%zu): got %u want %u\n",
                           width, height, radius, x, y, (unsigned)got[y * width + x],
                           (unsigned)refrow[x]);
                    break;
                }
            }
            bad = 1;
        }
    }
    if (!bad) {
        ref_box_v_plane(src, dst, width, height, radius);
        fc_k_box_v_plane(src, got, width, height, radius, scratch_v);
        if (memcmp(got, dst, count) != 0) {
            for (i = 0u; i < count; i++) {
                if (got[i] != dst[i]) {
                    printf("  box_v mismatch w=%zu h=%zu r=%u at %zu: got %u want %u\n", width,
                           height, radius, i, (unsigned)got[i], (unsigned)dst[i]);
                    break;
                }
            }
            bad = 1;
        }
    }
    free(src);
    free(got);
    free(dst);
    free(refrow);
    free(scratch_h);
    free(scratch_v);
    return bad;
}

/* Kernel-level gaussian tests for one size/kernel. Returns 1 on mismatch. */
static int gauss_kernel_mismatch(size_t width, size_t height, size_t radius)
{
    size_t count = width * height;
    size_t kernel_len = 2u * radius + 1u;
    double sigma = 1.5;
    double *weights_d = (double *)malloc(kernel_len * sizeof(double));
    float *weights_f = (float *)malloc(kernel_len * sizeof(float));
    float *src_f = (float *)malloc(count * sizeof(float));
    float *got = (float *)malloc(count * sizeof(float));
    double *src_d = (double *)malloc(count * sizeof(double));
    double *ref_d = (double *)malloc(count * sizeof(double));
    float *scratch = (float *)malloc(width * sizeof(float));
    float *got_row = (float *)malloc(width * sizeof(float));
    double *ref_row = (double *)malloc(width * sizeof(double));
    size_t i = 0u;
    size_t x = 0u;
    size_t y = 0u;
    size_t k = 0u;
    double ksum = 0.0;
    int bad = 0;

    if (weights_d == NULL || weights_f == NULL || src_f == NULL || got == NULL || src_d == NULL ||
        ref_d == NULL || scratch == NULL || got_row == NULL || ref_row == NULL) {
        printf("  gauss alloc failure w=%zu h=%zu\n", width, height);
        free(weights_d);
        free(weights_f);
        free(src_f);
        free(got);
        free(src_d);
        free(ref_d);
        free(scratch);
        free(got_row);
        free(ref_row);
        return 1;
    }
    for (k = 0u; k < kernel_len; k++) {
        double d = (double)k - (double)radius;
        weights_d[k] = exp(-(d * d) / (2.0 * sigma * sigma));
        ksum += weights_d[k];
    }
    for (k = 0u; k < kernel_len; k++) {
        weights_d[k] /= ksum;
        weights_f[k] = (float)weights_d[k];
    }
    for (i = 0u; i < count; i++) {
        uint8_t v = pattern_byte(i % width, i / width, 7u);
        src_f[i] = (float)v;
        src_d[i] = (double)v;
    }
    /* Horizontal pass, row by row. */
    for (y = 0u; y < height && !bad; y++) {
        fc_k_gauss_h_plane(src_f + y * width, got_row, width, weights_f, kernel_len);
        for (x = 0u; x < width; x++) {
            double want = ref_gauss_pixel_h(src_d + y * width, width, weights_d, kernel_len, x);
            if (fabs((double)got_row[x] - want) > 1.0) {
                printf("  gauss_h mismatch w=%zu h=%zu at (%zu,%zu): got %f want %f\n", width,
                       height, x, y, (double)got_row[x], want);
                bad = 1;
                break;
            }
        }
    }
    /* Vertical pass on the whole plane. */
    if (!bad) {
        for (i = 0u; i < count; i++) {
            ref_d[i] = ref_gauss_pixel_v(src_d, width, height, weights_d, kernel_len, i % width,
                                         i / width);
        }
        fc_k_gauss_v_plane(src_f, got, width, height, weights_f, kernel_len, scratch);
        for (i = 0u; i < count; i++) {
            if (fabs((double)got[i] - ref_d[i]) > 1.0) {
                printf("  gauss_v mismatch w=%zu h=%zu at %zu: got %f want %f\n", width, height, i,
                       (double)got[i], ref_d[i]);
                bad = 1;
                break;
            }
        }
    }
    free(weights_d);
    free(weights_f);
    free(src_f);
    free(got);
    free(src_d);
    free(ref_d);
    free(scratch);
    free(got_row);
    free(ref_row);
    return bad;
}

static int sobel_kernel_mismatch(size_t width, size_t height)
{
    size_t count = width * height;
    uint8_t *src = (uint8_t *)malloc(count);
    uint8_t *got = (uint8_t *)malloc(count);
    uint8_t *want = (uint8_t *)malloc(count);
    size_t i = 0u;
    int bad = 0;

    if (src == NULL || got == NULL || want == NULL) {
        free(src);
        free(got);
        free(want);
        return 1;
    }
    for (i = 0u; i < count; i++) {
        src[i] = pattern_byte(i % width, i / width, 3u);
    }
    ref_sobel_plane(src, want, width, height);
    fc_k_sobel_plane(src, got, width, height);
    for (i = 0u; i < count; i++) {
        if (diff_i((int)got[i], (int)want[i]) > 1) {
            printf("  sobel mismatch w=%zu h=%zu at %zu: got %u want %u\n", width, height, i,
                   (unsigned)got[i], (unsigned)want[i]);
            bad = 1;
            break;
        }
    }
    free(src);
    free(got);
    free(want);
    return bad;
}

typedef struct {
    size_t w;
    size_t h;
} fc_test_size_t;

static fc_image_t *make_pattern_image(uint32_t width, uint32_t height, fc_pixel_format_t fmt)
{
    fc_image_t *img = NULL;
    int channels = fc_image_num_channels(fmt);
    uint32_t y = 0u;

    if (fc_image_create(width, height, fmt, &img) != FC_OK) {
        return NULL;
    }
    for (y = 0u; y < height; y++) {
        uint32_t x = 0u;
        for (x = 0u; x < width; x++) {
            int c = 0;
            for (c = 0; c < channels; c++) {
                size_t idx = (size_t)y * img->stride + (size_t)x * (size_t)channels + (size_t)c;
                img->data[idx] = pattern_byte(x, y, (size_t)c + 11u);
            }
        }
    }
    return img;
}

static int images_bitwise_equal(const fc_image_t *a, const fc_image_t *b)
{
    if (a == NULL || b == NULL || a->format != b->format || a->width != b->width ||
        a->height != b->height || a->data_size != b->data_size) {
        return 0;
    }
    return memcmp(a->data, b->data, a->data_size) == 0;
}

static int images_within(const fc_image_t *a, const fc_image_t *b, int tol)
{
    size_t i = 0u;
    if (a == NULL || b == NULL || a->format != b->format || a->width != b->width ||
        a->height != b->height || a->data_size != b->data_size) {
        return 0;
    }
    for (i = 0u; i < a->data_size; i++) {
        if (diff_i((int)a->data[i], (int)b->data[i]) > tol) {
            return 0;
        }
    }
    return 1;
}

typedef struct {
    fc_image_t *box;
    fc_image_t *gauss;
    fc_image_t *sharpen;
    fc_image_t *edge;
    fc_image_t *gray;
} fc_public_outputs_t;

static int run_public_outputs(const fc_image_t *src, fc_public_outputs_t *out)
{
    out->box = NULL;
    out->gauss = NULL;
    out->sharpen = NULL;
    out->edge = NULL;
    out->gray = NULL;
    if (fc_image_box_blur(src, 2u, &out->box) != FC_OK) {
        return 0;
    }
    if (fc_image_gaussian_blur(src, 1.2, &out->gauss) != FC_OK) {
        return 0;
    }
    if (fc_image_sharpen(src, 0.7f, &out->sharpen) != FC_OK) {
        return 0;
    }
    if (fc_image_edge_detect(src, &out->edge) != FC_OK) {
        return 0;
    }
    if (fc_image_to_grayscale(src, &out->gray) != FC_OK) {
        return 0;
    }
    return 1;
}

static void destroy_public_outputs(fc_public_outputs_t *out)
{
    fc_image_destroy(out->box);
    fc_image_destroy(out->gauss);
    fc_image_destroy(out->sharpen);
    fc_image_destroy(out->edge);
    fc_image_destroy(out->gray);
    out->box = NULL;
    out->gauss = NULL;
    out->sharpen = NULL;
    out->edge = NULL;
    out->gray = NULL;
}

int main(void)
{
    static const fc_test_size_t sizes[] = {{1u, 1u}, {5u, 3u}, {16u, 16u}, {37u, 11u}};
    static const uint32_t radii[] = {0u, 1u, 2u, 5u, 40u};
    static const fc_simd_backend_t backends[] = {FC_SIMD_SCALAR, FC_SIMD_SSE2, FC_SIMD_AVX2,
                                                 FC_SIMD_AVX512, FC_SIMD_NEON};
    const size_t n_sizes = sizeof(sizes) / sizeof(sizes[0]);
    const size_t n_radii = sizeof(radii) / sizeof(radii[0]);
    const size_t n_backends = sizeof(backends) / sizeof(backends[0]);
    char namebuf[128];
    size_t bi = 0u;

    /* Warm up one-time CPU detection and the thread-pool path before
     * taking the leak baseline, so retained one-time state (if any)
     * is not counted against the operations under test. */
    {
        fc_image_t *warm = make_pattern_image(64u, 64u, FC_PIXFMT_RGB24);
        fc_image_t *warm_out = NULL;
        if (warm != NULL) {
            (void)fc_image_box_blur(warm, 2u, &warm_out);
            fc_image_destroy(warm_out);
        }
        fc_image_destroy(warm);
    }
    fc_mem_stats_t base = {0u, 0u, 0u, 0u, 0u, 0u};
    fc_mem_get_stats(&base);

    /* ---- Kernel-level tests, per supported backend ---- */
    for (bi = 0u; bi < n_backends; bi++) {
        fc_simd_backend_t backend = backends[bi];
        const char *bname = fc_simd_backend_name(backend);
        int box_bad = 0;
        int gauss_bad = 0;
        int sobel_bad = 0;
        size_t si = 0u;
        size_t ri = 0u;

        if (!fc_simd_backend_is_supported(backend)) {
            printf("SKIP: backend %s not supported on this CPU\n", bname);
            continue;
        }
        check(fc_simd_force_backend(backend) == FC_OK, "force backend");
        for (si = 0u; si < n_sizes; si++) {
            for (ri = 0u; ri < n_radii; ri++) {
                if (box_kernel_mismatch(sizes[si].w, sizes[si].h, radii[ri]) != 0) {
                    box_bad = 1;
                }
            }
            if (gauss_kernel_mismatch(sizes[si].w, sizes[si].h, 3u) != 0) {
                gauss_bad = 1;
            }
            if (sobel_kernel_mismatch(sizes[si].w, sizes[si].h) != 0) {
                sobel_bad = 1;
            }
        }
        (void)snprintf(namebuf, sizeof(namebuf), "kernel box h/v bitwise [%s]", bname);
        check(!box_bad, namebuf);
        (void)snprintf(namebuf, sizeof(namebuf), "kernel gaussian within 1 [%s]", bname);
        check(!gauss_bad, namebuf);
        (void)snprintf(namebuf, sizeof(namebuf), "kernel sobel within 1 [%s]", bname);
        check(!sobel_bad, namebuf);
    }
    (void)fc_simd_force_backend(FC_SIMD_AUTO);

    /* ---- Public API on a 24x24 pattern, backend vs scalar-forced ---- */
    {
        fc_image_t *src = make_pattern_image(24u, 24u, FC_PIXFMT_RGB24);
        fc_public_outputs_t ref;
        int have_ref = 0;

        check(src != NULL, "24x24 pattern created");
        if (src != NULL) {
            check(fc_simd_force_backend(FC_SIMD_SCALAR) == FC_OK, "force scalar for public ref");
            have_ref = run_public_outputs(src, &ref);
            check(have_ref, "public outputs run (scalar)");

            for (bi = 0u; bi < n_backends; bi++) {
                fc_simd_backend_t backend = backends[bi];
                const char *bname = fc_simd_backend_name(backend);
                fc_public_outputs_t got;
                int ok = 0;

                if (!fc_simd_backend_is_supported(backend)) {
                    printf("SKIP: public backend %s not supported\n", bname);
                    continue;
                }
                if (backend == FC_SIMD_SCALAR) {
                    continue; /* reference itself */
                }
                (void)fc_simd_force_backend(backend);
                ok = run_public_outputs(src, &got);
                (void)snprintf(namebuf, sizeof(namebuf), "public box bitwise [%s]", bname);
                check(ok && have_ref && images_bitwise_equal(got.box, ref.box), namebuf);
                (void)snprintf(namebuf, sizeof(namebuf), "public sharpen bitwise [%s]", bname);
                check(ok && have_ref && images_bitwise_equal(got.sharpen, ref.sharpen), namebuf);
                (void)snprintf(namebuf, sizeof(namebuf), "public grayscale bitwise [%s]", bname);
                check(ok && have_ref && images_bitwise_equal(got.gray, ref.gray), namebuf);
                (void)snprintf(namebuf, sizeof(namebuf), "public edge bitwise [%s]", bname);
                check(ok && have_ref && images_bitwise_equal(got.edge, ref.edge), namebuf);
                (void)snprintf(namebuf, sizeof(namebuf), "public gaussian within 1 [%s]", bname);
                check(ok && have_ref && images_within(got.gauss, ref.gauss, 1), namebuf);
                destroy_public_outputs(&got);
            }
            (void)fc_simd_force_backend(FC_SIMD_AUTO);
            destroy_public_outputs(&ref);
        }
        fc_image_destroy(src);
    }

    /* ---- Parallel path (64 rows >= parallel threshold) vs an
     * independent scalar reference computed here. The backend is
     * forced scalar; parallel row ranges are still active. ---- */
    {
        const uint32_t size = 64u;
        fc_image_t *src = make_pattern_image(size, size, FC_PIXFMT_RGB24);
        check(src != NULL, "64x64 pattern created");
        if (src != NULL) {
            size_t count = (size_t)size * (size_t)size;
            uint8_t *plane = (uint8_t *)malloc(count);
            uint8_t *tmp = (uint8_t *)malloc(count);
            uint8_t *want_plane = (uint8_t *)malloc(count);
            uint8_t *want = (uint8_t *)malloc(count * 3u);
            double *dplane = (double *)malloc(count * sizeof(double));
            double *dtmp = (double *)malloc(count * sizeof(double));

            check(plane != NULL && tmp != NULL && want_plane != NULL && want != NULL &&
                      dplane != NULL && dtmp != NULL,
                  "parallel reference buffers allocated");
            (void)fc_simd_force_backend(FC_SIMD_SCALAR);

            /* Box blur radius 3, bitwise vs direct-tap reference. */
            {
                fc_image_t *out = NULL;
                int c = 0;
                size_t i = 0u;
                fc_status_t st = fc_image_box_blur(src, 3u, &out);
                check(st == FC_OK && out != NULL, "parallel box blur runs");
                if (out != NULL && plane != NULL && want != NULL) {
                    for (c = 0; c < 3; c++) {
                        size_t x = 0u;
                        size_t y = 0u;
                        for (y = 0u; y < (size_t)size; y++) {
                            for (x = 0u; x < (size_t)size; x++) {
                                plane[y * (size_t)size + x] =
                                    src->data[y * src->stride + x * 3u + (size_t)c];
                            }
                        }
                        ref_box_plane(plane, want_plane, tmp, (size_t)size, (size_t)size, 3u);
                        for (i = 0u; i < count; i++) {
                            want[i * 3u + (size_t)c] = want_plane[i];
                        }
                    }
                    check(out->data_size == count * 3u && memcmp(out->data, want, count * 3u) == 0,
                          "parallel box blur bitwise vs reference");
                }
                fc_image_destroy(out);
            }

            /* Gaussian sigma 1.3, within 1 vs double reference. */
            {
                fc_image_t *out = NULL;
                int c = 0;
                size_t i = 0u;
                fc_status_t st = fc_image_gaussian_blur(src, 1.3, &out);
                check(st == FC_OK && out != NULL, "parallel gaussian runs");
                if (out != NULL && plane != NULL && want != NULL && dplane != NULL &&
                    dtmp != NULL) {
                    double sigma = 1.3;
                    double r_d = ceil(3.0 * sigma);
                    int radius = (int)r_d;
                    size_t kernel_len = (size_t)(2 * radius + 1);
                    double *weights = (double *)malloc(kernel_len * sizeof(double));
                    double ksum = 0.0;
                    size_t k = 0u;
                    check(weights != NULL, "parallel gaussian weights allocated");
                    if (weights != NULL) {
                        for (k = 0u; k < kernel_len; k++) {
                            double d = (double)k - (double)radius;
                            weights[k] = exp(-(d * d) / (2.0 * sigma * sigma));
                            ksum += weights[k];
                        }
                        for (k = 0u; k < kernel_len; k++) {
                            weights[k] /= ksum;
                        }
                        for (c = 0; c < 3; c++) {
                            size_t x = 0u;
                            size_t y = 0u;
                            for (y = 0u; y < (size_t)size; y++) {
                                double *drow = dtmp + y * (size_t)size;
                                const double *srow_d = dplane + y * (size_t)size;
                                for (x = 0u; x < (size_t)size; x++) {
                                    dplane[y * (size_t)size + x] =
                                        (double)src->data[y * src->stride + x * 3u + (size_t)c];
                                }
                                for (x = 0u; x < (size_t)size; x++) {
                                    drow[x] = ref_gauss_pixel_h(srow_d, (size_t)size, weights,
                                                                kernel_len, x);
                                }
                            }
                            for (i = 0u; i < count; i++) {
                                want_plane[i] = clamp_round_ref(ref_gauss_pixel_v(
                                    dtmp, (size_t)size, (size_t)size, weights, kernel_len,
                                    i % (size_t)size, i / (size_t)size));
                            }
                            for (i = 0u; i < count; i++) {
                                want[i * 3u + (size_t)c] = want_plane[i];
                            }
                        }
                        {
                            int near_ok = out->data_size == count * 3u;
                            for (i = 0u; near_ok && i < count * 3u; i++) {
                                if (diff_i((int)out->data[i], (int)want[i]) > 1) {
                                    near_ok = 0;
                                }
                            }
                            check(near_ok, "parallel gaussian within 1 vs reference");
                        }
                        free(weights);
                    }
                }
                fc_image_destroy(out);
            }

            /* Grayscale + edge (parallel grayscale inside edge too),
             * bitwise/within-1 vs reference. */
            {
                fc_image_t *gray = NULL;
                fc_image_t *edge = NULL;
                size_t x = 0u;
                size_t y = 0u;
                size_t i = 0u;
                check(fc_image_to_grayscale(src, &gray) == FC_OK && gray != NULL,
                      "parallel grayscale runs");
                if (gray != NULL && plane != NULL) {
                    int ok = gray->format == FC_PIXFMT_GRAY8;
                    for (y = 0u; y < (size_t)size && ok; y++) {
                        for (x = 0u; x < (size_t)size; x++) {
                            const uint8_t *p = src->data + y * src->stride + x * 3u;
                            uint32_t lum = (299u * (uint32_t)p[0] + 587u * (uint32_t)p[1] +
                                            114u * (uint32_t)p[2] + 500u) /
                                           1000u;
                            plane[y * (size_t)size + x] = (uint8_t)lum;
                            if (gray->data[y * gray->stride + x] != (uint8_t)lum) {
                                ok = 0;
                            }
                        }
                    }
                    check(ok, "parallel grayscale bitwise vs BT.601 reference");
                }
                check(fc_image_edge_detect(src, &edge) == FC_OK && edge != NULL,
                      "parallel edge runs");
                if (edge != NULL && plane != NULL && want_plane != NULL) {
                    int ok = edge->format == FC_PIXFMT_GRAY8;
                    ref_sobel_plane(plane, want_plane, (size_t)size, (size_t)size);
                    for (i = 0u; ok && i < count; i++) {
                        size_t ex = i % (size_t)size;
                        size_t ey = i / (size_t)size;
                        if (diff_i((int)edge->data[ey * edge->stride + ex], (int)want_plane[i]) >
                            1) {
                            ok = 0;
                        }
                    }
                    check(ok, "parallel edge within 1 vs reference");
                }
                fc_image_destroy(gray);
                fc_image_destroy(edge);
            }

            /* Sharpen (uses the parallel box path), bitwise vs the
             * radius-1 box reference combined in double. */
            {
                fc_image_t *out = NULL;
                int c = 0;
                size_t i = 0u;
                check(fc_image_sharpen(src, 0.8f, &out) == FC_OK && out != NULL,
                      "parallel sharpen runs");
                if (out != NULL && plane != NULL && tmp != NULL && want_plane != NULL &&
                    want != NULL) {
                    int ok = out->data_size == count * 3u;
                    for (c = 0; c < 3; c++) {
                        size_t x = 0u;
                        size_t y = 0u;
                        for (y = 0u; y < (size_t)size; y++) {
                            for (x = 0u; x < (size_t)size; x++) {
                                plane[y * (size_t)size + x] =
                                    src->data[y * src->stride + x * 3u + (size_t)c];
                            }
                        }
                        ref_box_plane(plane, want_plane, tmp, (size_t)size, (size_t)size, 1u);
                        for (i = 0u; i < count; i++) {
                            double centre = (double)plane[i];
                            double blurred = (double)want_plane[i];
                            want[i * 3u + (size_t)c] =
                                clamp_round_ref(centre + 0.8 * (centre - blurred));
                        }
                    }
                    if (ok && memcmp(out->data, want, count * 3u) != 0) {
                        ok = 0;
                    }
                    check(ok, "parallel sharpen bitwise vs reference");
                }
                fc_image_destroy(out);
            }

            free(plane);
            free(tmp);
            free(want_plane);
            free(want);
            free(dplane);
            free(dtmp);
            (void)fc_simd_force_backend(FC_SIMD_AUTO);
        }
        fc_image_destroy(src);
    }

    /* ---- Leak baseline ---- */
    {
        fc_mem_stats_t now = {0u, 0u, 0u, 0u, 0u, 0u};
        fc_mem_get_stats(&now);
        check(now.live_allocations == base.live_allocations && now.live_bytes == base.live_bytes,
              "no leaks (live allocations/bytes back to baseline)");
        if (now.live_allocations != base.live_allocations || now.live_bytes != base.live_bytes) {
            printf("  baseline live=%zu bytes=%zu, now live=%zu bytes=%zu\n", base.live_allocations,
                   base.live_bytes, now.live_allocations, now.live_bytes);
        }
    }

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
