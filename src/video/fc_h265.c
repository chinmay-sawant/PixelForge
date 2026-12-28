#include "framecore/fc_h265.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"
#include <stdint.h>

#include <string.h>

/* H.265 (HEVC) stream probing: NAL splitting (Annex B and hvcc
 * length-prefixed), VPS/SPS/PPS header parsing, dimensions from the
 * SPS (after conformance-window crop) and frame rate from VUI timing.
 * Slice decoding is not implemented; see docs/eval_h265.md.
 *
 * Parses are deliberately partial where the output does not need the
 * rest of the syntax:
 * - VPS: fields up to and including profile_tier_level; the remaining
 *   ordering/layer-id/extension fields are not read.
 * - SPS: read through vui_timing_info_present (timing fields read,
 *   then stop). HRD parameters and the rest of VUI are not read.
 * - PPS: first 16 syntax elements, then stop.
 * RBSP trailing bits are therefore not validated. Every bit read is
 * bounds-checked and emulation-prevention bytes (00 00 03) are removed
 * on the fly by the bit reader, so no RBSP copy is allocated. */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;       /* next raw byte to fetch */
    uint8_t cur;      /* byte being consumed bit by bit */
    int bits_left;
    uint32_t zeros;   /* consecutive 0x00 RBSP bytes fetched so far */
} fc_br_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t fps_num;
    uint32_t fps_den;
} fc_h265_sps_info_t;

typedef struct {
    int have_sps;
    fc_h265_sps_info_t sps;
    fc_status_t sps_error; /* last SPS parse error, when have_sps == 0 */
    int seen_sps;
} fc_h265_probe_state_t;

static fc_status_t fc_br_next_byte(fc_br_t *br, uint8_t *out)
{
    while (br->pos < br->len) {
        uint8_t b = br->data[br->pos++];
        if (br->zeros >= 2 && b == 0x03) {
            /* Emulation-prevention byte: drop it and keep fetching. */
            br->zeros = 0;
            continue;
        }
        br->zeros = (b == 0) ? br->zeros + 1 : 0;
        *out = b;
        return FC_OK;
    }
    return FC_ERR_TRUNCATED;
}

static fc_status_t fc_br_bit(fc_br_t *br, uint32_t *out)
{
    if (br->bits_left == 0) {
        fc_status_t st = fc_br_next_byte(br, &br->cur);
        if (st != FC_OK) {
            return st;
        }
        br->bits_left = 8;
    }
    *out = (uint32_t)(br->cur >> 7);
    br->cur = (uint8_t)(br->cur << 1);
    br->bits_left--;
    return FC_OK;
}

static fc_status_t fc_br_bits(fc_br_t *br, uint32_t nbits, uint32_t *out)
{
    uint64_t value = 0;
    uint32_t i;
    fc_status_t st;
    for (i = 0; i < nbits; i++) {
        uint32_t bit = 0;
        st = fc_br_bit(br, &bit);
        if (st != FC_OK) {
            return st;
        }
        value = (value << 1) | bit;
    }
    *out = (uint32_t)value;
    return FC_OK;
}

static fc_status_t fc_br_skip_bits(fc_br_t *br, uint32_t nbits)
{
    uint32_t dummy = 0;
    while (nbits > 0) {
        uint32_t chunk = nbits > 32 ? 32 : nbits;
        fc_status_t st = fc_br_bits(br, chunk, &dummy);
        if (st != FC_OK) {
            return st;
        }
        nbits -= chunk;
    }
    return FC_OK;
}

