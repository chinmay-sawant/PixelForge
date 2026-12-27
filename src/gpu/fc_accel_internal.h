#pragma once
/* Internal accelerated-kernel entry points. Every backend file must
   provide all of its symbols on every platform (stubs returning
   FC_ERR_UNSUPPORTED where the platform/SDK is unavailable) so callers
   never need weak symbols. Not installed. */
#include <stddef.h>
#include <stdint.h>
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_transform.h"

fc_status_t fc_gpu_vulkan_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                                 fc_resize_filter_t filter, fc_image_t **out);
fc_status_t fc_gpu_vulkan_box_blur(const fc_image_t *src, uint32_t radius,
                                   fc_image_t **out);
fc_status_t fc_gpu_metal_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                                fc_resize_filter_t filter, fc_image_t **out);
fc_status_t fc_gpu_metal_box_blur(const fc_image_t *src, uint32_t radius,
                                  fc_image_t **out);
fc_status_t fc_gpu_d3d12_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                                fc_resize_filter_t filter, fc_image_t **out);
fc_status_t fc_gpu_d3d12_box_blur(const fc_image_t *src, uint32_t radius,
                                  fc_image_t **out);

/* Hardware video decode entry points (single frame, codec bitstream in). */
fc_status_t fc_gpu_vaapi_decode_frame(const uint8_t *data, size_t len,
                                      const uint8_t *codec_private, size_t cp_len,
                                      fc_image_t **out);
fc_status_t fc_gpu_d3d11va_decode_frame(const uint8_t *data, size_t len,
                                        const uint8_t *codec_private, size_t cp_len,
                                        fc_image_t **out);
fc_status_t fc_gpu_videotoolbox_decode_frame(const uint8_t *data, size_t len,
                                             const uint8_t *codec_private,
                                             size_t cp_len, fc_image_t **out);
fc_status_t fc_gpu_mediacodec_decode_frame(const uint8_t *data, size_t len,
                                           const uint8_t *codec_private, size_t cp_len,
                                           fc_image_t **out);
