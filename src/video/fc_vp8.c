#include "framecore/fc_vp8.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"
#include <stdint.h>

#include <string.h>

/* VP8 header probe (RFC 6386 sections 7, 9, 19).
   The frame tag, keyframe start code (0x9d012a) and the 16-bit width /
   height fields are an *uncompressed* chunk (f(n) fields, sections
   9.1 / 19.1): they are not bool-coded, so the probe reads dimensions
   directly. This matches libvpx output byte for byte (e.g. a 160x120
   keyframe starts b0 3a 00 9d 01 2a a0 00 78 00). The bool decoder
   only starts at the first (control) partition that follows the
   uncompressed chunk, whose size is first_part_size. The compressed
   header fields probed here are all L(n) literals (probability 128)
   in RFC section 19.2 order. Verified against ffmpeg/libvpx IVF
   fixtures: keyframe fields decode as color_space=0, clamping=0,
   segmentation=0, filter_type=0, loop_filter_level=5, sharpness=0,
   log2 partitions=0, y_ac_qi=4; interframe 1 as filter_level=9.
   See docs/eval_vp8.md. */

typedef struct {
    const uint8_t *data; /* first-partition bytes only */
    size_t len;
    size_t byte_pos;   /* next byte to feed bits from (after the 2 init bytes) */
    uint32_t bit_pos;  /* next bit within data[byte_pos], 0 = MSB */
    uint32_t range;    /* 128..255 at entry to fc_vp8_bool_read */
    uint32_t value;    /* 16-bit window: first 2 bytes, then shifted bits */
    fc_status_t error; /* sticky FC_ERR_TRUNCATED past the partition end */
} fc_vp8_bool_decoder_t;

/* RFC 6386 section 7.2 ("bit-at-a-time" form of section 7.3):
   range = 255 and value holds the first 16 stream bits. */
static fc_status_t fc_vp8_bool_init(fc_vp8_bool_decoder_t *d, const uint8_t *data, size_t len)
{
    if (len < 2u) {
        return FC_ERR_TRUNCATED;
    }
    d->data = data;
    d->len = len;
    d->byte_pos = 2u;
    d->bit_pos = 0u;
    d->range = 255u;
    d->value = ((uint32_t)data[0] << 8) | (uint32_t)data[1];
    d->error = FC_OK;
    return FC_OK;
}

static uint32_t fc_vp8_bool_next_bit(fc_vp8_bool_decoder_t *d)
{
    uint32_t bit;
    if (d->error != FC_OK) {
        return 0u;
    }
    if (d->byte_pos >= d->len) {
        d->error = FC_ERR_TRUNCATED;
        return 0u;
    }
    bit = (uint32_t)((d->data[d->byte_pos] >> (7u - d->bit_pos)) & 1u);
    d->bit_pos++;
    if (d->bit_pos == 8u) {
        d->bit_pos = 0u;
        d->byte_pos++;
    }
    return bit;
}

/* Section 7.2/7.3 bool read: prob is the probability of a zero bit
   scaled by 256. On valid streams the bits shifted out of value
   during renormalization are always zero (section 7.2), so keeping
   value in a 16-bit window is lossless there; on garbage it only
   bounds the state. */
static uint32_t fc_vp8_bool_read(fc_vp8_bool_decoder_t *d, uint32_t prob)
{
    uint32_t split;
    uint32_t bit;
    if (d->error != FC_OK) {
        return 0u;
    }
    split = 1u + (((d->range - 1u) * prob) >> 8);
    if (d->value >= (split << 8)) {
        d->value -= split << 8;
        d->range -= split;
        bit = 1u;
    } else {
        d->range = split;
        bit = 0u;
    }
    while (d->range < 128u) {
        d->range <<= 1;
        d->value = ((d->value << 1) | fc_vp8_bool_next_bit(d)) & 0xffffu;
        if (d->error != FC_OK) {
            break;
        }
    }
    return bit;
}

