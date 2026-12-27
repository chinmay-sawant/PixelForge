#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#include "fc_audio.h"
#ifdef __cplusplus
extern "C" {
#endif

#define FC_VIDEO_MAX_STREAMS 8u

typedef enum {
    FC_VIDEO_CODEC_UNKNOWN = 0,
    FC_VIDEO_CODEC_H264,
    FC_VIDEO_CODEC_H265,
    FC_VIDEO_CODEC_VP8,
    FC_VIDEO_CODEC_VP9,
    FC_VIDEO_CODEC_AV1,
    FC_VIDEO_CODEC_MJPEG,
    FC_VIDEO_CODEC_MPEG4,
    FC_VIDEO_CODEC_OTHER
} fc_video_codec_t;

typedef struct {
    fc_video_codec_t codec;
    int is_audio;
    uint32_t width;
    uint32_t height;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t sample_rate; /* audio streams */
    uint32_t channels;    /* audio streams */
    int64_t duration_us;  /* -1 unknown */
    /* Codec configuration bytes (e.g. avcC / CodecPrivate), owned by the
       container handle; valid while the container is open. */
    const uint8_t *codec_private;
    size_t codec_private_size;
} fc_video_stream_info_t;

typedef struct {
    uint32_t stream_count;
    int64_t duration_us; /* -1 unknown */
    fc_video_stream_info_t streams[FC_VIDEO_MAX_STREAMS];
} fc_video_info_t;

typedef struct fc_container fc_container_t;

/* Parses headers/sample tables only; no frames are decoded.
   Supported containers: MP4/MOV, Matroska/WebM, AVI. */
fc_status_t fc_video_probe(const uint8_t *data, size_t len, fc_video_info_t *out);
fc_status_t fc_container_open(const uint8_t *data, size_t len, fc_container_t **out);
fc_status_t fc_container_open_file(const char *path, fc_container_t **out);
void fc_container_close(fc_container_t *container); /* NULL-safe */
fc_status_t fc_container_info(const fc_container_t *container, fc_video_info_t *out);
/* Decodes the frame at or before timestamp_us (seeking to the nearest
   keyframe at or before it, then decoding forward is the caller's concern
   for codecs without intra-only decode; MJPEG and intra H.264 samples
   decode standalone). MJPEG and H.264 intra frames are supported. */
fc_status_t fc_container_extract_frame(const fc_container_t *container,
                                       uint32_t video_stream_index,
                                       int64_t timestamp_us, fc_image_t **out);
fc_status_t fc_video_extract_thumbnail(const fc_container_t *container,
                                       uint32_t video_stream_index,
                                       int64_t timestamp_us, uint32_t width,
                                       uint32_t height, fc_image_t **out);

/* A/V sync model: a constant offset between the audio and video timelines. */
typedef struct {
    int64_t audio_start_us;
    int64_t video_start_us;
} fc_av_sync_t;

void fc_av_sync_init(fc_av_sync_t *sync, int64_t audio_start_us, int64_t video_start_us);
fc_status_t fc_av_sync_audio_time(const fc_av_sync_t *sync, int64_t video_us,
                                  int64_t *audio_us);
fc_status_t fc_av_sync_video_time(const fc_av_sync_t *sync, int64_t audio_us,
                                  int64_t *video_us);

/* Transcodes a video file to MJPEG AVI, resizing frames to width x height
   (0 keeps source size). Input frames decode via fc_container_extract_frame
   stepping by frame duration; non-intra-decodable streams fail with the
   decoder's error. */
fc_status_t fc_video_transcode_mjpeg(const char *input_path, const char *output_path,
                                     uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif
