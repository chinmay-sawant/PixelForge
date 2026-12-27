#pragma once
/* Internal container model shared by the MP4/MKV/AVI parsers and the
   public fc_video.c dispatch. Not installed. */
#include <stddef.h>
#include <stdint.h>
#include "framecore/fc_error.h"
#include "framecore/fc_video.h"
#include "framecore/fc_buffer.h"

typedef struct {
    uint64_t offset; /* byte offset of the sample in the source buffer */
    uint32_t size;
    int64_t pts_us;
    int64_t dts_us;
    int is_keyframe;
} fc_sample_entry_t;

typedef struct {
    fc_video_stream_info_t info;
    fc_sample_entry_t *samples;
    size_t sample_count;
    size_t sample_capacity;
    uint8_t *codec_private_owned; /* backing store for info.codec_private */
} fc_parsed_stream_t;

typedef struct {
    fc_parsed_stream_t streams[FC_VIDEO_MAX_STREAMS];
    uint32_t stream_count;
    int64_t duration_us; /* -1 unknown */
} fc_parsed_container_t;

void fc_parsed_container_init(fc_parsed_container_t *parsed);
void fc_parsed_container_free(fc_parsed_container_t *parsed);
fc_status_t fc_parsed_add_sample(fc_parsed_container_t *parsed, uint32_t stream_index,
                                 uint64_t offset, uint32_t size, int64_t pts_us, int64_t dts_us,
                                 int is_keyframe);
fc_status_t fc_parsed_set_codec_private(fc_parsed_container_t *parsed, uint32_t stream_index,
                                        const uint8_t *data, size_t size);

fc_status_t fc_mp4_parse_container(const uint8_t *data, size_t len, fc_parsed_container_t *out);
fc_status_t fc_mkv_parse_container(const uint8_t *data, size_t len, fc_parsed_container_t *out);
fc_status_t fc_avi_parse_container(const uint8_t *data, size_t len, fc_parsed_container_t *out);

struct fc_container {
    const uint8_t *data; /* borrowed unless data_owned != 0 */
    size_t len;
    int data_owned; /* 1 when fc_container_open_file copied the bytes and
                       fc_container_close must free data (via fc_mem) */
    fc_parsed_container_t parsed;
};
