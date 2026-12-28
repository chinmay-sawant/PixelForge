#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_bmp.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_ppm.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        g_checks++;                                                                                \
        if (!(cond)) {                                                                             \
            g_failures++;                                                                          \
            printf("FAIL: %s (line %d)\n", (msg), __LINE__);                                       \
        }                                                                                          \
    } while (0)

static fc_status_t set_px(fc_image_t *img, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b,
                          uint8_t a)
{
    fc_pixel_t p;
    p.r = r;
    p.g = g;
    p.b = b;
    p.a = a;
    return fc_image_set_pixel(img, x, y, p);
}

static int images_equal(const fc_image_t *a, const fc_image_t *b)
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
    return memcmp(a->data, b->data, a->data_size) == 0;
}

static int pixel_is(const fc_image_t *img, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b,
                    uint8_t a)
{
    fc_pixel_t p;
    if (fc_image_get_pixel(img, x, y, &p) != FC_OK) {
        return 0;
    }
    return p.r == r && p.g == g && p.b == b && p.a == a;
}

static void patch_u32le(uint8_t *data, size_t off, uint32_t v)
{
    data[off] = (uint8_t)(v & 0xffu);
    data[off + 1u] = (uint8_t)((v >> 8) & 0xffu);
    data[off + 2u] = (uint8_t)((v >> 16) & 0xffu);
    data[off + 3u] = (uint8_t)((v >> 24) & 0xffu);
}

static void test_ppm_binary_roundtrip(void)
{
    fc_image_t *img = NULL;
    CHECK(fc_image_create(3u, 2u, FC_PIXFMT_RGB24, &img) == FC_OK, "ppm create 3x2");
    if (img == NULL) {
        return;
    }
    static const uint8_t vals[2][3][3] = {
        {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}},
        {{10, 20, 30}, {40, 50, 60}, {70, 80, 90}},
    };
    for (uint32_t y = 0; y < 2u; y++) {
        for (uint32_t x = 0; x < 3u; x++) {
            CHECK(set_px(img, x, y, vals[y][x][0], vals[y][x][1], vals[y][x][2], 255u) == FC_OK,
                  "ppm set pixel");
        }
    }
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    CHECK(fc_ppm_encode(img, &buf) == FC_OK, "ppm encode binary");
    CHECK(buf.len > 11u && memcmp(buf.data, "P6\n3 2\n255\n", 11u) == 0, "ppm header");
    fc_image_t *dec = NULL;
    CHECK(fc_ppm_decode(buf.data, buf.len, &dec) == FC_OK, "ppm decode binary");
    CHECK(images_equal(img, dec), "ppm binary roundtrip exact");
    fc_image_destroy(dec);
    fc_buffer_free(&buf);
    fc_image_destroy(img);
}