/* L(n): n-bit unsigned literal, bits high to low, each at prob 128. */
static uint32_t fc_vp8_read_literal(fc_vp8_bool_decoder_t *d, uint32_t nbits)
{
    uint32_t value = 0u;
    uint32_t i;
    for (i = 0u; i < nbits; i++) {
        value = (value << 1) | fc_vp8_bool_read(d, 128u);
    }
    return value;
}

/* Magnitude-then-sign delta used by sections 9.4 and 9.6: the caller
   has already read the present/update flag; magnitude width varies
   (6 for loop-filter deltas, 4 for quantizer deltas), sign is L(1)
   with 1 = negative. Values are consumed, not reported. */
static void fc_vp8_skip_delta(fc_vp8_bool_decoder_t *d, uint32_t magnitude_bits)
{
    (void)fc_vp8_read_literal(d, magnitude_bits);
    (void)fc_vp8_read_literal(d, 1u);
}

/* Compressed header in RFC 6386 section 19.2 order, stopping after
   the refresh flags. token_prob_update(), the probability updates
   and all macroblock/coefficient data that follow in the first and
   token partitions are full-decode territory (docs/eval_vp8.md) and
   are deliberately not consumed here. */
static fc_status_t fc_vp8_parse_compressed_header(fc_vp8_bool_decoder_t *d, int is_keyframe)
{
    uint32_t segmentation_enabled;
    uint32_t i;
    uint32_t group;

    if (is_keyframe) {
        (void)fc_vp8_read_literal(d, 1u); /* color_space */
        (void)fc_vp8_read_literal(d, 1u); /* clamping_type */
    }
    segmentation_enabled = fc_vp8_read_literal(d, 1u);
    if (segmentation_enabled != 0u) {
        uint32_t update_map = fc_vp8_read_literal(d, 1u);
        uint32_t update_feature = fc_vp8_read_literal(d, 1u);
        if (update_feature != 0u) {
            (void)fc_vp8_read_literal(d, 1u); /* segment_feature_mode */
            for (i = 0u; i < 4u; i++) {
                if (fc_vp8_read_literal(d, 1u) != 0u) { /* quantizer_update */
                    (void)fc_vp8_read_literal(d, 7u);
                    (void)fc_vp8_read_literal(d, 1u); /* sign */
                }
            }
            for (i = 0u; i < 4u; i++) {
                if (fc_vp8_read_literal(d, 1u) != 0u) { /* loop_filter_update */
                    (void)fc_vp8_read_literal(d, 6u);
                    (void)fc_vp8_read_literal(d, 1u); /* sign */
                }
            }
        }
        if (update_map != 0u) {
            for (i = 0u; i < 3u; i++) {
                if (fc_vp8_read_literal(d, 1u) != 0u) { /* segment_prob_update */
                    (void)fc_vp8_read_literal(d, 8u);
                }
            }
        }
    }
    (void)fc_vp8_read_literal(d, 1u); /* filter_type */
    (void)fc_vp8_read_literal(d, 6u); /* loop_filter_level */
    (void)fc_vp8_read_literal(d, 3u); /* sharpness_level */

    /* mb_lf_adjustments() (section 9.4): unconditional adj flag, then
       per-reference-frame and per-mode delta updates (4 + 4). */
    if (fc_vp8_read_literal(d, 1u) != 0u) {     /* loop_filter_adj_enable */
        if (fc_vp8_read_literal(d, 1u) != 0u) { /* mode_ref_lf_delta_update */
            for (group = 0u; group < 2u; group++) {
                for (i = 0u; i < 4u; i++) {
                    if (fc_vp8_read_literal(d, 1u) != 0u) {
                        fc_vp8_skip_delta(d, 6u);
                    }
                }
            }
        }
    }
    (void)fc_vp8_read_literal(d, 2u); /* log2_nbr_of_dct_partitions */

    /* quant_indices() (section 9.6): y_ac_qi, then 5 optional deltas. */
    (void)fc_vp8_read_literal(d, 7u); /* y_ac_qi */
    for (i = 0u; i < 5u; i++) {
        if (fc_vp8_read_literal(d, 1u) != 0u) { /* delta present */
            fc_vp8_skip_delta(d, 4u);
        }
    }

    if (is_keyframe) {
        (void)fc_vp8_read_literal(d, 1u); /* refresh_entropy_probs */
    } else {
        uint32_t refresh_golden = fc_vp8_read_literal(d, 1u);
        uint32_t refresh_altref = fc_vp8_read_literal(d, 1u);
        if (refresh_golden == 0u) {
            (void)fc_vp8_read_literal(d, 2u); /* copy_buffer_to_golden */
        }
        if (refresh_altref == 0u) {
            (void)fc_vp8_read_literal(d, 2u); /* copy_buffer_to_alternate */
        }
        (void)fc_vp8_read_literal(d, 1u); /* sign_bias_golden */
        (void)fc_vp8_read_literal(d, 1u); /* sign_bias_alternate */
        (void)fc_vp8_read_literal(d, 1u); /* refresh_entropy_probs */
        (void)fc_vp8_read_literal(d, 1u); /* refresh_last */
    }
    return d->error;
}

