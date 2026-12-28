#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_transform.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../simd/fc_k_resize.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_thread.h"

/* Separable resize over a channel-planar float intermediate:
 *   horizontal-first: bytes --H--> tmp planes (src_h x dst_w)
 *                     --V--> bytes
 *   vertical-first:   bytes --V--> tmp planes (dst_h x src_w)
 *                     --H--> bytes
 * whichever intermediate is smaller runs first (as before). The
 * resampling itself lives in the fc_k_resize_* kernels, whose weight
 * math (center=(d+0.5)*scale-0.5, support widening on downscale,
 * clamped edge taps, renormalisation) matches the former scalar
 * implementation. Rows are independent, so the H pass (per src row)
 * and V pass (per dst row, via the kernel range form) are
 * parallelised with fc_parallel_for for >= 32 rows, grain 8; smaller
 * images run the same range function serially. Parallel output is
 * therefore identical to serial output. */

#define FC_RESIZE_MAX_CHANNELS 4
#define FC_RESIZE_PARALLEL_MIN_ROWS 32u
#define FC_RESIZE_PARALLEL_GRAIN 8u

static fc_status_t fc_resize_mul_size(size_t a, size_t b, size_t *out)
{
    if (a != 0u && b > SIZE_MAX / a) {
        return FC_ERR_OVERFLOW;
    }
    *out = a * b;
    return FC_OK;
}

