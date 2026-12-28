/* AVI (RIFF) container parser and MJPEG AVI writer.
 *
 * Parser notes:
 * - RIFF walk: "RIFF" <size> "AVI " (an "AVIX" first segment, or a trailing
 *   AVIX RIFF segment after the first, is parsed then reported as
 *   FC_ERR_UNSUPPORTED, since samples in later OpenDML segments are not read).
 *   OpenDML idxs/indx chunks and other unknown chunks are skipped.
 * - LIST hdrl is processed in a first pass over the RIFF children and LIST
 *   movi in a second pass, so stream info is known before samples are mapped.
 * - Video codec FourCC mapping (strh handler first, then strf biCompression):
 *     MJPG/mjpg/JPEG/jpeg/MJPE -> FC_VIDEO_CODEC_MJPEG
 *     H264/h264/AVC1/avc1/X264/x264 -> FC_VIDEO_CODEC_H264
 *     H265/HEVC/HVC1/hev1 -> FC_VIDEO_CODEC_H265
 *     MP4V/mp4v/FMP4/fmp4 -> FC_VIDEO_CODEC_MPEG4
 *     VP80/VP90 -> VP8/VP9, AV01 -> AV1
 *     XVID/xvid/DIVX/divx/DX50/dx50 -> FC_VIDEO_CODEC_OTHER
 *     any other non-trivial FourCC -> FC_VIDEO_CODEC_OTHER, all-zero/space -> UNKNOWN
 *   Audio streams (fccType "auds", incl. PCM tag 0x0001 and WMA tag 0x0161 in
 *   WAVEFORMATEX) -> FC_VIDEO_CODEC_OTHER with is_audio set.
 * - Sample pts: video from strh dwScale/dwRate (pts = (dwStart+index)*scale*1e6/rate,
 *   index in movi order for that stream), falling back to avih
 *   dwMicroSecPerFrame. Audio pts from cumulative sample bytes:
 *   bytes*1e6 / (nAvgBytesPerSec, else sample_rate*nBlockAlign, else dwRate*dwScale).
 *   dts == pts (AVI movi order carries no reorder timestamps).
 * - Keyframes: MJPEG samples are all keyframes; "db" (uncompressed) chunks are
 *   keyframes; other video codecs are keyframes iff the sample starts with an
 *   Annex B start code (00 00 00 01 or 00 00 01). Audio samples are keyframes.
 * - Samples are taken from the movi scan; an idx1 chunk, if present, is not
 *   used (its count/offsets are ignored if they disagree with movi).
 * - "rec " LISTs nested in movi are recursed into (bounded depth).
 * - The first RIFF must contain hdrl (with >=1 stream) and movi, else
 *   FC_ERR_INVALID_FORMAT.
 *
 * Writer notes:
 * - idx1 offset convention: dwOffset = chunk file offset - offset of the
 *   "movi" FourCC (standard AVI convention; verified decodable by ffmpeg).
 * - Frames are encoded one at a time and streamed to the file; only the
 *   16-byte-per-frame idx1 entries are held in memory. RIFF/LIST sizes and
 *   dwSuggestedBufferSize are patched with fseek at the end.
 * - On any write/encode failure the partial file is removed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "framecore/fc_avi.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"
#include <stdint.h>
#include "framecore/fc_buffer.h"
#include "framecore/fc_jpeg.h"
#include "fc_container_internal.h"

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int32_t rd32le_i32(const uint8_t *p)
{
    uint32_t u = rd32le(p);
    int32_t v;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(&v, &u, sizeof(v));
    return v;
}

static void put16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int cc_eq(const uint8_t *cc, const char *s)
{
    return memcmp(cc, s, 4u) == 0;
}

static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
    while (b != 0u) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static uint64_t mul_sat_u64(uint64_t a, uint64_t b)
{
    if (a != 0u && b > UINT64_MAX / a) {
        return UINT64_MAX;
    }
    return a * b;
}

static uint64_t add_sat_u64(uint64_t a, uint64_t b)
{
    if (b > UINT64_MAX - a) {
        return UINT64_MAX;
    }
    return a + b;
}

/* Saturating int64 + uint64 for duration sums. Precondition: a >= 0
   (last_pts is clamped non-negative in handle_sample before storing)
   and b <= INT64_MAX (all last_dur_us sources are clamped that way). */
static int64_t add_sat_i64_u64(int64_t a, uint64_t b)
{
    if (b > (uint64_t)INT64_MAX) {
        return INT64_MAX;
    }
    if (a > INT64_MAX - (int64_t)b) {
        return INT64_MAX;
    }
    return a + (int64_t)b;
}

/* units * scale * 1e6 / rate, saturating to INT64_MAX. -1 if rate==0/scale==0.
   Decompose units = q*rate + r first: the q term is checked against
   INT64_MAX before multiplying, and the remainder term rewrites as
   (r*scale)*1e6/rate where r < rate <= UINT32_MAX and scale <= UINT32_MAX,
   so r*scale fits in uint64. Splitting t = r*scale into (t/rate)*1e6 +
   ((t%rate)*1e6)/rate keeps every intermediate in range. The previous
   form computed (r*per)/den directly, which wraps uint64 when scale and
   rate are both near UINT32_MAX. */
