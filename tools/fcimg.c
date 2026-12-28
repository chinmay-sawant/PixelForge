#include "framecore/fc_aac.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_audio_ops.h"
#include "framecore/fc_bmp.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_filter.h"
#include "framecore/fc_flac.h"
#include "framecore/fc_image.h"
#include "framecore/fc_jpeg.h"
#include "framecore/fc_mp3.h"
#include "framecore/fc_png.h"
#include "framecore/fc_ppm.h"
#include "framecore/fc_transform.h"
#include "framecore/fc_video.h"
#include "framecore/fc_wav.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FCIMG_JPEG_QUALITY 90
/* Keep in sync with project(VERSION ...) in CMakeLists.txt. */
#define FCIMG_VERSION "0.1.0"

static void print_usage(FILE *stream)
{
    fputs("Usage: fcimg <command> [arguments]\n"
          "       fcimg --help | -h | help\n"
          "       fcimg version\n"
          "\n"
          "Commands:\n"
          "  info <file>\n"
          "  convert <in> <out>\n"
          "  resize <in> <out> <w> <h> [nearest|bilinear|bicubic|lanczos]\n"
          "  flip-h <in> <out>\n"
          "  flip-v <in> <out>\n"
          "  rotate90 <in> <out>    clockwise\n"
          "  rotate-90 <in> <out>   counter-clockwise\n"
          "  rotate180 <in> <out>\n"
          "  grayscale <in> <out>\n"
          "  blur <in> <out> <radius>\n"
          "  gaussian <in> <out> <sigma>\n"
          "  edge <in> <out>\n"
          "  resample <in> <out.wav> <rate> [linear|sinc]\n"
          "  gain <in> <out.wav> <gain>\n"
          "  frame <in> <out.png> <timestamp_us>\n"
          "  transcode <in> <out.avi>\n"
          "  version\n"
          "  --help | -h | help\n"
          "\n"
          "resize filter defaults to bilinear when omitted.\n"
          "resample method defaults to linear when omitted.\n"
          "Output format is chosen by the output extension:\n"
          "  .png .jpg .jpeg .bmp .ppm .pgm\n"
          "Audio input (.wav .flac .mp3 .aac) is detected by magic bytes\n"
          "first, then by extension. Audio output is .wav only:\n"
          "  convert <audio-in> <out.wav>\n"
          "  resample <audio-in> <out.wav> <rate> [linear|sinc]\n"
          "  gain <audio-in> <out.wav> <gain>\n"
          "Video input is detected by magic bytes first:\n"
          "  ftyp->mp4/mov, EBML->mkv/webm, RIFF AVI->avi\n"
          "  frame <video-in> <out.png> <timestamp_us>\n"
          "  transcode <video-in> <out.avi>\n"
          "\n"
          "Exit status: 0 success, 1 runtime failure (message on stderr),\n"
          "             2 usage error (usage on stderr)\n",
          stream);
}

static int usage_error(void)
{
    print_usage(stderr);
    return 2;
}

static int fail_status(const char *what, fc_status_t status)
{
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    fprintf(stderr, "fcimg: %s: %s\n", what, fc_status_str(status));
    return 1;
}

static const char *format_name(fc_pixel_format_t format)
{
    switch (format) {
    case FC_PIXFMT_GRAY8:
        return "GRAY8";
    case FC_PIXFMT_GRAY_ALPHA8:
        return "GRAY_ALPHA8";
    case FC_PIXFMT_RGB24:
        return "RGB24";
    case FC_PIXFMT_BGR24:
        return "BGR24";
    case FC_PIXFMT_RGBA32:
        return "RGBA32";
    case FC_PIXFMT_BGRA32:
        return "BGRA32";
    case FC_PIXFMT_UNKNOWN:
    default:
        return "UNKNOWN";
    }
}

static int str_eq_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

typedef enum { FILE_FMT_PNG, FILE_FMT_JPEG, FILE_FMT_BMP, FILE_FMT_PPM } file_format_t;

static const char *path_extension(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *dot = strrchr(path, '.');
    if (dot == NULL || dot[1] == '\0' || (slash != NULL && dot < slash)) {
        return NULL;
    }
    return dot + 1;
}

