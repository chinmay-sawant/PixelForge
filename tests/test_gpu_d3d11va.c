#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/gpu/fc_accel_internal.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_image.h"

/*
 * D3D11VA decode tests.
 *
 * Argument validation mirrors fc_h264_decode_frame / the VA-API
 * backend: NULL out/data, zero length, or cp_len>0 with a NULL
 * codec_private -> FC_ERR_INVALID_ARG with *out == NULL. Garbage and
 * truncated inputs -> FC_ERR_UNSUPPORTED with *out == NULL on every
 * platform (Linux stub returns UNSUPPORTED without parsing; the
 * Windows path maps every parse/HRESULT failure to UNSUPPORTED).
 *
 * On Windows with FC_GPU_ENABLED the tiny baseline IDR sample below
 * must actually decode: FC_OK, 64x64 RGB24, centre pixel close to
 * the encoded solid red. That branch is preprocessor-guarded so the
 * Linux stub build only checks the stub contract; it requires a
 * D3D11VA-capable GPU at runtime (compile-verified only in wave 6).
 */

#if defined(_WIN32) && defined(FC_GPU_ENABLED)
#define FC_D3D11VA_TEST_EXPECT_DECODE 1
#else
#define FC_D3D11VA_TEST_EXPECT_DECODE 0
#endif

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

/* Tiny baseline IDR access unit (69 bytes): Annex B with an SPS
 * (profile 66, level 30, 64x64), a PPS (CAVLC) and one IDR slice
 * encoding solid red. Generated during development with:
 *   ffmpeg -f lavfi -i color=c=red:s=64x64:r=1:d=1 -frames:v 1
 *          -c:v libx264 -profile:v baseline -level 3.0
 *          -pix_fmt yuv420p -g 1 -bf 0 -f h264 tiny.h264
 * and stripping the SEI NAL. Verified decodeable by ffmpeg (centre
 * pixel ~(253,0,0) in RGB24). */
static const uint8_t kTinyIdr[] = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x1e, 0xdc, 0x42, 0x6c, 0x04, 0x40, 0x00,
    0x00, 0x03, 0x00, 0x40, 0x00, 0x00, 0x03, 0x00, 0x83, 0xc5, 0x8b, 0xe0, 0x00, 0x00,
    0x01, 0x68, 0xce, 0x0f, 0x2c, 0x80, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x04, 0xbc,
    0x46, 0x28, 0x00, 0x0a, 0x8b, 0xc7, 0x00, 0x01, 0x28, 0xd8, 0xe0, 0x00, 0x2f, 0xad,
    0x27, 0x27, 0x27, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x80,
};

static const uint8_t kGarbage[] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x10, 0x32};

static const uint8_t kTruncatedSps[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42};

static fc_image_t *sentinel(void)
{
    return (fc_image_t *)(uintptr_t)1;
}

#if FC_D3D11VA_TEST_EXPECT_DECODE
static int pixel_close_to_red(const fc_image_t *image, uint32_t x, uint32_t y)
{
    fc_pixel_t px;

    if (image == NULL) {
        return 0;
    }
    if (fc_image_get_pixel(image, x, y, &px) != FC_OK) {
        return 0;
    }
    /* Loose tolerance: the video-processor YCbCr->RGB conversion
     * (matrix/range handling) is driver-defined and unverified for
     * this wave. Solid red must read as strongly red-dominant. */
    printf("info: pixel(%u,%u) = (%u,%u,%u,%u)\n", (unsigned)x, (unsigned)y, (unsigned)px.r,
           (unsigned)px.g, (unsigned)px.b, (unsigned)px.a);
    return (int)px.r >= 180 && (int)px.g <= 70 && (int)px.b <= 70;
}
#endif /* FC_D3D11VA_TEST_EXPECT_DECODE */