static fc_status_t fc_br_ue(fc_br_t *br, uint32_t *out)
{
    uint32_t leading_zeros = 0;
    uint32_t suffix = 0;
    uint64_t value;
    fc_status_t st;
    for (;;) {
        uint32_t bit = 0;
        st = fc_br_bit(br, &bit);
        if (st != FC_OK) {
            return st;
        }
        if (bit) {
            break;
        }
        leading_zeros++;
        if (leading_zeros > 31) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    if (leading_zeros > 0) {
        st = fc_br_bits(br, leading_zeros, &suffix);
        if (st != FC_OK) {
            return st;
        }
    }
    value = ((UINT64_C(1) << leading_zeros) - 1) + suffix;
    if (value > UINT32_MAX) {
        return FC_ERR_INVALID_FORMAT;
    }
    *out = (uint32_t)value;
    return FC_OK;
}

static fc_status_t fc_br_se(fc_br_t *br, int32_t *out)
{
    uint32_t code_num = 0;
    fc_status_t st = fc_br_ue(br, &code_num);
    if (st != FC_OK) {
        return st;
    }
    if (code_num % 2 == 1) {
        *out = (int32_t)((code_num + 1) / 2);
    } else {
        *out = -(int32_t)(code_num / 2);
    }
    return FC_OK;
}

static fc_status_t fc_br_skip_ue(fc_br_t *br)
{
    uint32_t dummy = 0;
    return fc_br_ue(br, &dummy);
}

/* Initializes a reader over the RBSP following the 2-byte NAL header and
 * validates forbidden_zero_bit / the expected NAL unit type. */
static fc_status_t fc_h265_br_init(fc_br_t *br, const uint8_t *nal, size_t len,
                                   uint32_t expected_type)
{
    uint32_t type;
    if (!nal || len < 2) {
        return FC_ERR_TRUNCATED;
    }
    if ((nal[0] & 0x80u) != 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    type = ((uint32_t)nal[0] >> 1) & 0x3fu;
    if (type != expected_type) {
        return FC_ERR_INVALID_FORMAT;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(br, 0, sizeof(*br));
    br->data = nal;
    br->len = len;
    br->pos = 2;
    return FC_OK;
}

/* One profile_tier_level profile block: space/tier/profile_idc,
 * 32 compatibility flags and the 48 constraint bits (which include the
 * inbld flag in the current syntax; the breakdown into reserved and
 * named constraint flags varies by profile but the total is 48 bits). */
static fc_status_t fc_h265_ptl_profile(fc_br_t *br)
{
    fc_status_t st;
    st = fc_br_skip_bits(br, 2 + 1 + 5 + 32);
    if (st != FC_OK) {
        return st;
    }
    return fc_br_skip_bits(br, 48);
}

static fc_status_t fc_h265_ptl(fc_br_t *br, uint32_t max_sub_layers_minus1)
{
    uint32_t sub_profile_present[7] = {0};
    uint32_t sub_level_present[7] = {0};
    uint32_t i;
    fc_status_t st;
    if (max_sub_layers_minus1 > 7) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_h265_ptl_profile(br);
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(br, 8); /* general_level_idc */
    if (st != FC_OK) return st;
    for (i = 0; i < max_sub_layers_minus1; i++) {
        st = fc_br_bits(br, 1, &sub_profile_present[i]);
        if (st != FC_OK) return st;
        st = fc_br_bits(br, 1, &sub_level_present[i]);
        if (st != FC_OK) return st;
    }
    if (max_sub_layers_minus1 > 0) {
        for (i = max_sub_layers_minus1; i < 8; i++) {
            st = fc_br_skip_bits(br, 2); /* reserved_zero_2bits */
            if (st != FC_OK) return st;
        }
    }
    for (i = 0; i < max_sub_layers_minus1; i++) {
        if (sub_profile_present[i]) {
            st = fc_h265_ptl_profile(br);
            if (st != FC_OK) return st;
        }
        if (sub_level_present[i]) {
            st = fc_br_skip_bits(br, 8); /* sub_layer_level_idc */
            if (st != FC_OK) return st;
        }
    }
    return FC_OK;
}

static fc_status_t fc_h265_parse_vps(const uint8_t *nal, size_t len)
{
    fc_br_t br;
    uint32_t max_sub_layers_minus1 = 0;
    fc_status_t st = fc_h265_br_init(&br, nal, len, 32 /* VPS */);
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 4 + 1 + 1 + 6); /* id, base flags, max_layers_minus1 */
    if (st != FC_OK) return st;
    st = fc_br_bits(&br, 3, &max_sub_layers_minus1);
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1 + 16); /* temporal nesting, reserved */
    if (st != FC_OK) return st;
    /* Parsed-enough: stop after profile_tier_level (see file comment). */
    return fc_h265_ptl(&br, max_sub_layers_minus1);
}

static uint64_t fc_h265_gcd64(uint64_t a, uint64_t b)
{
    while (b != 0) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static fc_status_t fc_h265_parse_sps(const uint8_t *nal, size_t len,
                                     fc_h265_sps_info_t *out)
{
    fc_br_t br;
    uint32_t max_sub_layers_minus1 = 0;
    uint32_t chroma_format_idc = 0;
    uint32_t separate_colour_plane = 0;
    uint32_t pic_width = 0;
    uint32_t pic_height = 0;
    uint32_t crop_left = 0, crop_right = 0, crop_top = 0, crop_bottom = 0;
    uint32_t log2_max_pic_order_cnt_lsb = 0;
    uint32_t num_short_term_ref_pic_sets = 0;
    uint32_t num_delta_pocs[64] = {0};
    uint32_t width, height;
    uint32_t i;
    fc_status_t st;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    st = fc_h265_br_init(&br, nal, len, 33 /* SPS */);
    if (st != FC_OK) return st;

    st = fc_br_skip_bits(&br, 4); /* sps_video_parameter_set_id */
    if (st != FC_OK) return st;
    st = fc_br_bits(&br, 3, &max_sub_layers_minus1);
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* temporal_id_nesting_flag */
    if (st != FC_OK) return st;
    st = fc_h265_ptl(&br, max_sub_layers_minus1);
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* sps_seq_parameter_set_id */
    if (st != FC_OK) return st;
    st = fc_br_ue(&br, &chroma_format_idc);
    if (st != FC_OK) return st;
    if (chroma_format_idc > 3) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (chroma_format_idc == 3) {
        st = fc_br_bits(&br, 1, &separate_colour_plane);
        if (st != FC_OK) return st;
    }
    st = fc_br_ue(&br, &pic_width);
    if (st != FC_OK) return st;
    st = fc_br_ue(&br, &pic_height);
    if (st != FC_OK) return st;
    if (pic_width == 0 || pic_height == 0 || pic_width > FC_IMAGE_MAX_DIMENSION ||
        pic_height > FC_IMAGE_MAX_DIMENSION) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_br_bits(&br, 1, &i); /* conformance_window_flag */
    if (st != FC_OK) return st;
    if (i) {
        st = fc_br_ue(&br, &crop_left);
        if (st != FC_OK) return st;
        st = fc_br_ue(&br, &crop_right);
        if (st != FC_OK) return st;
        st = fc_br_ue(&br, &crop_top);
        if (st != FC_OK) return st;
        st = fc_br_ue(&br, &crop_bottom);
        if (st != FC_OK) return st;
    }
    st = fc_br_skip_ue(&br); /* bit_depth_luma_minus8 */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* bit_depth_chroma_minus8 */
    if (st != FC_OK) return st;
    st = fc_br_ue(&br, &i); /* log2_max_pic_order_cnt_lsb_minus4 */
    if (st != FC_OK) return st;
    if (i > 12u) {
        /* i + 4 must not exceed 16; checking i first also prevents the
         * addition wrapping past UINT32_MAX back into the valid range. */
        return FC_ERR_INVALID_FORMAT;
    }
    log2_max_pic_order_cnt_lsb = i + 4;
    if (log2_max_pic_order_cnt_lsb > 16) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_br_bits(&br, 1, &i); /* ordering_info_present_flag */
    if (st != FC_OK) return st;
    {
        uint32_t first = i ? 0 : max_sub_layers_minus1;
        uint32_t layer;
        for (layer = first; layer <= max_sub_layers_minus1; layer++) {
            st = fc_br_skip_ue(&br); /* max_dec_pic_buffering_minus1 */
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br); /* max_num_reorder_pics */
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br); /* max_latency_increase_plus1 */
            if (st != FC_OK) return st;
        }
    }
    st = fc_br_skip_ue(&br); /* log2_min_luma_coding_block_size_minus3 */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* log2_diff_max_min_luma_coding_block_size */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* log2_min_luma_transform_block_size_minus2 */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* log2_diff_max_min_luma_transform_block_size */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* max_transform_hierarchy_depth_inter */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* max_transform_hierarchy_depth_intra */
    if (st != FC_OK) return st;
    st = fc_br_bits(&br, 1, &i); /* scaling_list_enabled_flag */
    if (st != FC_OK) return st;
    if (i) {
        st = fc_br_bits(&br, 1, &i); /* sps_scaling_list_data_present_flag */
        if (st != FC_OK) return st;
        if (i) {
            /* scaling_list_data() is a long bitstream to skip correctly;
             * streams carrying explicit lists cannot be probed past this
             * point here. See docs/eval_h265.md. */
            return FC_ERR_UNSUPPORTED;
        }
        /* Enabled with no explicit data: the default lists apply and no
         * bits follow, so parsing can continue. */
    }
    st = fc_br_skip_bits(&br, 1); /* amp_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* sample_adaptive_offset_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_bits(&br, 1, &i); /* pcm_enabled_flag */
    if (st != FC_OK) return st;
    if (i) {
        st = fc_br_skip_bits(&br, 4 + 4);
        if (st != FC_OK) return st;
        st = fc_br_skip_ue(&br);
        if (st != FC_OK) return st;
        st = fc_br_skip_ue(&br);
        if (st != FC_OK) return st;
        st = fc_br_skip_bits(&br, 1); /* pcm_loop_filter_disabled_flag */
        if (st != FC_OK) return st;
    }
    st = fc_br_ue(&br, &num_short_term_ref_pic_sets);
    if (st != FC_OK) return st;
    if (num_short_term_ref_pic_sets > 64) {
        return FC_ERR_INVALID_FORMAT;
    }
    for (i = 0; i < num_short_term_ref_pic_sets; i++) {
        uint32_t prediction = 0;
        if (i != 0) {
            st = fc_br_bits(&br, 1, &prediction); /* inter_ref_pic_set_prediction_flag */
            if (st != FC_OK) return st;
        }
        if (!prediction) {
            uint32_t num_negative = 0, num_positive = 0, j;
            st = fc_br_ue(&br, &num_negative);
            if (st != FC_OK) return st;
            st = fc_br_ue(&br, &num_positive);
            if (st != FC_OK) return st;
            if (num_negative > 64 || num_positive > 64) {
                return FC_ERR_INVALID_FORMAT;
            }
            for (j = 0; j < num_negative; j++) {
                st = fc_br_skip_ue(&br); /* delta_poc_s0_minus1 */
                if (st != FC_OK) return st;
                st = fc_br_skip_bits(&br, 1); /* used_by_curr_pic_s0_flag */
                if (st != FC_OK) return st;
            }
            for (j = 0; j < num_positive; j++) {
                st = fc_br_skip_ue(&br); /* delta_poc_s1_minus1 */
                if (st != FC_OK) return st;
                st = fc_br_skip_bits(&br, 1); /* used_by_curr_pic_s1_flag */
                if (st != FC_OK) return st;
            }
            num_delta_pocs[i] = num_negative + num_positive;
        } else {
            /* In the SPS, delta_idx_minus1 is only present in slice
             * headers; the reference set is the previous one. */
            uint32_t ref_count = num_delta_pocs[i - 1];
            uint32_t count = 0, j;
            st = fc_br_skip_bits(&br, 1); /* delta_rps_sign */
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br); /* abs_delta_rps_minus1 */
            if (st != FC_OK) return st;
            for (j = 0; j <= ref_count; j++) {
                uint32_t used = 0;
                st = fc_br_bits(&br, 1, &used); /* used_by_curr_pic_flag */
                if (st != FC_OK) return st;
                if (used) {
                    count++;
                } else {
                    uint32_t use_delta = 0;
                    st = fc_br_bits(&br, 1, &use_delta); /* use_delta_flag */
                    if (st != FC_OK) return st;
                    if (use_delta) count++;
                }
            }
            num_delta_pocs[i] = count;
        }
    }
    st = fc_br_bits(&br, 1, &i); /* long_term_ref_pics_present_flag */
    if (st != FC_OK) return st;
    if (i) {
        uint32_t num_long_term = 0, j;
        st = fc_br_ue(&br, &num_long_term);
        if (st != FC_OK) return st;
        if (num_long_term > 32) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (j = 0; j < num_long_term; j++) {
            st = fc_br_skip_bits(&br, log2_max_pic_order_cnt_lsb);
            if (st != FC_OK) return st;
            st = fc_br_skip_bits(&br, 1); /* used_by_curr_pic_lt_sps_flag */
            if (st != FC_OK) return st;
        }
    }
    st = fc_br_skip_bits(&br, 1); /* sps_temporal_mvp_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* strong_intra_smoothing_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_bits(&br, 1, &i); /* vui_parameters_present_flag */
    if (st != FC_OK) return st;
    if (i) {
        uint32_t present = 0;
        st = fc_br_bits(&br, 1, &present); /* aspect_ratio_info_present_flag */
        if (st != FC_OK) return st;
        if (present) {
            uint32_t aspect_ratio_idc = 0;
            st = fc_br_bits(&br, 8, &aspect_ratio_idc);
            if (st != FC_OK) return st;
            if (aspect_ratio_idc == 255) {
                st = fc_br_skip_bits(&br, 16 + 16); /* sar_width, sar_height */
                if (st != FC_OK) return st;
            }
        }
        st = fc_br_bits(&br, 1, &present); /* overscan_info_present_flag */
        if (st != FC_OK) return st;
        if (present) {
            st = fc_br_skip_bits(&br, 1); /* overscan_appropriate_flag */
            if (st != FC_OK) return st;
        }
        st = fc_br_bits(&br, 1, &present); /* video_signal_type_present_flag */
        if (st != FC_OK) return st;
        if (present) {
            uint32_t colour_present = 0;
            st = fc_br_skip_bits(&br, 3 + 1); /* video_format, full_range */
            if (st != FC_OK) return st;
            st = fc_br_bits(&br, 1, &colour_present);
            if (st != FC_OK) return st;
            if (colour_present) {
                st = fc_br_skip_bits(&br, 8 + 8 + 8);
                if (st != FC_OK) return st;
            }
        }
        st = fc_br_bits(&br, 1, &present); /* chroma_loc_info_present_flag */
        if (st != FC_OK) return st;
        if (present) {
            st = fc_br_skip_ue(&br);
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br);
            if (st != FC_OK) return st;
        }
        st = fc_br_skip_bits(&br, 1); /* neutral_chroma_indication_flag */
        if (st != FC_OK) return st;
        st = fc_br_skip_bits(&br, 1); /* field_seq_flag */
        if (st != FC_OK) return st;
        st = fc_br_skip_bits(&br, 1); /* frame_field_info_present_flag */
        if (st != FC_OK) return st;
        st = fc_br_bits(&br, 1, &present); /* default_display_window_flag */
        if (st != FC_OK) return st;
        if (present) {
            st = fc_br_skip_ue(&br);
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br);
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br);
            if (st != FC_OK) return st;
            st = fc_br_skip_ue(&br);
            if (st != FC_OK) return st;
        }
        st = fc_br_bits(&br, 1, &present); /* vui_timing_info_present_flag */
        if (st != FC_OK) return st;
        if (present) {
            uint32_t num_units_in_tick = 0, time_scale = 0;
            st = fc_br_bits(&br, 32, &num_units_in_tick);
            if (st != FC_OK) return st;
            st = fc_br_bits(&br, 32, &time_scale);
            if (st != FC_OK) return st;
            if (num_units_in_tick > 0 && time_scale > 0) {
                /* HEVC VUI timing: the tick is a picture interval, so
                 * fps = time_scale / num_units_in_tick. (The x2 factor
                 * in the H.264 field-tick formula does not apply here;
                 * libx265 writes time_scale=25, num_units_in_tick=1 for
                 * a 25 fps stream, matching ffprobe's reported rate.) */
                uint64_t num = time_scale;
                uint64_t den = num_units_in_tick;
                uint64_t g = fc_h265_gcd64(num, den);
                num /= g;
                den /= g;
                if (num > UINT32_MAX || den > UINT32_MAX) {
                    return FC_ERR_INVALID_FORMAT;
                }
                out->fps_num = (uint32_t)num;
                out->fps_den = (uint32_t)den;
            }
            /* Stop: poc-proportional flag, HRD parameters and the rest
             * of VUI are not needed for probing. */
        }
    }

    /* Conformance window crop, in units of the chroma subsampling grid. */
    {
        static const uint32_t sub_width_c[4] = {1, 2, 2, 1};
        static const uint32_t sub_height_c[4] = {1, 2, 1, 1};
        uint32_t crop_unit_x =
            (chroma_format_idc == 0 || separate_colour_plane) ? 1 : sub_width_c[chroma_format_idc];
        uint32_t crop_unit_y =
            (chroma_format_idc == 0 || separate_colour_plane) ? 1 : sub_height_c[chroma_format_idc];
        uint64_t crop_x = (uint64_t)crop_unit_x * ((uint64_t)crop_left + crop_right);
        uint64_t crop_y = (uint64_t)crop_unit_y * ((uint64_t)crop_top + crop_bottom);
        if (crop_x >= pic_width || crop_y >= pic_height) {
            return FC_ERR_INVALID_FORMAT;
        }
        width = pic_width - (uint32_t)crop_x;
        height = pic_height - (uint32_t)crop_y;
    }
    out->width = width;
    out->height = height;
    return FC_OK;
}

