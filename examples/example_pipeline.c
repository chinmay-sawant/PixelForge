/*
 * example_pipeline: load an image (or make a 16x16 gradient), convert to
 * grayscale, resize to 8x8 bilinear, and write the result as PNG.
 *
 * Build (from the repo root, after building the library):
 *   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
 *   cmake --build build --parallel
 *   cc -O2 -Iinclude examples/example_pipeline.c build/libframecore.a -lm -pthread -o /tmp/example_pipeline
 * Run:
 *   /tmp/example_pipeline [input.ppm [output.png]]
 * With no arguments it writes out.png in the current directory.
 */
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_image.h"
#include "framecore/fc_png.h"
#include "framecore/fc_ppm.h"
#include "framecore/fc_transform.h"

#include <stdint.h>
#include <stdio.h>

static fc_status_t make_synthetic(fc_image_t **out)
{
    fc_status_t status = fc_image_create(16u, 16u, FC_PIXFMT_RGB24, out);
    if (status != FC_OK) {
        return status;
    }
    for (uint32_t y = 0; y < 16u; y++) {
        for (uint32_t x = 0; x < 16u; x++) {
            fc_pixel_t p;
            p.r = (uint8_t)((x * 255u) / 15u);
            p.g = (uint8_t)((y * 255u) / 15u);
            p.b = (uint8_t)(((x + y) * 255u) / 30u);
            p.a = 255u;
            status = fc_image_set_pixel(*out, x, y, p);
            if (status != FC_OK) {
                return status;
            }
        }
    }
    return FC_OK;
}

int main(int argc, char **argv)
{
    if (argc > 3) {
        fprintf(stderr, "usage: %s [input.ppm [output.png]]\n",
                argc > 0 ? argv[0] : "example_pipeline");
        return 2;
    }
    const char *out_path = argc >= 3 ? argv[2] : "out.png";

    fc_image_t *image = NULL;
    fc_status_t status;
    if (argc >= 2) {
        status = fc_ppm_decode_file(argv[1], &image);
    } else {
        status = make_synthetic(&image);
    }
    if (status != FC_OK) {
        fprintf(stderr, "example_pipeline: load: %s\n", fc_status_str(status));
        fc_image_destroy(image);
        return 1;
    }

    fc_image_t *gray = NULL;
    status = fc_image_to_grayscale(image, &gray);
    fc_image_destroy(image);
    image = gray;
    if (status != FC_OK) {
        fprintf(stderr, "example_pipeline: grayscale: %s\n", fc_status_str(status));
        fc_image_destroy(image);
        return 1;
    }

    fc_image_t *resized = NULL;
    status = fc_image_resize(image, 8u, 8u, FC_RESIZE_BILINEAR, &resized);
    fc_image_destroy(image);
    image = resized;
    if (status != FC_OK) {
        fprintf(stderr, "example_pipeline: resize: %s\n", fc_status_str(status));
        fc_image_destroy(image);
        return 1;
    }

    status = fc_png_encode_file(image, out_path);
    fc_image_destroy(image);
    if (status != FC_OK) {
        fprintf(stderr, "example_pipeline: encode '%s': %s\n", out_path, fc_status_str(status));
        return 1;
    }

    printf("example_pipeline: wrote %s: %s\n", out_path, fc_status_str(status));
    return 0;
}
