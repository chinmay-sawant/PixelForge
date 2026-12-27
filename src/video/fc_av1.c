#include "framecore/fc_av1.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"
#include <stdint.h>

#include <string.h>

/* AV1 low-overhead bitstream probing (evaluation tier).
 *
 * Walks the OBU stream, parses sequence headers (§5.5.1 of the AV1 spec) up
 * to max_frame_width/height, and stops at the first frame-bearing OBU.
 * Frame data is never entropy-decoded; fc_av1_decode_frame always returns
 * FC_ERR_UNSUPPORTED. See docs/eval_av1.md. */

#define FC_AV1_OBU_SEQUENCE_HEADER 1u
#define FC_AV1_OBU_TEMPORAL_DELIMITER 2u
#define FC_AV1_OBU_FRAME_HEADER 3u
#define FC_AV1_OBU_TILE_GROUP 4u
#define FC_AV1_OBU_METADATA 5u
#define FC_AV1_OBU_FRAME 6u
#define FC_AV1_OBU_PADDING 15u

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bit_pos;
    fc_status_t error; /* first error encountered, FC_OK while healthy */
} fc_av1_bits_t;

static uint32_t fc_av1_bits_read(fc_av1_bits_t *br, uint32_t count)
{
    uint32_t value = 0;
    uint32_t i;

    if (br->error != FC_OK) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        size_t byte_index = br->bit_pos / 8u;
        uint32_t bit_index;
        uint32_t bit;

        if (byte_index >= br->len) {
            br->error = FC_ERR_TRUNCATED;
            return 0;
        }
        bit_index = 7u - (uint32_t)(br->bit_pos % 8u);
        bit = (uint32_t)((br->data[byte_index] >> bit_index) & 1u);
        value = (value << 1u) | bit;
        br->bit_pos++;
    }
    return value;
}

/* AV1 uvlc(): count leading zero bits, then read that many suffix bits.
 * Value is (2^leading - 1) + suffix. Leading counts above 32 are rejected. */
static uint64_t fc_av1_bits_read_uvlc(fc_av1_bits_t *br)
{
    uint32_t leading = 0;
    uint64_t suffix = 0;

    for (;;) {
        uint32_t bit = fc_av1_bits_read(br, 1u);

        if (br->error != FC_OK) {
            return 0;
        }
        if (bit != 0u) {
            break;
        }
        leading++;
        if (leading > 32u) {
            br->error = FC_ERR_INVALID_FORMAT;
            return 0;
        }
    }
    if (leading > 0u) {
        suffix = (uint64_t)fc_av1_bits_read(br, leading);
        if (br->error != FC_OK) {
            return 0;
        }
    }
    return ((UINT64_C(1) << leading) - UINT64_C(1)) + suffix;
}

static uint64_t fc_av1_gcd_u64(uint64_t a, uint64_t b)
{
    while (b != 0u) {
        uint64_t r = a % b;

        a = b;
        b = r;
    }
    return a == 0u ? 1u : a;
}

/* AV1 leb128(): 7 payload bits per byte, little-endian groups, high bit is
 * the continuation flag, at most 8 bytes. */
static fc_status_t fc_av1_read_leb128(const uint8_t *data, size_t len, size_t *pos,
                                      uint64_t *out)
{
    uint64_t value = 0;
    uint32_t i;

    for (i = 0; i < 8u; i++) {
        uint8_t byte;

        if (*pos >= len) {
            return FC_ERR_TRUNCATED;
        }
        byte = data[*pos];
        *pos += 1u;
        if (i == 7u && (byte & 0x80u) != 0u) {
            return FC_ERR_INVALID_FORMAT; /* would need a 9th byte */
        }
        value |= (uint64_t)(byte & 0x7fu) << (7u * i);
        if ((byte & 0x80u) == 0u) {
            *out = value;
            return FC_OK;
        }
    }
    return FC_ERR_INVALID_FORMAT;
}

/* Parses a sequence_header_obu payload (§5.5.1) as far as the frame size
 * fields. Trailing fields of the OBU are not parsed. */
