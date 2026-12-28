#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_log.h"
#include "framecore/fc_thread.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        failures++;
    }
}

static void read_all(FILE *file, char *buf, size_t buf_size)
{
    (void)fflush(file);
    (void)rewind(file);
    size_t n = fread(buf, 1, buf_size - 1, file);
    buf[n] = '\0';
}

/* ---- concurrent fc_log_write stress (races fc_log_set_level, mainly
 * exercised under ThreadSanitizer; also passes in plain builds) ---- */

#define FC_LOG_CONCURRENT_THREADS 4
#define FC_LOG_CONCURRENT_WRITES 2000
#define FC_LOG_TOGGLE_WRITERS 2
#define FC_LOG_TOGGLE_WRITES 1000

typedef struct {
    int id;
    int iterations;
} log_writer_arg_t;

static int log_writer_thread(void *arg)
{
    const log_writer_arg_t *data = (const log_writer_arg_t *)arg;
    for (int i = 0; i < data->iterations; i++) {
        fc_log_write(FC_LOG_INFO, "concurrent", "writer %d message %d", data->id, i);
    }
    return 0;
}

static int log_level_toggler_thread(void *arg)
{
    _Atomic int *stop = (_Atomic int *)arg;
    int level = FC_LOG_INFO;
    while (atomic_load_explicit(stop, memory_order_relaxed) == 0) {
        fc_log_set_level((fc_log_level_t)level);
        (void)fc_log_get_level();
        level = (level == FC_LOG_INFO) ? FC_LOG_ERROR : FC_LOG_INFO;
    }
    return 0;
}

/* Counts '\n'-terminated lines starting with prefix (never torn), up to
 * max_lines; reports whether a line contained marker, if requested. */
static long scan_log_lines(FILE *file, const char *prefix, const char *marker, long max_lines,
                           int *saw_marker, int *well_formed)
{
    char line[256];
    const size_t prefix_len = strlen(prefix);
    long lines = 0;
    int ok = 1;
    if (saw_marker != NULL) {
        *saw_marker = 0;
    }
    (void)fflush(file);
    (void)rewind(file);
    while (fgets(line, sizeof(line), file) != NULL) {
        const size_t len = strlen(line);
        lines++;
        if (lines > max_lines || strncmp(line, prefix, prefix_len) != 0 || len == 0 ||
            line[len - 1] != '\n') {
            ok = 0;
        }
        if (marker != NULL && saw_marker != NULL && strstr(line, marker) != NULL) {
            *saw_marker = 1;
        }
    }
    if (ferror(file)) {
        ok = 0;
    }
    if (well_formed != NULL) {
        *well_formed = ok;
    }
    return lines;
}

static void test_concurrent_log_writes(void)
{
    FILE *tmp = tmpfile();
    check(tmp != NULL, "concurrent log test tmpfile()");
    if (tmp == NULL) {
        return;
    }
    fc_thread_t *threads[FC_LOG_CONCURRENT_THREADS];
    log_writer_arg_t args[FC_LOG_CONCURRENT_THREADS];
    int created = 0;
    fc_log_set_file(tmp);
    fc_log_set_level(FC_LOG_INFO);
    for (int i = 0; i < FC_LOG_CONCURRENT_THREADS; i++) {
        args[i].id = i;
        args[i].iterations = FC_LOG_CONCURRENT_WRITES;
        threads[i] = NULL;
        if (fc_thread_create(&threads[i], log_writer_thread, &args[i]) == FC_OK) {
            created++;
        }
    }
    check(created == FC_LOG_CONCURRENT_THREADS, "concurrent log writer threads created");
    for (int i = 0; i < FC_LOG_CONCURRENT_THREADS; i++) {
        if (threads[i] != NULL) {
            (void)fc_thread_join(threads[i]);
            fc_thread_destroy(threads[i]);
        }
    }
    int well_formed = 0;
    const long lines = scan_log_lines(tmp, "INFO [concurrent] ", NULL,
                                      (long)FC_LOG_CONCURRENT_THREADS * FC_LOG_CONCURRENT_WRITES,
                                      NULL, &well_formed);
    check(well_formed &&
              lines == (long)FC_LOG_CONCURRENT_THREADS * FC_LOG_CONCURRENT_WRITES,
          "concurrent writers produce exactly 8000 intact INFO lines");
    fc_log_set_file(NULL);
    (void)fclose(tmp);
}

