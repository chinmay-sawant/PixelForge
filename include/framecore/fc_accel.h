#pragma once
#include <stdint.h>
#include "fc_device.h"
#include "fc_error.h"
#include "fc_image.h"
#include "fc_transform.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Hardware-accelerated image resize. When the requested backend is
   unavailable or has no kernel for this op, the CPU implementation is
   used and *backend_used reports FC_DEVICE_CPU. Results from any
   backend must match the CPU result within a small tolerance
   (documented per op); CPU fallback is always bitwise the plain API.

   backend_used may be NULL, in which case it is ignored. On error,
   *out is NULL (when out is non-NULL) and *backend_used is left
   unchanged; the returned status is the same as the plain API
   (fc_image_resize) returns for the same arguments. */

/* Resize src to width x height using filter.
   Tolerance contract: on the CPU fallback path the result is bitwise
   identical to fc_image_resize. A future accelerated kernel must
   produce a result within +-2 per channel of the CPU result. */
fc_status_t fc_accel_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                            fc_resize_filter_t filter, fc_device_backend_t requested,
                            fc_image_t **out, fc_device_backend_t *backend_used);

/* Box-blur src with the given radius.
   Tolerance contract: on the CPU fallback path the result is bitwise
   identical to fc_image_box_blur. A future accelerated kernel must
   produce a result within +-2 per channel of the CPU result. */
fc_status_t fc_accel_box_blur(const fc_image_t *src, uint32_t radius,
                              fc_device_backend_t requested, fc_image_t **out,
                              fc_device_backend_t *backend_used);

#ifdef __cplusplus
}
#endif
