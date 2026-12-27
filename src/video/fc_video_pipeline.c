#include "fc_container_internal.h"

#include <stddef.h>
#include <stdint.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_avi.h"
#include "framecore/fc_error.h"
#include "framecore/fc_h264.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_transform.h"
#include "framecore/fc_video.h"

#include "../gpu/fc_accel_internal.h"

/* Frame extraction, thumbnails and MJPEG transcoding over the parsed
   container model.
 *
 * Extract semantics (keyframe-only):
 *   The frame at or before timestamp_us is chosen (largest pts_us <= ts;
 *   if none qualifies, the first sample). A negative timestamp is treated
 *   as 0, i.e. the first sample. Only the chosen sample itself is decoded:
 *   it must be a keyframe (MJPEG samples are all intra frames). Decoding
 *   forward from an earlier keyframe through P-frames is NOT done in this
 *   wave, so an H.264 sample that is not a keyframe returns
 *   FC_ERR_UNSUPPORTED rather than a wrong/torn frame. Walking backward to
 *   the nearest earlier keyframe and decoding forward to the target is a
 *   caller/extension concern, not implemented here.
 *
 * Thumbnail: width/height are both required; 0 in either is
 * FC_ERR_INVALID_ARG (unlike fc_video_transcode_mjpeg, where 0 keeps that
 * dimension's source size).
 *
 * Transcode: samples are stepped in order through the same keyframe-only
 * decode. Non-keyframe H.264 samples are skipped (counted); if every sample
 * is skipped (or there are no samples) the call fails with
 * FC_ERR_UNSUPPORTED. At most FC_VIDEO_TRANSCODE_MAX_FRAMES decoded frames
 * are collected; exceeding that returns FC_ERR_OVERFLOW. fps comes from the
 * first video stream's info, defaulting to 25/1 when it reports 0.
 */

#define FC_VIDEO_TRANSCODE_MAX_FRAMES 100000u
#define FC_VIDEO_TRANSCODE_DEFAULT_FPS_NUM 25u
#define FC_VIDEO_TRANSCODE_DEFAULT_FPS_DEN 1u

static const fc_parsed_stream_t *fc_video_get_stream(const fc_container_t *container,
                                                     uint32_t stream_index)
{
    if (container == NULL) {
        return NULL;
    }
    if (stream_index >= FC_VIDEO_MAX_STREAMS) {
        return NULL;
    }
    if (stream_index >= container->parsed.stream_count) {
        return NULL;
    }
    return &container->parsed.streams[stream_index];
}

/* Decodes one sample standalone. *out is set to NULL on entry (when out
   itself is non-NULL) and only filled on FC_OK. */