static int64_t units_to_us(uint64_t units, uint32_t scale, uint32_t rate)
{
    uint64_t per;
    uint64_t q;
    uint64_t r;
    uint64_t term1;
    uint64_t t;
    uint64_t rem_term;

    if (scale == 0u || rate == 0u) {
        return -1;
    }
    per = (uint64_t)scale * 1000000ull; /* <= ~4.3e15, fits u64 */
    q = units / (uint64_t)rate;
    r = units % (uint64_t)rate;
    if (q != 0u && per > (uint64_t)INT64_MAX / q) {
        return INT64_MAX;
    }
    term1 = q * per; /* <= INT64_MAX */
    t = r * (uint64_t)scale; /* both factors < 2^32, product fits u64 */
    rem_term = (t / (uint64_t)rate) * 1000000ull +
               ((t % (uint64_t)rate) * 1000000ull) / (uint64_t)rate;
    if (rem_term > (uint64_t)INT64_MAX - term1) {
        return INT64_MAX;
    }
    return (int64_t)(term1 + rem_term);
}

/* bytes * 1e6 / bytes_per_sec, saturating. */
static int64_t bytes_to_us(uint64_t bytes, uint64_t bytes_per_sec)
{
    uint64_t q;
    uint64_t r;
    uint64_t res;

    if (bytes_per_sec == 0u) {
        return -1;
    }
    q = bytes / bytes_per_sec;
    r = bytes % bytes_per_sec;
    /* r <= bytes, and callers pass a single chunk size or a sum of
       disjoint in-file chunk sizes, so r*1e6 cannot wrap for any input
       that fits in memory. The sum saturates so a saturated first term
       cannot wrap back to a small value. */
    res = add_sat_u64(mul_sat_u64(q, 1000000ull), (r * 1000000ull) / bytes_per_sec);
    if (res > (uint64_t)INT64_MAX) {
        return INT64_MAX;
    }
    return (int64_t)res;
}

static uint32_t frame_duration_us(uint32_t scale, uint32_t rate)
{
    int64_t d = units_to_us(1u, scale, rate);
    if (d < 0 || d > (int64_t)UINT32_MAX) {
        return 0u;
    }
    return (uint32_t)d;
}

static uint32_t abs_i32_u32(int32_t v)
{
    if (v < 0) {
        int64_t w = -(int64_t)v;
        return (w > (int64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)w;
    }
    return (uint32_t)v;
}

/* ------------------------------------------------------------------ */
/* Parser                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t codec_private_off; /* video: strf bytes past BITMAPINFOHEADER */
    uint64_t strf_off;          /* audio: whole WAVEFORMATEX */
    uint64_t frame_index;       /* video frame / generic sample index in movi order */
    uint64_t audio_bytes;
    uint64_t sample_count;
    int64_t last_pts;
    uint64_t last_dur_us;
    int registered;
    uint32_t scale;
    uint32_t rate;
    uint32_t start;
    uint32_t length;
    uint32_t suggested;
    uint32_t sample_size;
    /* strf */
    int has_strf;
    uint32_t width;
    uint32_t height;
    int has_compression;
    uint32_t codec_private_size;
    uint32_t strf_size;
    /* audio format */
    uint32_t sample_rate;
    uint32_t avg_bytes_per_sec;
    uint16_t bitcount;
    uint16_t fmt_tag;
    uint16_t channels;
    uint16_t block_align;
    uint16_t bits;
    uint8_t fcc_type[4];
    uint8_t handler[4];
    uint8_t compression[4];
} avi_tmp_stream_t;

static fc_video_codec_t map_video_fourcc(const uint8_t *cc, int *known)
{
    static const struct {
        const char *cc;
        fc_video_codec_t codec;
    } table[] = {
        {"MJPG", FC_VIDEO_CODEC_MJPEG}, {"mjpg", FC_VIDEO_CODEC_MJPEG},
        {"JPEG", FC_VIDEO_CODEC_MJPEG}, {"jpeg", FC_VIDEO_CODEC_MJPEG},
        {"MJPE", FC_VIDEO_CODEC_MJPEG}, {"mjpe", FC_VIDEO_CODEC_MJPEG},
        {"H264", FC_VIDEO_CODEC_H264},  {"h264", FC_VIDEO_CODEC_H264},
        {"AVC1", FC_VIDEO_CODEC_H264},  {"avc1", FC_VIDEO_CODEC_H264},
        {"X264", FC_VIDEO_CODEC_H264},  {"x264", FC_VIDEO_CODEC_H264},
        {"H265", FC_VIDEO_CODEC_H265},  {"HEVC", FC_VIDEO_CODEC_H265},
        {"HVC1", FC_VIDEO_CODEC_H265},  {"hev1", FC_VIDEO_CODEC_H265},
        {"MP4V", FC_VIDEO_CODEC_MPEG4}, {"mp4v", FC_VIDEO_CODEC_MPEG4},
        {"FMP4", FC_VIDEO_CODEC_MPEG4}, {"fmp4", FC_VIDEO_CODEC_MPEG4},
        {"VP80", FC_VIDEO_CODEC_VP8},   {"VP90", FC_VIDEO_CODEC_VP9},
        {"AV01", FC_VIDEO_CODEC_AV1},
        {"XVID", FC_VIDEO_CODEC_OTHER}, {"xvid", FC_VIDEO_CODEC_OTHER},
        {"DIVX", FC_VIDEO_CODEC_OTHER}, {"divx", FC_VIDEO_CODEC_OTHER},
        {"DX50", FC_VIDEO_CODEC_OTHER}, {"dx50", FC_VIDEO_CODEC_OTHER},
    };
    size_t i;
    *known = 0;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (cc_eq(cc, table[i].cc)) {
            *known = 1;
            return table[i].codec;
        }
    }
    return FC_VIDEO_CODEC_UNKNOWN;
}

static int cc_nontrivial(const uint8_t *cc)
{
    int i;
    for (i = 0; i < 4; ++i) {
        if (cc[i] != 0u && cc[i] != (uint8_t)' ') {
            return 1;
        }
    }
    return 0;
}

