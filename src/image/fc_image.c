#include "framecore/fc_image.h"

#include <stdint.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"
#include "framecore/fc_thread.h"

#include "../simd/fc_k_convert.h"

/*
 * Pixel contract shared by codecs and filters:
 * fc_pixel_t {r,g,b,a} is the universal in-memory pixel.
 * get_pixel expands any stored format to that struct. Gray formats set
 * r=g=b=gray; formats without alpha set a=255.
 * set_pixel stores a fc_pixel_t into any format. Gray formats take r
 * only (callers pass gray in r=g=b), and alpha is dropped unless the
 * format has an alpha channel. BGR/BGRA byte order is reversed.
 * fc_image_convert is the exception for gray targets: it computes
 * BT.601 luma from the expanded source pixel instead of taking r.
 */

int fc_image_num_channels(fc_pixel_format_t format)
{
    switch (format) {
    case FC_PIXFMT_GRAY8:
        return 1;
    case FC_PIXFMT_GRAY_ALPHA8:
        return 2;
    case FC_PIXFMT_RGB24:
    case FC_PIXFMT_BGR24:
        return 3;
    case FC_PIXFMT_RGBA32:
    case FC_PIXFMT_BGRA32:
        return 4;
    case FC_PIXFMT_UNKNOWN:
    default:
        return 0;
    }
}

int fc_image_bits_per_pixel(fc_pixel_format_t format)
{
    int channels = fc_image_num_channels(format);
    if (channels == 0) {
        return 0;
    }
    return channels * 8;
}

fc_status_t fc_image_stride_for_width(uint32_t width, fc_pixel_format_t format, size_t *out)
{
    int channels;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = 0;
    channels = fc_image_num_channels(format);
    if (channels == 0) {
        return FC_ERR_INVALID_ARG;
    }
    return fc_checked_mul_size((size_t)width, (size_t)channels, out);
}

fc_status_t fc_image_validate_dimensions(uint32_t width, uint32_t height)
{
    uint32_t pixels = 0;
    fc_status_t status;

    if (width == 0u || height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_checked_mul_u32(width, height, &pixels);
    if (status != FC_OK) {
        return status;
    }
    if (width > FC_IMAGE_MAX_DIMENSION || height > FC_IMAGE_MAX_DIMENSION) {
        return FC_ERR_INVALID_ARG;
    }
    if (pixels > FC_IMAGE_MAX_PIXELS) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
}

static int format_is_gray(fc_pixel_format_t format)
{
    return format == FC_PIXFMT_GRAY8 || format == FC_PIXFMT_GRAY_ALPHA8;
}

static uint8_t luma_bt601(fc_pixel_t pixel)
{
    uint32_t sum =
        299u * (uint32_t)pixel.r + 587u * (uint32_t)pixel.g + 114u * (uint32_t)pixel.b + 500u;
    return (uint8_t)(sum / 1000u);
}

static fc_pixel_t read_pixel_bytes(const uint8_t *p, fc_pixel_format_t format)
{
    fc_pixel_t pixel;
    pixel.r = 0;
    pixel.g = 0;
    pixel.b = 0;
    pixel.a = 0;
    switch (format) {
    case FC_PIXFMT_GRAY8:
        pixel.r = p[0];
        pixel.g = p[0];
        pixel.b = p[0];
        pixel.a = 255;
        break;
    case FC_PIXFMT_GRAY_ALPHA8:
        pixel.r = p[0];
        pixel.g = p[0];
        pixel.b = p[0];
        pixel.a = p[1];
        break;
    case FC_PIXFMT_RGB24:
        pixel.r = p[0];
        pixel.g = p[1];
        pixel.b = p[2];
        pixel.a = 255;
        break;
    case FC_PIXFMT_BGR24:
        pixel.b = p[0];
        pixel.g = p[1];
        pixel.r = p[2];
        pixel.a = 255;
        break;
    case FC_PIXFMT_RGBA32:
        pixel.r = p[0];
        pixel.g = p[1];
        pixel.b = p[2];
        pixel.a = p[3];
        break;
    case FC_PIXFMT_BGRA32:
        pixel.b = p[0];
        pixel.g = p[1];
        pixel.r = p[2];
        pixel.a = p[3];
        break;
    case FC_PIXFMT_UNKNOWN:
    default:
        break;
    }
    return pixel;
}

static void write_pixel_bytes(uint8_t *p, fc_pixel_format_t format, fc_pixel_t color)
{
    switch (format) {
    case FC_PIXFMT_GRAY8:
        p[0] = color.r;
        break;
    case FC_PIXFMT_GRAY_ALPHA8:
        p[0] = color.r;
        p[1] = color.a;
        break;
    case FC_PIXFMT_RGB24:
        p[0] = color.r;
        p[1] = color.g;
        p[2] = color.b;
        break;
    case FC_PIXFMT_BGR24:
        p[0] = color.b;
        p[1] = color.g;
        p[2] = color.r;
        break;
    case FC_PIXFMT_RGBA32:
        p[0] = color.r;
        p[1] = color.g;
        p[2] = color.b;
        p[3] = color.a;
        break;
    case FC_PIXFMT_BGRA32:
        p[0] = color.b;
        p[1] = color.g;
        p[2] = color.r;
        p[3] = color.a;
        break;
    case FC_PIXFMT_UNKNOWN:
    default:
        break;
    }
}

/* Rejects NULL, missing data, unknown format, zero dimensions, a stride
 * smaller than the packed row, and (when data_size is set) a buffer too
 * small for height rows at that stride. Creation always sets data_size. */
static fc_status_t check_usable_image(const fc_image_t *image)
{
    size_t packed = 0;
    fc_status_t status;

    if (image == NULL || image->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->width == 0u || image->height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_image_num_channels(image->format) == 0) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_stride_for_width(image->width, image->format, &packed);
    if (status != FC_OK) {
        return status;
    }
    if (image->stride < packed) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->data_size != 0u) {
        size_t last_row = 0;
        size_t needed = 0;
        status = fc_checked_mul_size(image->stride, (size_t)(image->height - 1u), &last_row);
        if (status != FC_OK) {
            return status;
        }
        status = fc_checked_add_size(last_row, packed, &needed);
        if (status != FC_OK) {
            return status;
        }
        if (image->data_size < needed) {
            return FC_ERR_INVALID_ARG;
        }
    }
    return FC_OK;
}

