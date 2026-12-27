#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

fc_status_t fc_checked_add_size(size_t a, size_t b, size_t *out);
fc_status_t fc_checked_mul_size(size_t a, size_t b, size_t *out);
fc_status_t fc_checked_mul_size3(size_t a, size_t b, size_t c, size_t *out);
fc_status_t fc_checked_add_u32(uint32_t a, uint32_t b, uint32_t *out);
fc_status_t fc_checked_mul_u32(uint32_t a, uint32_t b, uint32_t *out);
fc_status_t fc_checked_align_up(size_t value, size_t alignment, size_t *out);
int fc_is_power_of_two_size(size_t v);

#ifdef __cplusplus
}
#endif
