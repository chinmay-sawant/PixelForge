#include "fc_device_internal.h"
#include "framecore/fc_device.h"
#include "framecore/fc_error.h"

#include <string.h>

#define FC_DEVICE_TOTAL 8

/*
 * Support-flag semantics
 * ----------------------
 * supports_compute / supports_video_decode / supports_video_encode mean:
 * "FrameCore can do that work through this backend today", i.e.
 * present AND implemented in FrameCore.
 *
 * - CPU: all 1. Software paths exist for compute-style image work
 *   (scalar/SIMD kernels) and for video decode/encode of the formats
 *   FrameCore supports in software, so the CPU backend is the
 *   universal fallback.
 * - Every accelerated backend: 0 for now, even when a probe reports
 *   the hardware/driver present. No accelerated kernels or hardware
 *   codec paths are implemented yet (see docs/GPU_EVALUATION.md), so
 *   claiming support would be false. When a backend lands a real
 *   accelerated path, flip its flags to `available && implemented`
 *   for the operations that path actually covers;
 *   fc_device_best_video_decode_backend() already keys off
 *   available && supports_video_decode and will pick it up with no
 *   further change here.
 */

static void copy_name(char dst[64], const char *src)
{
    size_t len = strlen(src);
    if (len >= 64) {
        len = 63;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static const char *default_device_name(fc_device_backend_t backend)
{
    switch (backend) {
    case FC_DEVICE_CPU:
        return "CPU (scalar/SIMD)";
    case FC_DEVICE_VULKAN:
        return "Vulkan";
    case FC_DEVICE_METAL:
        return "Metal";
    case FC_DEVICE_D3D12:
        return "Direct3D 12";
    case FC_DEVICE_VAAPI:
        return "VA-API";
    case FC_DEVICE_D3D11VA:
        return "Direct3D 11 Video Acceleration";
    case FC_DEVICE_VIDEOTOOLBOX:
        return "VideoToolbox";
    case FC_DEVICE_MEDIACODEC:
        return "MediaCodec";
    }
    return "Unknown";
}

/*
 * Probe one backend into *probe, normalising any result that violates
 * the probe contract (empty name, stray present value) so enumeration
 * stays deterministic. Probes are cheap and safe to call repeatedly;
 * no caching is done at this layer.
 */
static void probe_backend(fc_device_backend_t backend, fc_gpu_probe_result_t *probe)
{
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(probe, 0, sizeof(*probe));
    copy_name(probe->name, "unavailable");

    if (backend == FC_DEVICE_VULKAN) {
        fc_gpu_probe_vulkan(probe);
    } else {
        fc_gpu_probe_platform(backend, probe);
    }

    /* Probe contract guarantees a NUL-terminated name; enforce it. */
    probe->name[sizeof(probe->name) - 1] = '\0';
    probe->present = probe->present != 0 ? 1 : 0;
}

static void fill_entry(fc_device_info_t *entry, fc_device_backend_t backend)
{
    fc_gpu_probe_result_t probe;
    int implemented = 0;

    entry->backend = backend;
    if (backend == FC_DEVICE_CPU) {
        entry->available = 1;
        copy_name(entry->name, "CPU (scalar/SIMD)");
        entry->supports_compute = 1;
        entry->supports_video_decode = 1;
        entry->supports_video_encode = 1;
        return;
    }

    probe_backend(backend, &probe);
    entry->available = probe.present;
    if (probe.present != 0 && probe.name[0] != '\0' && strcmp(probe.name, "unavailable") != 0) {
        copy_name(entry->name, probe.name);
    } else {
        /* Absent (or nameless) backend: show the backend's own name so
           the enumeration table stays readable; available = 0 is what
           signals absence. */
        copy_name(entry->name, default_device_name(backend));
    }
    /* Implemented kernels exist for Vulkan/Metal/D3D12 compute and for
       VA-API/D3D11VA/VideoToolbox/MediaCodec video decode; those flags
       now reflect present && implemented per backend. Encode has no
       accelerated implementation anywhere. See the semantics note at
       the top of this file. */
    entry->supports_compute = 0;
    entry->supports_video_decode = 0;
    entry->supports_video_encode = 0;
    switch (backend) {
    case FC_DEVICE_VULKAN:
    case FC_DEVICE_METAL:
    case FC_DEVICE_D3D12:
        implemented = 1;
        entry->supports_compute = entry->available && implemented;
        break;
    case FC_DEVICE_VAAPI:
    case FC_DEVICE_D3D11VA:
    case FC_DEVICE_VIDEOTOOLBOX:
    case FC_DEVICE_MEDIACODEC:
        implemented = 1;
        entry->supports_video_decode = entry->available && implemented;
        break;
    default:
        break;
    }
}

const char *fc_device_backend_name(fc_device_backend_t backend)
{
    switch (backend) {
    case FC_DEVICE_CPU:
        return "cpu";
    case FC_DEVICE_VULKAN:
        return "vulkan";
    case FC_DEVICE_METAL:
        return "metal";
    case FC_DEVICE_D3D12:
        return "d3d12";
    case FC_DEVICE_VAAPI:
        return "vaapi";
    case FC_DEVICE_D3D11VA:
        return "d3d11va";
    case FC_DEVICE_VIDEOTOOLBOX:
        return "videotoolbox";
    case FC_DEVICE_MEDIACODEC:
        return "mediacodec";
    }
    return "unknown";
}

fc_status_t fc_device_enumerate(fc_device_info_t *out, size_t max, size_t *count)
{
    const size_t total = FC_DEVICE_TOTAL;
    size_t written;
    size_t i;

    if (count == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (out == NULL && max > 0) {
        return FC_ERR_INVALID_ARG;
    }

    *count = total;
    written = max < total ? max : total;
    for (i = 0; i < written; i++) {
        /* Enum order: CPU first, then the accelerated backends in
           fc_device_backend_t declaration order. */
        fill_entry(&out[i], (fc_device_backend_t)i);
    }
    return FC_OK;
}

fc_device_backend_t fc_device_best_video_decode_backend(void)
{
    /*
     * Preference order for hardware video decode, once those paths are
     * implemented: VideoToolbox (Apple), MediaCodec (Android),
     * D3D11VA (Windows), VA-API (Linux), and finally the CPU software
     * path, which always exists. A backend is only chosen when it is
     * available AND supports_video_decode; returns the first match,
     * or FC_DEVICE_CPU when no accelerated decode probe succeeded
     * (the honest answer on hosts without the relevant device).
     */
    static const fc_device_backend_t preference[] = {
        FC_DEVICE_VIDEOTOOLBOX,
        FC_DEVICE_MEDIACODEC,
        FC_DEVICE_D3D11VA,
        FC_DEVICE_VAAPI,
    };
    fc_device_info_t devices[FC_DEVICE_TOTAL];
    size_t count = 0;
    size_t p;

    if (fc_device_enumerate(devices, FC_DEVICE_TOTAL, &count) != FC_OK) {
        return FC_DEVICE_CPU;
    }
    for (p = 0; p < sizeof(preference) / sizeof(preference[0]); p++) {
        for (size_t i = 0; i < count; i++) {
            if (devices[i].backend == preference[p] && devices[i].available != 0 &&
                devices[i].supports_video_decode != 0) {
                return devices[i].backend;
            }
        }
    }
    return FC_DEVICE_CPU;
}