/* Minimal PPS parse: the first 16 syntax elements, then stop. The
 * remaining fields (deblocking offsets, tiles, slice-segment header
 * extensions, ...) are not needed for probing. */
static fc_status_t fc_h265_parse_pps(const uint8_t *nal, size_t len)
{
    fc_br_t br;
    int32_t qp = 0;
    fc_status_t st = fc_h265_br_init(&br, nal, len, 34 /* PPS */);
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* pps_pic_parameter_set_id */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* pps_seq_parameter_set_id */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* dependent_slice_segments_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* output_flag_present_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 3); /* num_extra_slice_header_bits */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* sign_data_hiding_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* cabac_init_present_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* num_ref_idx_l0_default_active_minus1 */
    if (st != FC_OK) return st;
    st = fc_br_skip_ue(&br); /* num_ref_idx_l1_default_active_minus1 */
    if (st != FC_OK) return st;
    st = fc_br_se(&br, &qp); /* init_qp_minus26 */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* constrained_intra_pred_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* transform_skip_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_skip_bits(&br, 1); /* cu_qp_delta_enabled_flag */
    if (st != FC_OK) return st;
    st = fc_br_se(&br, &qp); /* pps_cb_qp_offset */
    if (st != FC_OK) return st;
    st = fc_br_se(&br, &qp); /* pps_cr_qp_offset */
    if (st != FC_OK) return st;
    return fc_br_skip_bits(&br, 1); /* pps_deblocking_filter_disabled_flag */
}