static void test_ppm_ascii_and_gray(void)
{
    static const char p3[] = "P3\n# a comment\n2 1\n255\n255 0 0 0 255 0\n";
    fc_image_t *img = NULL;
    CHECK(fc_ppm_decode((const uint8_t *)p3, sizeof(p3) - 1u, &img) == FC_OK, "P3 decode");
    CHECK(img != NULL && img->format == FC_PIXFMT_RGB24 && img->width == 2u && img->height == 1u,
          "P3 dims/format");
    CHECK(pixel_is(img, 0u, 0u, 255u, 0u, 0u, 255u), "P3 pixel0");
    CHECK(pixel_is(img, 1u, 0u, 0u, 255u, 0u, 255u), "P3 pixel1");
    fc_image_destroy(img);

    /* P2 ASCII gray with comment between tokens. */
    static const char p2[] = "P2 # gray\n2 1\n255\n10 200\n";
    img = NULL;
    CHECK(fc_ppm_decode((const uint8_t *)p2, sizeof(p2) - 1u, &img) == FC_OK, "P2 decode");
    CHECK(img != NULL && img->format == FC_PIXFMT_GRAY8, "P2 format");
    CHECK(pixel_is(img, 0u, 0u, 10u, 10u, 10u, 255u), "P2 pixel0");
    CHECK(pixel_is(img, 1u, 0u, 200u, 200u, 200u, 255u), "P2 pixel1");
    fc_image_destroy(img);

    /* P5 binary gray, handcrafted. */
    static const uint8_t p5[] = {'P', '5', '\n', '2', ' ', '1', '\n', '2', '5', '5', '\n', 10, 200};
    img = NULL;
    CHECK(fc_ppm_decode(p5, sizeof(p5), &img) == FC_OK, "P5 decode");
    CHECK(img != NULL && img->format == FC_PIXFMT_GRAY8, "P5 format");
    CHECK(pixel_is(img, 0u, 0u, 10u, 10u, 10u, 255u), "P5 pixel0");
    CHECK(pixel_is(img, 1u, 0u, 200u, 200u, 200u, 255u), "P5 pixel1");
    fc_image_destroy(img);

    /* P5 encode roundtrip from a GRAY8 source. */
    fc_image_t *gimg = NULL;
    CHECK(fc_image_create(2u, 1u, FC_PIXFMT_GRAY8, &gimg) == FC_OK, "P5 encode create");
    if (gimg != NULL) {
        CHECK(set_px(gimg, 0u, 0u, 10u, 10u, 10u, 255u) == FC_OK, "P5 encode set0");
        CHECK(set_px(gimg, 1u, 0u, 200u, 200u, 200u, 255u) == FC_OK, "P5 encode set1");
        fc_buffer_t gbuf;
        fc_buffer_init(&gbuf);
        CHECK(fc_ppm_encode(gimg, &gbuf) == FC_OK, "P5 encode");
        CHECK(gbuf.len > 2u && gbuf.data[0] == 'P' && gbuf.data[1] == '5', "P5 encode magic");
        img = NULL;
        CHECK(fc_ppm_decode(gbuf.data, gbuf.len, &img) == FC_OK, "P5 encode decode");
        CHECK(images_equal(gimg, img), "P5 encode roundtrip exact");
        fc_image_destroy(img);
        fc_buffer_free(&gbuf);
        fc_image_destroy(gimg);
    }
}

static void test_ppm_scaling_comments_rejects(void)
{
    /* maxval 15: sample 15 -> 255; sample 7 -> (7*255+7)/15 = 119. */
    static const uint8_t scaled[] = {'P', '6', '\n', '1', ' ', '1', '\n', '1', '5', '\n', 15, 0, 7};
    fc_image_t *img = NULL;
    CHECK(fc_ppm_decode(scaled, sizeof(scaled), &img) == FC_OK, "ppm maxval15 decode");
    CHECK(pixel_is(img, 0u, 0u, 255u, 0u, 119u, 255u), "ppm maxval15 scaling");
    fc_image_destroy(img);

    /* maxval > 255: 2-byte big-endian samples. 32768 -> 128, 65535 -> 255. */
    static const uint8_t wide[] = {'P', '6', '\n', '1',  ' ',  '1',  '\n', '6',  '5', '5',
                                   '3', '5', '\n', 0xFF, 0xFF, 0x80, 0x00, 0x00, 0x00};
    img = NULL;
    CHECK(fc_ppm_decode(wide, sizeof(wide), &img) == FC_OK, "ppm maxval65535 decode");
    CHECK(pixel_is(img, 0u, 0u, 255u, 128u, 0u, 255u), "ppm 16-bit scaling");
    fc_image_destroy(img);

    /* Comment between binary header tokens. */
    static const char commented[] = "P6\n# hello\n1 1\n255\n\x01\x02\x03";
    img = NULL;
    CHECK(fc_ppm_decode((const uint8_t *)commented, sizeof(commented) - 1u, &img) == FC_OK,
          "ppm comment decode");
    CHECK(pixel_is(img, 0u, 0u, 1u, 2u, 3u, 255u), "ppm comment pixel");
    fc_image_destroy(img);

    /* Truncated raster: 2x1 RGB needs 6 bytes, only 3 present. */
    static const uint8_t trunc[] = {'P', '6', '\n', '2',  ' ', '1', '\n',
                                    '2', '5', '5',  '\n', 1,   2,   3};
    img = NULL;
    CHECK(fc_ppm_decode(trunc, sizeof(trunc), &img) == FC_ERR_TRUNCATED, "ppm truncated raster");
    CHECK(img == NULL, "ppm truncated leaves NULL");

    /* Garbage magic. */
    static const char garbage[] = "XX\n1 1\n255\nabc";
    img = NULL;
    CHECK(fc_ppm_decode((const uint8_t *)garbage, sizeof(garbage) - 1u, &img) != FC_OK,
          "ppm garbage magic rejected");

    /* maxval 0 rejected. */
    static const uint8_t badmax[] = {'P', '6', '\n', '1', ' ', '1', '\n', '0', '\n', 1, 2, 3};
    img = NULL;
    CHECK(fc_ppm_decode(badmax, sizeof(badmax), &img) != FC_OK, "ppm maxval0 rejected");

    /* NULL args. */
    CHECK(fc_ppm_decode(NULL, 0u, &img) == FC_ERR_TRUNCATED, "ppm empty truncated");
    CHECK(fc_ppm_decode((const uint8_t *)"P6", 2u, NULL) == FC_ERR_INVALID_ARG, "ppm NULL out");
}

