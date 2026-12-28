#include "framecore/fc_filter.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_color.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_image.h"
#include "framecore/fc_error.h"
#include "framecore/fc_thread.h"

#include "../simd/fc_k_adjust.h"
#include "../simd/fc_k_alpha.h"
#include "../simd/fc_k_convert.h"
#include "../simd/fc_k_filter.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Owned by wave 2 agent 3: grayscale, box blur, gaussian blur, sharpen
 * and edge detect. These run plane-by-plane through the fc_k_filter
 * kernels (one channel plane at a time, all raw channels including
 * alpha, exactly as the pre-SIMD interleaved code did) and parallelise
 * whole rows with fc_parallel_for for tall images. The vertical box /
 * gaussian passes are single whole-plane kernel calls (their output
 * rows are not independent in the sliding-window formulation), while
 * the horizontal passes, plane extract/write-back, grayscale and the
 * sharpen combine run per row range. Rows are independent and each
 * range function overwrites its rows, so the parallel output is
 * bitwise identical to the serial one. Brightness/saturation/composite
 * below this section are wired separately (agent 10). */

#define FC_FILTER_ROW_GRAIN ((size_t)8u)
#define FC_FILTER_PARALLEL_MIN_ROWS ((size_t)32u)

static int image_valid(const fc_image_t *img)
{
    size_t packed = 0;
    size_t tail = 0;
    size_t needed = 0;

    if (img == NULL || img->data == NULL || img->width == 0u || img->height == 0u) {
        return 0;
    }
    if (fc_image_stride_for_width(img->width, img->format, &packed) != FC_OK) {
        return 0;
    }
    if (img->stride < packed) {
        return 0;
    }
    if (img->data_size != 0u) {
        if (fc_checked_mul_size(img->stride, (size_t)(img->height - 1u), &tail) != FC_OK) {
            return 0;
        }
        if (fc_checked_add_size(tail, packed, &needed) != FC_OK) {
            return 0;
        }
        if (img->data_size < needed) {
            return 0;
        }
    }
    return 1;
}