static void fc_h265_handle_nal(const uint8_t *nal, size_t len,
                               fc_h265_probe_state_t *state)
{
    uint32_t type;
    if (!nal || len < 2) {
        return;
    }
    if ((nal[0] & 0x80u) != 0) {
        return;
    }
    type = ((uint32_t)nal[0] >> 1) & 0x3fu;
    if (type == 32) {
        /* VPS is parsed for validation only; the probe output comes
         * from the SPS, so a VPS failure does not fail the probe. */
        (void)fc_h265_parse_vps(nal, len);
    } else if (type == 33) {
        fc_status_t st;
        state->seen_sps = 1;
        st = fc_h265_parse_sps(nal, len, &state->sps);
        if (st == FC_OK) {
            state->have_sps = 1;
            state->sps_error = FC_OK;
        } else {
            state->sps_error = st;
        }
    } else if (type == 34) {
        /* As with the VPS, a PPS failure does not fail the probe. */
        (void)fc_h265_parse_pps(nal, len);
    }
    /* Other NAL types are irrelevant to probing. */
}

/* Finds a start code at or after `from`. On success *payload_out is the
 * offset of the first NAL-header byte and *code_out is the offset of
 * the first 0x00 of the start code (the end of the previous NAL). */
static int fc_h265_find_start_code(const uint8_t *data, size_t len, size_t from,
                                   size_t *code_out, size_t *payload_out)
{
    size_t i;
    if (from > len) {
        return 0;
    }
    /* Subtraction form: len - i cannot wrap (i <= len invariant), unlike
     * i + 2 / i + 3 / i + 4 near SIZE_MAX. */
    for (i = from; len - i >= 3; i++) {
        if (data[i] != 0 || data[i + 1] != 0) {
            continue;
        }
        if (data[i + 2] == 1) {
            *code_out = i;
            *payload_out = i + 3;
            return 1;
        }
        if (len - i >= 4 && data[i + 2] == 0 && data[i + 3] == 1) {
            *code_out = i;
            *payload_out = i + 4;
            return 1;
        }
    }
    return 0;
}

