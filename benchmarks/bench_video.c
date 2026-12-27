#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

/* Video decode throughput benchmark over the public API.
 *
 * Usage: bench_video <file> [iterations] [--json]
 *   iterations are full decode passes over the file (default 3);
 *   --json may appear after the input file.
 *
 * The public API exposes no sample list, only
 * fc_container_extract_frame(container, stream, timestamp_us, &frame),
 * which decodes the sample at or before the timestamp (MJPEG samples and
 * H.264 keyframes decode standalone; non-keyframe H.264 samples return
 * FC_ERR_UNSUPPORTED). This harness therefore steps timestamps by the
 * first video stream's frame duration (1/fps from fc_video_info_t,
 * falling back to 25/1 when the container reports no fps, mirroring
 * fc_video_transcode_mjpeg) and counts outcomes per step:
 *   decoded   - fc_container_extract_frame returned FC_OK
 *   skipped   - FC_ERR_UNSUPPORTED (e.g. H.264 P/B frames), stepping
 *               continues; the extract attempt is inside the timed pass
 *   failed    - any other error status
 * Timestamps use the step midpoint (i * frame_duration + half) rather
 * than the step start: frame durations and sample pts_us are truncated
 * to whole microseconds by the parsers (e.g. 33333 us at 30 fps), and a
 * step-start timestamp 1 us short of a sample's pts would re-decode the
 * previous frame. The midpoint lands inside frame i's interval either
 * way. The number of steps per pass is round(duration_us /
 * frame_duration_us) from the stream (or container) duration; with no
 * known duration the step count cannot be bounded (extract_frame
 * repeats the last sample for later timestamps), so the harness exits
 * with an error instead of looping forever.
 *
 * Timing mirrors benchmarks/bench.c: 1 untimed warmup pass, then
 * `iterations` timed passes; the reported per-pass seconds are the
 * median pass time across iterations. fps_decoded = decoded frames per
 * pass / median pass seconds (the pass wall time includes skipped
 * extract attempts, so for mostly-skipped files this is NOT a decode
 * rate comparable to a full decoder -- see docs/VIDEO_BENCH.md).
 * attempted_steps_per_sec = steps per pass / median pass seconds.
 *
 * Checksum: FNV-1a64 over each decoded frame's bytes
 * (h = 14695981039346656037, per byte {h ^= b; h *= 1099511628211;}),
 * summed over frames. "checksum" sums over all timed passes (scales
 * with iterations, like bench.c's human-mode checksum);
 * "checksum_per_pass" is one timed pass's sum (last timed pass).
 * Hashing is inside the timed passes, same as bench.c.
 *
 * Human output: '#' environment/header lines, then one
 * "video_decode decoded=... skipped_unsupported=... failed=...
 * steps=... seconds=... fps=... us_per_decoded_frame=... checksum=...
 * checksum_per_pass=..." line. JSON output (--json): JSON Lines, a
 * meta object then one result object (see docs/VIDEO_BENCH.md).
 *
 * Exit status: 0 when at least one frame decoded, 1 on setup errors or
 * zero decoded frames, 2 on usage errors.
 */
#include "framecore/fc_cpu.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BENCH_VIDEO_DEFAULT_ITERS 3L

/* Same compile-time git hash convention as benchmarks/bench.c. */
#ifdef FC_GIT_HASH
#define FC_BENCH_STR2(x) #x
#define FC_BENCH_STR(x) FC_BENCH_STR2(x)
#define BENCH_GIT_HASH FC_BENCH_STR(FC_GIT_HASH)
#else
#define BENCH_GIT_HASH "unknown (no -DFC_GIT_HASH)"
#endif

typedef struct {
    uint64_t decoded;
    uint64_t skipped_unsupported;
    uint64_t failed;
    uint64_t checksum_per_pass;
    fc_status_t first_failed_status; /* FC_OK when failed == 0 */
} pass_result_t;