static float clamp_unit_f(float v)
{
    if (!(v >= 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

static uint8_t clamp_round_double(double v)
{
    if (isnan(v)) {
        return 0u;
    }
    if (v <= 0.0) {
        return 0u;
    }
    if (v >= 255.0) {
        return 255u;
    }
    return (uint8_t)floor(v + 0.5);
}

static uint8_t adjust_channel(uint8_t v, int brightness, double contrast)
{
    double d = ((double)v / 255.0 - 0.5) * contrast + 0.5;
    double out = d * 255.0 + (double)brightness;
    return clamp_round_double(out);
}

/* ------------------------------------------------------------------ */
/* Parallel row helpers. All range functions below only touch rows in
 * [begin, end) of their output (plus read-only inputs), write every
 * byte of those rows, and allocate nothing, so they are safe to run
 * concurrently and safe to re-run serially after a failed parallel
 * dispatch (fc_parallel_for with a NULL pool falls back internally to
 * serial for the whole range, and our serial rerun is idempotent). */

static void fc_filter_run_rows(size_t rows, fc_range_fn fn, void *ctx)
{
    if (rows >= FC_FILTER_PARALLEL_MIN_ROWS) {
        /* Initialise the CPU feature cache on the calling thread so
         * worker threads never race the one-time detection when they
         * make their first kernel dispatch. */
        (void)fc_simd_current_backend();
        if (fc_parallel_for(NULL, rows, FC_FILTER_ROW_GRAIN, fn, ctx) == FC_OK) {
            return;
        }
    }
    fn(ctx, 0u, rows);
}

static size_t fc_filter_row_slots(size_t rows)
{
    if (rows < FC_FILTER_PARALLEL_MIN_ROWS) {
        return 1u;
    }
    return (rows + FC_FILTER_ROW_GRAIN - 1u) / FC_FILTER_ROW_GRAIN;
}

static fc_status_t fc_filter_alloc_array(size_t count, size_t elem_size, void **out)
{
    size_t bytes = 0u;
    fc_status_t st = FC_OK;
    void *ptr = NULL;

    *out = NULL;
    st = fc_checked_mul_size(count, elem_size, &bytes);
    if (st != FC_OK) {
        return st;
    }
    if (bytes == 0u) {
        bytes = elem_size;
    }
    ptr = fc_mem_alloc(NULL, bytes);
    if (ptr == NULL) {
        return FC_ERR_OOM;
    }
    *out = ptr;
    return FC_OK;
}

static fc_status_t fc_filter_plane_count(const fc_image_t *img, size_t *out)
{
    return fc_checked_mul_size((size_t)img->width, (size_t)img->height, out);
}

/* Extract one channel of img into a packed plane. */
typedef struct {
    const fc_image_t *img;
    uint8_t *plane;
    int channel;
    int channels;
} fc_filter_extract_ctx_t;

static void fc_filter_extract_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_extract_ctx_t *ctx = (fc_filter_extract_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        const uint8_t *srow = ctx->img->data + y * ctx->img->stride + (size_t)ctx->channel;
        uint8_t *drow = ctx->plane + y * (size_t)ctx->img->width;
        if (ctx->channels == 1) {
            /* Packed single-channel row is one width-byte copy (channel 0). */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(drow, srow, (size_t)ctx->img->width);
            continue;
        }
        {
            /* Same bytes in the same order; stepped pointer replaces the
             * per-sample multiply. */
            const uint8_t *sp = srow;
            const uint8_t *se = sp + (size_t)ctx->img->width * (size_t)ctx->channels;
            size_t step = (size_t)ctx->channels;
            uint8_t *dp = drow;
            for (; sp < se; sp += step) {
                *dp++ = *sp;
            }
        }
    }
}

/* Write one packed plane back into one channel of img. */
typedef struct {
    fc_image_t *img;
    const uint8_t *plane;
    int channel;
    int channels;
} fc_filter_write_ctx_t;

static void fc_filter_write_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_write_ctx_t *ctx = (fc_filter_write_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        uint8_t *drow = ctx->img->data + y * ctx->img->stride + (size_t)ctx->channel;
        const uint8_t *srow = ctx->plane + y * (size_t)ctx->img->width;
        if (ctx->channels == 1) {
            /* Packed single-channel row is one width-byte copy (channel 0). */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(drow, srow, (size_t)ctx->img->width);
            continue;
        }
        {
            /* Same bytes in the same order; stepped pointer replaces the
             * per-sample multiply. */
            uint8_t *dp = drow;
            uint8_t *de = dp + (size_t)ctx->img->width * (size_t)ctx->channels;
            size_t step = (size_t)ctx->channels;
            const uint8_t *sp = srow;
            for (; dp < de; dp += step) {
                *dp = *sp++;
            }
        }
    }
}

/* Extract one channel of img into a float plane. */
typedef struct {
    const fc_image_t *img;
    float *plane;
    int channel;
    int channels;
} fc_filter_extract_f_ctx_t;

static void fc_filter_extract_f_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_extract_f_ctx_t *ctx = (fc_filter_extract_f_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        float *dp = ctx->plane + y * (size_t)ctx->img->width;
        if (ctx->channels == 1) {
            /* Packed single-channel (GRAY8) row: contiguous conversion,
             * same bytes in the same order as the stepped loop below. */
            const uint8_t *sp = ctx->img->data + y * ctx->img->stride + (size_t)ctx->channel;
            const uint8_t *se = sp + (size_t)ctx->img->width;
            for (; sp < se; sp++) {
                *dp++ = (float)*sp;
            }
            continue;
        }
        /* Same bytes converted in the same order; stepped pointer replaces
         * the per-sample multiply (step 1 == contiguous). */
        {
            const uint8_t *sp = ctx->img->data + y * ctx->img->stride + (size_t)ctx->channel;
            const uint8_t *se = sp + (size_t)ctx->img->width * (size_t)ctx->channels;
            size_t step = (size_t)ctx->channels;
            for (; sp < se; sp += step) {
                *dp++ = (float)*sp;
            }
        }
    }
}

/* Write a float plane back into one channel of img (clamp + round). */
typedef struct {
    fc_image_t *img;
    const float *plane;
    int channel;
    int channels;
} fc_filter_write_f_ctx_t;

