#if !defined(_WIN32)
/* Standard feature test macro. The underscore name is reserved by design. */
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _POSIX_C_SOURCE 199506L
#endif

#include "framecore/fc_log.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

/* Both globals are _Atomic and accessed only with relaxed loads/stores, so
 * concurrent fc_log_set_level()/fc_log_get_level()/fc_log_set_file() calls
 * racing fc_log_write() are not data races, and a write call observes a
 * single snapshot of each. fc_log_write() loads the level once for its
 * filter check and the file pointer once, then locks that FILE (flockfile
 * on POSIX, _lock_file on Windows) for the whole line.
 *
 * Residual lifetime contract (caller's responsibility): atomicity of the
 * FILE* removes the data race on the pointer itself, but there is no
 * reference counting. The caller must not fclose() (or otherwise destroy
 * or reuse) a FILE while another thread may still load it in
 * fc_log_write(); restore stderr or another live FILE with
 * fc_log_set_file() and make sure concurrent writers have drained before
 * closing the old FILE. */
static _Atomic int fc_log_current_level = FC_LOG_INFO;
static _Atomic(FILE *) fc_log_current_file = NULL; /* NULL means stderr. */

static const char *fc_log_level_str(fc_log_level_t level)
{
    switch (level) {
    case FC_LOG_TRACE:
        return "TRACE";
    case FC_LOG_DEBUG:
        return "DEBUG";
    case FC_LOG_INFO:
        return "INFO";
    case FC_LOG_WARN:
        return "WARN";
    case FC_LOG_ERROR:
        return "ERROR";
    case FC_LOG_NONE:
        return "NONE";
    default:
        return "UNKNOWN";
    }
}

void fc_log_set_level(fc_log_level_t level)
{
    atomic_store_explicit(&fc_log_current_level, (int)level, memory_order_relaxed);
}

fc_log_level_t fc_log_get_level(void)
{
    return (fc_log_level_t)atomic_load_explicit(&fc_log_current_level, memory_order_relaxed);
}

void fc_log_set_file(FILE *file)
{
    atomic_store_explicit(&fc_log_current_file, file, memory_order_relaxed);
}

void fc_log_write(fc_log_level_t level, const char *tag, const char *fmt, ...)
{
    if (fmt == NULL) {
        return;
    }
    if (level < FC_LOG_TRACE || level > FC_LOG_ERROR) {
        return;
    }
    const int current_level =
        atomic_load_explicit(&fc_log_current_level, memory_order_relaxed);
    if (current_level == (int)FC_LOG_NONE) {
        return;
    }
    if ((int)level < current_level) {
        return;
    }

    const char *effective_tag = (tag != NULL) ? tag : "framecore";
    FILE *current_file = atomic_load_explicit(&fc_log_current_file, memory_order_relaxed);
    FILE *out = (current_file != NULL) ? current_file : stderr;
    if (out == NULL) {
        return;
    }

    va_list args;
    va_start(args, fmt);
#if defined(_WIN32)
    /* _lock_file/_unlock_file are MSVCRT <stdio.h> functions (also declared
     * by mingw-w64's stdio.h); they serialize the whole line on Windows the
     * way flockfile does on POSIX. */
    _lock_file(out);
    (void)fputs(fc_log_level_str(level), out);
    (void)fputs(" [", out);
    (void)fputs(effective_tag, out);
    (void)fputs("] ", out);
    /* va_start above initializes args. The valist checker loses that
       state in multi-file tidy runs and reports a false positive. */
    // NOLINTNEXTLINE(clang-analyzer-valist.Uninitialized)
    (void)vfprintf(out, fmt, args);
    (void)fputc('\n', out);
    (void)fflush(out);
    _unlock_file(out);
#else
    flockfile(out);
    (void)fputs(fc_log_level_str(level), out);
    (void)fputs(" [", out);
    (void)fputs(effective_tag, out);
    (void)fputs("] ", out);
    /* va_start above initializes args. The valist checker loses that
       state in multi-file tidy runs and reports a false positive. */
    // NOLINTNEXTLINE(clang-analyzer-valist.Uninitialized)
    (void)vfprintf(out, fmt, args);
    (void)fputc('\n', out);
    (void)fflush(out);
    funlockfile(out);
#endif
    va_end(args);
}