static uint64_t fnv1a_bytes(const uint8_t *data, size_t len)
{
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        hash ^= (uint64_t)data[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static int64_t now_ns(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static const char *codec_name(fc_video_codec_t codec)
{
    switch (codec) {
        case FC_VIDEO_CODEC_H264: return "h264";
        case FC_VIDEO_CODEC_H265: return "h265";
        case FC_VIDEO_CODEC_VP8: return "vp8";
        case FC_VIDEO_CODEC_VP9: return "vp9";
        case FC_VIDEO_CODEC_AV1: return "av1";
        case FC_VIDEO_CODEC_MJPEG: return "mjpeg";
        case FC_VIDEO_CODEC_MPEG4: return "mpeg4";
        case FC_VIDEO_CODEC_OTHER: return "other";
        case FC_VIDEO_CODEC_UNKNOWN: return "unknown";
    }
    return "unknown";
}

/* First "model name" value from /proc/cpuinfo; "unknown" when absent.
 * Same helper as benchmarks/bench.c. */
static void read_cpu_model(char *buf, size_t len)
{
    if (len == 0) {
        return;
    }
    buf[0] = '\0';
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f != NULL) {
        char line[512];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strncmp(line, "model name", 10) == 0) {
                const char *colon = strchr(line, ':');
                if (colon != NULL) {
                    const char *value = colon + 1;
                    while (*value == ' ' || *value == '\t') {
                        value++;
                    }
                    snprintf(buf, len, "%s", value);
                    size_t n = strlen(buf);
                    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                                     buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
                        buf[--n] = '\0';
                    }
                    break;
                }
            }
        }
        fclose(f);
    }
    if (buf[0] == '\0') {
        snprintf(buf, len, "unknown");
    }
}

/* Write s as a JSON string body (no surrounding quotes) to stdout. */
static void json_write_escaped(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        switch (*p) {
            case '"': fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            default:
                if (*p < 0x20) {
                    printf("\\u%04x", (unsigned)*p);
                } else {
                    fputc((int)*p, stdout);
                }
                break;
        }
    }
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Median of n samples (sorts values in place); mean of the two middle
 * values for even n. n >= 1. */
static double median_of(double *values, long n)
{
    qsort(values, (size_t)n, sizeof(double), cmp_double);
    if (n % 2 != 0) {
        return values[n / 2];
    }
    return (values[n / 2 - 1] + values[n / 2]) / 2.0;
}

/* One full decode pass: step the timestamp by frame_duration_us across
 * steps steps and extract each frame. Decoded frames are hashed and
 * destroyed immediately. */
static void decode_pass(const fc_container_t *container, uint32_t stream_index, uint64_t steps,
                        uint64_t frame_duration_us, pass_result_t *result)
{
    memset(result, 0, sizeof(*result));
    result->first_failed_status = FC_OK;
    for (uint64_t i = 0; i < steps; i++) {
        int64_t ts_us = (int64_t)(i * frame_duration_us + frame_duration_us / 2u);
        fc_image_t *frame = NULL;
        fc_status_t status =
            fc_container_extract_frame(container, stream_index, ts_us, &frame);
        if (status == FC_OK) {
            result->decoded++;
            if (frame != NULL && frame->data != NULL) {
                result->checksum_per_pass += fnv1a_bytes(frame->data, frame->data_size);
            }
        } else if (status == FC_ERR_UNSUPPORTED) {
            result->skipped_unsupported++;
        } else {
            result->failed++;
            if (result->first_failed_status == FC_OK) {
                result->first_failed_status = status;
            }
        }
        fc_image_destroy(frame);
    }
}