static void test_bmp_roundtrip_24(void)
{
    fc_image_t *img = NULL;
    /* Odd width 3 exercises row padding (9 -> 12 bytes). */
    CHECK(fc_image_create(3u, 2u, FC_PIXFMT_RGB24, &img) == FC_OK, "bmp24 create");
    if (img == NULL) {
        return;
    }
    static const uint8_t vals[2][3][3] = {
        {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}},
        {{10, 20, 30}, {40, 50, 60}, {70, 80, 90}},
    };
    for (uint32_t y = 0; y < 2u; y++) {
        for (uint32_t x = 0; x < 3u; x++) {
            CHECK(set_px(img, x, y, vals[y][x][0], vals[y][x][1], vals[y][x][2], 255u) == FC_OK,
                  "bmp24 set pixel");
        }
    }
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    CHECK(fc_bmp_encode(img, &buf) == FC_OK, "bmp24 encode");
    CHECK(buf.len == 54u + 12u * 2u, "bmp24 padded size");
    CHECK(buf.len >= 2u && buf.data[0] == 'B' && buf.data[1] == 'M', "bmp24 magic");
    fc_image_t *dec = NULL;
    CHECK(fc_bmp_decode(buf.data, buf.len, &dec) == FC_OK, "bmp24 decode");
    CHECK(images_equal(img, dec), "bmp24 roundtrip exact");
    fc_image_destroy(dec);
    fc_buffer_free(&buf);
    fc_image_destroy(img);
}

static void test_bmp_roundtrip_32(void)
{
    fc_image_t *img = NULL;
    CHECK(fc_image_create(2u, 2u, FC_PIXFMT_RGBA32, &img) == FC_OK, "bmp32 create");
    if (img == NULL) {
        return;
    }
    CHECK(set_px(img, 0u, 0u, 255u, 0u, 0u, 0u) == FC_OK, "bmp32 set 0");
    CHECK(set_px(img, 1u, 0u, 0u, 255u, 0u, 128u) == FC_OK, "bmp32 set 1");
    CHECK(set_px(img, 0u, 1u, 0u, 0u, 255u, 255u) == FC_OK, "bmp32 set 2");
    CHECK(set_px(img, 1u, 1u, 10u, 20u, 30u, 42u) == FC_OK, "bmp32 set 3");

    fc_buffer_t buf;
    fc_buffer_init(&buf);
    CHECK(fc_bmp_encode(img, &buf) == FC_OK, "bmp32 encode");
    CHECK(buf.len == 54u + 8u * 2u, "bmp32 size");
    fc_image_t *dec = NULL;
    CHECK(fc_bmp_decode(buf.data, buf.len, &dec) == FC_OK, "bmp32 decode");
    CHECK(images_equal(img, dec), "bmp32 roundtrip exact (alpha preserved)");
    fc_image_destroy(dec);
    fc_buffer_free(&buf);
    fc_image_destroy(img);
}