static fc_status_t process_hdrl(const uint8_t *data, size_t hdrl_begin, size_t hdrl_end,
                                avi_tmp_stream_t *tmps, uint32_t *tmp_count,
                                uint32_t *avih_micro, uint32_t *avih_total,
                                uint32_t *avih_width, uint32_t *avih_height,
                                int *has_avih, fc_parsed_container_t *out)
{
    size_t pos = hdrl_begin;

    while (pos + 8u <= hdrl_end) {
        const uint8_t *id = data + pos;
        uint32_t csize = rd32le(data + pos + 4u);
        size_t cdata = pos + 8u;
        size_t cend;

        if ((size_t)csize > hdrl_end - cdata) {
            return FC_ERR_TRUNCATED;
        }
        cend = cdata + (size_t)csize;

        if (cc_eq(id, "avih")) {
            if (csize < 40u) {
                return FC_ERR_INVALID_FORMAT;
            }
            *avih_micro = rd32le(data + cdata + 0u);
            *avih_total = rd32le(data + cdata + 16u);
            /* dwStreams at +24 is informational; strl order is authoritative. */
            *avih_width = rd32le(data + cdata + 32u);
            *avih_height = rd32le(data + cdata + 36u);
            *has_avih = 1;
        } else if (cc_eq(id, "LIST") && csize >= 4u && cc_eq(data + cdata, "strl")) {
            uint32_t slot = *tmp_count;
            avi_tmp_stream_t *tmp = NULL;
            size_t spos = cdata + 4u;

            if (slot < FC_VIDEO_MAX_STREAMS) {
                tmp = &tmps[slot];
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(tmp, 0, sizeof(*tmp));
                tmp->registered = 1;
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(&out->streams[slot].info, 0, sizeof(out->streams[slot].info));
                out->stream_count = slot + 1u;
            }
            *tmp_count = slot + 1u;

            while (spos + 8u <= cend) {
                const uint8_t *sid = data + spos;
                uint32_t ssize = rd32le(data + spos + 4u);
                size_t sdata = spos + 8u;
                size_t send;

                if ((size_t)ssize > cend - sdata) {
                    return FC_ERR_TRUNCATED;
                }
                send = sdata + (size_t)ssize;

                if (tmp != NULL && cc_eq(sid, "strh")) {
                    if (ssize < 48u) {
                        return FC_ERR_INVALID_FORMAT;
                    }
                    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                    memcpy(tmp->fcc_type, data + sdata + 0u, 4u);
                    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                    memcpy(tmp->handler, data + sdata + 4u, 4u);
                    tmp->scale = rd32le(data + sdata + 20u);
                    tmp->rate = rd32le(data + sdata + 24u);
                    tmp->start = rd32le(data + sdata + 28u);
                    tmp->length = rd32le(data + sdata + 32u);
                    tmp->suggested = rd32le(data + sdata + 36u);
                    tmp->sample_size = rd32le(data + sdata + 44u);
                } else if (tmp != NULL && cc_eq(sid, "strf")) {
                    tmp->has_strf = 1;
                    tmp->strf_off = (uint64_t)sdata;
                    tmp->strf_size = ssize;
                    if (cc_eq(tmp->fcc_type, "auds")) {
                        if (ssize >= 16u) {
                            tmp->fmt_tag = rd16le(data + sdata + 0u);
                            tmp->channels = rd16le(data + sdata + 2u);
                            tmp->sample_rate = rd32le(data + sdata + 4u);
                            tmp->avg_bytes_per_sec = rd32le(data + sdata + 8u);
                            tmp->block_align = rd16le(data + sdata + 12u);
                            tmp->bits = rd16le(data + sdata + 14u);
                        }
                    } else if (ssize >= 20u) {
                        tmp->width = abs_i32_u32(rd32le_i32(data + sdata + 4u));
                        tmp->height = abs_i32_u32(rd32le_i32(data + sdata + 8u));
                        tmp->bitcount = rd16le(data + sdata + 14u);
                        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                        memcpy(tmp->compression, data + sdata + 16u, 4u);
                        tmp->has_compression = 1;
                        if (ssize > 40u) {
                            tmp->codec_private_off = (uint64_t)(sdata + 40u);
                            tmp->codec_private_size = ssize - 40u;
                        }
                    }
                }
                /* strn / indx / others: skipped. */

                if (send >= cend) {
                    break;
                }
                spos = send + (size_t)(ssize & 1u);
            }
        }
        /* other hdrl children (indx, JUNK, ...): skipped. */

        if (cend >= hdrl_end) {
            break;
        }
        pos = cend + (size_t)(csize & 1u);
    }
    (void)out;
    return FC_OK;
}