static int format_from_extension(const char *path, file_format_t *out)
{
    const char *ext = path_extension(path);
    if (ext == NULL) {
        return 0;
    }
    if (str_eq_ci(ext, "png")) {
        *out = FILE_FMT_PNG;
    } else if (str_eq_ci(ext, "jpg") || str_eq_ci(ext, "jpeg")) {
        *out = FILE_FMT_JPEG;
    } else if (str_eq_ci(ext, "bmp")) {
        *out = FILE_FMT_BMP;
    } else if (str_eq_ci(ext, "ppm") || str_eq_ci(ext, "pgm")) {
        *out = FILE_FMT_PPM;
    } else {
        return 0;
    }
    return 1;
}

static fc_status_t read_entire_file(const char *path, fc_buffer_t *buf)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return FC_ERR_IO;
    }
    uint8_t chunk[8192];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), file);
        if (n > 0) {
            fc_status_t status = fc_buffer_append(buf, chunk, n);
            if (status != FC_OK) {
                (void)fclose(file);
                return status;
            }
        }
        if (n < sizeof(chunk)) {
            fc_status_t status = ferror(file) ? FC_ERR_IO : FC_OK;
            (void)fclose(file);
            return status;
        }
    }
}

static int starts_with(const uint8_t *data, size_t len, const uint8_t *sig, size_t sig_len)
{
    return len >= sig_len && memcmp(data, sig, sig_len) == 0;
}

static fc_status_t decode_by_format(file_format_t format, const uint8_t *data, size_t len,
                                    fc_image_t **out)
{
    switch (format) {
    case FILE_FMT_PNG:
        return fc_png_decode(data, len, out);
    case FILE_FMT_JPEG:
        return fc_jpeg_decode(data, len, out);
    case FILE_FMT_BMP:
        return fc_bmp_decode(data, len, out);
    case FILE_FMT_PPM:
        return fc_ppm_decode(data, len, out);
    }
    return FC_ERR_INVALID_FORMAT;
}

/* Identify format from leading bytes. The caller falls back to the
   file extension in path when this returns 0. */
static int sniff_format(const uint8_t *data, size_t len, file_format_t *out)
{
    static const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

    if (starts_with(data, len, png_sig, sizeof(png_sig))) {
        *out = FILE_FMT_PNG;
    } else if (len >= 2 && data[0] == 0xFF && data[1] == 0xD8) {
        *out = FILE_FMT_JPEG;
    } else if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        *out = FILE_FMT_BMP;
    } else if (len >= 2 && data[0] == 'P' && data[1] >= '1' && data[1] <= '6') {
        *out = FILE_FMT_PPM;
    } else {
        return 0;
    }
    return 1;
}

/* Decode from an already-read buffer; path is used only for the
   extension fallback, never opened here. */
static fc_status_t decode_image_buffer(const uint8_t *data, size_t len, const char *path,
                                       fc_image_t **out)
{
    if (len == 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    file_format_t format;
    if (sniff_format(data, len, &format) || format_from_extension(path, &format)) {
        return decode_by_format(format, data, len, out);
    }
    return FC_ERR_INVALID_FORMAT;
}

static fc_status_t decode_image_file(const char *path, fc_image_t **out)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t status = read_entire_file(path, &buf);
    if (status == FC_OK) {
        status = decode_image_buffer(buf.data, buf.len, path, out);
    }
    fc_buffer_free(&buf);
    return status;
}

/* --- Audio (separate pipeline from images) --- */

typedef enum { AUDIO_FMT_WAV, AUDIO_FMT_FLAC, AUDIO_FMT_MP3, AUDIO_FMT_AAC } audio_file_format_t;

static const char *audio_format_name(fc_audio_format_t format)
{
    switch (format) {
    case FC_AUDIO_FMT_U8:
        return "U8";
    case FC_AUDIO_FMT_S16:
        return "S16";
    case FC_AUDIO_FMT_S24:
        return "S24";
    case FC_AUDIO_FMT_S32:
        return "S32";
    case FC_AUDIO_FMT_F32:
        return "F32";
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return "UNKNOWN";
    }
}

static const char *audio_codec_name(audio_file_format_t format)
{
    switch (format) {
    case AUDIO_FMT_WAV:
        return "WAV";
    case AUDIO_FMT_FLAC:
        return "FLAC";
    case AUDIO_FMT_MP3:
        return "MP3";
    case AUDIO_FMT_AAC:
        return "AAC";
    }
    return "UNKNOWN";
}

