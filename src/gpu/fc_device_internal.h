#pragma once

#include "framecore/fc_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Result of a single backend probe.
 *
 * Contract for every probe implementation (fc_gpu_probe_vulkan and
 * fc_gpu_probe_platform, provided by the Vulkan and platform-probe
 * translation units):
 *
 * - Always set both fields before returning, on every path.
 * - On any failure (library missing, no device, build gating off,
 *   unsupported platform, ...) set present = 0 and name = "unavailable".
 * - When present != 0, name holds a short, NUL-terminated, display-safe
 *   device/backend name (at most 63 characters plus the terminator).
 * - Never crash, abort, or dereference a missing library when a driver
 *   or SDK is absent; probing must be safe to call repeatedly and cheap
 *   enough to run on every fc_device_enumerate() call (implementations
 *   may cache internally, but fc_device.c does not rely on caching).
 * - out is always non-NULL when called from fc_device.c.
 */
typedef struct {
    int present;
    char name[64];
} fc_gpu_probe_result_t;

/* Probe the Vulkan backend (FC_DEVICE_VULKAN). */
void fc_gpu_probe_vulkan(fc_gpu_probe_result_t *out);

/*
 * Probe a platform graphics/video backend selected by its enum value:
 * FC_DEVICE_METAL, FC_DEVICE_D3D12, FC_DEVICE_VAAPI, FC_DEVICE_D3D11VA,
 * FC_DEVICE_VIDEOTOOLBOX, or FC_DEVICE_MEDIACODEC. Any other backend
 * value (including FC_DEVICE_CPU and FC_DEVICE_VULKAN) must report
 * present = 0 with name = "unavailable".
 */
void fc_gpu_probe_platform(fc_device_backend_t backend, fc_gpu_probe_result_t *out);

#ifdef __cplusplus
}
#endif