static void fc_filter_write_f_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_write_f_ctx_t *ctx = (fc_filter_write_f_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        const float *sp = ctx->plane + y * (size_t)ctx->img->width;
        if (ctx->channels == 1) {
            /* Packed single-channel (GRAY8) row: contiguous clamp/round,
             * same values in the same order as the stepped loop below. */
            uint8_t *dp = ctx->img->data + y * ctx->img->stride + (size_t)ctx->channel;
            uint8_t *de = dp + (size_t)ctx->img->width;
            for (; dp < de; dp++) {
                *dp = clamp_round_double((double)*sp++);
            }
            continue;
        }
        /* Same values in the same order; stepped pointer replaces the
         * per-sample multiply (step 1 == contiguous). */
        {
            uint8_t *dp = ctx->img->data + y * ctx->img->stride + (size_t)ctx->channel;
            uint8_t *de = dp + (size_t)ctx->img->width * (size_t)ctx->channels;
            size_t step = (size_t)ctx->channels;
            for (; dp < de; dp += step) {
                *dp = clamp_round_double((double)*sp++);
            }
        }
    }
}

/* Box H per row. Each row range uses the scratch slice selected by
 * begin / FC_FILTER_ROW_GRAIN; fc_parallel_for splits at grain
 * boundaries (or the serial call uses slot 0), and the buffer is sized
 * by fc_filter_row_slots() before any task runs. */
typedef struct {
    const uint8_t *src;
    uint8_t *dst;
    size_t width;
    uint32_t radius;
    uint32_t *scratch;
    size_t scratch_stride;
} fc_filter_box_h_ctx_t;

static void fc_filter_box_h_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_box_h_ctx_t *ctx = (fc_filter_box_h_ctx_t *)ctxv;
    size_t slot = begin / FC_FILTER_ROW_GRAIN;
    uint32_t *scratch = ctx->scratch + slot * ctx->scratch_stride;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        fc_k_box_h_plane(ctx->src + y * ctx->width, ctx->dst + y * ctx->width, ctx->width,
                         ctx->radius, scratch);
    }
}

/* Gaussian H per row (no scratch needed). */
typedef struct {
    const float *src;
    float *dst;
    size_t width;
    const float *weights;
    size_t kernel_len;
} fc_filter_gauss_h_ctx_t;

static void fc_filter_gauss_h_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_gauss_h_ctx_t *ctx = (fc_filter_gauss_h_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        fc_k_gauss_h_plane(ctx->src + y * ctx->width, ctx->dst + y * ctx->width, ctx->width,
                           ctx->weights, ctx->kernel_len);
    }
}

/* Grayscale per row via the agent-2 luma kernels (integer BT.601,
 * (299r + 587g + 114b + 500) / 1000; this can differ by at most 1 from
 * the previous double luma in fc_filter.c, and matches the pure-colour
 * values the tests check). Gray formats take the gray byte. */
typedef struct {
    const fc_image_t *src;
    fc_image_t *dst;
} fc_filter_gray_ctx_t;

static void fc_filter_gray_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_gray_ctx_t *ctx = (fc_filter_gray_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        const uint8_t *srow = ctx->src->data + y * ctx->src->stride;
        uint8_t *drow = ctx->dst->data + y * ctx->dst->stride;
        size_t width = (size_t)ctx->src->width;

        switch (ctx->src->format) {
        case FC_PIXFMT_GRAY8:
            /* One width-byte gray row between the validated src/dst pair. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(drow, srow, width);
            break;
        case FC_PIXFMT_GRAY_ALPHA8:
            fc_k_grayalpha_to_gray(srow, drow, width);
            break;
        case FC_PIXFMT_RGB24:
            fc_k_rgb3_to_gray(srow, drow, width, 0);
            break;
        case FC_PIXFMT_BGR24:
            fc_k_rgb3_to_gray(srow, drow, width, 1);
            break;
        case FC_PIXFMT_RGBA32:
            fc_k_rgba4_to_gray(srow, drow, width, 0);
            break;
        case FC_PIXFMT_BGRA32:
            fc_k_rgba4_to_gray(srow, drow, width, 1);
            break;
        default:
            /* One width-byte row of the validated dst image. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(drow, 0u, width);
            break;
        }
    }
}

/* Sharpen combine per row: src + amount * (src - blur), per raw byte
 * (all channels, alpha included, as before). */
typedef struct {
    const fc_image_t *src;
    const fc_image_t *blur;
    fc_image_t *dst;
    float amount;
    int channels;
} fc_filter_sharpen_ctx_t;

static void fc_filter_sharpen_range(void *ctxv, size_t begin, size_t end)
{
    fc_filter_sharpen_ctx_t *ctx = (fc_filter_sharpen_ctx_t *)ctxv;
    size_t y = 0u;

    for (y = begin; y < end; y++) {
        /* Same samples in the same order; sequential pointers replace the
         * per-sample index multiply. */
        const uint8_t *sp = ctx->src->data + y * ctx->src->stride;
        const uint8_t *bp = ctx->blur->data + y * ctx->blur->stride;
        uint8_t *dp = ctx->dst->data + y * ctx->dst->stride;
        const uint8_t *se = sp + (size_t)ctx->src->width * (size_t)ctx->channels;
        for (; sp < se; sp++, bp++, dp++) {
            double centre = (double)*sp;
            double blurred = (double)*bp;
            double val = centre;
            if (centre != blurred) {
                val = centre + (double)ctx->amount * (centre - blurred);
            }
            *dp = clamp_round_double(val);
        }
    }
}

fc_status_t fc_image_to_grayscale(const fc_image_t *src, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src)) {
        return FC_ERR_INVALID_ARG;
    }
    fc_image_t *dst = NULL;
    fc_status_t st = fc_image_create(src->width, src->height, FC_PIXFMT_GRAY8, &dst);
    if (st != FC_OK) {
        return st;
    }
    {
        fc_filter_gray_ctx_t ctx;
        ctx.src = src;
        ctx.dst = dst;
        fc_filter_run_rows((size_t)src->height, fc_filter_gray_range, &ctx);
    }
    *out = dst;
    return FC_OK;
}

