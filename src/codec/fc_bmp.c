#include "framecore/fc_bmp.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

static uint16_t bmp_rd_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t bmp_rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t bmp_rd_i32le(const uint8_t *p)
{
    uint32_t u = bmp_rd_u32le(p);
    if (u <= (uint32_t)INT32_MAX) {
        return (int32_t)u;
    }
    return -1 - (int32_t)(UINT32_MAX - u);
}

/* Little-endian stores matching fc_buffer_append_u16le/u32le byte for
 * byte, used to build the 54-byte encode header on the stack. */
static void bmp_wr_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void bmp_wr_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static fc_status_t bmp_read_entire_file(const char *path, fc_buffer_t *buf)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return (errno == ENOENT) ? FC_ERR_NOT_FOUND : FC_ERR_IO;
    }
    uint8_t chunk[8192];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        if (n > 0) {
            fc_status_t st = fc_buffer_append(buf, chunk, n);
            if (st != FC_OK) {
                fclose(f);
                return st;
            }
        }
        if (n < sizeof(chunk)) {
            if (ferror(f)) {
                fclose(f);
                return FC_ERR_IO;
            }
            break;
        }
    }
    if (fclose(f) != 0) {
        return FC_ERR_IO;
    }
    return FC_OK;
}

static fc_status_t bmp_write_entire_file(const char *path, const uint8_t *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return FC_ERR_IO;
    }
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f);
        return FC_ERR_IO;
    }
    if (fclose(f) != 0) {
        return FC_ERR_IO;
    }
    return FC_OK;
}

