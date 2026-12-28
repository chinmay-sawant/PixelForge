#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_avi.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_thread.h"
#include "../src/video/fc_container_internal.h"

static int g_failures = 0;

static void check(int cond, const char *name)
{
    if (cond) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        g_failures += 1;
    }
}

static int abs_diff(int a, int b)
{
    int d = a - b;
    return (d < 0) ? -d : d;
}

static uint8_t *read_file(const char *path, size_t *len_out)
{
    FILE *fp = fopen(path, "rb");
    uint8_t *buf;
    long sz;
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0L, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    sz = ftell(fp);
    if (sz < 0 || fseek(fp, 0L, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    buf = (uint8_t *)malloc(sz > 0 ? (size_t)sz : 1u);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *len_out = (size_t)sz;
    return buf;
}

static void fill_pattern(fc_image_t *img, int variant)
{
    uint32_t x;
    uint32_t y;
    uint32_t w = img->width;
    uint32_t h = img->height;
    uint32_t denom = (w > 1u && h > 1u) ? ((w - 1u) * (h - 1u)) : 1u;
    for (y = 0; y < h; ++y) {
        for (x = 0; x < w; ++x) {
            fc_pixel_t px;
            px.a = 255;
            if (variant == 0) {
                px.r = (uint8_t)((x * 255u) / ((w > 1u) ? (w - 1u) : 1u));
                px.g = (uint8_t)((y * 255u) / ((h > 1u) ? (h - 1u) : 1u));
                px.b = (uint8_t)((((w + h) > 2u) ? (((x + y) * 255u) / (w + h - 2u)) : 0u));
            } else if (variant == 1) {
                px.r = 40u;
                px.g = (uint8_t)((((x + y) * 255u) / ((w + h > 2u) ? (w + h - 2u) : 1u)) / 2u + 100u);
                px.b = (uint8_t)(200u - (x * 120u) / ((w > 1u) ? (w - 1u) : 1u));
            } else {
                px.r = (uint8_t)(220u - (y * 150u) / ((h > 1u) ? (h - 1u) : 1u));
                px.g = (uint8_t)(30u + (x * 180u) / ((w > 1u) ? (w - 1u) : 1u));
                px.b = (uint8_t)((x * y * 255u) / denom);
            }
            (void)fc_image_set_pixel(img, x, y, px);
        }
    }
}

static int max_channel_err(const fc_image_t *src, const fc_image_t *dec)
{
    int max_err = 0;
    uint32_t x;
    uint32_t y;
    if (dec->width != src->width || dec->height != src->height) {
        return 1000000;
    }
    for (y = 0; y < src->height; ++y) {
        for (x = 0; x < src->width; ++x) {
            fc_pixel_t a;
            fc_pixel_t b;
            int e0;
            int e1;
            int e2;
            if (fc_image_get_pixel(src, x, y, &a) != FC_OK ||
                fc_image_get_pixel(dec, x, y, &b) != FC_OK) {
                return 1000000;
            }
            e0 = abs_diff((int)a.r, (int)b.r);
            e1 = abs_diff((int)a.g, (int)b.g);
            e2 = abs_diff((int)a.b, (int)b.b);
            if (e0 > max_err) {
                max_err = e0;
            }
            if (e1 > max_err) {
                max_err = e1;
            }
            if (e2 > max_err) {
                max_err = e2;
            }
        }
    }
    return max_err;
}

/* --- Minimal AVI builder for timestamp-saturation regression cases. --- */

static void put_u32le_at(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static fc_status_t append_avi_chunk(fc_buffer_t *out, const char *id, const uint8_t *payload,
                                    size_t len)
{
    fc_status_t st = fc_buffer_append(out, id, 4u);
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(out, (uint32_t)len);
    }
    if (st == FC_OK && len > 0u) {
        st = fc_buffer_append(out, payload, len);
    }
    if (st == FC_OK && (len & 1u) != 0u) {
        st = fc_buffer_append_u8(out, 0u);
    }
    return st;
}

static fc_status_t append_avi_list(fc_buffer_t *out, const char *type, const uint8_t *payload,
                                   size_t len)
{
    fc_buffer_t tmp;
    fc_status_t st = FC_OK;
    fc_buffer_init(&tmp);
    st = fc_buffer_append(&tmp, type, 4u);
    if (st == FC_OK) {
        st = fc_buffer_append(&tmp, payload, len);
    }
    if (st == FC_OK) {
        st = append_avi_chunk(out, "LIST", tmp.data, tmp.len);
    }
    fc_buffer_free(&tmp);
    return st;
}

static fc_status_t build_avi_timestamp_file(fc_buffer_t *out, uint32_t scale, uint32_t rate,
                                            uint32_t start, uint32_t length, uint32_t micro)
{
    uint8_t avih[56] = {0};
    uint8_t strh[56] = {0};
    uint8_t strf[40] = {0};
    static const uint8_t sample_bytes[4] = {1u, 2u, 3u, 4u};
    fc_buffer_t body;
    fc_buffer_t inner;
    fc_status_t st = FC_OK;

    put_u32le_at(avih + 0u, micro);
    put_u32le_at(avih + 16u, 1u);
    put_u32le_at(avih + 32u, 64u);
    put_u32le_at(avih + 36u, 48u);
    memcpy(strh + 0u, "vids", 4u);
    memcpy(strh + 4u, "MJPG", 4u);
    put_u32le_at(strh + 20u, scale);
    put_u32le_at(strh + 24u, rate);
    put_u32le_at(strh + 28u, start);
    put_u32le_at(strh + 32u, length);
    put_u32le_at(strf + 0u, 40u);
    put_u32le_at(strf + 4u, 64u);
    put_u32le_at(strf + 8u, 48u);
    memcpy(strf + 16u, "MJPG", 4u);

    fc_buffer_init(&body);
    fc_buffer_init(&inner);

    /* strl */
    st = append_avi_chunk(&inner, "strh", strh, sizeof(strh));
    if (st == FC_OK) {
        st = append_avi_chunk(&inner, "strf", strf, sizeof(strf));
    }
    {
        fc_buffer_t strl_list;
        fc_buffer_init(&strl_list);
        if (st == FC_OK) {
            st = append_avi_list(&strl_list, "strl", inner.data, inner.len);
        }
        fc_buffer_reset(&inner);
        if (st == FC_OK) {
            st = append_avi_chunk(&inner, "avih", avih, sizeof(avih));
        }
        if (st == FC_OK) {
            st = fc_buffer_append(&inner, strl_list.data, strl_list.len);
        }
        if (st == FC_OK) {
            st = fc_buffer_append(&body, "AVI ", 4u);
        }
        if (st == FC_OK) {
            st = append_avi_list(&body, "hdrl", inner.data, inner.len);
        }
        fc_buffer_free(&strl_list);
    }
    /* movi with one 00dc sample */
    fc_buffer_reset(&inner);
    if (st == FC_OK) {
        st = append_avi_chunk(&inner, "00dc", sample_bytes, sizeof(sample_bytes));
    }
    if (st == FC_OK) {
        st = append_avi_list(&body, "movi", inner.data, inner.len);
    }
    if (st == FC_OK) {
        st = fc_buffer_append(out, "RIFF", 4u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(out, (uint32_t)body.len);
    }
    if (st == FC_OK) {
        st = fc_buffer_append(out, body.data, body.len);
    }
    fc_buffer_free(&inner);
    fc_buffer_free(&body);
    return st;
}

static void test_avi_timestamp_saturation(void)
{
    char name[256];
    fc_buffer_t file;
    fc_parsed_container_t parsed;
    fc_status_t st = FC_OK;

    /* units_to_us remainder term: scale/rate near UINT32_MAX must not
       wrap the (r*per)/den multiplication. Exact value:
       4294967290 * 4294967295 * 1e6 / 4294967291 = 4294967293999999. */
    fc_buffer_init(&file);
    st = build_avi_timestamp_file(&file, 4294967295u, 4294967291u, 0u, 4294967290u, 0u);
    check(st == FC_OK, "avi timestamp build (units)");
    memset(&parsed, 0, sizeof(parsed));
    fc_parsed_container_init(&parsed);
    st = fc_avi_parse_container(file.data, file.len, &parsed);
    snprintf(name, sizeof(name),
             "avi units_to_us remainder no wrap (st=%d dur=%lld want 4294967293999999)", (int)st,
             (long long)(st == FC_OK ? parsed.streams[0].info.duration_us : -1));
    check(st == FC_OK && parsed.streams[0].info.duration_us == 4294967293999999LL &&
              parsed.duration_us == 4294967293999999LL,
          name);
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);

    /* Duration sum: saturated last_pts (INT64_MAX) + frame duration must
       saturate instead of signed-overflowing. */
    fc_buffer_init(&file);
    st = build_avi_timestamp_file(&file, 4294967295u, 1000000u, 4294967295u, 0u, 0u);
    check(st == FC_OK, "avi timestamp build (duration saturate)");
    memset(&parsed, 0, sizeof(parsed));
    fc_parsed_container_init(&parsed);
    st = fc_avi_parse_container(file.data, file.len, &parsed);
    snprintf(name, sizeof(name),
             "avi duration saturating add (st=%d dur=%lld)", (int)st,
             (long long)(st == FC_OK ? parsed.streams[0].info.duration_us : -1));
    check(st == FC_OK && parsed.streams[0].info.duration_us == 9223372036854775807LL &&
              parsed.duration_us == 9223372036854775807LL,
          name);
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);

    /* avih_micro pts path: (start)*(micro) past INT64_MAX must saturate
       instead of wrapping to a negative value clamped to 0. */
    fc_buffer_init(&file);
    st = build_avi_timestamp_file(&file, 0u, 0u, 4000000000u, 0u, 3000000000u);
    check(st == FC_OK, "avi timestamp build (avih micro)");
    memset(&parsed, 0, sizeof(parsed));
    fc_parsed_container_init(&parsed);
    st = fc_avi_parse_container(file.data, file.len, &parsed);
    snprintf(name, sizeof(name), "avi avih_micro pts saturates (st=%d pts=%lld)", (int)st,
             (long long)((st == FC_OK && parsed.streams[0].sample_count > 0u)
                             ? parsed.streams[0].samples[0].pts_us
                             : -1));
    check(st == FC_OK && parsed.streams[0].sample_count == 1u &&
              parsed.streams[0].samples[0].pts_us == 9223372036854775807LL &&
              parsed.streams[0].info.duration_us == 9223372036854775807LL,
          name);
    fc_parsed_container_free(&parsed);
    fc_buffer_free(&file);
}

static void test_avi_huge_chunk_size(void)
{
    char name[256];
    fc_buffer_t file;
    fc_parsed_container_t parsed;
    fc_status_t st = FC_OK;
    size_t k;
    static const size_t cuts[] = {0u, 5u, 12u, 64u};

    fc_buffer_init(&file);
    st = build_avi_timestamp_file(&file, 1u, 30u, 0u, 1u, 0u);
    check(st == FC_OK && file.data != NULL && file.len > 100u,
          "avi huge-size build (baseline file)");

    memset(&parsed, 0, sizeof(parsed));
    fc_parsed_container_init(&parsed);
    st = fc_avi_parse_container(file.data, file.len, &parsed);
    snprintf(name, sizeof(name), "avi huge-size baseline parses (st=%d)", (int)st);
    check(st == FC_OK, name);
    fc_parsed_container_free(&parsed);

    /* RIFF size near UINT32_MAX in a small buffer: must be rejected
     * against the real buffer length, not truncated/narrowed. */
    put_u32le_at(file.data + 4u, 0xFFFFFFF0u);
    memset(&parsed, 0, sizeof(parsed));
    fc_parsed_container_init(&parsed);
    st = fc_avi_parse_container(file.data, file.len, &parsed);
    snprintf(name, sizeof(name),
             "avi RIFF size 0xFFFFFFF0 in small buffer -> TRUNCATED (st=%d)", (int)st);
    check(st == FC_ERR_TRUNCATED, name);
    fc_parsed_container_free(&parsed);
    put_u32le_at(file.data + 4u, (uint32_t)(file.len - 8u));

    /* Sample chunk declaring 0xFFFFFFF0 bytes inside a valid movi LIST
     * whose size covers the whole small buffer. */
    {
        uint8_t *sample = NULL;
        uint8_t *movi = NULL;
        for (k = 0; k + 4u <= file.len; k++) {
            if (memcmp(file.data + k, "00dc", 4u) == 0 && sample == NULL) {
                sample = file.data + k;
            }
            if (memcmp(file.data + k, "movi", 4u) == 0 && movi == NULL) {
                movi = file.data + k;
            }
        }
        check(sample != NULL && movi != NULL, "avi huge-size: located 00dc/movi chunks");
        if (sample != NULL && movi != NULL) {
            size_t chunk_off = (size_t)(sample - file.data);
            put_u32le_at(sample + 4u, 0xFFFFFFF0u);
            memset(&parsed, 0, sizeof(parsed));
            fc_parsed_container_init(&parsed);
            st = fc_avi_parse_container(file.data, file.len, &parsed);
            snprintf(name, sizeof(name),
                     "avi sample chunk size 0xFFFFFFF0 -> TRUNCATED (st=%d)", (int)st);
            check(st == FC_ERR_TRUNCATED, name);
            fc_parsed_container_free(&parsed);

            /* Same huge chunk header ending exactly at the buffer end:
             * shrink movi LIST and RIFF sizes to fit the truncated
             * buffer so parsing reaches the sample chunk itself. */
            put_u32le_at(movi - 4u, 12u); /* LIST size: "movi" + sample header */
            put_u32le_at(file.data + 4u, (uint32_t)(chunk_off + 8u - 8u));
            memset(&parsed, 0, sizeof(parsed));
            fc_parsed_container_init(&parsed);
            st = fc_avi_parse_container(file.data, chunk_off + 8u, &parsed);
            snprintf(name, sizeof(name),
                     "avi huge chunk header at buffer end -> TRUNCATED (st=%d)", (int)st);
            check(st == FC_ERR_TRUNCATED, name);
            fc_parsed_container_free(&parsed);
        }
    }
    fc_buffer_free(&file);

    /* Every truncation of a fresh valid file (RIFF size still declares
     * the full length) must fail cleanly. */
    fc_buffer_init(&file);
    st = build_avi_timestamp_file(&file, 1u, 30u, 0u, 1u, 0u);
    check(st == FC_OK && file.data != NULL, "avi huge-size build (truncation file)");
    for (k = 0; k < sizeof(cuts) / sizeof(cuts[0]); k++) {
        size_t cut = cuts[k] < file.len ? cuts[k] : file.len;
        memset(&parsed, 0, sizeof(parsed));
        fc_parsed_container_init(&parsed);
        st = fc_avi_parse_container(file.data, cut, &parsed);
        snprintf(name, sizeof(name), "avi truncated at %zu rejected (st=%d)", cut, (int)st);
        check(st != FC_OK, name);
        fc_parsed_container_free(&parsed);
    }
    {
        size_t cut = file.len > 0u ? file.len - 1u : 0u;
        memset(&parsed, 0, sizeof(parsed));
        fc_parsed_container_init(&parsed);
        st = fc_avi_parse_container(file.data, cut, &parsed);
        snprintf(name, sizeof(name), "avi truncated at len-1 rejected (st=%d)", (int)st);
        check(st != FC_OK, name);
        fc_parsed_container_free(&parsed);
    }
    fc_buffer_free(&file);
}

int main(void)
{
    fc_mem_stats_t base_stats;
    fc_mem_stats_t end_stats;
    char name[256];
    const char *our_path = "/tmp/fc_avi_mjpeg_roundtrip.avi";
    const char *ff_path = "/tmp/fc_avi_mjpeg_ffmpeg.avi";
    const char *bad_path = "/tmp/fc_avi_mjpeg_bad.avi";
    fc_image_t *frames[3];
    fc_image_t *small = NULL;
    fc_status_t st;
    int i;

    fc_mem_get_stats(&base_stats);
    memset(frames, 0, sizeof(frames));
    for (i = 0; i < 3; ++i) {
        st = fc_image_create(24u, 16u, FC_PIXFMT_RGB24, &frames[i]);
        if (st == FC_OK && frames[i] != NULL) {
            fill_pattern(frames[i], i);
        }
    }
    check(frames[0] != NULL && frames[1] != NULL && frames[2] != NULL,
          "created 3 source frames 24x16");

    /* --- Write roundtrip AVI at 30/1 fps. --- */
    remove(our_path);
    st = fc_avi_write_mjpeg_file(our_path, frames, 3u, 30u, 1u);
    snprintf(name, sizeof(name), "write MJPEG AVI 3 frames 30fps (st=%d)", (int)st);
    check(st == FC_OK, name);

    {
        size_t len = 0;
        uint8_t *data = read_file(our_path, &len);
        check(data != NULL && len > 100u, "read back written AVI bytes");
        if (data != NULL) {
            fc_parsed_container_t parsed;
            memset(&parsed, 0, sizeof(parsed));
            fc_parsed_container_init(&parsed);
            st = fc_avi_parse_container(data, len, &parsed);
            snprintf(name, sizeof(name), "parse written AVI (st=%d)", (int)st);
            check(st == FC_OK, name);
            if (st == FC_OK) {
                const fc_video_stream_info_t *info = &parsed.streams[0].info;
                snprintf(name, sizeof(name),
                         "stream0 MJPEG 24x16 not-audio fps=%u/%u (codec=%d w=%u h=%u)",
                         (unsigned)info->fps_num, (unsigned)info->fps_den, (int)info->codec,
                         (unsigned)info->width, (unsigned)info->height);
                check(parsed.stream_count == 1u && info->codec == FC_VIDEO_CODEC_MJPEG &&
                          info->width == 24u && info->height == 16u && info->is_audio == 0 &&
                          info->fps_num == 30u && info->fps_den == 1u,
                      name);
                snprintf(name, sizeof(name), "sample_count=3 (got %zu)",
                         parsed.streams[0].sample_count);
                check(parsed.streams[0].sample_count == 3u, name);
                for (i = 0; i < 3; ++i) {
                    fc_sample_entry_t *s = &parsed.streams[0].samples[i];
                    fc_image_t *dec = NULL;
                    int err = 1000000;
                    int64_t expect_pts = (int64_t)(i * 1000000 / 30);
                    int in_bounds = (s->size > 0u &&
                                     s->offset + (uint64_t)s->size <= (uint64_t)len);
                    snprintf(name, sizeof(name),
                             "sample %d size>0 in-bounds pts~%lld keyframe (size=%u off=%llu pts=%lld)",
                             i, (long long)expect_pts, (unsigned)s->size,
                             (unsigned long long)s->offset, (long long)s->pts_us);
                    check(in_bounds && s->is_keyframe != 0 &&
                              (s->pts_us - expect_pts) >= -2 && (s->pts_us - expect_pts) <= 2,
                          name);
                    if (in_bounds) {
                        st = fc_jpeg_decode(data + (size_t)s->offset, (size_t)s->size,
                                            &dec);
                        if (st == FC_OK && dec != NULL) {
                            err = max_channel_err(frames[i], dec);
                        }
                        snprintf(name, sizeof(name),
                                 "sample %d JPEG decode pixel max err<=10 (err=%d st=%d)", i,
                                 err, (int)st);
                        check(st == FC_OK && dec != NULL && err <= 10, name);
                    }
                    if (dec != NULL) {
                        fc_image_destroy(dec);
                    }
                }
            }
            fc_parsed_container_free(&parsed);

            /* Truncated parses must fail without crashing. */
            {
                fc_parsed_container_t tparsed;
                memset(&tparsed, 0, sizeof(tparsed));
                fc_parsed_container_init(&tparsed);
                st = fc_avi_parse_container(data, len / 2u, &tparsed);
                snprintf(name, sizeof(name), "truncated (half) AVI rejected (st=%d)", (int)st);
                check(st != FC_OK, name);
                fc_parsed_container_free(&tparsed);
                memset(&tparsed, 0, sizeof(tparsed));
                fc_parsed_container_init(&tparsed);
                st = fc_avi_parse_container(data, 5u, &tparsed);
                snprintf(name, sizeof(name), "truncated (5 bytes) AVI rejected (st=%d)",
                         (int)st);
                check(st != FC_OK, name);
                fc_parsed_container_free(&tparsed);
            }
            free(data);
        }
    }

    /* --- ffmpeg must decode our AVI (validates idx1 offsets etc.). --- */
    int have_ffmpeg = (system("command -v ffmpeg >/dev/null 2>&1") == 0);
    if (!have_ffmpeg) {
        check(1, "ffmpeg absent: ffmpeg decode checks skipped");
    }
    {
        char cmd[512];
        int rc;
        snprintf(cmd, sizeof(cmd), "ffmpeg -y -v error -i %s -f null -", our_path);
        rc = have_ffmpeg ? system(cmd) : 0;
        snprintf(name, sizeof(name), "ffmpeg decodes our AVI exit 0 (rc=%d)", rc);
        check(rc == 0, name);
    }

    /* --- ffmpeg-generated MJPEG AVI parses. --- */
    {
        char cmd[640];
        int rc;
        snprintf(cmd, sizeof(cmd),
                 "ffmpeg -y -v error -f lavfi -i testsrc=size=320x240:rate=30:duration=0.5 "
                 "-c:v mjpeg -q:v 3 %s",
                 ff_path);
        rc = have_ffmpeg ? system(cmd) : 0;
        snprintf(name, sizeof(name), "ffmpeg generated MJPEG AVI (rc=%d)", rc);
        check(rc == 0, name);
        if (rc == 0 && have_ffmpeg) {
            size_t len = 0;
            uint8_t *data = read_file(ff_path, &len);
            check(data != NULL && len > 0u, "read ffmpeg AVI bytes");
            if (data != NULL) {
                fc_parsed_container_t parsed;
                memset(&parsed, 0, sizeof(parsed));
                fc_parsed_container_init(&parsed);
                st = fc_avi_parse_container(data, len, &parsed);
                snprintf(name, sizeof(name), "parse ffmpeg MJPEG AVI (st=%d)", (int)st);
                check(st == FC_OK, name);
                if (st == FC_OK && parsed.stream_count >= 1u) {
                    const fc_video_stream_info_t *info = &parsed.streams[0].info;
                    int all_in_bounds = 1;
                    size_t k;
                    snprintf(name, sizeof(name),
                             "ffmpeg stream MJPEG 320x240 fps=%u/%u samples=%zu",
                             (unsigned)info->fps_num, (unsigned)info->fps_den,
                             parsed.streams[0].sample_count);
                    check(info->codec == FC_VIDEO_CODEC_MJPEG && info->width == 320u &&
                              info->height == 240u && info->fps_num == 30u &&
                              info->fps_den == 1u && parsed.streams[0].sample_count >= 10u,
                          name);
                    for (k = 0; k < parsed.streams[0].sample_count; ++k) {
                        fc_sample_entry_t *s = &parsed.streams[0].samples[k];
                        if (!(s->size > 0u &&
                              s->offset + (uint64_t)s->size <= (uint64_t)len)) {
                            all_in_bounds = 0;
                        }
                    }
                    check(all_in_bounds, "ffmpeg AVI samples in bounds");
                }
                fc_parsed_container_free(&parsed);
                free(data);
            }
        }
    }

    /* --- Error cases. --- */
    {
        fc_image_t *mixed[2];
        mixed[0] = frames[0];
        st = fc_image_create(8u, 8u, FC_PIXFMT_RGB24, &small);
        check(st == FC_OK && small != NULL, "created mismatched-size frame");
        if (small != NULL) {
            fill_pattern(small, 0);
        }
        mixed[1] = small;
        remove(bad_path);
        st = fc_avi_write_mjpeg_file(bad_path, mixed, 2u, 30u, 1u);
        snprintf(name, sizeof(name), "mismatched dims -> INVALID_ARG (st=%d)", (int)st);
        check(st == FC_ERR_INVALID_ARG, name);
        snprintf(name, sizeof(name), "mismatched dims leaves no file (access=%d)",
                 access(bad_path, F_OK));
        check(access(bad_path, F_OK) != 0, name);

        st = fc_avi_write_mjpeg_file(bad_path, frames, 3u, 0u, 1u);
        snprintf(name, sizeof(name), "fps_num 0 -> INVALID_ARG (st=%d)", (int)st);
        check(st == FC_ERR_INVALID_ARG, name);
        st = fc_avi_write_mjpeg_file(bad_path, frames, 3u, 30u, 0u);
        snprintf(name, sizeof(name), "fps_den 0 -> INVALID_ARG (st=%d)", (int)st);
        check(st == FC_ERR_INVALID_ARG, name);
        st = fc_avi_write_mjpeg_file(bad_path, frames, 0u, 30u, 1u);
        snprintf(name, sizeof(name), "frame_count 0 -> INVALID_ARG (st=%d)", (int)st);
        check(st == FC_ERR_INVALID_ARG, name);
        st = fc_avi_write_mjpeg_file(NULL, frames, 3u, 30u, 1u);
        snprintf(name, sizeof(name), "NULL path -> INVALID_ARG (st=%d)", (int)st);
        check(st == FC_ERR_INVALID_ARG, name);
        if (small != NULL) {
            fc_image_destroy(small);
            small = NULL;
        }
    }

    /* --- Non-reduced fps round-trips through strh scaling. --- */
    {
        size_t len = 0;
        uint8_t *data;
        st = fc_avi_write_mjpeg_file(bad_path, frames, 2u, 30000u, 1001u);
        snprintf(name, sizeof(name), "write 30000/1001 fps AVI (st=%d)", (int)st);
        check(st == FC_OK, name);
        data = read_file(bad_path, &len);
        check(data != NULL, "read 30000/1001 AVI");
        if (data != NULL) {
            fc_parsed_container_t parsed;
            memset(&parsed, 0, sizeof(parsed));
            fc_parsed_container_init(&parsed);
            st = fc_avi_parse_container(data, len, &parsed);
            snprintf(name, sizeof(name), "parse 30000/1001 AVI fps (st=%d num=%u den=%u)",
                     (int)st,
                     (unsigned)(st == FC_OK ? parsed.streams[0].info.fps_num : 0u),
                     (unsigned)(st == FC_OK ? parsed.streams[0].info.fps_den : 0u));
            check(st == FC_OK && parsed.streams[0].info.fps_num == 30000u &&
                      parsed.streams[0].info.fps_den == 1001u,
                  name);
            fc_parsed_container_free(&parsed);
            free(data);
        }
        remove(bad_path);
    }

    test_avi_timestamp_saturation();
    test_avi_huge_chunk_size();

    for (i = 0; i < 3; ++i) {
        if (frames[i] != NULL) {
            fc_image_destroy(frames[i]);
            frames[i] = NULL;
        }
    }
    remove(our_path);
    remove(ff_path);

    fc_tpool_default_shutdown();
    fc_mem_get_stats(&end_stats);
    snprintf(name, sizeof(name), "no leaked allocations (baseline live=%zu/%zu, end live=%zu/%zu)",
             base_stats.live_allocations, base_stats.live_bytes, end_stats.live_allocations,
             end_stats.live_bytes);
    check(end_stats.live_allocations == base_stats.live_allocations &&
              end_stats.live_bytes == base_stats.live_bytes,
          name);

    if (g_failures == 0) {
        printf("ALL PASS\n");
        return EXIT_SUCCESS;
    }
    printf("%d FAILURES\n", g_failures);
    return EXIT_FAILURE;
}
