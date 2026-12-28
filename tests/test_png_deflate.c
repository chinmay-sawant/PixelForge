#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_deflate.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_png.h"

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

static void put_u32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static fc_status_t test_append_chunk(fc_buffer_t *out, const char *type, const uint8_t *data,
                                     size_t len)
{
    size_t type_pos = 0;
    uint32_t crc = 0;
    fc_status_t st = fc_buffer_append_u32be(out, (uint32_t)len);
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

/* Build a PNG in memory (test-side, using fc_crc32 + fc_zlib_compress). */
static fc_status_t build_png(fc_buffer_t *out, uint32_t width, uint32_t height, uint8_t bit_depth,
                             uint8_t color_type, const uint8_t *palette, size_t palette_len,
                             const uint8_t *raw_filtered, size_t raw_len)
{
    static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t ihdr[13];
    fc_buffer_t compressed;
    fc_status_t st = fc_buffer_append(out, signature, 8);
    if (st != FC_OK) {
        return st;
    }
    put_u32be(ihdr, width);
    put_u32be(ihdr + 4, height);
    ihdr[8] = bit_depth;
    ihdr[9] = color_type;
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    st = test_append_chunk(out, "IHDR", ihdr, 13);
    if (st != FC_OK) {
        return st;
    }
    if (palette != NULL && palette_len > 0) {
        st = test_append_chunk(out, "PLTE", palette, palette_len);
        if (st != FC_OK) {
            return st;
        }
    }
    fc_buffer_init(&compressed);
    st = fc_zlib_compress(raw_filtered, raw_len, &compressed);
    if (st != FC_OK) {
        fc_buffer_free(&compressed);
        return st;
    }
    st = test_append_chunk(out, "IDAT", compressed.data, compressed.len);
    fc_buffer_free(&compressed);
    if (st != FC_OK) {
        return st;
    }
    return test_append_chunk(out, "IEND", NULL, 0);
}

static size_t find_bytes(const uint8_t *data, size_t len, const char *needle)
{
    size_t nlen = strlen(needle);
    size_t i;
    if (nlen == 0 || len < nlen) {
        return len;
    }
    for (i = 0; i + nlen <= len; i++) {
        if (memcmp(data + i, needle, nlen) == 0) {
            return i;
        }
    }
    return len;
}

static void test_zlib_roundtrip(size_t size, const char *name)
{
    uint8_t *data = (uint8_t *)malloc(size > 0 ? size : 1);
    fc_buffer_t compressed;
    fc_buffer_t decompressed;
    uint32_t state = 0x12345678u;
    size_t i;
    fc_status_t st;
    int ok = 1;

    fc_buffer_init(&compressed);
    fc_buffer_init(&decompressed);
    if (data == NULL) {
        check(0, name);
        return;
    }
    for (i = 0; i < size; i++) {
        state = state * 1664525u + 1013904223u;
        data[i] = (uint8_t)(state >> 24);
    }
    st = fc_zlib_compress(data, size, &compressed);
    if (st != FC_OK) {
        ok = 0;
    }
    st = fc_zlib_decompress(compressed.data, compressed.len, &decompressed);
    if (st != FC_OK || decompressed.len != size ||
        (size > 0 && memcmp(data, decompressed.data, size) != 0)) {
        ok = 0;
    }
    check(ok, name);
    fc_buffer_free(&compressed);
    fc_buffer_free(&decompressed);
    free(data);
}

static void test_png_roundtrip(uint32_t width, uint32_t height, fc_pixel_format_t format,
                               const char *label)
{
    fc_image_t *image = NULL;
    fc_image_t *decoded = NULL;
    fc_buffer_t encoded;
    fc_status_t st;
    size_t i;
    char name[160];
    int ok = 1;

    fc_buffer_init(&encoded);
    st = fc_image_create(width, height, format, &image);
    if (st != FC_OK) {
        snprintf(name, sizeof(name), "png roundtrip %s", label);
        check(0, name);
        return;
    }
    for (i = 0; i < image->data_size; i++) {
        image->data[i] = (uint8_t)(((unsigned)i * 37u + 11u) & 0xFFu);
    }
    st = fc_png_encode(image, &encoded);
    if (st != FC_OK) {
        ok = 0;
    }
    st = fc_png_decode(encoded.data, encoded.len, &decoded);
    if (st != FC_OK || decoded == NULL) {
        ok = 0;
    } else if (decoded->width != width || decoded->height != height || decoded->format != format ||
               decoded->data_size != image->data_size ||
               memcmp(decoded->data, image->data, image->data_size) != 0) {
        ok = 0;
    }
    snprintf(name, sizeof(name), "png roundtrip %s", label);
    check(ok, name);
    fc_image_destroy(image);
    fc_image_destroy(decoded);
    fc_buffer_free(&encoded);
}

/* ------------------------------------------------ real compression cases */
static void test_deflate_compression(void)
{
    fc_status_t st;
    fc_buffer_t compressed;
    fc_buffer_t decompressed;

    /* Patterned roundtrips at boundary sizes (0, 1, 100). */
    {
        static const size_t sizes[] = {0, 1, 100};
        size_t s;
        for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            uint8_t data[100];
            size_t i;
            char name[160];
            int ok = 1;
            for (i = 0; i < sizeof(data); i++) {
                data[i] = (uint8_t)('a' + (int)(i % 26u));
            }
            fc_buffer_init(&compressed);
            fc_buffer_init(&decompressed);
            st = fc_zlib_compress(sizes[s] > 0 ? data : (const uint8_t *)"", sizes[s],
                                  &compressed);
            if (st != FC_OK) {
                ok = 0;
            }
            st = fc_zlib_decompress(compressed.data, compressed.len, &decompressed);
            if (st != FC_OK || decompressed.len != sizes[s] ||
                (sizes[s] > 0 && memcmp(data, decompressed.data, sizes[s]) != 0)) {
                ok = 0;
            }
            snprintf(name, sizeof(name), "zlib patterned roundtrip size %zu (real deflate)",
                     sizes[s]);
            check(ok, name);
            fc_buffer_free(&compressed);
            fc_buffer_free(&decompressed);
        }
    }

    /* Repeated text must compress to well under 2% of the input. */
    {
        static const char phrase[] = "FrameCore DEFLATE compresses repeated text. ";
        const size_t total = 10000;
        uint8_t *data = (uint8_t *)malloc(total);
        size_t i;
        int ok = 1;
        if (data == NULL) {
            check(0, "deflate roundtrip 10000-byte repeated text");
            check(0, "repeated text compresses to < 2% of input");
        } else {
            for (i = 0; i < total; i++) {
                data[i] = (uint8_t)phrase[i % (sizeof(phrase) - 1u)];
            }
            fc_buffer_init(&compressed);
            fc_buffer_init(&decompressed);
            st = fc_deflate_compress(data, total, &compressed);
            if (st != FC_OK) {
                ok = 0;
            }
            st = fc_deflate_decompress(compressed.data, compressed.len, &decompressed);
            if (st != FC_OK || decompressed.len != total ||
                memcmp(data, decompressed.data, total) != 0) {
                ok = 0;
            }
            check(ok, "deflate roundtrip 10000-byte repeated text");
            printf("INFO: repeated text %zu -> %zu bytes (%.2f%%)\n", total, compressed.len,
                   100.0 * (double)compressed.len / (double)total);
            check(compressed.len * 50u < total, "repeated text compresses to < 2% of input");
            fc_buffer_free(&compressed);
            fc_buffer_free(&decompressed);
            free(data);
        }
    }

    /* Incompressible data: stored fallback bounds the expansion. */
    {
        const size_t total = 70000;
        uint8_t *data = (uint8_t *)malloc(total);
        uint32_t state = 0x9E3779B9u;
        size_t i;
        size_t deflate_bound;
        int ok = 1;
        if (data == NULL) {
            check(0, "zlib roundtrip 70000-byte random data");
            check(0, "random data stays within stored-fallback bound");
        } else {
            for (i = 0; i < total; i++) {
                state = state * 1664525u + 1013904223u;
                data[i] = (uint8_t)(state >> 24);
            }
            fc_buffer_init(&compressed);
            fc_buffer_init(&decompressed);
            st = fc_zlib_compress(data, total, &compressed);
            if (st != FC_OK) {
                ok = 0;
            }
            st = fc_zlib_decompress(compressed.data, compressed.len, &decompressed);
            if (st != FC_OK || decompressed.len != total ||
                memcmp(data, decompressed.data, total) != 0) {
                ok = 0;
            }
            check(ok, "zlib roundtrip 70000-byte random data");
            fc_buffer_free(&compressed);
            fc_buffer_free(&decompressed);

            fc_buffer_init(&compressed);
            st = fc_deflate_compress(data, total, &compressed);
            deflate_bound = total + (total / 65535u) * 5u + 6u;
            printf("INFO: random data %zu -> %zu bytes deflate (bound %zu)\n", total,
                   compressed.len, deflate_bound);
            check(st == FC_OK && compressed.len <= deflate_bound,
                  "random data stays within stored-fallback bound");
            fc_buffer_free(&compressed);
            free(data);
        }
    }

    /* PNG-like filtered rows: filter byte + repeating pixel rows. */
    {
        const size_t rows = 128;
        const size_t row_bytes = 1u + 64u * 3u;
        const size_t total = rows * row_bytes;
        uint8_t *data = (uint8_t *)malloc(total);
        size_t r;
        size_t x;
        int ok = 1;
        if (data == NULL) {
            check(0, "zlib roundtrip PNG-like filtered rows");
        } else {
            for (r = 0; r < rows; r++) {
                uint8_t *row = data + r * row_bytes;
                row[0] = (uint8_t)(r % 3u); /* filter: None/Sub/Up */
                for (x = 0; x < 64u * 3u; x++) {
                    row[1u + x] = (uint8_t)(((x + (r % 8u) * 16u)) & 0xFFu);
                }
            }
            fc_buffer_init(&compressed);
            fc_buffer_init(&decompressed);
            st = fc_zlib_compress(data, total, &compressed);
            if (st != FC_OK) {
                ok = 0;
            }
            st = fc_zlib_decompress(compressed.data, compressed.len, &decompressed);
            if (st != FC_OK || decompressed.len != total ||
                memcmp(data, decompressed.data, total) != 0) {
                ok = 0;
            }
            printf("INFO: PNG-like rows %zu -> %zu bytes zlib\n", total, compressed.len);
            check(ok, "zlib roundtrip PNG-like filtered rows");
            fc_buffer_free(&compressed);
            fc_buffer_free(&decompressed);
            free(data);
        }
    }
}