int main(void)
{
    fc_image_t *img;
    fc_status_t st;

    /* Argument validation. */
    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(NULL, 0u, NULL, 0u, &img);
    check(st == FC_ERR_INVALID_ARG, "NULL data -> FC_ERR_INVALID_ARG");
    check(img == NULL, "NULL data leaves *out NULL");

    st = fc_gpu_d3d11va_decode_frame(kTinyIdr, sizeof(kTinyIdr), NULL, 0u, NULL);
    check(st == FC_ERR_INVALID_ARG, "NULL out -> FC_ERR_INVALID_ARG");

    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(kTinyIdr, 0u, NULL, 0u, &img);
    check(st == FC_ERR_INVALID_ARG, "zero length -> FC_ERR_INVALID_ARG");
    check(img == NULL, "zero length leaves *out NULL");

    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(kTinyIdr, sizeof(kTinyIdr), NULL, 3u, &img);
    check(st == FC_ERR_INVALID_ARG, "cp_len>0 with NULL codec_private -> INVALID_ARG");
    check(img == NULL, "bad codec_private leaves *out NULL");

    /* Garbage: not an H.264 candidate on any platform. */
    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
    printf("info: garbage status %d\n", (int)st);
    check(st == FC_ERR_UNSUPPORTED, "garbage -> FC_ERR_UNSUPPORTED");
    check(img == NULL, "garbage leaves *out NULL");

    /* Truncated SPS NAL: clean unsupported, no crash/over-read. */
    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(kTruncatedSps, sizeof(kTruncatedSps), NULL, 0u, &img);
    printf("info: truncated SPS status %d\n", (int)st);
    check(st == FC_ERR_UNSUPPORTED, "truncated SPS -> FC_ERR_UNSUPPORTED");
    check(img == NULL, "truncated SPS leaves *out NULL");

#if FC_D3D11VA_TEST_EXPECT_DECODE
    /* Windows + FC_GPU_ENABLED: the tiny IDR sample must decode on a
     * D3D11VA-capable GPU (runtime unverified in wave 6). */
    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(kTinyIdr, sizeof(kTinyIdr), NULL, 0u, &img);
    printf("info: tiny IDR status %d\n", (int)st);
    check(st == FC_OK, "tiny IDR -> FC_OK (Windows decode path)");
    check(img != NULL && img != sentinel(), "tiny IDR produces an image");
    if (img != NULL && img != sentinel()) {
        check(img->width == 64u && img->height == 64u, "tiny IDR dims are 64x64");
        check(img->format == FC_PIXFMT_RGB24, "tiny IDR format is RGB24");
        check(pixel_close_to_red(img, 32u, 32u), "tiny IDR centre pixel is red-ish");
        fc_image_destroy(img);
    }
#else
    /* Linux stub (and Windows without FC_GPU_ENABLED): valid input
     * still ends at UNSUPPORTED with *out == NULL. */
    img = sentinel();
    st = fc_gpu_d3d11va_decode_frame(kTinyIdr, sizeof(kTinyIdr), NULL, 0u, &img);
    printf("info: tiny IDR status %d (stub build)\n", (int)st);
    check(st == FC_ERR_UNSUPPORTED, "tiny IDR -> FC_ERR_UNSUPPORTED (stub build)");
    check(img == NULL, "tiny IDR leaves *out NULL (stub build)");
#endif

    /* Leak baseline: repeated failing calls (and, where supported,
     * repeated decodes with the image destroyed) must not grow the
     * tracked allocator's live counters. */
    {
        fc_mem_stats_t before;
        fc_mem_stats_t after;
        size_t iter;

        img = sentinel();
        (void)fc_gpu_d3d11va_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
        if (img != NULL && img != sentinel()) {
            fc_image_destroy(img);
        }
        memset(&before, 0, sizeof(before));
        fc_mem_get_stats(&before);
        for (iter = 0u; iter < 8u; iter++) {
            img = sentinel();
            st = fc_gpu_d3d11va_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
#if FC_D3D11VA_TEST_EXPECT_DECODE
            if (st == FC_OK && img != NULL && img != sentinel()) {
                fc_image_destroy(img);
                img = sentinel();
            } else {
                check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat garbage unsupported/null");
            }
#else
            check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat garbage unsupported/null");
#endif
            img = sentinel();
            st = fc_gpu_d3d11va_decode_frame(kTruncatedSps, sizeof(kTruncatedSps), NULL, 0u, &img);
#if FC_D3D11VA_TEST_EXPECT_DECODE
            if (st == FC_OK && img != NULL && img != sentinel()) {
                fc_image_destroy(img);
            } else {
                check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat truncated unsupported/null");
            }
#else
            check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat truncated unsupported/null");
#endif
        }
        memset(&after, 0, sizeof(after));
        fc_mem_get_stats(&after);
        check(after.live_allocations == before.live_allocations,
              "live allocations unchanged after repeated calls");
        check(after.live_bytes == before.live_bytes, "live bytes unchanged after repeated calls");
    }

    /* Wave-7 appends: deterministic host-side rejections on every
     * build (Linux stub returns UNSUPPORTED without parsing; the
     * Windows path rejects each of these during parsing/validation,
     * before any GPU call, so the expectation holds with or without
     * a D3D11VA-capable GPU). */
    {
        /* Locate the Annex B start codes of kTinyIdr (the first NAL
         * uses a 4-byte prefix, so the 00 00 01 patterns sit at
         * offsets 1 (SPS), then the PPS and slice starts). Prefixes
         * ending at the PPS/slice starts give SPS-only and
         * SPS+PPS-with-no-slice inputs. */
        size_t starts[3];
        size_t n_starts = 0u;
        size_t pos;

        for (pos = 0u; pos + 2u < sizeof(kTinyIdr) && n_starts < 3u; pos++) {
            if (kTinyIdr[pos] == 0u && kTinyIdr[pos + 1u] == 0u && kTinyIdr[pos + 2u] == 1u) {
                starts[n_starts++] = pos;
            }
        }
        check(n_starts == 3u, "tiny IDR has SPS/PPS/slice start codes");
        if (n_starts == 3u) {
            img = sentinel();
            st = fc_gpu_d3d11va_decode_frame(kTinyIdr, starts[1], NULL, 0u, &img);
            check(st == FC_ERR_UNSUPPORTED && img == NULL, "SPS-only AU -> UNSUPPORTED/null");

            img = sentinel();
            st = fc_gpu_d3d11va_decode_frame(kTinyIdr, starts[2], NULL, 0u, &img);
            check(st == FC_ERR_UNSUPPORTED && img == NULL, "SPS+PPS, no slice -> UNSUPPORTED/null");
        }
    }
    {
        /* Two access units back to back: the second AU's slice
         * restarts at first_mb 0, breaking the single-AU strictly
         * increasing slice order this stateless entry point accepts. */
        uint8_t double_au[2 * sizeof(kTinyIdr)];

        memcpy(double_au, kTinyIdr, sizeof(kTinyIdr));
        memcpy(double_au + sizeof(kTinyIdr), kTinyIdr, sizeof(kTinyIdr));
        img = sentinel();
        st = fc_gpu_d3d11va_decode_frame(double_au, sizeof(double_au), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "two AUs back to back -> UNSUPPORTED/null");
    }
    {
        /* AUD-only AU plus a lone IDR header byte: no usable SPS,
         * PPS or slice header on any platform. */
        static const uint8_t kAudOnly[] = {0x00, 0x00, 0x01, 0x09, 0x10,
                                           0x00, 0x00, 0x01, 0x65, 0x88};

        img = sentinel();
        st = fc_gpu_d3d11va_decode_frame(kAudOnly, sizeof(kAudOnly), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL,
              "AUD + lone IDR header byte -> UNSUPPORTED/null");
    }
    {
        /* Truncated avcC codec_private (record claims one SPS but
         * carries no entry) with an otherwise valid AU. */
        static const uint8_t kTruncatedAvcc[] = {0x01, 0x42, 0x00, 0x1e, 0xff, 0xe1, 0x00};

        img = sentinel();
        st = fc_gpu_d3d11va_decode_frame(kTinyIdr, sizeof(kTinyIdr), kTruncatedAvcc,
                                         sizeof(kTruncatedAvcc), &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL,
              "truncated avcC codec_private -> UNSUPPORTED/null");
    }
    {
        /* Non-avcC, non-AnnexB codec_private junk with garbage data. */
        static const uint8_t kJunkCp[] = {0xde, 0xad, 0xbe, 0xef, 0x01, 0x02};

        img = sentinel();
        st =
            fc_gpu_d3d11va_decode_frame(kGarbage, sizeof(kGarbage), kJunkCp, sizeof(kJunkCp), &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL,
              "junk codec_private + garbage -> UNSUPPORTED/null");
    }

    /* Wave-9 appends: remaining entry-contract corners on every
     * build (the checks run before any platform code, so the
     * expectation is identical on the Linux stub and Windows). */
    {
        img = sentinel();
        st = fc_gpu_d3d11va_decode_frame(NULL, sizeof(kTinyIdr), NULL, 0u, &img);
        check(st == FC_ERR_INVALID_ARG, "NULL data with nonzero len -> FC_ERR_INVALID_ARG");
        check(img == NULL, "NULL data with nonzero len leaves *out NULL");
    }
    {
        static const uint8_t kCpOnly[] = {0x01, 0x02, 0x03, 0x04};

        img = sentinel();
        st = fc_gpu_d3d11va_decode_frame(kTinyIdr, 0u, kCpOnly, sizeof(kCpOnly), &img);
        check(st == FC_ERR_INVALID_ARG, "zero len with codec_private -> FC_ERR_INVALID_ARG");
        check(img == NULL, "zero len with codec_private leaves *out NULL");
    }

    if (failures == 0) {
        printf("PASS test_gpu_d3d11va\n");
        return 0;
    }
    printf("FAIL test_gpu_d3d11va: %d checks failed\n", failures);
    return 1;
}
