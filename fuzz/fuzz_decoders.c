#include "framecore/fc_bmp.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_png.h"
#include "framecore/fc_ppm.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void run_corpus(const uint8_t *data, size_t len)
{
    fc_image_t *image = NULL;

    (void)fc_png_decode(data, len, &image);
    fc_image_destroy(image);
    image = NULL;

    (void)fc_jpeg_decode(data, len, &image);
    fc_image_destroy(image);
    image = NULL;

    (void)fc_bmp_decode(data, len, &image);
    fc_image_destroy(image);
    image = NULL;

    (void)fc_ppm_decode(data, len, &image);
    fc_image_destroy(image);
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
        fprintf(stderr, "usage: %s [file]\n", argc > 0 ? argv[0] : "fuzz_decoders");
        return 2;
    }

    FILE *stream = stdin;
    if (argc == 2) {
        stream = fopen(argv[1], "rb");
        if (stream == NULL) {
            fprintf(stderr, "fuzz_decoders: cannot open '%s'\n", argv[1]);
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
        fprintf(stderr, "fuzz_decoders: failed to read input\n");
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
