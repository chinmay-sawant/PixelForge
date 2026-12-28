#include "framecore/fc_h264_p.h"

#include <stdint.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"

/*
 * Include trick (stateful decoder below): the intra decoder's
 * helpers (intra prediction, dequantisation, inverse transform,
 * residual decoding, colour conversion) are static inside
 * fc_h264.c, so they cannot be called across translation units.
 * Including fc_h264.c verbatim into this TU makes those statics
 * available here. Its two public symbols are renamed with macros
 * around the include so the copies do not collide with the real
 * fc_h264.c object at link time; the renamed intra entry point is
 * fc_h264_decode_frame__p_copy. The included code keeps its own
 * fc_* names, which do not clash with this file's p_* names.
 * The price is one extra compiled copy of fc_h264.c in the
 * library; a future integration should share the code properly
 * instead (see docs/H264_INTER.md).
 */
#define fc_h264_decode_frame fc_h264_decode_frame__p_copy
#define fc_h264_probe fc_h264_probe__p_copy
// NOLINTNEXTLINE(bugprone-suspicious-include)
#include "fc_h264.c"
#undef fc_h264_decode_frame
#undef fc_h264_probe
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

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
    if (br->len > SIZE_MAX / 8u) {
        return FC_ERR_TRUNCATED; /* len * 8 would wrap on 32-bit size_t */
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
    if (len > SIZE_MAX / 8u) {
        return SIZE_MAX; /* 32-bit guard: total bits not representable */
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
    /* Display geometry and colour flags (stateful decoder).
     * crop_* are the raw SPS ue(v) operands (units of 2 luma
     * samples on each axis), validated against the coded size
     * in p_parse_sps before any scaling. */
    uint32_t crop_left;
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint32_t width;
    uint32_t height;
    int full_range;
    int matrix_coeffs;
    int has_scaling;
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
    int chroma_qp_index_offset[2];
    int has_scaling;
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
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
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
            tmp.has_scaling = 1;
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
    tmp.matrix_coeffs = 2; /* unspecified: BT.601 in fc_h264.c */
    /* Frame cropping and the head of the VUI (colour flags only).
     * The probe does not need these; the stateful decoder uses
     * them for display geometry and YCbCr<->RGB conversion. */
    st = p_br_u1(&br, &v); /* frame_cropping_flag */
    if (st != FC_OK) {
        return st;
    }
    if (v != 0u) {
        uint32_t cl = 0u;
        uint32_t cr = 0u;
        uint32_t ct = 0u;
        uint32_t cb = 0u;
        st = p_br_ue(&br, &cl);
        if (st != FC_OK) {
            return st;
        }
        st = p_br_ue(&br, &cr);
        if (st != FC_OK) {
            return st;
        }
        st = p_br_ue(&br, &ct);
        if (st != FC_OK) {
            return st;
        }
        st = p_br_ue(&br, &cb);
        if (st != FC_OK) {
            return st;
        }
        /* Each operand is in units of 2 luma samples; reject operands
         * that cannot fit the coded picture before the *2 scaling can
         * overflow (mirrors the fc_h264.c crop validation). */
        if (cl > (uint32_t)tmp.mb_width * 8u || cr > (uint32_t)tmp.mb_width * 8u ||
            ct > (uint32_t)tmp.mb_height_map * 8u ||
            cb > (uint32_t)tmp.mb_height_map * 8u) {
            return FC_ERR_INVALID_FORMAT;
        }
        tmp.crop_left = cl;
        tmp.crop_right = cr;
        tmp.crop_top = ct;
        tmp.crop_bottom = cb;
    }
    /* 4:2:0 progressive crop units: x = SubWidthC = 2,
     * y = SubHeightC * (2 - frame_mbs_only) = 2. Crop sums are
     * computed in uint64_t from the uint32 operands. */
    {
        uint32_t coded_w = (uint32_t)tmp.mb_width * 16u;
        uint32_t coded_h = (uint32_t)tmp.mb_height_map * 16u;
        uint64_t crop_x = ((uint64_t)tmp.crop_left + (uint64_t)tmp.crop_right) * 2u;
        uint64_t crop_y = ((uint64_t)tmp.crop_top + (uint64_t)tmp.crop_bottom) * 2u;

        if (crop_x >= (uint64_t)coded_w || crop_y >= (uint64_t)coded_h) {
            return FC_ERR_INVALID_FORMAT;
        }
        tmp.width = coded_w - (uint32_t)crop_x;
        tmp.height = coded_h - (uint32_t)crop_y;
        if (tmp.width == 0u || tmp.height == 0u) {
            return FC_ERR_INVALID_FORMAT;
        }
        st = fc_image_validate_dimensions(tmp.width, tmp.height);
        if (st != FC_OK) {
            return st;
        }
    }
    st = p_br_u1(&br, &v); /* vui_parameters_present_flag */
    if (st != FC_OK) {
        return st;
    }
    if (v != 0u) {
        uint32_t aspect = 0u;
        st = p_br_ue(&br, &aspect);
        if (st != FC_OK) {
            return st;
        }
        if (aspect == 255u) {
            st = p_br_read(&br, 16, &v);
            if (st != FC_OK) {
                return st;
            }
            st = p_br_read(&br, 16, &v);
            if (st != FC_OK) {
                return st;
            }
        }
        st = p_br_u1(&br, &v); /* overscan_info_present_flag */
        if (st != FC_OK) {
            return st;
        }
        if (v != 0u) {
            st = p_br_u1(&br, &v); /* overscan_appropriate_flag */
            if (st != FC_OK) {
                return st;
            }
        }
        st = p_br_u1(&br, &v); /* video_signal_type_present_flag */
        if (st != FC_OK) {
            return st;
        }
        if (v != 0u) {
            st = p_br_read(&br, 3, &v); /* video_format */
            if (st != FC_OK) {
                return st;
            }
            st = p_br_u1(&br, &v); /* video_full_range_flag */
            if (st != FC_OK) {
                return st;
            }
            tmp.full_range = (int)v;
            st = p_br_u1(&br, &v); /* colour_description_present_flag */
            if (st != FC_OK) {
                return st;
            }
            if (v != 0u) {
                st = p_br_read(&br, 8, &v); /* colour_primaries */
                if (st != FC_OK) {
                    return st;
                }
                st = p_br_read(&br, 8, &v); /* transfer_characteristics */
                if (st != FC_OK) {
                    return st;
                }
                st = p_br_read(&br, 8, &v); /* matrix_coeffs */
                if (st != FC_OK) {
                    return st;
                }
                tmp.matrix_coeffs = (int)v;
            }
        }
    }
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
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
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
    tmp.chroma_qp_index_offset[0] = (int)chroma_offset0;
    /* Offset[1] defaults to offset[0]; the explicit
     * second_chroma_qp_index_offset in the trailing block below
     * overrides it when present. */
    tmp.chroma_qp_index_offset[1] = (int)chroma_offset0;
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

    /* Optional trailing fields (more_rbsp_data): the 8x8 transform
     * flag, an optional PPS scaling-matrix flag + lists (skipped;
     * the stateful decoder rejects custom lists), and the second
     * chroma QP offset. The more-data test mirrors fc_h264.c. */
    {
        int no_more = 0;
        if ((sps->profile_idc == 66 || sps->profile_idc == 77 || sps->profile_idc == 88) &&
            (sps->constraint_flags & 7) != 0) {
            no_more = 1;
        }
        if (!no_more && p_rbsp_content_bits(rbsp, len) > br.bitpos) {
            uint32_t scaling_present = 0u;
            st = p_br_u1(&br, &v); /* transform_8x8_mode_flag */
            if (st != FC_OK) {
                return st;
            }
            tmp.transform_8x8_mode = (int)v;
            st = p_br_u1(&br, &scaling_present);
            if (st != FC_OK) {
                return st;
            }
            if (scaling_present != 0u) {
                int li;
                tmp.has_scaling = 1;
                for (li = 0; li < 6; li++) {
                    st = p_skip_scaling_list(&br, 16);
                    if (st != FC_OK) {
                        return st;
                    }
                }
                if (tmp.transform_8x8_mode != 0) {
                    for (li = 0; li < 2; li++) {
                        st = p_skip_scaling_list(&br, 64);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                }
            }
            st = p_br_se(&br, &se); /* second_chroma_qp_index_offset */
            if (st != FC_OK) {
                return st;
            }
            if (se < -12 || se > 12) {
                return FC_ERR_INVALID_FORMAT;
            }
            tmp.chroma_qp_index_offset[1] = (int)se;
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

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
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
    if ((len >= 4u && data[0] == 0u && data[1] == 0u && data[2] == 0u && data[3] == 1u) ||
        (len >= 3u && data[0] == 0u && data[1] == 0u && data[2] == 1u)) {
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
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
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

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(sets, 0, sizeof(*sets));
    for (i = 0u; i < list->count; i++) {
        const p_nal_t *nal = &list->nals[i];
        if (nal->type == 7 && nal->rbsp_len > 0u) {
            p_sps_t sps;
            st = p_parse_sps(nal->rbsp, nal->rbsp_len, &sps);
            if (st != FC_OK) {
                return st;
            }
            st = fc_image_validate_dimensions(sps.width, sps.height);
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
    int w4; /* luma 4x4 blocks across */
    int h4; /* luma 4x4 blocks down (4 for the first-row probe) */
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
    int cur_mb_y;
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
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(ctx, 0, sizeof(*ctx));
}

static fc_status_t p_ctx_alloc(p_ctx_t *ctx, int mb_width, int mb_height_map, int h4)
{
    size_t n4 = 0;
    size_t nc = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(ctx, 0, sizeof(*ctx));
    ctx->mb_width = mb_width;
    ctx->mb_height_map = mb_height_map;
    ctx->w4 = mb_width * 4;
    ctx->h4 = h4;
    if (fc_checked_mul_size((size_t)ctx->w4, (size_t)h4, &n4) != FC_OK ||
        fc_checked_mul_size((size_t)mb_width * 2u, (size_t)(h4 / 2), &nc) != FC_OK) {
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
    if (bx < 0 || by < 0 || bx >= ctx->w4 || by >= ctx->h4) {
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
            if (xx < 0 || yy < 0 || xx >= ctx->w4 || yy >= ctx->h4) {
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

static void p_mark_mb_intra(p_ctx_t *ctx, int mb_x, int mb_y)
{
    p_fill_partition(ctx, mb_x * 4, mb_y * 4, 4, 4, 0, 0, -1);
    /* p_fill_partition sets inter; undo it for intra blocks. */
    {
        int yy;
        int xx;
        for (yy = 0; yy < 4; yy++) {
            for (xx = 0; xx < 4; xx++) {
                size_t idx =
                    (size_t)(mb_y * 4 + yy) * (size_t)ctx->w4 + (size_t)(mb_x * 4 + xx);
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
static void p_skip_mv(const p_ctx_t *ctx, int mb_x, int mb_y, int *out_mvx, int *out_mvy)
{
    p_nb_t a = p_get_block(ctx, mb_x * 4 - 1, mb_y * 4);
    p_nb_t b = p_get_block(ctx, mb_x * 4, mb_y * 4 - 4);
    int a_mb_avail = mb_x > 0 && a.part_avail;
    int b_mb_avail = mb_y > 0 && b.part_avail;

    if (!a_mb_avail || !b_mb_avail || (a.ref == 0 && a.mvx == 0 && a.mvy == 0)) {
        *out_mvx = 0;
        *out_mvy = 0;
        return;
    }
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

    if (bx > 0 && by >= 0 && by < ctx->h4 &&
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

    if (bx > 0 && by >= 0 && by < ctx->h4 / 2 &&
        dec[(size_t)by * gw + (size_t)(bx - 1)] != 0u) {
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
    size_t idx = (size_t)(ctx->cur_mb_y * 4 + by_rel) * gw + (size_t)(mb_x * 4 + bx_rel);
    ctx->nnz_luma[idx] = (uint8_t)total;
    ctx->decoded_luma[idx] = 1u;
}

static void p_set_chroma_nnz(p_ctx_t *ctx, int comp, int mb_x, int bx_rel, int by_rel, int total)
{
    size_t gw = (size_t)ctx->mb_width * 2u;
    size_t idx = (size_t)(ctx->cur_mb_y * 2 + by_rel) * gw + (size_t)(mb_x * 2 + bx_rel);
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
        int nc_dc = p_nc_luma(ctx, mb_x * 4, ctx->cur_mb_y * 4);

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
                nc = p_nc_luma(ctx, mb_x * 4 + bx_rel, ctx->cur_mb_y * 4 + by_rel);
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
            nc = p_nc_luma(ctx, mb_x * 4 + bx_rel, ctx->cur_mb_y * 4 + by_rel);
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
                    int nc = p_nc_chroma(ctx, i, mb_x * 2 + bx_rel, ctx->cur_mb_y * 2 + by_rel);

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
static fc_status_t p_decode_mb(p_ctx_t *ctx, p_br_t *br, int mb_x, int mb_y, int ref_count,
                               fc_h264_mv_t *rec)
{
    uint32_t mb_type_u = 0u;
    int mb_type;
    int cbp = 0;
    int is_i16 = 0;
    fc_status_t st;

    ctx->cur_mb_x = mb_x;
    ctx->cur_mb_y = mb_y;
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
            br->bitpos += (size_t)384u * 8u;
            p_mark_mb_intra(ctx, mb_x, mb_y);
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
        p_mark_mb_intra(ctx, mb_x, mb_y);
        return FC_OK;
    }
}

static void p_skip_mb(p_ctx_t *ctx, int mb_x, int mb_y, fc_h264_mv_t *rec)
{
    int mvx = 0;
    int mvy = 0;
    int j;
    int c;

    ctx->cur_mb_x = mb_x;
    ctx->cur_mb_y = mb_y;
    p_skip_mv(ctx, mb_x, mb_y, &mvx, &mvy);
    p_fill_partition(ctx, mb_x * 4, mb_y * 4, 4, 4, mvx, mvy, 0);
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
    const p_pps_t *pps;
    uint32_t first_mb;
    uint32_t frame_num;
    uint32_t poc_lsb;
    int deblocking_idc;
} p_slice_t;

static fc_status_t p_parse_p_slice_header(const p_nal_t *nal, const p_sets_t *sets, int allow_nonzero_first,
                                          p_slice_t *hdr)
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

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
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
    if (first_mb != 0u && !allow_nonzero_first) {
        /* The first row was coded by an earlier slice. This probe
         * only reports the row of the slice it parses. */
        return FC_ERR_UNSUPPORTED;
    }
    hdr->first_mb = first_mb;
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
    hdr->pps = pps;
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
    hdr->frame_num = v;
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
        hdr->poc_lsb = v;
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

    hdr->deblocking_idc = 0;
    if (pps->deblocking_present != 0) {
        uint32_t idc = 0u;
        st = p_br_ue(&br, &idc);
        if (st != FC_OK) {
            return st;
        }
        if (idc > 2u) {
            return FC_ERR_INVALID_FORMAT;
        }
        hdr->deblocking_idc = (int)idc;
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

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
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

    st = p_parse_p_slice_header(target, sets, 0, &hdr);
    if (st != FC_OK) {
        goto done;
    }
    sps = hdr.sps;

    st = p_ctx_alloc(&ctx, sps->mb_width, sps->mb_height_map, 4);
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
            p_skip_mb(&ctx, mb_x, 0, &rec);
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

            st = p_decode_mb(&ctx, &hdr.br, mb_x, 0, hdr.ref_count_l0, &rec);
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

/* ------------------------------------------------------------------ */
/* Stateful P-frame decoder (see fc_h264_p.h)                         */
/*                                                                    */
/* Reference pictures are kept as coded-size YCbCr planes in a     */
/* newest-first ring. CAVLC P slices, luma/chroma motion           */
/* compensation per clauses 8.4.2.1/8.4.2.2, flat-list               */
/* dequantisation and the 4x4 inverse transform. Intra helpers,     */
/* dequantisation and residual parsing come from the included       */
/* fc_h264.c statics (see the include trick at the top).            */
/* ------------------------------------------------------------------ */

static const uint8_t p_flat16[16] = {16, 16, 16, 16, 16, 16, 16, 16,
                                     16, 16, 16, 16, 16, 16, 16, 16};

typedef struct {
    const uint8_t *y;
    const uint8_t *cb;
    const uint8_t *cr;
} p_refview_t;

typedef struct {
    uint8_t *y;
    uint8_t *cb;
    uint8_t *cr;
    const p_refview_t *refs; /* newest first; index = ref_idx_l0 */
    int nrefs;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t mb_w;
    uint32_t mb_h;
    int16_t *mb_slice; /* per MB slice index in this picture, -1 none */
    uint8_t *mb_kind;  /* per MB: 1 I_4x4, 2 I_16x16, 3 I_PCM, 4 inter */
    uint8_t *mode4;    /* per 4x4 block intra mode (I_NxN neighbours) */
    int slice_idx;
} p_dec_t;

static int p_mb_avail(const p_dec_t *dec, int mb_x, int mb_y)
{
    if (mb_x < 0 || mb_y < 0 || mb_x >= (int)dec->mb_w || mb_y >= (int)dec->mb_h) {
        return 0;
    }
    return dec->mb_slice[(size_t)mb_y * dec->mb_w + (size_t)mb_x] == dec->slice_idx;
}

static void p_split_qpel(int mv, int *ip, int *fp)
{
    int i = mv >= 0 ? mv / 4 : -((-mv + 3) / 4);
    *ip = i;
    *fp = mv - i * 4;
}

static void p_split_eighth(int mv, int *ip, int *fp)
{
    int i = mv >= 0 ? mv / 8 : -((-mv + 7) / 8);
    *ip = i;
    *fp = mv - i * 8;
}

static int p_ref_fetch(const uint8_t *plane, uint32_t w, uint32_t h, int x, int y)
{
    if (x < 0) {
        x = 0;
    } else if (x >= (int)w) {
        x = (int)w - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= (int)h) {
        y = (int)h - 1;
    }
    return (int)plane[(size_t)y * w + (size_t)x];
}

/* Luma half-pel 6-tap filter (clause 8.4.2.1): taps at -2..+3
 * around the pair centre, weights (1,-5,20,20,-5,1), rounding
 * +16 >> 5. Quarter-pel samples are averages of the integer and
 * half-pel samples ((a + b + 1) >> 1), applied separably. */
static void p_mc_luma_block(const p_dec_t *dec, int ref_idx, int dx, int dy, int w, int h,
                            int mvx, int mvy)
{
    int ix = 0;
    int iy = 0;
    int fx = 0;
    int fy = 0;
    int tmp[21][16] = {{0}};
    int x;
    int y;
    int r;

    p_split_qpel(mvx, &ix, &fx);
    p_split_qpel(mvy, &iy, &fy);
    const uint8_t *ry = dec->refs[ref_idx].y;
    for (r = 0; r < h + 5; r++) {
        int sy = dy + iy - 2 + r;
        for (x = 0; x < w; x++) {
            int sx = dx + ix + x;
            int v;
            if (fx == 0) {
                v = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx, sy);
            } else {
                int e0 = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx - 2, sy);
                int e1 = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx - 1, sy);
                int e2 = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx, sy);
                int e3 = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx + 1, sy);
                int e4 = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx + 2, sy);
                int e5 = p_ref_fetch(ry, dec->coded_w, dec->coded_h, sx + 3, sy);
                int b = (e0 - 5 * e1 + 20 * e2 + 20 * e3 - 5 * e4 + e5 + 16) >> 5;
                v = fx == 2 ? b : (fx == 1 ? ((e2 + b + 1) >> 1) : ((e3 + b + 1) >> 1));
            }
            tmp[r][x] = v;
        }
    }
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            int v;
            if (fy == 0) {
                v = tmp[y + 2][x];
            } else {
                int hb = (tmp[y][x] - 5 * tmp[y + 1][x] + 20 * tmp[y + 2][x] +
                          20 * tmp[y + 3][x] - 5 * tmp[y + 4][x] + tmp[y + 5][x] + 16) >>
                         5;
                v = fy == 2 ? hb
                            : (fy == 1 ? ((tmp[y + 2][x] + hb + 1) >> 1)
                                       : ((tmp[y + 3][x] + hb + 1) >> 1));
            }
            dec->y[(size_t)(dy + y) * dec->coded_w + (size_t)(dx + x)] =
                (uint8_t)fc_h264_clip8(v);
        }
    }
}

/* One chroma sample between integer neighbours a (left) and b
 * (right) at eighth-pel offset f (0..7), clause 8.4.2.2: even
 * offsets are the quarter-position averages, odd offsets average
 * the neighbouring even samples. */
static int p_chroma_interp1d(int a, int b, int f)
{
    int q2 = (3 * a + b + 2) >> 2;
    int q4 = (a + b + 1) >> 1;
    int q6 = (a + 3 * b + 2) >> 2;

    switch (f) {
    case 0:
        return a;
    case 1:
        return (a + q2 + 1) >> 1;
    case 2:
        return q2;
    case 3:
        return (q2 + q4 + 1) >> 1;
    case 4:
        return q4;
    case 5:
        return (q4 + q6 + 1) >> 1;
    case 6:
        return q6;
    default:
        return (q6 + b + 1) >> 1;
    }
}

/* Chroma motion compensation: the luma vector in quarter-pel units
 * is the chroma offset in eighth-pel units (half the luma sample
 * spacing at twice the unit resolution). */
static void p_mc_chroma_block(const p_dec_t *dec, int comp, int ref_idx, int dx, int dy, int w,
                              int h, int mvx, int mvy)
{
    const uint8_t *ref = comp == 0 ? dec->refs[ref_idx].cb : dec->refs[ref_idx].cr;
    uint8_t *dst = comp == 0 ? dec->cb : dec->cr;
    uint32_t cw = dec->coded_w / 2u;
    uint32_t ch = dec->coded_h / 2u;
    int ix = 0;
    int iy = 0;
    int fx = 0;
    int fy = 0;
    int tmp[18][16] = {{0}};
    int x;
    int y;
    int r;

    p_split_eighth(mvx, &ix, &fx);
    p_split_eighth(mvy, &iy, &fy);
    for (r = 0; r < h + 2; r++) {
        int sy = dy + iy - 1 + r;
        for (x = 0; x < w; x++) {
            int sx = dx + ix + x;
            int a = p_ref_fetch(ref, cw, ch, sx, sy);
            int b = p_ref_fetch(ref, cw, ch, sx + 1, sy);
            tmp[r][x] = p_chroma_interp1d(a, b, fx);
        }
    }
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            int v = p_chroma_interp1d(tmp[y + 1][x], tmp[y + 2][x], fy);
            dst[(size_t)(dy + y) * cw + (size_t)(dx + x)] = (uint8_t)fc_h264_clip8(v);
        }
    }
}

typedef struct {
    int bx;
    int by;
    int w;
    int h;
    int mvx;
    int mvy;
    int ref;
} p_part_t;

static void p_mc_partition(const p_dec_t *dec, int mb_x, int mb_y, const p_part_t *part)
{
    int dx = mb_x * 16 + part->bx * 4;
    int dy = mb_y * 16 + part->by * 4;
    int comp;

    p_mc_luma_block(dec, part->ref, dx, dy, part->w * 4, part->h * 4, part->mvx, part->mvy);
    for (comp = 0; comp < 2; comp++) {
        p_mc_chroma_block(dec, comp, part->ref, mb_x * 8 + part->bx * 2,
                          mb_y * 8 + part->by * 2, part->w * 2, part->h * 2, part->mvx,
                          part->mvy);
    }
}

/* Residual levels for one macroblock, raster/spec indexed exactly
 * as in fc_h264_decode_mb, parsed with the included CAVLC residual
 * decoder (bit reader bridged by bitpos). */
typedef struct {
    int32_t luma[16][16];
    int32_t luma_dc[16];
    int32_t chroma_dc[2][4];
    int32_t chroma[2][4][16];
} p_levels_t;

static fc_status_t p_decode_block_levels(p_br_t *br, int32_t *coeff, int max_coeff,
                                         const uint8_t *scan, int start_idx, int nc,
                                         int is_chroma_dc, int *total_out)
{
    fc_br_t fbr;
    fc_status_t st;

    fbr.data = br->data;
    fbr.len = br->len;
    fbr.bitpos = br->bitpos;
    st = fc_h264_decode_residual(&fbr, coeff, max_coeff, scan, start_idx, nc, is_chroma_dc,
                                 total_out);
    br->bitpos = fbr.bitpos;
    return st;
}

static fc_status_t p_parse_residual_levels(p_ctx_t *ctx, p_br_t *br, int is_i16, int cbp,
                                           p_levels_t *lv)
{
    int mb_x = ctx->cur_mb_x;
    int i;
    int j;
    fc_status_t st;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(lv, 0, sizeof(*lv));
    if (is_i16) {
        int total_dc = 0;
        int nc_dc = p_nc_luma(ctx, mb_x * 4, ctx->cur_mb_y * 4);

        st = p_decode_block_levels(br, lv->luma_dc, 16, fc_h264_zigzag_scan, 0, nc_dc, 0,
                                   &total_dc);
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
                nc = p_nc_luma(ctx, mb_x * 4 + bx_rel, ctx->cur_mb_y * 4 + by_rel);
                st = p_decode_block_levels(br, lv->luma[i], 15, fc_h264_zigzag_scan, 1, nc, 0,
                                           &total);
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
            nc = p_nc_luma(ctx, mb_x * 4 + bx_rel, ctx->cur_mb_y * 4 + by_rel);
            st = p_decode_block_levels(br, lv->luma[i], 16, fc_h264_zigzag_scan, 0, nc, 0,
                                       &total);
            if (st != FC_OK) {
                return st;
            }
            p_set_luma_nnz(ctx, mb_x, bx_rel, by_rel, total);
        }
    }

    if ((cbp & 0x30) != 0) {
        for (i = 0; i < 2; i++) {
            int total = 0;
            st = p_decode_block_levels(br, lv->chroma_dc[i], 4, fc_h264_scan2x2, 0, 0, 1,
                                       &total);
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
                    int nc = p_nc_chroma(ctx, i, mb_x * 2 + bx_rel, ctx->cur_mb_y * 2 + by_rel);

                    st = p_decode_block_levels(br, lv->chroma[i][j], 15, fc_h264_zigzag_scan, 1,
                                               nc, 0, &total);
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

static void p_add_block_residual(const p_dec_t *dec, uint8_t *plane, uint32_t stride, int x0,
                                 int y0, const int32_t *levels, int qp)
{
    int32_t deq[16];
    int p;

    for (p = 0; p < 16; p++) {
        deq[p] = fc_h264_dequant_coeff(levels[p], qp, p_flat16, p);
    }
    if (!fc_h264_block_all_zero(deq, 16)) {
        fc_h264_idct_add4(deq, plane, stride, (uint32_t)x0, (uint32_t)y0);
    }
    (void)dec;
}

static void p_add_chroma_residual(const p_dec_t *dec, const p_pps_t *pps, int mb_x, int mb_y,
                                  int cbp, int qp_y, const p_levels_t *lv)
{
    int comp;

    if ((cbp & 0x30) == 0) {
        return;
    }
    for (comp = 0; comp < 2; comp++) {
        uint8_t *plane = comp == 0 ? dec->cb : dec->cr;
        uint32_t cw = dec->coded_w / 2u;
        int cqp = fc_h264_chroma_qp(qp_y, pps->chroma_qp_index_offset[comp]);
        int32_t dc_out[4];
        int j;

        fc_h264_chroma_dc_dequant(lv->chroma_dc[comp], cqp, p_flat16, dc_out);
        for (j = 0; j < 4; j++) {
            int32_t deq[16];
            int p;

            for (p = 0; p < 16; p++) {
                deq[p] = p == 0 ? dc_out[j]
                                : fc_h264_dequant_coeff(lv->chroma[comp][j][p], cqp, p_flat16,
                                                        p);
            }
            if (!fc_h264_block_all_zero(deq, 16)) {
                fc_h264_idct_add4(deq, plane, cw,
                                  (uint32_t)(mb_x * 8 + (j & 1) * 4),
                                  (uint32_t)(mb_y * 8 + ((j >> 1) & 1) * 4));
            }
        }
    }
}

/* Reconstruct one I_NxN 4x4 block (prediction + residual), mirroring
 * the neighbourhood rules of fc_h264_decode_mb. */
static fc_status_t p_recon_intra4(const p_dec_t *dec, int mb_x, int mb_y, int spec_idx, int mode,
                                  int qp_y, int cbp, const p_levels_t *lv)
{
    int bx_rel = 0;
    int by_rel = 0;
    int gbx;
    int gby;
    int x0;
    int y0;
    int left_sv[4];
    int top_sv[8];
    int lt = 128;
    int top_avail;
    int left_avail;
    int adj_mode = 0;
    int pred[16];
    int j;
    int p;
    fc_status_t st;

    p_spec_block_pos(spec_idx, &bx_rel, &by_rel);
    gbx = mb_x * 4 + bx_rel;
    gby = mb_y * 4 + by_rel;
    x0 = mb_x * 16 + bx_rel * 4;
    y0 = mb_y * 16 + by_rel * 4;
    top_avail = gby > 0 && p_mb_avail(dec, gbx / 4, (gby - 1) / 4);
    left_avail = gbx > 0 && p_mb_avail(dec, (gbx - 1) / 4, gby / 4);
    for (j = 0; j < 4; j++) {
        left_sv[j] =
            left_avail ? (int)dec->y[(size_t)(y0 + j) * dec->coded_w + (size_t)(x0 - 1)] : 128;
    }
    for (j = 0; j < 8; j++) {
        int tx = x0 + j;
        if (!top_avail) {
            top_sv[j] = 128;
        } else if (tx < (int)dec->coded_w && tx >= 0 &&
                   p_mb_avail(dec, tx / 16, (y0 - 1) / 16)) {
            top_sv[j] = (int)dec->y[(size_t)(y0 - 1) * dec->coded_w + (size_t)tx];
        } else {
            top_sv[j] = top_sv[3];
        }
    }
    if (top_avail && left_avail) {
        lt = (int)dec->y[(size_t)(y0 - 1) * dec->coded_w + (size_t)(x0 - 1)];
    } else if (top_avail) {
        lt = top_sv[0];
    } else if (left_avail) {
        lt = left_sv[0];
    }
    st = fc_h264_adjust_mode4(mode, top_avail, left_avail, &adj_mode);
    if (st != FC_OK) {
        return st;
    }
    fc_h264_pred4x4(adj_mode, lt, left_sv, top_sv, pred);
    for (p = 0; p < 16; p++) {
        dec->y[(size_t)(y0 + (p >> 2)) * dec->coded_w + (size_t)(x0 + (p & 3))] =
            (uint8_t)pred[p];
    }
    if ((cbp & (1 << (spec_idx >> 2))) != 0) {
        p_add_block_residual(dec, dec->y, dec->coded_w, x0, y0, lv->luma[spec_idx], qp_y);
    }
    return FC_OK;
}

static fc_status_t p_recon_intra16(const p_dec_t *dec, int mb_x, int mb_y, int pred_mode16,
                                   int qp_y, const p_levels_t *lv)
{
    int top_mb_avail = p_mb_avail(dec, mb_x, mb_y - 1);
    int left_mb_avail = p_mb_avail(dec, mb_x - 1, mb_y);
    int mode16 = 0;
    int pred[256];
    int left_sv[16];
    int top_sv[16];
    int32_t dc_out[16];
    int pos_x = mb_x * 16;
    int pos_y = mb_y * 16;
    int i;
    int j;
    int bx;
    int by;
    fc_status_t st;

    st = fc_h264_adjust_mode16(pred_mode16, top_mb_avail, left_mb_avail, &mode16);
    if (st != FC_OK) {
        return st;
    }
    for (i = 0; i < 16; i++) {
        top_sv[i] = top_mb_avail
                        ? (int)dec->y[(size_t)(pos_y - 1) * dec->coded_w + (size_t)(pos_x + i)]
                        : 128;
        left_sv[i] = left_mb_avail
                         ? (int)dec->y[(size_t)(pos_y + i) * dec->coded_w + (size_t)(pos_x - 1)]
                         : 128;
    }
    fc_h264_pred16x16(mode16, left_sv, top_sv, pred);
    for (by = 0; by < 16; by++) {
        for (bx = 0; bx < 16; bx++) {
            dec->y[(size_t)(pos_y + by) * dec->coded_w + (size_t)(pos_x + bx)] =
                (uint8_t)pred[by * 16 + bx];
        }
    }
    fc_h264_luma_dc_dequant(lv->luma_dc, qp_y, p_flat16, dc_out);
    for (i = 0; i < 16; i++) {
        int32_t deq[16];
        int rast_bx = i & 3;
        int rast_by = (i >> 2) & 3;
        int spec_idx = 0;
        int p;

        for (j = 0; j < 16; j++) {
            int tbx = 0;
            int tby = 0;
            p_spec_block_pos(j, &tbx, &tby);
            if (tbx == rast_bx && tby == rast_by) {
                spec_idx = j;
                break;
            }
        }
        for (p = 0; p < 16; p++) {
            deq[p] = p == 0 ? dc_out[i]
                            : fc_h264_dequant_coeff(lv->luma[spec_idx][p], qp_y, p_flat16, p);
        }
        if (!fc_h264_block_all_zero(deq, 16)) {
            fc_h264_idct_add4(deq, dec->y, dec->coded_w,
                              (uint32_t)(pos_x + rast_bx * 4),
                              (uint32_t)(pos_y + rast_by * 4));
        }
    }
    return FC_OK;
}

static fc_status_t p_recon_intra_chroma(const p_dec_t *dec, int mb_x, int mb_y, int mode_raw)
{
    int top_mb_avail = p_mb_avail(dec, mb_x, mb_y - 1);
    int left_mb_avail = p_mb_avail(dec, mb_x - 1, mb_y);
    int adj_mode = 0;
    int comp;
    fc_status_t st;

    st = fc_h264_adjust_mode_chroma(mode_raw, top_mb_avail, left_mb_avail, &adj_mode);
    if (st != FC_OK) {
        return st;
    }
    for (comp = 0; comp < 2; comp++) {
        uint8_t *plane = comp == 0 ? dec->cb : dec->cr;
        uint32_t cw = dec->coded_w / 2u;
        int cx0 = mb_x * 8;
        int cy0 = mb_y * 8;
        int left_sv[8];
        int top_sv[8];
        int pred[64];
        int j;
        int bx;
        int by;

        for (j = 0; j < 8; j++) {
            top_sv[j] = top_mb_avail ? (int)plane[(size_t)(cy0 - 1) * cw + (size_t)(cx0 + j)]
                                     : 128;
            left_sv[j] = left_mb_avail
                             ? (int)plane[(size_t)(cy0 + j) * cw + (size_t)(cx0 - 1)]
                             : 128;
        }
        fc_h264_pred_chroma(adj_mode, left_sv, top_sv, pred);
        for (by = 0; by < 8; by++) {
            for (bx = 0; bx < 8; bx++) {
                plane[(size_t)(cy0 + by) * cw + (size_t)(cx0 + bx)] = (uint8_t)pred[by * 8 + bx];
            }
        }
    }
    return FC_OK;
}

/* Full reconstruction of one coded macroblock of a P slice. */
static fc_status_t p_decode_mb_full(p_ctx_t *ctx, p_dec_t *dec, p_br_t *br, int mb_x, int mb_y,
                                    int ref_count, const p_pps_t *pps)
{
    uint32_t mb_type_u = 0u;
    int mb_type;
    int cbp = 0;
    int qp_y;
    p_levels_t lv;
    fc_status_t st;
    int addr = mb_y * (int)dec->mb_w + mb_x;
    int i;

    ctx->cur_mb_x = mb_x;
    ctx->cur_mb_y = mb_y;
    dec->mb_slice[(size_t)addr] = (int16_t)dec->slice_idx;

    st = p_br_ue(br, &mb_type_u);
    if (st != FC_OK) {
        return st;
    }
    if (mb_type_u > 30u) {
        return FC_ERR_INVALID_FORMAT;
    }
    mb_type = (int)mb_type_u;

    if (mb_type < 5) {
        p_part_t parts[16];
        int nparts = 0;

        dec->mb_kind[(size_t)addr] = 4u;
        if (mb_type == 3 || mb_type == 4) {
            int sub_types[4];
            int sub_refs[4];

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
                if (sub_refs[i] >= dec->nrefs) {
                    return FC_ERR_UNSUPPORTED; /* reference not retained */
                }
            }
            for (i = 0; i < 4; i++) {
                int sx = mb_x * 4 + ((i & 1) * 2);
                int sy = mb_y * 4 + (i >> 1) * 2;
                int subtype = sub_types[i];
                if (subtype == 0) {
                    int mvx = 0;
                    int mvy = 0;
                    st = p_read_partition_mv(ctx, br, sx, sy, 2, 2, P_PRED_DEFAULT, 0,
                                             sub_refs[i], &mvx, &mvy);
                    if (st != FC_OK) {
                        return st;
                    }
                    parts[nparts].bx = sx - mb_x * 4;
                    parts[nparts].by = sy - mb_y * 4;
                    parts[nparts].w = 2;
                    parts[nparts].h = 2;
                    parts[nparts].mvx = mvx;
                    parts[nparts].mvy = mvy;
                    parts[nparts].ref = sub_refs[i];
                    nparts++;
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
                        parts[nparts].bx = sx - mb_x * 4;
                        parts[nparts].by = sy + j - mb_y * 4;
                        parts[nparts].w = 2;
                        parts[nparts].h = 1;
                        parts[nparts].mvx = mvx;
                        parts[nparts].mvy = mvy;
                        parts[nparts].ref = sub_refs[i];
                        nparts++;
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
                        parts[nparts].bx = sx + j - mb_x * 4;
                        parts[nparts].by = sy - mb_y * 4;
                        parts[nparts].w = 1;
                        parts[nparts].h = 2;
                        parts[nparts].mvx = mvx;
                        parts[nparts].mvy = mvy;
                        parts[nparts].ref = sub_refs[i];
                        nparts++;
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
                        parts[nparts].bx = px - mb_x * 4;
                        parts[nparts].by = py - mb_y * 4;
                        parts[nparts].w = 1;
                        parts[nparts].h = 1;
                        parts[nparts].mvx = mvx;
                        parts[nparts].mvy = mvy;
                        parts[nparts].ref = sub_refs[i];
                        nparts++;
                    }
                }
            }
        } else {
            static const int part_bx[3][2] = {{0, 0}, {0, 0}, {0, 2}};
            static const int part_by[3][2] = {{0, 0}, {0, 2}, {0, 0}};
            static const int part_w[3] = {4, 4, 2};
            static const int part_h[3] = {4, 2, 4};
            static const int part_kind[3] = {P_PRED_DEFAULT, P_PRED_16X8, P_PRED_8X16};
            int np = mb_type == 0 ? 1 : 2;
            int refs[2] = {0, 0};

            for (i = 0; i < np; i++) {
                st = p_read_ref(br, ref_count, &refs[i]);
                if (st != FC_OK) {
                    return st;
                }
                if (refs[i] >= dec->nrefs) {
                    return FC_ERR_UNSUPPORTED; /* reference not retained */
                }
            }
            for (i = 0; i < np; i++) {
                int mvx = 0;
                int mvy = 0;
                st = p_read_partition_mv(ctx, br, mb_x * 4 + part_bx[mb_type][i],
                                         mb_y * 4 + part_by[mb_type][i], part_w[mb_type],
                                         part_h[mb_type], part_kind[mb_type], i, refs[i], &mvx,
                                         &mvy);
                if (st != FC_OK) {
                    return st;
                }
                parts[nparts].bx = part_bx[mb_type][i];
                parts[nparts].by = part_by[mb_type][i];
                parts[nparts].w = part_w[mb_type];
                parts[nparts].h = part_h[mb_type];
                parts[nparts].mvx = mvx;
                parts[nparts].mvy = mvy;
                parts[nparts].ref = refs[i];
                nparts++;
            }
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
        qp_y = ctx->cur_qp;
        if (cbp != 0 && qp_y == 0) {
            return FC_ERR_UNSUPPORTED;
        }
        for (i = 0; i < nparts; i++) {
            p_mc_partition(dec, mb_x, mb_y, &parts[i]);
        }
        st = p_parse_residual_levels(ctx, br, 0, cbp, &lv);
        if (st != FC_OK) {
            return st;
        }
        if (cbp != 0) {
            for (i = 0; i < 16; i++) {
                int bx_rel = 0;
                int by_rel = 0;
                p_spec_block_pos(i, &bx_rel, &by_rel);
                if ((cbp & (1 << (i >> 2))) != 0) {
                    p_add_block_residual(dec, dec->y, dec->coded_w, mb_x * 16 + bx_rel * 4,
                                         mb_y * 16 + by_rel * 4, lv.luma[i], qp_y);
                }
            }
        }
        p_add_chroma_residual(dec, pps, mb_x, mb_y, cbp, qp_y, &lv);
        return FC_OK;
    }

    /* Intra macroblocks inside the P slice. */
    {
        int idx = mb_type - 5;
        int is_i16 = 0;
        int pred_mode16 = -1;
        int intra_modes[16];
        int chroma_pred_raw = 0;
        uint32_t cpm = 0u;

        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(intra_modes, 0, sizeof(intra_modes));
        if (idx == 25) {
            /* I_PCM: aligned raw samples straight into the planes. */
            size_t byte_pos;
            int gy;

            dec->mb_kind[(size_t)addr] = 3u;
            br->bitpos = (br->bitpos + 7u) & ~(size_t)7u;
            byte_pos = br->bitpos >> 3;
            if (byte_pos > br->len || br->len - byte_pos < 384u) {
                return FC_ERR_TRUNCATED;
            }
            for (gy = 0; gy < 16; gy++) {
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(dec->y + (size_t)(mb_y * 16 + gy) * dec->coded_w +
                           (size_t)(mb_x * 16),
                       br->data + byte_pos + (size_t)gy * 16u, 16u);
            }
            for (i = 0; i < 2; i++) {
                uint8_t *plane = i == 0 ? dec->cb : dec->cr;
                uint32_t cw = dec->coded_w / 2u;
                for (gy = 0; gy < 8; gy++) {
                    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                    memcpy(plane + (size_t)(mb_y * 8 + gy) * cw + (size_t)(mb_x * 8),
                           br->data + byte_pos + 256u + (size_t)(i * 64) +
                               (size_t)gy * 8u,
                           8u);
                }
            }
            br->bitpos += (size_t)384u * 8u;
            for (i = 0; i < 16; i++) {
                int bx_rel = i & 3;
                int by_rel = (i >> 2) & 3;
                p_set_luma_nnz(ctx, mb_x, bx_rel, by_rel, 16);
                dec->mode4[(size_t)(mb_y * 4 + by_rel) * ((size_t)ctx->mb_width * 4u) +
                           (size_t)(mb_x * 4 + bx_rel)] = 2u;
            }
            for (i = 0; i < 2; i++) {
                int j;
                for (j = 0; j < 4; j++) {
                    p_set_chroma_nnz(ctx, i, mb_x, j & 1, (j >> 1) & 1, 16);
                }
            }
            p_mark_mb_intra(ctx, mb_x, mb_y);
            return FC_OK;
        }

        if (idx == 0) {
            dec->mb_kind[(size_t)addr] = 1u;
            for (i = 0; i < 16; i++) {
                int bx_rel = 0;
                int by_rel = 0;
                int gbx;
                int gby;
                int mode_a = 2;
                int mode_b = 2;
                int have_a = 0;
                int have_b = 0;
                int mpm;
                uint32_t flag = 0u;
                int mode;

                p_spec_block_pos(i, &bx_rel, &by_rel);
                gbx = mb_x * 4 + bx_rel;
                gby = mb_y * 4 + by_rel;
                if (gbx > 0 && p_mb_avail(dec, (gbx - 1) / 4, gby / 4)) {
                    have_a = 1;
                }
                if (gby > 0 && p_mb_avail(dec, gbx / 4, (gby - 1) / 4)) {
                    have_b = 1;
                }
                if (!have_a || !have_b) {
                    mpm = 2;
                } else {
                    int kind_a =
                        (int)dec->mb_kind[(size_t)(gby / 4) * (size_t)dec->mb_w +
                                          (size_t)((gbx - 1) / 4)];
                    int kind_b =
                        (int)dec->mb_kind[(size_t)((gby - 1) / 4) * (size_t)dec->mb_w +
                                          (size_t)(gbx / 4)];

                    mode_a = kind_a == 1
                                 ? (int)dec->mode4[(size_t)gby * ((size_t)ctx->mb_width * 4u) +
                                                   (size_t)(gbx - 1)]
                                 : 2;
                    mode_b = kind_b == 1
                                 ? (int)dec->mode4[(size_t)(gby - 1) * ((size_t)ctx->mb_width * 4u) +
                                                   (size_t)gbx]
                                 : 2;
                    mpm = mode_a < mode_b ? mode_a : mode_b;
                }
                if (mpm > 8) {
                    mpm = 2;
                }
                st = p_br_u1(br, &flag);
                if (st != FC_OK) {
                    return st;
                }
                if (flag != 0u) {
                    mode = mpm;
                } else {
                    uint32_t rem = 0u;
                    st = p_br_read(br, 3, &rem);
                    if (st != FC_OK) {
                        return st;
                    }
                    mode = (int)rem + ((int)rem >= mpm ? 1 : 0);
                }
                if (mode > 8) {
                    return FC_ERR_INVALID_FORMAT;
                }
                intra_modes[i] = mode;
                dec->mode4[(size_t)gby * ((size_t)ctx->mb_width * 4u) + (size_t)gbx] = (uint8_t)mode;
            }
            is_i16 = 0;
        } else {
            int j;
            dec->mb_kind[(size_t)addr] = 2u;
            pred_mode16 = fc_h264_i16_mb_type[idx - 1].pred_mode;
            cbp = fc_h264_i16_mb_type[idx - 1].cbp;
            for (j = 0; j < 16; j++) {
                int bx_rel = j & 3;
                int by_rel = (j >> 2) & 3;
                dec->mode4[(size_t)(mb_y * 4 + by_rel) * ((size_t)ctx->mb_width * 4u) +
                           (size_t)(mb_x * 4 + bx_rel)] = 2u;
            }
            is_i16 = 1;
        }

        st = p_br_ue(br, &cpm); /* intra_chroma_pred_mode */
        if (st != FC_OK) {
            return st;
        }
        if (cpm > 3u) {
            return FC_ERR_INVALID_FORMAT;
        }
        chroma_pred_raw = (int)cpm;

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
        qp_y = ctx->cur_qp;
        if ((cbp != 0 || is_i16) && qp_y == 0) {
            return FC_ERR_UNSUPPORTED;
        }
        if ((cbp & 0x30) != 0 &&
            (fc_h264_chroma_qp(qp_y, pps->chroma_qp_index_offset[0]) == 0 ||
             fc_h264_chroma_qp(qp_y, pps->chroma_qp_index_offset[1]) == 0)) {
            return FC_ERR_UNSUPPORTED;
        }

        st = p_parse_residual_levels(ctx, br, is_i16, cbp, &lv);
        if (st != FC_OK) {
            return st;
        }
        if (is_i16) {
            st = p_recon_intra16(dec, mb_x, mb_y, pred_mode16, qp_y, &lv);
            if (st != FC_OK) {
                return st;
            }
        } else {
            for (i = 0; i < 16; i++) {
                st = p_recon_intra4(dec, mb_x, mb_y, i, intra_modes[i], qp_y, cbp, &lv);
                if (st != FC_OK) {
                    return st;
                }
            }
        }
        st = p_recon_intra_chroma(dec, mb_x, mb_y, chroma_pred_raw);
        if (st != FC_OK) {
            return st;
        }
        p_add_chroma_residual(dec, pps, mb_x, mb_y, cbp, qp_y, &lv);
        p_mark_mb_intra(ctx, mb_x, mb_y);
        return FC_OK;
    }
}

static void p_skip_full(p_ctx_t *ctx, p_dec_t *dec, int mb_x, int mb_y)
{
    int mvx = 0;
    int mvy = 0;
    int j;
    int c;
    p_part_t part;

    ctx->cur_mb_x = mb_x;
    ctx->cur_mb_y = mb_y;
    dec->mb_slice[(size_t)(mb_y * (int)dec->mb_w + mb_x)] = (int16_t)dec->slice_idx;
    dec->mb_kind[(size_t)(mb_y * (int)dec->mb_w + mb_x)] = 4u;
    p_skip_mv(ctx, mb_x, mb_y, &mvx, &mvy);
    p_fill_partition(ctx, mb_x * 4, mb_y * 4, 4, 4, mvx, mvy, 0);
    for (j = 0; j < 16; j++) {
        p_set_luma_nnz(ctx, mb_x, j & 3, (j >> 2) & 3, 0);
    }
    for (c = 0; c < 2; c++) {
        for (j = 0; j < 4; j++) {
            p_set_chroma_nnz(ctx, c, mb_x, j & 1, (j >> 1) & 1, 0);
        }
    }
    part.bx = 0;
    part.by = 0;
    part.w = 4;
    part.h = 4;
    part.mvx = mvx;
    part.mvy = mvy;
    part.ref = 0;
    p_mc_partition(dec, mb_x, mb_y, &part);
}

/* Merge any SPS/PPS NALs in the list into persistent sets. */
static fc_status_t p_collect_into(const p_nal_list_t *list, p_sets_t *sets)
{
    size_t i;
    fc_status_t st;

    for (i = 0u; i < list->count; i++) {
        const p_nal_t *nal = &list->nals[i];
        if (nal->type == 7 && nal->rbsp_len > 0u) {
            p_sps_t sps;
            st = p_parse_sps(nal->rbsp, nal->rbsp_len, &sps);
            if (st != FC_OK) {
                return st;
            }
            st = fc_image_validate_dimensions(sps.width, sps.height);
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

typedef struct {
    size_t nal_idx;
    uint32_t first_mb;
    uint32_t slice_type;
} p_peek_t;

static fc_status_t p_peek_slices(const p_nal_list_t *list, p_peek_t **out, size_t *out_count)
{
    p_peek_t *arr = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t i;
    fc_status_t st = FC_OK;

    *out = NULL;
    *out_count = 0u;
    for (i = 0u; i < list->count && st == FC_OK; i++) {
        const p_nal_t *nal = &list->nals[i];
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
            break;
        }
        st = p_br_ue(&br, &slice_type);
        if (st != FC_OK) {
            break;
        }
        if (slice_type > 9u) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }
        /* Defense in depth (mirrors fc_h264.c): the first slice
         * must start at macroblock 0 and first_mb must strictly
         * increase. The < total_mb bound is enforced in
         * p_state_decode_p, which knows the SPS coded size. */
        if (count == 0u && first_mb != 0u) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }
        if (count > 0u && first_mb <= arr[count - 1u].first_mb) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }
        if (count == cap) {
            size_t new_cap = cap == 0u ? 4u : cap * 2u;
            size_t new_bytes = 0u;
            p_peek_t *grown = NULL;
            if (fc_checked_mul_size(new_cap, sizeof(*grown), &new_bytes) != FC_OK) {
                st = FC_ERR_OVERFLOW;
                break;
            }
            grown = (p_peek_t *)fc_mem_realloc(NULL, arr, new_bytes);
            if (grown == NULL) {
                st = FC_ERR_OOM;
                break;
            }
            arr = grown;
            cap = new_cap;
        }
        arr[count].nal_idx = i;
        arr[count].first_mb = first_mb;
        arr[count].slice_type = slice_type;
        count++;
    }
    if (st != FC_OK) {
        fc_mem_free(NULL, arr);
        return st;
    }
    *out = arr;
    *out_count = count;
    return FC_OK;
}

/* Read just frame_num (and POC lsb) from a slice header. */
static fc_status_t p_peek_frame_num(const p_nal_t *nal, const p_sets_t *sets, uint32_t *fn_out,
                                    uint32_t *poc_out)
{
    p_br_t br;
    uint32_t v = 0u;
    uint32_t pps_id = 0u;
    const p_pps_t *pps = NULL;
    const p_sps_t *sps = NULL;
    fc_status_t st;

    *fn_out = 0u;
    *poc_out = 0u;
    br.data = nal->rbsp;
    br.len = nal->rbsp_len;
    br.bitpos = 0u;
    st = p_br_ue(&br, &v); /* first_mb_in_slice */
    if (st != FC_OK) {
        return st;
    }
    st = p_br_ue(&br, &v); /* slice_type */
    if (st != FC_OK) {
        return st;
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
    st = p_br_read(&br, sps->log2_max_frame_num, &v);
    if (st != FC_OK) {
        return st;
    }
    *fn_out = v;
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
        *poc_out = v;
    }
    return FC_OK;
}

/* Retained decoded pictures, newest first (refs[0] is ref_idx 0).
 * List 0 without reordering is frame_num-descending, which for
 * sequential decoding is newest-first. Capped at 16 pictures;
 * ref_idx beyond the retained set is FC_ERR_UNSUPPORTED. */
#define P_MAX_REFS 16

typedef struct {
    uint8_t *y;
    uint8_t *cb;
    uint8_t *cr;
    uint32_t frame_num;
} p_refpic_t;

struct fc_h264_decoder_state {
    p_sets_t *sets;
    p_refpic_t refs[P_MAX_REFS];
    int nrefs;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t prev_frame_num;
    int has_frame_num;
    uint32_t poc_lsb;
};

fc_h264_decoder_state_t *fc_h264_decoder_create(void)
{
    struct fc_h264_decoder_state *state =
        (struct fc_h264_decoder_state *)fc_mem_calloc(NULL, 1u, sizeof(*state));

    if (state == NULL) {
        return NULL;
    }
    state->sets = (p_sets_t *)fc_mem_calloc(NULL, 1u, sizeof(*state->sets));
    if (state->sets == NULL) {
        fc_mem_free(NULL, state);
        return NULL;
    }
    return state;
}

static void p_drop_all_refs(struct fc_h264_decoder_state *state)
{
    int i;

    for (i = 0; i < state->nrefs; i++) {
        fc_mem_free(NULL, state->refs[i].y);
        fc_mem_free(NULL, state->refs[i].cb);
        fc_mem_free(NULL, state->refs[i].cr);
        state->refs[i].y = NULL;
        state->refs[i].cb = NULL;
        state->refs[i].cr = NULL;
    }
    state->nrefs = 0;
    state->has_frame_num = 0;
}

/* Insert a decoded picture at the head of the reference ring
 * (sliding window: the SPS max_num_ref_frames bounds the ring). */
static void p_insert_ref(struct fc_h264_decoder_state *state, uint8_t *y, uint8_t *cb,
                         uint8_t *cr, uint32_t frame_num, int max_ref_frames)
{
    int limit = max_ref_frames;
    int i;

    if (limit < 1) {
        limit = 1;
    }
    if (limit > P_MAX_REFS) {
        limit = P_MAX_REFS;
    }
    while (state->nrefs >= limit) {
        int last = state->nrefs - 1;
        fc_mem_free(NULL, state->refs[last].y);
        fc_mem_free(NULL, state->refs[last].cb);
        fc_mem_free(NULL, state->refs[last].cr);
        state->nrefs--;
    }
    for (i = state->nrefs; i > 0; i--) {
        state->refs[i] = state->refs[i - 1];
    }
    state->refs[0].y = y;
    state->refs[0].cb = cb;
    state->refs[0].cr = cr;
    state->refs[0].frame_num = frame_num;
    state->nrefs++;
}

void fc_h264_decoder_destroy(fc_h264_decoder_state_t *state)
{
    if (state == NULL) {
        return;
    }
    p_drop_all_refs(state);
    fc_mem_free(NULL, state->sets);
    fc_mem_free(NULL, state);
}

static void p_rgb_to_yuv_pixel(int r, int g, int b, int full_range, int *yy, int *cb, int *cr)
{
    if (full_range != 0) {
        *yy = (77 * r + 150 * g + 29 * b + 128) >> 8;
        *cb = ((-43 * r - 85 * g + 128 * b + 128) >> 8) + 128;
        *cr = ((128 * r - 107 * g - 21 * b + 128) >> 8) + 128;
    } else {
        *yy = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
        *cb = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
        *cr = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
    }
    *yy = fc_h264_clip8(*yy);
    *cb = fc_h264_clip8(*cb);
    *cr = fc_h264_clip8(*cr);
}

/* Decode an all-I access unit: intra decode, then keep the picture
 * as the YCbCr reference (RGB round trip, see the header note). */
static fc_status_t p_state_decode_i(struct fc_h264_decoder_state *state, const uint8_t *data,
                                    size_t len, const uint8_t *cp, size_t cp_len,
                                    const p_nal_list_t *list, fc_image_t **out)
{
    const p_sps_t *sps = NULL;
    fc_image_t *img = NULL;
    uint8_t *ry = NULL;
    uint8_t *rcb = NULL;
    uint8_t *rcr = NULL;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t cw;
    size_t y_count = 0u;
    size_t c_count = 0u;
    uint32_t fn = 0u;
    uint32_t poc = 0u;
    size_t k;
    fc_status_t st;

    for (k = 0u; k < (size_t)P_MAX_SPS; k++) {
        if (state->sets->has_sps[k] != 0u) {
            sps = &state->sets->sps[k];
            break;
        }
    }
    if (sps == NULL) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_image_validate_dimensions(sps->width, sps->height);
    if (st != FC_OK) {
        return st;
    }
    st = fc_h264_decode_frame__p_copy(data, len, cp, cp_len, &img);
    if (st != FC_OK) {
        return st;
    }
    coded_w = (uint32_t)sps->mb_width * 16u;
    coded_h = (uint32_t)sps->mb_height_map * 16u;
    cw = coded_w / 2u;
    if (fc_checked_mul_size((size_t)coded_w, (size_t)coded_h, &y_count) != FC_OK ||
        fc_checked_mul_size((size_t)cw, (size_t)(coded_h / 2u), &c_count) != FC_OK) {
        fc_image_destroy(img);
        return FC_ERR_OVERFLOW;
    }
    ry = (uint8_t *)fc_mem_calloc(NULL, y_count, 1u);
    rcb = (uint8_t *)fc_mem_calloc(NULL, c_count, 1u);
    rcr = (uint8_t *)fc_mem_calloc(NULL, c_count, 1u);
    if (ry == NULL || rcb == NULL || rcr == NULL) {
        fc_mem_free(NULL, ry);
        fc_mem_free(NULL, rcb);
        fc_mem_free(NULL, rcr);
        fc_image_destroy(img);
        return FC_ERR_OOM;
    }
    {
        uint32_t x;
        uint32_t y;
        for (y = 0u; y < coded_h; y++) {
            int dy = (int)y - (int)sps->crop_top;
            if (dy < 0) {
                dy = 0;
            } else if (dy >= (int)img->height) {
                dy = (int)img->height - 1;
            }
            for (x = 0u; x < coded_w; x++) {
                int dx = (int)x - (int)sps->crop_left;
                const uint8_t *px;
                int yy = 0;
                int cb = 0;
                int cr = 0;
                if (dx < 0) {
                    dx = 0;
                } else if (dx >= (int)img->width) {
                    dx = (int)img->width - 1;
                }
                px = img->data + (size_t)dy * img->stride + (size_t)dx * 3u;
                p_rgb_to_yuv_pixel(px[0], px[1], px[2], sps->full_range, &yy, &cb, &cr);
                ry[(size_t)y * coded_w + x] = (uint8_t)yy;
                if ((x & 1u) == 0u && (y & 1u) == 0u) {
                    rcb[(size_t)(y / 2u) * cw + (x / 2u)] = (uint8_t)cb;
                    rcr[(size_t)(y / 2u) * cw + (x / 2u)] = (uint8_t)cr;
                }
            }
        }
    }
    /* frame_num/POC of the first slice for sequence tracking. */
    for (k = 0u; k < list->count; k++) {
        if ((list->nals[k].type == 1 || list->nals[k].type == 5) &&
            list->nals[k].rbsp_len > 0u) {
            st = p_peek_frame_num(&list->nals[k], state->sets, &fn, &poc);
            break;
        }
    }
    if (st != FC_OK) {
        fc_mem_free(NULL, ry);
        fc_mem_free(NULL, rcb);
        fc_mem_free(NULL, rcr);
        fc_image_destroy(img);
        return st;
    }
    {
        int is_idr = 0;

        for (k = 0u; k < list->count; k++) {
            if (list->nals[k].type == 5) {
                is_idr = 1;
                break;
            }
        }
        if (is_idr || state->nrefs == 0 || state->coded_w != coded_w ||
            state->coded_h != coded_h) {
            p_drop_all_refs(state);
        }
        state->coded_w = coded_w;
        state->coded_h = coded_h;
        p_insert_ref(state, ry, rcb, rcr, fn, sps->max_ref_frames);
    }
    state->prev_frame_num = fn;
    state->has_frame_num = 1;
    state->poc_lsb = poc;
    *out = img;
    return FC_OK;
}

static fc_status_t p_state_decode_p(struct fc_h264_decoder_state *state, const p_nal_list_t *list,
                                    const p_peek_t *peeks, size_t slice_count, fc_image_t **out)
{
    p_ctx_t ctx;
    p_dec_t dec;
    p_refview_t views[P_MAX_REFS];
    fc_image_t *img = NULL;
    const p_sps_t *sps = NULL;
    size_t y_count = 0u;
    size_t c_count = 0u;
    size_t mb_count = 0u;
    size_t mode4_count = 0u;
    uint64_t total_mb64 = 0u;
    size_t si;
    uint32_t picture_frame_num = 0u;
    int have_picture_fn = 0;
    fc_status_t st = FC_OK;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&ctx, 0, sizeof(ctx));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&dec, 0, sizeof(dec));
    if (state->nrefs == 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (peeks == NULL || slice_count == 0u) {
        p_drop_all_refs(state);
        return FC_ERR_INVALID_FORMAT;
    }
    /* SPS from the first slice's PPS via its header below; coded
     * dimensions must match the retained reference. */
    {
        p_slice_t hdr0;
        st = p_parse_p_slice_header(&list->nals[peeks[0].nal_idx], state->sets, 1, &hdr0);
        if (st != FC_OK) {
            p_drop_all_refs(state);
            return st;
        }
        sps = hdr0.sps;
    }
    if ((uint32_t)sps->mb_width * 16u != state->coded_w ||
        (uint32_t)sps->mb_height_map * 16u != state->coded_h) {
        p_drop_all_refs(state);
        return FC_ERR_UNSUPPORTED;
    }
    dec.mb_w = (uint32_t)sps->mb_width;
    dec.mb_h = (uint32_t)sps->mb_height_map;
    dec.coded_w = state->coded_w;
    dec.coded_h = state->coded_h;
    {
        int ri;
        dec.refs = views;
        dec.nrefs = state->nrefs;
        for (ri = 0; ri < state->nrefs; ri++) {
            views[ri].y = state->refs[ri].y;
            views[ri].cb = state->refs[ri].cb;
            views[ri].cr = state->refs[ri].cr;
        }
    }
    /* Slice-boundary validation (mirrors fc_h264.c): the first
     * slice must start at macroblock 0, first_mb values must
     * strictly increase, and every first_mb must lie inside the
     * coded picture. Without the total_mb bound a later slice
     * could make end_mb run past the grid/plane allocations. */
    st = fc_image_validate_dimensions(sps->width, sps->height);
    if (st != FC_OK) {
        goto done;
    }
    total_mb64 = (uint64_t)dec.mb_w * (uint64_t)dec.mb_h;
    /* peeks[0].first_mb must be 0, so no separate bound check against
       total_mb64 is needed for it once total_mb64 itself is validated. */
    if (total_mb64 == 0u || total_mb64 > 0xffffffffull || peeks[0].first_mb != 0u) {
        st = FC_ERR_INVALID_FORMAT;
        goto done;
    }
    {
        size_t pi;

        for (pi = 1u; pi < slice_count; pi++) {
            if (peeks[pi].first_mb <= peeks[pi - 1u].first_mb ||
                (uint64_t)peeks[pi].first_mb >= total_mb64) {
                st = FC_ERR_INVALID_FORMAT;
                goto done;
            }
        }
    }
    if (fc_checked_mul_size((size_t)dec.coded_w, (size_t)dec.coded_h, &y_count) != FC_OK ||
        fc_checked_mul_size((size_t)(dec.coded_w / 2u), (size_t)(dec.coded_h / 2u),
                            &c_count) != FC_OK ||
        fc_checked_mul_size((size_t)dec.mb_w, (size_t)dec.mb_h, &mb_count) != FC_OK ||
        fc_checked_mul_size((size_t)dec.mb_w * 4u, (size_t)dec.mb_h * 4u, &mode4_count) != FC_OK) {
        st = FC_ERR_OVERFLOW;
        goto done;
    }
    dec.y = (uint8_t *)fc_mem_calloc(NULL, y_count, 1u);
    dec.cb = (uint8_t *)fc_mem_calloc(NULL, c_count, 1u);
    dec.cr = (uint8_t *)fc_mem_calloc(NULL, c_count, 1u);
    dec.mb_slice = (int16_t *)fc_mem_calloc(NULL, mb_count, sizeof(int16_t));
    dec.mb_kind = (uint8_t *)fc_mem_calloc(NULL, mb_count, 1u);
    dec.mode4 = (uint8_t *)fc_mem_calloc(NULL, mode4_count, 1u);
    if (dec.y == NULL || dec.cb == NULL || dec.cr == NULL || dec.mb_slice == NULL ||
        dec.mb_kind == NULL || dec.mode4 == NULL) {
        st = FC_ERR_OOM;
        goto done;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dec.y, 128, y_count);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dec.cb, 128, c_count);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dec.cr, 128, c_count);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dec.mode4, 2, mode4_count);
    {
        size_t k;
        size_t nmb = mb_count;
        for (k = 0u; k < nmb; k++) {
            dec.mb_slice[k] = -1;
        }
    }
    st = p_ctx_alloc(&ctx, sps->mb_width, sps->mb_height_map, sps->mb_height_map * 4);
    if (st != FC_OK) {
        goto done;
    }

    for (si = 0u; si < slice_count && st == FC_OK; si++) {
        p_slice_t hdr;
        uint32_t end_mb;
        uint32_t addr;

        st = p_parse_p_slice_header(&list->nals[peeks[si].nal_idx], state->sets, 1, &hdr);
        if (st != FC_OK) {
            break;
        }
        if (hdr.sps != sps) {
            st = FC_ERR_UNSUPPORTED;
            break;
        }
        if (hdr.pps->weighted_pred_flag != 0) {
            st = FC_ERR_UNSUPPORTED;
            break;
        }
        if (hdr.deblocking_idc != 1) {
            /* Deblocking-enabled P pictures are not filtered here. */
            st = FC_ERR_UNSUPPORTED;
            break;
        }
        if (sps->has_scaling || hdr.pps->has_scaling) {
            st = FC_ERR_UNSUPPORTED;
            break;
        }
        if (!have_picture_fn) {
            if (hdr.first_mb != 0u) {
                st = FC_ERR_INVALID_FORMAT;
                break;
            }
            if (state->has_frame_num) {
                uint32_t mask = sps->log2_max_frame_num >= 32
                                    ? 0xffffffffu
                                    : ((1u << (unsigned)sps->log2_max_frame_num) - 1u);
                uint32_t expected = (state->prev_frame_num + 1u) & mask;
                if (hdr.frame_num != expected) {
                    st = FC_ERR_INVALID_FORMAT;
                    break;
                }
            }
            picture_frame_num = hdr.frame_num;
            have_picture_fn = 1;
        } else if (hdr.frame_num != picture_frame_num) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }
        if (hdr.first_mb != peeks[si].first_mb) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }
        /* total_mb64 was validated above against the peeks, so
         * end_mb can never exceed the coded picture. */
        end_mb = (si + 1u < slice_count) ? peeks[si + 1u].first_mb : (uint32_t)total_mb64;
        if (hdr.first_mb >= end_mb || (si > 0u && hdr.first_mb == 0u)) {
            st = FC_ERR_INVALID_FORMAT;
            break;
        }
        ctx.cur_qp = hdr.qp;
        dec.slice_idx = (int)si;
        addr = hdr.first_mb;
        while (addr < end_mb && st == FC_OK) {
            uint32_t skip_run = 0u;
            uint32_t s;

            st = p_br_ue(&hdr.br, &skip_run);
            if (st != FC_OK) {
                break;
            }
            if (skip_run > end_mb - addr) {
                st = FC_ERR_INVALID_FORMAT;
                break;
            }
            for (s = 0u; s < skip_run; s++) {
                int mb_x = (int)(addr % dec.mb_w);
                int mb_y = (int)(addr / dec.mb_w);
                p_skip_full(&ctx, &dec, mb_x, mb_y);
                addr++;
            }
            if (addr >= end_mb) {
                break;
            }
            {
                int mb_x = (int)(addr % dec.mb_w);
                int mb_y = (int)(addr / dec.mb_w);
                st = p_decode_mb_full(&ctx, &dec, &hdr.br, mb_x, mb_y, hdr.ref_count_l0,
                                      hdr.pps);
                addr++;
            }
        }
        if (st == FC_OK && si == slice_count - 1u && addr != end_mb) {
            st = FC_ERR_INVALID_FORMAT;
        }
    }

    if (st == FC_OK) {
        int limited = sps->full_range != 1;
        int is709 = sps->matrix_coeffs == 1;
        uint32_t cw = dec.coded_w / 2u;
        uint32_t x;
        uint32_t y;

        st = fc_image_create((uint32_t)sps->width, (uint32_t)sps->height, FC_PIXFMT_RGB24, &img);
        if (st != FC_OK) {
            goto done;
        }
        for (y = 0u; y < img->height; y++) {
            uint32_t sy = (uint32_t)sps->crop_top + y;
            uint8_t *row = img->data + (size_t)y * img->stride;
            for (x = 0u; x < img->width; x++) {
                uint32_t sx = (uint32_t)sps->crop_left + x;
                int yv = (int)dec.y[(size_t)sy * dec.coded_w + sx];
                int cbv = (int)dec.cb[(size_t)(sy / 2u) * cw + (sx / 2u)];
                int crv = (int)dec.cr[(size_t)(sy / 2u) * cw + (sx / 2u)];
                row[x * 3u + 0u] =
                    fc_h264_yuv_to_rgb_channel(yv, cbv, crv, 0, limited, is709);
                row[x * 3u + 1u] =
                    fc_h264_yuv_to_rgb_channel(yv, cbv, crv, 1, limited, is709);
                row[x * 3u + 2u] =
                    fc_h264_yuv_to_rgb_channel(yv, cbv, crv, 2, limited, is709);
            }
        }
        /* Promote the decoded picture to the reference ring. */
        p_insert_ref(state, dec.y, dec.cb, dec.cr, picture_frame_num, sps->max_ref_frames);
        dec.y = NULL;
        dec.cb = NULL;
        dec.cr = NULL;
        state->prev_frame_num = picture_frame_num;
        state->has_frame_num = 1;
        *out = img;
        img = NULL;
    }

done:
    if (img != NULL) {
        fc_image_destroy(img);
    }
    if (st != FC_OK) {
        /* The retained reference no longer matches the stream
         * position; require resynchronisation at an I picture. */
        p_drop_all_refs(state);
    }
    p_ctx_free(&ctx);
    fc_mem_free(NULL, dec.y);
    fc_mem_free(NULL, dec.cb);
    fc_mem_free(NULL, dec.cr);
    fc_mem_free(NULL, dec.mb_slice);
    fc_mem_free(NULL, dec.mb_kind);
    fc_mem_free(NULL, dec.mode4);
    return st;
}

fc_status_t fc_h264_decode_frame_with_ref(fc_h264_decoder_state_t *state, const uint8_t *data,
                                          size_t len, const uint8_t *codec_private, size_t cp_len,
                                          fc_image_t **out)
{
    p_nal_list_t list;
    p_peek_t *peeks = NULL;
    size_t slice_count = 0u;
    size_t i;
    int all_i = 1;
    int all_p = 1;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (state == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL && (codec_private == NULL || cp_len == 0u)) {
        return FC_ERR_INVALID_ARG;
    }
    st = p_build_nal_list(data, len, codec_private, cp_len, &list);
    if (st != FC_OK) {
        return st;
    }
    st = p_collect_into(&list, state->sets);
    if (st != FC_OK) {
        p_nal_list_free(&list);
        return st;
    }
    st = p_peek_slices(&list, &peeks, &slice_count);
    if (st != FC_OK) {
        p_nal_list_free(&list);
        return st;
    }
    if (slice_count == 0u) {
        fc_mem_free(NULL, peeks);
        p_nal_list_free(&list);
        return FC_ERR_INVALID_FORMAT;
    }
    for (i = 0u; i < slice_count; i++) {
        uint32_t nos = peeks[i].slice_type % 5u;
        if (nos != 2u) {
            all_i = 0;
        }
        if (nos != 0u) {
            all_p = 0;
        }
    }
    if (all_i) {
        st = p_state_decode_i(state, data, len, codec_private, cp_len, &list, out);
    } else if (all_p) {
        st = p_state_decode_p(state, &list, peeks, slice_count, out);
    } else {
        st = FC_ERR_UNSUPPORTED;
    }
    fc_mem_free(NULL, peeks);
    p_nal_list_free(&list);
    return st;
}
