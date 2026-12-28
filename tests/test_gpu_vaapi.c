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
 * VA-API decode tests. The stub samples below are not complete IDR
 * pictures, so they must end at FC_ERR_UNSUPPORTED with *out == NULL
 * on every host. The real x264 fixture checks the no-/dev/dri gate
 * on hosts without a render node and the full decode + RGB24 export
 * on hosts that have one (that branch cannot run on the development
 * host, which has no /dev/dri node at all). Argument validation must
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

/* Real x264 baseline IDR picture, 128x96 solid red, Annex B
   (SPS+PPS+SEI+IDR slice), generated with:
   ffmpeg -f lavfi -i color=c=red:s=128x96:d=1:r=1 -c:v libx264
     -profile:v baseline -pix_fmt yuv420p -frames:v 1 -f h264
   Reference decode (ffmpeg software) is ~ (253, 0, 0) everywhere. */
static const uint8_t kX264Fixture[] = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00, 0x00, 0x03,
    0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00, 0x00, 0x00, 0x01, 0x68,
    0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x01, 0x06, 0x05, 0xff, 0xff, 0x6c, 0xdc, 0x45, 0xe9, 0xbd,
    0xe6, 0xd9, 0x48, 0xb7, 0x96, 0x2c, 0xd8, 0x20, 0xd9, 0x23, 0xee, 0xef, 0x78, 0x32, 0x36, 0x34,
    0x20, 0x2d, 0x20, 0x63, 0x6f, 0x72, 0x65, 0x20, 0x31, 0x36, 0x34, 0x20, 0x72, 0x33, 0x31, 0x39,
    0x31, 0x20, 0x34, 0x36, 0x31, 0x33, 0x61, 0x63, 0x33, 0x20, 0x2d, 0x20, 0x48, 0x2e, 0x32, 0x36,
    0x34, 0x2f, 0x4d, 0x50, 0x45, 0x47, 0x2d, 0x34, 0x20, 0x41, 0x56, 0x43, 0x20, 0x63, 0x6f, 0x64,
    0x65, 0x63, 0x20, 0x2d, 0x20, 0x43, 0x6f, 0x70, 0x79, 0x6c, 0x65, 0x66, 0x74, 0x20, 0x32, 0x30,
    0x30, 0x33, 0x2d, 0x32, 0x30, 0x32, 0x34, 0x20, 0x2d, 0x20, 0x68, 0x74, 0x74, 0x70, 0x3a, 0x2f,
    0x2f, 0x77, 0x77, 0x77, 0x2e, 0x76, 0x69, 0x64, 0x65, 0x6f, 0x6c, 0x61, 0x6e, 0x2e, 0x6f, 0x72,
    0x67, 0x2f, 0x78, 0x32, 0x36, 0x34, 0x2e, 0x68, 0x74, 0x6d, 0x6c, 0x20, 0x2d, 0x20, 0x6f, 0x70,
    0x74, 0x69, 0x6f, 0x6e, 0x73, 0x3a, 0x20, 0x63, 0x61, 0x62, 0x61, 0x63, 0x3d, 0x30, 0x20, 0x72,
    0x65, 0x66, 0x3d, 0x33, 0x20, 0x64, 0x65, 0x62, 0x6c, 0x6f, 0x63, 0x6b, 0x3d, 0x31, 0x3a, 0x30,
    0x3a, 0x30, 0x20, 0x61, 0x6e, 0x61, 0x6c, 0x79, 0x73, 0x65, 0x3d, 0x30, 0x78, 0x31, 0x3a, 0x30,
    0x78, 0x31, 0x31, 0x31, 0x20, 0x6d, 0x65, 0x3d, 0x68, 0x65, 0x78, 0x20, 0x73, 0x75, 0x62, 0x6d,
    0x65, 0x3d, 0x37, 0x20, 0x70, 0x73, 0x79, 0x3d, 0x31, 0x20, 0x70, 0x73, 0x79, 0x5f, 0x72, 0x64,
    0x3d, 0x31, 0x2e, 0x30, 0x30, 0x3a, 0x30, 0x2e, 0x30, 0x30, 0x20, 0x6d, 0x69, 0x78, 0x65, 0x64,
    0x5f, 0x72, 0x65, 0x66, 0x3d, 0x31, 0x20, 0x6d, 0x65, 0x5f, 0x72, 0x61, 0x6e, 0x67, 0x65, 0x3d,
    0x31, 0x36, 0x20, 0x63, 0x68, 0x72, 0x6f, 0x6d, 0x61, 0x5f, 0x6d, 0x65, 0x3d, 0x31, 0x20, 0x74,
    0x72, 0x65, 0x6c, 0x6c, 0x69, 0x73, 0x3d, 0x31, 0x20, 0x38, 0x78, 0x38, 0x64, 0x63, 0x74, 0x3d,
    0x30, 0x20, 0x63, 0x71, 0x6d, 0x3d, 0x30, 0x20, 0x64, 0x65, 0x61, 0x64, 0x7a, 0x6f, 0x6e, 0x65,
    0x3d, 0x32, 0x31, 0x2c, 0x31, 0x31, 0x20, 0x66, 0x61, 0x73, 0x74, 0x5f, 0x70, 0x73, 0x6b, 0x69,
    0x70, 0x3d, 0x31, 0x20, 0x63, 0x68, 0x72, 0x6f, 0x6d, 0x61, 0x5f, 0x71, 0x70, 0x5f, 0x6f, 0x66,
    0x66, 0x73, 0x65, 0x74, 0x3d, 0x2d, 0x32, 0x20, 0x74, 0x68, 0x72, 0x65, 0x61, 0x64, 0x73, 0x3d,
    0x33, 0x20, 0x6c, 0x6f, 0x6f, 0x6b, 0x61, 0x68, 0x65, 0x61, 0x64, 0x5f, 0x74, 0x68, 0x72, 0x65,
    0x61, 0x64, 0x73, 0x3d, 0x31, 0x20, 0x73, 0x6c, 0x69, 0x63, 0x65, 0x64, 0x5f, 0x74, 0x68, 0x72,
    0x65, 0x61, 0x64, 0x73, 0x3d, 0x30, 0x20, 0x6e, 0x72, 0x3d, 0x30, 0x20, 0x64, 0x65, 0x63, 0x69,
    0x6d, 0x61, 0x74, 0x65, 0x3d, 0x31, 0x20, 0x69, 0x6e, 0x74, 0x65, 0x72, 0x6c, 0x61, 0x63, 0x65,
    0x64, 0x3d, 0x30, 0x20, 0x62, 0x6c, 0x75, 0x72, 0x61, 0x79, 0x5f, 0x63, 0x6f, 0x6d, 0x70, 0x61,
    0x74, 0x3d, 0x30, 0x20, 0x63, 0x6f, 0x6e, 0x73, 0x74, 0x72, 0x61, 0x69, 0x6e, 0x65, 0x64, 0x5f,
    0x69, 0x6e, 0x74, 0x72, 0x61, 0x3d, 0x30, 0x20, 0x62, 0x66, 0x72, 0x61, 0x6d, 0x65, 0x73, 0x3d,
    0x30, 0x20, 0x77, 0x65, 0x69, 0x67, 0x68, 0x74, 0x70, 0x3d, 0x30, 0x20, 0x6b, 0x65, 0x79, 0x69,
    0x6e, 0x74, 0x3d, 0x32, 0x35, 0x30, 0x20, 0x6b, 0x65, 0x79, 0x69, 0x6e, 0x74, 0x5f, 0x6d, 0x69,
    0x6e, 0x3d, 0x31, 0x20, 0x73, 0x63, 0x65, 0x6e, 0x65, 0x63, 0x75, 0x74, 0x3d, 0x34, 0x30, 0x20,
    0x69, 0x6e, 0x74, 0x72, 0x61, 0x5f, 0x72, 0x65, 0x66, 0x72, 0x65, 0x73, 0x68, 0x3d, 0x30, 0x20,
    0x72, 0x63, 0x5f, 0x6c, 0x6f, 0x6f, 0x6b, 0x61, 0x68, 0x65, 0x61, 0x64, 0x3d, 0x34, 0x30, 0x20,
    0x72, 0x63, 0x3d, 0x63, 0x72, 0x66, 0x20, 0x6d, 0x62, 0x74, 0x72, 0x65, 0x65, 0x3d, 0x31, 0x20,
    0x63, 0x72, 0x66, 0x3d, 0x32, 0x33, 0x2e, 0x30, 0x20, 0x71, 0x63, 0x6f, 0x6d, 0x70, 0x3d, 0x30,
    0x2e, 0x36, 0x30, 0x20, 0x71, 0x70, 0x6d, 0x69, 0x6e, 0x3d, 0x30, 0x20, 0x71, 0x70, 0x6d, 0x61,
    0x78, 0x3d, 0x36, 0x39, 0x20, 0x71, 0x70, 0x73, 0x74, 0x65, 0x70, 0x3d, 0x34, 0x20, 0x69, 0x70,
    0x5f, 0x72, 0x61, 0x74, 0x69, 0x6f, 0x3d, 0x31, 0x2e, 0x34, 0x30, 0x20, 0x61, 0x71, 0x3d, 0x31,
    0x3a, 0x31, 0x2e, 0x30, 0x30, 0x00, 0x80, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x05, 0x7c, 0x46,
    0x28, 0x00, 0x0b, 0x8c, 0xc7, 0x00, 0x01, 0x3a, 0x18, 0xe0, 0x00, 0x36, 0x0d, 0x27, 0x27, 0x27,
    0x27, 0x27, 0x27, 0x27, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7,
    0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d, 0x75, 0xd7, 0x5d,
    0x75, 0xd7, 0x80,
};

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

    /* Real x264 IDR fixture: full SPS/PPS/slice parse path. On this
       host (no /dev/dri/renderD128) it must stop at the device gate
       with FC_ERR_UNSUPPORTED and no image, after allocating and
       freeing the NAL/slice work arrays. On a host WITH a render
       node the decode branch is exercised instead: expect FC_OK,
       128x96 RGB24, and red-dominant pixels (the untested-here
       branch; tolerance is wide because driver YUV->surface and
       this file's BT.601-limited conversion are both in play). */
    {
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kX264Fixture, sizeof(kX264Fixture), NULL, 0u, &img);
        printf("info: x264 fixture status %d (render node %s)\n", (int)st,
               has_render_node ? "present" : "absent");
        if (!has_render_node) {
            check(st == FC_ERR_UNSUPPORTED, "x264 IDR fixture -> FC_ERR_UNSUPPORTED (no /dev/dri)");
            check(img == NULL, "x264 fixture leaves *out NULL without /dev/dri");
        } else {
            check(st == FC_OK, "x264 IDR fixture -> FC_OK with render node (untested on dev host)");
            check(img != NULL && img != sentinel(), "x264 fixture produced an image");
            if (img != NULL && img != sentinel()) {
                fc_image_info_t info;
                int pixel_ok = 0;
                memset(&info, 0, sizeof(info));
                check(fc_image_get_info(img, &info) == FC_OK, "x264 fixture image info");
                check(info.width == 128u && info.height == 96u, "x264 fixture dims 128x96");
                check(info.format == FC_PIXFMT_RGB24, "x264 fixture format RGB24");
                {
                    uint32_t px;
                    uint32_t py;
                    uint64_t sum_r = 0u;
                    uint64_t sum_g = 0u;
                    uint64_t sum_b = 0u;
                    uint64_t n = 0u;
                    for (py = 0u; py < info.height; py++) {
                        for (px = 0u; px < info.width; px++) {
                            fc_pixel_t pix;
                            if (fc_image_get_pixel(img, px, py, &pix) == FC_OK) {
                                sum_r += pix.r;
                                sum_g += pix.g;
                                sum_b += pix.b;
                                n++;
                            }
                        }
                    }
                    if (n > 0u) {
                        pixel_ok = (sum_r / n) > 200u && (sum_g / n) < 60u && (sum_b / n) < 60u;
                    }
                }
                check(pixel_ok, "x264 fixture mean pixel is red-dominant");
                fc_image_destroy(img);
            }
        }
        /* Prefix without any slice NAL: unsupported on every host. */
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kX264Fixture, 100u, NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "x264 fixture prefix (no slice) -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "x264 fixture prefix leaves *out NULL");
    }

    /* Wave-7 regression cases for the fc_vaapi.c cppcheck fixes. The
       streams reuse the x264 fixture's SPS/PPS (poc_type 2, deblocking
       control present, entropy_coding_mode 0); the slice headers were
       hand-built bit by bit to reach the merged P/B/SP block (override
       followed by ref_pic_list_modification) and the deblocking
       alpha/beta div2 fields. */
    {
        /* P slice: num_ref_idx override l0=1, then
           ref_pic_list_modification_flag_l0 = 1: parse must reject. */
        static const uint8_t kModFlagSlice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x41, 0xe1,
            0x58};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kModFlagSlice, sizeof(kModFlagSlice), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "P slice ref-list modification flag -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "P slice ref-list modification leaves *out NULL");

        /* B slice: override flag set, l0=0, l1=32 (> 31): parse must
           reject on the B-only l1 read inside the merged block. */
        static const uint8_t kBOverrideSlice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x41, 0xa8,
            0x30, 0x43};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kBOverrideSlice, sizeof(kBOverrideSlice), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "B slice l1 override 32 -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "B slice l1 override leaves *out NULL");

        /* P slice: override l0=2, modification flags 0: the header
           parses, then the I-slice gate rejects the P slice. */
        static const uint8_t kPOverrideSlice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x41, 0xe1,
            0x65, 0x40};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kPOverrideSlice, sizeof(kPOverrideSlice), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "valid P slice -> FC_ERR_UNSUPPORTED (I-slice gate)");
        check(img == NULL, "valid P slice leaves *out NULL");

        /* IDR slice with deblocking alpha_div2=3, beta_div2=-5: header
           parses (values land in the slice params verbatim; verified
           against the VA buffers in the /tmp parser harness, since no
           render node is available here). Without a render node the
           device gate must stop it; with one, only crash-freedom and
           cleanup are asserted (header-only slice data). */
        static const uint8_t kAlphaBetaSlice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x65, 0xb8,
            0x4c, 0xc2, 0xe0};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kAlphaBetaSlice, sizeof(kAlphaBetaSlice), NULL, 0u, &img);
        if (!has_render_node) {
            check(st == FC_ERR_UNSUPPORTED,
                  "alpha/beta IDR slice -> FC_ERR_UNSUPPORTED (no /dev/dri)");
            check(img == NULL, "alpha/beta IDR slice leaves *out NULL without /dev/dri");
        } else if (img != NULL && img != sentinel()) {
            fc_image_destroy(img);
        }
    }

    /* Wave-9 cases. The VA mirror structs in fc_vaapi.c are pinned
       to the libva 2.14 ABI by _Static_assert (sizes 672/3128/240/
       120/48 and per-field offsets, cross-checked against the real
       va.h in /tmp for wave 9 with zero mismatches); a broken assert
       fails this build, so reaching runtime is that check's evidence. */
    check(1, "vaapi mirrored VA struct _Static_asserts held at build time");

    /* Hand-built IDR slice headers (same SPS/PPS as wave 7; CAVLC,
       poc_type 2). Each vector was verified against the parser in a
       /tmp harness: the deblocking/qp/truncated headers fail parsing,
       the frame_num/first_mb headers parse and fail the main-loop
       gates, so all five are FC_ERR_UNSUPPORTED on every host. */
    {
        /* disable_deblocking_filter_idc = 3 (> 2): parse reject. */
        static const uint8_t kDeblock3Slice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x65, 0xb8,
            0x49, 0x30};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kDeblock3Slice, sizeof(kDeblock3Slice), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "deblocking idc 3 -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "deblocking idc 3 leaves *out NULL");

        /* slice_qp_delta = +26 (outside -26..25): parse reject. */
        static const uint8_t kQp26Slice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x65, 0xb8,
            0x40, 0x69, 0xc0};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kQp26Slice, sizeof(kQp26Slice), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "slice_qp_delta 26 -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "slice_qp_delta 26 leaves *out NULL");

        /* Two IDR slices whose frame_num differs: one picture per
           call, so the main-loop mismatch gate rejects the second. */
        static const uint8_t kFrameMismatch[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x65, 0xb8,
            0x4f, 0x00, 0x00, 0x00, 0x01, 0x65, 0xb8, 0xcf};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kFrameMismatch, sizeof(kFrameMismatch), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "frame_num mismatch slices -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "frame_num mismatch leaves *out NULL");

        /* first_mb_in_slice = 999 on a 128x96 (48 MB) picture: the
           main-loop range gate rejects it before any device work. */
        static const uint8_t kFirstMbBeyond[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x65, 0x00,
            0x7d, 0x0e, 0x13, 0xc0};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kFirstMbBeyond, sizeof(kFirstMbBeyond), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "first_mb beyond picture -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "first_mb beyond picture leaves *out NULL");

        /* IDR slice header truncated after its first RBSP byte. */
        static const uint8_t kTruncatedSlice[] = {
            0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xd9, 0x02, 0x0d, 0xb0, 0x11, 0x00,
            0x00, 0x03, 0x00, 0x10, 0x00, 0x00, 0x03, 0x00, 0x02, 0x0f, 0x12, 0x26, 0x48, 0x00,
            0x00, 0x00, 0x01, 0x68, 0xcb, 0x83, 0xcb, 0x20, 0x00, 0x00, 0x00, 0x01, 0x65, 0xb8};
        img = sentinel();
        st = fc_gpu_vaapi_decode_frame(kTruncatedSlice, sizeof(kTruncatedSlice), NULL, 0u, &img);
        check(st == FC_ERR_UNSUPPORTED, "truncated slice header -> FC_ERR_UNSUPPORTED");
        check(img == NULL, "truncated slice header leaves *out NULL");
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
