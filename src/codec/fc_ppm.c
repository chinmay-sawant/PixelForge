#include "framecore/fc_ppm.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

static int ppm_is_ws(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static fc_status_t ppm_skip_ws_comments(const uint8_t *data, size_t len, size_t *pos)
{
    for (;;) {
        if (*pos >= len) {
            return FC_OK;
        }
        uint8_t c = data[*pos];
        if (ppm_is_ws(c)) {
            (*pos)++;
        } else if (c == '#') {
            while (*pos < len && data[*pos] != '\n' && data[*pos] != '\r') {
                (*pos)++;
            }
        } else {
            return FC_OK;
        }
    }
}

static fc_status_t ppm_parse_uint(const uint8_t *data, size_t len, size_t *pos, uint32_t *out)
{
    fc_status_t st = ppm_skip_ws_comments(data, len, pos);
    if (st != FC_OK) {
        return st;
    }
    if (*pos >= len) {
        return FC_ERR_TRUNCATED;
    }
    if (data[*pos] < '0' || data[*pos] > '9') {
        return FC_ERR_INVALID_FORMAT;
    }
    uint32_t value = 0;
    while (*pos < len && data[*pos] >= '0' && data[*pos] <= '9') {
        uint32_t digit = (uint32_t)(data[*pos] - '0');
        if (value > (UINT32_MAX - digit) / 10u) {
            return FC_ERR_INVALID_FORMAT;
        }
        value = value * 10u + digit;
        (*pos)++;
    }
    *out = value;
    return FC_OK;
}

static uint8_t ppm_scale_sample(uint32_t v, uint32_t maxval)
{
    if (maxval == 255u) {
        if (v > 255u) {
            return 255u;
        }
        return (uint8_t)v;
    }
    if (v > maxval) {
        v = maxval;
    }
    uint32_t scaled = (v * 255u + maxval / 2u) / maxval;
    if (scaled > 255u) {
        scaled = 255u;
    }
    return (uint8_t)scaled;
}

static fc_status_t ppm_read_entire_file(const char *path, fc_buffer_t *buf)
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

static fc_status_t ppm_write_entire_file(const char *path, const uint8_t *data, size_t len)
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

fc_status_t fc_ppm_decode(const uint8_t *data, size_t len, fc_image_t **out)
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
    if (data[0] != 'P' || (data[1] != '2' && data[1] != '3' && data[1] != '5' && data[1] != '6')) {
        return FC_ERR_INVALID_FORMAT;
    }

    int is_color = (data[1] == '3' || data[1] == '6');
    int is_ascii = (data[1] == '2' || data[1] == '3');
    uint32_t channels = is_color ? 3u : 1u;

    size_t pos = 2;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t maxval = 0;
    fc_status_t st = ppm_parse_uint(data, len, &pos, &width);
    if (st != FC_OK) {
        return st;
    }
    st = ppm_parse_uint(data, len, &pos, &height);
    if (st != FC_OK) {
        return st;
    }
    st = ppm_parse_uint(data, len, &pos, &maxval);
    if (st != FC_OK) {
        return st;
    }
    st = fc_image_validate_dimensions(width, height);
    if (st != FC_OK) {
        return st;
    }
    if (maxval == 0u || maxval > 65535u) {
        return FC_ERR_INVALID_FORMAT;
    }

    size_t sample_count = 0;
    st = fc_checked_mul_size3((size_t)width, (size_t)height, (size_t)channels, &sample_count);
    if (st != FC_OK) {
        return st;
    }

    /* Validate the raster is present before allocating the full image, so
     * a tiny file claiming huge dimensions is rejected without a huge
     * allocation. Binary rasters have an exact byte count; ASCII samples
     * each need at least one digit byte, giving a necessary lower bound. */
    size_t bytes_per_sample = (maxval > 255u) ? 2u : 1u;
    size_t raster_pos = pos;
    if (!is_ascii) {
        if (pos >= len) {
            return FC_ERR_TRUNCATED;
        }
        if (data[pos] == '\r' && pos + 1 < len && data[pos + 1] == '\n') {
            raster_pos = pos + 2u;
        } else if (ppm_is_ws(data[pos])) {
            raster_pos = pos + 1u;
        } else if (data[pos] == '#') {
            size_t p = pos;
            while (p < len && data[p] != '\n' && data[p] != '\r') {
                p++;
            }
            if (p >= len) {
                return FC_ERR_TRUNCATED;
            }
            if (data[p] == '\r' && p + 1 < len && data[p + 1] == '\n') {
                raster_pos = p + 2u;
            } else {
                raster_pos = p + 1u;
            }
        } else {
            return FC_ERR_INVALID_FORMAT;
        }
        if (raster_pos > len) {
            return FC_ERR_TRUNCATED;
        }
        size_t raster_bytes = 0;
        st = fc_checked_mul_size(sample_count, bytes_per_sample, &raster_bytes);
        if (st != FC_OK) {
            return st;
        }
        if (len - raster_pos < raster_bytes) {
            return FC_ERR_TRUNCATED;
        }
    } else if (sample_count > len - pos) {
        return FC_ERR_TRUNCATED;
    }

    fc_pixel_format_t format = is_color ? FC_PIXFMT_RGB24 : FC_PIXFMT_GRAY8;
    fc_image_t *img = NULL;
    st = fc_image_create(width, height, format, &img);
    if (st != FC_OK) {
        return st;
    }
    if (img == NULL || img->data == NULL) {
        fc_image_destroy(img);
        return FC_ERR_INTERNAL;
    }

    if (!is_ascii) {
        /* Raster start and length were validated before allocation above.
         * sample_count / height is the packed row size (exact division:
         * sample_count == width * height * channels and height > 0). */
        const uint8_t *raster = data + raster_pos;
        size_t packed_row = sample_count / (size_t)height;
        if (bytes_per_sample == 1u && maxval == 255u) {
            /* ppm_scale_sample is the identity on every byte value when
             * maxval is 255 and samples are one byte, so the raster is
             * already the decoded bytes: copy it straight across. */
            if (img->stride == packed_row) {
                memcpy(img->data, raster, sample_count);
            } else {
                for (uint32_t y = 0; y < height; y++) {
                    memcpy(img->data + (size_t)y * img->stride, raster + (size_t)y * packed_row,
                           packed_row);
                }
            }
        } else if (img->stride == packed_row) {
            uint8_t *dst = img->data;
            if (bytes_per_sample == 1u) {
                for (size_t i = 0; i < sample_count; i++) {
                    *dst++ = ppm_scale_sample((uint32_t)*raster++, maxval);
                }
            } else {
                for (size_t i = 0; i < sample_count; i++) {
                    uint32_t v = ((uint32_t)raster[0] << 8) | (uint32_t)raster[1];
                    raster += 2;
                    *dst++ = ppm_scale_sample(v, maxval);
                }
            }
        } else {
            const uint8_t *src = raster;
            for (uint32_t y = 0; y < height; y++) {
                uint8_t *dst = img->data + (size_t)y * img->stride;
                for (size_t i = 0; i < packed_row; i++) {
                    uint32_t v;
                    if (bytes_per_sample == 2u) {
                        v = ((uint32_t)src[0] << 8) | (uint32_t)src[1];
                        src += 2;
                    } else {
                        v = (uint32_t)*src++;
                    }
                    *dst++ = ppm_scale_sample(v, maxval);
                }
            }
        }
    } else {
        /* ASCII raster. The fast path handles the common token shape
         * (whitespace, then digits) inline with the same overflow test
         * and the same result codes ppm_parse_uint uses. Anything else
         * (# comments, a non-digit, end of input) falls through to
         * ppm_parse_uint unchanged, so malformed-input errors match.
         * Scaling still goes through ppm_scale_sample except at
         * maxval 255, where its first branch is exactly a clamp. */
        size_t row_samples = sample_count / (size_t)height;
        for (uint32_t y = 0; y < height; y++) {
            uint8_t *dst = img->data + (size_t)y * img->stride;
            for (size_t s = 0; s < row_samples; s++) {
                while (pos < len && ppm_is_ws(data[pos])) {
                    pos++;
                }
                if (pos < len && data[pos] >= '0' && data[pos] <= '9') {
                    uint32_t v = 0;
                    while (pos < len && data[pos] >= '0' && data[pos] <= '9') {
                        uint32_t digit = (uint32_t)(data[pos] - '0');
                        if (v > (UINT32_MAX - digit) / 10u) {
                            fc_image_destroy(img);
                            return FC_ERR_INVALID_FORMAT;
                        }
                        v = v * 10u + digit;
                        pos++;
                    }
                    *dst++ = (maxval == 255u) ? (uint8_t)(v > 255u ? 255u : v)
                                              : ppm_scale_sample(v, maxval);
                } else {
                    uint32_t v = 0;
                    st = ppm_parse_uint(data, len, &pos, &v);
                    if (st != FC_OK) {
                        fc_image_destroy(img);
                        return st;
                    }
                    *dst++ = ppm_scale_sample(v, maxval);
                }
            }
        }
    }

    *out = img;
    return FC_OK;
}