static void finalize_stream_infos(const uint8_t *data, avi_tmp_stream_t *tmps,
                                  uint32_t stream_count, uint32_t avih_micro,
                                  uint32_t avih_width, uint32_t avih_height, int has_avih,
                                  fc_parsed_container_t *out)
{
    uint32_t i;
    int used_avih_dims = 0;

    for (i = 0; i < stream_count && i < FC_VIDEO_MAX_STREAMS; ++i) {
        avi_tmp_stream_t *tmp = &tmps[i];
        fc_video_stream_info_t *info = &out->streams[i].info;
        int is_audio = cc_eq(tmp->fcc_type, "auds");
        int is_video = cc_eq(tmp->fcc_type, "vids");

        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(info, 0, sizeof(*info));
        info->is_audio = is_audio;
        info->duration_us = -1;
        info->codec_private = NULL;
        info->codec_private_size = 0;

        if (is_audio) {
            info->codec = FC_VIDEO_CODEC_OTHER;
            info->sample_rate = tmp->sample_rate;
            info->channels = (uint32_t)tmp->channels;
            if (tmp->has_strf && tmp->strf_size > 0u) {
                (void)fc_parsed_set_codec_private(out, i, data + (size_t)tmp->strf_off,
                                                  (size_t)tmp->strf_size);
            }
        } else if (is_video) {
            int h_known = 0;
            int c_known = 0;
            fc_video_codec_t hc = map_video_fourcc(tmp->handler, &h_known);
            fc_video_codec_t cc2 = FC_VIDEO_CODEC_UNKNOWN;

            if (tmp->has_compression) {
                cc2 = map_video_fourcc(tmp->compression, &c_known);
            }
            if (h_known) {
                info->codec = hc;
            } else if (c_known) {
                info->codec = cc2;
            } else if (cc_nontrivial(tmp->handler) ||
                       (tmp->has_compression && cc_nontrivial(tmp->compression))) {
                info->codec = FC_VIDEO_CODEC_OTHER;
            } else {
                info->codec = FC_VIDEO_CODEC_UNKNOWN;
            }

            info->width = tmp->width;
            info->height = tmp->height;
            if ((info->width == 0u || info->height == 0u) && has_avih && !used_avih_dims &&
                avih_width != 0u && avih_height != 0u) {
                info->width = avih_width;
                info->height = avih_height;
                used_avih_dims = 1;
            }
            if (tmp->scale != 0u && tmp->rate != 0u) {
                uint32_t g = gcd_u32(tmp->rate, tmp->scale);
                if (g == 0u) {
                    g = 1u;
                }
                info->fps_num = tmp->rate / g;
                info->fps_den = tmp->scale / g;
            } else if (avih_micro != 0u) {
                uint32_t g = gcd_u32(1000000u, avih_micro);
                if (g == 0u) {
                    g = 1u;
                }
                info->fps_num = 1000000u / g;
                info->fps_den = avih_micro / g;
            }
            if (tmp->codec_private_size > 0u) {
                (void)fc_parsed_set_codec_private(
                    out, i, data + (size_t)tmp->codec_private_off,
                    (size_t)tmp->codec_private_size);
            }
        } else {
            info->codec = FC_VIDEO_CODEC_OTHER;
            if (tmp->scale != 0u && tmp->rate != 0u) {
                uint32_t g = gcd_u32(tmp->rate, tmp->scale);
                if (g == 0u) {
                    g = 1u;
                }
                info->fps_num = tmp->rate / g;
                info->fps_den = tmp->scale / g;
            }
            info->width = tmp->width;
            info->height = tmp->height;
        }
    }
}

static uint64_t audio_bytes_per_sec(const avi_tmp_stream_t *tmp)
{
    if (tmp->avg_bytes_per_sec != 0u) {
        return (uint64_t)tmp->avg_bytes_per_sec;
    }
    if (tmp->sample_rate != 0u && tmp->block_align != 0u) {
        return (uint64_t)tmp->sample_rate * (uint64_t)tmp->block_align;
    }
    if (tmp->rate != 0u && tmp->scale != 0u) {
        return (uint64_t)tmp->rate * (uint64_t)tmp->scale;
    }
    return 0u;
}

static fc_status_t handle_sample(const uint8_t *data, size_t chunk_pos, uint32_t csize,
                                 avi_tmp_stream_t *tmps, uint32_t registered_streams,
                                 uint32_t avih_micro, fc_parsed_container_t *out)
{
    const uint8_t *id = data + chunk_pos;
    size_t cdata = chunk_pos + 8u;
    uint32_t sidx;
    avi_tmp_stream_t *tmp;
    int64_t pts;
    int is_key;
    fc_status_t st;

    if (id[0] < (uint8_t)'0' || id[0] > (uint8_t)'9' || id[1] < (uint8_t)'0' ||
        id[1] > (uint8_t)'9') {
        return FC_OK; /* not a sample chunk */
    }
    if (csize == 0u) {
        return FC_OK;
    }
    sidx = (uint32_t)(id[0] - (uint8_t)'0') * 10u + (uint32_t)(id[1] - (uint8_t)'0');
    if (sidx >= registered_streams || sidx >= FC_VIDEO_MAX_STREAMS) {
        return FC_OK; /* no strl for this stream number: skip */
    }
    tmp = &tmps[sidx];

    if (cc_eq(tmp->fcc_type, "auds")) {
        uint64_t bps = audio_bytes_per_sec(tmp);
        if (bps != 0u) {
            pts = bytes_to_us(tmp->audio_bytes, bps);
            if (tmp->scale != 0u && tmp->rate != 0u && tmp->start != 0u) {
                int64_t base = units_to_us((uint64_t)tmp->start, tmp->scale, tmp->rate);
                if (base > 0) {
                    /* Saturating add: a corrupt dwStart must not overflow. */
                    pts = (base > INT64_MAX - pts) ? INT64_MAX : pts + base;
                }
            }
            {
                int64_t cd = bytes_to_us((uint64_t)csize, bps);
                tmp->last_dur_us = (cd > 0) ? (uint64_t)cd : 0u;
            }
        } else if (tmp->scale != 0u && tmp->rate != 0u) {
            pts = units_to_us((uint64_t)tmp->start + tmp->frame_index, tmp->scale,
                              tmp->rate);
            tmp->last_dur_us = (uint64_t)frame_duration_us(tmp->scale, tmp->rate);
        } else {
            pts = 0;
            tmp->last_dur_us = 0u;
        }
        if (pts < 0) {
            pts = 0;
        }
        tmp->audio_bytes += (uint64_t)csize;
        is_key = 1;
    } else {
        int is_video = cc_eq(tmp->fcc_type, "vids");
        int suffix_dc = (id[2] == (uint8_t)'d' && id[3] == (uint8_t)'c');
        int suffix_db = (id[2] == (uint8_t)'d' && id[3] == (uint8_t)'b');

        if (is_video && !suffix_dc && !suffix_db) {
            return FC_OK;
        }
        if (tmp->scale != 0u && tmp->rate != 0u) {
            pts = units_to_us((uint64_t)tmp->start + tmp->frame_index, tmp->scale,
                              tmp->rate);
            tmp->last_dur_us = (uint64_t)frame_duration_us(tmp->scale, tmp->rate);
        } else if (avih_micro != 0u) {
            uint64_t prod = mul_sat_u64(
                add_sat_u64((uint64_t)tmp->start, tmp->frame_index), (uint64_t)avih_micro);
            pts = (prod > (uint64_t)INT64_MAX) ? INT64_MAX : (int64_t)prod;
            tmp->last_dur_us = (uint64_t)avih_micro;
        } else {
            pts = 0;
            tmp->last_dur_us = 0u;
        }
        if (pts < 0) {
            pts = 0;
        }
        if (out->streams[sidx].info.codec == FC_VIDEO_CODEC_MJPEG || suffix_db ||
            (csize >= 4u && data[cdata] == 0u && data[cdata + 1u] == 0u &&
             data[cdata + 2u] == 0u && data[cdata + 3u] == 1u) ||
            (csize >= 3u && data[cdata] == 0u && data[cdata + 1u] == 0u &&
             data[cdata + 2u] == 1u)) {
            is_key = 1;
        } else {
            is_key = 0;
        }
    }

    st = fc_parsed_add_sample(out, sidx, (uint64_t)cdata, csize, pts, pts, is_key);
    if (st != FC_OK) {
        return st;
    }
    tmp->frame_index += 1u;
    tmp->sample_count += 1u;
    tmp->last_pts = pts;
    return FC_OK;
}