static int parse_args(int argc, char **argv, const char **file_out, long *iters_out, int *json_out)
{
    const char *prog = argc > 0 ? argv[0] : "bench_video";
    *file_out = NULL;
    *iters_out = BENCH_VIDEO_DEFAULT_ITERS;
    *json_out = 0;
    int have_iters = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            *json_out = 1;
            continue;
        }
        if (*file_out == NULL) {
            *file_out = argv[i];
            continue;
        }
        if (have_iters) {
            fprintf(stderr, "usage: %s <file> [iterations] [--json]\n", prog);
            return 0;
        }
        char *end = NULL;
        long value = strtol(argv[i], &end, 10);
        if (end == argv[i] || *end != '\0' || value <= 0) {
            fprintf(stderr, "usage: %s <file> [iterations] [--json]\n", prog);
            return 0;
        }
        *iters_out = value;
        have_iters = 1;
    }
    if (*file_out == NULL) {
        fprintf(stderr, "usage: %s <file> [iterations] [--json]\n", prog);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    const char *file = NULL;
    long iters = BENCH_VIDEO_DEFAULT_ITERS;
    int json = 0;
    if (!parse_args(argc, argv, &file, &iters, &json)) {
        return 2;
    }

    char cpu_model[256];
    read_cpu_model(cpu_model, sizeof(cpu_model));
    char effective[32];
    char best[32];
    snprintf(effective, sizeof(effective), "%s",
             fc_simd_backend_name(fc_simd_current_backend()));
    snprintf(best, sizeof(best), "%s", fc_simd_backend_name(fc_simd_best_backend()));

    fc_container_t *container = NULL;
    fc_status_t status = fc_container_open_file(file, &container);
    if (status != FC_OK) {
        fprintf(stderr, "bench_video: open %s failed: %s\n", file, fc_status_str(status));
        return 1;
    }

    fc_video_info_t info;
    status = fc_container_info(container, &info);
    if (status != FC_OK) {
        fprintf(stderr, "bench_video: info %s failed: %s\n", file, fc_status_str(status));
        fc_container_close(container);
        return 1;
    }

    /* First video stream. */
    uint32_t stream_index = 0;
    int found_video = 0;
    for (uint32_t i = 0; i < info.stream_count && i < FC_VIDEO_MAX_STREAMS; i++) {
        if (info.streams[i].is_audio == 0) {
            stream_index = i;
            found_video = 1;
            break;
        }
    }
    if (!found_video) {
        fprintf(stderr, "bench_video: %s has no video stream\n", file);
        fc_container_close(container);
        return 1;
    }
    const fc_video_stream_info_t *stream = &info.streams[stream_index];

    uint32_t fps_num = stream->fps_num;
    uint32_t fps_den = stream->fps_den;
    int fps_fallback = 0;
    if (fps_num == 0u || fps_den == 0u) {
        fps_num = 25u;
        fps_den = 1u;
        fps_fallback = 1;
    }
    /* Rounded microseconds per frame: (1e6 * den + num/2) / num. */
    uint64_t frame_duration_us =
        (1000000ULL * (uint64_t)fps_den + (uint64_t)fps_num / 2u) / (uint64_t)fps_num;
    if (frame_duration_us == 0u) {
        fprintf(stderr, "bench_video: invalid fps %u/%u\n", fps_num, fps_den);
        fc_container_close(container);
        return 1;
    }

    int64_t duration_us = stream->duration_us >= 0 ? stream->duration_us : info.duration_us;
    if (duration_us < 0) {
        fprintf(stderr,
                "bench_video: %s reports no duration; timestamp stepping cannot be bounded\n",
                file);
        fc_container_close(container);
        return 1;
    }
    /* round(duration / frame_duration) without a truncating intermediate. */
    uint64_t steps =
        ((uint64_t)duration_us + frame_duration_us / 2u) / frame_duration_us;
    if (steps == 0u) {
        fprintf(stderr, "bench_video: %s duration %lld us yields zero steps\n", file,
                (long long)duration_us);
        fc_container_close(container);
        return 1;
    }

    if (json) {
        fputs("{\"type\":\"meta\",\"program\":\"fc_bench_video\",\"compiler\":\"", stdout);
        json_write_escaped(__VERSION__);
        fputs("\",\"cpu\":\"", stdout);
        json_write_escaped(cpu_model);
        fputs("\",\"git\":\"", stdout);
        json_write_escaped(BENCH_GIT_HASH);
        fputs("\",\"backend_effective\":\"", stdout);
        json_write_escaped(effective);
        fputs("\",\"file\":\"", stdout);
        json_write_escaped(file);
        printf("\",\"iterations\":%ld,\"warmup\":1}\n", iters);
    } else {
        printf("# bench_video compiler=%s\n", __VERSION__);
        printf("# cpu_model=%s\n", cpu_model);
        printf("# git=%s\n", BENCH_GIT_HASH);
        printf("# backend_effective=%s best=%s\n", effective, best);
        printf("# file=%s codec=%s width=%" PRIu32 " height=%" PRIu32 " fps=%" PRIu32 "/%" PRIu32
               "%s duration_us=%" PRId64 " steps_per_pass=%" PRIu64 "\n",
               file, codec_name(stream->codec), stream->width, stream->height, fps_num, fps_den,
               fps_fallback ? " (fallback 25/1)" : "", duration_us, steps);
        printf("# iterations=%ld warmup=1\n", iters);
        fflush(stdout);
    }

    double *pass_seconds = (double *)malloc((size_t)iters * sizeof(double));
    if (pass_seconds == NULL) {
        fprintf(stderr, "bench_video: out of memory allocating %ld pass times\n", iters);
        fc_container_close(container);
        return 1;
    }

    /* 1 untimed warmup pass (also establishes the counts reported). */
    pass_result_t warmup;
    decode_pass(container, stream_index, steps, frame_duration_us, &warmup);
    if (warmup.failed > 0) {
        fprintf(stderr, "bench_video: warmup pass: %" PRIu64 " failed steps, first: %s\n",
                warmup.failed, fc_status_str(warmup.first_failed_status));
    }

    uint64_t checksum_total = 0;
    pass_result_t last;
    memset(&last, 0, sizeof(last));
    last.first_failed_status = FC_OK;
    for (long i = 0; i < iters; i++) {
        pass_result_t pass;
        int64_t start = now_ns();
        decode_pass(container, stream_index, steps, frame_duration_us, &pass);
        pass_seconds[i] = (double)(now_ns() - start) / 1.0e9;
        checksum_total += pass.checksum_per_pass;
        last = pass;
    }

    double median_seconds = median_of(pass_seconds, iters);
    double fps_decoded = 0.0;
    double us_per_decoded = 0.0;
    if (last.decoded > 0 && median_seconds > 0.0) {
        fps_decoded = (double)last.decoded / median_seconds;
        us_per_decoded = median_seconds * 1.0e6 / (double)last.decoded;
    }
    double attempted_steps_per_sec =
        median_seconds > 0.0 ? (double)steps / median_seconds : 0.0;

    if (json) {
        fputs("{\"op\":\"video_decode\",\"codec\":\"", stdout);
        json_write_escaped(codec_name(stream->codec));
        printf("\",\"width\":%" PRIu32 ",\"height\":%" PRIu32 ",\"fps_num\":%" PRIu32
               ",\"fps_den\":%" PRIu32 ",\"duration_us\":%" PRId64
               ",\"frames_decoded\":%" PRIu64 ",\"frames_skipped_unsupported\":%" PRIu64
               ",\"frames_failed\":%" PRIu64 ",\"steps_per_pass\":%" PRIu64
               ",\"seconds_per_pass_median\":%.6f,\"fps_decoded\":%.3f"
               ",\"attempted_steps_per_sec\":%.3f,\"us_per_decoded_frame\":%.3f"
               ",\"checksum\":%" PRIu64 ",\"checksum_per_pass\":%" PRIu64
               ",\"note\":\"effective=%s (not forced); median of %ld passes; "
               "fps_decoded counts decoded frames only, skipped steps are inside the timed passes\"}\n",
               stream->width, stream->height, fps_num, fps_den, duration_us, last.decoded,
               last.skipped_unsupported, last.failed, steps, median_seconds, fps_decoded,
               attempted_steps_per_sec, us_per_decoded, checksum_total,
               last.checksum_per_pass, effective, iters);
    } else {
        printf("video_decode decoded=%" PRIu64 " skipped_unsupported=%" PRIu64
               " failed=%" PRIu64 " steps=%" PRIu64 " seconds=%.6f fps=%.3f"
               " attempted_steps_per_sec=%.3f us_per_decoded_frame=%.3f"
               " checksum=%" PRIu64 " checksum_per_pass=%" PRIu64 "\n",
               last.decoded, last.skipped_unsupported, last.failed, steps, median_seconds,
               fps_decoded, attempted_steps_per_sec, us_per_decoded, checksum_total,
               last.checksum_per_pass);
    }

    free(pass_seconds);
    fc_container_close(container);

    if (last.decoded == 0) {
        fprintf(stderr, "bench_video: no frames decoded from %s\n", file);
        return 1;
    }
    return 0;
}