static int sniff_audio_format(const uint8_t *data, size_t len, audio_file_format_t *out)
{
    if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WAVE", 4) == 0) {
        *out = AUDIO_FMT_WAV;
    } else if (starts_with(data, len, (const uint8_t *)"fLaC", 4)) {
        *out = AUDIO_FMT_FLAC;
    } else if (starts_with(data, len, (const uint8_t *)"ID3", 3)) {
        *out = AUDIO_FMT_MP3;
    } else if (len >= 2 && data[0] == 0xFF && (data[1] & 0xE0u) == 0xE0u) {
        /* MPEG frame sync is 11 bits (0xFFE-, layer bits nonzero for
           Layer III); ADTS sync is 12 bits (0xFFF-, layer bits 00). */
        uint32_t layer = ((uint32_t)data[1] >> 1u) & 0x3u;
        if (layer == 0u && (data[1] & 0xF0u) == 0xF0u) {
            *out = AUDIO_FMT_AAC;
        } else if (layer != 0u) {
            *out = AUDIO_FMT_MP3;
        } else {
            return 0;
        }
    } else {
        return 0;
    }
    return 1;
}

static int audio_format_from_extension(const char *path, audio_file_format_t *out)
{
    const char *ext = path_extension(path);
    if (ext == NULL) {
        return 0;
    }
    if (str_eq_ci(ext, "wav")) {
        *out = AUDIO_FMT_WAV;
    } else if (str_eq_ci(ext, "flac")) {
        *out = AUDIO_FMT_FLAC;
    } else if (str_eq_ci(ext, "mp3")) {
        *out = AUDIO_FMT_MP3;
    } else if (str_eq_ci(ext, "aac")) {
        *out = AUDIO_FMT_AAC;
    } else {
        return 0;
    }
    return 1;
}

/* Image magic wins first (existing behaviour); audio magic next, then
   audio extension. Returns 1 only for audio. */
static int detect_is_audio(const uint8_t *data, size_t len, const char *path,
                           audio_file_format_t *out)
{
    file_format_t image_format;
    if (sniff_format(data, len, &image_format)) {
        return 0;
    }
    if (sniff_audio_format(data, len, out)) {
        return 1;
    }
    if (audio_format_from_extension(path, out)) {
        return 1;
    }
    return 0;
}

/* Decode from an already-read buffer (memory variants), so callers that
   sniffed the format from the same bytes never reopen the path. */
static fc_status_t decode_audio_by_format(audio_file_format_t format, const uint8_t *data,
                                          size_t len, fc_audio_buffer_t **out)
{
    switch (format) {
    case AUDIO_FMT_WAV:
        return fc_wav_decode(data, len, out);
    case AUDIO_FMT_FLAC:
        return fc_flac_decode(data, len, out);
    case AUDIO_FMT_MP3:
        return fc_mp3_decode(data, len, out);
    case AUDIO_FMT_AAC:
        return fc_aac_decode(data, len, out);
    }
    return FC_ERR_INVALID_FORMAT;
}

static fc_status_t decode_audio_file(const char *path, fc_audio_buffer_t **out)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t status = read_entire_file(path, &buf);
    if (status == FC_OK) {
        audio_file_format_t format;
        if (buf.len == 0 || !detect_is_audio(buf.data, buf.len, path, &format)) {
            status = FC_ERR_INVALID_FORMAT;
        } else {
            status = decode_audio_by_format(format, buf.data, buf.len, out);
        }
    }
    fc_buffer_free(&buf);
    return status;
}

static void probe_audio_metadata(audio_file_format_t format, const uint8_t *data, size_t len,
                                 fc_audio_metadata_t *meta)
{
    fc_audio_info_t info;
    switch (format) {
    case AUDIO_FMT_WAV:
        (void)fc_wav_probe(data, len, &info, meta);
        break;
    case AUDIO_FMT_FLAC:
        (void)fc_flac_probe(data, len, &info, meta);
        break;
    case AUDIO_FMT_MP3:
        (void)fc_mp3_probe(data, len, &info, meta);
        break;
    case AUDIO_FMT_AAC:
        (void)fc_aac_probe(data, len, &info, meta);
        break;
    }
}