static fc_status_t fc_h265_scan_annexb(const uint8_t *data, size_t len,
                                       fc_h265_probe_state_t *state)
{
    size_t code = 0, payload = 0;
    size_t nal_start;
    if (!fc_h265_find_start_code(data, len, 0, &code, &payload)) {
        return FC_ERR_NOT_FOUND;
    }
    nal_start = payload;
    for (;;) {
        size_t next_code = 0, next_payload = 0;
        if (!fc_h265_find_start_code(data, len, nal_start, &next_code, &next_payload)) {
            fc_h265_handle_nal(data + nal_start, len - nal_start, state);
            break;
        }
        fc_h265_handle_nal(data + nal_start, next_code - nal_start, state);
        if (state->have_sps) {
            return FC_OK;
        }
        nal_start = next_payload;
    }
    if (state->have_sps) {
        return FC_OK;
    }
    return state->seen_sps ? state->sps_error : FC_ERR_INVALID_FORMAT;
}

static fc_status_t fc_h265_scan_length_prefixed(const uint8_t *data, size_t len,
                                                uint32_t length_size,
                                                fc_h265_probe_state_t *state)
{
    size_t pos = 0;
    if (length_size < 1 || length_size > 4) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < len) {
        uint32_t n = 0, k;
        if (len - pos < length_size) {
            break;
        }
        for (k = 0; k < length_size; k++) {
            n = (n << 8) | data[pos + k];
        }
        pos += length_size;
        if (n == 0) {
            continue;
        }
        if ((size_t)n > len - pos) {
            return FC_ERR_TRUNCATED;
        }
        fc_h265_handle_nal(data + pos, n, state);
        if (state->have_sps) {
            return FC_OK;
        }
        pos += n;
    }
    if (state->have_sps) {
        return FC_OK;
    }
    return state->seen_sps ? state->sps_error : FC_ERR_INVALID_FORMAT;
}

