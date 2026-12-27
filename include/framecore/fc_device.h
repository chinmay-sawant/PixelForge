#pragma once
#include <stddef.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FC_DEVICE_CPU = 0,
    FC_DEVICE_VULKAN,
    FC_DEVICE_METAL,
    FC_DEVICE_D3D12,
    FC_DEVICE_VAAPI,
    FC_DEVICE_D3D11VA,
    FC_DEVICE_VIDEOTOOLBOX,
    FC_DEVICE_MEDIACODEC
} fc_device_backend_t;

typedef struct {
    fc_device_backend_t backend;
    int available;
    char name[64];
    int supports_compute;
    int supports_video_decode;
    int supports_video_encode;
} fc_device_info_t;

/* Always includes the CPU backend (available = 1). Writes up to max entries
   and reports the total count through count. */
fc_status_t fc_device_enumerate(fc_device_info_t *out, size_t max, size_t *count);
fc_device_backend_t fc_device_best_video_decode_backend(void);
const char *fc_device_backend_name(fc_device_backend_t backend);

#ifdef __cplusplus
}
#endif