/* ------------------------------------------- bounded inflate / PNG bomb */
static void test_zlib_bounded_and_png_bomb(void)
{
    static const char payload[] = "bounded inflate payload bounded inflate";
    const size_t payload_len = sizeof(payload) - 1u;
    fc_buffer_t compressed;
    fc_buffer_t out;
    fc_status_t st = FC_OK;

    fc_buffer_init(&compressed);
    st = fc_zlib_compress((const uint8_t *)payload, payload_len, &compressed);
    check(st == FC_OK, "zlib bounded: compress payload");

    fc_buffer_init(&out);
    st = fc_zlib_decompress_bounded(compressed.data, compressed.len, payload_len - 1u, &out);
    check(st == FC_ERR_OVERFLOW, "zlib bounded: cap one byte short overflows");
    fc_buffer_free(&out);

    fc_buffer_init(&out);
    st = fc_zlib_decompress_bounded(compressed.data, compressed.len, payload_len, &out);
    check(st == FC_OK && out.len == payload_len &&
              memcmp(out.data, payload, payload_len) == 0,
          "zlib bounded: exact cap succeeds");
    fc_buffer_free(&out);

    /* Bytes already in the buffer do not count against max_out. */
    fc_buffer_init(&out);
    st = fc_buffer_append(&out, "PRE", 3);
    if (st == FC_OK) {
        st = fc_zlib_decompress_bounded(compressed.data, compressed.len, payload_len, &out);
    }
    check(st == FC_OK && out.len == 3u + payload_len && memcmp(out.data, "PRE", 3) == 0 &&
              memcmp(out.data + 3, payload, payload_len) == 0,
          "zlib bounded: max_out counts only bytes produced by this call");
    fc_buffer_free(&out);
    fc_buffer_free(&compressed);

    /* PNG bomb: 1 MiB of zeros in a 1x1 gray8 IHDR (expected raw = 2
     * bytes). Decode must reject it without ever allocating anywhere
     * near the inflated size. The payload buffer is plain malloc so it
     * stays out of the fc_mem peak accounting. */
    {
        const size_t bomb_len = 1024u * 1024u;
        uint8_t *bomb = (uint8_t *)malloc(bomb_len);
        fc_buffer_t png;
        fc_image_t *decoded = NULL;
        fc_mem_stats_t before;
        fc_mem_stats_t during;
        size_t peak_delta = 0;

        if (bomb == NULL) {
            check(0, "png bomb rejected as invalid format");
            check(0, "png bomb peak allocation delta < 1 MiB");
            return;
        }
        memset(bomb, 0, bomb_len); /* first byte is the filter type */
        fc_buffer_init(&png);
        st = build_png(&png, 1, 1, 8, 0, NULL, 0, bomb, bomb_len);
        free(bomb);
        if (st != FC_OK) {
            check(0, "png bomb rejected as invalid format");
            check(0, "png bomb peak allocation delta < 1 MiB");
            fc_buffer_free(&png);
            return;
        }
        fc_mem_get_stats(&before);
        fc_mem_reset_stats(); /* resets peak, keeps live counters */
        st = fc_png_decode(png.data, png.len, &decoded);
        fc_mem_get_stats(&during);
        if (during.peak_live_bytes > before.live_bytes) {
            peak_delta = during.peak_live_bytes - before.live_bytes;
        }
        printf("INFO: png bomb file=%zu bytes into 1x1, status=%d, peak delta=%zu\n", png.len,
               (int)st, peak_delta);
        check(st == FC_ERR_INVALID_FORMAT && decoded == NULL,
              "png bomb (1 MiB into 1x1) rejected as invalid format");
        check(peak_delta < 1024u * 1024u, "png bomb peak allocation delta < 1 MiB");
        fc_image_destroy(decoded);
        fc_buffer_free(&png);
    }
}