static fc_status_t process_movi_range(const uint8_t *data, size_t begin, size_t end,
                                      avi_tmp_stream_t *tmps, uint32_t registered_streams,
                                      uint32_t avih_micro, fc_parsed_container_t *out,
                                      int depth)
{
    size_t pos = begin;

    while (pos + 8u <= end) {
        const uint8_t *id = data + pos;
        uint32_t csize = rd32le(data + pos + 4u);
        size_t cdata = pos + 8u;
        size_t cend;
        fc_status_t st;

        if ((size_t)csize > end - cdata) {
            return FC_ERR_TRUNCATED;
        }
        cend = cdata + (size_t)csize;

        if (cc_eq(id, "LIST") && csize >= 4u && cc_eq(data + cdata, "rec ") &&
            depth < 4) {
            st = process_movi_range(data, cdata + 4u, cend, tmps, registered_streams,
                                    avih_micro, out, depth + 1);
            if (st != FC_OK) {
                return st;
            }
        } else if (!cc_eq(id, "LIST")) {
            st = handle_sample(data, pos, csize, tmps, registered_streams, avih_micro,
                               out);
            if (st != FC_OK) {
                return st;
            }
        }
        /* non-rec LISTs inside movi: skipped */

        if (cend >= end) {
            break;
        }
        pos = cend + (size_t)(csize & 1u);
    }
    return FC_OK;
}