static uint32_t fc_h265_be16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

static fc_status_t fc_h265_parse_hvcc(const uint8_t *cp, size_t cp_len,
                                      fc_h265_probe_state_t *state,
                                      uint32_t *length_size_out)
{
    uint32_t num_arrays, a;
    size_t pos;
    *length_size_out = 4;
    if (cp_len < 23) {
        return FC_ERR_TRUNCATED;
    }
    if (cp[0] != 1) {
        return FC_ERR_INVALID_FORMAT; /* configurationVersion */
    }
    *length_size_out = (cp[21] & 0x03u) + 1;
    num_arrays = cp[22];
    pos = 23;
    for (a = 0; a < num_arrays; a++) {
        uint32_t num_nalus, i;
        if (cp_len - pos < 3) {
            return state->have_sps ? FC_OK : FC_ERR_TRUNCATED;
        }
        /* cp[pos]: array_completeness (1), reserved (1), nal_unit_type (6);
         * extraction only needs the NAL bytes themselves. */
        num_nalus = fc_h265_be16(cp + pos + 1);
        pos += 3;
        for (i = 0; i < num_nalus; i++) {
            uint32_t nal_len;
            if (cp_len - pos < 2) {
                return state->have_sps ? FC_OK : FC_ERR_TRUNCATED;
            }
            nal_len = fc_h265_be16(cp + pos);
            pos += 2;
            if ((size_t)nal_len > cp_len - pos) {
                return state->have_sps ? FC_OK : FC_ERR_TRUNCATED;
            }
            fc_h265_handle_nal(cp + pos, nal_len, state);
            pos += nal_len;
        }
    }
    if (state->have_sps) {
        return FC_OK;
    }
    return state->seen_sps ? state->sps_error : FC_ERR_INVALID_FORMAT;
}

