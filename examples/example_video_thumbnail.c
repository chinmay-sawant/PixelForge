/*
 * example_video_thumbnail: extract a frame from a video container as a
 * PNG thumbnail.
 *
 * Build (from the repo root, after building the library):
 *   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
 *   cmake --build build --parallel
 *   cc -O2 -Iinclude examples/example_video_thumbnail.c build/libframecore.a -lm -pthread -o /tmp/example_video_thumbnail
 * Run:
 *   /tmp/example_video_thumbnail <video-file> <out.png> [timestamp_us] [width] [height]
 * Defaults: timestamp_us=0, width=320, height=180. The first video
 * stream is used. Supported decoding depends on the container/codec
 * (see fc_container_extract_frame).
 */
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_png.h"
#include "framecore/fc_video.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static const char *codec_name(fc_video_codec_t codec)
{
    switch (codec) {
    case FC_VIDEO_CODEC_H264: return "h264";
    case FC_VIDEO_CODEC_H265: return "h265";
    case FC_VIDEO_CODEC_VP8: return "vp8";
    case FC_VIDEO_CODEC_VP9: return "vp9";
    case FC_VIDEO_CODEC_AV1: return "av1";
    case FC_VIDEO_CODEC_MJPEG: return "mjpeg";
    case FC_VIDEO_CODEC_MPEG4: return "mpeg4";
    case FC_VIDEO_CODEC_OTHER: return "other";
    default: return "unknown";
    }
}

static int parse_i64(const char *text, int64_t *out)
{
    char *end = NULL;
    errno = 0;
    long long v = strtoll(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return 0;
    }
    *out = (int64_t)v;
    return 1;
}

static int parse_u32(const char *text, uint32_t *out)
{
    int64_t v = 0;
    if (!parse_i64(text, &v) || v <= 0 || v > 16384) {
        return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 6) {
        fprintf(stderr,
                "usage: %s <video-file> <out.png> [timestamp_us] [width] [height]\n",
                argc > 0 ? argv[0] : "example_video_thumbnail");
        return 2;
    }
    const char *in_path = argv[1];
    const char *out_path = argv[2];
    int64_t timestamp_us = 0;
    uint32_t width = 320u;
    uint32_t height = 180u;
    if ((argc >= 4 && !parse_i64(argv[3], &timestamp_us)) ||
        (argc >= 5 && !parse_u32(argv[4], &width)) ||
        (argc >= 6 && !parse_u32(argv[5], &height))) {
        fprintf(stderr, "example_video_thumbnail: invalid numeric argument\n");
        return 2;
    }

    fc_container_t *container = NULL;
    fc_image_t *image = NULL;
    fc_status_t status = fc_container_open_file(in_path, &container);
    if (status != FC_OK) {
        fprintf(stderr, "example_video_thumbnail: open '%s': %s\n", in_path,
                fc_status_str(status));
        return 1;
    }

    fc_video_info_t info;
    status = fc_container_info(container, &info);
    uint32_t video_stream = 0;
    int have_video = 0;
    if (status == FC_OK) {
        printf("example_video_thumbnail: %s: streams=%u duration_us=%lld\n",
               in_path, info.stream_count, (long long)info.duration_us);
        for (uint32_t i = 0; i < info.stream_count; i++) {
            const fc_video_stream_info_t *s = &info.streams[i];
            printf("  stream %u: codec=%s is_audio=%d %ux%u fps=%u/%u "
                   "sample_rate=%u channels=%u duration_us=%lld\n",
                   i, codec_name(s->codec), s->is_audio, s->width, s->height,
                   s->fps_num, s->fps_den, s->sample_rate, s->channels,
                   (long long)s->duration_us);
            if (!s->is_audio && !have_video) {
                video_stream = i;
                have_video = 1;
            }
        }
    }
    if (status == FC_OK && !have_video) {
        status = FC_ERR_NOT_FOUND;
    }
    if (status == FC_OK) {
        status = fc_video_extract_thumbnail(container, video_stream,
                                            timestamp_us, width, height, &image);
    }
    if (status == FC_OK) {
        status = fc_png_encode_file(image, out_path);
    }
    fc_image_info_t img_info;
    if (status == FC_OK) {
        status = fc_image_get_info(image, &img_info);
    }
    fc_image_destroy(image);
    fc_container_close(container);
    if (status != FC_OK) {
        fprintf(stderr, "example_video_thumbnail: %s\n", fc_status_str(status));
        return 1;
    }
    printf("example_video_thumbnail: wrote %s: %ux%u format=%d\n", out_path,
           img_info.width, img_info.height, (int)img_info.format);
    return 0;
}