/* Separable box blur on packed planes. dst must already be created
 * with src's dimensions and format. Bitwise identical to the previous
 * interleaved prefix-sum implementation: same per-pass integer sums,
 * edge replication and rounding, on planes holding the same bytes. */
static fc_status_t fc_filter_box_blur_into(const fc_image_t *src, uint32_t radius, fc_image_t *dst)
{
    int channels = fc_image_num_channels(src->format);
    size_t count = 0u;
    size_t slots = 0u;
    size_t scratch_h_count = 0u;
    uint8_t *plane_a = NULL;
    uint8_t *plane_b = NULL;
    uint32_t *scratch_h = NULL;
    uint32_t *scratch_v = NULL;
    fc_status_t st = FC_OK;
    int c = 0;

    st = fc_filter_plane_count(src, &count);
    if (st != FC_OK) {
        return st;
    }
    slots = fc_filter_row_slots((size_t)src->height);
    st = fc_checked_mul_size(slots, (size_t)src->width + 1u, &scratch_h_count);
    if (st != FC_OK) {
        return st;
    }
    st = fc_filter_alloc_array(count, sizeof(uint8_t), (void **)&plane_a);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array(count, sizeof(uint8_t), (void **)&plane_b);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array(scratch_h_count, sizeof(uint32_t), (void **)&scratch_h);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array((size_t)src->width, sizeof(uint32_t), (void **)&scratch_v);
    if (st != FC_OK) {
        goto done;
    }

    for (c = 0; c < channels; c++) {
        fc_filter_extract_ctx_t ex;
        fc_filter_box_h_ctx_t bh;
        fc_filter_write_ctx_t wr;

        ex.img = src;
        ex.plane = plane_a;
        ex.channel = c;
        ex.channels = channels;
        fc_filter_run_rows((size_t)src->height, fc_filter_extract_range, &ex);

        bh.src = plane_a;
        bh.dst = plane_b;
        bh.width = (size_t)src->width;
        bh.radius = radius;
        bh.scratch = scratch_h;
        bh.scratch_stride = (size_t)src->width + 1u;
        fc_filter_run_rows((size_t)src->height, fc_filter_box_h_range, &bh);

        fc_k_box_v_plane(plane_b, plane_a, (size_t)src->width, (size_t)src->height, radius,
                         scratch_v);

        wr.img = dst;
        wr.plane = plane_a;
        wr.channel = c;
        wr.channels = channels;
        fc_filter_run_rows((size_t)src->height, fc_filter_write_range, &wr);
    }

done:
    fc_mem_free(NULL, plane_a);
    fc_mem_free(NULL, plane_b);
    fc_mem_free(NULL, scratch_h);
    fc_mem_free(NULL, scratch_v);
    return st;
}

