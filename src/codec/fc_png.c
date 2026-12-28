#include "framecore/fc_png.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_deflate.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

static uint32_t fc_png_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void fc_png_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static int fc_png_is_letter(uint8_t c)
{
    return (c >= (uint8_t)'A' && c <= (uint8_t)'Z') || (c >= (uint8_t)'a' && c <= (uint8_t)'z');
}

static int fc_png_paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) {
        return a;
    }
    if (pb <= pc) {
        return b;
    }
    return c;
}

static uint8_t fc_png_extract_subbyte(const uint8_t *row, uint32_t x, int bitdepth)
{
    size_t bitpos = (size_t)x * (size_t)bitdepth;
    size_t byte_index = bitpos / 8u;
    int shift = 8 - bitdepth - (int)(bitpos % 8u);
    unsigned mask = (unsigned)((1u << (unsigned)bitdepth) - 1u);
    return (uint8_t)(((unsigned)row[byte_index] >> (unsigned)shift) & mask);
}

/* ------------------------------------------------------------------ Decode */

fc_status_t fc_png_decode(const uint8_t *data, size_t len, fc_image_t **out)
{
    static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    fc_buffer_t idat;
    fc_buffer_t raw;
    fc_image_t *image = NULL;
    fc_status_t status = FC_OK;

    uint32_t width = 0;
    uint32_t height = 0;
    int bit_depth = 0;
    int color_type = 0;
    int channels = 0;
    int seen_ihdr = 0;
    int seen_iend = 0;
    int seen_idat = 0;
    int seen_plte = 0;
    uint8_t palette[768];
    size_t palette_entries = 0;
    size_t pos = 8;
    int first_chunk = 1;

    fc_buffer_init(&idat);
    fc_buffer_init(&raw);
    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(palette, 0, sizeof(palette));

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        status = FC_ERR_INVALID_ARG;
        goto fail;
    }
    if (len < 8) {
        status = FC_ERR_TRUNCATED;
        goto fail;
    }
    if (memcmp(data, signature, 8) != 0) {
        status = FC_ERR_INVALID_FORMAT;
        goto fail;
    }

    while (pos < len && !seen_iend) {
        size_t remaining = len - pos;
        uint32_t chunk_len_u32;
        size_t chunk_len;
        const uint8_t *type_ptr;
        const uint8_t *chunk_data;
        uint32_t crc_expected;
        uint32_t crc_actual;
        int i;

        if (remaining < 12) {
            status = FC_ERR_TRUNCATED;
            goto fail;
        }
        chunk_len_u32 = fc_png_be32(data + pos);
        type_ptr = data + pos + 4;
        for (i = 0; i < 4; i++) {
            if (!fc_png_is_letter(type_ptr[i])) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
        }
        chunk_len = (size_t)chunk_len_u32;
        if (chunk_len > remaining - 12) {
            status = FC_ERR_TRUNCATED;
            goto fail;
        }
        chunk_data = data + pos + 8;
        crc_expected = fc_png_be32(chunk_data + chunk_len);
        crc_actual = fc_crc32(type_ptr, 4u + chunk_len);
        if (crc_actual != crc_expected) {
            status = FC_ERR_INVALID_FORMAT;
            goto fail;
        }

        if (first_chunk && memcmp(type_ptr, "IHDR", 4) != 0) {
            status = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        first_chunk = 0;

        if (memcmp(type_ptr, "IHDR", 4) == 0) {
            uint32_t compression;
            uint32_t filter_method;
            uint32_t interlace;
            if (seen_ihdr) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            if (chunk_len != 13) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            width = fc_png_be32(chunk_data);
            height = fc_png_be32(chunk_data + 4);
            if (fc_image_validate_dimensions(width, height) != FC_OK) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            bit_depth = chunk_data[8];
            color_type = chunk_data[9];
            compression = chunk_data[10];
            filter_method = chunk_data[11];
            interlace = chunk_data[12];

            switch (color_type) {
            case 0:
                channels = 1;
                if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 && bit_depth != 8 &&
                    bit_depth != 16) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto fail;
                }
                break;
            case 2:
                channels = 3;
                if (bit_depth != 8 && bit_depth != 16) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto fail;
                }
                break;
            case 3:
                channels = 1;
                if (bit_depth != 1 && bit_depth != 2 && bit_depth != 4 && bit_depth != 8) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto fail;
                }
                break;
            case 4:
                channels = 2;
                if (bit_depth != 8 && bit_depth != 16) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto fail;
                }
                break;
            case 6:
                channels = 4;
                if (bit_depth != 8 && bit_depth != 16) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto fail;
                }
                break;
            default:
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            if (compression != 0 || filter_method != 0) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            if (interlace == 1) {
                status = FC_ERR_UNSUPPORTED; /* Adam7 */
                goto fail;
            }
            if (interlace != 0) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            seen_ihdr = 1;
        } else if (memcmp(type_ptr, "PLTE", 4) == 0) {
            if (!seen_ihdr || seen_plte) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            if (chunk_len == 0 || chunk_len % 3u != 0 || chunk_len > sizeof(palette)) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            /* chunk_len checked <= sizeof(palette) just above. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(palette, chunk_data, chunk_len);
            palette_entries = chunk_len / 3u;
            seen_plte = 1;
        } else if (memcmp(type_ptr, "IDAT", 4) == 0) {
            if (!seen_ihdr) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            if (color_type == 3 && !seen_plte) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            status = fc_buffer_append(&idat, chunk_data, chunk_len);
            if (status != FC_OK) {
                goto fail;
            }
            seen_idat = 1;
        } else if (memcmp(type_ptr, "IEND", 4) == 0) {
            if (chunk_len != 0) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            seen_iend = 1;
        } else if (type_ptr[0] >= (uint8_t)'A' && type_ptr[0] <= (uint8_t)'Z') {
            status = FC_ERR_INVALID_FORMAT; /* unknown critical chunk */
            goto fail;
        } else {
            /* Unknown ancillary chunk (incl. tRNS, ignored by design: palette
             * alpha is not applied): skip (CRC already verified). */
        }

        pos += 12u + chunk_len;
    }

    /* Missing IEND is reported as truncation. */
    if (!seen_iend) {
        status = FC_ERR_TRUNCATED;
        goto fail;
    }
    if (!seen_ihdr) {
        status = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    if (!seen_idat || idat.len == 0) {
        status = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    if (color_type == 3 && !seen_plte) {
        status = FC_ERR_INVALID_FORMAT;
        goto fail;
    }

    {
        /* Expected inflated size from the validated IHDR, computed
         * before any IDAT byte is decompressed. Inflate is bounded by
         * it, so a tiny IDAT cannot expand into a huge allocation that
         * is only rejected afterwards for size mismatch. */
        size_t bits_per_pixel = (size_t)channels * (size_t)bit_depth;
        size_t tmp = 0;
        size_t row_bytes = 0;
        size_t row_total = 0;
        size_t expected_raw = 0;

        status = fc_checked_mul_size((size_t)width, bits_per_pixel, &tmp);
        if (status != FC_OK) {
            goto fail;
        }
        status = fc_checked_add_size(tmp, 7u, &tmp);
        if (status != FC_OK) {
            goto fail;
        }
        row_bytes = tmp / 8u;
        status = fc_checked_add_size(row_bytes, 1u, &row_total);
        if (status != FC_OK) {
            goto fail;
        }
        status = fc_checked_mul_size(row_total, (size_t)height, &expected_raw);
        if (status != FC_OK) {
            goto fail;
        }

        status = fc_zlib_decompress_bounded(idat.data, idat.len, expected_raw, &raw);
        if (status == FC_ERR_OVERFLOW) {
            /* Output beyond expected_raw is excess data: report it as
             * invalid format, matching the exact-size check below
             * (excess -> invalid format, shortfall -> truncated). */
            status = FC_ERR_INVALID_FORMAT;
        }
        if (status != FC_OK) {
            goto fail;
        }
    }

    {
        size_t bits_per_pixel = (size_t)channels * (size_t)bit_depth;
        size_t tmp = 0;
        size_t row_bytes = 0;
        size_t row_total = 0;
        size_t bpp_filter;
        size_t expected = 0;
        fc_pixel_format_t out_format;
        int out_channels;
        uint32_t y;

        status = fc_checked_mul_size((size_t)width, bits_per_pixel, &tmp);
        if (status != FC_OK) {
            goto fail;
        }
        status = fc_checked_add_size(tmp, 7u, &tmp);
        if (status != FC_OK) {
            goto fail;
        }
        row_bytes = tmp / 8u;
        status = fc_checked_add_size(row_bytes, 1u, &row_total);
        if (status != FC_OK) {
            goto fail;
        }
        status = fc_checked_mul_size(row_total, (size_t)height, &expected);
        if (status != FC_OK) {
            goto fail;
        }
        if (raw.len < expected) {
            status = FC_ERR_TRUNCATED;
            goto fail;
        }
        if (raw.len > expected) {
            status = FC_ERR_INVALID_FORMAT;
            goto fail;
        }

        /* Unfilter in place (each row is preceded by its filter byte). */
        bpp_filter = ((size_t)channels * (size_t)bit_depth + 7u) / 8u;
        if (bpp_filter == 0) {
            bpp_filter = 1;
        }
        for (y = 0; y < height; y++) {
            uint8_t *row = raw.data + (size_t)y * row_total + 1;
            const uint8_t *prev = NULL;
            uint8_t filter_type = row[-1];
            size_t i;
            if (y > 0) {
                prev = raw.data + ((size_t)y - 1u) * row_total + 1;
            }
            if (filter_type > 4) {
                status = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            for (i = 0; i < row_bytes; i++) {
                int a = (i >= bpp_filter) ? row[i - bpp_filter] : 0;
                int b = (prev != NULL) ? prev[i] : 0;
                int c = (prev != NULL && i >= bpp_filter) ? prev[i - bpp_filter] : 0;
                int predictor = 0;
                switch (filter_type) {
                case 0:
                    predictor = 0;
                    break;
                case 1:
                    predictor = a;
                    break;
                case 2:
                    predictor = b;
                    break;
                case 3:
                    predictor = (a + b) / 2;
                    break;
                default:
                    predictor = fc_png_paeth(a, b, c);
                    break;
                }
                row[i] = (uint8_t)(((int)row[i] + predictor) & 0xFF);
            }
        }

        switch (color_type) {
        case 0:
            out_format = FC_PIXFMT_GRAY8;
            out_channels = 1;
            break;
        case 4:
            out_format = FC_PIXFMT_GRAY_ALPHA8;
            out_channels = 2;
            break;
        case 2:
            out_format = FC_PIXFMT_RGB24;
            out_channels = 3;
            break;
        case 6:
            out_format = FC_PIXFMT_RGBA32;
            out_channels = 4;
            break;
        default: /* 3 */
            out_format = FC_PIXFMT_RGB24;
            out_channels = 3;
            break;
        }

        status = fc_image_create(width, height, out_format, &image);
        if (status != FC_OK) {
            goto fail;
        }

        for (y = 0; y < height; y++) {
            const uint8_t *src_row = raw.data + (size_t)y * row_total + 1;
            uint8_t *dst_row = image->data + (size_t)y * image->stride;
            uint32_t x;
            for (x = 0; x < width; x++) {
                uint8_t *dst = dst_row + (size_t)x * (size_t)out_channels;
                if (color_type == 3) {
                    uint8_t idx;
                    if (bit_depth == 8) {
                        idx = src_row[x];
                    } else {
                        idx = fc_png_extract_subbyte(src_row, x, bit_depth);
                    }
                    if ((size_t)idx >= palette_entries) {
                        status = FC_ERR_INVALID_FORMAT;
                        goto fail;
                    }
                    dst[0] = palette[(size_t)idx * 3u];
                    dst[1] = palette[(size_t)idx * 3u + 1u];
                    dst[2] = palette[(size_t)idx * 3u + 2u];
                } else if (bit_depth == 16) {
                    int ch;
                    for (ch = 0; ch < channels; ch++) {
                        size_t off = (((size_t)x * (size_t)channels) + (size_t)ch) * 2u;
                        dst[ch] = src_row[off]; /* high byte */
                    }
                } else if (bit_depth == 8) {
                    int ch;
                    for (ch = 0; ch < channels; ch++) {
                        dst[ch] = src_row[(size_t)x * (size_t)channels + (size_t)ch];
                    }
                } else {
                    /* Sub-byte grayscale: scale by bit replication ratio. */
                    int v = fc_png_extract_subbyte(src_row, x, bit_depth);
                    int maxv = (1 << bit_depth) - 1;
                    dst[0] = (uint8_t)((v * 255) / maxv);
                }
            }
        }
    }

    fc_buffer_free(&idat);
    fc_buffer_free(&raw);
    *out = image;
    return FC_OK;

fail:
    fc_buffer_free(&idat);
    fc_buffer_free(&raw);
    fc_image_destroy(image);
    return status;
}

/* ------------------------------------------------------------------ Encode */

static fc_status_t fc_png_append_chunk(fc_buffer_t *out, const char *type, const uint8_t *data,
                                       size_t len)
{
    size_t type_pos;
    uint32_t crc;
    fc_status_t st;

    if (len > (size_t)0x7FFFFFFFu) {
        return FC_ERR_OVERFLOW;
    }
    st = fc_buffer_append_u32be(out, (uint32_t)len);
    if (st != FC_OK) {
        return st;
    }
    type_pos = out->len;
    st = fc_buffer_append(out, type, 4);
    if (st != FC_OK) {
        return st;
    }
    if (len > 0) {
        st = fc_buffer_append(out, data, len);
        if (st != FC_OK) {
            return st;
        }
    }
    crc = fc_crc32(out->data + type_pos, 4u + len);
    return fc_buffer_append_u32be(out, crc);
}

fc_status_t fc_png_encode(const fc_image_t *image, fc_buffer_t *out)
{
    static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    fc_buffer_t raw;
    fc_buffer_t compressed;
    fc_image_t *converted = NULL;
    const fc_image_t *effective = image;
    uint8_t color_type = 0;
    fc_status_t status = FC_OK;
    uint32_t y;
    size_t packed_row_bytes = 0;
    uint8_t ihdr[13];

    fc_buffer_init(&raw);
    fc_buffer_init(&compressed);

    if (image == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_validate_dimensions(image->width, image->height);
    if (status != FC_OK) {
        return status;
    }
    {
        /* Canonical usable-image bound (as in fc_image's own checks):
         * every row but the last occupies a full stride, the last row
         * only its packed bytes. Requiring stride*height here would
         * reject padded sources whose allocation ends at the last
         * packed row. */
        size_t packed = 0;
        size_t last_row = 0;
        size_t needed = 0;
        status = fc_image_stride_for_width(image->width, image->format, &packed);
        if (status != FC_OK) {
            return status;
        }
        if (image->stride < packed) {
            return FC_ERR_INVALID_ARG;
        }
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

    switch (image->format) {
    case FC_PIXFMT_GRAY8:
        color_type = 0;
        break;
    case FC_PIXFMT_GRAY_ALPHA8:
        color_type = 4;
        break;
    case FC_PIXFMT_RGB24:
        color_type = 2;
        break;
    case FC_PIXFMT_BGR24:
        color_type = 2;
        status = fc_image_convert(image, FC_PIXFMT_RGB24, &converted);
        if (status != FC_OK) {
            goto done;
        }
        effective = converted;
        break;
    case FC_PIXFMT_RGBA32:
        color_type = 6;
        break;
    case FC_PIXFMT_BGRA32:
        color_type = 6;
        status = fc_image_convert(image, FC_PIXFMT_RGBA32, &converted);
        if (status != FC_OK) {
            goto done;
        }
        effective = converted;
        break;
    default:
        status = FC_ERR_INVALID_ARG;
        goto done;
    }

    {
        /* Validate the image actually being encoded (post-conversion)
         * the same way, and remember its packed row width: only
         * width*channels bytes per row may be copied out. Copying the
         * full stride would leak row padding into the PNG and read
         * past the last row's packed data when stride is padded. */
        size_t last_row = 0;
        size_t needed = 0;

        status = fc_image_stride_for_width(effective->width, effective->format,
                                           &packed_row_bytes);
        if (status != FC_OK) {
            goto done;
        }
        if (effective->stride < packed_row_bytes) {
            status = FC_ERR_INVALID_ARG;
            goto done;
        }
        status = fc_checked_mul_size(effective->stride, (size_t)(effective->height - 1u),
                                     &last_row);
        if (status != FC_OK) {
            goto done;
        }
        status = fc_checked_add_size(last_row, packed_row_bytes, &needed);
        if (status != FC_OK) {
            goto done;
        }
        if (effective->data_size < needed) {
            status = FC_ERR_INVALID_ARG;
            goto done;
        }
    }

    for (y = 0; y < effective->height; y++) {
        status = fc_buffer_append_u8(&raw, 0u); /* filter: None */
        if (status != FC_OK) {
            goto done;
        }
        status = fc_buffer_append(&raw, effective->data + (size_t)y * effective->stride,
                                  packed_row_bytes);
        if (status != FC_OK) {
            goto done;
        }
    }

    status = fc_zlib_compress(raw.data, raw.len, &compressed);
    if (status != FC_OK) {
        goto done;
    }

    status = fc_buffer_append(out, signature, 8);
    if (status != FC_OK) {
        goto done;
    }
    fc_png_put_be32(ihdr, effective->width);
    fc_png_put_be32(ihdr + 4, effective->height);
    ihdr[8] = 8;
    ihdr[9] = color_type;
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    status = fc_png_append_chunk(out, "IHDR", ihdr, 13);
    if (status != FC_OK) {
        goto done;
    }
    status = fc_png_append_chunk(out, "IDAT", compressed.data, compressed.len);
    if (status != FC_OK) {
        goto done;
    }
    status = fc_png_append_chunk(out, "IEND", NULL, 0);
    if (status != FC_OK) {
        goto done;
    }

done:
    fc_buffer_free(&raw);
    fc_buffer_free(&compressed);
    fc_image_destroy(converted);
    return status;
}

/* -------------------------------------------------------------- File I/O */

static fc_status_t fc_png_read_whole_file(const char *path, fc_buffer_t *out)
{
    FILE *file = fopen(path, "rb");
    uint8_t tmp[8192];
    size_t n;
    fc_status_t st;
    if (file == NULL) {
        return FC_ERR_IO;
    }
    while ((n = fread(tmp, 1, sizeof(tmp), file)) > 0) {
        st = fc_buffer_append(out, tmp, n);
        if (st != FC_OK) {
            (void)fclose(file);
            return st;
        }
    }
    if (ferror(file)) {
        (void)fclose(file);
        return FC_ERR_IO;
    }
    (void)fclose(file);
    return FC_OK;
}

fc_status_t fc_png_decode_file(const char *path, fc_image_t **out)
{
    fc_buffer_t contents;
    fc_status_t st;
    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_init(&contents);
    st = fc_png_read_whole_file(path, &contents);
    if (st != FC_OK) {
        fc_buffer_free(&contents);
        return st;
    }
    st = fc_png_decode(contents.data, contents.len, out);
    fc_buffer_free(&contents);
    return st;
}

fc_status_t fc_png_encode_file(const fc_image_t *image, const char *path)
{
    fc_buffer_t encoded;
    FILE *file;
    fc_status_t st;
    if (image == NULL || path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_init(&encoded);
    st = fc_png_encode(image, &encoded);
    if (st != FC_OK) {
        fc_buffer_free(&encoded);
        return st;
    }
    file = fopen(path, "wb");
    if (file == NULL) {
        fc_buffer_free(&encoded);
        return FC_ERR_IO;
    }
    if (encoded.len > 0 && fwrite(encoded.data, 1, encoded.len, file) != encoded.len) {
        (void)fclose(file);
        fc_buffer_free(&encoded);
        return FC_ERR_IO;
    }
    if (fclose(file) != 0) {
        fc_buffer_free(&encoded);
        return FC_ERR_IO;
    }
    fc_buffer_free(&encoded);
    return FC_OK;
}