/* ------------------------------------- padded-stride PNG encode (#16) */
static void test_png_encode_padded_stride(void)
{
    /* RGB24 3x2: packed row is 9 bytes, stride is padded to 13 with
     * 0xEE sentinels. The allocation is the canonical minimum
     * stride*(height-1)+packed = 22 bytes: last row has no padding. */
    static const uint8_t logical[18] = {10, 20, 30, 40, 50, 60, 70, 80, 90,
                                        15, 25, 35, 45, 55, 65, 75, 85, 95};
    const size_t packed = 9;
    const size_t stride = 13;
    const size_t data_size = stride + packed; /* 22 */
    uint8_t *data = (uint8_t *)malloc(data_size);
    fc_image_t src; /* stack struct; data is plain malloc, so this image
                       must never go through fc_image_destroy */
    fc_buffer_t encoded;
    fc_buffer_t inflated;
    fc_image_t *decoded = NULL;
    fc_status_t st = FC_OK;
    size_t x;
    size_t y;

    if (data == NULL) {
        check(0, "png encode padded-stride source decodes to logical pixels");
        check(0, "png encode padded stride: inflated IDAT has no 0xEE padding");
        return;
    }
    memset(data, 0xEE, data_size);
    for (y = 0; y < 2u; y++) {
        for (x = 0; x < packed; x++) {
            data[y * stride + x] = logical[y * packed + x];
        }
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&src, 0, sizeof(src));
    src.width = 3;
    src.height = 2;
    src.format = FC_PIXFMT_RGB24;
    src.data = data;
    src.stride = stride;
    src.data_size = data_size;

    {
        fc_buffer_t short_out;
        fc_buffer_init(&short_out);
        src.data_size = data_size - 1u;
        st = fc_png_encode(&src, &short_out);
        check(st == FC_ERR_INVALID_ARG && short_out.len == 0,
              "png encode rejects data_size one byte short of last packed row");
        fc_buffer_free(&short_out);
        src.data_size = data_size;
    }
    {
        fc_buffer_t bad_out;
        fc_buffer_init(&bad_out);
        src.stride = packed - 1u;
        st = fc_png_encode(&src, &bad_out);
        check(st == FC_ERR_INVALID_ARG && bad_out.len == 0,
              "png encode rejects stride smaller than packed row");
        fc_buffer_free(&bad_out);
        src.stride = stride;
    }

    fc_buffer_init(&encoded);
    st = fc_png_encode(&src, &encoded);
    if (st == FC_OK) {
        st = fc_png_decode(encoded.data, encoded.len, &decoded);
    }
    check(st == FC_OK && decoded != NULL && decoded->data_size == sizeof(logical) &&
              memcmp(decoded->data, logical, sizeof(logical)) == 0,
          "png encode padded-stride source decodes to logical pixels");

    /* The inflated IDAT must be filter byte + packed rows only: no
     * sentinel padding bytes anywhere. */
    {
        size_t idat_pos = find_bytes(encoded.data, encoded.len, "IDAT");
        size_t idat_len = 0;
        size_t i;
        int ok = 1;

        fc_buffer_init(&inflated);
        if (idat_pos == encoded.len || idat_pos < 4u) {
            ok = 0;
        } else {
            const uint8_t *lenp = encoded.data + idat_pos - 4u;
            idat_len = ((size_t)lenp[0] << 24) | ((size_t)lenp[1] << 16) |
                       ((size_t)lenp[2] << 8) | (size_t)lenp[3];
            if (idat_pos + 4u + idat_len > encoded.len ||
                fc_zlib_decompress(encoded.data + idat_pos + 4u, idat_len, &inflated) != FC_OK) {
                ok = 0;
            }
        }
        if (ok && inflated.len != 2u * (1u + packed)) {
            ok = 0;
        }
        if (ok) {
            /* Filter-aware check (wave 10 adaptive filters): filtered
               bytes may legitimately contain 0xEE, so reconstruct rows
               from whichever filter each row used and compare against
               the logical pixels instead of scanning raw inflated bytes. */
            uint8_t recon[2][64];
            size_t r = 0;
            if (packed > sizeof(recon[0])) {
                ok = 0;
            }
            for (r = 0; ok && r < 2u; r++) {
                const uint8_t *filt = inflated.data + r * (1u + packed) + 1u;
                uint8_t ftype = inflated.data[r * (1u + packed)];
                if (ftype > 4u) {
                    ok = 0;
                    break;
                }
                for (i = 0; i < packed; i++) {
                    int left = i >= 3u ? recon[r][i - 3u] : 0;
                    int up = r != 0u ? recon[r - 1u][i] : 0;
                    int upleft = (r != 0u && i >= 3u) ? (int)recon[r - 1u][i - 3u] : 0;
                    int pred = 0;
                    switch (ftype) {
                    case 0u:
                        pred = 0;
                        break;
                    case 1u:
                        pred = left;
                        break;
                    case 2u:
                        pred = up;
                        break;
                    case 3u:
                        pred = (left + up) / 2;
                        break;
                    default: {
                        int p = left + up - upleft;
                        int pa = p > left ? p - left : left - p;
                        int pb = p > up ? p - up : up - p;
                        int pc = p > upleft ? p - upleft : upleft - p;
                        pred = (pa <= pb && pa <= pc) ? left : (pb <= pc ? up : upleft);
                        break;
                    }
                    }
                    recon[r][i] = (uint8_t)(filt[i] + pred);
                }
                if (memcmp(recon[r], logical + r * packed, packed) != 0) {
                    ok = 0;
                }
            }
        }
        check(ok, "png encode padded stride: inflated IDAT reconstructs logical pixels");
        fc_buffer_free(&inflated);
    }

    fc_image_destroy(decoded);
    fc_buffer_free(&encoded);
    free(data);
}