fc_status_t fc_h265_probe(const uint8_t *data, size_t len, const uint8_t *codec_private,
                          size_t cp_len, fc_video_stream_info_t *out)
{
    fc_h265_probe_state_t state;
    fc_status_t status = FC_ERR_INVALID_FORMAT;
    uint32_t length_size = 4;

    if (!out) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    out->duration_us = -1;
    if (cp_len > 0 && !codec_private) {
        return FC_ERR_INVALID_ARG;
    }
    if (len > 0 && !data) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0 && cp_len == 0) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&state, 0, sizeof(state));
    state.sps_error = FC_ERR_INVALID_FORMAT;

    if (cp_len > 0) {
        status = fc_h265_parse_hvcc(codec_private, cp_len, &state, &length_size);
    }
    if (!state.have_sps && len > 0) {
        fc_status_t data_status = fc_h265_scan_annexb(data, len, &state);
        if (!state.have_sps && data_status == FC_ERR_NOT_FOUND && cp_len > 0) {
            /* Not Annex B: try length-prefixed samples using the hvcc
             * lengthSize (defaulting to 4 when no valid hvcc header was
             * read; parse_hvcc only sets it past the version check). */
            data_status = fc_h265_scan_length_prefixed(data, len, length_size, &state);
        }
        if (!state.have_sps) {
            status = data_status;
        }
    }
    if (!state.have_sps) {
        return status != FC_OK ? status : FC_ERR_INVALID_FORMAT;
    }
    out->codec = FC_VIDEO_CODEC_H265;
    out->width = state.sps.width;
    out->height = state.sps.height;
    out->fps_num = state.sps.fps_num;
    out->fps_den = state.sps.fps_den;
    out->duration_us = -1;
    return FC_OK;
}

fc_status_t fc_h265_decode_frame(const uint8_t *data, size_t len,
                                 const uint8_t *codec_private, size_t cp_len,
                                 fc_image_t **out)
{
    (void)data;
    (void)len;
    (void)codec_private;
    (void)cp_len;
    if (!out) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    return FC_ERR_UNSUPPORTED;
}
