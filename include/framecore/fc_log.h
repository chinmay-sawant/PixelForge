#pragma once
#include <stdio.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FC_LOG_TRACE = 0,
    FC_LOG_DEBUG = 1,
    FC_LOG_INFO = 2,
    FC_LOG_WARN = 3,
    FC_LOG_ERROR = 4,
    FC_LOG_NONE = 5
} fc_log_level_t;

void fc_log_set_level(fc_log_level_t level);
fc_log_level_t fc_log_get_level(void);
void fc_log_set_file(FILE *file); /* NULL restores stderr */
#if defined(__clang__) || defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
void fc_log_write(fc_log_level_t level, const char *tag, const char *fmt, ...);

#define FC_LOG_TRACE_MSG(tag, ...) fc_log_write(FC_LOG_TRACE, (tag), __VA_ARGS__)
#define FC_LOG_DEBUG_MSG(tag, ...) fc_log_write(FC_LOG_DEBUG, (tag), __VA_ARGS__)
#define FC_LOG_INFO_MSG(tag, ...) fc_log_write(FC_LOG_INFO, (tag), __VA_ARGS__)
#define FC_LOG_WARN_MSG(tag, ...) fc_log_write(FC_LOG_WARN, (tag), __VA_ARGS__)
#define FC_LOG_ERROR_MSG(tag, ...) fc_log_write(FC_LOG_ERROR, (tag), __VA_ARGS__)

#ifdef __cplusplus
}
#endif