static int encode_audio_file(const fc_audio_buffer_t *audio, const char *path)
{
    const char *ext = path_extension(path);
    if (ext == NULL || !str_eq_ci(ext, "wav")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        fprintf(stderr,
                "fcimg: %s: .wav only for audio output; "
                "FLAC/MP3/AAC encoders are not implemented\n",
                path);
        return 1;
    }
    fc_status_t status = fc_wav_encode_file(audio, path);
    if (status != FC_OK) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        fprintf(stderr, "fcimg: encode '%s': %s\n", path, fc_status_str(status));
        return 1;
    }
    return 0;
}

static int encode_image_file(const fc_image_t *image, const char *path)
{
    file_format_t format;
    if (!format_from_extension(path, &format)) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        fprintf(stderr,
                "fcimg: unsupported output extension for '%s'; "
                "supported extensions: .png .jpg .jpeg .bmp .ppm .pgm\n",
                path);
        return fail_status("encode", FC_ERR_INVALID_FORMAT);
    }
    fc_status_t status;
    switch (format) {
    case FILE_FMT_PNG:
        status = fc_png_encode_file(image, path);
        break;
    case FILE_FMT_JPEG:
        status = fc_jpeg_encode_file(image, path, FCIMG_JPEG_QUALITY);
        break;
    case FILE_FMT_BMP:
        status = fc_bmp_encode_file(image, path);
        break;
    case FILE_FMT_PPM:
        status = fc_ppm_encode_file(image, path);
        break;
    default:
        status = FC_ERR_INVALID_FORMAT;
        break;
    }
    if (status != FC_OK) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        fprintf(stderr, "fcimg: encode '%s': %s\n", path, fc_status_str(status));
        return 1;
    }
    return 0;
}

/* --- Video (containers: MP4/MOV, Matroska/WebM, AVI) --- */

typedef enum { VIDEO_FMT_MP4, VIDEO_FMT_MKV, VIDEO_FMT_AVI } video_file_format_t;

static const char *video_codec_name(fc_video_codec_t codec)
{
    switch (codec) {
    case FC_VIDEO_CODEC_H264:
        return "H264";
    case FC_VIDEO_CODEC_H265:
        return "H265";
    case FC_VIDEO_CODEC_VP8:
        return "VP8";
    case FC_VIDEO_CODEC_VP9:
        return "VP9";
    case FC_VIDEO_CODEC_AV1:
        return "AV1";
    case FC_VIDEO_CODEC_MJPEG:
        return "MJPEG";
    case FC_VIDEO_CODEC_MPEG4:
        return "MPEG4";
    case FC_VIDEO_CODEC_OTHER:
        return "OTHER";
    case FC_VIDEO_CODEC_UNKNOWN:
    default:
        return "UNKNOWN";
    }
}

/* Magic-first sniffing, before any extension fallback (as for audio):
   ftyp at offset 4 -> mp4/mov, EBML magic -> mkv/webm, RIFF AVI -> avi.
   Returns 1 only for video. */
static int sniff_video_format(const uint8_t *data, size_t len, video_file_format_t *out)
{
    static const uint8_t ebml_sig[4] = {0x1A, 0x45, 0xDF, 0xA3};

    if (starts_with(data, len, ebml_sig, sizeof(ebml_sig))) {
        *out = VIDEO_FMT_MKV;
    } else if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "AVI ", 4) == 0) {
        *out = VIDEO_FMT_AVI;
    } else if (len >= 8 && memcmp(data + 4, "ftyp", 4) == 0) {
        *out = VIDEO_FMT_MP4;
    } else {
        return 0;
    }
    return 1;
}

static const char *video_container_name(video_file_format_t format)
{
    switch (format) {
    case VIDEO_FMT_MP4:
        return "mp4";
    case VIDEO_FMT_MKV:
        return "mkv";
    case VIDEO_FMT_AVI:
        return "avi";
    }
    return "unknown";
}

static int parse_i64(const char *s, int64_t *out)
{
    if (s == NULL || *s == '\0') {
        return 0;
    }
    /* Strict signed decimal: optional '-', then a digit. Rejects leading
       whitespace and '+', which strtoll would otherwise accept. */
    if (s[0] == '-') {
        if (!isdigit((unsigned char)s[1])) {
            return 0;
        }
    } else if (!isdigit((unsigned char)s[0])) {
        return 0;
    }
    errno = 0;
    char *end = NULL;
    long long value = strtoll(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0') {
        return 0;
    }
    *out = (int64_t)value;
    return 1;
}