static fc_status_t fc_resize_validate(const fc_image_t *image, int *channels_out)
{
    if (image == NULL || image->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->width == 0u || image->height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    int channels = fc_image_num_channels(image->format);
    if (channels <= 0 || channels > FC_RESIZE_MAX_CHANNELS) {
        return FC_ERR_INVALID_FORMAT;
    }
    uint64_t row_bytes = (uint64_t)image->width * (uint64_t)channels;
    if (row_bytes > (uint64_t)SIZE_MAX) {
        return FC_ERR_OVERFLOW;
    }
    if ((uint64_t)image->stride < row_bytes) {
        return FC_ERR_INVALID_ARG;
    }
    if (channels_out != NULL) {
        *channels_out = channels;
    }
    return FC_OK;
}

static uint8_t fc_resize_round_to_byte(float value)
{
    double v = (double)value;
    if (!(v > 0.0)) {
        return 0u;
    }
    if (v >= 255.0) {
        return 255u;
    }
    return (uint8_t)(v + 0.5); /* v <= 255 here, truncation == floor(v+0.5) for v>=0 */
}

/* Run fn over [0, rows): parallel for >= 32 rows, serial below. */
static void fc_resize_run_rows(size_t rows, fc_range_fn fn, void *ctx)
{
    if (rows >= FC_RESIZE_PARALLEL_MIN_ROWS) {
        /* fc_parallel_for runs serially itself if its pool cannot be
           created and returns FC_OK either way. */
        (void)fc_parallel_for(NULL, rows, FC_RESIZE_PARALLEL_GRAIN, fn, ctx);
    } else {
        fn(ctx, 0u, rows);
    }
}

/* Preallocated row-scratch slots for parallel workers. fc_mem stats
 * counters are plain (non-atomic), so worker threads must not call
 * fc_mem_alloc/free: the pool blocks are allocated/freed serially by
 * the caller and workers only claim a slot via an atomic counter.
 * Claiming past the slot count returns NULL and the range functions
 * fall back to a no-allocation dot product for that chunk. */
typedef struct {
    float *block;
    size_t elems_per_slot;
    size_t slot_count;
    _Atomic size_t next;
} fc_resize_scratch_pool_t;

static fc_status_t fc_resize_scratch_pool_init(fc_resize_scratch_pool_t *pool, size_t rows,
                                               size_t elems_per_slot)
{
    pool->block = NULL;
    pool->elems_per_slot = elems_per_slot;
    pool->slot_count = 0u;
    atomic_init(&pool->next, 0u);
    if (rows == 0u || elems_per_slot == 0u) {
        return FC_OK;
    }
    size_t workers = fc_thread_hardware_concurrency();
    if (workers == 0u) {
        workers = 1u;
    }
    if (workers > 32u) {
        workers = 32u;
    }
    size_t chunks_upper = (rows + (FC_RESIZE_PARALLEL_GRAIN - 1u)) / FC_RESIZE_PARALLEL_GRAIN;
    size_t slots = workers * 4u;
    if (slots > chunks_upper) {
        slots = chunks_upper;
    }
    if (slots == 0u) {
        slots = 1u;
    }
    size_t elems = 0u;
    size_t bytes = 0u;
    fc_status_t status = fc_resize_mul_size(slots, elems_per_slot, &elems);
    if (status == FC_OK) {
        status = fc_resize_mul_size(elems, sizeof(float), &bytes);
    }
    if (status != FC_OK) {
        return status;
    }
    pool->block = (float *)fc_mem_alloc(NULL, bytes);
    if (pool->block == NULL) {
        return FC_ERR_OOM;
    }
    pool->slot_count = slots;
    return FC_OK;
}

static float *fc_resize_scratch_claim(fc_resize_scratch_pool_t *pool)
{
    if (pool == NULL || pool->block == NULL) {
        return NULL;
    }
    size_t i = atomic_fetch_add_explicit(&pool->next, 1u, memory_order_relaxed);
    if (i >= pool->slot_count) {
        return NULL;
    }
    return pool->block + i * pool->elems_per_slot;
}

/* ---- prebuilt horizontal tap table (wave 11) ---- */

/* Horizontal tap weights depend only on the dst index, not on the row
 * or channel, but the H kernels were called once per row per channel
 * and re-evaluated every tap (two sin() calls per tap for lanczos) on
 * each call. This table evaluates them once per dst position for the
 * whole resize and is reused read-only by every worker. It stores the
 * raw double weights, clamped indices, weight sums, tap counts and
 * nearest-fallback indices the kernels already computed per call, plus
 * the bilinear lerp parameters the upscale fast paths use, so each
 * backend replays its own arithmetic on identical values and its
 * output does not change. The dispatched table wrapper lives in
 * fc_k_resize_scalar.c (the dispatch TU and fc_k_resize.h are outside
 * this wave's file set); it selects the same backend the plain
 * fc_k_resize_h_f32 wrapper would. Past an entry cap, or on allocation
 * failure, valid stays 0 and the per-row kernels run as before. */
typedef struct {
    size_t *idx;
    double *weights;
    double *sums;
    size_t *cnt;
    size_t *nearest;
    size_t *l0;
    size_t *l1;
    float *frac;
    size_t stride;
    int valid;
} fc_resize_h_table_t;

void fc_k_resize_h_f32_table(const float *src, float *dst, size_t src_len, size_t dst_len,
                             int kind, const size_t *t_idx, const double *t_w,
                             const double *t_sum, const size_t *t_cnt, const size_t *t_nearest,
                             const size_t *t_l0, const size_t *t_l1, const float *t_frac,
                             size_t t_stride);

static void fc_resize_h_table_free(fc_resize_h_table_t *table)
{
    fc_mem_free(NULL, table->idx);
    fc_mem_free(NULL, table->weights);
    fc_mem_free(NULL, table->sums);
    fc_mem_free(NULL, table->cnt);
    fc_mem_free(NULL, table->nearest);
    fc_mem_free(NULL, table->l0);
    fc_mem_free(NULL, table->l1);
    fc_mem_free(NULL, table->frac);
    memset(table, 0, sizeof(*table));
}

static void fc_resize_h_table_build(size_t src_len, size_t dst_len, int kind,
                                    fc_resize_h_table_t *table)
{
    memset(table, 0, sizeof(*table));
    if (src_len <= 1u || dst_len == 0u) {
        return;
    }
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    size_t stride = 0u;
    if (2.0 * params.radius + 3.0 <= 9007199254740992.0) {
        /* Same +4 slack as the vertical tables: taps per dst position
         * are at most ceil(2r)+1 in exact arithmetic, and the extra
         * absorbs endpoint rounding in the tap range. */
        stride = (size_t)ceil(2.0 * params.radius) + 4u;
    }
    if (stride == 0u || stride > ((size_t)1u << 20) || dst_len > (((size_t)1u << 20) / stride)) {
        return;
    }
    size_t total = dst_len * stride;
    size_t bytes = 0u;
    int lerp_needed = (kind == FC_K_RESIZE_BILINEAR && src_len <= dst_len);
    if (fc_resize_mul_size(total, sizeof(size_t), &bytes) != FC_OK) {
        return;
    }
    table->idx = (size_t *)fc_mem_alloc(NULL, bytes);
    if (fc_resize_mul_size(total, sizeof(double), &bytes) == FC_OK) {
        table->weights = (double *)fc_mem_alloc(NULL, bytes);
    }
    if (fc_resize_mul_size(dst_len, sizeof(double), &bytes) == FC_OK) {
        table->sums = (double *)fc_mem_alloc(NULL, bytes);
    }
    if (fc_resize_mul_size(dst_len, sizeof(size_t), &bytes) == FC_OK) {
        table->cnt = (size_t *)fc_mem_alloc(NULL, bytes);
    }
    if (fc_resize_mul_size(dst_len, sizeof(size_t), &bytes) == FC_OK) {
        table->nearest = (size_t *)fc_mem_alloc(NULL, bytes);
    }
    if (fc_resize_mul_size(dst_len, sizeof(size_t), &bytes) == FC_OK) {
        table->l0 = (size_t *)fc_mem_alloc(NULL, bytes);
    }
    if (fc_resize_mul_size(dst_len, sizeof(size_t), &bytes) == FC_OK) {
        table->l1 = (size_t *)fc_mem_alloc(NULL, bytes);
    }
    if (fc_resize_mul_size(dst_len, sizeof(float), &bytes) == FC_OK) {
        table->frac = (float *)fc_mem_alloc(NULL, bytes);
    }
    table->stride = stride;
    if (table->idx == NULL || table->weights == NULL || table->sums == NULL ||
        table->cnt == NULL || table->nearest == NULL || table->l0 == NULL || table->l1 == NULL ||
        table->frac == NULL) {
        fc_resize_h_table_free(table);
        return;
    }
    size_t d = 0u;
    for (; d < dst_len; d++) {
        table->nearest[d] = fc_k_resize_nearest_index(d, src_len, dst_len);
        if (lerp_needed) {
            fc_k_resize_bilinear_lerp(d, src_len, dst_len, &table->l0[d], &table->l1[d],
                                      &table->frac[d]);
        }
        double center = fc_k_resize_center(d, params.scale);
        int64_t first = 0;
        int64_t last = 0;
        fc_k_resize_tap_range(center, params.radius, &first, &last);
        double sum = 0.0;
        size_t cnt = 0u;
        int64_t s = 0;
        size_t *row_idx = table->idx + d * stride;
        double *row_w = table->weights + d * stride;
        for (s = first; s <= last; s++) {
            double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
            if (w == 0.0) {
                continue;
            }
            if (cnt >= stride) {
                /* Cannot happen by the stride bound; fall back to the
                 * per-row kernels rather than write past the table. */
                fc_resize_h_table_free(table);
                return;
            }
            sum += w;
            row_w[cnt] = w;
            row_idx[cnt] = fc_k_resize_clamp_index(s, src_len);
            cnt++;
        }
        table->sums[d] = sum;
        table->cnt[d] = cnt;
    }
    table->valid = 1;
}

static void fc_resize_h_apply(const float *src, float *dst, size_t src_len, size_t dst_len,
                              int kind, const fc_resize_h_table_t *table)
{
    if (table != NULL && table->valid) {
        fc_k_resize_h_f32_table(src, dst, src_len, dst_len, kind, table->idx, table->weights,
                                table->sums, table->cnt, table->nearest, table->l0, table->l1,
                                table->frac, table->stride);
    } else {
        fc_k_resize_h_f32(src, dst, src_len, dst_len, kind);
    }
}

/* ---- horizontal bytes -> float plane (horizontal-first pass 1) ---- */

typedef struct {
    const fc_image_t *src;
    float *tmp;       /* channel-planar, plane stride tmp_width */
    size_t tmp_width; /* == dst width */
    size_t plane_elems;
    int channels;
    int kind;
    const fc_resize_h_table_t *htable;
    fc_resize_scratch_pool_t *pool;
} fc_resize_hb_ctx_t;

/* Byte-row equivalent of fc_k_resize_h_dot_scalar, used only if the
 * deinterleave scratch cannot be allocated inside a worker. */
static float fc_resize_h_byte_dot(const uint8_t *row, int channels, int channel, size_t src_len,
                                  size_t dst_len, size_t dst_index, int kind)
{
    fc_k_tap_params_t params = fc_k_resize_tap_params(src_len, dst_len, kind);
    double center = fc_k_resize_center(dst_index, params.scale);
    int64_t first = 0;
    int64_t last = 0;
    fc_k_resize_tap_range(center, params.radius, &first, &last);
    double sum = 0.0;
    int64_t s = 0;
    for (s = first; s <= last; s++) {
        double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
        if (w != 0.0) {
            sum += w;
        }
    }
    double sum_abs = sum < 0.0 ? -sum : sum;
    if (sum_abs < 1e-12) {
        size_t idx = fc_k_resize_nearest_index(dst_index, src_len, dst_len);
        return (float)row[idx * (size_t)channels + (size_t)channel];
    }
    double acc = 0.0;
    for (s = first; s <= last; s++) {
        double w = fc_k_resize_kernel_eval(kind, ((double)s - center) / params.support);
        if (w != 0.0) {
            size_t idx = fc_k_resize_clamp_index(s, src_len);
            acc += (w / sum) * (double)row[idx * (size_t)channels + (size_t)channel];
        }
    }
    return (float)acc;
}

static void fc_resize_hb_range(void *ctx_ptr, size_t begin, size_t end)
{
    fc_resize_hb_ctx_t *ctx = (fc_resize_hb_ctx_t *)ctx_ptr;
    float *scratch = fc_resize_scratch_claim(ctx->pool);
    size_t y = 0;
    for (y = begin; y < end; y++) {
        const uint8_t *row = ctx->src->data + y * ctx->src->stride;
        int c = 0;
        for (c = 0; c < ctx->channels; c++) {
            float *plane_row = ctx->tmp + (size_t)c * ctx->plane_elems + y * ctx->tmp_width;
            if (scratch != NULL) {
                /* Same bytes converted in the same order; stepped pointer
                 * replaces the per-sample multiply (step 1 == contiguous). */
                const uint8_t *sp = row + (size_t)c;
                const uint8_t *se = sp + (size_t)ctx->src->width * (size_t)ctx->channels;
                size_t step = (size_t)ctx->channels;
                float *dp = scratch;
                for (; sp < se; sp += step) {
                    *dp++ = (float)*sp;
                }
                fc_resize_h_apply(scratch, plane_row, (size_t)ctx->src->width, ctx->tmp_width,
                                  ctx->kind, ctx->htable);
            } else {
                size_t dx = 0;
                for (dx = 0u; dx < ctx->tmp_width; dx++) {
                    plane_row[dx] =
                        fc_resize_h_byte_dot(row, ctx->channels, c, (size_t)ctx->src->width,
                                             ctx->tmp_width, dx, ctx->kind);
                }
            }
        }
    }
}

/* ---- vertical float plane -> float plane (range over dst rows) ---- */

typedef struct {
    const float *src_plane;
    float *dst_plane;
    size_t width;
    size_t src_len;
    size_t dst_len;
    int kind;
} fc_resize_v_ctx_t;

static void fc_resize_v_range(void *ctx_ptr, size_t begin, size_t end)
{
    fc_resize_v_ctx_t *ctx = (fc_resize_v_ctx_t *)ctx_ptr;
    fc_k_resize_v_f32_range(ctx->src_plane, ctx->width, ctx->src_len, ctx->dst_plane, ctx->dst_len,
                            ctx->kind, begin, end);
}

/* ---- horizontal float plane -> bytes (vertical-first pass 2) ---- */

typedef struct {
    const float *tmp; /* channel-planar */
    size_t tmp_width; /* == src width */
    size_t plane_elems;
    fc_image_t *dst;
    int channels;
    int kind;
    const fc_resize_h_table_t *htable;
    fc_resize_scratch_pool_t *pool;
} fc_resize_hf_ctx_t;

static void fc_resize_hf_range(void *ctx_ptr, size_t begin, size_t end)
{
    fc_resize_hf_ctx_t *ctx = (fc_resize_hf_ctx_t *)ctx_ptr;
    float *scratch = fc_resize_scratch_claim(ctx->pool);
    size_t y = 0;
    for (y = begin; y < end; y++) {
        uint8_t *dst_row = ctx->dst->data + y * ctx->dst->stride;
        int c = 0;
        for (c = 0; c < ctx->channels; c++) {
            const float *tmp_row = ctx->tmp + (size_t)c * ctx->plane_elems + y * ctx->tmp_width;
            if (scratch != NULL) {
                fc_resize_h_apply(tmp_row, scratch, ctx->tmp_width, (size_t)ctx->dst->width,
                                  ctx->kind, ctx->htable);
                /* Same values in the same order; stepped pointer replaces
                 * the per-sample multiply (step 1 == contiguous). */
                uint8_t *dp = dst_row + (size_t)c;
                uint8_t *de = dp + (size_t)ctx->dst->width * (size_t)ctx->channels;
                size_t step = (size_t)ctx->channels;
                const float *sp = scratch;
                for (; dp < de; dp += step) {
                    *dp = fc_resize_round_to_byte(*sp++);
                }
            } else {
                size_t x = 0;
                for (x = 0u; x < (size_t)ctx->dst->width; x++) {
                    dst_row[x * (size_t)ctx->channels + (size_t)c] =
                        fc_resize_round_to_byte(fc_k_resize_h_dot_scalar(
                            tmp_row, ctx->tmp_width, (size_t)ctx->dst->width, x, ctx->kind));
                }
            }
        }
    }
}

/* ---- nearest ---- */

typedef struct {
    const fc_image_t *src;
    fc_image_t *dst;
    const uint32_t *col_map;
    int channels;
} fc_resize_nearest_ctx_t;

static void fc_resize_nearest_range(void *ctx_ptr, size_t begin, size_t end)
{
    fc_resize_nearest_ctx_t *ctx = (fc_resize_nearest_ctx_t *)ctx_ptr;
    size_t dy = 0;
    for (dy = begin; dy < end; dy++) {
        size_t sy =
            fc_k_resize_nearest_index(dy, (size_t)ctx->src->height, (size_t)ctx->dst->height);
        const uint8_t *src_row = ctx->src->data + sy * ctx->src->stride;
        uint8_t *dst_row = ctx->dst->data + dy * ctx->dst->stride;
        fc_k_nearest_px_row(src_row, ctx->col_map, dst_row, (size_t)ctx->dst->width,
                            (size_t)ctx->channels);
    }
}

static fc_status_t fc_resize_nearest(const fc_image_t *src, int channels, fc_image_t *dst)
{
    if (dst->width == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    uint32_t *col_map = (uint32_t *)fc_mem_alloc(NULL, (size_t)dst->width * sizeof(uint32_t));
    if (col_map == NULL) {
        return FC_ERR_OOM;
    }
    uint32_t dx = 0;
    for (dx = 0u; dx < dst->width; dx++) {
        col_map[dx] =
            (uint32_t)fc_k_resize_nearest_index((size_t)dx, (size_t)src->width, (size_t)dst->width);
    }
    fc_resize_nearest_ctx_t ctx;
    ctx.src = src;
    ctx.dst = dst;
    ctx.col_map = col_map;
    ctx.channels = channels;
    fc_resize_run_rows((size_t)dst->height, fc_resize_nearest_range, &ctx);
    fc_mem_free(NULL, col_map);
    return FC_OK;
}

fc_status_t fc_image_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                            fc_resize_filter_t filter, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (filter != FC_RESIZE_NEAREST && filter != FC_RESIZE_BILINEAR &&
        filter != FC_RESIZE_BICUBIC && filter != FC_RESIZE_LANCZOS) {
        return FC_ERR_INVALID_ARG;
    }
    int channels = 0;
    fc_status_t status = fc_resize_validate(src, &channels);
    if (status != FC_OK) {
        return status;
    }
    status = fc_image_validate_dimensions(width, height);
    if (status != FC_OK) {
        return status;
    }

    fc_image_t *dst = NULL;
    status = fc_image_create(width, height, src->format, &dst);
    if (status != FC_OK) {
        return status;
    }

    if (filter == FC_RESIZE_NEAREST) {
        status = fc_resize_nearest(src, channels, dst);
        if (status == FC_OK) {
            *out = dst;
            dst = NULL;
        }
        fc_image_destroy(dst);
        return status;
    }

    int kind = FC_K_RESIZE_BILINEAR;
    if (filter == FC_RESIZE_BICUBIC) {
        kind = FC_K_RESIZE_BICUBIC;
    } else if (filter == FC_RESIZE_LANCZOS) {
        kind = FC_K_RESIZE_LANCZOS;
    }

    /* Separable resampling: run the pass that produces the smaller float
       intermediate (src_h*dst_w vs dst_h*src_w) first. */
    uint32_t tmp_width = width;
    uint32_t tmp_height = src->height;
    int horizontal_first = 1;
    uint64_t horizontal_pixels = (uint64_t)src->height * (uint64_t)width;
    uint64_t vertical_pixels = (uint64_t)height * (uint64_t)src->width;
    if (vertical_pixels < horizontal_pixels) {
        horizontal_first = 0;
        tmp_width = src->width;
        tmp_height = height;
    }

    float *tmp = NULL;
    float *plane = NULL;
    fc_resize_h_table_t htable;
    memset(&htable, 0, sizeof(htable));
    /* Build the shared horizontal tap table once for this geometry;
     * both pass orders resample src->width -> width horizontally.
     * Build failure (cap or OOM) leaves valid==0 and the per-row
     * kernels run unchanged. */
    fc_resize_h_table_build((size_t)src->width, (size_t)width, kind, &htable);
    size_t plane_elems = 0u;
    size_t tmp_bytes = 0u;
    size_t count = 0u;
    status = fc_resize_mul_size((size_t)tmp_width, (size_t)tmp_height, &plane_elems);
    if (status == FC_OK) {
        status = fc_resize_mul_size(plane_elems, (size_t)channels, &count);
    }
    if (status == FC_OK) {
        status = fc_resize_mul_size(count, sizeof(float), &tmp_bytes);
    }
    if (status == FC_OK) {
        tmp = (float *)fc_mem_alloc(NULL, tmp_bytes);
        if (tmp == NULL) {
            status = FC_ERR_OOM;
        }
    }

    if (status == FC_OK && horizontal_first) {
        fc_resize_hb_ctx_t hb;
        hb.src = src;
        hb.tmp = tmp;
        hb.tmp_width = (size_t)tmp_width;
        hb.plane_elems = plane_elems;
        hb.channels = channels;
        hb.kind = kind;
        hb.htable = &htable;
        fc_resize_scratch_pool_t hb_pool;
        status = fc_resize_scratch_pool_init(&hb_pool, (size_t)src->height, (size_t)src->width);
        if (status == FC_OK) {
            hb.pool = &hb_pool;
            fc_resize_run_rows((size_t)src->height, fc_resize_hb_range, &hb);
            fc_mem_free(NULL, hb_pool.block);
        }

        /* Guard the vertical pass on the horizontal pass having run: if
           the scratch-pool init above failed, tmp is still uninitialized
           and must never reach fc_resize_v_range. The status assignments
           inside this block overwrite only FC_OK (wave8 #3). */
        if (status == FC_OK) {
            /* One dst plane (one channel at a time), reused per channel. */
            size_t plane_bytes = 0u;
            status = fc_resize_mul_size((size_t)width, (size_t)height, &count);
            if (status == FC_OK) {
                status = fc_resize_mul_size(count, sizeof(float), &plane_bytes);
            }
            if (status == FC_OK) {
                plane = (float *)fc_mem_alloc(NULL, plane_bytes);
                if (plane == NULL) {
                    status = FC_ERR_OOM;
                }
            }
            int c = 0;
            for (c = 0; status == FC_OK && c < channels; c++) {
                fc_resize_v_ctx_t vctx;
                vctx.src_plane = tmp + (size_t)c * plane_elems;
                vctx.dst_plane = plane;
                vctx.width = (size_t)width;
                vctx.src_len = (size_t)src->height;
                vctx.dst_len = (size_t)height;
                vctx.kind = kind;
                fc_resize_run_rows((size_t)height, fc_resize_v_range, &vctx);
                uint32_t y = 0;
                for (y = 0u; y < height; y++) {
                    /* Same values in the same order; stepped pointer
                     * replaces the per-sample multiply. */
                    uint8_t *dp = dst->data + (size_t)y * dst->stride + (size_t)c;
                    uint8_t *de = dp + (size_t)width * (size_t)channels;
                    size_t step = (size_t)channels;
                    const float *sp = plane + (size_t)y * (size_t)width;
                    for (; dp < de; dp += step) {
                        *dp = fc_resize_round_to_byte(*sp++);
                    }
                }
            }
        }
    } else if (status == FC_OK) {
        /* Vertical-first: deinterleave one source plane at a time. */
        size_t plane_bytes = 0u;
        status = fc_resize_mul_size((size_t)src->width, (size_t)src->height, &count);
        if (status == FC_OK) {
            status = fc_resize_mul_size(count, sizeof(float), &plane_bytes);
        }
        if (status == FC_OK) {
            plane = (float *)fc_mem_alloc(NULL, plane_bytes);
            if (plane == NULL) {
                status = FC_ERR_OOM;
            }
        }
        int c = 0;
        for (c = 0; status == FC_OK && c < channels; c++) {
            uint32_t y = 0;
            for (y = 0u; y < src->height; y++) {
                /* Same bytes converted in the same order; stepped pointer
                 * replaces the per-sample multiply (step 1 == contiguous). */
                const uint8_t *sp = src->data + (size_t)y * src->stride + (size_t)c;
                const uint8_t *se = sp + (size_t)src->width * (size_t)channels;
                size_t step = (size_t)channels;
                float *dp = plane + (size_t)y * (size_t)src->width;
                for (; sp < se; sp += step) {
                    *dp++ = (float)*sp;
                }
            }
            fc_resize_v_ctx_t vctx;
            vctx.src_plane = plane;
            vctx.dst_plane = tmp + (size_t)c * plane_elems;
            vctx.width = (size_t)src->width;
            vctx.src_len = (size_t)src->height;
            vctx.dst_len = (size_t)height;
            vctx.kind = kind;
            fc_resize_run_rows((size_t)height, fc_resize_v_range, &vctx);
        }
        if (status == FC_OK) {
            fc_resize_hf_ctx_t hf;
            hf.tmp = tmp;
            hf.tmp_width = (size_t)tmp_width;
            hf.plane_elems = plane_elems;
            hf.dst = dst;
            hf.channels = channels;
            hf.kind = kind;
            hf.htable = &htable;
            fc_resize_scratch_pool_t hf_pool;
            status = fc_resize_scratch_pool_init(&hf_pool, (size_t)height, (size_t)width);
            if (status == FC_OK) {
                hf.pool = &hf_pool;
                fc_resize_run_rows((size_t)height, fc_resize_hf_range, &hf);
                fc_mem_free(NULL, hf_pool.block);
            }
        }
    }

    fc_resize_h_table_free(&htable);
    fc_mem_free(NULL, plane);
    fc_mem_free(NULL, tmp);
    if (status == FC_OK) {
        *out = dst;
        dst = NULL;
    }
    fc_image_destroy(dst);
    return status;
}