static void test_concurrent_level_toggle(void)
{
    FILE *tmp = tmpfile();
    check(tmp != NULL, "level toggle test tmpfile()");
    if (tmp == NULL) {
        return;
    }
    _Atomic int stop;
    atomic_init(&stop, 0);
    fc_thread_t *writers[FC_LOG_TOGGLE_WRITERS];
    log_writer_arg_t args[FC_LOG_TOGGLE_WRITERS];
    int created = 0;
    fc_log_set_file(tmp);
    fc_log_set_level(FC_LOG_INFO);
    for (int i = 0; i < FC_LOG_TOGGLE_WRITERS; i++) {
        args[i].id = 90 + i;
        args[i].iterations = FC_LOG_TOGGLE_WRITES;
        writers[i] = NULL;
        if (fc_thread_create(&writers[i], log_writer_thread, &args[i]) == FC_OK) {
            created++;
        }
    }
    fc_thread_t *toggler = NULL;
    const fc_status_t toggler_status =
        fc_thread_create(&toggler, log_level_toggler_thread, &stop);
    check(created == FC_LOG_TOGGLE_WRITERS && toggler_status == FC_OK && toggler != NULL,
          "level-toggle threads created");
    for (int i = 0; i < FC_LOG_TOGGLE_WRITERS; i++) {
        if (writers[i] != NULL) {
            (void)fc_thread_join(writers[i]);
            fc_thread_destroy(writers[i]);
        }
    }
    atomic_store_explicit(&stop, 1, memory_order_relaxed);
    if (toggler != NULL) {
        (void)fc_thread_join(toggler);
        fc_thread_destroy(toggler);
    }
    fc_log_set_level(FC_LOG_INFO);
    fc_log_write(FC_LOG_INFO, "concurrent", "toggle-complete-marker");
    int saw_marker = 0;
    int well_formed = 0;
    const long lines = scan_log_lines(tmp, "INFO [concurrent] ", "toggle-complete-marker",
                                      (long)FC_LOG_TOGGLE_WRITERS * FC_LOG_TOGGLE_WRITES + 1,
                                      &saw_marker, &well_formed);
    check(well_formed && saw_marker && lines >= 1,
          "level toggling during writes: file readable, intact lines, post-toggle marker written");
    fc_log_set_file(NULL);
    (void)fclose(tmp);
}