static fc_status_t fc_av1_parse_sequence_header(const uint8_t *payload, size_t len,
                                                uint32_t *width, uint32_t *height,
                                                uint32_t *fps_num, uint32_t *fps_den)
{
    fc_av1_bits_t br;
    uint32_t profile;
    uint32_t reduced_still_picture_header;
    int timing_info_present = 0;
    int equal_picture_count = 0;
    int decoder_model_info_present = 0;
    int initial_display_delay_present = 0;
    uint32_t num_units_in_tick = 0;
    uint32_t time_scale = 0;
    uint64_t num_ticks_per_picture = 1;
    uint32_t buffer_delay_length = 0;
    uint32_t frame_width_bits;
    uint32_t frame_height_bits;
    uint32_t max_width;
    uint32_t max_height;

    br.data = payload;
    br.len = len;
    br.bit_pos = 0;
    br.error = FC_OK;

    profile = fc_av1_bits_read(&br, 3u);
    if (br.error == FC_OK && profile > 2u) {
        return FC_ERR_INVALID_FORMAT;
    }
    (void)fc_av1_bits_read(&br, 1u); /* still_picture */
    reduced_still_picture_header = fc_av1_bits_read(&br, 1u);
    if (br.error != FC_OK) {
        return br.error;
    }

    if (reduced_still_picture_header != 0u) {
        /* timing/decoder-model/initial-display-delay and the operating
           point list are inferred: one operating point, idc 0. */
        uint32_t seq_level_idx = fc_av1_bits_read(&br, 5u);

        if (seq_level_idx > 7u) {
            (void)fc_av1_bits_read(&br, 1u); /* seq_tier[0]: levels > 3.3 */
        }
    } else {
        timing_info_present = fc_av1_bits_read(&br, 1u) != 0u;
        if (timing_info_present) {
            num_units_in_tick = fc_av1_bits_read(&br, 32u);
            time_scale = fc_av1_bits_read(&br, 32u);
            equal_picture_count = fc_av1_bits_read(&br, 1u) != 0;
            if (equal_picture_count) {
                /* num_ticks_per_picture_minus_1 uvlc() */
                num_ticks_per_picture = fc_av1_bits_read_uvlc(&br) + 1u;
            }
            decoder_model_info_present = fc_av1_bits_read(&br, 1u) != 0u;
            if (decoder_model_info_present) {
                buffer_delay_length = fc_av1_bits_read(&br, 5u) + 1u;
                (void)fc_av1_bits_read(&br, 32u); /* num_units_in_decoding_order_minus_1 */
                (void)fc_av1_bits_read(&br, 4u);  /* frame_presentation_time_length_minus_1 */
            }
        }
        initial_display_delay_present = fc_av1_bits_read(&br, 1u) != 0u;
        {
            uint32_t operating_points = fc_av1_bits_read(&br, 5u) + 1u;
            uint32_t op;

            for (op = 0; op < operating_points; op++) {
                uint32_t operating_point_idc;
                uint32_t seq_level_idx;

                if (br.error != FC_OK) {
                    return br.error;
                }
                operating_point_idc = fc_av1_bits_read(&br, 12u);
                seq_level_idx = fc_av1_bits_read(&br, 5u);
                if (seq_level_idx > 7u) {
                    (void)fc_av1_bits_read(&br, 1u); /* seq_tier[op] */
                }
                if (decoder_model_info_present) {
                    if (fc_av1_bits_read(&br, 1u) != 0u) {
                        (void)fc_av1_bits_read(&br, buffer_delay_length); /* decoder_buffer_delay */
                        (void)fc_av1_bits_read(&br, buffer_delay_length); /* encoder_buffer_delay */
                        (void)fc_av1_bits_read(&br, 1u);                  /* low_delay_mode_flag */
                    }
                }
                if (initial_display_delay_present) {
                    if (operating_point_idc == 0u || fc_av1_bits_read(&br, 1u) != 0u) {
                        (void)fc_av1_bits_read(&br, 4u); /* initial_display_delay_minus_1 */
                    }
                }
            }
        }
    }
    if (br.error != FC_OK) {
        return br.error;
    }

    frame_width_bits = fc_av1_bits_read(&br, 4u) + 1u;
    frame_height_bits = fc_av1_bits_read(&br, 4u) + 1u;
    max_width = fc_av1_bits_read(&br, frame_width_bits) + 1u;
    max_height = fc_av1_bits_read(&br, frame_height_bits) + 1u;
    if (br.error != FC_OK) {
        return br.error;
    }
    if (max_width > FC_IMAGE_MAX_DIMENSION || max_height > FC_IMAGE_MAX_DIMENSION ||
        (uint64_t)max_width * (uint64_t)max_height > (uint64_t)FC_IMAGE_MAX_PIXELS) {
        return FC_ERR_INVALID_FORMAT;
    }

    *width = max_width;
    *height = max_height;
    *fps_num = 0;
    *fps_den = 0;
    if (timing_info_present && equal_picture_count && num_units_in_tick != 0u &&
        time_scale != 0u && num_ticks_per_picture != 0u &&
        (uint64_t)num_units_in_tick <= UINT64_MAX / num_ticks_per_picture) {
        uint64_t fps_num64 = (uint64_t)time_scale;
        uint64_t fps_den64 = (uint64_t)num_units_in_tick * num_ticks_per_picture;
        uint64_t gcd = fc_av1_gcd_u64(fps_num64, fps_den64);

        fps_num64 /= gcd;
        fps_den64 /= gcd;
        if (fps_num64 <= (uint64_t)UINT32_MAX && fps_den64 <= (uint64_t)UINT32_MAX) {
            *fps_num = (uint32_t)fps_num64;
            *fps_den = (uint32_t)fps_den64;
        }
        /* Values that still overflow uint32 after reduction are reported as
           unknown (0/0) rather than saturated. */
    }
    return FC_OK;
}

