#include "framecore/fc_image.h"
#include "framecore/fc_video.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Every container parser must prefix-check its magic and fail cleanly on
 * random input: no crash, no leak (any produced image/container is
 * destroyed here). Errors are ignored; only crashes/leaks are bugs. */
static void run_corpus(const uint8_t *data, size_t len)
{
    fc_video_info_t info;
    fc_container_t *container = NULL;
    fc_image_t *image = NULL;
    uint32_t i;
    uint32_t video_index = 0;
    int have_video = 0;
    int64_t duration_us = -1;

    if (data == NULL && len > 0) {
        return;
    }

    memset(&info, 0, sizeof(info));
    (void)fc_video_probe(data, len, &info);

    if (fc_container_open(data, len, &container) != FC_OK) {
        fc_container_close(container);
        return;
    }

    memset(&info, 0, sizeof(info));
    if (fc_container_info(container, &info) != FC_OK) {
        fc_container_close(container);
        return;
    }

    /* Allocation-lean: extract attempts are capped to the first video
     * stream only, addressed by its overall stream index. */
    for (i = 0; i < info.stream_count && i < FC_VIDEO_MAX_STREAMS; i++) {
        if (info.streams[i].is_audio == 0) {
            video_index = i;
            have_video = 1;
            if (info.streams[i].duration_us > duration_us) {
                duration_us = info.streams[i].duration_us;
            }
            break;
        }
    }
    if (!have_video) {
        fc_container_close(container);
        return;
    }
    if (info.duration_us > duration_us) {
        duration_us = info.duration_us;
    }

    (void)fc_container_extract_frame(container, video_index, 0, &image);
    fc_image_destroy(image);
    image = NULL;

    if (duration_us > 0) {
        (void)fc_container_extract_frame(container, video_index,
                                         duration_us / 2, &image);
        fc_image_destroy(image);
        image = NULL;
    }

    (void)fc_video_extract_thumbnail(container, video_index, 0, 16, 16, &image);
    fc_image_destroy(image);
    image = NULL;

    fc_container_close(container);
}

#ifdef FC_FUZZ_STANDALONE

static int read_stream(FILE *stream, uint8_t **out, size_t *out_len)
{
    size_t cap = 8192;
    size_t len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (buf == NULL) {
        return -1;
    }
    for (;;) {
        if (len == cap) {
            size_t new_cap = cap * 2u;
            uint8_t *new_buf = (uint8_t *)realloc(buf, new_cap);
            if (new_buf == NULL) {
                free(buf);
                return -1;
            }
            buf = new_buf;
            cap = new_cap;
        }
        size_t n = fread(buf + len, 1, cap - len, stream);
        len += n;
        if (n == 0) {
            if (ferror(stream)) {
                free(buf);
                return -1;
            }
            break;
        }
    }
    *out = buf;
    *out_len = len;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "usage: %s [file]\n", argc > 0 ? argv[0] : "fuzz_video");
        return 2;
    }

    FILE *stream = stdin;
    if (argc == 2) {
        stream = fopen(argv[1], "rb");
        if (stream == NULL) {
            fprintf(stderr, "fuzz_video: cannot open '%s'\n", argv[1]);
            return 1;
        }
    }

    uint8_t *data = NULL;
    size_t len = 0;
    int rc = read_stream(stream, &data, &len);
    if (stream != stdin) {
        (void)fclose(stream);
    }
    if (rc != 0) {
        fprintf(stderr, "fuzz_video: failed to read input\n");
        return 1;
    }

    run_corpus(data, len);
    free(data);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0) {
        return 0;
    }
    run_corpus(data, size);
    return 0;
}

#endif