static void test_bmp_rejects(void)
{
    fc_image_t *img = NULL;
    CHECK(fc_image_create(2u, 1u, FC_PIXFMT_RGB24, &img) == FC_OK, "bmp reject create");
    if (img == NULL) {
        return;
    }
    CHECK(set_px(img, 0u, 0u, 1u, 2u, 3u, 255u) == FC_OK, "bmp reject set0");
    CHECK(set_px(img, 1u, 0u, 4u, 5u, 6u, 255u) == FC_OK, "bmp reject set1");
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    CHECK(fc_bmp_encode(img, &buf) == FC_OK, "bmp reject encode base");

    /* Truncated header. */
    fc_image_t *dec = NULL;
    CHECK(fc_bmp_decode(buf.data, 10u, &dec) != FC_OK, "bmp truncated header rejected");
    CHECK(dec == NULL, "bmp truncated leaves NULL");
    /* Truncated pixel array. */
    CHECK(fc_bmp_decode(buf.data, buf.len - 1u, &dec) != FC_OK, "bmp truncated pixels rejected");

    /* Bad compression: offset 30 in encoded buffer. */
    if (buf.len > 34u) {
        patch_u32le(buf.data, 30u, 1u);
        CHECK(fc_bmp_decode(buf.data, buf.len, &dec) == FC_ERR_UNSUPPORTED,
              "bmp bad compression unsupported");
        patch_u32le(buf.data, 30u, 0u);
    }

    /* Zero width: offset 18. */
    if (buf.len > 22u) {
        patch_u32le(buf.data, 18u, 0u);
        CHECK(fc_bmp_decode(buf.data, buf.len, &dec) != FC_OK, "bmp zero width rejected");
        patch_u32le(buf.data, 18u, 2u);
    }

    /* Bad magic. */
    if (buf.len > 0u) {
        uint8_t saved = buf.data[0];
        buf.data[0] = (uint8_t)'Z';
        CHECK(fc_bmp_decode(buf.data, buf.len, &dec) == FC_ERR_INVALID_FORMAT,
              "bmp bad magic rejected");
        buf.data[0] = saved;
    }

    fc_buffer_free(&buf);
    fc_image_destroy(img);
}

static void test_bmp_palette_and_topdown(void)
{
    /* Handcrafted 8bpp BMP, 2x1, palette: idx0 = blue (BGR 255,0,0), idx1 = red. */
    uint8_t bmp[54 + 8 + 4];
    memset(bmp, 0, sizeof(bmp));
    bmp[0] = (uint8_t)'B';
    bmp[1] = (uint8_t)'M';
    patch_u32le(bmp, 2u, (uint32_t)sizeof(bmp));
    patch_u32le(bmp, 10u, 54u + 8u); /* data offset after 2 palette entries */
    patch_u32le(bmp, 14u, 40u);
    patch_u32le(bmp, 18u, 2u);
    patch_u32le(bmp, 22u, 1u);
    bmp[26] = 1u; /* planes */
    bmp[28] = 8u; /* bpp */
    patch_u32le(bmp, 30u, 0u);
    patch_u32le(bmp, 46u, 0u); /* colors_used = 0 -> 256, clamped by available */
    /* palette entry 0: B=255,G=0,R=0 ; entry 1: B=0,G=0,R=255 */
    bmp[54] = 255u;
    bmp[60] = 255u;
    /* pixels bottom-up single row: indices 0,1 then 2 pad bytes */
    bmp[62] = 0u;
    bmp[63] = 1u;

    fc_image_t *img = NULL;
    CHECK(fc_bmp_decode(bmp, sizeof(bmp), &img) == FC_OK, "bmp8 decode");
    CHECK(img != NULL && img->format == FC_PIXFMT_RGB24, "bmp8 format");
    CHECK(pixel_is(img, 0u, 0u, 0u, 0u, 255u, 255u), "bmp8 pixel0 blue");
    CHECK(pixel_is(img, 1u, 0u, 255u, 0u, 0u, 255u), "bmp8 pixel1 red");
    fc_image_destroy(img);

    /* Top-down 24bpp: height = -1, single row. */
    uint8_t td[54 + 4];
    memset(td, 0, sizeof(td));
    td[0] = (uint8_t)'B';
    td[1] = (uint8_t)'M';
    patch_u32le(td, 2u, (uint32_t)sizeof(td));
    patch_u32le(td, 10u, 54u);
    patch_u32le(td, 14u, 40u);
    patch_u32le(td, 18u, 1u);
    patch_u32le(td, 22u, 0xFFFFFFFFu); /* -1 */
    td[26] = 1u;
    td[28] = 24u;
    /* BGR 30,20,10 -> RGB 10,20,30, pad 0 */
    td[54] = 30u;
    td[55] = 20u;
    td[56] = 10u;
    img = NULL;
    CHECK(fc_bmp_decode(td, sizeof(td), &img) == FC_OK, "bmp top-down decode");
    CHECK(pixel_is(img, 0u, 0u, 10u, 20u, 30u, 255u), "bmp top-down pixel");
    fc_image_destroy(img);
}

