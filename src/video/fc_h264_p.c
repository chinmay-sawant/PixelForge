#include "framecore/fc_h264_p.h"

#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"

/*
 * Evaluation prototype for P-slice parsing (see fc_h264_p.h).
 *
 * This file is self-contained on purpose. It duplicates the small
 * readers from fc_h264.c (bit reader, SPS/PPS/slice header parsing,
 * NAL splitting, CAVLC tables) in a compact form focused on one
 * job: reach the slice data of a CAVLC P slice and walk the first
 * macroblock row, collecting motion vectors. Residual levels are
 * parsed to stay bit-aligned and then discarded. No pixel
 * reconstruction happens here.
 *
 * CAVLC tables below are reproduced from ITU-T H.264 clause 9.2
 * (coeff_token, total_zeros, run_before) and Tables 7-11, 7-13,
 * 7-17 (macroblock and sub-macroblock types) and 9-4 (coded block
 * patterns). Motion vector prediction follows clause 8.4.1.1
 * (P_Skip) and 8.4.1.3 / 8.4.1.3.1 / 8.4.1.3.2 (directional and
 * median predictors, clause 8.4.1.3.2 neighbour substitution).
 * In CAVLC, mvd is se(v) and ref_idx is te(v), per clause 7.3.5.
 */

#define P_MAX_SPS 32
#define P_MAX_PPS 256

/* ------------------------------------------------------------------ */
/* bit reader                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bitpos;
} p_br_t;

static fc_status_t p_br_read(p_br_t *br, int n, uint32_t *out)
{
    uint32_t v = 0u;
    int i;

    if (br == NULL || out == NULL || n < 0 || n > 32) {
        return FC_ERR_INVALID_ARG;
    }
    *out = 0u;
    if (n == 0) {
        return FC_OK;
    }
    if (br->bitpos > br->len * 8u || (size_t)n > br->len * 8u - br->bitpos) {
        return FC_ERR_TRUNCATED;
    }
    for (i = 0; i < n; i++) {
        size_t byte_idx = br->bitpos >> 3;
        unsigned bit_idx = 7u - (unsigned)(br->bitpos & 7u);
        v = (v << 1) | (uint32_t)((br->data[byte_idx] >> bit_idx) & 1u);
        br->bitpos++;
    }
    *out = v;
    return FC_OK;
}

static fc_status_t p_br_u1(p_br_t *br, uint32_t *out)
{
    return p_br_read(br, 1, out);
}

static fc_status_t p_br_ue(p_br_t *br, uint32_t *out)
{
    uint32_t leading = 0u;
    uint32_t bit = 0u;
    uint32_t suffix = 0u;
    uint64_t code;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = 0u;
    for (;;) {
        st = p_br_u1(br, &bit);
        if (st != FC_OK) {
            return st;
        }
        if (bit != 0u) {
            break;
        }
        leading++;
        if (leading > 31u) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    if (leading == 0u) {
        *out = 0u;
        return FC_OK;
    }
    st = p_br_read(br, (int)leading, &suffix);
    if (st != FC_OK) {
        return st;
    }
    code = (((uint64_t)1u << leading) - 1u) + (uint64_t)suffix;
    if (code > 0xffffffffull) {
        return FC_ERR_INVALID_FORMAT;
    }
    *out = (uint32_t)code;
    return FC_OK;
}

static fc_status_t p_br_se(p_br_t *br, int32_t *out)
{
    uint32_t code = 0u;
    fc_status_t st = p_br_ue(br, &code);

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = 0;
    if (st != FC_OK) {
        return st;
    }
    if (code > 2000000000u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((code & 1u) != 0u) {
        *out = (int32_t)((code + 1u) >> 1);
    } else {
        *out = -(int32_t)(code >> 1);
    }
    return FC_OK;
}

/* te(v): truncated Exp-Golomb. When the largest value is 1 the
 * code is a single inverted bit, otherwise it is ue(v). */
static fc_status_t p_br_te(p_br_t *br, uint32_t max_value, uint32_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = 0u;
    if (max_value == 1u) {
        uint32_t bit = 0u;
        fc_status_t st = p_br_u1(br, &bit);
        if (st != FC_OK) {
            return st;
        }
        *out = bit ^ 1u;
        return FC_OK;
    }
    return p_br_ue(br, out);
}

static size_t p_rbsp_content_bits(const uint8_t *data, size_t len)
{
    size_t trailing_zeros = 0u;
    size_t i = len;

    while (i > 0u) {
        uint8_t b = data[i - 1u];
        if (b != 0u) {
            while ((b & 1u) == 0u) {
                trailing_zeros++;
                b = (uint8_t)(b >> 1);
            }
            break;
        }
        trailing_zeros += 8u;
        i--;
    }
    if (trailing_zeros >= len * 8u) {
        return 0u;
    }
    return len * 8u - trailing_zeros - 1u;
}

/* ------------------------------------------------------------------ */
/* CAVLC VLC tables (H.264 clause 9.2)                                */
/* symbol index = total_coeffs * 4 + trailing_ones (coeff_token),     */
/* or the value itself for total_zeros / run_before.                  */
/* ------------------------------------------------------------------ */

static const uint8_t p_coeff_token_len[4][4 * 17] = {
    {
        1,  0,  0,  0,  6,  2,  0,  0,  8,  6,  3,  0,  9,  8,  7,  5,  10, 9,  8,  6,  11, 10, 9,
        7,  13, 11, 10, 8,  13, 13, 11, 9,  13, 13, 13, 10, 14, 14, 13, 11, 14, 14, 14, 13, 15, 15,
        14, 14, 15, 15, 15, 14, 16, 15, 15, 15, 16, 16, 16, 15, 16, 16, 16, 16, 16, 16, 16, 16,
    },
    {
        2,  0,  0,  0,  6,  2,  0,  0,  6,  5,  3,  0,  7,  6,  6,  4,  8,  6,  6,  4,  8,  7,  7,
        5,  9,  8,  8,  6,  11, 9,  9,  6,  11, 11, 11, 7,  12, 11, 11, 9,  12, 12, 12, 11, 12, 12,
        12, 11, 13, 13, 13, 12, 13, 13, 13, 13, 13, 14, 13, 13, 14, 14, 14, 13, 14, 14, 14, 14,
    },
    {
        4, 0, 0, 0, 6, 4, 0,  0, 6, 5, 4,  0,  6,  5,  5,  4,  7,  5,  5,  4,  7,  5,  5,
        4, 7, 6, 6, 4, 7, 6,  6, 4, 8, 7,  7,  5,  8,  8,  7,  6,  9,  8,  8,  7,  9,  9,
        8, 8, 9, 9, 9, 8, 10, 9, 9, 9, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10,
    },
    {
        6, 0, 0, 0, 6, 6, 0, 0, 6, 6, 6, 0, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
        6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    }};

static const uint8_t p_coeff_token_bits[4][4 * 17] = {
    {
        1, 0,  0,  0,  5,  1,  0,  0, 7, 4,  1,  0,  7,  6,  5,  3,  7, 6,  5,  3,  7,  6,  5,
        4, 15, 6,  5,  4,  11, 14, 5, 4, 8,  10, 13, 4,  15, 14, 9,  4, 11, 10, 13, 12, 15, 14,
        9, 12, 11, 10, 13, 8,  15, 1, 9, 12, 11, 14, 13, 8,  7,  10, 9, 12, 4,  6,  5,  8,
    },
    {
        3, 0, 0,  0,  11, 2,  0,  0,  7, 7,  3,  0,  7, 10, 9,  5, 7,  6,  5,  4,  4,  6, 5,
        6, 7, 6,  5,  8,  15, 6,  5,  4, 11, 14, 13, 4, 15, 10, 9, 4,  11, 14, 13, 12, 8, 10,
        9, 8, 15, 14, 13, 12, 11, 10, 9, 12, 7,  11, 6, 8,  9,  8, 10, 1,  7,  6,  5,  4,
    },
    {
        15, 0,  0,  0,  15, 14, 0,  0, 11, 15, 13, 0,  8,  12, 14, 12, 15, 10, 11, 11, 11, 8,  9,
        10, 9,  14, 13, 9,  8,  10, 9, 8,  15, 14, 13, 13, 11, 14, 10, 12, 15, 10, 13, 12, 11, 14,
        9,  12, 8,  10, 13, 8,  13, 7, 9,  12, 9,  12, 11, 10, 5,  8,  7,  6,  1,  4,  3,  2,
    },
    {
        3,  0,  0,  0,  0,  1,  0,  0,  4,  5,  6,  0,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18,
        19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41,
        42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63,
    }};

static const uint8_t p_chroma_dc_coeff_token_len[4 * 5] = {
    2, 0, 0, 0, 6, 1, 0, 0, 6, 6, 3, 0, 6, 7, 7, 6, 6, 8, 8, 7,
};

static const uint8_t p_chroma_dc_coeff_token_bits[4 * 5] = {
    1, 0, 0, 0, 7, 1, 0, 0, 4, 6, 1, 0, 3, 3, 2, 5, 2, 3, 2, 0,
};

static const uint8_t p_total_zeros_len[15][16] = {
    {1, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 9},
    {3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 6, 6, 6, 6},
    {4, 3, 3, 3, 4, 4, 3, 3, 4, 5, 5, 6, 5, 6},
    {5, 3, 4, 4, 3, 3, 3, 4, 3, 4, 5, 5, 5},
    {4, 4, 4, 3, 3, 3, 3, 3, 4, 5, 4, 5},
    {6, 5, 3, 3, 3, 3, 3, 3, 4, 3, 6},
    {6, 5, 3, 3, 3, 2, 3, 4, 3, 6},
    {6, 4, 5, 3, 2, 2, 3, 3, 6},
    {6, 6, 4, 2, 2, 3, 2, 5},
    {5, 5, 3, 2, 2, 2, 4},
    {4, 4, 3, 3, 1, 3},
    {4, 4, 2, 1, 3},
    {3, 3, 1, 2},
    {2, 2, 1},
    {1, 1},
};

