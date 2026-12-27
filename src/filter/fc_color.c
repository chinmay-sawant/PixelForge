#include "framecore/fc_color.h"
#include "framecore/fc_image.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

static float clamp_unit(float v)
{
    if (!(v >= 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

static uint8_t clamp_round(float v)
{
    if (isnan((double)v)) {
        return 0u;
    }
    if (v <= 0.0f) {
        return 0u;
    }
    if (v >= 255.0f) {
        return 255u;
    }
    return (uint8_t)floorf(v + 0.5f);
}

void fc_rgb_to_hsv(uint8_t r, uint8_t g, uint8_t b, fc_hsv_t *out)
{
    if (out == NULL) {
        return;
    }
    float rf = (float)r / 255.0f;
    float gf = (float)g / 255.0f;
    float bf = (float)b / 255.0f;

    float maxv = rf;
    if (gf > maxv) {
        maxv = gf;
    }
    if (bf > maxv) {
        maxv = bf;
    }
    float minv = rf;
    if (gf < minv) {
        minv = gf;
    }
    if (bf < minv) {
        minv = bf;
    }
    float delta = maxv - minv;

    out->v = maxv;
    out->s = (maxv == 0.0f) ? 0.0f : delta / maxv;

    if (delta == 0.0f) {
        out->h = 0.0f;
    } else if (maxv == rf) {
        float h = 60.0f * fmodf((gf - bf) / delta, 6.0f);
        if (h < 0.0f) {
            h += 360.0f;
        }
        out->h = h;
    } else if (maxv == gf) {
        out->h = 60.0f * (((bf - rf) / delta) + 2.0f);
    } else {
        out->h = 60.0f * (((rf - gf) / delta) + 4.0f);
    }
}

void fc_hsv_to_rgb(const fc_hsv_t *in, fc_pixel_t *out)
{
    if (in == NULL || out == NULL) {
        return;
    }
    float h = fmodf(in->h, 360.0f);
    if (isnan((double)h)) {
        h = 0.0f;
    }
    if (h < 0.0f) {
        h += 360.0f;
    }
    float s = clamp_unit(in->s);
    float v = clamp_unit(in->v);

    float c = v * s;
    float hp = h / 60.0f;
    float x = c * (1.0f - fabsf(fmodf(hp, 2.0f) - 1.0f));
    float m = v - c;

    float rf = 0.0f;
    float gf = 0.0f;
    float bf = 0.0f;
    if (hp < 1.0f) {
        rf = c;
        gf = x;
    } else if (hp < 2.0f) {
        rf = x;
        gf = c;
    } else if (hp < 3.0f) {
        gf = c;
        bf = x;
    } else if (hp < 4.0f) {
        gf = x;
        bf = c;
    } else if (hp < 5.0f) {
        rf = x;
        bf = c;
    } else {
        rf = c;
        bf = x;
    }

    out->r = clamp_round((rf + m) * 255.0f);
    out->g = clamp_round((gf + m) * 255.0f);
    out->b = clamp_round((bf + m) * 255.0f);
    out->a = 255u;
}

void fc_rgb_to_yuv(uint8_t r, uint8_t g, uint8_t b, fc_yuv_t *out)
{
    if (out == NULL) {
        return;
    }
    float rf = (float)r;
    float gf = (float)g;
    float bf = (float)b;
    out->y = 0.299f * rf + 0.587f * gf + 0.114f * bf;
    out->u = 128.0f - 0.168736f * rf - 0.331264f * gf + 0.5f * bf;
    out->v = 128.0f + 0.5f * rf - 0.418688f * gf - 0.081312f * bf;
}

void fc_yuv_to_rgb(const fc_yuv_t *in, fc_pixel_t *out)
{
    if (in == NULL || out == NULL) {
        return;
    }
    float y = in->y;
    float cb = in->u - 128.0f;
    float cr = in->v - 128.0f;
    float rf = y + 1.402f * cr;
    float gf = y - 0.344136f * cb - 0.714136f * cr;
    float bf = y + 1.772f * cb;
    out->r = clamp_round(rf);
    out->g = clamp_round(gf);
    out->b = clamp_round(bf);
    out->a = 255u;
}