static fc_status_t fc_video_decode_sample(const fc_container_t *container, uint32_t stream_index,
                                          size_t sample_index, fc_image_t **out)
{
    const fc_parsed_stream_t *stream = NULL;
    const fc_sample_entry_t *sample = NULL;
    const uint8_t *bytes = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (container == NULL || container->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    stream = fc_video_get_stream(container, stream_index);
    if (stream == NULL || stream->info.is_audio != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (sample_index >= stream->sample_count) {
        return FC_ERR_INVALID_ARG;
    }
    sample = &stream->samples[sample_index];
    if (sample->offset > (uint64_t)container->len ||
        (uint64_t)sample->size > (uint64_t)container->len - sample->offset) {
        return FC_ERR_BOUNDS;
    }
    bytes = container->data + (size_t)sample->offset;

    switch (stream->info.codec) {
    case FC_VIDEO_CODEC_MJPEG:
        /* Every MJPEG sample is an intra frame; decode it standalone
           regardless of any keyframe flag the parser recorded. */
        return fc_jpeg_decode(bytes, sample->size, out);
    case FC_VIDEO_CODEC_H264: {
        typedef fc_status_t (*fc_hw_decode_fn)(const uint8_t *, size_t, const uint8_t *,
                                               size_t, fc_image_t **);
        static const fc_hw_decode_fn backends[] = {
            fc_gpu_vaapi_decode_frame, fc_gpu_videotoolbox_decode_frame,
            fc_gpu_mediacodec_decode_frame, fc_gpu_d3d11va_decode_frame};
        size_t b = 0u;

        if (sample->is_keyframe == 0) {
            return FC_ERR_UNSUPPORTED;
        }
        /* Opportunistic hardware decode: try each backend in turn; on
           FC_ERR_UNSUPPORTED (or any other error) fall through to the
           software decoder, which is the authoritative fallback. */
        for (b = 0u; b < sizeof(backends) / sizeof(backends[0]); b++) {
            fc_status_t hw = backends[b](bytes, sample->size,
                                         stream->info.codec_private,
                                         stream->info.codec_private_size, out);

            if (hw == FC_OK && *out != NULL) {
                return FC_OK;
            }
            if (*out != NULL) {
                fc_image_destroy(*out);
                *out = NULL;
            }
        }
        return fc_h264_decode_frame(bytes, sample->size, stream->info.codec_private,
                                    stream->info.codec_private_size, out);
    }
    default:
        return FC_ERR_UNSUPPORTED;
    }
}

fc_status_t fc_container_extract_frame(const fc_container_t *container,
                                       uint32_t video_stream_index, int64_t timestamp_us,
                                       fc_image_t **out)
{
    const fc_parsed_stream_t *stream = NULL;
    size_t chosen = 0u;
    size_t i = 0u;
    int have_candidate = 0;
    int64_t best_pts = 0;
    int64_t ts = timestamp_us;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (container == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    stream = fc_video_get_stream(container, video_stream_index);
    if (stream == NULL || stream->info.is_audio != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (stream->sample_count == 0u) {
        return FC_ERR_NOT_FOUND;
    }

    /* Negative timestamps clamp to 0 (first sample by the rule below). */
    if (ts < 0) {
        ts = 0;
    }

    /* Largest pts_us <= ts; ties keep the earliest such sample. If no
       sample qualifies, chosen stays 0 (the first sample). */
    for (i = 0; i < stream->sample_count; i++) {
        int64_t pts = stream->samples[i].pts_us;

        if (pts <= ts && (!have_candidate || pts > best_pts)) {
            have_candidate = 1;
            best_pts = pts;
            chosen = i;
        }
    }

    /* Keyframe-only decode: fc_video_decode_sample returns
       FC_ERR_UNSUPPORTED for a non-keyframe H.264 sample instead of
       walking back and decoding forward through P-frames. */
    return fc_video_decode_sample(container, video_stream_index, chosen, out);
}

fc_status_t fc_video_extract_thumbnail(const fc_container_t *container,
                                       uint32_t video_stream_index, int64_t timestamp_us,
                                       uint32_t width, uint32_t height, fc_image_t **out)
{
    fc_image_t *frame = NULL;
    fc_image_t *thumb = NULL;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    /* Unlike transcode, a thumbnail needs an explicit size: 0 is an error. */
    if (width == 0u || height == 0u) {
        return FC_ERR_INVALID_ARG;
    }

    st = fc_container_extract_frame(container, video_stream_index, timestamp_us, &frame);
    if (st != FC_OK) {
        return st;
    }
    if (frame->width == width && frame->height == height) {
        *out = frame;
        return FC_OK;
    }
    st = fc_image_resize(frame, width, height, FC_RESIZE_BILINEAR, &thumb);
    fc_image_destroy(frame);
    if (st != FC_OK) {
        return st;
    }
    *out = thumb;
    return FC_OK;
}

static void fc_video_destroy_frames(fc_image_t **frames, size_t count)
{
    size_t i = 0u;

    if (frames == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        fc_image_destroy(frames[i]);
    }
    fc_mem_free(NULL, (void *)frames);
}

fc_status_t fc_video_transcode_mjpeg(const char *input_path, const char *output_path,
                                     uint32_t width, uint32_t height)
{
    fc_container_t *container = NULL;
    fc_video_info_t info;
    const fc_parsed_stream_t *stream = NULL;
    fc_image_t **frames = NULL;
    size_t frame_capacity = 0u;
    size_t frame_count = 0u;
    size_t skipped = 0u;
    size_t i = 0u;
    uint32_t stream_index = 0u;
    uint32_t video_index = 0u;
    int found_video = 0;
    uint32_t fps_num = 0u;
    uint32_t fps_den = 0u;
    fc_status_t st = FC_OK;

    if (input_path == NULL || output_path == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    st = fc_container_open_file(input_path, &container);
    if (st != FC_OK) {
        return st;
    }

    st = fc_container_info(container, &info);
    if (st != FC_OK) {
        fc_container_close(container);
        return st;
    }
    (void)info;

    for (stream_index = 0u; stream_index < container->parsed.stream_count; stream_index++) {
        if (container->parsed.streams[stream_index].info.is_audio == 0) {
            video_index = stream_index;
            found_video = 1;
            break;
        }
    }
    if (!found_video) {
        fc_container_close(container);
        return FC_ERR_NOT_FOUND;
    }
    stream = &container->parsed.streams[video_index];

    if (stream->info.codec != FC_VIDEO_CODEC_MJPEG &&
        stream->info.codec != FC_VIDEO_CODEC_H264) {
        fc_container_close(container);
        return FC_ERR_UNSUPPORTED;
    }

    fps_num = stream->info.fps_num;
    fps_den = stream->info.fps_den;
    if (fps_num == 0u || fps_den == 0u) {
        fps_num = FC_VIDEO_TRANSCODE_DEFAULT_FPS_NUM;
        fps_den = FC_VIDEO_TRANSCODE_DEFAULT_FPS_DEN;
    }

    for (i = 0u; i < stream->sample_count; i++) {
        fc_image_t *frame = NULL;
        uint32_t target_w = 0u;
        uint32_t target_h = 0u;

        if (stream->info.codec == FC_VIDEO_CODEC_H264 &&
            stream->samples[i].is_keyframe == 0) {
            skipped++;
            continue;
        }

        st = fc_video_decode_sample(container, video_index, i, &frame);
        if (st != FC_OK) {
            fc_video_destroy_frames(frames, frame_count);
            fc_container_close(container);
            return st;
        }

        /* 0 keeps that dimension's source size. */
        target_w = (width != 0u) ? width : frame->width;
        target_h = (height != 0u) ? height : frame->height;
        if (target_w != frame->width || target_h != frame->height) {
            fc_image_t *resized = NULL;

            st = fc_image_resize(frame, target_w, target_h, FC_RESIZE_BILINEAR, &resized);
            fc_image_destroy(frame);
            if (st != FC_OK) {
                fc_video_destroy_frames(frames, frame_count);
                fc_container_close(container);
                return st;
            }
            frame = resized;
        }

        if (frame_count >= FC_VIDEO_TRANSCODE_MAX_FRAMES) {
            fc_image_destroy(frame);
            fc_video_destroy_frames(frames, frame_count);
            fc_container_close(container);
            return FC_ERR_OVERFLOW;
        }
        if (frame_count == frame_capacity) {
            size_t new_capacity = (frame_capacity == 0u) ? 16u : frame_capacity * 2u;
            fc_image_t **grown = NULL;

            if (new_capacity < frame_capacity ||
                new_capacity > FC_VIDEO_TRANSCODE_MAX_FRAMES) {
                new_capacity = FC_VIDEO_TRANSCODE_MAX_FRAMES;
            }
            grown = (fc_image_t **)fc_mem_realloc(NULL, (void *)frames,
                                                  new_capacity * sizeof(fc_image_t *));
            if (grown == NULL) {
                fc_image_destroy(frame);
                fc_video_destroy_frames(frames, frame_count);
                fc_container_close(container);
                return FC_ERR_OOM;
            }
            frames = grown;
            frame_capacity = new_capacity;
        }
        frames[frame_count] = frame;
        frame_count++;
    }
    (void)skipped;

    if (frame_count == 0u) {
        /* All samples were non-keyframe H.264 (skipped), or there were
           none: nothing decodable to write. */
        fc_mem_free(NULL, (void *)frames);
        fc_container_close(container);
        return FC_ERR_UNSUPPORTED;
    }

    st = fc_avi_write_mjpeg_file(output_path, frames, frame_count, fps_num, fps_den);

    fc_video_destroy_frames(frames, frame_count);
    fc_container_close(container);
    return st;
}