fc_status_t fc_image_box_blur(const fc_image_t *src, uint32_t radius, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src) || radius > 1024u) {
        return FC_ERR_INVALID_ARG;
    }
    if (radius == 0u) {
        return fc_image_clone(src, out);
    }
    fc_image_t *dst = NULL;
    fc_status_t st = fc_image_create(src->width, src->height, src->format, &dst);
    if (st != FC_OK) {
        return st;
    }
    st = fc_filter_box_blur_into(src, radius, dst);
    if (st != FC_OK) {
        fc_image_destroy(dst);
        return st;
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_gaussian_blur(const fc_image_t *src, double sigma, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src) || !(sigma > 0.0) || isnan(sigma) || isinf(sigma) != 0) {
        return FC_ERR_INVALID_ARG;
    }
    double r_d = ceil(3.0 * sigma);
    if (r_d < 1.0) {
        r_d = 1.0;
    }
    if (r_d > 64.0) {
        r_d = 64.0;
    }
    int radius = (int)r_d;
    int ksize = 2 * radius + 1;
    double *kernel = (double *)fc_mem_alloc(NULL, (size_t)ksize * sizeof(double));
    if (kernel == NULL) {
        return FC_ERR_OOM;
    }
    double ksum = 0.0;
    int i = 0;
    for (i = 0; i < ksize; i++) {
        double d = (double)(i - radius);
        double wgt = exp(-(d * d) / (2.0 * sigma * sigma));
        kernel[i] = wgt;
        ksum += wgt;
    }
    if (!(ksum > 0.0)) {
        fc_mem_free(NULL, kernel);
        return FC_ERR_INVALID_ARG;
    }
    for (i = 0; i < ksize; i++) {
        kernel[i] /= ksum;
    }

    /* NOTE: behaviour change vs wave 1 (allowed by the wave-2 spec):
     * the horizontal pass now stays in float instead of rounding to
     * uint8 in an intermediate image, so gaussian results can differ
     * by +-1 from the old output on some pixels. Uniform and impulse
     * properties are unchanged. */
    int channels = fc_image_num_channels(src->format);
    size_t count = 0u;
    float *kernel_f = NULL;
    float *plane_src = NULL;
    float *plane_tmp = NULL;
    float *plane_dst = NULL;
    float *scratch_row = NULL;
    fc_image_t *dst = NULL;
    fc_status_t st = FC_OK;
    int c = 0;

    st = fc_filter_plane_count(src, &count);
    if (st != FC_OK) {
        fc_mem_free(NULL, kernel);
        return st;
    }
    st = fc_filter_alloc_array((size_t)ksize, sizeof(float), (void **)&kernel_f);
    if (st != FC_OK) {
        goto done;
    }
    for (i = 0; i < ksize; i++) {
        kernel_f[i] = (float)kernel[i];
    }
    st = fc_image_create(src->width, src->height, src->format, &dst);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array(count, sizeof(float), (void **)&plane_src);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array(count, sizeof(float), (void **)&plane_tmp);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array(count, sizeof(float), (void **)&plane_dst);
    if (st != FC_OK) {
        goto done;
    }
    st = fc_filter_alloc_array((size_t)src->width, sizeof(float), (void **)&scratch_row);
    if (st != FC_OK) {
        goto done;
    }

    for (c = 0; c < channels; c++) {
        fc_filter_extract_f_ctx_t ex;
        fc_filter_gauss_h_ctx_t gh;
        fc_filter_write_f_ctx_t wr;

        ex.img = src;
        ex.plane = plane_src;
        ex.channel = c;
        ex.channels = channels;
        fc_filter_run_rows((size_t)src->height, fc_filter_extract_f_range, &ex);

        gh.src = plane_src;
        gh.dst = plane_tmp;
        gh.width = (size_t)src->width;
        gh.weights = kernel_f;
        gh.kernel_len = (size_t)ksize;
        fc_filter_run_rows((size_t)src->height, fc_filter_gauss_h_range, &gh);

        fc_k_gauss_v_plane(plane_tmp, plane_dst, (size_t)src->width, (size_t)src->height, kernel_f,
                           (size_t)ksize, scratch_row);

        wr.img = dst;
        wr.plane = plane_dst;
        wr.channel = c;
        wr.channels = channels;
        fc_filter_run_rows((size_t)src->height, fc_filter_write_f_range, &wr);
    }