static void fc_av1_fill_info(fc_video_stream_info_t *out, uint32_t width, uint32_t height,
                             uint32_t fps_num, uint32_t fps_den)
{
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    out->codec = FC_VIDEO_CODEC_AV1;
    out->is_audio = 0;
    out->width = width;
    out->height = height;
    out->fps_num = fps_num;
    out->fps_den = fps_den;
    out->duration_us = -1;
    out->codec_private = NULL;
    out->codec_private_size = 0;
}

fc_status_t fc_av1_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out)
{
    size_t pos = 0;
    int have_sequence_header = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t fps_num = 0;
    uint32_t fps_den = 0;

    if (data == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }

    while (pos < len) {
        uint8_t header = data[pos];
        uint32_t obu_type;
        int extension_flag;
        int has_size_field;
        uint64_t obu_size;
        const uint8_t *payload;
        size_t payload_len;

        pos++;
        if ((header & 0x80u) != 0u) {
            return FC_ERR_INVALID_FORMAT; /* forbidden bit must be 0 */
        }
        obu_type = (uint32_t)((header >> 3u) & 0x0fu);
        extension_flag = (header & 0x04u) != 0u;
        has_size_field = (header & 0x02u) != 0u;
        if ((header & 0x01u) != 0u) {
            return FC_ERR_INVALID_FORMAT; /* reserved bit must be 0 */
        }
        if (extension_flag) {
            uint8_t extension_header;

            if (pos >= len) {
                return FC_ERR_TRUNCATED;
            }
            extension_header = data[pos];
            pos++;
            /* temporal_id f(3), spatial_id f(2), reserved f(3) must be 0 */
            if ((extension_header & 0x07u) != 0u) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
        if (has_size_field) {
            fc_status_t status = fc_av1_read_leb128(data, len, &pos, &obu_size);

            if (status != FC_OK) {
                return status;
            }
            if (obu_size > (uint64_t)(len - pos)) {
                return FC_ERR_TRUNCATED;
            }
        } else {
            obu_size = (uint64_t)(len - pos);
        }
        payload = data + pos;
        payload_len = (size_t)obu_size;

        switch (obu_type) {
        case FC_AV1_OBU_SEQUENCE_HEADER: {
            fc_status_t status =
                fc_av1_parse_sequence_header(payload, payload_len, &width, &height,
                                             &fps_num, &fps_den);

            if (status != FC_OK) {
                return status;
            }
            have_sequence_header = 1; /* last header before a frame wins */
            break;
        }
        case FC_AV1_OBU_FRAME_HEADER: /* uncompressed_header not parsed */
        case FC_AV1_OBU_TILE_GROUP:   /* frame data; stops the walk too */
        case FC_AV1_OBU_FRAME:        /* contains frame header + tile group */
            if (!have_sequence_header) {
                return FC_ERR_INVALID_FORMAT;
            }
            fc_av1_fill_info(out, width, height, fps_num, fps_den);
            return FC_OK;
        case FC_AV1_OBU_TEMPORAL_DELIMITER:
        case FC_AV1_OBU_METADATA:
        case FC_AV1_OBU_PADDING:
            break;
        default: /* reserved type (0, 7-14): skippable only with a size */
            if (!has_size_field) {
                return FC_ERR_INVALID_FORMAT;
            }
            break;
        }
        pos += payload_len;
    }

    if (!have_sequence_header) {
        return FC_ERR_INVALID_FORMAT;
    }
    fc_av1_fill_info(out, width, height, fps_num, fps_den);
    return FC_OK;
}

fc_status_t fc_av1_decode_frame(const uint8_t *data, size_t len, fc_image_t **out)
{
    (void)data;
    (void)len;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    return FC_ERR_UNSUPPORTED;
}