fc_status_t fc_avi_parse_container(const uint8_t *data, size_t len,
                                   fc_parsed_container_t *out)
{
    avi_tmp_stream_t tmps[FC_VIDEO_MAX_STREAMS];
    uint32_t tmp_count = 0;
    uint32_t registered = 0;
    uint32_t avih_micro = 0;
    uint32_t avih_total = 0;
    uint32_t avih_width = 0;
    uint32_t avih_height = 0;
    int has_avih = 0;
    int has_hdrl = 0;
    int has_movi = 0;
    int is_avix = 0;
    size_t riff_end;
    size_t pos;
    fc_status_t st;
    uint32_t i;

    if (data == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    fc_parsed_container_init(out);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(tmps, 0, sizeof(tmps));

    if (len < 12u) {
        st = (len >= 4u && !cc_eq(data, "RIFF")) ? FC_ERR_INVALID_FORMAT : FC_ERR_TRUNCATED;
        goto fail;
    }
    if (!cc_eq(data, "RIFF")) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    {
        uint32_t riff_size = rd32le(data + 4u);
        uint64_t riff_end64;
        if (riff_size < 4u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        riff_end64 = 8ull + (uint64_t)riff_size;
        if (riff_end64 > (uint64_t)len) {
            st = FC_ERR_TRUNCATED;
            goto fail;
        }
        riff_end = (size_t)riff_end64;
    }
    if (cc_eq(data + 8u, "AVIX")) {
        is_avix = 1;
    } else if (!cc_eq(data + 8u, "AVI ")) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }

    /* Pass 1: hdrl. */
    pos = 12u;
    while (pos + 8u <= riff_end) {
        const uint8_t *id = data + pos;
        uint32_t csize = rd32le(data + pos + 4u);
        size_t cdata = pos + 8u;
        size_t cend;

        if ((size_t)csize > riff_end - cdata) {
            st = FC_ERR_TRUNCATED;
            goto fail;
        }
        cend = cdata + (size_t)csize;
        if (cc_eq(id, "LIST") && csize >= 4u && cc_eq(data + cdata, "hdrl")) {
            has_hdrl = 1;
            st = process_hdrl(data, cdata + 4u, cend, tmps, &tmp_count, &avih_micro,
                              &avih_total, &avih_width, &avih_height, &has_avih, out);
            if (st != FC_OK) {
                goto fail;
            }
        }
        if (cend >= riff_end) {
            break;
        }
        pos = cend + (size_t)(csize & 1u);
    }
    registered = tmp_count;
    if (registered > FC_VIDEO_MAX_STREAMS) {
        registered = FC_VIDEO_MAX_STREAMS;
    }
    /* out->stream_count was set during hdrl processing; enforce the cap. */
    out->stream_count = registered;
    if (!has_hdrl || registered == 0u) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    finalize_stream_infos(data, tmps, registered, avih_micro, avih_width, avih_height,
                          has_avih, out);

    /* Pass 2: movi. idx1/idxs/indx at RIFF level are ignored by design. */
    pos = 12u;
    while (pos + 8u <= riff_end) {
        const uint8_t *id = data + pos;
        uint32_t csize = rd32le(data + pos + 4u);
        size_t cdata = pos + 8u;
        size_t cend;

        if ((size_t)csize > riff_end - cdata) {
            st = FC_ERR_TRUNCATED;
            goto fail;
        }
        cend = cdata + (size_t)csize;
        if (cc_eq(id, "LIST") && csize >= 4u && cc_eq(data + cdata, "movi")) {
            has_movi = 1;
            st = process_movi_range(data, cdata + 4u, cend, tmps, registered, avih_micro,
                                    out, 0);
            if (st != FC_OK) {
                goto fail;
            }
        }
        if (cend >= riff_end) {
            break;
        }
        pos = cend + (size_t)(csize & 1u);
    }
    if (!has_movi) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }

    /* OpenDML: an AVIX first segment, or a trailing AVIX RIFF segment, means
       samples continue in segments this parser does not read. */
    if (is_avix) {
        st = FC_ERR_UNSUPPORTED;
        goto fail;
    }
    if (riff_end < len && len - riff_end >= 12u && cc_eq(data + riff_end, "RIFF") &&
        cc_eq(data + riff_end + 8u, "AVIX")) {
        st = FC_ERR_UNSUPPORTED;
        goto fail;
    }

    /* Durations. */
    {
        int64_t container_dur = -1;
        for (i = 0; i < registered; ++i) {
            avi_tmp_stream_t *tmp = &tmps[i];
            int64_t dur = -1;

            if (cc_eq(tmp->fcc_type, "auds")) {
                uint64_t bps = audio_bytes_per_sec(tmp);
                if (bps != 0u && tmp->audio_bytes != 0u) {
                    dur = bytes_to_us(tmp->audio_bytes, bps);
                } else if (tmp->sample_count != 0u) {
                    dur = add_sat_i64_u64(tmp->last_pts, tmp->last_dur_us);
                }
            } else if (tmp->length != 0u && tmp->scale != 0u && tmp->rate != 0u) {
                dur = units_to_us((uint64_t)tmp->length, tmp->scale, tmp->rate);
            } else if (tmp->sample_count != 0u && tmp->last_dur_us != 0u) {
                dur = add_sat_i64_u64(tmp->last_pts, tmp->last_dur_us);
            }
            if (dur >= 0) {
                out->streams[i].info.duration_us = dur;
                if (dur > container_dur) {
                    container_dur = dur;
                }
            }
        }
        if (container_dur < 0 && has_avih && avih_micro != 0u && avih_total != 0u) {
            uint64_t d = (uint64_t)avih_total * (uint64_t)avih_micro;
            container_dur =
                (d > (uint64_t)INT64_MAX) ? INT64_MAX : (int64_t)d;
        }
        out->duration_us = container_dur;
    }
    return FC_OK;

fail:
    fc_parsed_container_free(out);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    fc_parsed_container_init(out);
    return st;
}

/* ------------------------------------------------------------------ */
/* Writer                                                             */
/* ------------------------------------------------------------------ */

static int wr_bytes(FILE *fp, const void *p, size_t n)
{
    if (n == 0u) {
        return 1;
    }
    return fwrite(p, 1u, n, fp) == n;
}

static int wr_str(FILE *fp, const char *s)
{
    return wr_bytes(fp, s, strlen(s));
}

static int wr_u32le(FILE *fp, uint32_t v)
{
    uint8_t b[4];
    put32le(b, v);
    return wr_bytes(fp, b, sizeof(b));
}

static int patch_u32le(FILE *fp, long offset, uint32_t v)
{
    uint8_t b[4];
    put32le(b, v);
    if (fseek(fp, offset, SEEK_SET) != 0) {
        return 0;
    }
    if (fwrite(b, 1u, sizeof(b), fp) != sizeof(b)) {
        return 0;
    }
    if (fseek(fp, 0L, SEEK_END) != 0) {
        return 0;
    }
    return 1;
}