done:
    fc_mem_free(NULL, kernel_f);
    fc_mem_free(NULL, plane_src);
    fc_mem_free(NULL, plane_tmp);
    fc_mem_free(NULL, plane_dst);
    fc_mem_free(NULL, scratch_row);
    fc_mem_free(NULL, kernel);
    if (st != FC_OK) {
        fc_image_destroy(dst);
        return st;
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_sharpen(const fc_image_t *src, float amount, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src) || !(amount >= 0.0f)) {
        return FC_ERR_INVALID_ARG;
    }
    if (amount == 0.0f) {
        return fc_image_clone(src, out);
    }
    /* Unsharp mask on the radius-1 box blur (the previous 3x3 mean is
     * the same kernel without the separable intermediate rounding, so
     * results can differ by +-1 from wave 1 on some pixels):
     * out = src + amount * (src - blur), per raw channel byte. */
    fc_image_t *blurred = NULL;
    fc_status_t st = fc_image_box_blur(src, 1u, &blurred);
    if (st != FC_OK) {
        return st;
    }
    fc_image_t *dst = NULL;
    st = fc_image_create(src->width, src->height, src->format, &dst);
    if (st != FC_OK) {
        fc_image_destroy(blurred);
        return st;
    }
    {
        fc_filter_sharpen_ctx_t ctx;
        ctx.src = src;
        ctx.blur = blurred;
        ctx.dst = dst;
        ctx.amount = amount;
        ctx.channels = fc_image_num_channels(src->format);
        fc_filter_run_rows((size_t)src->height, fc_filter_sharpen_range, &ctx);
    }
    fc_image_destroy(blurred);
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_edge_detect(const fc_image_t *src, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src)) {
        return FC_ERR_INVALID_ARG;
    }
    fc_image_t *gray = NULL;
    fc_status_t st = fc_image_to_grayscale(src, &gray);
    if (st != FC_OK) {
        return st;
    }
    fc_image_t *dst = NULL;
    size_t count = 0u;
    uint8_t *gray_plane = NULL;
    uint8_t *dst_plane = NULL;
    uint32_t y = 0u;

    st = fc_image_create(src->width, src->height, FC_PIXFMT_GRAY8, &dst);
    if (st != FC_OK) {
        fc_image_destroy(gray);
        return st;
    }
    st = fc_filter_plane_count(src, &count);
    if (st == FC_OK) {
        st = fc_filter_alloc_array(count, sizeof(uint8_t), (void **)&gray_plane);
    }
    if (st == FC_OK) {
        st = fc_filter_alloc_array(count, sizeof(uint8_t), (void **)&dst_plane);
    }
    if (st != FC_OK) {
        fc_mem_free(NULL, gray_plane);
        fc_mem_free(NULL, dst_plane);
        fc_image_destroy(dst);
        fc_image_destroy(gray);
        return st;
    }
    for (y = 0u; y < src->height; y++) {
        /* Plane holds width*height bytes (allocated above); one row copy. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(gray_plane + (size_t)y * (size_t)src->width, gray->data + (size_t)y * gray->stride,
               (size_t)src->width);
    }
    /* Same gx/gy definitions and clamped neighbours as the previous
     * implementation; the kernel's scalar sqrt/clamp matches it. */
    fc_k_sobel_plane(gray_plane, dst_plane, (size_t)src->width, (size_t)src->height);
    for (y = 0u; y < src->height; y++) {
        /* dst_plane holds width*height bytes; one width row per iteration. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst->data + (size_t)y * dst->stride, dst_plane + (size_t)y * (size_t)src->width,
               (size_t)src->width);
    }
    fc_mem_free(NULL, gray_plane);
    fc_mem_free(NULL, dst_plane);
    fc_image_destroy(gray);
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_adjust_brightness_contrast(fc_image_t *image, int brightness, float contrast)
{
    if (!image_valid(image) || brightness < -255 || brightness > 255 || !(contrast >= 0.0f)) {
        return FC_ERR_INVALID_ARG;
    }
    /* Packed row kernels for RGB24/RGBA32/GRAY8 (alpha untouched in
     * RGBA32); GRAY_ALPHA8/BGRA32/BGR24 keep the scalar get/set path. */
    if (image->format == FC_PIXFMT_RGB24 || image->format == FC_PIXFMT_RGBA32 ||
        image->format == FC_PIXFMT_GRAY8) {
        for (uint32_t y = 0; y < image->height; y++) {
            uint8_t *row = image->data + (size_t)y * image->stride;
            if (image->format == FC_PIXFMT_RGB24) {
                fc_k_brightness_contrast_rgb24(row, (size_t)image->width, brightness, contrast);
            } else if (image->format == FC_PIXFMT_RGBA32) {
                fc_k_brightness_contrast_rgba32(row, (size_t)image->width, brightness, contrast);
            } else {
                fc_k_brightness_contrast_gray8(row, (size_t)image->width, brightness, contrast);
            }
        }
        return FC_OK;
    }
    double con = (double)contrast;
    for (uint32_t y = 0; y < image->height; y++) {
        for (uint32_t x = 0; x < image->width; x++) {
            fc_pixel_t p = {0u, 0u, 0u, 0u};
            fc_status_t st = fc_image_get_pixel(image, x, y, &p);
            if (st != FC_OK) {
                return st;
            }
            fc_pixel_t q;
            q.r = adjust_channel(p.r, brightness, con);
            q.g = adjust_channel(p.g, brightness, con);
            q.b = adjust_channel(p.b, brightness, con);
            q.a = p.a;
            st = fc_image_set_pixel(image, x, y, q);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

fc_status_t fc_image_adjust_brightness_contrast_copy(const fc_image_t *src, int brightness,
                                                     float contrast, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src) || brightness < -255 || brightness > 255 || !(contrast >= 0.0f)) {
        return FC_ERR_INVALID_ARG;
    }
    fc_image_t *copy = NULL;
    fc_status_t st = fc_image_clone(src, &copy);
    if (st != FC_OK) {
        return st;
    }
    st = fc_image_adjust_brightness_contrast(copy, brightness, contrast);
    if (st != FC_OK) {
        fc_image_destroy(copy);
        return st;
    }
    *out = copy;
    return FC_OK;
}

fc_status_t fc_image_adjust_saturation(fc_image_t *image, float saturation)
{
    if (!image_valid(image) || !(saturation >= 0.0f)) {
        return FC_ERR_INVALID_ARG;
    }
    /* RGB24/RGBA32 via luma-blend kernels (BT.601 luma, alpha untouched);
     * other formats keep the HSV get/set path (gray stays a no-op). */
    if (image->format == FC_PIXFMT_RGB24 || image->format == FC_PIXFMT_RGBA32) {
        for (uint32_t y = 0; y < image->height; y++) {
            uint8_t *row = image->data + (size_t)y * image->stride;
            if (image->format == FC_PIXFMT_RGB24) {
                fc_k_saturation_rgb24(row, (size_t)image->width, saturation);
            } else {
                fc_k_saturation_rgba32(row, (size_t)image->width, saturation);
            }
        }
        return FC_OK;
    }
    for (uint32_t y = 0; y < image->height; y++) {
        for (uint32_t x = 0; x < image->width; x++) {
            fc_pixel_t p = {0u, 0u, 0u, 0u};
            fc_status_t st = fc_image_get_pixel(image, x, y, &p);
            if (st != FC_OK) {
                return st;
            }
            fc_hsv_t hsv;
            fc_rgb_to_hsv(p.r, p.g, p.b, &hsv);
            hsv.s = clamp_unit_f(hsv.s * saturation);
            fc_pixel_t q;
            fc_hsv_to_rgb(&hsv, &q);
            q.a = p.a;
            st = fc_image_set_pixel(image, x, y, q);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

fc_status_t fc_image_adjust_saturation_copy(const fc_image_t *src, float saturation,
                                            fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!image_valid(src) || !(saturation >= 0.0f)) {
        return FC_ERR_INVALID_ARG;
    }
    fc_image_t *copy = NULL;
    fc_status_t st = fc_image_clone(src, &copy);
    if (st != FC_OK) {
        return st;
    }
    st = fc_image_adjust_saturation(copy, saturation);
    if (st != FC_OK) {
        fc_image_destroy(copy);
        return st;
    }
    *out = copy;
    return FC_OK;
}

fc_pixel_t fc_alpha_blend_pixel(fc_pixel_t fg, fc_pixel_t bg, float opacity)
{
    fc_pixel_t result = {0u, 0u, 0u, 0u};
    float op = clamp_unit_f(opacity);
    double fa = ((double)fg.a / 255.0) * (double)op;
    double ba = (double)bg.a / 255.0;
    double oa = fa + ba * (1.0 - fa);
    if (!(oa > 0.0)) {
        return result;
    }
    double r = ((double)fg.r * fa + (double)bg.r * ba * (1.0 - fa)) / oa;
    double g = ((double)fg.g * fa + (double)bg.g * ba * (1.0 - fa)) / oa;
    double b = ((double)fg.b * fa + (double)bg.b * ba * (1.0 - fa)) / oa;
    result.r = clamp_round_double(r);
    result.g = clamp_round_double(g);
    result.b = clamp_round_double(b);
    result.a = clamp_round_double(oa * 255.0);
    return result;
}

/* opacity outside [0,1] is an error (FC_ERR_INVALID_ARG), not clamped. */
fc_status_t fc_image_alpha_composite(fc_image_t *dst, const fc_image_t *src, int32_t dst_x,
                                     int32_t dst_y, float opacity)
{
    if (!image_valid(dst) || !image_valid(src) || !(opacity >= 0.0f) || opacity > 1.0f ||
        isnan((double)opacity)) {
        return FC_ERR_INVALID_ARG;
    }
    fc_image_t *snapshot = NULL;
    const fc_image_t *eff_src = src;
    if (dst == src) {
        fc_status_t st = fc_image_clone(src, &snapshot);
        if (st != FC_OK) {
            return st;
        }
        eff_src = snapshot;
    }
    int64_t dx0 = (int64_t)dst_x;
    int64_t dy0 = (int64_t)dst_y;
    int64_t dst_x0 = dx0 < 0 ? 0 : dx0;
    int64_t dst_y0 = dy0 < 0 ? 0 : dy0;
    int64_t src_x0 = dst_x0 - dx0;
    int64_t src_y0 = dst_y0 - dy0;
    if (dst_x0 >= (int64_t)dst->width || dst_y0 >= (int64_t)dst->height) {
        fc_image_destroy(snapshot);
        return FC_OK;
    }
    int64_t overlap_w = (int64_t)eff_src->width - src_x0;
    int64_t dst_remain_w = (int64_t)dst->width - dst_x0;
    if (dst_remain_w < overlap_w) {
        overlap_w = dst_remain_w;
    }
    int64_t overlap_h = (int64_t)eff_src->height - src_y0;
    int64_t dst_remain_h = (int64_t)dst->height - dst_y0;
    if (dst_remain_h < overlap_h) {
        overlap_h = dst_remain_h;
    }
    if (overlap_w <= 0 || overlap_h <= 0) {
        fc_image_destroy(snapshot);
        return FC_OK;
    }
    if (dst->format == FC_PIXFMT_RGBA32 && eff_src->format == FC_PIXFMT_RGBA32) {
        for (int64_t row = 0; row < overlap_h; row++) {
            uint8_t *drow = dst->data + (size_t)(dst_y0 + row) * dst->stride + (size_t)dst_x0 * 4u;
            const uint8_t *srow =
                eff_src->data + (size_t)(src_y0 + row) * eff_src->stride + (size_t)src_x0 * 4u;
            fc_k_alpha_blend_rgba32(drow, srow, (size_t)overlap_w, opacity);
        }
        fc_image_destroy(snapshot);
        return FC_OK;
    }
    for (int64_t row = 0; row < overlap_h; row++) {
        uint32_t dy = (uint32_t)(dst_y0 + row);
        uint32_t sy = (uint32_t)(src_y0 + row);
        for (int64_t col = 0; col < overlap_w; col++) {
            uint32_t dx = (uint32_t)(dst_x0 + col);
            uint32_t sx = (uint32_t)(src_x0 + col);
            fc_pixel_t bg = {0u, 0u, 0u, 0u};
            fc_pixel_t fg = {0u, 0u, 0u, 0u};
            fc_status_t st = fc_image_get_pixel(dst, dx, dy, &bg);
            if (st == FC_OK) {
                st = fc_image_get_pixel(eff_src, sx, sy, &fg);
            }
            if (st != FC_OK) {
                fc_image_destroy(snapshot);
                return st;
            }
            fc_pixel_t blended = fc_alpha_blend_pixel(fg, bg, opacity);
            st = fc_image_set_pixel(dst, dx, dy, blended);
            if (st != FC_OK) {
                fc_image_destroy(snapshot);
                return st;
            }
        }
    }
    fc_image_destroy(snapshot);
    return FC_OK;
}