static int cmd_frame(const char *in_path, const char *out_path, int64_t timestamp_us)
{
    const char *ext = path_extension(out_path);
    if (ext == NULL || !str_eq_ci(ext, "png")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        fprintf(stderr, "fcimg: %s: .png only for frame output\n", out_path);
        return 1;
    }
    fc_container_t *container = NULL;
    fc_status_t status = fc_container_open_file(in_path, &container);
    if (status != FC_OK) {
        return fail_status(in_path, status);
    }
    fc_video_info_t info;
    status = fc_container_info(container, &info);
    uint32_t video_index = 0;
    int have_video = 0;
    if (status == FC_OK) {
        for (uint32_t i = 0; i < info.stream_count; i++) {
            if (!info.streams[i].is_audio) {
                video_index = i;
                have_video = 1;
                break;
            }
        }
        if (!have_video && info.stream_count > 0) {
            video_index = 0;
            have_video = 1;
        }
        if (!have_video) {
            status = FC_ERR_INVALID_FORMAT;
        }
    }
    fc_image_t *image = NULL;
    if (status == FC_OK) {
        status = fc_container_extract_frame(container, video_index, timestamp_us, &image);
    }
    fc_container_close(container);
    if (status != FC_OK) {
        fc_image_destroy(image);
        return fail_status(in_path, status);
    }
    int rc = encode_image_file(image, out_path);
    fc_image_destroy(image);
    return rc;
}

static int cmd_transcode(const char *in_path, const char *out_path)
{
    const char *ext = path_extension(out_path);
    if (ext == NULL || !str_eq_ci(ext, "avi")) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        fprintf(stderr, "fcimg: %s: .avi only for transcode output\n", out_path);
        return 1;
    }
    fc_status_t status = fc_video_transcode_mjpeg(in_path, out_path, 0, 0);
    if (status != FC_OK) {
        return fail_status(in_path, status);
    }
    return 0;
}

typedef fc_status_t (*op_fn)(const fc_image_t *src, void *ctx, fc_image_t **out);

static int run_op(const char *in_path, const char *out_path, op_fn op, void *ctx)
{
    fc_image_t *src = NULL;
    fc_image_t *dst = NULL;
    fc_status_t status = decode_image_file(in_path, &src);
    if (status == FC_OK) {
        status = op(src, ctx, &dst);
    }
    int rc;
    if (status == FC_OK) {
        rc = encode_image_file(dst, out_path);
    } else {
        rc = fail_status(in_path, status);
    }
    fc_image_destroy(dst);
    fc_image_destroy(src);
    return rc;
}

static fc_status_t op_flip_h(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_flip_horizontal(src, out);
}

static fc_status_t op_flip_v(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_flip_vertical(src, out);
}

static fc_status_t op_rotate_cw(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_rotate(src, FC_ROTATE_90_CW, out);
}

static fc_status_t op_rotate_ccw(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_rotate(src, FC_ROTATE_90_CCW, out);
}

static fc_status_t op_rotate_180(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_rotate(src, FC_ROTATE_180, out);
}

static fc_status_t op_grayscale(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_to_grayscale(src, out);
}

static fc_status_t op_edge(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    (void)ctx;
    return fc_image_edge_detect(src, out);
}

typedef struct {
    uint32_t width;
    uint32_t height;
    fc_resize_filter_t filter;
} resize_params_t;

static fc_status_t op_resize(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    const resize_params_t *params = (const resize_params_t *)ctx;
    return fc_image_resize(src, params->width, params->height, params->filter, out);
}

typedef struct {
    uint32_t radius;
} blur_params_t;

static fc_status_t op_box_blur(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    const blur_params_t *params = (const blur_params_t *)ctx;
    return fc_image_box_blur(src, params->radius, out);
}

typedef struct {
    double sigma;
} gaussian_params_t;

static fc_status_t op_gaussian(const fc_image_t *src, void *ctx, fc_image_t **out)
{
    const gaussian_params_t *params = (const gaussian_params_t *)ctx;
    return fc_image_gaussian_blur(src, params->sigma, out);
}