static fc_status_t pixel_offset(const fc_image_t *image, uint32_t x, uint32_t y, size_t *out)
{
    size_t row_offset = 0;
    size_t col_offset = 0;
    fc_status_t status;

    status = fc_checked_mul_size((size_t)y, image->stride, &row_offset);
    if (status != FC_OK) {
        return status;
    }
    status =
        fc_checked_mul_size((size_t)x, (size_t)fc_image_num_channels(image->format), &col_offset);
    if (status != FC_OK) {
        return status;
    }
    return fc_checked_add_size(row_offset, col_offset, out);
}

fc_status_t fc_image_create(uint32_t width, uint32_t height, fc_pixel_format_t format,
                            fc_image_t **out)
{
    fc_image_t *image = NULL;
    size_t stride = 0;
    size_t data_size = 0;
    fc_status_t status;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    status = fc_image_validate_dimensions(width, height);
    if (status != FC_OK) {
        return status;
    }
    if (fc_image_num_channels(format) == 0) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_stride_for_width(width, format, &stride);
    if (status != FC_OK) {
        return status;
    }
    status = fc_checked_mul_size(stride, (size_t)height, &data_size);
    if (status != FC_OK) {
        return status;
    }
    image = (fc_image_t *)fc_mem_calloc(NULL, 1u, sizeof(*image));
    if (image == NULL) {
        return FC_ERR_OOM;
    }
    image->data = (uint8_t *)fc_mem_calloc(NULL, 1u, data_size);
    if (image->data == NULL) {
        fc_mem_free(NULL, image);
        return FC_ERR_OOM;
    }
    image->width = width;
    image->height = height;
    image->format = format;
    image->stride = stride;
    image->data_size = data_size;
    *out = image;
    return FC_OK;
}

void fc_image_destroy(fc_image_t *image)
{
    if (image == NULL) {
        return;
    }
    if (image->data != NULL) {
        fc_mem_free(NULL, image->data);
    }
    fc_mem_free(NULL, image);
}

