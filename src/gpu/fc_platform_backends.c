/* Standard feature test macro. The underscore name is reserved by design. */
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("fc_device_internal.h")
#include "fc_device_internal.h"
#else
typedef struct {
    int present;
    char name[64];
} fc_gpu_probe_result_t;
#endif
#else
typedef struct {
    int present;
    char name[64];
} fc_gpu_probe_result_t;
#endif

#include "framecore/fc_device.h"
#include "fc_accel_internal.h"

#if defined(FC_GPU_ENABLED) && defined(__linux__)
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#endif

static const char *fc_platform_local_backend_name(fc_device_backend_t backend)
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
    return NULL;
}

static void fc_platform_set_result(fc_gpu_probe_result_t *out, int present,
                                   const char *name)
{
    out->present = present;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)snprintf(out->name, sizeof(out->name), "%s", name);
}

#if defined(FC_GPU_ENABLED) && defined(__linux__)
/* Opaque VADisplay handle; symbol-existence probe only, never called. */
typedef void *(*fc_va_get_display_drm_fn)(int);

static int fc_platform_has_symbol(const char *library, const char *symbol_name)
{
    void *handle = dlopen(library, RTLD_NOW | RTLD_LOCAL);
    void *raw_symbol;
    fc_va_get_display_drm_fn symbol = NULL;

    if (handle == NULL) {
        return 0;
    }
    /* memcpy avoids the pedantic object-to-function pointer conversion. */
    raw_symbol = dlsym(handle, symbol_name);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    (void)memcpy((void *)&symbol, (const void *)&raw_symbol, sizeof(symbol));
    (void)dlclose(handle);
    return symbol != NULL;
}

static int fc_platform_probe_vaapi(void)
{
    int fd;

    /* vaInitialize is exported by libva.so.2; vaGetDisplayDRM is in
       libva-drm.so.2 (which itself depends on libva.so.2). Existence
       checks only: neither symbol is called. */
    if (!fc_platform_has_symbol("libva.so.2", "vaInitialize") ||
        !fc_platform_has_symbol("libva-drm.so.2", "vaGetDisplayDRM")) {
        return 0;
    }

    /* A full probe would open a DRM fd and call vaInitialize on a
       vaGetDisplayDRM display; that needs /dev/dri/card* handling.
       Opening the render node is the cheap device-side check. */
    fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return 0;
    }
    (void)close(fd);
    return 1;
}
#endif

void fc_gpu_probe_platform(fc_device_backend_t backend,
                           fc_gpu_probe_result_t *out)
{
    const char *name;
    int present = 0;

    if (out == NULL) {
        return;
    }

    name = fc_platform_local_backend_name(backend);
    if (name == NULL) {
        fc_platform_set_result(out, 0, "unknown");
        return;
    }

#if defined(FC_GPU_ENABLED)
#if defined(__linux__)
    if (backend == FC_DEVICE_VAAPI) {
        present = fc_platform_probe_vaapi();
    }
#endif
#if defined(__APPLE__)
    /* TODO: Metal/VideoToolbox probe needs MTLCreateSystemDefaultDevice
       from the Metal framework; not linked here, so honest stub. */
    if (backend == FC_DEVICE_METAL || backend == FC_DEVICE_VIDEOTOOLBOX) {
        present = 0;
    }
#endif
#if defined(_WIN32)
    /* Real device-creation probes (fc_d3d12.c / fc_d3d11va.c): each
       attempts an actual device (and video-device QI for D3D11VA)
       and reports present only on success. */
    if (backend == FC_DEVICE_D3D12 || backend == FC_DEVICE_D3D11VA) {
        char dev_name[64];
        int ok;
        dev_name[0] = '\0';
        ok = (backend == FC_DEVICE_D3D12)
                 ? fc_gpu_d3d12_probe_device(dev_name, sizeof(dev_name))
                 : fc_gpu_d3d11va_probe_device(dev_name, sizeof(dev_name));
        if (ok) {
            fc_platform_set_result(out, 1, dev_name[0] != '\0' ? dev_name : name);
            return;
        }
        present = 0;
    }
#endif
#if defined(__ANDROID__)
    /* TODO: MediaCodec probe needs NDK AMediaCodec headers; not
       available here, so honest stub. */
    if (backend == FC_DEVICE_MEDIACODEC) {
        present = 0;
    }
#endif
#endif

    fc_platform_set_result(out, present, name);
}