fc_status_t fc_avi_write_mjpeg_file(const char *path, fc_image_t *const *frames,
                                    size_t frame_count, uint32_t fps_num, uint32_t fps_den)
{
    FILE *fp = NULL;
    fc_buffer_t jpg;
    fc_buffer_t idx;
    fc_status_t st;
    size_t i;
    uint32_t width;
    uint32_t height;
    uint32_t g;
    uint32_t red_num;
    uint32_t red_den;
    uint32_t micro;
    uint64_t micro64;
    uint32_t max_frame = 0;
    long hdrl_pos = -1;
    long strl_pos = -1;
    long movi_pos = -1;
    long movi_fourcc_pos = -1;
    long avih_sugg_pos = -1;
    long strh_sugg_pos = -1;
    int ok = 1;

    fc_buffer_init(&jpg);
    fc_buffer_init(&idx);

    if (path == NULL || path[0] == '\0' || frames == NULL || frame_count == 0u ||
        fps_num == 0u || fps_den == 0u) {
        fc_buffer_free(&jpg);
        fc_buffer_free(&idx);
        return FC_ERR_INVALID_ARG;
    }
    if (frame_count > (size_t)UINT32_MAX) {
        fc_buffer_free(&jpg);
        fc_buffer_free(&idx);
        return FC_ERR_INVALID_ARG;
    }
    if (frames[0] == NULL || frames[0]->data == NULL || frames[0]->width == 0u ||
        frames[0]->height == 0u) {
        fc_buffer_free(&jpg);
        fc_buffer_free(&idx);
        return FC_ERR_INVALID_ARG;
    }
    width = frames[0]->width;
    height = frames[0]->height;
    for (i = 0; i < frame_count; ++i) {
        if (frames[i] == NULL || frames[i]->data == NULL || frames[i]->width != width ||
            frames[i]->height != height) {
            fc_buffer_free(&jpg);
            fc_buffer_free(&idx);
            return FC_ERR_INVALID_ARG;
        }
    }

    g = gcd_u32(fps_num, fps_den);
    if (g == 0u) {
        g = 1u;
    }
    red_num = fps_num / g;
    red_den = fps_den / g;
    micro64 = (1000000ull * (uint64_t)fps_den + (uint64_t)(fps_num / 2u)) /
              (uint64_t)fps_num;
    if (micro64 == 0u) {
        micro64 = 1u;
    }
    micro = (micro64 > (uint64_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)micro64;

    fp = fopen(path, "wb");
    if (fp == NULL) {
        fc_buffer_free(&jpg);
        fc_buffer_free(&idx);
        return FC_ERR_IO;
    }

    st = FC_OK;

    /* RIFF header (size patched at end). */
    ok = ok && wr_str(fp, "RIFF");
    ok = ok && wr_u32le(fp, 0u);
    ok = ok && wr_str(fp, "AVI ");

    /* LIST hdrl. */
    hdrl_pos = ftell(fp);
    ok = ok && wr_str(fp, "LIST");
    ok = ok && wr_u32le(fp, 0u);
    ok = ok && wr_str(fp, "hdrl");

    /* avih (56 bytes). */
    {
        uint8_t avih[56];
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(avih, 0, sizeof(avih));
        put32le(avih + 0u, micro);              /* dwMicroSecPerFrame */
        put32le(avih + 4u, 0u);                 /* dwMaxBytesPerSec */
        put32le(avih + 8u, 0u);                 /* dwReserved / granularity */
        put32le(avih + 12u, 0x10u);             /* dwFlags: AVIF_HASINDEX */
        put32le(avih + 16u, (uint32_t)frame_count); /* dwTotalFrames */
        put32le(avih + 20u, 0u);                /* dwInitialFrames */
        put32le(avih + 24u, 1u);                /* dwStreams */
        put32le(avih + 28u, 0u);                /* dwSuggestedBufferSize (patched) */
        put32le(avih + 32u, width);
        put32le(avih + 36u, height);
        avih_sugg_pos = ftell(fp) + 8L + 28L;
        ok = ok && wr_str(fp, "avih");
        ok = ok && wr_u32le(fp, (uint32_t)sizeof(avih));
        ok = ok && wr_bytes(fp, avih, sizeof(avih));
    }

    /* LIST strl. */
    strl_pos = ftell(fp);
    ok = ok && wr_str(fp, "LIST");
    ok = ok && wr_u32le(fp, 0u);
    ok = ok && wr_str(fp, "strl");

    /* strh (64 bytes, V2). */
    {
        uint8_t strh[64];
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(strh, 0, sizeof(strh));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(strh + 0u, "vids", 4u);
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(strh + 4u, "MJPG", 4u);
        put32le(strh + 16u, 0u);                        /* dwInitialFrames */
        put32le(strh + 20u, red_den);                   /* dwScale */
        put32le(strh + 24u, red_num);                   /* dwRate */
        put32le(strh + 28u, 0u);                        /* dwStart */
        put32le(strh + 32u, (uint32_t)frame_count);     /* dwLength */
        put32le(strh + 36u, 0u);                        /* dwSuggestedBufferSize (patched) */
        put32le(strh + 40u, UINT32_MAX);                /* dwQuality: -1 */
        put32le(strh + 44u, 0u);                        /* dwSampleSize */
        put16le(strh + 48u, 0u);                        /* rcFrame.left */
        put16le(strh + 50u, 0u);                        /* rcFrame.top */
        put16le(strh + 52u, (uint16_t)(width & 0xFFFFu));
        put16le(strh + 54u, (uint16_t)(height & 0xFFFFu));
        strh_sugg_pos = ftell(fp) + 8L + 36L;
        ok = ok && wr_str(fp, "strh");
        ok = ok && wr_u32le(fp, (uint32_t)sizeof(strh));
        ok = ok && wr_bytes(fp, strh, sizeof(strh));
    }

    /* strf: BITMAPINFOHEADER (40 bytes). */
    {
        uint8_t strf[40];
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(strf, 0, sizeof(strf));
        put32le(strf + 0u, 40u);
        put32le(strf + 4u, width);
        put32le(strf + 8u, height);
        put16le(strf + 12u, 1u);  /* biPlanes */
        put16le(strf + 14u, 24u); /* biBitCount */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(strf + 16u, "MJPG", 4u);
        put32le(strf + 20u, 0u); /* biSizeImage */
        ok = ok && wr_str(fp, "strf");
        ok = ok && wr_u32le(fp, (uint32_t)sizeof(strf));
        ok = ok && wr_bytes(fp, strf, sizeof(strf));
    }

    /* LIST movi. */
    movi_pos = ftell(fp);
    movi_fourcc_pos = movi_pos + 8L;
    ok = ok && wr_str(fp, "LIST");
    ok = ok && wr_u32le(fp, 0u);
    ok = ok && wr_str(fp, "movi");

    /* Frames: encode one at a time, stream to file. */
    for (i = 0; ok && i < frame_count; ++i) {
        long chunk_pos;
        uint64_t idx_off64;

        fc_buffer_reset(&jpg);
        st = fc_jpeg_encode(frames[i], &jpg, 90);
        if (st != FC_OK) {
            ok = 0;
            break;
        }
        if (jpg.len > (size_t)UINT32_MAX) {
            st = FC_ERR_OVERFLOW;
            ok = 0;
            break;
        }
        chunk_pos = ftell(fp);
        if (chunk_pos < 0L || movi_fourcc_pos < 0L || chunk_pos < movi_fourcc_pos) {
            st = FC_ERR_IO;
            ok = 0;
            break;
        }
        idx_off64 = (uint64_t)(chunk_pos - movi_fourcc_pos);
        if (idx_off64 > (uint64_t)UINT32_MAX) {
            st = FC_ERR_OVERFLOW;
            ok = 0;
            break;
        }
        ok = ok && wr_str(fp, "00dc");
        ok = ok && wr_u32le(fp, (uint32_t)jpg.len);
        ok = ok && wr_bytes(fp, jpg.data, jpg.len);
        if ((jpg.len & 1u) != 0u) {
            ok = ok && wr_bytes(fp, "\0", 1u);
        }
        if (jpg.len > (size_t)max_frame) {
            max_frame = (uint32_t)jpg.len;
        }
        if (ok) {
            st = fc_buffer_append(&idx, "00dc", 4u);
            if (st == FC_OK) {
                st = fc_buffer_append_u32le(&idx, 0x10u); /* AVIIF_KEYFRAME */
            }
            if (st == FC_OK) {
                st = fc_buffer_append_u32le(&idx, (uint32_t)idx_off64);
            }
            if (st == FC_OK) {
                st = fc_buffer_append_u32le(&idx, (uint32_t)jpg.len);
            }
            if (st != FC_OK) {
                ok = 0;
            }
        }
    }

    if (ok) {
        long movi_end = ftell(fp);
        long file_end;
        /* movi LIST size. RIFF chunk sizes are 32-bit fields: a span
         * past UINT32_MAX must fail rather than truncate here. */
        if (movi_pos >= 0L && movi_end >= movi_pos + 8L) {
            uint64_t movi_size = (uint64_t)(movi_end - movi_pos - 8L);
            if (movi_size > (uint64_t)UINT32_MAX) {
                st = FC_ERR_OVERFLOW;
                ok = 0;
            } else {
                ok = ok && patch_u32le(fp, movi_pos + 4L, (uint32_t)movi_size);
            }
        } else {
            ok = 0;
        }
        /* idx1. */
        if (ok) {
            if (idx.len > (size_t)UINT32_MAX) {
                st = FC_ERR_OVERFLOW;
                ok = 0;
            } else {
                ok = ok && wr_str(fp, "idx1");
                ok = ok && wr_u32le(fp, (uint32_t)idx.len);
                ok = ok && wr_bytes(fp, idx.data, idx.len);
            }
        }
        file_end = ftell(fp);
        if (ok && file_end >= 8L) {
            uint64_t riff_size = (uint64_t)(file_end - 8L);
            if (riff_size > (uint64_t)UINT32_MAX) {
                st = FC_ERR_OVERFLOW;
                ok = 0;
            } else {
                ok = ok && patch_u32le(fp, 4L, (uint32_t)riff_size);
            }
        } else if (ok) {
            ok = 0;
        }
        if (ok && hdrl_pos >= 0L && movi_pos > hdrl_pos) {
            uint64_t hdrl_size = (uint64_t)(movi_pos - hdrl_pos - 8L);
            if (hdrl_size > (uint64_t)UINT32_MAX) {
                st = FC_ERR_OVERFLOW;
                ok = 0;
            } else {
                ok = ok && patch_u32le(fp, hdrl_pos + 4L, (uint32_t)hdrl_size);
            }
        } else if (ok) {
            ok = 0;
        }
        if (ok && strl_pos >= 0L && movi_pos > strl_pos) {
            uint64_t strl_size = (uint64_t)(movi_pos - strl_pos - 8L);
            if (strl_size > (uint64_t)UINT32_MAX) {
                st = FC_ERR_OVERFLOW;
                ok = 0;
            } else {
                ok = ok && patch_u32le(fp, strl_pos + 4L, (uint32_t)strl_size);
            }
        } else if (ok) {
            ok = 0;
        }
        if (ok && avih_sugg_pos >= 0L) {
            ok = ok && patch_u32le(fp, avih_sugg_pos, max_frame);
        }
        if (ok && strh_sugg_pos >= 0L) {
            ok = ok && patch_u32le(fp, strh_sugg_pos, max_frame);
        }
        if (!ok && st == FC_OK) {
            st = FC_ERR_IO;
        }
    }

    if (!ok && st == FC_OK) {
        st = FC_ERR_IO;
    }

    if (fclose(fp) != 0 && st == FC_OK) {
        st = FC_ERR_IO;
    }
    fp = NULL;

    if (st != FC_OK) {
        (void)remove(path);
    }
    fc_buffer_free(&jpg);
    fc_buffer_free(&idx);
    return st;
}