fc_status_t fc_bmp_decode(const uint8_t *data, size_t len, fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (len == 0) {
        return FC_ERR_TRUNCATED;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len < 2) {
        return FC_ERR_TRUNCATED;
    }
    if (data[0] != 'B' || data[1] != 'M') {
        return FC_ERR_INVALID_FORMAT;
    }
    if (len < 14) {
        return FC_ERR_TRUNCATED;
    }
    uint32_t data_offset = bmp_rd_u32le(data + 10);
    if (len < 18) {
        return FC_ERR_TRUNCATED;
    }
    uint32_t dib_size = bmp_rd_u32le(data + 14);
    if (dib_size < 40u) {
        return FC_ERR_INVALID_FORMAT;
    }
    size_t dib_end = 0;
    fc_status_t st = fc_checked_add_size(14u, (size_t)dib_size, &dib_end);
    if (st != FC_OK) {
        return st;
    }
    if (dib_end > len) {
        return FC_ERR_TRUNCATED;
    }

    int32_t width_i = bmp_rd_i32le(data + 18);
    int32_t height_i = bmp_rd_i32le(data + 22);
    uint16_t planes = bmp_rd_u16le(data + 26);
    uint16_t bpp = bmp_rd_u16le(data + 28);
    uint32_t compression = bmp_rd_u32le(data + 30);
    uint32_t colors_used = bmp_rd_u32le(data + 46);

    if (planes != 1u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (compression != 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    if (bpp != 24u && bpp != 32u && bpp != 8u) {
        return FC_ERR_UNSUPPORTED;
    }
    if (width_i <= 0 || height_i == 0) {
        return FC_ERR_INVALID_FORMAT;
    }

    int64_t h64 = (int64_t)height_i;
    uint32_t width = (uint32_t)width_i;
    uint32_t height = (uint32_t)(h64 < 0 ? -h64 : h64);
    int top_down = (h64 < 0);

    st = fc_image_validate_dimensions(width, height);
    if (st != FC_OK) {
        return st;
    }

    if ((size_t)data_offset < dib_end) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((size_t)data_offset > len) {
        return FC_ERR_TRUNCATED;
    }

    size_t bytes_per_pixel = (size_t)(bpp / 8u);
    size_t row_bytes = 0;
    st = fc_checked_mul_size((size_t)width, bytes_per_pixel, &row_bytes);
    if (st != FC_OK) {
        return st;
    }
    size_t stride_bmp = 0;
    st = fc_checked_align_up(row_bytes, 4u, &stride_bmp);
    if (st != FC_OK) {
        return st;
    }
    size_t pixel_bytes = 0;
    st = fc_checked_mul_size(stride_bmp, (size_t)height, &pixel_bytes);
    if (st != FC_OK) {
        return st;
    }
    size_t pixel_end = 0;
    st = fc_checked_add_size((size_t)data_offset, pixel_bytes, &pixel_end);
    if (st != FC_OK) {
        return st;
    }
    if (pixel_end > len) {
        return FC_ERR_TRUNCATED;
    }

    size_t palette_count = 0;
    if (bpp == 8u) {
        size_t available_bytes = (size_t)data_offset - dib_end;
        size_t available_entries = available_bytes / 4u;
        size_t requested = (colors_used == 0u) ? 256u : (size_t)colors_used;
        if (requested > 256u) {
            requested = 256u;
        }
        palette_count = (requested < available_entries) ? requested : available_entries;
        if (palette_count == 0) {
            return FC_ERR_INVALID_FORMAT;
        }
    }

    fc_pixel_format_t format = FC_PIXFMT_RGB24;
    if (bpp == 32u) {
        format = FC_PIXFMT_RGBA32;
    }
    fc_image_t *img = NULL;
    st = fc_image_create(width, height, format, &img);
    if (st != FC_OK) {
        return st;
    }
    if (img == NULL || img->data == NULL) {
        fc_image_destroy(img);
        return FC_ERR_INTERNAL;
    }

    /* One loop per bpp (no per-pixel format branch) with pointer bumps
     * instead of per-pixel multiplies. The byte assignments, the source
     * row selection (top-down vs bottom-up), and the palette bounds error
     * are exactly the ones the unified loop made, so the decoded bytes
     * and the invalid-palette-index result are unchanged. The BGR/BGRA
     * to RGB/RGBA swizzle is still per pixel: a bulk copy would still
     * need that pass, and copying then flipping rows in place would add
     * passes the direct-to-destination-row mapping already avoids. */
    if (bpp == 24u) {
        for (uint32_t y = 0; y < height; y++) {
            uint32_t src_y = top_down ? y : (height - 1u - y);
            const uint8_t *src = data + (size_t)data_offset + (size_t)src_y * stride_bmp;
            uint8_t *dst = img->data + (size_t)y * img->stride;
            for (uint32_t x = 0; x < width; x++) {
                uint8_t b = src[0];
                uint8_t g = src[1];
                uint8_t r = src[2];
                dst[0] = r;
                dst[1] = g;
                dst[2] = b;
                src += 3;
                dst += 3;
            }
        }
    } else if (bpp == 32u) {
        for (uint32_t y = 0; y < height; y++) {
            uint32_t src_y = top_down ? y : (height - 1u - y);
            const uint8_t *src = data + (size_t)data_offset + (size_t)src_y * stride_bmp;
            uint8_t *dst = img->data + (size_t)y * img->stride;
            for (uint32_t x = 0; x < width; x++) {
                uint8_t b = src[0];
                uint8_t g = src[1];
                uint8_t r = src[2];
                uint8_t a = src[3];
                dst[0] = r;
                dst[1] = g;
                dst[2] = b;
                dst[3] = a;
                src += 4;
                dst += 4;
            }
        }
    } else {
        const uint8_t *palette = data + dib_end;
        for (uint32_t y = 0; y < height; y++) {
            uint32_t src_y = top_down ? y : (height - 1u - y);
            const uint8_t *src = data + (size_t)data_offset + (size_t)src_y * stride_bmp;
            uint8_t *dst = img->data + (size_t)y * img->stride;
            for (uint32_t x = 0; x < width; x++) {
                uint8_t idx = *src++;
                if ((size_t)idx >= palette_count) {
                    fc_image_destroy(img);
                    return FC_ERR_INVALID_FORMAT;
                }
                const uint8_t *entry = palette + (size_t)idx * 4u;
                dst[0] = entry[2];
                dst[1] = entry[1];
                dst[2] = entry[0];
                dst += 3;
            }
        }
    }

    *out = img;
    return FC_OK;
}

#define BMP_FAIL_CLEANUP(expr)                                                                     \
    do {                                                                                           \
        st = (expr);                                                                               \
        if (st != FC_OK) {                                                                         \
            fc_image_destroy(converted);                                                           \
            return st;                                                                             \
        }                                                                                          \
    } while (0)

fc_status_t fc_bmp_encode(const fc_image_t *image, fc_buffer_t *out)
{
    if (image == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->data == NULL || image->stride == 0) {
        return FC_ERR_INVALID_ARG;
    }

    /* The row loop below reads stride*(height-1)+row_bytes bytes; reject a
     * hand-built image whose data_size cannot cover them before any read
     * (including inside fc_image_convert). */
    {
        size_t packed_row = 0;
        size_t tail = 0;
        size_t needed = 0;
        fc_status_t vst = fc_image_stride_for_width(image->width, image->format, &packed_row);
        if (vst != FC_OK) {
            return vst;
        }
        if (image->height > 0u) {
            vst = fc_checked_mul_size(image->stride, (size_t)(image->height - 1u), &tail);
            if (vst != FC_OK) {
                return vst;
            }
            vst = fc_checked_add_size(tail, packed_row, &needed);
            if (vst != FC_OK) {
                return vst;
            }
            if (image->data_size < needed) {
                return FC_ERR_INVALID_ARG;
            }
        }
    }

    int has_alpha = (image->format == FC_PIXFMT_RGBA32 || image->format == FC_PIXFMT_BGRA32);
    fc_pixel_format_t target = has_alpha ? FC_PIXFMT_BGRA32 : FC_PIXFMT_BGR24;
    uint16_t bpp = has_alpha ? 32u : 24u;
    uint32_t channels = has_alpha ? 4u : 3u;

    const fc_image_t *src = image;
    fc_image_t *converted = NULL;
    if (image->format != target) {
        fc_status_t st0 = fc_image_convert(image, target, &converted);
        if (st0 != FC_OK) {
            return st0;
        }
        if (converted == NULL || converted->data == NULL) {
            fc_image_destroy(converted);
            return FC_ERR_INTERNAL;
        }
        src = converted;
    }

    fc_status_t st = fc_image_validate_dimensions(src->width, src->height);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }

    size_t row_bytes = 0;
    st = fc_checked_mul_size((size_t)src->width, (size_t)channels, &row_bytes);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    size_t stride_bmp = 0;
    st = fc_checked_align_up(row_bytes, 4u, &stride_bmp);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    size_t image_size_sz = 0;
    st = fc_checked_mul_size(stride_bmp, (size_t)src->height, &image_size_sz);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    size_t file_size_sz = 0;
    st = fc_checked_add_size(54u, image_size_sz, &file_size_sz);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    if (file_size_sz > (size_t)UINT32_MAX || image_size_sz > (size_t)UINT32_MAX) {
        fc_image_destroy(converted);
        return FC_ERR_OVERFLOW;
    }
    if (src->stride < row_bytes) {
        fc_image_destroy(converted);
        return FC_ERR_INTERNAL;
    }

    uint32_t file_size = (uint32_t)file_size_sz;
    uint32_t image_size = (uint32_t)image_size_sz;

    /* Reserve the exact file size up front so the header and row
     * appends below cannot realloc. The header is built on the stack
     * with the same little-endian stores the per-field appenders used
     * and written in one append. On a reserve failure nothing has been
     * appended yet, where the old code could have written part of the
     * header before failing; a successful encode emits the same bytes. */
    BMP_FAIL_CLEANUP(fc_buffer_reserve(out, file_size_sz));
    {
        uint8_t header[54];
        header[0] = (uint8_t)'B';
        header[1] = (uint8_t)'M';
        bmp_wr_u32le(header + 2, file_size);
        bmp_wr_u16le(header + 6, 0u);
        bmp_wr_u16le(header + 8, 0u);
        bmp_wr_u32le(header + 10, 54u);
        bmp_wr_u32le(header + 14, 40u);
        bmp_wr_u32le(header + 18, src->width);
        bmp_wr_u32le(header + 22, src->height);
        bmp_wr_u16le(header + 26, 1u);
        bmp_wr_u16le(header + 28, bpp);
        bmp_wr_u32le(header + 30, 0u);
        bmp_wr_u32le(header + 34, image_size);
        bmp_wr_u32le(header + 38, 2835u);
        bmp_wr_u32le(header + 42, 2835u);
        bmp_wr_u32le(header + 46, 0u);
        bmp_wr_u32le(header + 50, 0u);
        BMP_FAIL_CLEANUP(fc_buffer_append(out, header, sizeof(header)));
    }

    size_t padding = stride_bmp - row_bytes;
    for (uint32_t row = src->height; row > 0u; row--) {
        uint32_t y = row - 1u;
        BMP_FAIL_CLEANUP(fc_buffer_append(out, src->data + (size_t)y * src->stride, row_bytes));
        if (padding > 0) {
            BMP_FAIL_CLEANUP(fc_buffer_append_fill(out, 0u, padding));
        }
    }

    fc_image_destroy(converted);
    return FC_OK;
}

#undef BMP_FAIL_CLEANUP

fc_status_t fc_bmp_decode_file(const char *path, fc_image_t **out)
{
    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = bmp_read_entire_file(path, &buf);
    if (st == FC_OK) {
        st = fc_bmp_decode(buf.data, buf.len, out);
    }
    fc_buffer_free(&buf);
    return st;
}

fc_status_t fc_bmp_encode_file(const fc_image_t *image, const char *path)
{
    if (image == NULL || path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = fc_bmp_encode(image, &buf);
    if (st == FC_OK) {
        st = bmp_write_entire_file(path, buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return st;
}
