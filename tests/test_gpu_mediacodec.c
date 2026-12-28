#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/gpu/fc_accel_internal.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

/*
 * Linux stub contract for fc_gpu_mediacodec_decode_frame. This test
 * runs on the host build, where the entry point is the stub compiled
 * without __ANDROID__: NULL out/data -> FC_ERR_INVALID_ARG with *out
 * set NULL when supplied, and every other well-formed call ->
 * FC_ERR_UNSUPPORTED with *out NULL. The Android branch (MediaCodec
 * H.264/HEVC decode, optional AImage output, VUI colour selection)
 * cannot run here; it is covered by the forced-__ANDROID__ syntax
 * compile and the /tmp harness described in docs/GPU_MEDIACODEC.md.
 */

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

/* Short Annex B shaped samples. Only their shape matters to the stub,
   which accepts nothing; the byte content is never parsed here. */
static const uint8_t kAnnexBH264[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00,
                                      0x0a, 0xac, 0xb8, 0x41, 0xb6, 0x02,
                                      0x20, 0x00, 0x00, 0x01, 0x68, 0xee,
                                      0x09, 0x2c, 0x8b, 0x00, 0x00, 0x01,
                                      0x65, 0x88};
static const uint8_t kAnnexBHevc[] = {0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c,
                                      0x01, 0xff, 0xff, 0x01, 0x60, 0x00,
                                      0x00, 0x03, 0x00, 0x90, 0x00, 0x00,
                                      0x00, 0x01, 0x42, 0x01, 0x01, 0x01,
                                      0x60, 0x00, 0x00, 0x03, 0x00, 0x90,
                                      0x00, 0x00, 0x03, 0x00, 0x00, 0x03,
                                      0x00, 0x1e, 0xa0, 0x14, 0x20, 0x79,
                                      0x65, 0x95, 0x9a, 0x49, 0x32, 0xbc,
                                      0x05, 0xa0, 0x20, 0x00, 0x00, 0x03,
                                      0x00, 0x20, 0x00, 0x00, 0x03, 0x03,
                                      0x21, 0x00, 0x00, 0x00, 0x01, 0x44,
                                      0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40};
static const uint8_t kGarbage[] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab,
                                   0xcd, 0xef, 0x10, 0x32, 0x54, 0x76};

static fc_image_t *sentinel(void)
{
    return (fc_image_t *)(uintptr_t)1;
}

int main(void)
{
    fc_image_t *img;
    fc_status_t st;
    fc_mem_stats_t before;
    fc_mem_stats_t after;
    size_t iter;

    /* Argument validation on the stub. */
    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(NULL, 0u, NULL, 0u, &img);
    check(st == FC_ERR_INVALID_ARG, "NULL data -> FC_ERR_INVALID_ARG");
    check(img == NULL, "NULL data leaves *out NULL");

    st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, sizeof(kAnnexBH264), NULL, 0u, NULL);
    check(st == FC_ERR_INVALID_ARG, "NULL out -> FC_ERR_INVALID_ARG");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, 0u, NULL, 0u, &img);
    check(st == FC_ERR_INVALID_ARG, "zero length -> FC_ERR_INVALID_ARG (stub)");
    check(img == NULL, "zero length leaves *out NULL");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, sizeof(kAnnexBH264), NULL, 3u, &img);
    check(st == FC_ERR_INVALID_ARG, "cp_len>0 with NULL codec_private -> INVALID_ARG (stub)");
    check(img == NULL, "bad codec_private leaves *out NULL");

    /* Everything else is unsupported on this host, whatever the shape. */
    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
    check(st == FC_ERR_UNSUPPORTED, "garbage -> FC_ERR_UNSUPPORTED");
    check(img == NULL, "garbage leaves *out NULL");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, sizeof(kAnnexBH264), NULL, 0u, &img);
    check(st == FC_ERR_UNSUPPORTED, "h264 annexb sample -> FC_ERR_UNSUPPORTED (stub)");
    check(img == NULL, "h264 annexb leaves *out NULL");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBHevc, sizeof(kAnnexBHevc), NULL, 0u, &img);
    check(st == FC_ERR_UNSUPPORTED, "hevc annexb sample -> FC_ERR_UNSUPPORTED (stub)");
    check(img == NULL, "hevc annexb leaves *out NULL");

    /* Wave 9 append: the output-format tier picks, EOS placement,
       and the AImageReader surface path are all Android-branch only.
       The stub contract they sit behind is unchanged, so the same
       sample and codec_private shapes still return UNSUPPORTED here
       and argument validation still comes first. */
    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kGarbage, sizeof(kGarbage), kAnnexBH264,
                                        sizeof(kAnnexBH264), &img);
    check(st == FC_ERR_UNSUPPORTED, "garbage with codec_private -> FC_ERR_UNSUPPORTED (stub)");
    check(img == NULL, "garbage with codec_private leaves *out NULL");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, 1u, kAnnexBH264,
                                        sizeof(kAnnexBH264), &img);
    check(st == FC_ERR_UNSUPPORTED, "one byte sample with codec_private -> FC_ERR_UNSUPPORTED (stub)");
    check(img == NULL, "one byte sample leaves *out NULL");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, 0u, kAnnexBH264,
                                        sizeof(kAnnexBH264), &img);
    check(st == FC_ERR_INVALID_ARG, "zero length with codec_private -> FC_ERR_INVALID_ARG (stub)");
    check(img == NULL, "zero length with codec_private leaves *out NULL");

    img = sentinel();
    st = fc_gpu_mediacodec_decode_frame(kAnnexBHevc, sizeof(kAnnexBHevc),
                                        kAnnexBH264, sizeof(kAnnexBH264), &img);
    check(st == FC_ERR_UNSUPPORTED, "hevc sample with codec_private -> FC_ERR_UNSUPPORTED (stub)");
    check(img == NULL, "hevc sample with codec_private leaves *out NULL");

    /* Leak baseline: repeated stub calls allocate nothing tracked.
       Warm up once so one-time lazy state settles. */
    img = sentinel();
    (void)fc_gpu_mediacodec_decode_frame(kAnnexBH264, sizeof(kAnnexBH264), NULL, 0u, &img);
    if (img != NULL && img != sentinel()) {
        fc_image_destroy(img);
    }
    memset(&before, 0, sizeof(before));
    fc_mem_get_stats(&before);
    for (iter = 0u; iter < 8u; iter++) {
        img = sentinel();
        st = fc_gpu_mediacodec_decode_frame(kAnnexBH264, sizeof(kAnnexBH264), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat h264 unsupported/null");
        img = sentinel();
        st = fc_gpu_mediacodec_decode_frame(kAnnexBHevc, sizeof(kAnnexBHevc), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat hevc unsupported/null");
        img = sentinel();
        st = fc_gpu_mediacodec_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat garbage unsupported/null");
    }
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    check(after.live_allocations == before.live_allocations,
          "live allocations unchanged after repeated calls");
    check(after.live_bytes == before.live_bytes, "live bytes unchanged after repeated calls");

    if (failures == 0) {
        printf("PASS test_gpu_mediacodec\n");
        return 0;
    }
    printf("FAIL test_gpu_mediacodec: %d checks failed\n", failures);
    return 1;
}