fc_status_t fc_image_clone(const fc_image_t *src, fc_image_t **out)
{
    fc_image_t *dst = NULL;
    const uint8_t *src_row = NULL;
    uint8_t *dst_row = NULL;
    fc_status_t status;
    uint32_t y;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (src == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    status = check_usable_image(src);
    if (status != FC_OK) {
        return status;
    }
    status = fc_image_create(src->width, src->height, src->format, &dst);
    if (status != FC_OK) {
        return status;
    }
    src_row = src->data;
    dst_row = dst->data;
    for (y = 0u; y < src->height; ++y) {
        /* dst created with src dimensions/format, so strides match. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row, src_row, dst->stride);
        src_row += src->stride;
        dst_row += dst->stride;
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_image_get_info(const fc_image_t *image, fc_image_info_t *out)
{
    int channels;

    if (image == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    channels = fc_image_num_channels(image->format);
    if (channels == 0) {
        return FC_ERR_INVALID_ARG;
    }
    out->width = image->width;
    out->height = image->height;
    out->format = image->format;
    out->channels = channels;
    out->bits_per_pixel = channels * 8;
    out->stride = image->stride;
    out->data_size = image->data_size;
    return FC_OK;
}

/* Row bands run through fc_parallel_for for tall images and serially
 * otherwise. Rows are independent and each row's bytes depend only on
 * that row, so parallel output is bitwise identical to serial. */
static void run_row_bands(size_t height, fc_range_fn fn, void *ctx)
{
    if (height < 32u) {
        fn(ctx, 0u, height);
        return;
    }
    if (fc_parallel_for(NULL, height, 16u, fn, ctx) != FC_OK) {
        fn(ctx, 0u, height);
    }
}

typedef struct {
    const fc_image_t *image;
    uint8_t pattern[4];
    size_t channels;
} fc_fill_ctx_t;

static void fc_fill_rows(void *ctxv, size_t begin, size_t end)
{
    fc_fill_ctx_t *ctx = (fc_fill_ctx_t *)ctxv;
    size_t y;

    for (y = begin; y < end; ++y) {
        uint8_t *row = ctx->image->data + y * ctx->image->stride;
        fc_k_fill_pixels(row, (size_t)ctx->image->width, ctx->channels, ctx->pattern);
    }
}

fc_status_t fc_image_fill(const fc_image_t *image, fc_pixel_t color)
{
    fc_fill_ctx_t ctx;
    fc_status_t status;

    status = check_usable_image(image);
    if (status != FC_OK) {
        return status;
    }
    ctx.image = image;
    ctx.channels = (size_t)fc_image_num_channels(image->format);
    ctx.pattern[0] = 0;
    ctx.pattern[1] = 0;
    ctx.pattern[2] = 0;
    ctx.pattern[3] = 0;
    /* Stored byte order per format, exactly as write_pixel_bytes did:
     * gray takes r, gray-alpha takes r then a, BGR formats reverse. */
    switch (image->format) {
    case FC_PIXFMT_GRAY8:
        ctx.pattern[0] = color.r;
        break;
    case FC_PIXFMT_GRAY_ALPHA8:
        ctx.pattern[0] = color.r;
        ctx.pattern[1] = color.a;
        break;
    case FC_PIXFMT_RGB24:
        ctx.pattern[0] = color.r;
        ctx.pattern[1] = color.g;
        ctx.pattern[2] = color.b;
        break;
    case FC_PIXFMT_BGR24:
        ctx.pattern[0] = color.b;
        ctx.pattern[1] = color.g;
        ctx.pattern[2] = color.r;
        break;
    case FC_PIXFMT_RGBA32:
        ctx.pattern[0] = color.r;
        ctx.pattern[1] = color.g;
        ctx.pattern[2] = color.b;
        ctx.pattern[3] = color.a;
        break;
    case FC_PIXFMT_BGRA32:
        ctx.pattern[0] = color.b;
        ctx.pattern[1] = color.g;
        ctx.pattern[2] = color.r;
        ctx.pattern[3] = color.a;
        break;
    case FC_PIXFMT_UNKNOWN:
    default:
        break;
    }
    run_row_bands((size_t)image->height, fc_fill_rows, &ctx);
    return FC_OK;
}

fc_status_t fc_image_get_pixel(const fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t *out)
{
    size_t offset = 0;
    fc_status_t status;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    out->r = 0;
    out->g = 0;
    out->b = 0;
    out->a = 0;
    status = check_usable_image(image);
    if (status != FC_OK) {
        return status;
    }
    if (x >= image->width || y >= image->height) {
        return FC_ERR_BOUNDS;
    }
    status = pixel_offset(image, x, y, &offset);
    if (status != FC_OK) {
        return status;
    }
    *out = read_pixel_bytes(image->data + offset, image->format);
    return FC_OK;
}

fc_status_t fc_image_set_pixel(fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t color)
{
    size_t offset = 0;
    fc_status_t status;

    status = check_usable_image(image);
    if (status != FC_OK) {
        return status;
    }
    if (x >= image->width || y >= image->height) {
        return FC_ERR_BOUNDS;
    }
    status = pixel_offset(image, x, y, &offset);
    if (status != FC_OK) {
        return status;
    }
    write_pixel_bytes(image->data + offset, image->format, color);
    return FC_OK;
}

typedef struct {
    const fc_image_t *src;
    fc_image_t *dst;
    fc_pixel_format_t dst_format;
} fc_convert_ctx_t;

/* Two-step kernel compositions for pairs with no direct kernel. Each
 * row is processed in fixed-size chunks through a stack intermediate,
 * so the buffer is per-call (safe under run_row_bands threads) and
 * bounded no matter how wide the row is. The intermediate format is
 * lossless for the channels the target keeps, per pair below. That is
 * what makes composition identical to the generic get/set loop. */
#define FC_CONVERT_CHUNK_PIXELS 512u

/* RGB24/BGR24 -> GRAY_ALPHA8 via GRAY8.
 * Generic: gray = BT.601 luma of the expanded pixel, alpha = 255
 * because the source has no alpha channel. Step 1 computes that same
 * luma (bgr_order selects the channel order), step 2 writes
 * (gray, 255). Identical. */
static void convert_rgb3_to_grayalpha_via_gray(const uint8_t *src_row, uint8_t *dst_row,
                                               size_t width, int bgr_order)
{
    size_t offset;

    for (offset = 0u; offset < width; offset += FC_CONVERT_CHUNK_PIXELS) {
        uint8_t tmp[FC_CONVERT_CHUNK_PIXELS];
        size_t n = width - offset;

        if (n > FC_CONVERT_CHUNK_PIXELS) {
            n = FC_CONVERT_CHUNK_PIXELS;
        }
        fc_k_rgb3_to_gray(src_row + offset * 3u, tmp, n, bgr_order);
        fc_k_gray_to_grayalpha(tmp, dst_row + offset * 2u, n);
    }
}

/* GRAY_ALPHA8 -> RGB24/BGR24 via GRAY8.
 * Generic: the expanded pixel is (g, g, g, a) and an RGB/BGR target
 * drops alpha, so every stored byte is g. Step 1 takes byte 0, which
 * is g exactly and discards alpha the same way the target does.
 * Step 2 replicates g; the same bytes serve RGB and BGR targets
 * because r = g = b (the GRAY8 -> BGR24 branch below relies on the
 * same fact). Identical. */
static void convert_grayalpha_to_rgb_via_gray(const uint8_t *src_row, uint8_t *dst_row, size_t width)
{
    size_t offset;

    for (offset = 0u; offset < width; offset += FC_CONVERT_CHUNK_PIXELS) {
        uint8_t tmp[FC_CONVERT_CHUNK_PIXELS];
        size_t n = width - offset;

        if (n > FC_CONVERT_CHUNK_PIXELS) {
            n = FC_CONVERT_CHUNK_PIXELS;
        }
        fc_k_grayalpha_to_gray(src_row + offset * 2u, tmp, n);
        fc_k_gray_to_rgb(tmp, dst_row + offset * 3u, n);
    }
}

/* RGBA32/BGRA32 -> BGR24 via RGB24.
 * Generic: stored bytes are (b, g, r) and alpha is dropped. Step 1
 * writes (r, g, b), dropping alpha exactly as the target does and
 * preserving every colour byte. Step 2 swaps r and b, giving
 * (b, g, r). RGB intermediate is lossless for a target with no alpha
 * channel. Identical. */
static void convert_rgba4_to_bgr_via_rgb(const uint8_t *src_row, uint8_t *dst_row, size_t width,
                                         int bgr_src)
{
    size_t offset;

    for (offset = 0u; offset < width; offset += FC_CONVERT_CHUNK_PIXELS) {
        uint8_t tmp[FC_CONVERT_CHUNK_PIXELS * 3u];
        size_t n = width - offset;

        if (n > FC_CONVERT_CHUNK_PIXELS) {
            n = FC_CONVERT_CHUNK_PIXELS;
        }
        if (bgr_src != 0) {
            fc_k_bgra_to_rgb(src_row + offset * 4u, tmp, n);
        } else {
            fc_k_rgba_to_rgb(src_row + offset * 4u, tmp, n);
        }
        fc_k_rgb_to_bgr(tmp, dst_row + offset * 3u, n);
    }
}

/* RGB24/BGR24 -> BGRA32 via RGBA32.
 * Generic: the expanded pixel is (r, g, b, 255) because the source
 * has no alpha, stored as (b, g, r, 255). Step 1 expands to RGBA
 * holding those exact colour bytes plus alpha 255, so the RGBA
 * intermediate loses nothing. Step 2 swaps r and b and keeps alpha,
 * giving (b, g, r, 255). Identical. */
static void convert_rgb3_to_bgra_via_rgba(const uint8_t *src_row, uint8_t *dst_row, size_t width,
                                          int bgr_src)
{
    size_t offset;

    for (offset = 0u; offset < width; offset += FC_CONVERT_CHUNK_PIXELS) {
        uint8_t tmp[FC_CONVERT_CHUNK_PIXELS * 4u];
        size_t n = width - offset;

        if (n > FC_CONVERT_CHUNK_PIXELS) {
            n = FC_CONVERT_CHUNK_PIXELS;
        }
        if (bgr_src != 0) {
            fc_k_bgr_to_rgba(src_row + offset * 3u, tmp, n);
        } else {
            fc_k_rgb_to_rgba(src_row + offset * 3u, tmp, n);
        }
        fc_k_rgba_to_bgra(tmp, dst_row + offset * 4u, n);
    }
}

static void fc_convert_row(const fc_convert_ctx_t *ctx, const uint8_t *src_row, uint8_t *dst_row)
{
    const fc_pixel_format_t src_format = ctx->src->format;
    const fc_pixel_format_t dst_format = ctx->dst_format;
    const size_t width = (size_t)ctx->src->width;
    const int src_channels = fc_image_num_channels(src_format);
    const int dst_channels = fc_image_num_channels(dst_format);
    int handled = 1;

    if (src_format == dst_format) {
        /* Same-format row copy: width*src_channels bytes, full strides. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst_row, src_row, width * (size_t)src_channels);
        return;
    }
    if (dst_format == FC_PIXFMT_GRAY8) {
        if (src_format == FC_PIXFMT_RGB24) {
            fc_k_rgb3_to_gray(src_row, dst_row, width, 0);
        } else if (src_format == FC_PIXFMT_BGR24) {
            fc_k_rgb3_to_gray(src_row, dst_row, width, 1);
        } else if (src_format == FC_PIXFMT_RGBA32) {
            fc_k_rgba4_to_gray(src_row, dst_row, width, 0);
        } else if (src_format == FC_PIXFMT_BGRA32) {
            fc_k_rgba4_to_gray(src_row, dst_row, width, 1);
        } else if (src_format == FC_PIXFMT_GRAY_ALPHA8) {
            fc_k_grayalpha_to_gray(src_row, dst_row, width);
        } else {
            handled = 0;
        }
    } else if (dst_format == FC_PIXFMT_GRAY_ALPHA8) {
        if (src_format == FC_PIXFMT_GRAY8) {
            fc_k_gray_to_grayalpha(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGB24) {
            convert_rgb3_to_grayalpha_via_gray(src_row, dst_row, width, 0);
        } else if (src_format == FC_PIXFMT_BGR24) {
            convert_rgb3_to_grayalpha_via_gray(src_row, dst_row, width, 1);
        } else if (src_format == FC_PIXFMT_RGBA32) {
            fc_k_rgba4_to_grayalpha(src_row, dst_row, width, 0);
        } else if (src_format == FC_PIXFMT_BGRA32) {
            fc_k_rgba4_to_grayalpha(src_row, dst_row, width, 1);
        } else {
            handled = 0;
        }
    } else if (dst_format == FC_PIXFMT_RGB24) {
        if (src_format == FC_PIXFMT_GRAY8) {
            fc_k_gray_to_rgb(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGBA32) {
            fc_k_rgba_to_rgb(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_BGRA32) {
            fc_k_bgra_to_rgb(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_BGR24) {
            fc_k_rgb_to_bgr(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_GRAY_ALPHA8) {
            convert_grayalpha_to_rgb_via_gray(src_row, dst_row, width);
        } else {
            handled = 0;
        }
    } else if (dst_format == FC_PIXFMT_BGR24) {
        if (src_format == FC_PIXFMT_GRAY8) {
            fc_k_gray_to_rgb(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGB24) {
            fc_k_rgb_to_bgr(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_GRAY_ALPHA8) {
            convert_grayalpha_to_rgb_via_gray(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGBA32) {
            convert_rgba4_to_bgr_via_rgb(src_row, dst_row, width, 0);
        } else if (src_format == FC_PIXFMT_BGRA32) {
            convert_rgba4_to_bgr_via_rgb(src_row, dst_row, width, 1);
        } else {
            handled = 0;
        }
    } else if (dst_format == FC_PIXFMT_RGBA32) {
        if (src_format == FC_PIXFMT_GRAY8) {
            fc_k_gray_to_rgba(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGB24) {
            fc_k_rgb_to_rgba(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_BGR24) {
            fc_k_bgr_to_rgba(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_BGRA32) {
            fc_k_rgba_to_bgra(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_GRAY_ALPHA8) {
            fc_k_grayalpha_to_rgba(src_row, dst_row, width);
        } else {
            handled = 0;
        }
    } else if (dst_format == FC_PIXFMT_BGRA32) {
        if (src_format == FC_PIXFMT_GRAY8) {
            fc_k_gray_to_bgra(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGBA32) {
            fc_k_rgba_to_bgra(src_row, dst_row, width);
        } else if (src_format == FC_PIXFMT_RGB24) {
            convert_rgb3_to_bgra_via_rgba(src_row, dst_row, width, 0);
        } else if (src_format == FC_PIXFMT_BGR24) {
            convert_rgb3_to_bgra_via_rgba(src_row, dst_row, width, 1);
        } else if (src_format == FC_PIXFMT_GRAY_ALPHA8) {
            /* Same bytes as the RGBA32 target: r = g = b = gray. */
            fc_k_grayalpha_to_rgba(src_row, dst_row, width);
        } else {
            handled = 0;
        }
    } else {
        handled = 0;
    }
    if (handled) {
        return;
    }
    /* Defensive fallback with the original get/set-pixel semantics,
     * including BT.601 luma for gray destinations. Every ordered pair
     * of the six known formats is handled above (the four
     * alpha-preserving gray-alpha pairs now go through
     * fc_k_rgba4_to_grayalpha and fc_k_grayalpha_to_rgba), so no known
     * pair reaches this loop. It stays so a format added later falls
     * back to exact generic semantics instead of leaving rows
     * unwritten. */
    {
        const int dst_is_gray = format_is_gray(dst_format);
        uint32_t x;

        for (x = 0u; x < ctx->src->width; ++x) {
            fc_pixel_t pixel =
                read_pixel_bytes(src_row + (size_t)x * (size_t)src_channels, src_format);
            if (dst_is_gray) {
                uint8_t gray = luma_bt601(pixel);
                pixel.r = gray;
                pixel.g = gray;
                pixel.b = gray;
            }
            write_pixel_bytes(dst_row + (size_t)x * (size_t)dst_channels, dst_format, pixel);
        }
    }
}

static void fc_convert_rows(void *ctxv, size_t begin, size_t end)
{
    fc_convert_ctx_t *ctx = (fc_convert_ctx_t *)ctxv;
    size_t y;

    for (y = begin; y < end; ++y) {
        const uint8_t *src_row = ctx->src->data + y * ctx->src->stride;
        uint8_t *dst_row = ctx->dst->data + y * ctx->dst->stride;
        fc_convert_row(ctx, src_row, dst_row);
    }
}

fc_status_t fc_image_convert(const fc_image_t *src, fc_pixel_format_t format, fc_image_t **out)
{
    fc_image_t *dst = NULL;
    fc_convert_ctx_t ctx;
    fc_status_t status;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (src == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    status = check_usable_image(src);
    if (status != FC_OK) {
        return status;
    }
    if (fc_image_num_channels(format) == 0) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_create(src->width, src->height, format, &dst);
    if (status != FC_OK) {
        return status;
    }
    ctx.src = src;
    ctx.dst = dst;
    ctx.dst_format = format;
    run_row_bands((size_t)src->height, fc_convert_rows, &ctx);
    *out = dst;
    return FC_OK;
}
