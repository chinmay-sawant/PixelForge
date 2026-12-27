#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FC_OK = 0,
    FC_ERR_INVALID_ARG = -1,
    FC_ERR_OOM = -2,
    FC_ERR_IO = -3,
    FC_ERR_INVALID_FORMAT = -4,
    FC_ERR_TRUNCATED = -5,
    FC_ERR_UNSUPPORTED = -6,
    FC_ERR_OVERFLOW = -7,
    FC_ERR_BOUNDS = -8,
    FC_ERR_NOT_FOUND = -9,
    FC_ERR_INTERNAL = -10,
    FC_ERR_CANCELED = -11
} fc_status_t;

const char *fc_status_str(fc_status_t status);

#ifdef __cplusplus
}
#endif
