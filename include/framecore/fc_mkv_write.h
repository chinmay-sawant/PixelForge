#pragma once
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Remuxes the video track(s) of a supported container file (MP4/MOV,
   Matroska/WebM, AVI) into a Matroska file by copying samples without
   re-encoding. Audio tracks are copied when their codec private data
   is available (MP4 AAC via esds AudioSpecificConfig is copied; AVI
   WAVEFORMATEX audio is not). Timestamps are preserved in ms
   (TimestampScale 1000000). */
fc_status_t fc_video_remux_mkv(const char *input_path, const char *output_path);

#ifdef __cplusplus
}
#endif