static int parse_u32(const char *s, uint32_t *out)
{
    if (s == NULL || *s == '\0') {
        return 0;
    }
    /* First char must be a digit: rejects leading whitespace and '+/-',
       which strtoul would accept (negatives wrap). */
    if (!isdigit((unsigned char)s[0])) {
        return 0;
    }
    errno = 0;
    char *end = NULL;
    unsigned long value = strtoul(s, &end, 10);
    if (errno == ERANGE || end == s || *end != '\0' || value > (unsigned long)UINT32_MAX) {
        return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

static int parse_positive_double(const char *s, double *out)
{
    if (s == NULL || *s == '\0') {
        return 0;
    }
    /* Strict decimal start: digit or '.'+digit. Rejects leading
       whitespace/sign, and the "inf"/"nan" spellings strtod accepts;
       hex floats ("0x...") are rejected explicitly. */
    if (!isdigit((unsigned char)s[0]) &&
        !(s[0] == '.' && isdigit((unsigned char)s[1]))) {
        return 0;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        return 0;
    }
    errno = 0;
    char *end = NULL;
    double value = strtod(s, &end);
    if (errno == ERANGE || end == s || *end != '\0' || !isfinite(value) || !(value > 0.0) ||
        value > 1e9) {
        return 0;
    }
    *out = value;
    return 1;
}

static int parse_resize_filter(const char *s, fc_resize_filter_t *out)
{
    if (str_eq_ci(s, "nearest")) {
        *out = FC_RESIZE_NEAREST;
    } else if (str_eq_ci(s, "bilinear")) {
        *out = FC_RESIZE_BILINEAR;
    } else if (str_eq_ci(s, "bicubic")) {
        *out = FC_RESIZE_BICUBIC;
    } else if (str_eq_ci(s, "lanczos")) {
        *out = FC_RESIZE_LANCZOS;
    } else {
        return 0;
    }
    return 1;
}

static int parse_gain(const char *s, float *out)
{
    if (s == NULL || *s == '\0') {
        return 0;
    }
    /* Strict decimal start (as parse_positive_double): digit or
       '.'+digit; rejects whitespace/sign, "inf"/"nan", and hex floats.
       Negative values are also rejected by the value check below. */
    if (!isdigit((unsigned char)s[0]) &&
        !(s[0] == '.' && isdigit((unsigned char)s[1]))) {
        return 0;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        return 0;
    }
    errno = 0;
    char *end = NULL;
    float value = strtof(s, &end);
    if (errno == ERANGE || end == s || *end != '\0' || !isfinite((double)value) || value < 0.0f) {
        return 0;
    }
    *out = value;
    return 1;
}

static int parse_resample_method(const char *s, fc_resample_method_t *out)
{
    if (str_eq_ci(s, "linear")) {
        *out = FC_RESAMPLE_LINEAR;
    } else if (str_eq_ci(s, "sinc")) {
        *out = FC_RESAMPLE_SINC;
    } else {
        return 0;
    }
    return 1;
}

static int cmd_info(const char *path)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t status = read_entire_file(path, &buf);
    if (status != FC_OK) {
        fc_buffer_free(&buf);
        return fail_status(path, status);
    }
    if (buf.len == 0) {
        fc_buffer_free(&buf);
        return fail_status(path, FC_ERR_INVALID_FORMAT);
    }
    video_file_format_t video_format;
    if (sniff_video_format(buf.data, buf.len, &video_format)) {
        fc_container_t *container = NULL;
        status = fc_container_open(buf.data, buf.len, &container);
        if (status != FC_OK) {
            fc_buffer_free(&buf);
            return fail_status(path, status);
        }
        fc_video_info_t vinfo;
        status = fc_container_info(container, &vinfo);
        fc_container_close(container);
        fc_buffer_free(&buf);
        if (status != FC_OK) {
            return fail_status(path, status);
        }
        printf("container=%s streams=%u duration_us=%lld\n", video_container_name(video_format),
               (unsigned)vinfo.stream_count, (long long)vinfo.duration_us);
        for (uint32_t i = 0; i < vinfo.stream_count; i++) {
            const fc_video_stream_info_t *stream = &vinfo.streams[i];
            if (stream->is_audio) {
                printf("stream %u: codec=%s audio %u Hz %uch fps=%u/%u duration_us=%lld\n",
                       (unsigned)i, video_codec_name(stream->codec),
                       (unsigned)stream->sample_rate, (unsigned)stream->channels,
                       (unsigned)stream->fps_num, (unsigned)stream->fps_den,
                       (long long)stream->duration_us);
            } else {
                printf("stream %u: codec=%s video %ux%u fps=%u/%u duration_us=%lld\n",
                       (unsigned)i, video_codec_name(stream->codec), (unsigned)stream->width,
                       (unsigned)stream->height, (unsigned)stream->fps_num,
                       (unsigned)stream->fps_den, (long long)stream->duration_us);
            }
        }
        return 0;
    }
    audio_file_format_t audio_format;
    if (detect_is_audio(buf.data, buf.len, path, &audio_format)) {
        fc_audio_metadata_t meta;
        fc_audio_metadata_init(&meta);
        probe_audio_metadata(audio_format, buf.data, buf.len, &meta);
        fc_audio_buffer_t *audio = NULL;
        status = decode_audio_by_format(audio_format, buf.data, buf.len, &audio);
        fc_buffer_free(&buf);
        if (status != FC_OK) {
            return fail_status(path, status);
        }
        fc_audio_info_t info;
        status = fc_audio_get_info(audio, &info);
        if (status != FC_OK) {
            fc_audio_destroy(audio);
            return fail_status(path, status);
        }
        printf("%u Hz %uch %s (%s) frames=%llu duration=%.3fs\n", (unsigned)info.sample_rate,
               (unsigned)info.channels, audio_format_name(info.format),
               audio_codec_name(audio_format), (unsigned long long)info.frames,
               info.duration_seconds);
        if (meta.title[0] != '\0') {
            printf("title=%.127s\n", meta.title);
        }
        if (meta.artist[0] != '\0') {
            printf("artist=%.127s\n", meta.artist);
        }
        if (meta.album[0] != '\0') {
            printf("album=%.127s\n", meta.album);
        }
        if (meta.year != 0) {
            printf("year=%u\n", (unsigned)meta.year);
        }
        fc_audio_destroy(audio);
        return 0;
    }
    fc_image_t *image = NULL;
    status = decode_image_buffer(buf.data, buf.len, path, &image);
    fc_buffer_free(&buf);
    if (status != FC_OK) {
        return fail_status(path, status);
    }
    printf("%ux%u %s pixels=%zu\n", (unsigned)image->width, (unsigned)image->height,
           format_name(image->format), (size_t)image->width * (size_t)image->height);
    fc_image_destroy(image);
    return 0;
}

static int cmd_convert(const char *in_path, const char *out_path)
{
    fc_buffer_t buf;
    fc_buffer_init(&buf);
    fc_status_t status = read_entire_file(in_path, &buf);
    if (status != FC_OK) {
        fc_buffer_free(&buf);
        return fail_status(in_path, status);
    }
    audio_file_format_t audio_format;
    int is_audio = buf.len > 0 && detect_is_audio(buf.data, buf.len, in_path, &audio_format);
    if (is_audio) {
        fc_audio_buffer_t *audio = NULL;
        status = decode_audio_by_format(audio_format, buf.data, buf.len, &audio);
        fc_buffer_free(&buf);
        if (status != FC_OK) {
            return fail_status(in_path, status);
        }
        int rc = encode_audio_file(audio, out_path);
        fc_audio_destroy(audio);
        return rc;
    }
    fc_image_t *image = NULL;
    status = decode_image_buffer(buf.data, buf.len, in_path, &image);
    fc_buffer_free(&buf);
    if (status != FC_OK) {
        return fail_status(in_path, status);
    }
    int rc = encode_image_file(image, out_path);
    fc_image_destroy(image);
    return rc;
}

static int cmd_resample(const char *in_path, const char *out_path, uint32_t rate,
                        fc_resample_method_t method)
{
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dst = NULL;
    fc_status_t status = decode_audio_file(in_path, &src);
    if (status == FC_OK) {
        status = fc_audio_resample(src, rate, method, &dst);
    }
    int rc;
    if (status == FC_OK) {
        rc = encode_audio_file(dst, out_path);
    } else {
        rc = fail_status(in_path, status);
    }
    fc_audio_destroy(dst);
    fc_audio_destroy(src);
    return rc;
}

static int cmd_gain(const char *in_path, const char *out_path, float gain)
{
    fc_audio_buffer_t *audio = NULL;
    fc_status_t status = decode_audio_file(in_path, &audio);
    if (status != FC_OK) {
        return fail_status(in_path, status);
    }
    status = fc_audio_apply_gain(audio, gain);
    if (status != FC_OK) {
        fc_audio_destroy(audio);
        return fail_status(in_path, status);
    }
    int rc = encode_audio_file(audio, out_path);
    fc_audio_destroy(audio);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        return usage_error();
    }
    const char *cmd = argv[1];

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
        if (argc != 2) {
            return usage_error();
        }
        print_usage(stdout);
        return 0;
    }
    if (strcmp(cmd, "version") == 0) {
        if (argc != 2) {
            return usage_error();
        }
        printf("fcimg %s\n", FCIMG_VERSION);
        return 0;
    }
    if (strcmp(cmd, "info") == 0) {
        if (argc != 3) {
            return usage_error();
        }
        return cmd_info(argv[2]);
    }
    if (strcmp(cmd, "convert") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return cmd_convert(argv[2], argv[3]);
    }
    if (strcmp(cmd, "resize") == 0) {
        /* argv: resize <in> <out> <w> <h> [filter] */
        if (argc != 6 && argc != 7) {
            return usage_error();
        }
        resize_params_t params;
        params.filter = FC_RESIZE_BILINEAR;
        if (!parse_u32(argv[4], &params.width) || !parse_u32(argv[5], &params.height)) {
            return usage_error();
        }
        if (argc == 7 && !parse_resize_filter(argv[6], &params.filter)) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_resize, &params);
    }
    if (strcmp(cmd, "flip-h") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_flip_h, NULL);
    }
    if (strcmp(cmd, "flip-v") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_flip_v, NULL);
    }
    if (strcmp(cmd, "rotate90") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_rotate_cw, NULL);
    }
    if (strcmp(cmd, "rotate-90") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_rotate_ccw, NULL);
    }
    if (strcmp(cmd, "rotate180") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_rotate_180, NULL);
    }
    if (strcmp(cmd, "grayscale") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_grayscale, NULL);
    }
    if (strcmp(cmd, "edge") == 0) {
        if (argc != 4) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_edge, NULL);
    }
    if (strcmp(cmd, "blur") == 0) {
        if (argc != 5) {
            return usage_error();
        }
        blur_params_t params;
        if (!parse_u32(argv[4], &params.radius)) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_box_blur, &params);
    }
    if (strcmp(cmd, "gaussian") == 0) {
        if (argc != 5) {
            return usage_error();
        }
        gaussian_params_t params;
        if (!parse_positive_double(argv[4], &params.sigma)) {
            return usage_error();
        }
        return run_op(argv[2], argv[3], op_gaussian, &params);
    }
    if (strcmp(cmd, "resample") == 0) {
        /* argv: resample <in> <out.wav> <rate> [linear|sinc] */
        if (argc != 5 && argc != 6) {
            return usage_error();
        }
        uint32_t rate = 0;
        if (!parse_u32(argv[4], &rate) || rate == 0) {
            return usage_error();
        }
        fc_resample_method_t method = FC_RESAMPLE_LINEAR;
        if (argc == 6 && !parse_resample_method(argv[5], &method)) {
            return usage_error();
        }
        return cmd_resample(argv[2], argv[3], rate, method);
    }
    if (strcmp(cmd, "gain") == 0) {
        if (argc != 5) {
            return usage_error();
        }
        float gain = 0.0f;
        if (!parse_gain(argv[4], &gain)) {
            return usage_error();
        }
        return cmd_gain(argv[2], argv[3], gain);
    }
    if (strcmp(cmd, "frame") == 0) {
        /* argv: frame <in> <out.png> <timestamp_us> */
        if (argc != 5) {
            return usage_error();
        }
        int64_t timestamp_us = 0;
        if (!parse_i64(argv[4], &timestamp_us)) {
            return usage_error();
        }
        return cmd_frame(argv[2], argv[3], timestamp_us);
    }
    if (strcmp(cmd, "transcode") == 0) {
        /* argv: transcode <in> <out.avi> */
        if (argc != 4) {
            return usage_error();
        }
        return cmd_transcode(argv[2], argv[3]);
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    fprintf(stderr, "fcimg: unknown command '%s'\n", cmd);
    return usage_error();
}
