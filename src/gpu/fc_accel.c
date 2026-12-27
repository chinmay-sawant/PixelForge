#include "framecore/fc_accel.h"

#include <stddef.h>
#include <stdint.h>

#include "fc_accel_internal.h"
#include "framecore/fc_device.h"
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_transform.h"

/*
 * Accelerated-op dispatch with verified CPU fallback.
 *
 * fc_accel_resize_backend() / fc_accel_box_blur_backend() are the
 * per-backend entry points (fc_gpu_vulkan_*, fc_gpu_metal_*,
 * fc_gpu_d3d12_* from fc_accel_internal.h). They return
 * FC_ERR_UNSUPPORTED when the backend has no kernel for this op or
 * input (unsupported filter, tap count over budget, no usable
 * device), which the public functions treat as "fall back to CPU",
 * never as an error to the caller. Any other error (OOM, driver
 * failure) propagates to the caller with *out == NULL; CPU fallback
 * is not attempted for hard backend errors.
 *
 * The CPU wrappers delegate straight to the plain APIs, so argument
 * validation and error codes are exactly the plain APIs' codes and
 * CPU results are bitwise identical to them.
 */

/* Whether enumerate() reports a usable compute path for requested.
   Unknown backend values (no matching entry) report 0. A compute
   backend that is present (available) is tried even when
   supports_compute is still 0: that flag lags kernel landings, and
   trying is safe because the backend returns FC_ERR_UNSUPPORTED
   when it cannot run the op, which falls back to CPU above. */
static int fc_accel_backend_has_compute(fc_device_backend_t requested)
{
    fc_device_info_t devices[8];
    size_t count = 0;
    size_t i;

    if (fc_device_enumerate(devices, 8, &count) != FC_OK) {
        return 0;
    }
    if (count > 8) {
        count = 8;
    }
    for (i = 0; i < count; i++) {
        if (devices[i].backend == requested) {
            int is_compute_backend = requested == FC_DEVICE_VULKAN || requested == FC_DEVICE_METAL ||
                                     requested == FC_DEVICE_D3D12;
            return devices[i].available != 0 &&
                   (devices[i].supports_compute != 0 || is_compute_backend);
        }
    }
    return 0;
}

static fc_status_t fc_accel_resize_cpu(const fc_image_t *src, uint32_t width, uint32_t height,
                                       fc_resize_filter_t filter, fc_image_t **out)
{
    return fc_image_resize(src, width, height, filter, out);
}

static fc_status_t fc_accel_box_blur_cpu(const fc_image_t *src, uint32_t radius,
                                         fc_image_t **out)
{
    return fc_image_box_blur(src, radius, out);
}

/* Per-backend kernel dispatch. A backend with no kernel for the op
   returns FC_ERR_UNSUPPORTED and the caller falls back to CPU; any
   other status propagates (see the file header). Backends other than
   the three compute ones have no image kernels and report
   FC_ERR_UNSUPPORTED here. */
static fc_status_t fc_accel_resize_backend(const fc_image_t *src, uint32_t width,
                                           uint32_t height, fc_resize_filter_t filter,
                                           fc_device_backend_t requested, fc_image_t **out)
{
    switch (requested) {
    case FC_DEVICE_VULKAN:
        return fc_gpu_vulkan_resize(src, width, height, filter, out);
    case FC_DEVICE_METAL:
        return fc_gpu_metal_resize(src, width, height, filter, out);
    case FC_DEVICE_D3D12:
        return fc_gpu_d3d12_resize(src, width, height, filter, out);
    case FC_DEVICE_CPU:
    case FC_DEVICE_VAAPI:
    case FC_DEVICE_D3D11VA:
    case FC_DEVICE_VIDEOTOOLBOX:
    case FC_DEVICE_MEDIACODEC:
    default:
        return FC_ERR_UNSUPPORTED;
    }
}

static fc_status_t fc_accel_box_blur_backend(const fc_image_t *src, uint32_t radius,
                                             fc_device_backend_t requested, fc_image_t **out)
{
    switch (requested) {
    case FC_DEVICE_VULKAN:
        return fc_gpu_vulkan_box_blur(src, radius, out);
    case FC_DEVICE_METAL:
        return fc_gpu_metal_box_blur(src, radius, out);
    case FC_DEVICE_D3D12:
        return fc_gpu_d3d12_box_blur(src, radius, out);
    case FC_DEVICE_CPU:
    case FC_DEVICE_VAAPI:
    case FC_DEVICE_D3D11VA:
    case FC_DEVICE_VIDEOTOOLBOX:
    case FC_DEVICE_MEDIACODEC:
    default:
        return FC_ERR_UNSUPPORTED;
    }
}

fc_status_t fc_accel_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                            fc_resize_filter_t filter, fc_device_backend_t requested,
                            fc_image_t **out, fc_device_backend_t *backend_used)
{
    fc_status_t status;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

    if (requested != FC_DEVICE_CPU && fc_accel_backend_has_compute(requested)) {
        status = fc_accel_resize_backend(src, width, height, filter, requested, out);
        if (status == FC_OK) {
            if (backend_used != NULL) {
                *backend_used = requested;
            }
            return FC_OK;
        }
        if (status != FC_ERR_UNSUPPORTED) {
            *out = NULL;
            return status;
        }
        /* FC_ERR_UNSUPPORTED: no kernel for this backend/op. Fall
           through to the CPU path; fallback is the contract, not an
           error to the caller. */
        *out = NULL;
    }

    status = fc_accel_resize_cpu(src, width, height, filter, out);
    if (status == FC_OK) {
        if (backend_used != NULL) {
            *backend_used = FC_DEVICE_CPU;
        }
    } else {
        *out = NULL;
    }
    return status;
}

fc_status_t fc_accel_box_blur(const fc_image_t *src, uint32_t radius,
                              fc_device_backend_t requested, fc_image_t **out,
                              fc_device_backend_t *backend_used)
{
    fc_status_t status;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

    if (requested != FC_DEVICE_CPU && fc_accel_backend_has_compute(requested)) {
        status = fc_accel_box_blur_backend(src, radius, requested, out);
        if (status == FC_OK) {
            if (backend_used != NULL) {
                *backend_used = requested;
            }
            return FC_OK;
        }
        if (status != FC_ERR_UNSUPPORTED) {
            *out = NULL;
            return status;
        }
        /* FC_ERR_UNSUPPORTED: fall through to CPU (see fc_accel_resize). */
        *out = NULL;
    }

    status = fc_accel_box_blur_cpu(src, radius, out);
    if (status == FC_OK) {
        if (backend_used != NULL) {
            *backend_used = FC_DEVICE_CPU;
        }
    } else {
        *out = NULL;
    }
    return status;
}
