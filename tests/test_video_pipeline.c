#include "../src/video/fc_container_internal.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_avi.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"
#include "framecore/fc_video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* MJPEG-only fixture: the AVI writer in this test produces the input, so
   extraction/transcode pixel checks go through JPEG encode/decode twice
   at most. Tolerances account for that (see individual checks). H.264
   samples are not exercised here (no encoder fixture in this wave). */

static int g_failures = 0;

static void check(int cond, const char *name)
{
    if (cond) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        g_failures += 1;
    }
}

static uint8_t clamp255(uint32_t v)
{
    return (uint8_t)((v > 255u) ? 255u : v);
}

static int abs_diff(int a, int b)
{
    int d = a - b;
    return (d < 0) ? -d : d;
}

static long test_pid(void)
{
#ifdef _WIN32
    return 0;
#else
    return (long)getpid();
#endif
}

static fc_status_t make_frame(uint32_t seed, fc_image_t **out)
{
    fc_image_t *img = NULL;
    fc_status_t st = fc_image_create(32u, 24u, FC_PIXFMT_RGB24, &img);
    uint32_t x = 0;
    uint32_t y = 0;

    if (st != FC_OK) {
        return st;
    }
    for (y = 0; y < img->height; y++) {
        for (x = 0; x < img->width; x++) {
            fc_pixel_t px;

            if (seed == 0u) {
                px.r = clamp255(x * 8u);
                px.g = clamp255(y * 10u);
                px.b = 100u;
            } else if (seed == 1u) {
                px.r = clamp255(255u - x * 8u);
                px.g = clamp255(50u + y * 5u);
                px.b = clamp255(x * 4u + y * 4u);
            } else {
                px.r = clamp255(30u + x * 2u + y * 3u);
                px.g = clamp255(200u - x * 4u);
                px.b = clamp255(y * 8u);
            }
            px.a = 255u;
            st = fc_image_set_pixel(img, x, y, px);
            if (st != FC_OK) {
                fc_image_destroy(img);
                return st;
            }
        }
    }
    *out = img;
    return FC_OK;
}

/* Max per-channel error between two images via fc_image_get_pixel
   (format-converting), or -1 on any failure/dimension mismatch. */
static int max_channel_error(const fc_image_t *a, const fc_image_t *b)
{
    int max_err = 0;
    uint32_t x = 0;
    uint32_t y = 0;

    if (a == NULL || b == NULL || a->width != b->width || a->height != b->height) {
        return -1;
    }
    for (y = 0; y < a->height; y++) {
        for (x = 0; x < a->width; x++) {
            fc_pixel_t pa;
            fc_pixel_t pb;
            int d = 0;

            if (fc_image_get_pixel(a, x, y, &pa) != FC_OK ||
                fc_image_get_pixel(b, x, y, &pb) != FC_OK) {
                return -1;
            }
            d = abs_diff((int)pa.r, (int)pb.r);
            if (d > max_err) {
                max_err = d;
            }
            d = abs_diff((int)pa.g, (int)pb.g);
            if (d > max_err) {
                max_err = d;
            }
            d = abs_diff((int)pa.b, (int)pb.b);
            if (d > max_err) {
                max_err = d;
            }
        }
    }
    return max_err;
}

static uint32_t first_video_stream(const fc_video_info_t *info)
{
    uint32_t i = 0;

    for (i = 0; i < info->stream_count && i < FC_VIDEO_MAX_STREAMS; i++) {
        if (info->streams[i].is_audio == 0) {
            return i;
        }
    }
    return FC_VIDEO_MAX_STREAMS;
}