static const uint8_t p_total_zeros_bits[15][16] = {
    {1, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 3, 2, 1},
    {7, 6, 5, 4, 3, 5, 4, 3, 2, 3, 2, 3, 2, 1, 0},
    {5, 7, 6, 5, 4, 3, 4, 3, 2, 3, 2, 1, 1, 0},
    {3, 7, 5, 4, 6, 5, 4, 3, 3, 2, 2, 1, 0},
    {5, 4, 3, 7, 6, 5, 4, 3, 2, 1, 1, 0},
    {1, 1, 7, 6, 5, 4, 3, 2, 1, 1, 0},
    {1, 1, 5, 4, 3, 3, 2, 1, 1, 0},
    {1, 1, 1, 3, 3, 2, 2, 1, 0},
    {1, 0, 1, 3, 2, 1, 1, 1},
    {1, 0, 1, 3, 2, 1, 1},
    {0, 1, 1, 2, 1, 3},
    {0, 1, 1, 1, 1},
    {0, 1, 1, 1},
    {0, 1, 1},
    {0, 1},
};

static const uint8_t p_chroma_dc_total_zeros_len[3][4] = {
    {1, 2, 3, 3},
    {1, 2, 2, 0},
    {1, 1, 0, 0},
};

static const uint8_t p_chroma_dc_total_zeros_bits[3][4] = {
    {1, 1, 1, 0},
    {1, 1, 0, 0},
    {1, 0, 0, 0},
};

static const uint8_t p_run_len[7][16] = {
    {1, 1},
    {1, 2, 2},
    {2, 2, 2, 2},
    {2, 2, 2, 3, 3},
    {2, 2, 3, 3, 3, 3},
    {2, 3, 3, 3, 3, 3, 3},
    {3, 3, 3, 3, 3, 3, 3, 4, 5, 6, 7, 8, 9, 10, 11},
};

static const uint8_t p_run_bits[7][16] = {
    {1, 0},
    {1, 1, 0},
    {3, 2, 1, 0},
    {3, 2, 1, 1, 0},
    {3, 2, 3, 2, 1, 0},
    {3, 0, 1, 3, 2, 5, 4},
    {7, 6, 5, 4, 3, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1},
};

/* H.264 Table 9-4, me(v) mapping for inter macroblocks. */
static const uint8_t p_golomb_to_inter_cbp[48] = {
    0,  16, 1,  2,  4,  8,  32, 3,  5,  10, 12, 15, 47, 7,  11, 13, 14, 6,  9,  31, 35, 37, 42, 44,
    33, 34, 36, 40, 39, 43, 45, 46, 17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41};

/* H.264 Table 9-4, me(v) mapping for intra macroblocks. */
static const uint8_t p_golomb_to_intra_cbp[48] = {
    47, 31, 15, 0,  23, 27, 29, 30, 7, 11, 13, 14, 39, 43, 45, 46, 16, 3,  5,  10, 12, 19, 21, 26,
    28, 35, 37, 42, 44, 1,  2,  4,  8, 17, 18, 20, 24, 6,  9,  22, 25, 32, 33, 34, 36, 40, 38, 41};

