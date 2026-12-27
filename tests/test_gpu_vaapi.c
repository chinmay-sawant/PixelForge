#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../src/gpu/fc_accel_internal.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_device.h"
#include "framecore/fc_image.h"

/*
 * Probe-level VA-API decode tests. This backend never returns an
 * image yet (see the STOP note in src/gpu/fc_vaapi.c), so every
 * well-formed call must end at FC_ERR_UNSUPPORTED with *out == NULL,
 * on every host: with no /dev/dri render node it stops at the device
 * gate, and even on a host that has one it stops after
 * vaCreateConfig/vaCreateContext success. Argument validation must
 * match fc_h264_decode_frame (NULL data/out -> FC_ERR_INVALID_ARG).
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

/* Annex B sample: start code + SPS + start code + a stub IDR slice
   header byte. Only the SPS is parsed by the probe path. */
static const uint8_t kAnnexB[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xdc, 0x20, 0xdb,
                                  0x01, 0x10, 0x00, 0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00,
                                  0xa0, 0xf1, 0x22, 0x78, 0x00, 0x00, 0x00, 0x01, 0x65, 0x88};

/* avcC record wrapping the same SPS: version 1, profile 0x42,
   compat 0xc0, level 0x0a, length-size byte 0xff, numSPS 0xe1,
   uint16 BE SPS length (22), SPS NAL bytes. */
static const uint8_t kAvcc[] = {
    0x01, 0x42, 0xc0, 0x0a, 0xff, 0xe1, 0x00, 0x16, 0x67, 0x42, 0xc0, 0x0a, 0xdc, 0x20, 0xdb,
    0x01, 0x10, 0x00, 0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0xa0, 0xf1, 0x22, 0x78,
};

/* Length-prefixed (AVCC) sample bytes; the content is never decoded
   by the probe path, the avcC above supplies the SPS. */
static const uint8_t kAvccSample[] = {0x00, 0x00, 0x00, 0x02, 0x65, 0x88};

static const uint8_t kGarbage[] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0x10, 0x32};

/* Annex B start code + SPS header byte only: parsing must fail
   cleanly (unsupported), not crash or over-read. */
static const uint8_t kTruncatedSps[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42};

static fc_image_t *sentinel(void)
{
    return (fc_image_t *)(uintptr_t)1;
}