static void test_file_roundtrips(void)
{
    const char *ppm_path = "/tmp/fc_test_codec.ppm";
    const char *bmp_path = "/tmp/fc_test_codec.bmp";

    fc_image_t *img = NULL;
    CHECK(fc_image_create(2u, 2u, FC_PIXFMT_RGB24, &img) == FC_OK, "file create");
    if (img == NULL) {
        return;
    }
    CHECK(set_px(img, 0u, 0u, 9u, 8u, 7u, 255u) == FC_OK, "file set0");
    CHECK(set_px(img, 1u, 0u, 6u, 5u, 4u, 255u) == FC_OK, "file set1");
    CHECK(set_px(img, 0u, 1u, 3u, 2u, 1u, 255u) == FC_OK, "file set2");
    CHECK(set_px(img, 1u, 1u, 0u, 128u, 255u, 255u) == FC_OK, "file set3");

    CHECK(fc_ppm_encode_file(img, ppm_path) == FC_OK, "ppm encode_file");
    fc_image_t *dec = NULL;
    CHECK(fc_ppm_decode_file(ppm_path, &dec) == FC_OK, "ppm decode_file");
    CHECK(images_equal(img, dec), "ppm file roundtrip exact");
    fc_image_destroy(dec);
    dec = NULL;

    CHECK(fc_bmp_encode_file(img, bmp_path) == FC_OK, "bmp encode_file");
    CHECK(fc_bmp_decode_file(bmp_path, &dec) == FC_OK, "bmp decode_file");
    CHECK(images_equal(img, dec), "bmp file roundtrip exact");
    fc_image_destroy(dec);

    CHECK(remove(ppm_path) == 0, "ppm file removed");
    CHECK(remove(bmp_path) == 0, "bmp file removed");
    fc_image_destroy(img);

    /* Missing file -> NOT_FOUND (or at least an error). */
    dec = NULL;
    CHECK(fc_ppm_decode_file("/tmp/fc_test_codec_missing.ppm", &dec) == FC_ERR_NOT_FOUND,
          "ppm missing file NOT_FOUND");
    CHECK(fc_bmp_decode_file("/tmp/fc_test_codec_missing.bmp", &dec) == FC_ERR_NOT_FOUND,
          "bmp missing file NOT_FOUND");
}

/* Wave-8 security regressions: #11 PPM prealloc, #16 BMP/PPM encoder
 * data_size validation. Peak deltas prove the binary case no longer
 * allocates the claimed image before rejecting a short raster. */