static fc_status_t p_decode_vlc(p_br_t *br, const uint8_t *lens, const uint8_t *bits, int count,
                                int *symbol)
{
    uint32_t code = 0u;
    int len;

    if (symbol == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *symbol = -1;
    for (len = 1; len <= 16; len++) {
        uint32_t bit = 0u;
        int i;
        fc_status_t st = p_br_u1(br, &bit);
        if (st != FC_OK) {
            return st;
        }
        code = (code << 1) | bit;
        for (i = 0; i < count; i++) {
            if ((int)lens[i] == len && (uint32_t)bits[i] == code) {
                *symbol = i;
                return FC_OK;
            }
        }
    }
    return FC_ERR_INVALID_FORMAT;
}

/* ------------------------------------------------------------------ */
/* SPS / PPS (compact: only fields the P probe needs)                 */
/* ------------------------------------------------------------------ */

typedef struct {
    int id;
    int profile_idc;
    int constraint_flags;
    int chroma_format_idc;
    int log2_max_frame_num;
    int poc_type;
    int log2_max_poc_lsb_minus4;
    int delta_pic_order_always_zero;
    int max_ref_frames;
    int mb_width;
    int mb_height_map;
    int frame_mbs_only;
    int direct_8x8;
} p_sps_t;

typedef struct {
    int id;
    int sps_id;
    int entropy_coding_mode;
    int pic_order_present;
    int num_ref_idx_l0_default; /* active count, minus1 + 1 */
    int num_ref_idx_l1_default;
    int weighted_pred_flag;
    int weighted_bipred_idc;
    int init_qp;
    int deblocking_present;
    int redundant_pic_cnt_present;
    int transform_8x8_mode;
} p_pps_t;

typedef struct {
    p_sps_t sps[P_MAX_SPS];
    uint8_t has_sps[P_MAX_SPS];
    p_pps_t pps[P_MAX_PPS];
    uint8_t has_pps[P_MAX_PPS];
} p_sets_t;

/* Skip one scaling list. Values are not stored, they only matter
 * for dequantisation in a full decoder. The syntax is the same
 * loop used by the intra decoder in fc_h264.c. */
static fc_status_t p_skip_scaling_list(p_br_t *br, int size)
{
    uint32_t present = 0u;
    int last = 8;
    int next = 8;
    int i;
    fc_status_t st = p_br_u1(br, &present);

    if (st != FC_OK) {
        return st;
    }
    if (present == 0u) {
        return FC_OK;
    }
    for (i = 0; i < size; i++) {
        if (next != 0) {
            int32_t delta = 0;
            st = p_br_se(br, &delta);
            if (st != FC_OK) {
                return st;
            }
            if (delta < -128 || delta > 127) {
                return FC_ERR_INVALID_FORMAT;
            }
            next = (last + (int)delta) & 0xff;
        }
        if (i == 0 && next == 0) {
            return FC_OK;
        }
        last = next != 0 ? next : last;
    }
    return FC_OK;
}

static fc_status_t p_parse_sps(const uint8_t *rbsp, size_t len, p_sps_t *out)
{
    p_br_t br;
    p_sps_t tmp;
    fc_status_t st;
    uint32_t v = 0u;
    uint32_t sps_id = 0u;
    int half_profile = 0;
    int chroma = 1;
    int i;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (rbsp == NULL || len == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    memset(&tmp, 0, sizeof(tmp));
    tmp.chroma_format_idc = 1;

    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    st = p_br_read(&br, 8, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.profile_idc = (int)v;
    for (i = 0; i < 6; i++) {
        st = p_br_u1(&br, &v);
        if (st != FC_OK) {
            return st;
        }
        if (v != 0u) {
            tmp.constraint_flags |= (1 << i);
        }
    }
    st = p_br_read(&br, 2, &v);
    if (st != FC_OK) {
        return st;
    }
    st = p_br_read(&br, 8, &v);
    if (st != FC_OK) {
        return st;
    }
    st = p_br_ue(&br, &sps_id);
    if (st != FC_OK) {
        return st;
    }
    if (sps_id >= (uint32_t)P_MAX_SPS) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.id = (int)sps_id;

    switch (tmp.profile_idc) {
    case 100:
    case 110:
    case 122:
    case 244:
    case 44:
    case 83:
    case 86:
    case 118:
    case 128:
    case 138:
    case 139:
    case 134:
    case 135:
    case 144:
        half_profile = 1;
        break;
    default:
        break;
    }
    if (half_profile) {
        uint32_t depth = 0u;
        uint32_t scaling_present = 0u;

        st = p_br_ue(&br, &v);
        if (st != FC_OK) {
            return st;
        }
        if (v > 3u) {
            return FC_ERR_INVALID_FORMAT;
        }
        chroma = (int)v;
        tmp.chroma_format_idc = chroma;
        if (v == 3u) {
            st = p_br_u1(&br, &v); /* separate_colour_plane_flag */
            if (st != FC_OK) {
                return st;
            }
            if (v != 0u) {
                return FC_ERR_UNSUPPORTED;
            }
        }
        st = p_br_ue(&br, &depth);
        if (st != FC_OK) {
            return st;
        }
        if (depth != 0u) {
            return FC_ERR_UNSUPPORTED;
        }
        st = p_br_ue(&br, &depth);
        if (st != FC_OK) {
            return st;
        }
        if (depth != 0u) {
            return FC_ERR_UNSUPPORTED;
        }
        st = p_br_u1(&br, &v); /* qpprime_y_zero_transform_bypass_flag */
        if (st != FC_OK) {
            return st;
        }
        st = p_br_u1(&br, &scaling_present);
        if (st != FC_OK) {
            return st;
        }
        if (scaling_present != 0u) {
            for (i = 0; i < 6; i++) {
                st = p_skip_scaling_list(&br, 16);
                if (st != FC_OK) {
                    return st;
                }
            }
            for (i = 0; i < 2; i++) {
                st = p_skip_scaling_list(&br, 64);
                if (st != FC_OK) {
                    return st;
                }
            }
            if (chroma == 3) {
                for (i = 0; i < 4; i++) {
                    st = p_skip_scaling_list(&br, 64);
                    if (st != FC_OK) {
                        return st;
                    }
                }
            }
        }
    }
    if (chroma != 1) {
        return FC_ERR_UNSUPPORTED;
    }

    {
        uint32_t t = 0u;
        st = p_br_ue(&br, &t);
        if (st != FC_OK) {
            return st;
        }
        if (t > 12u) {
            return FC_ERR_INVALID_FORMAT;
        }
        tmp.log2_max_frame_num = (int)t + 4;
    }
    st = p_br_ue(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    if (v > 2u) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.poc_type = (int)v;
    if (tmp.poc_type == 0) {
        uint32_t t = 0u;
        st = p_br_ue(&br, &t);
        if (st != FC_OK) {
            return st;
        }
        if (t > 12u) {
            return FC_ERR_INVALID_FORMAT;
        }
        tmp.log2_max_poc_lsb_minus4 = (int)t;
    } else if (tmp.poc_type == 1) {
        uint32_t cycle_len = 0u;
        uint32_t ci;
        int32_t se = 0;

        st = p_br_u1(&br, &v);
        if (st != FC_OK) {
            return st;
        }
        tmp.delta_pic_order_always_zero = (int)v;
        st = p_br_se(&br, &se);
        if (st != FC_OK) {
            return st;
        }
        st = p_br_se(&br, &se);
        if (st != FC_OK) {
            return st;
        }
        st = p_br_ue(&br, &cycle_len);
        if (st != FC_OK) {
            return st;
        }
        if (cycle_len > 255u) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (ci = 0u; ci < cycle_len; ci++) {
            st = p_br_se(&br, &se);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    st = p_br_ue(&br, &v); /* max_num_ref_frames */
    if (st != FC_OK) {
        return st;
    }
    tmp.max_ref_frames = (int)v;
    st = p_br_u1(&br, &v); /* gaps_in_frame_num_value_allowed_flag */
    if (st != FC_OK) {
        return st;
    }
    st = p_br_ue(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    if (v >= 16384u) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.mb_width = (int)v + 1;
    st = p_br_ue(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    if (v >= 16384u) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.mb_height_map = (int)v + 1;
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.frame_mbs_only = (int)v;
    if (tmp.frame_mbs_only == 0) {
        st = p_br_u1(&br, &v); /* mb_adaptive_frame_field_flag */
        if (st != FC_OK) {
            return st;
        }
        return FC_ERR_UNSUPPORTED;
    }
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.direct_8x8 = (int)v;
    /* frame_cropping and the VUI that follows are not needed to
     * reach slice data, so parsing stops here. The coded
     * macroblock grid above is what first-row parsing uses. */
    *out = tmp;
    return FC_OK;
}

static fc_status_t p_parse_pps(const uint8_t *rbsp, size_t len, const p_sets_t *sets, p_pps_t *out)
{
    p_br_t br;
    p_pps_t tmp;
    const p_sps_t *sps = NULL;
    fc_status_t st;
    uint32_t v = 0u;
    uint32_t pps_id = 0u;
    uint32_t sps_id = 0u;
    int32_t se = 0;
    int32_t chroma_offset0 = 0;

    if (out == NULL || sets == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (rbsp == NULL || len == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    memset(&tmp, 0, sizeof(tmp));

    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    st = p_br_ue(&br, &pps_id);
    if (st != FC_OK) {
        return st;
    }
    if (pps_id >= (uint32_t)P_MAX_PPS) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.id = (int)pps_id;
    st = p_br_ue(&br, &sps_id);
    if (st != FC_OK) {
        return st;
    }
    if (sps_id >= (uint32_t)P_MAX_SPS || !sets->has_sps[sps_id]) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.sps_id = (int)sps_id;
    sps = &sets->sps[sps_id];

    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.entropy_coding_mode = (int)v;
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.pic_order_present = (int)v;
    st = p_br_ue(&br, &v); /* num_slice_groups_minus1 */
    if (st != FC_OK) {
        return st;
    }
    if (v != 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    st = p_br_ue(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    if (v > 31u) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.num_ref_idx_l0_default = (int)v + 1;
    st = p_br_ue(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    if (v > 31u) {
        return FC_ERR_INVALID_FORMAT;
    }
    tmp.num_ref_idx_l1_default = (int)v + 1;
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.weighted_pred_flag = (int)v;
    st = p_br_read(&br, 2, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.weighted_bipred_idc = (int)v;
    st = p_br_se(&br, &se);
    if (st != FC_OK) {
        return st;
    }
    tmp.init_qp = (int)se + 26;
    st = p_br_se(&br, &se); /* pic_init_qs_minus26, not needed */
    if (st != FC_OK) {
        return st;
    }
    st = p_br_se(&br, &chroma_offset0);
    if (st != FC_OK) {
        return st;
    }
    if (chroma_offset0 < -12 || chroma_offset0 > 12) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.deblocking_present = (int)v;
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    st = p_br_u1(&br, &v);
    if (st != FC_OK) {
        return st;
    }
    tmp.redundant_pic_cnt_present = (int)v;

    /* Optional trailing fields. Only transform_8x8_mode_flag is
     * read, because a set flag means this probe cannot follow the
     * residual syntax. Scaling lists and the second chroma QP
     * offset that follow it are not needed here. The more-data
     * test mirrors fc_h264.c. */
    {
        int no_more = 0;
        if ((sps->profile_idc == 66 || sps->profile_idc == 77 || sps->profile_idc == 88) &&
            (sps->constraint_flags & 7) != 0) {
            no_more = 1;
        }
        if (!no_more && p_rbsp_content_bits(rbsp, len) > br.bitpos) {
            st = p_br_u1(&br, &v);
            if (st != FC_OK) {
                return st;
            }
            tmp.transform_8x8_mode = (int)v;
        }
    }
    *out = tmp;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* NAL splitting (Annex B and AVCC, duplicated from fc_h264.c)        */
/* ------------------------------------------------------------------ */

typedef struct {
    int type;
    int ref_idc;
    uint8_t *rbsp;
    size_t rbsp_len;
} p_nal_t;

typedef struct {
    p_nal_t *nals;
    size_t count;
    size_t capacity;
    int avcc_length_size;
} p_nal_list_t;

static void p_nal_list_free(p_nal_list_t *list)
{
    size_t i;
    if (list == NULL) {
        return;
    }
    for (i = 0u; i < list->count; i++) {
        fc_mem_free(NULL, list->nals[i].rbsp);
    }
    fc_mem_free(NULL, list->nals);
    list->nals = NULL;
    list->count = 0u;
    list->capacity = 0u;
}

static fc_status_t p_nal_append(p_nal_list_t *list, int type, int ref_idc, const uint8_t *payload,
                                size_t payload_len)
{
    p_nal_t *nal = NULL;
    uint8_t *buf = NULL;
    size_t i;
    size_t out_len = 0u;

    if (list->count == list->capacity) {
        size_t new_cap = 0;
        size_t new_bytes = 0;
        p_nal_t *grown = NULL;
        if (list->capacity == 0u) {
            new_cap = 16u;
        } else if (fc_checked_mul_size(list->capacity, 2u, &new_cap) != FC_OK) {
            return FC_ERR_OVERFLOW;
        }
        if (fc_checked_mul_size(new_cap, sizeof(*grown), &new_bytes) != FC_OK) {
            return FC_ERR_OVERFLOW;
        }
        grown = (p_nal_t *)fc_mem_realloc(NULL, list->nals, new_bytes);
        if (grown == NULL) {
            return FC_ERR_OOM;
        }
        list->nals = grown;
        list->capacity = new_cap;
    }
    buf = (uint8_t *)fc_mem_calloc(NULL, payload_len == 0u ? 1u : payload_len, 1u);
    if (buf == NULL) {
        return FC_ERR_OOM;
    }
    for (i = 0u; i < payload_len; i++) {
        if (i + 2u < payload_len && payload[i] == 0u && payload[i + 1u] == 0u &&
            payload[i + 2u] == 3u) {
            buf[out_len++] = 0u;
            buf[out_len++] = 0u;
            i += 2u;
            continue;
        }
        buf[out_len++] = payload[i];
    }
    nal = &list->nals[list->count];
    nal->type = type;
    nal->ref_idc = ref_idc;
    nal->rbsp = buf;
    nal->rbsp_len = out_len;
    list->count++;
    return FC_OK;
}

static fc_status_t p_split_annexb(const uint8_t *data, size_t len, p_nal_list_t *list)
{
    size_t pos = 0u;
    size_t first = len;
    size_t i;

    for (i = 0u; i + 2u < len; i++) {
        if (data[i] == 0u && data[i + 1u] == 0u && data[i + 2u] == 1u) {
            first = i;
            break;
        }
    }
    if (first == len) {
        return FC_ERR_INVALID_FORMAT;
    }
    pos = first;
    while (pos + 2u < len) {
        size_t header_pos;
        size_t next = len;
        size_t end;
        size_t j;
        fc_status_t st;

        if (!(data[pos] == 0u && data[pos + 1u] == 0u && data[pos + 2u] == 1u)) {
            break;
        }
        header_pos = pos + 3u;
        if (header_pos >= len) {
            break;
        }
        for (j = header_pos; j + 2u < len; j++) {
            if (data[j] == 0u && data[j + 1u] == 0u && data[j + 2u] == 1u) {
                next = j;
                break;
            }
        }
        end = next;
        while (end > header_pos && data[end - 1u] == 0u) {
            end--;
        }
        if (end > header_pos + 1u) {
            uint8_t header = data[header_pos];
            st = p_nal_append(list, (int)(header & 31u), (int)((header >> 5) & 3u),
                              data + header_pos + 1u, end - (header_pos + 1u));
            if (st != FC_OK) {
                return st;
            }
        }
        if (next == len) {
            break;
        }
        pos = next;
    }
    return FC_OK;
}

static fc_status_t p_split_avcc(const uint8_t *data, size_t len, int length_size,
                                p_nal_list_t *list)
{
    size_t pos = 0u;

    if (length_size != 1 && length_size != 2 && length_size != 4) {
        return FC_ERR_INVALID_FORMAT;
    }
    while (pos < len) {
        uint32_t nalu_len = 0u;
        int i;
        fc_status_t st;
        uint8_t header;

        if (len - pos < (size_t)length_size) {
            for (i = 0; pos + (size_t)i < len; i++) {
                if (data[pos + (size_t)i] != 0u) {
                    return FC_ERR_TRUNCATED;
                }
            }
            break;
        }
        for (i = 0; i < length_size; i++) {
            nalu_len = (nalu_len << 8) | (uint32_t)data[pos + (size_t)i];
        }
        pos += (size_t)length_size;
        if (nalu_len == 0u) {
            continue;
        }
        if ((size_t)nalu_len > len - pos) {
            return FC_ERR_TRUNCATED;
        }
        header = data[pos];
        st = p_nal_append(list, (int)(header & 31u), (int)((header >> 5) & 3u), data + pos + 1u,
                          (size_t)nalu_len - 1u);
        if (st != FC_OK) {
            return st;
        }
        pos += (size_t)nalu_len;
    }
    return FC_OK;
}

static fc_status_t p_parse_avcc(const uint8_t *cp, size_t cp_len, p_nal_list_t *list,
                                int *length_size_out)
{
    size_t pos;
    uint32_t num_sps;
    uint32_t i;

    if (length_size_out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *length_size_out = 0;
    if (cp == NULL || cp_len < 7u || cp[0] != 1u) {
        return FC_ERR_INVALID_FORMAT;
    }
    {
        int lsm1 = (int)(cp[4] & 3u);
        if (lsm1 == 2) {
            return FC_ERR_INVALID_FORMAT;
        }
        *length_size_out = lsm1 + 1;
    }
    num_sps = (uint32_t)(cp[5] & 31u);
    pos = 6u;
    for (i = 0u; i < num_sps; i++) {
        uint32_t sps_len;
        const uint8_t *sps_data;
        size_t skip = 0u;
        fc_status_t st;

        if (cp_len - pos < 2u) {
            return FC_ERR_TRUNCATED;
        }
        sps_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
        pos += 2u;
        if ((size_t)sps_len > cp_len - pos) {
            return FC_ERR_TRUNCATED;
        }
        sps_data = cp + pos;
        if (sps_len >= 2u && (sps_data[0] & 31u) == 7u && (sps_data[0] & 0xe0u) == 0x60u) {
            skip = 1u;
        }
        st = p_nal_append(list, 7, 3, sps_data + skip, (size_t)sps_len - skip);
        if (st != FC_OK) {
            return st;
        }
        pos += (size_t)sps_len;
    }
    if (pos >= cp_len) {
        return FC_ERR_TRUNCATED;
    }
    {
        uint32_t num_pps = (uint32_t)cp[pos];
        pos++;
        for (i = 0u; i < num_pps; i++) {
            uint32_t pps_len;
            const uint8_t *pps_data;
            size_t skip = 0u;
            fc_status_t st;

            if (cp_len - pos < 2u) {
                return FC_ERR_TRUNCATED;
            }
            pps_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
            pos += 2u;
            if ((size_t)pps_len > cp_len - pos) {
                return FC_ERR_TRUNCATED;
            }
            pps_data = cp + pos;
            if (pps_len >= 2u && (pps_data[0] & 31u) == 8u && (pps_data[0] & 0xe0u) == 0x60u) {
                skip = 1u;
            }
            st = p_nal_append(list, 8, 3, pps_data + skip, (size_t)pps_len - skip);
            if (st != FC_OK) {
                return st;
            }
            pos += (size_t)pps_len;
        }
    }
    return FC_OK;
}

static fc_status_t p_build_nal_list(const uint8_t *data, size_t len, const uint8_t *cp,
                                    size_t cp_len, p_nal_list_t *list)
{
    fc_status_t st;
    int is_avcc = 0;
    int length_size = 4;

    memset(list, 0, sizeof(*list));
    if (cp != NULL && cp_len >= 1u && cp[0] == 1u) {
        is_avcc = 1;
        st = p_parse_avcc(cp, cp_len, list, &length_size);
        if (st != FC_OK) {
            p_nal_list_free(list);
            return st;
        }
    }
    if (data == NULL || len == 0u) {
        return is_avcc ? FC_OK : FC_ERR_INVALID_ARG;
    }
    if (len >= 4u && data[0] == 0u && data[1] == 0u && data[2] == 0u && data[3] == 1u) {
        is_avcc = 0;
    } else if (len >= 3u && data[0] == 0u && data[1] == 0u && data[2] == 1u) {
        is_avcc = 0;
    }
    if (is_avcc) {
        size_t before = list->count;
        st = p_split_avcc(data, len, length_size, list);
        if (st != FC_OK) {
            p_nal_list_free(list);
            return st;
        }
        if (list->count == before) {
            st = p_split_annexb(data, len, list);
            if (st != FC_OK) {
                p_nal_list_free(list);
                return st;
            }
        }
        return FC_OK;
    }
    st = p_split_annexb(data, len, list);
    if (st != FC_OK && cp != NULL && cp_len > 0u) {
        p_nal_list_free(list);
        memset(list, 0, sizeof(*list));
        st = p_split_annexb(cp, cp_len, list);
        if (st == FC_OK) {
            st = p_split_avcc(data, len, 4, list);
        }
    }
    if (st != FC_OK) {
        p_nal_list_free(list);
    }
    return st;
}

static fc_status_t p_collect_param_sets(const p_nal_list_t *list, p_sets_t *sets)
{
    size_t i;
    fc_status_t st = FC_OK;

    memset(sets, 0, sizeof(*sets));
    for (i = 0u; i < list->count; i++) {
        const p_nal_t *nal = &list->nals[i];
        if (nal->type == 7 && nal->rbsp_len > 0u) {
            p_sps_t sps;
            st = p_parse_sps(nal->rbsp, nal->rbsp_len, &sps);
            if (st != FC_OK) {
                return st;
            }
            sets->sps[sps.id] = sps;
            sets->has_sps[sps.id] = 1u;
        }
    }
    for (i = 0u; i < list->count; i++) {
        const p_nal_t *nal = &list->nals[i];
        if (nal->type == 8 && nal->rbsp_len > 0u) {
            p_pps_t pps;
            st = p_parse_pps(nal->rbsp, nal->rbsp_len, sets, &pps);
            if (st != FC_OK) {
                return st;
            }
            sets->pps[pps.id] = pps;
            sets->has_pps[pps.id] = 1u;
        }
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* first-row context                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
    int part_avail; /* partition decoded in this slice, any type */
    int inter;      /* predFlagL0 set */
    int mvx;
    int mvy;
    int ref; /* filtered: -1 when not usable for prediction */
} p_nb_t;

typedef struct {
    int mb_width;
    int mb_height_map;
    int w4; /* luma 4x4 blocks across the first row */
    uint8_t *blk_present;
    uint8_t *blk_inter;
    int16_t *blk_mv_x;
    int16_t *blk_mv_y;
    int16_t *blk_ref;
    uint8_t *nnz_luma;      /* w4 x 4 */
    uint8_t *decoded_luma;  /* w4 x 4, residual slots visited */
    uint8_t *nnz_chroma[2]; /* (mb_width*2) x 2 */
    uint8_t *decoded_chroma[2];
    int cur_mb_x;
    int cur_qp;
} p_ctx_t;

static void p_ctx_free(p_ctx_t *ctx)
{
    int i;
    if (ctx == NULL) {
        return;
    }
    fc_mem_free(NULL, ctx->blk_present);
    fc_mem_free(NULL, ctx->blk_inter);
    fc_mem_free(NULL, ctx->blk_mv_x);
    fc_mem_free(NULL, ctx->blk_mv_y);
    fc_mem_free(NULL, ctx->blk_ref);
    fc_mem_free(NULL, ctx->nnz_luma);
    fc_mem_free(NULL, ctx->decoded_luma);
    for (i = 0; i < 2; i++) {
        fc_mem_free(NULL, ctx->nnz_chroma[i]);
        fc_mem_free(NULL, ctx->decoded_chroma[i]);
    }
    memset(ctx, 0, sizeof(*ctx));
}

static fc_status_t p_ctx_alloc(p_ctx_t *ctx, int mb_width, int mb_height_map)
{
    size_t n4 = 0;
    size_t nc = 0;

    memset(ctx, 0, sizeof(*ctx));
    ctx->mb_width = mb_width;
    ctx->mb_height_map = mb_height_map;
    ctx->w4 = mb_width * 4;
    if (fc_checked_mul_size((size_t)ctx->w4, 4u, &n4) != FC_OK ||
        fc_checked_mul_size((size_t)mb_width * 2u, 2u, &nc) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    ctx->blk_present = (uint8_t *)fc_mem_calloc(NULL, n4, 1u);
    ctx->blk_inter = (uint8_t *)fc_mem_calloc(NULL, n4, 1u);
    ctx->blk_mv_x = (int16_t *)fc_mem_calloc(NULL, n4, sizeof(int16_t));
    ctx->blk_mv_y = (int16_t *)fc_mem_calloc(NULL, n4, sizeof(int16_t));
    ctx->blk_ref = (int16_t *)fc_mem_calloc(NULL, n4, sizeof(int16_t));
    ctx->nnz_luma = (uint8_t *)fc_mem_calloc(NULL, n4, 1u);
    ctx->decoded_luma = (uint8_t *)fc_mem_calloc(NULL, n4, 1u);
    ctx->nnz_chroma[0] = (uint8_t *)fc_mem_calloc(NULL, nc, 1u);
    ctx->nnz_chroma[1] = (uint8_t *)fc_mem_calloc(NULL, nc, 1u);
    ctx->decoded_chroma[0] = (uint8_t *)fc_mem_calloc(NULL, nc, 1u);
    ctx->decoded_chroma[1] = (uint8_t *)fc_mem_calloc(NULL, nc, 1u);
    if (ctx->blk_present == NULL || ctx->blk_inter == NULL || ctx->blk_mv_x == NULL ||
        ctx->blk_mv_y == NULL || ctx->blk_ref == NULL || ctx->nnz_luma == NULL ||
        ctx->decoded_luma == NULL || ctx->nnz_chroma[0] == NULL || ctx->nnz_chroma[1] == NULL ||
        ctx->decoded_chroma[0] == NULL || ctx->decoded_chroma[1] == NULL) {
        p_ctx_free(ctx);
        return FC_ERR_OOM;
    }
    return FC_OK;
}

static p_nb_t p_get_block(const p_ctx_t *ctx, int bx, int by)
{
    p_nb_t nb;
    size_t idx;

    nb.part_avail = 0;
    nb.inter = 0;
    nb.mvx = 0;
    nb.mvy = 0;
    nb.ref = -1;
    if (bx < 0 || by < 0 || bx >= ctx->w4 || by >= 4) {
        return nb;
    }
    idx = (size_t)by * (size_t)ctx->w4 + (size_t)bx;
    if (ctx->blk_present[idx] == 0u) {
        return nb;
    }
    nb.part_avail = 1;
    if (ctx->blk_inter[idx] != 0u) {
        nb.inter = 1;
        nb.mvx = (int)ctx->blk_mv_x[idx];
        nb.mvy = (int)ctx->blk_mv_y[idx];
        nb.ref = (int)ctx->blk_ref[idx];
    }
    return nb;
}

static void p_fill_partition(p_ctx_t *ctx, int bx, int by, int wb, int hb, int mvx, int mvy,
                             int ref)
{
    int yy;
    int xx;

    for (yy = by; yy < by + hb; yy++) {
        for (xx = bx; xx < bx + wb; xx++) {
            size_t idx;
            if (xx < 0 || yy < 0 || xx >= ctx->w4 || yy >= 4) {
                continue;
            }
            idx = (size_t)yy * (size_t)ctx->w4 + (size_t)xx;
            ctx->blk_present[idx] = 1u;
            ctx->blk_inter[idx] = 1u;
            ctx->blk_mv_x[idx] = (int16_t)mvx;
            ctx->blk_mv_y[idx] = (int16_t)mvy;
            ctx->blk_ref[idx] = (int16_t)ref;
        }
    }
}

static void p_mark_mb_intra(p_ctx_t *ctx, int mb_x)
{
    p_fill_partition(ctx, mb_x * 4, 0, 4, 4, 0, 0, -1);
    /* p_fill_partition sets inter; undo it for intra blocks. */
    {
        int yy;
        int xx;
        for (yy = 0; yy < 4; yy++) {
            for (xx = 0; xx < 4; xx++) {
                size_t idx = (size_t)yy * (size_t)ctx->w4 + (size_t)(mb_x * 4 + xx);
                ctx->blk_inter[idx] = 0u;
                ctx->blk_ref[idx] = -1;
            }
        }
    }
}

static int p_median3(int a, int b, int c)
{
    int lo = a < b ? (a < c ? a : c) : (b < c ? b : c);
    int hi = a > b ? (a > c ? a : c) : (b > c ? b : c);
    return a + b + c - lo - hi;
}

enum { P_PRED_DEFAULT = 0, P_PRED_16X8 = 1, P_PRED_8X16 = 2 };

/* Neighbour derivation follows clauses 8.4.1.3, 8.4.1.3.1 and
 * 8.4.1.3.2. bx, by are the partition origin in 4x4 blocks inside
 * the first macroblock row. part_w is the partition width in 4x4
 * blocks, used to locate the top-right neighbour C. */
static void p_predict(const p_ctx_t *ctx, int bx, int by, int part_w, int kind, int part_idx,
                      int curr_ref, int *out_mvx, int *out_mvy)
{
    p_nb_t a = p_get_block(ctx, bx - 1, by);
    p_nb_t b = p_get_block(ctx, bx, by - 1);
    p_nb_t craw = p_get_block(ctx, bx + part_w, by - 1);
    p_nb_t c;
    int b_part = b.part_avail;
    int c_part = craw.part_avail;
    int matches;
    int ax, ay, bxv, byv, cxv, cyv;
    int aref, bref, cref;

    /* Clause 8.4.1.3.2: an unavailable C partition is replaced by
     * the top-left neighbour D. The check is on partition
     * availability, before intra filtering collapses a neighbour
     * to (mv 0, ref -1). */
    if (!c_part) {
        c = p_get_block(ctx, bx - 1, by - 1);
    } else {
        c = craw;
    }

    /* Directional predictors, clause 8.4.1.3. */
    if (kind == P_PRED_16X8 && part_idx == 0 && b.ref == curr_ref) {
        *out_mvx = b.mvx;
        *out_mvy = b.mvy;
        return;
    }
    if (kind == P_PRED_16X8 && part_idx == 1 && a.ref == curr_ref) {
        *out_mvx = a.mvx;
        *out_mvy = a.mvy;
        return;
    }
    if (kind == P_PRED_8X16 && part_idx == 0 && a.ref == curr_ref) {
        *out_mvx = a.mvx;
        *out_mvy = a.mvy;
        return;
    }
    if (kind == P_PRED_8X16 && part_idx == 1 && c.ref == curr_ref) {
        *out_mvx = c.mvx;
        *out_mvy = c.mvy;
        return;
    }

    /* Median predictor, clause 8.4.1.3.1. */
    ax = a.mvx;
    ay = a.mvy;
    aref = a.ref;
    bxv = b.mvx;
    byv = b.mvy;
    bref = b.ref;
    cxv = c.mvx;
    cyv = c.mvy;
    cref = c.ref;
    if (!b_part && !c_part && a.part_avail) {
        bxv = ax;
        byv = ay;
        bref = aref;
        cxv = ax;
        cyv = ay;
        cref = aref;
    }
    matches = (aref == curr_ref) + (bref == curr_ref) + (cref == curr_ref);
    if (matches == 1) {
        if (aref == curr_ref) {
            *out_mvx = ax;
            *out_mvy = ay;
        } else if (bref == curr_ref) {
            *out_mvx = bxv;
            *out_mvy = byv;
        } else {
            *out_mvx = cxv;
            *out_mvy = cyv;
        }
        return;
    }
    *out_mvx = p_median3(ax, bxv, cxv);
    *out_mvy = p_median3(ay, byv, cyv);
}

/* P_Skip derivation, clause 8.4.1.1. Only the first row is parsed,
 * so the neighbour above (mbAddrB) is never available and the
 * result is always (0, 0). The other clauses are kept so the rule
 * reads like the spec and stays correct if a row above is ever
 * added. */
static void p_skip_mv(const p_ctx_t *ctx, int mb_x, int *out_mvx, int *out_mvy)
{
    p_nb_t a = p_get_block(ctx, mb_x * 4 - 1, 0);
    int a_mb_avail = mb_x > 0 && a.part_avail;
    int b_mb_avail = 0; /* first row: no macroblock above */

    if (!a_mb_avail || !b_mb_avail || (a.ref == 0 && a.mvx == 0 && a.mvy == 0)) {
        *out_mvx = 0;
        *out_mvy = 0;
        return;
    }
    /* Unreachable in the first row today. */
    *out_mvx = a.mvx;
    *out_mvy = a.mvy;
}

static int p_nc_combine(int avail_a, int na, int avail_b, int nb)
{
    if (avail_a && avail_b) {
        return (na + nb + 1) >> 1;
    }
    if (avail_a) {
        return na;
    }
    if (avail_b) {
        return nb;
    }
    return 0;
}

static int p_nc_luma(const p_ctx_t *ctx, int bx, int by)
{
    int avail_a = 0;
    int avail_b = 0;
    int na = 0;
    int nb = 0;
    size_t gw = (size_t)ctx->w4;

    if (bx > 0 && by >= 0 && by < 4 &&
        ctx->decoded_luma[(size_t)by * gw + (size_t)(bx - 1)] != 0u) {
        avail_a = 1;
        na = (int)ctx->nnz_luma[(size_t)by * gw + (size_t)(bx - 1)];
    }
    if (by > 0 && bx >= 0 && bx < ctx->w4 &&
        ctx->decoded_luma[(size_t)(by - 1) * gw + (size_t)bx] != 0u) {
        avail_b = 1;
        nb = (int)ctx->nnz_luma[(size_t)(by - 1) * gw + (size_t)bx];
    }
    return p_nc_combine(avail_a, na, avail_b, nb);
}

static int p_nc_chroma(const p_ctx_t *ctx, int comp, int bx, int by)
{
    int avail_a = 0;
    int avail_b = 0;
    int na = 0;
    int nb = 0;
    size_t gw = (size_t)ctx->mb_width * 2u;
    const uint8_t *nnz = ctx->nnz_chroma[comp];
    const uint8_t *dec = ctx->decoded_chroma[comp];

    if (bx > 0 && by >= 0 && by < 2 && dec[(size_t)by * gw + (size_t)(bx - 1)] != 0u) {
        avail_a = 1;
        na = (int)nnz[(size_t)by * gw + (size_t)(bx - 1)];
    }
    if (by > 0 && bx >= 0 && bx < ctx->mb_width * 2 &&
        dec[(size_t)(by - 1) * gw + (size_t)bx] != 0u) {
        avail_b = 1;
        nb = (int)nnz[(size_t)(by - 1) * gw + (size_t)bx];
    }
    return p_nc_combine(avail_a, na, avail_b, nb);
}

static void p_spec_block_pos(int spec_idx, int *bx, int *by)
{
    int quad = spec_idx >> 2;
    int sub = spec_idx & 3;
    *bx = ((quad & 1) * 2) + (sub & 1);
    *by = ((quad >> 1) * 2) + (sub >> 1);
}

/* ------------------------------------------------------------------ */
/* CAVLC residual parsing, levels discarded                           */
/* ------------------------------------------------------------------ */

/* One residual block. Level values are computed because the
 * suffix length adaptation depends on them, but they are thrown
 * away. total_out receives TotalCoeff for the nnz grids. */
static fc_status_t p_decode_block(p_br_t *br, int max_coeff, int nc, int is_chroma_dc,
                                  int *total_out)
{
    int symbol = -1;
    int total = 0;
    int trailing = 0;
    int run[16];
    int zeros_left = 0;
    int suffix_length;
    int i;
    fc_status_t st;

    for (i = 0; i < 16; i++) {
        run[i] = 0;
    }
    if (total_out != NULL) {
        *total_out = 0;
    }

    if (is_chroma_dc) {
        st = p_decode_vlc(br, p_chroma_dc_coeff_token_len, p_chroma_dc_coeff_token_bits, 4 * 5,
                          &symbol);
    } else {
        int table = nc < 2 ? 0 : (nc < 4 ? 1 : (nc < 8 ? 2 : 3));
        st = p_decode_vlc(br, p_coeff_token_len[table], p_coeff_token_bits[table], 4 * 17, &symbol);
    }
    if (st != FC_OK) {
        return st;
    }
    total = symbol >> 2;
    trailing = symbol & 3;
    if (total > max_coeff || trailing > total || trailing > 3) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (total_out != NULL) {
        *total_out = total;
    }
    if (total == 0) {
        return FC_OK;
    }

    for (i = 0; i < trailing; i++) {
        uint32_t sign = 0u;
        st = p_br_u1(br, &sign);
        if (st != FC_OK) {
            return st;
        }
        (void)sign;
    }

    suffix_length = (total > 10 && trailing < 3) ? 1 : 0;
    for (i = trailing; i < total; i++) {
        int prefix = 0;
        int suffix_size;
        uint32_t suffix = 0u;
        int64_t level_code;
        int32_t lev;
        unsigned bit = 0u;

        for (;;) {
            st = p_br_u1(br, &bit);
            if (st != FC_OK) {
                return st;
            }
            if (bit != 0u) {
                break;
            }
            prefix++;
            if (prefix > 30) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
        if (prefix == 14 && suffix_length == 0) {
            suffix_size = 4;
        } else if (prefix >= 15) {
            suffix_size = prefix - 3;
        } else {
            suffix_size = suffix_length;
        }
        if (suffix_size > 0) {
            st = p_br_read(br, suffix_size, &suffix);
            if (st != FC_OK) {
                return st;
            }
        }
        {
            int pmin = prefix < 15 ? prefix : 15;
            level_code = (int64_t)(pmin << (unsigned)suffix_length) + (int64_t)suffix;
        }
        if (prefix >= 15 && suffix_length == 0) {
            level_code += 15;
        }
        if (prefix >= 16) {
            level_code += (1ll << (unsigned)(prefix - 3)) - 4096ll;
        }
        if (i == trailing && trailing < 3) {
            level_code += 2;
        }
        if ((level_code & 1ll) == 0ll) {
            lev = (int32_t)((level_code >> 1) + 1);
        } else {
            lev = (int32_t)(-((level_code + 1) >> 1));
        }
        if (lev > 16384 || lev < -16384) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (suffix_length == 0) {
            suffix_length = 1;
        }
        {
            int32_t abs_lev = lev < 0 ? -lev : lev;
            if (suffix_length < 6 && abs_lev > (3 << (unsigned)(suffix_length - 1))) {
                suffix_length++;
            }
        }
    }

    if (total == max_coeff) {
        zeros_left = 0;
    } else if (is_chroma_dc) {
        st = p_decode_vlc(br, p_chroma_dc_total_zeros_len[total - 1],
                          p_chroma_dc_total_zeros_bits[total - 1], 4, &symbol);
        if (st != FC_OK) {
            return st;
        }
        zeros_left = symbol;
    } else {
        st = p_decode_vlc(br, p_total_zeros_len[total - 1], p_total_zeros_bits[total - 1], 16,
                          &symbol);
        if (st != FC_OK) {
            return st;
        }
        zeros_left = symbol;
    }
    if (zeros_left < 0 || zeros_left > max_coeff - total) {
        return FC_ERR_INVALID_FORMAT;
    }

    for (i = 0; i < total - 1; i++) {
        if (zeros_left > 0) {
            int run_before = -1;
            if (zeros_left < 7) {
                st = p_decode_vlc(br, p_run_len[zeros_left - 1], p_run_bits[zeros_left - 1], 16,
                                  &run_before);
            } else {
                st = p_decode_vlc(br, p_run_len[6], p_run_bits[6], 16, &run_before);
            }
            if (st != FC_OK) {
                return st;
            }
            run[i] = run_before;
            zeros_left -= run_before;
            if (zeros_left < 0) {
                return FC_ERR_INVALID_FORMAT;
            }
        } else {
            run[i] = 0;
        }
    }
    (void)run;
    return FC_OK;
}

static void p_set_luma_nnz(p_ctx_t *ctx, int mb_x, int bx_rel, int by_rel, int total)
{
    size_t gw = (size_t)ctx->w4;
    size_t idx = (size_t)by_rel * gw + (size_t)(mb_x * 4 + bx_rel);
    ctx->nnz_luma[idx] = (uint8_t)total;
    ctx->decoded_luma[idx] = 1u;
}

static void p_set_chroma_nnz(p_ctx_t *ctx, int comp, int mb_x, int bx_rel, int by_rel, int total)
{
    size_t gw = (size_t)ctx->mb_width * 2u;
    size_t idx = (size_t)by_rel * gw + (size_t)(mb_x * 2 + bx_rel);
    ctx->nnz_chroma[comp][idx] = (uint8_t)total;
    ctx->decoded_chroma[comp][idx] = 1u;
}

static fc_status_t p_parse_residual(p_ctx_t *ctx, p_br_t *br, int is_i16, int cbp)
{
    int mb_x = ctx->cur_mb_x;
    int i;
    int j;
    fc_status_t st;

    if (is_i16) {
        int total_dc = 0;
        int nc_dc = p_nc_luma(ctx, mb_x * 4, 0);

        st = p_decode_block(br, 16, nc_dc, 0, &total_dc);
        if (st != FC_OK) {
            return st;
        }
        if ((cbp & 15) != 0) {
            for (i = 0; i < 16; i++) {
                int bx_rel = 0;
                int by_rel = 0;
                int total = 0;
                int nc;

                p_spec_block_pos(i, &bx_rel, &by_rel);
                nc = p_nc_luma(ctx, mb_x * 4 + bx_rel, by_rel);
                st = p_decode_block(br, 15, nc, 0, &total);
                if (st != FC_OK) {
                    return st;
                }
                p_set_luma_nnz(ctx, mb_x, bx_rel, by_rel, total);
            }
        } else {
            for (j = 0; j < 16; j++) {
                p_set_luma_nnz(ctx, mb_x, j & 3, (j >> 2) & 3, 0);
            }
        }
    } else {
        for (i = 0; i < 16; i++) {
            int bx_rel = 0;
            int by_rel = 0;
            int quad;
            int total = 0;
            int nc;

            p_spec_block_pos(i, &bx_rel, &by_rel);
            quad = i >> 2;
            if ((cbp & (1 << quad)) == 0) {
                p_set_luma_nnz(ctx, mb_x, bx_rel, by_rel, 0);
                continue;
            }
            nc = p_nc_luma(ctx, mb_x * 4 + bx_rel, by_rel);
            st = p_decode_block(br, 16, nc, 0, &total);
            if (st != FC_OK) {
                return st;
            }
            p_set_luma_nnz(ctx, mb_x, bx_rel, by_rel, total);
        }
    }

    if ((cbp & 0x30) != 0) {
        for (i = 0; i < 2; i++) {
            int total = 0;
            st = p_decode_block(br, 4, 0, 1, &total);
            if (st != FC_OK) {
                return st;
            }
        }
        if ((cbp & 0x20) != 0) {
            for (i = 0; i < 2; i++) {
                for (j = 0; j < 4; j++) {
                    int bx_rel = j & 1;
                    int by_rel = (j >> 1) & 1;
                    int total = 0;
                    int nc = p_nc_chroma(ctx, i, mb_x * 2 + bx_rel, by_rel);

                    st = p_decode_block(br, 15, nc, 0, &total);
                    if (st != FC_OK) {
                        return st;
                    }
                    p_set_chroma_nnz(ctx, i, mb_x, bx_rel, by_rel, total);
                }
            }
        } else {
            for (i = 0; i < 2; i++) {
                for (j = 0; j < 4; j++) {
                    p_set_chroma_nnz(ctx, i, mb_x, j & 1, (j >> 1) & 1, 0);
                }
            }
        }
    } else {
        for (i = 0; i < 2; i++) {
            for (j = 0; j < 4; j++) {
                p_set_chroma_nnz(ctx, i, mb_x, j & 1, (j >> 1) & 1, 0);
            }
        }
    }
    return FC_OK;
}

static fc_status_t p_read_qp_delta(p_ctx_t *ctx, p_br_t *br)
{
    int32_t delta = 0;
    fc_status_t st = p_br_se(br, &delta);

    if (st != FC_OK) {
        return st;
    }
    if (delta < -26 || delta > 25) {
        return FC_ERR_INVALID_FORMAT;
    }
    ctx->cur_qp = (ctx->cur_qp + (int)delta) % 52;
    if (ctx->cur_qp < 0) {
        ctx->cur_qp += 52;
    }
    return FC_OK;
}

static fc_status_t p_read_ref(p_br_t *br, int ref_count, int *out_ref)
{
    uint32_t v = 0u;
    fc_status_t st;

    if (ref_count <= 1) {
        *out_ref = 0;
        return FC_OK;
    }
    st = p_br_te(br, (uint32_t)(ref_count - 1), &v);
    if (st != FC_OK) {
        return st;
    }
    if (v >= (uint32_t)ref_count) {
        return FC_ERR_INVALID_FORMAT;
    }
    *out_ref = (int)v;
    return FC_OK;
}

static fc_status_t p_read_partition_mv(p_ctx_t *ctx, p_br_t *br, int bx, int by, int wb, int hb,
                                       int kind, int part_idx, int ref, int *out_mvx, int *out_mvy)
{
    int px = 0;
    int py = 0;
    int32_t mvd_x = 0;
    int32_t mvd_y = 0;
    int64_t mvx;
    int64_t mvy;
    fc_status_t st;

    p_predict(ctx, bx, by, wb, kind, part_idx, ref, &px, &py);
    st = p_br_se(br, &mvd_x);
    if (st != FC_OK) {
        return st;
    }
    st = p_br_se(br, &mvd_y);
    if (st != FC_OK) {
        return st;
    }
    if (mvd_x < -8192 || mvd_x > 8192 || mvd_y < -8192 || mvd_y > 8192) {
        return FC_ERR_INVALID_FORMAT;
    }
    mvx = (int64_t)px + (int64_t)mvd_x;
    mvy = (int64_t)py + (int64_t)mvd_y;
    if (mvx < -8192 || mvx > 8192 || mvy < -8192 || mvy > 8192) {
        return FC_ERR_INVALID_FORMAT;
    }
    p_fill_partition(ctx, bx, by, wb, hb, (int)mvx, (int)mvy, ref);
    *out_mvx = (int)mvx;
    *out_mvy = (int)mvy;
    return FC_OK;
}

/* Coded macroblock inside the P slice. Fills rec with the top-left
 * partition motion vector, or (0, 0) for intra macroblocks. */
static fc_status_t p_decode_mb(p_ctx_t *ctx, p_br_t *br, int mb_x, int ref_count, fc_h264_mv_t *rec)
{
    uint32_t mb_type_u = 0u;
    int mb_type;
    int cbp = 0;
    int is_i16 = 0;
    fc_status_t st;

    ctx->cur_mb_x = mb_x;
    rec->mvx = 0;
    rec->mvy = 0;
    rec->sub_mb_type = 0;

    st = p_br_ue(br, &mb_type_u);
    if (st != FC_OK) {
        return st;
    }
    if (mb_type_u > 30u) {
        return FC_ERR_INVALID_FORMAT;
    }
    mb_type = (int)mb_type_u;

    if (mb_type < 5) {
        /* Inter types, Tables 7-13. Syntax order: all ref_idx
         * values first, then all mvd values. */
        if (mb_type == 3 || mb_type == 4) {
            /* P_8x8 / P_8x8ref0: four sub_mb_type values, then
             * one ref_idx per 8x8 sub-macroblock, then the mvd
             * values of every sub-partition. */
            int sub_types[4];
            int sub_refs[4];
            int first_mvx = 0;
            int first_mvy = 0;
            int i;

            for (i = 0; i < 4; i++) {
                uint32_t sv = 0u;
                st = p_br_ue(br, &sv);
                if (st != FC_OK) {
                    return st;
                }
                if (sv > 3u) {
                    return FC_ERR_INVALID_FORMAT;
                }
                sub_types[i] = (int)sv;
            }
            for (i = 0; i < 4; i++) {
                if (mb_type == 4) {
                    sub_refs[i] = 0;
                } else {
                    st = p_read_ref(br, ref_count, &sub_refs[i]);
                    if (st != FC_OK) {
                        return st;
                    }
                }
            }
            for (i = 0; i < 4; i++) {
                int sx = mb_x * 4 + ((i & 1) * 2);
                int sy = (i >> 1) * 2;
                int subtype = sub_types[i];
                if (subtype == 0) {
                    int mvx = 0;
                    int mvy = 0;
                    st = p_read_partition_mv(ctx, br, sx, sy, 2, 2, P_PRED_DEFAULT, 0, sub_refs[i],
                                             &mvx, &mvy);
                    if (st != FC_OK) {
                        return st;
                    }
                    if (i == 0) {
                        first_mvx = mvx;
                        first_mvy = mvy;
                    }
                } else if (subtype == 1) {
                    int j;
                    for (j = 0; j < 2; j++) {
                        int mvx = 0;
                        int mvy = 0;
                        st = p_read_partition_mv(ctx, br, sx, sy + j, 2, 1, P_PRED_DEFAULT, 0,
                                                 sub_refs[i], &mvx, &mvy);
                        if (st != FC_OK) {
                            return st;
                        }
                        if (i == 0 && j == 0) {
                            first_mvx = mvx;
                            first_mvy = mvy;
                        }
                    }
                } else if (subtype == 2) {
                    int j;
                    for (j = 0; j < 2; j++) {
                        int mvx = 0;
                        int mvy = 0;
                        st = p_read_partition_mv(ctx, br, sx + j, sy, 1, 2, P_PRED_DEFAULT, 0,
                                                 sub_refs[i], &mvx, &mvy);
                        if (st != FC_OK) {
                            return st;
                        }
                        if (i == 0 && j == 0) {
                            first_mvx = mvx;
                            first_mvy = mvy;
                        }
                    }
                } else {
                    int j;
                    for (j = 0; j < 4; j++) {
                        int mvx = 0;
                        int mvy = 0;
                        int px = sx + (j & 1);
                        int py = sy + ((j >> 1) & 1);
                        st = p_read_partition_mv(ctx, br, px, py, 1, 1, P_PRED_DEFAULT, 0,
                                                 sub_refs[i], &mvx, &mvy);
                        if (st != FC_OK) {
                            return st;
                        }
                        if (i == 0 && j == 0) {
                            first_mvx = mvx;
                            first_mvy = mvy;
                        }
                    }
                }
            }
            rec->mvx = (int16_t)first_mvx;
            rec->mvy = (int16_t)first_mvy;
            rec->sub_mb_type = FC_H264_P_8X8_SUB_BASE + sub_types[0];
        } else {
            /* mb_type 0, 1, 2: one or two partitions. */
            static const int part_bx[3][2] = {{0, 0}, {0, 0}, {0, 2}};
            static const int part_by[3][2] = {{0, 0}, {0, 2}, {0, 0}};
            static const int part_w[3] = {4, 4, 2};
            static const int part_h[3] = {4, 2, 4};
            static const int part_kind[3] = {P_PRED_DEFAULT, P_PRED_16X8, P_PRED_8X16};
            int nparts = mb_type == 0 ? 1 : 2;
            int refs[2] = {0, 0};
            int first_mvx = 0;
            int first_mvy = 0;
            int i;

            for (i = 0; i < nparts; i++) {
                st = p_read_ref(br, ref_count, &refs[i]);
                if (st != FC_OK) {
                    return st;
                }
            }
            for (i = 0; i < nparts; i++) {
                int mvx = 0;
                int mvy = 0;
                st = p_read_partition_mv(ctx, br, mb_x * 4 + part_bx[mb_type][i],
                                         part_by[mb_type][i], part_w[mb_type], part_h[mb_type],
                                         part_kind[mb_type], i, refs[i], &mvx, &mvy);
                if (st != FC_OK) {
                    return st;
                }
                if (i == 0) {
                    first_mvx = mvx;
                    first_mvy = mvy;
                }
            }
            rec->mvx = (int16_t)first_mvx;
            rec->mvy = (int16_t)first_mvy;
            rec->sub_mb_type = mb_type;
        }

        {
            uint32_t cbp_ue = 0u;
            st = p_br_ue(br, &cbp_ue);
            if (st != FC_OK) {
                return st;
            }
            if (cbp_ue > 47u) {
                return FC_ERR_INVALID_FORMAT;
            }
            cbp = (int)p_golomb_to_inter_cbp[cbp_ue];
        }
        if (cbp != 0) {
            st = p_read_qp_delta(ctx, br);
            if (st != FC_OK) {
                return st;
            }
        }
        st = p_parse_residual(ctx, br, 0, cbp);
        if (st != FC_OK) {
            return st;
        }
        return FC_OK;
    }

    /* Intra types inside a P slice: raw value minus 5 is the
     * I-slice table index. */
    {
        int idx = mb_type - 5;
        uint32_t cpm = 0u;

        rec->sub_mb_type = mb_type;
        rec->mvx = 0;
        rec->mvy = 0;

        if (idx == 25) {
            /* I_PCM: align, then raw samples. */
            size_t byte_pos;

            br->bitpos = (br->bitpos + 7u) & ~(size_t)7u;
            byte_pos = br->bitpos >> 3;
            if (byte_pos > br->len || br->len - byte_pos < 384u) {
                return FC_ERR_TRUNCATED;
            }
            br->bitpos += 384u * 8u;
            p_mark_mb_intra(ctx, mb_x);
            {
                int j;
                int c;
                for (j = 0; j < 16; j++) {
                    p_set_luma_nnz(ctx, mb_x, j & 3, (j >> 2) & 3, 16);
                }
                for (c = 0; c < 2; c++) {
                    for (j = 0; j < 4; j++) {
                        p_set_chroma_nnz(ctx, c, mb_x, j & 1, (j >> 1) & 1, 16);
                    }
                }
            }
            return FC_OK;
        }

        if (idx == 0) {
            /* I_NxN: prediction mode flags are independent of the
             * neighbours for bit consumption, so the most probable
             * mode derivation is not needed here. */
            int i2;
            for (i2 = 0; i2 < 16; i2++) {
                uint32_t flag = 0u;
                st = p_br_u1(br, &flag);
                if (st != FC_OK) {
                    return st;
                }
                if (flag == 0u) {
                    uint32_t rem = 0u;
                    st = p_br_read(br, 3, &rem);
                    if (st != FC_OK) {
                        return st;
                    }
                }
            }
            is_i16 = 0;
        } else {
            int a = (idx - 1) / 12;
            int c = ((idx - 1) % 12) / 4;
            cbp = (a != 0 ? 15 : 0) + 16 * c;
            is_i16 = 1;
        }

        st = p_br_ue(br, &cpm); /* intra_chroma_pred_mode */
        if (st != FC_OK) {
            return st;
        }
        if (cpm > 3u) {
            return FC_ERR_INVALID_FORMAT;
        }

        if (!is_i16) {
            uint32_t cbp_ue = 0u;
            st = p_br_ue(br, &cbp_ue);
            if (st != FC_OK) {
                return st;
            }
            if (cbp_ue > 47u) {
                return FC_ERR_INVALID_FORMAT;
            }
            cbp = (int)p_golomb_to_intra_cbp[cbp_ue];
            if (cbp != 0) {
                st = p_read_qp_delta(ctx, br);
                if (st != FC_OK) {
                    return st;
                }
            }
        } else {
            st = p_read_qp_delta(ctx, br);
            if (st != FC_OK) {
                return st;
            }
        }

        st = p_parse_residual(ctx, br, is_i16, cbp);
        if (st != FC_OK) {
            return st;
        }
        p_mark_mb_intra(ctx, mb_x);
        return FC_OK;
    }
}

static void p_skip_mb(p_ctx_t *ctx, int mb_x, fc_h264_mv_t *rec)
{
    int mvx = 0;
    int mvy = 0;
    int j;
    int c;

    ctx->cur_mb_x = mb_x;
    p_skip_mv(ctx, mb_x, &mvx, &mvy);
    p_fill_partition(ctx, mb_x * 4, 0, 4, 4, mvx, mvy, 0);
    for (j = 0; j < 16; j++) {
        p_set_luma_nnz(ctx, mb_x, j & 3, (j >> 2) & 3, 0);
    }
    for (c = 0; c < 2; c++) {
        for (j = 0; j < 4; j++) {
            p_set_chroma_nnz(ctx, c, mb_x, j & 1, (j >> 1) & 1, 0);
        }
    }
    rec->mvx = (int16_t)mvx;
    rec->mvy = (int16_t)mvy;
    rec->sub_mb_type = FC_H264_P_SKIP;
}

/* ------------------------------------------------------------------ */
/* P slice header                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    p_br_t br;
    int qp;
    int ref_count_l0;
    const p_sps_t *sps;
} p_slice_t;

static fc_status_t p_parse_p_slice_header(const p_nal_t *nal, const p_sets_t *sets, p_slice_t *hdr)
{
    p_br_t br;
    uint32_t first_mb = 0u;
    uint32_t slice_type = 0u;
    uint32_t pps_id = 0u;
    const p_pps_t *pps = NULL;
    const p_sps_t *sps = NULL;
    int32_t se = 0;
    uint32_t v = 0u;
    int num_ref_l0 = 0;
    fc_status_t st;

    memset(hdr, 0, sizeof(*hdr));
    br.data = nal->rbsp;
    br.len = nal->rbsp_len;
    br.bitpos = 0u;

    st = p_br_ue(&br, &first_mb);
    if (st != FC_OK) {
        return st;
    }
    st = p_br_ue(&br, &slice_type);
    if (st != FC_OK) {
        return st;
    }
    if (slice_type > 9u || (slice_type % 5u) != 0u) {
        return FC_ERR_UNSUPPORTED;
    }
    if (first_mb != 0u) {
        /* The first row was coded by an earlier slice. This probe
         * only reports the row of the slice it parses. */
        return FC_ERR_UNSUPPORTED;
    }
    st = p_br_ue(&br, &pps_id);
    if (st != FC_OK) {
        return st;
    }
    if (pps_id >= (uint32_t)P_MAX_PPS || !sets->has_pps[pps_id]) {
        return FC_ERR_INVALID_FORMAT;
    }
    pps = &sets->pps[pps_id];
    sps = &sets->sps[pps->sps_id];
    hdr->sps = sps;
    if (pps->entropy_coding_mode != 0) {
        return FC_ERR_UNSUPPORTED;
    }
    if (pps->transform_8x8_mode != 0) {
        return FC_ERR_UNSUPPORTED;
    }

    st = p_br_read(&br, sps->log2_max_frame_num, &v); /* frame_num */
    if (st != FC_OK) {
        return st;
    }
    if (nal->type == 5) {
        st = p_br_ue(&br, &v); /* idr_pic_id */
        if (st != FC_OK) {
            return st;
        }
    }
    if (sps->poc_type == 0) {
        st = p_br_read(&br, sps->log2_max_poc_lsb_minus4 + 4, &v);
        if (st != FC_OK) {
            return st;
        }
        if (pps->pic_order_present != 0) {
            st = p_br_se(&br, &se); /* delta_pic_order_cnt_bottom */
            if (st != FC_OK) {
                return st;
            }
        }
    } else if (sps->poc_type == 1 && sps->delta_pic_order_always_zero == 0) {
        st = p_br_se(&br, &se);
        if (st != FC_OK) {
            return st;
        }
        if (pps->pic_order_present != 0) {
            st = p_br_se(&br, &se);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    if (pps->redundant_pic_cnt_present != 0) {
        st = p_br_ue(&br, &v);
        if (st != FC_OK) {
            return st;
        }
    }

    /* P slice fields. */
    num_ref_l0 = pps->num_ref_idx_l0_default;
    st = p_br_u1(&br, &v); /* num_ref_idx_active_override_flag */
    if (st != FC_OK) {
        return st;
    }
    if (v != 0u) {
        st = p_br_ue(&br, &v);
        if (st != FC_OK) {
            return st;
        }
        if (v > 15u) {
            return FC_ERR_INVALID_FORMAT;
        }
        num_ref_l0 = (int)v + 1;
    }
    st = p_br_u1(&br, &v); /* ref_pic_list_reordering_flag_l0 */
    if (st != FC_OK) {
        return st;
    }
    if (v != 0u) {
        return FC_ERR_UNSUPPORTED;
    }

    if (pps->weighted_pred_flag != 0) {
        /* pred_weight_table: parsed and skipped. The probe does
         * not apply weights because it never reconstructs pixels. */
        uint32_t luma_denom = 0u;
        uint32_t chroma_denom = 0u;
        int ri;
        int ci;

        st = p_br_ue(&br, &luma_denom);
        if (st != FC_OK) {
            return st;
        }
        st = p_br_ue(&br, &chroma_denom);
        if (st != FC_OK) {
            return st;
        }
        if (luma_denom > 7u || chroma_denom > 7u) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (ri = 0; ri < num_ref_l0; ri++) {
            st = p_br_se(&br, &se); /* luma_weight_l0 */
            if (st != FC_OK) {
                return st;
            }
            st = p_br_se(&br, &se); /* luma_offset_l0 */
            if (st != FC_OK) {
                return st;
            }
            for (ci = 0; ci < 2; ci++) { /* 4:2:0 chroma components */
                st = p_br_se(&br, &se);
                if (st != FC_OK) {
                    return st;
                }
                st = p_br_se(&br, &se);
                if (st != FC_OK) {
                    return st;
                }
            }
        }
    }

    if (nal->ref_idc != 0) {
        if (nal->type == 5) {
            st = p_br_read(&br, 2, &v); /* no_output_of_prior_pics + long_term */
            if (st != FC_OK) {
                return st;
            }
        } else {
            uint32_t adaptive = 0u;
            st = p_br_u1(&br, &adaptive);
            if (st != FC_OK) {
                return st;
            }
            if (adaptive != 0u) {
                return FC_ERR_UNSUPPORTED;
            }
        }
    }

    st = p_br_se(&br, &se); /* slice_qp_delta */
    if (st != FC_OK) {
        return st;
    }
    hdr->qp = (pps->init_qp + (int)se) % 52;
    if (hdr->qp < 0) {
        hdr->qp += 52;
    }
    hdr->ref_count_l0 = num_ref_l0;

    if (pps->deblocking_present != 0) {
        uint32_t idc = 0u;
        st = p_br_ue(&br, &idc);
        if (st != FC_OK) {
            return st;
        }
        if (idc > 2u) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (idc != 1u) {
            int32_t alpha = 0;
            int32_t beta = 0;
            st = p_br_se(&br, &alpha);
            if (st != FC_OK) {
                return st;
            }
            st = p_br_se(&br, &beta);
            if (st != FC_OK) {
                return st;
            }
            if (alpha < -6 || alpha > 6 || beta < -6 || beta > 6) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
        /* Values are parsed and ignored. This probe reports
         * motion vectors only, so deblocking has no effect here. */
    }
    hdr->br = br;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* public entry point                                                 */
/* ------------------------------------------------------------------ */

fc_status_t fc_h264_p_probe_first_row(const uint8_t *data, size_t len, const uint8_t *codec_private,
                                      size_t cp_len, fc_h264_mv_t *out_mvs, uint32_t max_mvs,
                                      uint32_t *out_count)
{
    p_nal_list_t list;
    p_sets_t *sets = NULL;
    p_ctx_t ctx;
    p_slice_t hdr;
    const p_nal_t *target = NULL;
    const p_sps_t *sps = NULL;
    fc_status_t st;
    int mb_x;
    uint32_t processed;
    size_t i;

    if (out_count == NULL || out_mvs == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out_count = 0u;
    if (max_mvs == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL && (codec_private == NULL || cp_len == 0u)) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL && len != 0u) {
        return FC_ERR_INVALID_ARG;
    }

    memset(&ctx, 0, sizeof(ctx));
    st = p_build_nal_list(data, len, codec_private, cp_len, &list);
    if (st != FC_OK) {
        return st;
    }
    sets = (p_sets_t *)fc_mem_calloc(NULL, 1u, sizeof(*sets));
    if (sets == NULL) {
        p_nal_list_free(&list);
        return FC_ERR_OOM;
    }
    st = p_collect_param_sets(&list, sets);
    if (st != FC_OK) {
        goto done;
    }

    /* Find the first P slice. The peek only reads first_mb_in_slice
     * and slice_type. */
    for (i = 0u; i < list.count; i++) {
        const p_nal_t *nal = &list.nals[i];
        p_br_t br;
        uint32_t first_mb = 0u;
        uint32_t slice_type = 0u;

        if ((nal->type != 1 && nal->type != 5) || nal->rbsp_len == 0u) {
            continue;
        }
        br.data = nal->rbsp;
        br.len = nal->rbsp_len;
        br.bitpos = 0u;
        st = p_br_ue(&br, &first_mb);
        if (st != FC_OK) {
            goto done;
        }
        st = p_br_ue(&br, &slice_type);
        if (st != FC_OK) {
            goto done;
        }
        if (slice_type > 9u) {
            st = FC_ERR_INVALID_FORMAT;
            goto done;
        }
        if ((slice_type % 5u) == 0u) {
            target = nal;
            break;
        }
    }
    if (target == NULL) {
        st = FC_ERR_UNSUPPORTED;
        goto done;
    }

    st = p_parse_p_slice_header(target, sets, &hdr);
    if (st != FC_OK) {
        goto done;
    }
    sps = hdr.sps;

    st = p_ctx_alloc(&ctx, sps->mb_width, sps->mb_height_map);
    if (st != FC_OK) {
        goto done;
    }
    ctx.cur_qp = hdr.qp;

    mb_x = 0;
    processed = 0u;
    while (mb_x < sps->mb_width) {
        uint32_t skip_run = 0u;
        uint32_t total_mb;
        uint32_t s;

        st = p_br_ue(&hdr.br, &skip_run);
        if (st != FC_OK) {
            goto done;
        }
        total_mb = (uint32_t)sps->mb_width * (uint32_t)sps->mb_height_map;
        if (skip_run > total_mb - (uint32_t)mb_x) {
            st = FC_ERR_INVALID_FORMAT;
            goto done;
        }
        for (s = 0u; s < skip_run; s++) {
            fc_h264_mv_t rec;

            if (mb_x >= sps->mb_width) {
                break;
            }
            p_skip_mb(&ctx, mb_x, &rec);
            if ((uint32_t)mb_x < max_mvs) {
                out_mvs[mb_x] = rec;
            }
            mb_x++;
            processed++;
        }
        if (mb_x >= sps->mb_width) {
            break;
        }
        {
            fc_h264_mv_t rec;

            st = p_decode_mb(&ctx, &hdr.br, mb_x, hdr.ref_count_l0, &rec);
            if (st != FC_OK) {
                goto done;
            }
            if ((uint32_t)mb_x < max_mvs) {
                out_mvs[mb_x] = rec;
            }
            mb_x++;
            processed++;
        }
    }

    *out_count = processed < max_mvs ? processed : max_mvs;
    st = FC_OK;

done:
    if (st != FC_OK) {
        *out_count = 0u;
    }
    p_ctx_free(&ctx);
    fc_mem_free(NULL, sets);
    p_nal_list_free(&list);
    return st;
}