int main(void)
{
    static const fc_status_t statuses[] = {
        FC_OK,
        FC_ERR_INVALID_ARG,
        FC_ERR_OOM,
        FC_ERR_IO,
        FC_ERR_INVALID_FORMAT,
        FC_ERR_TRUNCATED,
        FC_ERR_UNSUPPORTED,
        FC_ERR_OVERFLOW,
        FC_ERR_BOUNDS,
        FC_ERR_NOT_FOUND,
        FC_ERR_INTERNAL,
    };
    const size_t status_count = sizeof(statuses) / sizeof(statuses[0]);

    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    int all_non_null = 1;
    int all_non_empty = 1;
    int all_distinct = 1;
    for (size_t i = 0; i < status_count; i++) {
        const char *s = fc_status_str(statuses[i]);
        if (s == NULL) {
            all_non_null = 0;
            continue;
        }
        if (s[0] == '\0') {
            all_non_empty = 0;
        }
        for (size_t j = i + 1; j < status_count; j++) {
            const char *other = fc_status_str(statuses[j]);
            if (other != NULL && strcmp(s, other) == 0) {
                all_distinct = 0;
            }
        }
    }
    check(all_non_null, "every fc_status_t string is non-NULL");
    check(all_non_empty, "every fc_status_t string is non-empty");
    check(all_distinct, "every fc_status_t string is distinct");

    const char *unknown_pos = fc_status_str((fc_status_t)999);
    const char *unknown_neg = fc_status_str((fc_status_t)-999);
    const char *unknown_one = fc_status_str((fc_status_t)1);
    check(unknown_pos != NULL && strcmp(unknown_pos, "unknown error") == 0,
          "unknown positive status returns \"unknown error\"");
    check(unknown_neg != NULL && strcmp(unknown_neg, "unknown error") == 0,
          "unknown negative status returns \"unknown error\"");
    check(unknown_one != NULL && strcmp(unknown_one, "unknown error") == 0,
          "status 1 returns \"unknown error\"");

    check(fc_log_get_level() == FC_LOG_INFO, "default log level is FC_LOG_INFO");

    char buf[2048];
    buf[0] = '\0';
    FILE *tmp = tmpfile();
    check(tmp != NULL, "tmpfile() for log capture");

    if (tmp != NULL) {
        fc_log_set_file(tmp);
        fc_log_set_level(FC_LOG_ERROR);
        check(fc_log_get_level() == FC_LOG_ERROR, "fc_log_set_level(FC_LOG_ERROR)");
        fc_log_write(FC_LOG_INFO, "testtag", "info-hidden-marker");
        fc_log_write(FC_LOG_ERROR, "testtag", "error-visible-marker %d", 42);
        read_all(tmp, buf, sizeof(buf));
        check(strstr(buf, "info-hidden-marker") == NULL,
              "INFO message suppressed at FC_LOG_ERROR level");
        check(strstr(buf, "ERROR [testtag] error-visible-marker 42\n") != NULL,
              "ERROR message written in \"<LEVEL> [tag] message\\n\" format");

        fc_log_set_level(FC_LOG_NONE);
        check(fc_log_get_level() == FC_LOG_NONE, "fc_log_set_level(FC_LOG_NONE)");
        fc_log_write(FC_LOG_ERROR, "testtag", "none-hidden-marker");
        read_all(tmp, buf, sizeof(buf));
        check(strstr(buf, "none-hidden-marker") == NULL, "FC_LOG_NONE suppresses an ERROR message");

        fc_log_set_level(FC_LOG_TRACE);
        fc_log_write(FC_LOG_TRACE, "testtag", "trace-visible-marker");
        read_all(tmp, buf, sizeof(buf));
        check(strstr(buf, "TRACE [testtag] trace-visible-marker\n") != NULL,
              "TRACE message written at FC_LOG_TRACE level");

        fc_log_set_level(FC_LOG_INFO);
        fc_log_write(FC_LOG_INFO, NULL, "nulltag-visible-marker");
        read_all(tmp, buf, sizeof(buf));
        check(strstr(buf, "INFO [framecore] nulltag-visible-marker\n") != NULL,
              "NULL tag defaults to \"framecore\"");

        (void)fflush(tmp);
        long before = ftell(tmp);
        fc_log_write(FC_LOG_INFO, "testtag", NULL);
        fc_log_write(FC_LOG_NONE, "testtag", "none-message-marker");
        (void)fflush(tmp);
        long after_pos = ftell(tmp);
        check(before != -1L && before == after_pos, "NULL fmt and FC_LOG_NONE message write nothing");

        fc_log_write(FC_LOG_INFO, NULL, NULL);
        fc_log_write((fc_log_level_t)999, NULL, "unknown-level-marker");
        (void)fflush(tmp);
        long after_unknown = ftell(tmp);
        check(after_unknown == after_pos, "unknown log level writes nothing and does not crash");

        (void)fclose(tmp);
    }

    fc_log_set_file(NULL);
    fc_log_set_level(FC_LOG_INFO);
    fc_log_write(FC_LOG_INFO, NULL, NULL);
    fc_log_write(FC_LOG_NONE, NULL, "suppressed-marker");
    fc_log_write((fc_log_level_t)-1, NULL, NULL);
    check(1, "NULL-safety calls survived");
    check(fc_log_get_level() == FC_LOG_INFO, "log level restored to FC_LOG_INFO");

    test_concurrent_log_writes();
    test_concurrent_level_toggle();

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    check(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    check(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