int main(void)
{
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    fc_buffer_t buf;
    fc_buffer_t buf2;
    fc_status_t st;

    fc_mem_get_stats(&baseline);

    /* ------------------------------------------------ CRC32 / Adler32 */
    check(fc_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u,
          "crc32 \"123456789\" == 0xCBF43926");
    check(fc_adler32((const uint8_t *)"Wikipedia", 9) == 0x11E60398u,
          "adler32 \"Wikipedia\" == 0x11E60398");

    /* ------------------------------------------------ zlib roundtrips */
    test_zlib_roundtrip(0, "zlib roundtrip size 0");
    test_zlib_roundtrip(1, "zlib roundtrip size 1");
    test_zlib_roundtrip(100, "zlib roundtrip size 100");
    test_zlib_roundtrip(70000, "zlib roundtrip size 70000 (multi-block)");

    /* --------------------------------------- repeating pattern >= 40 KiB */
    {
        static const char phrase[] = "FrameCoreDEFLATE!";
        const size_t phrase_len = strlen(phrase);
        const size_t total = phrase_len * 3000u; /* 51000 bytes */
        uint8_t *expected = (uint8_t *)malloc(total);
        int ok = 1;
        size_t i;
        if (expected == NULL) {
            check(0, "deflate roundtrip 51000-byte repeating pattern");
        } else {
            for (i = 0; i < total; i++) {
                expected[i] = (uint8_t)phrase[i % phrase_len];
            }
            fc_buffer_init(&buf);
            fc_buffer_init(&buf2);
            st = fc_deflate_compress(expected, total, &buf);
            if (st != FC_OK) {
                ok = 0;
            }
            st = fc_deflate_decompress(buf.data, buf.len, &buf2);
            if (st != FC_OK || buf2.len != total || memcmp(buf2.data, expected, total) != 0) {
                ok = 0;
            }
            check(ok, "deflate roundtrip 51000-byte repeating pattern");
            fc_buffer_free(&buf);
            fc_buffer_free(&buf2);
            free(expected);
        }
    }
    {
        /* zlib stream (level 9) of "FrameCoreDEFLATE!" x 3000 produced by
         * Python's zlib: exercises Huffman blocks and window copies. */
        static const uint8_t py_stream[] = {
            120, 218, 237, 200, 177, 13,  0,   16,  16,  0,   192, 89,  140, 34,  248, 74,  105,
            1,   133, 82,  36,  246, 47,  172, 161, 184, 43,  47,  238, 220, 171, 156, 187, 106,
            139, 158, 71,  75,  33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,
            66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,
            33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132,
            16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,
            8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,
            132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,
            66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,   33,  132, 16,  66,  8,
            33,  132, 16,  66,  8,   33,  132, 16,  226, 231, 120, 148, 101, 236, 241};
        static const char phrase[] = "FrameCoreDEFLATE!";
        const size_t phrase_len = strlen(phrase);
        const size_t total = phrase_len * 3000u;
        uint8_t *expected = (uint8_t *)malloc(total);
        size_t i;
        int ok = 1;
        if (expected == NULL) {
            check(0, "inflate Python zlib stream (51000 bytes, window copies)");
        } else {
            for (i = 0; i < total; i++) {
                expected[i] = (uint8_t)phrase[i % phrase_len];
            }
            fc_buffer_init(&buf);
            st = fc_zlib_decompress(py_stream, sizeof(py_stream), &buf);
            if (st != FC_OK || buf.len != total || memcmp(buf.data, expected, total) != 0) {
                ok = 0;
            }
            check(ok, "inflate Python zlib stream (51000 bytes, window copies)");
            fc_buffer_free(&buf);
            free(expected);
        }
    }

    /* -------------------------------------- corrupted / truncated input */
    {
        static const uint8_t payload[] = "hello framecore hello framecore";
        fc_buffer_init(&buf);
        st = fc_zlib_compress(payload, sizeof(payload) - 1, &buf);
        check(st == FC_OK && buf.len >= 2, "zlib compress hello payload");
        if (st == FC_OK && buf.len >= 2) {
            uint8_t saved0 = buf.data[0];
            uint8_t saved1 = buf.data[1];
            fc_buffer_init(&buf2);
            buf.data[0] = 0x78u;
            buf.data[1] = 0x00u; /* breaks the %31 header check */
            st = fc_zlib_decompress(buf.data, buf.len, &buf2);
            check(st == FC_ERR_INVALID_FORMAT, "corrupted zlib header rejected");
            fc_buffer_free(&buf2);
            buf.data[0] = saved0;
            buf.data[1] = saved1;
            fc_buffer_init(&buf2);
            st = fc_zlib_decompress(buf.data, buf.len - 3, &buf2);
            check(st != FC_OK, "truncated zlib stream rejected");
            fc_buffer_free(&buf2);
        }
        fc_buffer_free(&buf);
    }
    {
        static const uint8_t payload[] = "truncated deflate payload test";
        fc_buffer_init(&buf);
        st = fc_deflate_compress(payload, sizeof(payload) - 1, &buf);
        if (st == FC_OK && buf.len > 4) {
            fc_buffer_init(&buf2);
            st = fc_deflate_decompress(buf.data, buf.len / 2, &buf2);
            check(st != FC_OK, "truncated deflate stream rejected");
            fc_buffer_free(&buf2);
        } else {
            check(0, "truncated deflate stream rejected");
        }
        fc_buffer_free(&buf);
    }

    /* ------------------------------------------------ PNG encode/decode */
    test_png_roundtrip(1, 1, FC_PIXFMT_GRAY8, "gray 1x1");
    test_png_roundtrip(3, 2, FC_PIXFMT_GRAY8, "gray 3x2");
    test_png_roundtrip(17, 5, FC_PIXFMT_GRAY8, "gray 17x5");
    test_png_roundtrip(1, 1, FC_PIXFMT_GRAY_ALPHA8, "gray-alpha 1x1");
    test_png_roundtrip(3, 2, FC_PIXFMT_GRAY_ALPHA8, "gray-alpha 3x2");
    test_png_roundtrip(17, 5, FC_PIXFMT_GRAY_ALPHA8, "gray-alpha 17x5");
    test_png_roundtrip(1, 1, FC_PIXFMT_RGB24, "rgb 1x1");
    test_png_roundtrip(3, 2, FC_PIXFMT_RGB24, "rgb 3x2");
    test_png_roundtrip(17, 5, FC_PIXFMT_RGB24, "rgb 17x5");
    test_png_roundtrip(1, 1, FC_PIXFMT_RGBA32, "rgba 1x1");
    test_png_roundtrip(3, 2, FC_PIXFMT_RGBA32, "rgba 3x2");
    test_png_roundtrip(17, 5, FC_PIXFMT_RGBA32, "rgba 17x5");

    {
        /* BGR24 encodes as RGB (via conversion). */
        fc_image_t *image = NULL;
        fc_image_t *decoded = NULL;
        fc_buffer_init(&buf);
        st = fc_image_create(1, 1, FC_PIXFMT_BGR24, &image);
        if (st != FC_OK || image == NULL) {
            check(0, "png encode BGR24 converts to RGB");
        } else {
            image->data[0] = 10; /* B */
            image->data[1] = 20; /* G */
            image->data[2] = 30; /* R */
            st = fc_png_encode(image, &buf);
            if (st == FC_OK) {
                st = fc_png_decode(buf.data, buf.len, &decoded);
            }
            check(st == FC_OK && decoded != NULL && decoded->format == FC_PIXFMT_RGB24 &&
                      decoded->data[0] == 30 && decoded->data[1] == 20 && decoded->data[2] == 10,
                  "png encode BGR24 converts to RGB");
        }
        fc_image_destroy(image);
        fc_image_destroy(decoded);
        fc_buffer_free(&buf);
    }

    /* ------------------------------------- handcrafted 1-bit grayscale */
    {
        static const uint8_t raw_filtered[] = {
            0, 0xB2, /* 10110010 -> 255,0,255,255,0,0,255,0 */
            0, 0x4D  /* 01001101 -> 0,255,0,0,255,255,0,255 */
        };
        static const uint8_t expected[] = {255, 0,   255, 255, 0,   0,   255, 0,
                                           0,   255, 0,   0,   255, 255, 0,   255};
        fc_image_t *decoded = NULL;
        fc_buffer_init(&buf);
        st = build_png(&buf, 8, 2, 1, 0, NULL, 0, raw_filtered, sizeof(raw_filtered));
        if (st == FC_OK) {
            st = fc_png_decode(buf.data, buf.len, &decoded);
        }
        check(st == FC_OK && decoded != NULL && decoded->format == FC_PIXFMT_GRAY8 &&
                  decoded->data_size == sizeof(expected) &&
                  memcmp(decoded->data, expected, sizeof(expected)) == 0,
              "handcrafted 1-bit gray PNG decodes with scaling");
        fc_image_destroy(decoded);
        fc_buffer_free(&buf);
    }

    /* ------------------------------------------------ handcrafted palette */
    {
        static const uint8_t palette[] = {255, 0, 0, 0, 255, 0};
        static const uint8_t raw_filtered[] = {0, 0, 1, 0};
        static const uint8_t expected[] = {255, 0, 0, 0, 255, 0, 255, 0, 0};
        fc_image_t *decoded = NULL;
        fc_buffer_init(&buf);
        st = build_png(&buf, 3, 1, 8, 3, palette, sizeof(palette), raw_filtered,
                       sizeof(raw_filtered));
        if (st == FC_OK) {
            st = fc_png_decode(buf.data, buf.len, &decoded);
        }
        check(st == FC_OK && decoded != NULL && decoded->format == FC_PIXFMT_RGB24 &&
                  decoded->data_size == sizeof(expected) &&
                  memcmp(decoded->data, expected, sizeof(expected)) == 0,
              "handcrafted palette PNG decodes via PLTE");
        fc_image_destroy(decoded);
        fc_buffer_free(&buf);
    }
    {
        static const uint8_t palette[] = {255, 0, 0, 0, 255, 0};
        static const uint8_t raw_filtered[] = {0, 5, 1, 0}; /* index 5: OOR */
        fc_image_t *decoded = NULL;
        fc_buffer_init(&buf);
        st = build_png(&buf, 3, 1, 8, 3, palette, sizeof(palette), raw_filtered,
                       sizeof(raw_filtered));
        if (st == FC_OK) {
            st = fc_png_decode(buf.data, buf.len, &decoded);
        }
        check(st == FC_ERR_INVALID_FORMAT && decoded == NULL,
              "palette index out of range rejected");
        fc_image_destroy(decoded);
        fc_buffer_free(&buf);
    }

    /* ------------------------------------------- handcrafted row filters */
    {
        /* 2x2 RGB: intended rows (10,20,30)(40,50,60) /
         * (70,80,90)(100,110,120). Row 0 uses Sub, row 1 uses Up. */
        static const uint8_t raw_filtered[] = {1, 10, 20, 30, 30, 30, 30,
                                               2, 60, 60, 60, 60, 60, 60};
        static const uint8_t expected[] = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120};
        fc_image_t *decoded = NULL;
        fc_buffer_init(&buf);
        st = build_png(&buf, 2, 2, 8, 2, NULL, 0, raw_filtered, sizeof(raw_filtered));
        if (st == FC_OK) {
            st = fc_png_decode(buf.data, buf.len, &decoded);
        }
        check(st == FC_OK && decoded != NULL && decoded->data_size == sizeof(expected) &&
                  memcmp(decoded->data, expected, sizeof(expected)) == 0,
              "handcrafted Sub/Up-filtered PNG decodes");
        fc_image_destroy(decoded);
        fc_buffer_free(&buf);
    }

    /* ------------------------------------------- malformed PNG rejection */
    {
        fc_image_t *image = NULL;
        fc_image_t *decoded = NULL;
        fc_buffer_init(&buf);
        st = fc_image_create(3, 2, FC_PIXFMT_RGB24, &image);
        if (st == FC_OK && image != NULL) {
            memset(image->data, 0x5A, image->data_size);
            st = fc_png_encode(image, &buf);
        }
        if (st != FC_OK || buf.len < 2) {
            check(0, "bad CRC chunk rejected");
            check(0, "truncated IDAT rejected");
        } else {
            uint8_t saved = buf.data[buf.len - 1];
            buf.data[buf.len - 1] = (uint8_t)(saved ^ 0xFFu);
            st = fc_png_decode(buf.data, buf.len, &decoded);
            check(st == FC_ERR_INVALID_FORMAT && decoded == NULL, "bad CRC chunk rejected");
            buf.data[buf.len - 1] = saved;

            {
                size_t idat_pos = find_bytes(buf.data, buf.len, "IDAT");
                size_t trunc_len = idat_pos + 6u; /* inside IDAT data */
                if (trunc_len < buf.len) {
                    st = fc_png_decode(buf.data, trunc_len, &decoded);
                    check(st != FC_OK && decoded == NULL, "truncated IDAT rejected");
                } else {
                    check(0, "truncated IDAT rejected");
                }
            }
        }
        fc_image_destroy(image);
        fc_image_destroy(decoded);
        fc_buffer_free(&buf);
    }
    {
        static const uint8_t garbage[] = "this is definitely not a PNG file........";
        fc_image_t *decoded = NULL;
        st = fc_png_decode(garbage, sizeof(garbage) - 1, &decoded);
        check(st != FC_OK && decoded == NULL, "garbage input rejected");
        st = fc_png_decode(garbage, 0, &decoded);
        check(st != FC_OK && decoded == NULL, "empty input rejected");
        fc_image_destroy(decoded);
    }

    /* ------------------------------------------ real DEFLATE compression */
    test_deflate_compression();

    /* ------------------------------- bounded inflate / padded encode */
    test_zlib_bounded_and_png_bomb();
    test_png_encode_padded_stride();

    /* ------------------------------------------------------------ leaks */
    fc_mem_get_stats(&after);
    if (after.live_allocations != baseline.live_allocations ||
        after.live_bytes != baseline.live_bytes) {
        printf("leak detail: live_allocations %zu -> %zu, live_bytes %zu -> %zu\n",
               baseline.live_allocations, after.live_allocations, baseline.live_bytes,
               after.live_bytes);
    }
    check(after.live_allocations == baseline.live_allocations &&
              after.live_bytes == baseline.live_bytes,
          "no leaked allocations (fc_mem stats baseline)");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