fc_status_t fc_ppm_decode_file(const char *path, fc_image_t **out)
{
    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = ppm_read_entire_file(path, &buf);
    if (st == FC_OK) {
        st = fc_ppm_decode(buf.data, buf.len, out);
    }
    fc_buffer_free(&buf);
    return st;
}

fc_status_t fc_ppm_encode(const fc_image_t *image, fc_buffer_t *out)
{
    if (image == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->data == NULL || image->stride == 0) {
        return FC_ERR_INVALID_ARG;
    }

    /* The row loop below reads stride*(height-1)+row_bytes bytes; reject a
     * hand-built image whose data_size cannot cover them before any read
     * (including inside fc_image_convert) or partial output. */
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

    int is_gray = (image->format == FC_PIXFMT_GRAY8 || image->format == FC_PIXFMT_GRAY_ALPHA8);
    fc_pixel_format_t target = is_gray ? FC_PIXFMT_GRAY8 : FC_PIXFMT_RGB24;
    uint32_t channels = is_gray ? 1u : 3u;

    const fc_image_t *src = image;
    fc_image_t *converted = NULL;
    if (image->format != target) {
        fc_status_t st = fc_image_convert(image, target, &converted);
        if (st != FC_OK) {
            return st;
        }
        if (converted == NULL || converted->data == NULL) {
            fc_image_destroy(converted);
            return FC_ERR_INTERNAL;
        }
        src = converted;
    }

    char header[64];
    /* Bounded by sizeof(header); truncation checked just below. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    int header_len = snprintf(header, sizeof(header), "%s\n%lu %lu\n255\n", is_gray ? "P5" : "P6",
                              (unsigned long)src->width, (unsigned long)src->height);
    if (header_len < 0 || (size_t)header_len >= sizeof(header)) {
        fc_image_destroy(converted);
        return FC_ERR_INTERNAL;
    }

    size_t row_bytes = 0;
    fc_status_t st = fc_checked_mul_size((size_t)src->width, (size_t)channels, &row_bytes);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    if (src->stride < row_bytes) {
        fc_image_destroy(converted);
        return FC_ERR_INTERNAL;
    }

    /* Reserve header plus raster up front so the row appends cannot
     * realloc. Sizes and the stride check moved ahead of the header
     * append, so on those errors the output buffer is now untouched
     * where the old code had already appended the header; a successful
     * encode writes the same header and rows in the same order. */
    size_t raster_bytes = 0;
    st = fc_checked_mul_size(row_bytes, (size_t)src->height, &raster_bytes);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    size_t total_bytes = 0;
    st = fc_checked_add_size((size_t)header_len, raster_bytes, &total_bytes);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    st = fc_buffer_reserve(out, total_bytes);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }

    st = fc_buffer_append(out, header, (size_t)header_len);
    if (st != FC_OK) {
        fc_image_destroy(converted);
        return st;
    }
    for (uint32_t y = 0; y < src->height; y++) {
        st = fc_buffer_append(out, src->data + (size_t)y * src->stride, row_bytes);
        if (st != FC_OK) {
            fc_image_destroy(converted);
            return st;
        }
    }

    fc_image_destroy(converted);
    return FC_OK;
}

fc_status_t fc_ppm_encode_file(const fc_image_t *image, const char *path)
{
    if (image == NULL || path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t st = fc_ppm_encode(image, &buf);
    if (st == FC_OK) {
        st = ppm_write_entire_file(path, buf.data, buf.len);
    }
    fc_buffer_free(&buf);
    return st;
}
