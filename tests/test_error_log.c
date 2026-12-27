#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_log.h"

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