int main(void)
{
    fc_image_t *img;
    fc_status_t st;
    const int has_render_node = access("/dev/dri/renderD128", R_OK) == 0;
    fc_mem_stats_t before;
    fc_mem_stats_t after;
    size_t iter;

    printf("info: /dev/dri/renderD128 %s\n",
           has_render_node ? "present" : "absent (device gate expected)");

    /* Argument validation, mirroring fc_h264_decode_frame. */
    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(NULL, 0u, NULL, 0u, &img);
    check(st == FC_ERR_INVALID_ARG, "NULL data -> FC_ERR_INVALID_ARG");
    check(img == NULL, "NULL data leaves *out NULL");

    st = fc_gpu_vaapi_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 0u, NULL);
    check(st == FC_ERR_INVALID_ARG, "NULL out -> FC_ERR_INVALID_ARG");

    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(kAnnexB, 0u, NULL, 0u, &img);
    check(st == FC_ERR_INVALID_ARG, "zero length -> FC_ERR_INVALID_ARG");
    check(img == NULL, "zero length leaves *out NULL");

    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 3u, &img);
    check(st == FC_ERR_INVALID_ARG, "cp_len>0 with NULL codec_private -> INVALID_ARG");
    check(img == NULL, "bad codec_private leaves *out NULL");

    /* Garbage: not an H.264 candidate (no avcC, no SPS NAL). */
    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
    printf("info: garbage status %d\n", (int)st);
    check(st == FC_ERR_UNSUPPORTED, "garbage -> FC_ERR_UNSUPPORTED");
    check(img == NULL, "garbage leaves *out NULL");

    /* Annex B with a real SPS: on this host the device gate stops
       the call; on a host with a render node the probe stops after
       config/context creation. Either way: unsupported, no image. */
    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 0u, &img);
    printf("info: annexB status %d (render node %s)\n", (int)st,
           has_render_node ? "present" : "absent");
    check(st == FC_ERR_UNSUPPORTED, "annexB SPS sample -> FC_ERR_UNSUPPORTED (probe scope)");
    check(img == NULL, "annexB leaves *out NULL");

    /* Same SPS via avcC codec_private + AVCC sample shape. */
    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(kAvccSample, sizeof(kAvccSample), kAvcc, sizeof(kAvcc), &img);
    printf("info: avcc status %d\n", (int)st);
    check(st == FC_ERR_UNSUPPORTED, "avcc sample -> FC_ERR_UNSUPPORTED (probe scope)");
    check(img == NULL, "avcc leaves *out NULL");

    /* Malformed avcC (SPS length claims more than cp_len). */
    {
        static const uint8_t bad_avcc[] = {0x01, 0x42, 0xc0, 0x0a, 0xff,
                                           0xe1, 0x00, 0x7f, 0x67, 0x42};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kAvccSample, sizeof(kAvccSample), bad_avcc, sizeof(bad_avcc),
                                       &img);
        check(st == FC_ERR_UNSUPPORTED, "truncated avcC -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "truncated avcC leaves *out NULL");
    }

    /* Truncated SPS in Annex B. */
    img = sentinel();
    st = fc_gpu_vaapi_decode_frame(kTruncatedSps, sizeof(kTruncatedSps), NULL, 0u, &img);
    check(st == FC_ERR_UNSUPPORTED, "truncated SPS -> FC_ERR_UNSUPPORTED");
    check(img == NULL, "truncated SPS leaves *out NULL");

    /* Enumeration: the VAAPI entry must be absent when there is no
       render node. When a render node exists, availability depends
       on the build (FC_GPU_ENABLED) and on libva presence, so only
       the honesty invariant is asserted: supports_video_decode
       stays 0 until a real decode path lands. */
    {
        fc_device_info_t devices[8];
        size_t count = 0u;
        size_t i;
        int found_vaapi = 0;

        st = fc_device_enumerate(devices, 8, &count);
        check(st == FC_OK, "enumerate returns FC_OK");
        check(count == 8u, "enumerate reports 8 backends");
        for (i = 0u; i < count && i < 8u; i++) {
            if (devices[i].backend == FC_DEVICE_VAAPI) {
                found_vaapi = 1;
                printf("info: vaapi available=%d name=\"%s\" supports_decode=%d\n",
                       devices[i].available, devices[i].name, devices[i].supports_video_decode);
                check(devices[i].supports_video_decode == 0,
                      "vaapi does not claim video decode support yet");
                check(devices[i].name[0] != '\0', "vaapi entry name non-empty");
                if (!has_render_node) {
                    check(devices[i].available == 0,
                          "vaapi unavailable without /dev/dri/renderD128");
                }
            }
        }
        check(found_vaapi, "enumerate includes a VAAPI entry");
    }

    /* Leak baseline: repeated probe calls must not grow the tracked
       allocator's live counters (the SPS RBSP copy is freed on every
       path; dlopen/dlclose cleanup is covered by the ASan/LSan
       harness build). Warm up once so one-time lazy state settles. */
    img = sentinel();
    (void)fc_gpu_vaapi_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 0u, &img);
    if (img != NULL && img != sentinel()) {
        fc_image_destroy(img);
    }
    memset(&before, 0, sizeof(before));
    fc_mem_get_stats(&before);
    for (iter = 0u; iter < 8u; iter++) {
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kAnnexB, sizeof(kAnnexB), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat annexB unsupported/null");
        img = sentinel();
        st =
            fc_gpu_vaapi_decode_frame(kAvccSample, sizeof(kAvccSample), kAvcc, sizeof(kAvcc), &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat avcc unsupported/null");
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kGarbage, sizeof(kGarbage), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED && img == NULL, "repeat garbage unsupported/null");
    }
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    check(after.live_allocations == before.live_allocations,
          "live allocations unchanged after repeated calls");
    check(after.live_bytes == before.live_bytes, "live bytes unchanged after repeated calls");

    if (failures == 0) {
        printf("PASS test_gpu_vaapi\n");
        return 0;
    }
    printf("FAIL test_gpu_vaapi: %d checks failed\n", failures);
    return 1;
}