fc_status_t fc_vp8_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out)
{
    fc_vp8_bool_decoder_t decoder;
    fc_status_t st;
    uint32_t tag;
    uint32_t version;
    uint32_t show_frame;
    uint32_t first_part_size;
    size_t uncompressed_size;
    int is_keyframe;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    out->codec = FC_VIDEO_CODEC_VP8;
    out->duration_us = -1;

    if (len < 3u) {
        return FC_ERR_TRUNCATED;
    }
    /* Frame tag (section 19.1): 1-bit type, 3-bit version, 1-bit
       show_frame, 19-bit first-partition size, little-endian. */
    tag = (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16);
    is_keyframe = (tag & 1u) == 0u;
    version = (tag >> 1) & 7u;
    show_frame = (tag >> 4) & 1u;
    first_part_size = (tag >> 5) & 0x7ffffu;
    /* show_frame is parsed but does not gate probing: a hidden frame
       still carries a full header (above all a keyframe's size). */
    (void)show_frame;
    if (version > 3u) {
        return FC_ERR_INVALID_FORMAT;
    }

    uncompressed_size = is_keyframe ? 10u : 3u;
    if (is_keyframe) {
        uint32_t width;
        uint32_t height;
        if (len < uncompressed_size) {
            return FC_ERR_TRUNCATED;
        }
        /* Start code and size fields are plain bytes here, before
           the bool decoder starts (sections 9.1 / 19.1). */
        if (data[3] != 0x9du || data[4] != 0x01u || data[5] != 0x2au) {
            return FC_ERR_INVALID_FORMAT;
        }
        width = ((uint32_t)data[6] | ((uint32_t)data[7] << 8)) & 0x3fffu;
        height = ((uint32_t)data[8] | ((uint32_t)data[9] << 8)) & 0x3fffu;
        /* Top 2 bits of each field are the display scale, ignored. */
        if (width == 0u || height == 0u || fc_image_validate_dimensions(width, height) != FC_OK) {
            return FC_ERR_INVALID_FORMAT;
        }
        out->width = width;
        out->height = height;
    }
    /* Interframes carry no size in their header: width/height stay 0
       and come from the preceding keyframe in a real stream. */

    /* The first partition must be fully present: the bool decoder is
       bounded to it, and a header claiming bytes past len is cut. */
    if (first_part_size < 2u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((size_t)first_part_size > len - uncompressed_size) {
        return FC_ERR_TRUNCATED;
    }
    st = fc_vp8_bool_init(&decoder, data + uncompressed_size, (size_t)first_part_size);
    if (st != FC_OK) {
        return st;
    }
    return fc_vp8_parse_compressed_header(&decoder, is_keyframe);
}

fc_status_t fc_vp8_decode_frame(const uint8_t *data, size_t len, fc_image_t **out)
{
    (void)len;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    return FC_ERR_UNSUPPORTED;
}