int main(void)
{
    fc_mem_stats_t base_stats;
    fc_mem_stats_t end_stats;
    char src_path[256];
    char dst_path[256];
    char dst_small_path[256];
    char missing_path[256];
    fc_image_t *frames[3] = {NULL, NULL, NULL};
    fc_container_t *container = NULL;
    fc_container_t *dst_container = NULL;
    fc_video_info_t info;
    fc_status_t st = FC_OK;
    uint32_t vidx = FC_VIDEO_MAX_STREAMS;
    uint32_t i = 0u;
    char name[192];

    memset(&base_stats, 0, sizeof(base_stats));
    fc_mem_get_stats(&base_stats);

    snprintf(src_path, sizeof(src_path), "/tmp/fc_video_pipeline_%ld_src.avi", test_pid());
    snprintf(dst_path, sizeof(dst_path), "/tmp/fc_video_pipeline_%ld_dst.avi", test_pid());
    snprintf(dst_small_path, sizeof(dst_small_path), "/tmp/fc_video_pipeline_%ld_small.avi",
             test_pid());
    snprintf(missing_path, sizeof(missing_path), "/tmp/fc_video_pipeline_%ld_missing.avi",
             test_pid());
    (void)remove(src_path);
    (void)remove(dst_path);
    (void)remove(dst_small_path);
    (void)remove(missing_path);

    for (i = 0; i < 3u; i++) {
        st = make_frame(i, &frames[i]);
        if (st != FC_OK) {
            break;
        }
    }
    check(st == FC_OK && frames[0] != NULL && frames[1] != NULL && frames[2] != NULL,
          "build 3 source frames 32x24");
    if (st != FC_OK) {
        /* Cannot proceed. */
        for (i = 0; i < 3u; i++) {
            fc_image_destroy(frames[i]);
        }
        printf("%d FAILURES\n", g_failures + 1);
        return EXIT_FAILURE;
    }

    /* Fixture: 3 frames at 10 fps -> pts 0, 100000, 200000 us. */
    st = fc_avi_write_mjpeg_file(src_path, frames, 3u, 10u, 1u);
    snprintf(name, sizeof(name), "write MJPEG AVI fixture (st=%d)", (int)st);
    check(st == FC_OK, name);

    st = fc_container_open_file(src_path, &container);
    snprintf(name, sizeof(name), "open fixture container (st=%d)", (int)st);
    check(st == FC_OK && container != NULL, name);

    if (container != NULL) {
        st = fc_container_info(container, &info);
        check(st == FC_OK, "container info query");
        vidx = first_video_stream(&info);
        check(vidx < FC_VIDEO_MAX_STREAMS && info.stream_count >= 1u &&
                  info.streams[vidx].codec == FC_VIDEO_CODEC_MJPEG &&
                  info.streams[vidx].is_audio == 0 && info.streams[vidx].width == 32u &&
                  info.streams[vidx].height == 24u,
              "info reports MJPEG video stream 32x24");
        snprintf(name, sizeof(name), "info fps is 10/1 (got %u/%u)",
                 (unsigned)((vidx < FC_VIDEO_MAX_STREAMS) ? info.streams[vidx].fps_num : 0u),
                 (unsigned)((vidx < FC_VIDEO_MAX_STREAMS) ? info.streams[vidx].fps_den : 0u));
        check(vidx < FC_VIDEO_MAX_STREAMS && info.streams[vidx].fps_num == 10u &&
                  info.streams[vidx].fps_den == 1u,
              name);
        check(container->parsed.streams[vidx].sample_count == 3u, "fixture has 3 samples");

        /* t=0 -> first frame, JPEG tolerance. */
        {
            fc_image_t *out = NULL;
            int err = -1;

            st = fc_container_extract_frame(container, vidx, 0, &out);
            err = (st == FC_OK) ? max_channel_error(out, frames[0]) : -1;
            snprintf(name, sizeof(name), "extract t=0 close to frame0 (st=%d max_err=%d tol=12)",
                     (int)st, err);
            check(st == FC_OK && out != NULL && out->width == 32u && out->height == 24u &&
                      err >= 0 && err <= 12,
                  name);
            fc_image_destroy(out);
        }

        /* t=150000 is between frame1 (100ms) and frame2 (200ms) -> frame1. */
        {
            fc_image_t *out = NULL;
            int err = -1;

            st = fc_container_extract_frame(container, vidx, 150000, &out);
            err = (st == FC_OK) ? max_channel_error(out, frames[1]) : -1;
            snprintf(name, sizeof(name),
                     "extract t=150ms picks frame1 (st=%d max_err=%d tol=12)", (int)st, err);
            check(st == FC_OK && err >= 0 && err <= 12, name);
            fc_image_destroy(out);
        }

        /* Beyond the last sample -> last frame (largest pts rule). */
        {
            fc_image_t *out = NULL;
            int err = -1;

            st = fc_container_extract_frame(container, vidx, 10000000, &out);
            err = (st == FC_OK) ? max_channel_error(out, frames[2]) : -1;
            snprintf(name, sizeof(name),
                     "extract beyond last picks frame2 (st=%d max_err=%d tol=12)", (int)st, err);
            check(st == FC_OK && err >= 0 && err <= 12, name);
            fc_image_destroy(out);
        }

        /* Negative timestamp is treated as 0 -> first frame. */
        {
            fc_image_t *out = NULL;
            int err = -1;

            st = fc_container_extract_frame(container, vidx, -5000, &out);
            err = (st == FC_OK) ? max_channel_error(out, frames[0]) : -1;
            snprintf(name, sizeof(name),
                     "extract negative ts treated as 0 (st=%d max_err=%d tol=12)", (int)st, err);
            check(st == FC_OK && err >= 0 && err <= 12, name);
            fc_image_destroy(out);
        }

        /* Thumbnail: exact requested dims. */
        {
            fc_image_t *thumb = NULL;

            st = fc_video_extract_thumbnail(container, vidx, 0, 8u, 6u, &thumb);
            snprintf(name, sizeof(name), "thumbnail 8x6 dims exact (st=%d)", (int)st);
            check(st == FC_OK && thumb != NULL && thumb->width == 8u && thumb->height == 6u,
                  name);
            fc_image_destroy(thumb);
        }

        /* Errors: bad stream index, NULL args, zero thumbnail dims. */
        {
            fc_image_t *sentinel = frames[0];
            fc_image_t *out = sentinel;

            st = fc_container_extract_frame(container, 99u, 0, &out);
            snprintf(name, sizeof(name), "extract stream 99 fails, *out NULL (st=%d)", (int)st);
            check(st != FC_OK && out == NULL && sentinel == frames[0], name);

            out = sentinel;
            st = fc_container_extract_frame(NULL, vidx, 0, &out);
            check(st == FC_ERR_INVALID_ARG && out == NULL, "extract NULL container fails");

            check(fc_container_extract_frame(container, vidx, 0, NULL) == FC_ERR_INVALID_ARG,
                  "extract NULL out fails");

            out = sentinel;
            st = fc_video_extract_thumbnail(container, vidx, 0, 0u, 6u, &out);
            snprintf(name, sizeof(name), "thumbnail width 0 fails (st=%d)", (int)st);
            check(st == FC_ERR_INVALID_ARG && out == NULL, name);

            out = sentinel;
            st = fc_video_extract_thumbnail(container, vidx, 0, 8u, 0u, &out);
            snprintf(name, sizeof(name), "thumbnail height 0 fails (st=%d)", (int)st);
            check(st == FC_ERR_INVALID_ARG && out == NULL, name);
        }

        fc_container_close(container);
        container = NULL;
    }

    /* Transcode keeping source size (0/0). */
    st = fc_video_transcode_mjpeg(src_path, dst_path, 0u, 0u);
    snprintf(name, sizeof(name), "transcode mjpeg 0x0 keeps size (st=%d)", (int)st);
    check(st == FC_OK, name);

    st = fc_container_open_file(dst_path, &dst_container);
    check(st == FC_OK && dst_container != NULL, "reopen transcoded avi");
    if (dst_container != NULL) {
        fc_video_info_t dst_info;
        uint32_t dst_vidx = FC_VIDEO_MAX_STREAMS;
        size_t dst_samples = 0u;

        st = fc_container_info(dst_container, &dst_info);
        if (st == FC_OK) {
            dst_vidx = first_video_stream(&dst_info);
        }
        check(st == FC_OK && dst_vidx < FC_VIDEO_MAX_STREAMS &&
                  dst_info.streams[dst_vidx].codec == FC_VIDEO_CODEC_MJPEG &&
                  dst_info.streams[dst_vidx].width == 32u &&
                  dst_info.streams[dst_vidx].height == 24u,
              "transcoded info MJPEG 32x24");
        if (dst_vidx < FC_VIDEO_MAX_STREAMS) {
            dst_samples = dst_container->parsed.streams[dst_vidx].sample_count;
        }
        snprintf(name, sizeof(name), "transcoded has 3 samples (got %zu)", dst_samples);
        check(dst_samples == 3u, name);

        if (dst_vidx < FC_VIDEO_MAX_STREAMS) {
            fc_image_t *out = NULL;
            int err = -1;

            /* Two JPEG generations (writer + transcode writer): looser tol. */
            st = fc_container_extract_frame(dst_container, dst_vidx, 200000, &out);
            err = (st == FC_OK) ? max_channel_error(out, frames[2]) : -1;
            snprintf(name, sizeof(name),
                     "transcoded frame2 close to source2 (st=%d max_err=%d tol=20)", (int)st,
                     err);
            check(st == FC_OK && err >= 0 && err <= 20, name);
            fc_image_destroy(out);
        }
        fc_container_close(dst_container);
        dst_container = NULL;
    }

    /* Transcode with explicit resize to 16x12. */
    st = fc_video_transcode_mjpeg(src_path, dst_small_path, 16u, 12u);
    snprintf(name, sizeof(name), "transcode mjpeg resize 16x12 (st=%d)", (int)st);
    check(st == FC_OK, name);

    st = fc_container_open_file(dst_small_path, &dst_container);
    check(st == FC_OK && dst_container != NULL, "reopen resized transcoded avi");
    if (dst_container != NULL) {
        fc_video_info_t small_info;
        uint32_t small_vidx = FC_VIDEO_MAX_STREAMS;

        st = fc_container_info(dst_container, &small_info);
        if (st == FC_OK) {
            small_vidx = first_video_stream(&small_info);
        }
        check(st == FC_OK && small_vidx < FC_VIDEO_MAX_STREAMS &&
                  small_info.streams[small_vidx].width == 16u &&
                  small_info.streams[small_vidx].height == 12u,
              "resized transcoded info 16x12");
        if (small_vidx < FC_VIDEO_MAX_STREAMS) {
            fc_image_t *out = NULL;

            st = fc_container_extract_frame(dst_container, small_vidx, 0, &out);
            check(st == FC_OK && out != NULL && out->width == 16u && out->height == 12u,
                  "resized transcoded frame dims 16x12");
            fc_image_destroy(out);
        }
        fc_container_close(dst_container);
        dst_container = NULL;
    }

    /* Transcode errors. */
    check(fc_video_transcode_mjpeg(NULL, dst_path, 0u, 0u) == FC_ERR_INVALID_ARG,
          "transcode NULL input fails");
    check(fc_video_transcode_mjpeg(src_path, NULL, 0u, 0u) == FC_ERR_INVALID_ARG,
          "transcode NULL output fails");
    check(fc_video_transcode_mjpeg(missing_path, dst_path, 0u, 0u) != FC_OK,
          "transcode missing input fails");

    /* A/V sync (agent 1's fc_video.c): audio = video - 5000 + 1000. */
    {
        fc_av_sync_t sync;
        int64_t audio_us = -1;
        int64_t video_us = -1;

        fc_av_sync_init(&sync, 1000, 5000);
        check(sync.audio_start_us == 1000 && sync.video_start_us == 5000, "sync init stores starts");
        check(fc_av_sync_audio_time(&sync, 6000, &audio_us) == FC_OK && audio_us == 2000,
              "sync video->audio offset");
        check(fc_av_sync_video_time(&sync, 2000, &video_us) == FC_OK && video_us == 6000,
              "sync audio->video offset");
        check(fc_av_sync_audio_time(NULL, 0, &audio_us) == FC_ERR_INVALID_ARG,
              "sync NULL fails");
    }

    for (i = 0; i < 3u; i++) {
        fc_image_destroy(frames[i]);
        frames[i] = NULL;
    }
    (void)remove(src_path);
    (void)remove(dst_path);
    (void)remove(dst_small_path);

    fc_tpool_default_shutdown();
    memset(&end_stats, 0, sizeof(end_stats));
    fc_mem_get_stats(&end_stats);
    snprintf(name, sizeof(name), "no leaked allocations (baseline live=%zu/%zu, end live=%zu/%zu)",
             base_stats.live_allocations, base_stats.live_bytes, end_stats.live_allocations,
             end_stats.live_bytes);
    check(end_stats.live_allocations == base_stats.live_allocations &&
              end_stats.live_bytes == base_stats.live_bytes,
          name);

    if (g_failures == 0) {
        printf("ALL PASS\n");
        return EXIT_SUCCESS;
    }
    printf("%d FAILURES\n", g_failures);
    return EXIT_FAILURE;
}
