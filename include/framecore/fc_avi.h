#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#include "fc_image.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Writes an MJPEG AVI. frames are encoded as JPEG quality 90. fps_num/den > 0.
   All frames must share the same dimensions. */
fc_status_t fc_avi_write_mjpeg_file(const char *path, fc_image_t *const *frames,
                                    size_t frame_count, uint32_t fps_num, uint32_t fps_den);

#ifdef __cplusplus
}
#endif