static void test_security_regressions(void)
{
    fc_mem_stats_t before;
    fc_mem_stats_t after;
    size_t peak_delta = 0;
    fc_image_t *img = NULL;
    fc_status_t st;

    /* (1) Binary claim at the max allowed pixel count (8192x8192 passes
     * dimension limits; 16384x16384 would already fail them) with a
     * 10-byte raster: TRUNCATED with a small allocation peak. The old
     * code allocated ~192 MiB before this check. */
    {
        static const char hdr[] = "P6\n8192 8192\n255\n";
        uint8_t tiny[sizeof(hdr) - 1u + 10u];
        memcpy(tiny, hdr, sizeof(hdr) - 1u);
        memset(tiny + sizeof(hdr) - 1u, 1, 10u);
        fc_mem_reset_stats();
        memset(&before, 0, sizeof(before));
        fc_mem_get_stats(&before);
        img = NULL;
        st = fc_ppm_decode(tiny, sizeof(tiny), &img);
        memset(&after, 0, sizeof(after));
        fc_mem_get_stats(&after);
        peak_delta = (after.peak_live_bytes > before.live_bytes)
                         ? after.peak_live_bytes - before.live_bytes
                         : 0u;
        printf("ppm huge-claim peak delta: %zu bytes\n", peak_delta);
        CHECK(st == FC_ERR_TRUNCATED, "ppm huge claim tiny raster TRUNCATED (#11)");
        CHECK(img == NULL, "ppm huge claim leaves NULL out");
        CHECK(peak_delta < 1024u * 1024u, "ppm huge claim peak < 1MiB, no prealloc (#11)");
    }

    /* (4) ASCII huge dims with a tiny raster: rejected before allocating
     * the claimed image (lower-bound sample check). */
    {
        static const char p3tiny[] = "P3\n8192 8192\n255\n0 0 0\n";
        fc_mem_reset_stats();
        memset(&before, 0, sizeof(before));
        fc_mem_get_stats(&before);
        img = NULL;
        st = fc_ppm_decode((const uint8_t *)p3tiny, sizeof(p3tiny) - 1u, &img);
        memset(&after, 0, sizeof(after));
        fc_mem_get_stats(&after);
        peak_delta = (after.peak_live_bytes > before.live_bytes)
                         ? after.peak_live_bytes - before.live_bytes
                         : 0u;
        printf("ppm ascii huge-claim peak delta: %zu bytes\n", peak_delta);
        CHECK(st == FC_ERR_TRUNCATED || st == FC_ERR_INVALID_FORMAT,
              "ppm ascii huge dims tiny raster rejected (#11)");
        CHECK(img == NULL, "ppm ascii huge claim leaves NULL out");
        CHECK(peak_delta < 1024u * 1024u, "ppm ascii huge claim peak < 1MiB (#11)");
    }

    /* (2) BMP encode with a hand-built short data_size: INVALID_ARG, no
     * partial output, no crash. BGR24 is the encoder target, so this also
     * covers the no-conversion row-read path. */
    {
        CHECK(fc_image_create(4u, 4u, FC_PIXFMT_BGR24, &img) == FC_OK, "bmp short create");
        if (img != NULL) {
            size_t saved = img->data_size;
            fc_buffer_t buf;
            fc_buffer_init(&buf);
            img->data_size = 8u;
            CHECK(fc_bmp_encode(img, &buf) == FC_ERR_INVALID_ARG,
                  "bmp short data_size INVALID_ARG (#16)");
            CHECK(buf.len == 0u, "bmp short data_size no partial output");
            img->data_size = saved;
            fc_buffer_free(&buf);
            fc_image_destroy(img);
            img = NULL;
        }
    }

    /* (3) PPM encode with a hand-built short data_size: INVALID_ARG, no
     * partial output (rejected before the header is appended). */
    {
        CHECK(fc_image_create(4u, 4u, FC_PIXFMT_RGB24, &img) == FC_OK, "ppm short create");
        if (img != NULL) {
            size_t saved = img->data_size;
            fc_buffer_t buf;
            fc_buffer_init(&buf);
            img->data_size = 8u;
            CHECK(fc_ppm_encode(img, &buf) == FC_ERR_INVALID_ARG,
                  "ppm short data_size INVALID_ARG (#16)");
            CHECK(buf.len == 0u, "ppm short data_size no partial output");
            img->data_size = saved;
            fc_buffer_free(&buf);
            fc_image_destroy(img);
            img = NULL;
        }
    }
}

int main(void)
{
    fc_mem_stats_t baseline;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    test_ppm_binary_roundtrip();
    test_ppm_ascii_and_gray();
    test_ppm_scaling_comments_rejects();
    test_bmp_roundtrip_24();
    test_bmp_roundtrip_32();
    test_bmp_rejects();
    test_bmp_palette_and_topdown();
    test_file_roundtrips();
    test_security_regressions();

    fc_mem_stats_t after;
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    if (g_failures == 0) {
        printf("PASS (%d checks)\n", g_checks);
        return 0;
    }
    printf("FAIL (%d of %d checks failed)\n", g_failures, g_checks);
    return 1;
}
