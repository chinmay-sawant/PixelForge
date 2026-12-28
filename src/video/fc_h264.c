#include "framecore/fc_h264.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"

/*
 * Intra-only H.264/AVC decoder (see fc_h264.h for the supported subset).
 *
 * Structure, in order:
 *  - bounds-checked Exp-Golomb bit reader and generic VLC reader;
 *  - CAVLC VLC tables (coeff_token / total_zeros / run_before) reproduced
 *    from ITU-T H.264 clause 9.2 tables;
 *  - SPS/PPS parsing (incl. scaling lists, cropping, VUI timing);
 *  - NAL splitting for Annex B byte streams and AVCC length-prefixed
 *    samples, with emulation-prevention removal to RBSP;
 *  - slice header parsing and CAVLC/CABAC macroblock decoding for I slices:
 *    I_NxN, I_16x16 and I_PCM macroblocks, 4x4 integer inverse transform,
 *    Hadamard DC transforms, dequantisation with the flat/custom scaling
 *    lists, intra prediction from already decoded neighbours, and
 *    BT.601/BT.709 limited/full-range YCbCr -> RGB24.
 */

#define FC_H264_MAX_SPS 32
#define FC_H264_MAX_PPS 256

/* ------------------------------------------------------------------ */
/* small helpers                                                      */
/* ------------------------------------------------------------------ */

static int fc_h264_clip8(int v)
{
    if (v < 0) {
        return 0;
    }
    if (v > 255) {
        return 255;
    }
    return v;
}

static uint32_t fc_h264_gcd32(uint32_t a, uint32_t b)
{
    while (b != 0u) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a == 0u ? 1u : a;
}

/* ------------------------------------------------------------------ */
/* bit reader                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bitpos;
} fc_br_t;

static fc_status_t fc_br_read(fc_br_t *br, int n, uint32_t *out)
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

static fc_status_t fc_br_u1(fc_br_t *br, uint32_t *out)
{
    return fc_br_read(br, 1, out);
}

static fc_status_t fc_br_ue(fc_br_t *br, uint32_t *out)
{
    uint32_t leading = 0u;
    uint32_t bit = 0u;
    uint32_t suffix = 0u;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = 0u;
    for (;;) {
        st = fc_br_u1(br, &bit);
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
    st = fc_br_read(br, (int)leading, &suffix);
    if (st != FC_OK) {
        return st;
    }
    *out = ((1u << leading) - 1u) + suffix;
    return FC_OK;
}

static fc_status_t fc_br_se(fc_br_t *br, int32_t *out)
{
    uint32_t code = 0u;
    fc_status_t st = fc_br_ue(br, &code);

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

/* Number of syntax bits in an RBSP buffer: total bits minus the
 * rbsp_stop_one_bit and the zero alignment bits after it. */
static size_t fc_rbsp_content_bits(const uint8_t *data, size_t len)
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

static const uint8_t fc_h264_coeff_token_len[4][4 * 17] = {
    {
         1, 0, 0, 0,
         6, 2, 0, 0,     8, 6, 3, 0,     9, 8, 7, 5,    10, 9, 8, 6,
        11,10, 9, 7,    13,11,10, 8,    13,13,11, 9,    13,13,13,10,
        14,14,13,11,    14,14,14,13,    15,15,14,14,    15,15,15,14,
        16,15,15,15,    16,16,16,15,    16,16,16,16,    16,16,16,16,
    },
    {
         2, 0, 0, 0,
         6, 2, 0, 0,     6, 5, 3, 0,     7, 6, 6, 4,     8, 6, 6, 4,
         8, 7, 7, 5,     9, 8, 8, 6,    11, 9, 9, 6,    11,11,11, 7,
        12,11,11, 9,    12,12,12,11,    12,12,12,11,    13,13,13,12,
        13,13,13,13,    13,14,13,13,    14,14,14,13,    14,14,14,14,
    },
    {
         4, 0, 0, 0,
         6, 4, 0, 0,     6, 5, 4, 0,     6, 5, 5, 4,     7, 5, 5, 4,
         7, 5, 5, 4,     7, 6, 6, 4,     7, 6, 6, 4,     8, 7, 7, 5,
         8, 8, 7, 6,     9, 8, 8, 7,     9, 9, 8, 8,     9, 9, 9, 8,
        10, 9, 9, 9,    10,10,10,10,    10,10,10,10,    10,10,10,10,
    },
    {
         6, 0, 0, 0,
         6, 6, 0, 0,     6, 6, 6, 0,     6, 6, 6, 6,     6, 6, 6, 6,
         6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,
         6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,
         6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,     6, 6, 6, 6,
    }
};

static const uint8_t fc_h264_coeff_token_bits[4][4 * 17] = {
    {
         1, 0, 0, 0,
         5, 1, 0, 0,     7, 4, 1, 0,     7, 6, 5, 3,     7, 6, 5, 3,
         7, 6, 5, 4,    15, 6, 5, 4,    11,14, 5, 4,     8,10,13, 4,
        15,14, 9, 4,    11,10,13,12,    15,14, 9,12,    11,10,13, 8,
        15, 1, 9,12,    11,14,13, 8,     7,10, 9,12,     4, 6, 5, 8,
    },
    {
         3, 0, 0, 0,
        11, 2, 0, 0,     7, 7, 3, 0,     7,10, 9, 5,     7, 6, 5, 4,
         4, 6, 5, 6,     7, 6, 5, 8,    15, 6, 5, 4,    11,14,13, 4,
        15,10, 9, 4,    11,14,13,12,     8,10, 9, 8,    15,14,13,12,
        11,10, 9,12,     7,11, 6, 8,     9, 8,10, 1,     7, 6, 5, 4,
    },
    {
        15, 0, 0, 0,
        15,14, 0, 0,    11,15,13, 0,     8,12,14,12,    15,10,11,11,
        11, 8, 9,10,     9,14,13, 9,     8,10, 9, 8,    15,14,13,13,
        11,14,10,12,    15,10,13,12,    11,14, 9,12,     8,10,13, 8,
        13, 7, 9,12,     9,12,11,10,     5, 8, 7, 6,     1, 4, 3, 2,
    },
    {
         3, 0, 0, 0,
         0, 1, 0, 0,     4, 5, 6, 0,     8, 9,10,11,    12,13,14,15,
        16,17,18,19,    20,21,22,23,    24,25,26,27,    28,29,30,31,
        32,33,34,35,    36,37,38,39,    40,41,42,43,    44,45,46,47,
        48,49,50,51,    52,53,54,55,    56,57,58,59,    60,61,62,63,
    }
};

static const uint8_t fc_h264_chroma_dc_coeff_token_len[4 * 5] = {
    2, 0, 0, 0,
    6, 1, 0, 0,
    6, 6, 3, 0,
    6, 7, 7, 6,
    6, 8, 8, 7,
};

static const uint8_t fc_h264_chroma_dc_coeff_token_bits[4 * 5] = {
    1, 0, 0, 0,
    7, 1, 0, 0,
    4, 6, 1, 0,
    3, 3, 2, 5,
    2, 3, 2, 0,
};

static const uint8_t fc_h264_total_zeros_len[15][16] = {
    {1,3,3,4,4,5,5,6,6,7,7,8,8,9,9,9},
    {3,3,3,3,3,4,4,4,4,5,5,6,6,6,6},
    {4,3,3,3,4,4,3,3,4,5,5,6,5,6},
    {5,3,4,4,3,3,3,4,3,4,5,5,5},
    {4,4,4,3,3,3,3,3,4,5,4,5},
    {6,5,3,3,3,3,3,3,4,3,6},
    {6,5,3,3,3,2,3,4,3,6},
    {6,4,5,3,2,2,3,3,6},
    {6,6,4,2,2,3,2,5},
    {5,5,3,2,2,2,4},
    {4,4,3,3,1,3},
    {4,4,2,1,3},
    {3,3,1,2},
    {2,2,1},
    {1,1},
};

static const uint8_t fc_h264_total_zeros_bits[15][16] = {
    {1,3,2,3,2,3,2,3,2,3,2,3,2,3,2,1},
    {7,6,5,4,3,5,4,3,2,3,2,3,2,1,0},
    {5,7,6,5,4,3,4,3,2,3,2,1,1,0},
    {3,7,5,4,6,5,4,3,3,2,2,1,0},
    {5,4,3,7,6,5,4,3,2,1,1,0},
    {1,1,7,6,5,4,3,2,1,1,0},
    {1,1,5,4,3,3,2,1,1,0},
    {1,1,1,3,3,2,2,1,0},
    {1,0,1,3,2,1,1,1},
    {1,0,1,3,2,1,1},
    {0,1,1,2,1,3},
    {0,1,1,1,1},
    {0,1,1,1},
    {0,1,1},
    {0,1},
};

static const uint8_t fc_h264_chroma_dc_total_zeros_len[3][4] = {
    {1, 2, 3, 3},
    {1, 2, 2, 0},
    {1, 1, 0, 0},
};

static const uint8_t fc_h264_chroma_dc_total_zeros_bits[3][4] = {
    {1, 1, 1, 0},
    {1, 1, 0, 0},
    {1, 0, 0, 0},
};

static const uint8_t fc_h264_run_len[7][16] = {
    {1,1},
    {1,2,2},
    {2,2,2,2},
    {2,2,2,3,3},
    {2,2,3,3,3,3},
    {2,3,3,3,3,3,3},
    {3,3,3,3,3,3,3,4,5,6,7,8,9,10,11},
};

static const uint8_t fc_h264_run_bits[7][16] = {
    {1,0},
    {1,1,0},
    {3,2,1,0},
    {3,2,1,1,0},
    {3,2,3,2,1,0},
    {3,0,1,3,2,5,4},
    {7,6,5,4,3,2,1,1,1,1,1,1,1,1,1},
};

static const uint8_t fc_h264_golomb_to_intra4x4_cbp[48] = {
    47, 31, 15, 0,  23, 27, 29, 30, 7,  11, 13, 14, 39, 43, 45, 46,
    16, 3,  5,  10, 12, 19, 21, 26, 28, 35, 37, 42, 44, 1,  2,  4,
    8,  17, 18, 20, 24, 6,  9,  22, 25, 32, 33, 34, 36, 40, 38, 41
};

/* raster index (row*4+col) of each position in zig-zag scan order */
static const uint8_t fc_h264_zigzag_scan[16] = {
    0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15
};

static const uint8_t fc_h264_scan2x2[4] = {0, 1, 2, 3};

/* normAdjust4x4: [qp%6][class], class 0=(even,even), 1=(odd,odd), 2=other */
static const int fc_h264_norm_adjust4[6][3] = {
    {10, 16, 13}, {11, 18, 14}, {13, 20, 16},
    {14, 23, 18}, {16, 25, 20}, {18, 29, 23},
};

/* chroma QP table for qP in 0..51 (bit depth 8) */
static const uint8_t fc_h264_chroma_qp_table[52] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17,
    18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 29, 30, 31, 32,
    32, 33, 34, 34, 35, 35, 36, 36, 37, 37, 37, 38, 38, 38, 39, 39,
    39, 39
};

static const uint8_t fc_h264_default_scaling4[2][16] = {
    {6, 13, 20, 28, 13, 20, 28, 32, 20, 28, 32, 37, 28, 32, 37, 42},
    {10, 14, 20, 24, 14, 20, 24, 27, 20, 24, 27, 30, 24, 27, 30, 34},
};

static const uint8_t fc_h264_default_scaling8[2][64] = {
    {6, 10, 13, 16, 18, 23, 25, 27,
     10, 11, 16, 18, 23, 25, 27, 29,
     13, 16, 18, 23, 25, 27, 29, 31,
     16, 18, 23, 25, 27, 29, 31, 33,
     18, 23, 25, 27, 29, 31, 33, 36,
     23, 25, 27, 29, 31, 33, 36, 38,
     25, 27, 29, 31, 33, 36, 38, 40,
     27, 29, 31, 33, 36, 38, 40, 42},
    {9, 13, 15, 17, 19, 21, 22, 24,
     13, 13, 17, 19, 21, 22, 24, 25,
     15, 17, 19, 21, 22, 24, 25, 27,
     17, 19, 21, 22, 24, 25, 27, 28,
     19, 21, 22, 24, 25, 27, 28, 30,
     21, 22, 24, 25, 27, 28, 30, 32,
     22, 24, 25, 27, 28, 30, 32, 33,
     24, 25, 27, 28, 30, 32, 33, 35},
};

static fc_status_t fc_h264_decode_vlc(fc_br_t *br, const uint8_t *lens,
                                      const uint8_t *bits, int count,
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
        fc_status_t st = fc_br_u1(br, &bit);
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
/* SPS / PPS                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    int id;
    int profile_idc;
    int constraint_flags; /* bits 0..5 = constraint_set0..5 flags */
    int level_idc;
    int chroma_format_idc;
    int separate_colour_plane;
    int bit_depth_luma;
    int bit_depth_chroma;
    int transform_bypass;
    uint8_t scaling4[6][16];
    uint8_t scaling8[6][64];
    int scaling_present;
    int log2_max_frame_num;
    int poc_type;
    int log2_max_poc_lsb_minus4;
    int delta_pic_order_always_zero;
    int mb_width;       /* in macroblocks */
    int mb_height_map;  /* in macroblock rows (map units) */
    int frame_mbs_only;
    int mb_aff_flag;
    int direct_8x8;
    uint32_t crop_left;   /* pixels */
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint32_t width;       /* display pixels after cropping */
    uint32_t height;
    int full_range;       /* -1 unknown, 0 limited, 1 full */
    int matrix_coeffs;    /* -1 unspecified */
    int timing_present;
    uint32_t fps_num;
    uint32_t fps_den;
} fc_sps_t;

typedef struct {
    int id;
    int sps_id;
    int entropy_coding_mode; /* 0 CAVLC, 1 CABAC */
    int pic_order_present;
    int init_qp;
    int chroma_qp_index_offset[2];
    int deblocking_present;
    int constrained_intra_pred;
    int redundant_pic_cnt_present;
    int transform_8x8_mode;
    uint8_t scaling4[6][16];
    uint8_t scaling8[6][64];
} fc_pps_t;

typedef struct {
    fc_sps_t *sps[FC_H264_MAX_SPS];
    fc_pps_t *pps[FC_H264_MAX_PPS];
} fc_param_sets_t;

static void fc_param_sets_free(fc_param_sets_t *ps)
{
    int i;
    if (ps == NULL) {
        return;
    }
    for (i = 0; i < FC_H264_MAX_SPS; i++) {
        fc_mem_free(NULL, ps->sps[i]);
        ps->sps[i] = NULL;
    }
    for (i = 0; i < FC_H264_MAX_PPS; i++) {
        fc_mem_free(NULL, ps->pps[i]);
        ps->pps[i] = NULL;
    }
}

static fc_status_t fc_h264_parse_scaling_list(fc_br_t *br, uint8_t *factors,
                                              int size,
                                              const uint8_t *preset,
                                              const uint8_t *fallback,
                                              const uint8_t *scan)
{
    uint32_t present = 0u;
    int last = 8;
    int next = 8;
    int i;
    fc_status_t st = fc_br_u1(br, &present);

    if (st != FC_OK) {
        return st;
    }
    if (present == 0u) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(factors, fallback, (size_t)size);
        return FC_OK;
    }
    for (i = 0; i < size; i++) {
        if (next != 0) {
            int32_t delta = 0;
            st = fc_br_se(br, &delta);
            if (st != FC_OK) {
                return st;
            }
            if (delta < -128 || delta > 127) {
                return FC_ERR_INVALID_FORMAT;
            }
            next = (last + (int)delta) & 0xff;
        }
        if (i == 0 && next == 0) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(factors, preset, (size_t)size);
            return FC_OK;
        }
        last = next != 0 ? next : last;
        factors[scan[i]] = (uint8_t)last;
    }
    return FC_OK;
}

/* Decodes the scaling matrices present in SPS or PPS. The fallback
 * chains follow the spec prediction process. include8 selects the
 * 8x8 lists (SPS always has them; PPS only with transform_8x8_mode). */
static fc_status_t fc_h264_decode_scaling_matrices(
    fc_br_t *br, int present, int is_sps, const fc_sps_t *sps,
    int include8, int chroma_format_idc,
    uint8_t scaling4[6][16], uint8_t scaling8[6][64])
{
    static const uint8_t scan8_direct[64] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
        32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
        48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63
    };
    const uint8_t *fallback4_0;
    const uint8_t *fallback4_3;
    const uint8_t *fallback8_0;
    const uint8_t *fallback8_3;
    fc_status_t st;
    int i;

    if (!present) {
        return FC_OK;
    }
    if (!is_sps && sps != NULL && sps->scaling_present) {
        fallback4_0 = sps->scaling4[0];
        fallback4_3 = sps->scaling4[3];
        fallback8_0 = sps->scaling8[0];
        fallback8_3 = sps->scaling8[3];
    } else {
        fallback4_0 = fc_h264_default_scaling4[0];
        fallback4_3 = fc_h264_default_scaling4[1];
        fallback8_0 = fc_h264_default_scaling8[0];
        fallback8_3 = fc_h264_default_scaling8[1];
    }

    for (i = 0; i < 6; i++) {
        const uint8_t *preset = fc_h264_default_scaling4[i >= 3 ? 1 : 0];
        const uint8_t *fallback = NULL;
        if (i == 0) {
            fallback = fallback4_0;
        } else if (i == 1) {
            fallback = scaling4[0];
        } else if (i == 2) {
            fallback = scaling4[1];
        } else if (i == 3) {
            fallback = fallback4_3;
        } else if (i == 4) {
            fallback = scaling4[3];
        } else {
            fallback = scaling4[4];
        }
        st = fc_h264_parse_scaling_list(br, scaling4[i], 16, preset,
                                        fallback, fc_h264_zigzag_scan);
        if (st != FC_OK) {
            return st;
        }
    }
    if (include8) {
        st = fc_h264_parse_scaling_list(br, scaling8[0], 64,
                                        fc_h264_default_scaling8[0],
                                        fallback8_0, scan8_direct);
        if (st != FC_OK) {
            return st;
        }
        st = fc_h264_parse_scaling_list(br, scaling8[3], 64,
                                        fc_h264_default_scaling8[1],
                                        fallback8_3, scan8_direct);
        if (st != FC_OK) {
            return st;
        }
        if (chroma_format_idc == 3) {
            st = fc_h264_parse_scaling_list(br, scaling8[1], 64,
                                            fc_h264_default_scaling8[0],
                                            scaling8[0], scan8_direct);
            if (st != FC_OK) {
                return st;
            }
            st = fc_h264_parse_scaling_list(br, scaling8[4], 64,
                                            fc_h264_default_scaling8[1],
                                            scaling8[3], scan8_direct);
            if (st != FC_OK) {
                return st;
            }
            st = fc_h264_parse_scaling_list(br, scaling8[2], 64,
                                            fc_h264_default_scaling8[0],
                                            scaling8[1], scan8_direct);
            if (st != FC_OK) {
                return st;
            }
            st = fc_h264_parse_scaling_list(br, scaling8[5], 64,
                                            fc_h264_default_scaling8[1],
                                            scaling8[4], scan8_direct);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

static fc_status_t fc_h264_parse_sps(const uint8_t *rbsp, size_t len,
                                     fc_sps_t **out)
{
    fc_br_t br;
    fc_sps_t *sps = NULL;
    fc_status_t st;
    uint32_t v = 0u;
    uint32_t sps_id = 0u;
    int half_profile = 0;
    int i;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (rbsp == NULL || len == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    sps = (fc_sps_t *)fc_mem_calloc(NULL, 1u, sizeof(*sps));
    if (sps == NULL) {
        return FC_ERR_OOM;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(sps->scaling4, 16, sizeof(sps->scaling4));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(sps->scaling8, 16, sizeof(sps->scaling8));
    sps->full_range = -1;
    sps->matrix_coeffs = -1;
    sps->chroma_format_idc = 1;
    sps->bit_depth_luma = 8;
    sps->bit_depth_chroma = 8;

    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    st = fc_br_read(&br, 8, &v);
    if (st != FC_OK) {
        goto fail;
    }
    sps->profile_idc = (int)v;
    for (i = 0; i < 6; i++) {
        st = fc_br_u1(&br, &v);
        if (st != FC_OK) {
            goto fail;
        }
        if (v != 0u) {
            sps->constraint_flags |= (1 << i);
        }
    }
    st = fc_br_read(&br, 2, &v);
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_read(&br, 8, &v);
    if (st != FC_OK) {
        goto fail;
    }
    sps->level_idc = (int)v;
    st = fc_br_ue(&br, &sps_id);
    if (st != FC_OK) {
        goto fail;
    }
    if (sps_id >= (uint32_t)FC_H264_MAX_SPS) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    sps->id = (int)sps_id;

    switch (sps->profile_idc) {
    case 100: case 110: case 122: case 244: case 44: case 83:
    case 86: case 118: case 128: case 138: case 139: case 134:
    case 135: case 144:
        half_profile = 1;
        break;
    default:
        break;
    }
    if (half_profile) {
        uint32_t chroma = 0u;
        uint32_t depth = 0u;
        uint32_t scaling_present = 0u;

        st = fc_br_ue(&br, &chroma);
        if (st != FC_OK) {
            goto fail;
        }
        if (chroma > 3u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->chroma_format_idc = (int)chroma;
        if (chroma == 3u) {
            st = fc_br_u1(&br, &v);
            if (st != FC_OK) {
                goto fail;
            }
            sps->separate_colour_plane = (int)v;
        }
        st = fc_br_ue(&br, &depth);
        if (st != FC_OK) {
            goto fail;
        }
        if (depth > 56u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->bit_depth_luma = (int)depth + 8;
        st = fc_br_ue(&br, &depth);
        if (st != FC_OK) {
            goto fail;
        }
        if (depth > 56u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->bit_depth_chroma = (int)depth + 8;
        st = fc_br_u1(&br, &v);
        if (st != FC_OK) {
            goto fail;
        }
        sps->transform_bypass = (int)v;
        st = fc_br_u1(&br, &scaling_present);
        if (st != FC_OK) {
            goto fail;
        }
        if (scaling_present != 0u) {
            sps->scaling_present = 1;
            st = fc_h264_decode_scaling_matrices(
                &br, 1, 1, NULL, 1, sps->chroma_format_idc,
                sps->scaling4, sps->scaling8);
            if (st != FC_OK) {
                goto fail;
            }
        }
    }

    if (sps->chroma_format_idc != 1 || sps->separate_colour_plane != 0 ||
        sps->bit_depth_luma != 8 || sps->bit_depth_chroma != 8) {
        st = FC_ERR_UNSUPPORTED;
        goto fail;
    }

    {
        uint32_t log2fn = 0u;
        st = fc_br_ue(&br, &log2fn);
        if (st != FC_OK) {
            goto fail;
        }
        if (log2fn > 12u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->log2_max_frame_num = (int)log2fn + 4;
    }

    st = fc_br_ue(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    if (v > 2u) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    sps->poc_type = (int)v;
    if (sps->poc_type == 0) {
        uint32_t t = 0u;
        st = fc_br_ue(&br, &t);
        if (st != FC_OK) {
            goto fail;
        }
        if (t > 12u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->log2_max_poc_lsb_minus4 = (int)t;
    } else if (sps->poc_type == 1) {
        uint32_t cycle_len = 0u;
        uint32_t ci;
        int32_t se = 0;

        st = fc_br_u1(&br, &v);
        if (st != FC_OK) {
            goto fail;
        }
        sps->delta_pic_order_always_zero = (int)v;
        st = fc_br_se(&br, &se);
        if (st != FC_OK) {
            goto fail;
        }
        st = fc_br_se(&br, &se);
        if (st != FC_OK) {
            goto fail;
        }
        st = fc_br_ue(&br, &cycle_len);
        if (st != FC_OK) {
            goto fail;
        }
        for (ci = 0u; ci < cycle_len; ci++) {
            st = fc_br_se(&br, &se);
            if (st != FC_OK) {
                goto fail;
            }
        }
    }

    st = fc_br_ue(&br, &v); /* max_num_ref_frames (ignored) */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_u1(&br, &v); /* gaps_in_frame_num_value_allowed_flag */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_ue(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    if (v >= 16384u) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    sps->mb_width = (int)v + 1;
    st = fc_br_ue(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    if (v >= 16384u) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    sps->mb_height_map = (int)v + 1;
    st = fc_br_u1(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    sps->frame_mbs_only = (int)v;
    if (sps->frame_mbs_only == 0) {
        st = fc_br_u1(&br, &v);
        if (st != FC_OK) {
            goto fail;
        }
        sps->mb_aff_flag = (int)v;
        st = FC_ERR_UNSUPPORTED;
        goto fail;
    }
    st = fc_br_u1(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    sps->direct_8x8 = (int)v;

    /* cropping units for 4:2:0 frame pictures: 2 x 2 */
    sps->crop_left = 0u;
    sps->crop_right = 0u;
    sps->crop_top = 0u;
    sps->crop_bottom = 0u;
    st = fc_br_u1(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    if (v != 0u) {
        uint32_t cl = 0u, cr = 0u, ct = 0u, cbm = 0u;
        st = fc_br_ue(&br, &cl);
        if (st != FC_OK) {
            goto fail;
        }
        st = fc_br_ue(&br, &cr);
        if (st != FC_OK) {
            goto fail;
        }
        st = fc_br_ue(&br, &ct);
        if (st != FC_OK) {
            goto fail;
        }
        st = fc_br_ue(&br, &cbm);
        if (st != FC_OK) {
            goto fail;
        }
        /* Each crop operand is in units of 2 luma samples per axis; reject
           operands that cannot fit the coded picture before the multiply
           can wrap in uint32 (wrong-picture guard, see OVERFLOW_AUDIT H2). */
        if (cl > (uint32_t)sps->mb_width * 8u || cr > (uint32_t)sps->mb_width * 8u ||
            ct > (uint32_t)sps->mb_height_map * 8u ||
            cbm > (uint32_t)sps->mb_height_map * 8u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->crop_left = cl * 2u;
        sps->crop_right = cr * 2u;
        sps->crop_top = ct * 2u;
        sps->crop_bottom = cbm * 2u;
    }

    {
        uint32_t coded_w = (uint32_t)sps->mb_width * 16u;
        uint32_t coded_h = (uint32_t)sps->mb_height_map * 16u;
        uint64_t crop_x = (uint64_t)sps->crop_left + (uint64_t)sps->crop_right;
        uint64_t crop_y = (uint64_t)sps->crop_top + (uint64_t)sps->crop_bottom;
        if (crop_x >= coded_w || crop_y >= coded_h) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        sps->width = coded_w - (uint32_t)crop_x;
        sps->height = coded_h - (uint32_t)crop_y;
        if (sps->width == 0u || sps->height == 0u) {
            st = FC_ERR_INVALID_FORMAT;
            goto fail;
        }
        st = fc_image_validate_dimensions(sps->width, sps->height);
        if (st != FC_OK) {
            goto fail;
        }
    }

    /* VUI parameters: parse up to and including timing info, which is
     * all this decoder needs from the VUI. */
    st = fc_br_u1(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    if (v != 0u) {
        uint32_t flag = 0u;

        st = fc_br_u1(&br, &flag); /* aspect_ratio_info_present */
        if (st != FC_OK) {
            goto fail;
        }
        if (flag != 0u) {
            uint32_t idc = 0u;
            st = fc_br_read(&br, 8, &idc);
            if (st != FC_OK) {
                goto fail;
            }
            if (idc == 255u) {
                st = fc_br_read(&br, 16, &v);
                if (st != FC_OK) {
                    goto fail;
                }
                st = fc_br_read(&br, 16, &v);
                if (st != FC_OK) {
                    goto fail;
                }
            }
        }
        st = fc_br_u1(&br, &flag); /* overscan_info_present */
        if (st != FC_OK) {
            goto fail;
        }
        if (flag != 0u) {
            st = fc_br_u1(&br, &v);
            if (st != FC_OK) {
                goto fail;
            }
        }
        st = fc_br_u1(&br, &flag); /* video_signal_type_present */
        if (st != FC_OK) {
            goto fail;
        }
        if (flag != 0u) {
            st = fc_br_read(&br, 3, &v); /* video_format */
            if (st != FC_OK) {
                goto fail;
            }
            st = fc_br_u1(&br, &v);
            if (st != FC_OK) {
                goto fail;
            }
            sps->full_range = (int)v;
            st = fc_br_u1(&br, &flag); /* colour_description_present */
            if (st != FC_OK) {
                goto fail;
            }
            if (flag != 0u) {
                st = fc_br_read(&br, 8, &v); /* colour_primaries */
                if (st != FC_OK) {
                    goto fail;
                }
                st = fc_br_read(&br, 8, &v); /* transfer_characteristics */
                if (st != FC_OK) {
                    goto fail;
                }
                st = fc_br_read(&br, 8, &v); /* matrix_coeffs */
                if (st != FC_OK) {
                    goto fail;
                }
                sps->matrix_coeffs = (int)v;
            }
        }
        st = fc_br_u1(&br, &flag); /* chroma_loc_info_present */
        if (st != FC_OK) {
            goto fail;
        }
        if (flag != 0u) {
            st = fc_br_ue(&br, &v);
            if (st != FC_OK) {
                goto fail;
            }
            st = fc_br_ue(&br, &v);
            if (st != FC_OK) {
                goto fail;
            }
        }
        st = fc_br_u1(&br, &flag); /* timing_info_present */
        if (st != FC_OK) {
            goto fail;
        }
        if (flag != 0u) {
            uint32_t num_units = 0u;
            uint32_t time_scale = 0u;
            st = fc_br_read(&br, 32, &num_units);
            if (st != FC_OK) {
                goto fail;
            }
            st = fc_br_read(&br, 32, &time_scale);
            if (st != FC_OK) {
                goto fail;
            }
            st = fc_br_u1(&br, &v); /* fixed_frame_rate_flag */
            if (st != FC_OK) {
                goto fail;
            }
            if (num_units != 0u && time_scale != 0u) {
                uint64_t den64 = (uint64_t)2u * (uint64_t)num_units;

                if (den64 <= 0xffffffffull) {
                    uint32_t den = (uint32_t)den64;
                    uint32_t g = fc_h264_gcd32(time_scale, den);
                    sps->timing_present = 1;
                    sps->fps_num = time_scale / g;
                    sps->fps_den = den / g;
                }
                /* Else 2*num_units would wrap uint32: leave fps at
                 * 0/0 (unknown) instead of reporting a wrapped rate. */
            }
        }
        /* Remaining VUI (HRD, bitstream restriction) is not needed. */
    }

    *out = sps;
    return FC_OK;

fail:
    fc_mem_free(NULL, sps);
    return st;
}

static fc_status_t fc_h264_parse_pps(const uint8_t *rbsp, size_t len,
                                     const fc_param_sets_t *sets,
                                     fc_pps_t **out)
{
    fc_br_t br;
    fc_pps_t *pps = NULL;
    const fc_sps_t *sps = NULL;
    fc_status_t st;
    uint32_t v = 0u;
    uint32_t pps_id = 0u;
    uint32_t sps_id = 0u;
    int32_t se = 0;
    int32_t chroma_offset0 = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (rbsp == NULL || len == 0u || sets == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    pps = (fc_pps_t *)fc_mem_calloc(NULL, 1u, sizeof(*pps));
    if (pps == NULL) {
        return FC_ERR_OOM;
    }
    pps->chroma_qp_index_offset[1] = 0;

    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    st = fc_br_ue(&br, &pps_id);
    if (st != FC_OK) {
        goto fail;
    }
    if (pps_id >= (uint32_t)FC_H264_MAX_PPS) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    pps->id = (int)pps_id;
    st = fc_br_ue(&br, &sps_id);
    if (st != FC_OK) {
        goto fail;
    }
    if (sps_id >= (uint32_t)FC_H264_MAX_SPS || sets->sps[sps_id] == NULL) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    pps->sps_id = (int)sps_id;
    sps = sets->sps[sps_id];

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(pps->scaling4, sps->scaling4, sizeof(pps->scaling4));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(pps->scaling8, sps->scaling8, sizeof(pps->scaling8));

    st = fc_br_u1(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    pps->entropy_coding_mode = (int)v;
    st = fc_br_u1(&br, &v);
    if (st != FC_OK) {
        goto fail;
    }
    pps->pic_order_present = (int)v;
    st = fc_br_ue(&br, &v); /* num_slice_groups_minus1 */
    if (st != FC_OK) {
        goto fail;
    }
    if (v != 0u) {
        st = FC_ERR_UNSUPPORTED;
        goto fail;
    }
    st = fc_br_ue(&br, &v); /* num_ref_idx_l0_default_active_minus1 */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_ue(&br, &v); /* num_ref_idx_l1_default_active_minus1 */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_u1(&br, &v); /* weighted_pred_flag */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_read(&br, 2, &v); /* weighted_bipred_idc */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_se(&br, &se);
    if (st != FC_OK) {
        goto fail;
    }
    pps->init_qp = (int)se + 26;
    st = fc_br_se(&br, &se); /* pic_init_qs_minus26 (ignored) */
    if (st != FC_OK) {
        goto fail;
    }
    st = fc_br_se(&br, &chroma_offset0);
    if (st != FC_OK) {
        goto fail;
    }
    if (chroma_offset0 < -12 || chroma_offset0 > 12) {
        st = FC_ERR_INVALID_FORMAT;
        goto fail;
    }
    pps->chroma_qp_index_offset[0] = (int)chroma_offset0;
    pps->chroma_qp_index_offset[1] = (int)chroma_offset0;

    st = fc_br_read(&br, 1, &v);
    if (st != FC_OK) {
        goto fail;
    }
    pps->deblocking_present = (int)v;
    st = fc_br_read(&br, 1, &v);
    if (st != FC_OK) {
        goto fail;
    }
    pps->constrained_intra_pred = (int)v;
    st = fc_br_read(&br, 1, &v);
    if (st != FC_OK) {
        goto fail;
    }
    pps->redundant_pic_cnt_present = (int)v;

    /* Optional trailing fields, present only when more_rbsp_data(). */
    {
        int no_more = 0;
        if ((sps->profile_idc == 66 || sps->profile_idc == 77 ||
             sps->profile_idc == 88) &&
            (sps->constraint_flags & 7) != 0) {
            no_more = 1;
        }
        if (!no_more && fc_rbsp_content_bits(rbsp, len) > br.bitpos) {
            uint32_t scaling_present = 0u;
            st = fc_br_read(&br, 1, &v); /* transform_8x8_mode_flag */
            if (st != FC_OK) {
                goto fail;
            }
            pps->transform_8x8_mode = (int)v;
            st = fc_br_read(&br, 1, &scaling_present);
            if (st != FC_OK) {
                goto fail;
            }
            if (scaling_present != 0u) {
                st = fc_h264_decode_scaling_matrices(
                    &br, 1, 0, sps, pps->transform_8x8_mode != 0,
                    sps->chroma_format_idc, pps->scaling4, pps->scaling8);
                if (st != FC_OK) {
                    goto fail;
                }
            }
            st = fc_br_se(&br, &se); /* second_chroma_qp_index_offset */
            if (st != FC_OK) {
                goto fail;
            }
            if (se < -12 || se > 12) {
                st = FC_ERR_INVALID_FORMAT;
                goto fail;
            }
            pps->chroma_qp_index_offset[1] = (int)se;
        }
    }

    *out = pps;
    return FC_OK;

fail:
    fc_mem_free(NULL, pps);
    return st;
}

/* ------------------------------------------------------------------ */
/* NAL splitting                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    int type;
    int ref_idc;
    uint8_t *rbsp;
    size_t rbsp_len;
} fc_nal_t;

typedef struct {
    fc_nal_t *nals;
    size_t count;
    size_t capacity;
    int avcc_length_size; /* 0 when not AVCC */
} fc_nal_list_t;

static void fc_nal_list_free(fc_nal_list_t *list)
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

/* Copies payload (after the NAL header byte) to a new RBSP buffer with
 * emulation prevention bytes (00 00 03) removed. */
static fc_status_t fc_nal_append(fc_nal_list_t *list, int type, int ref_idc,
                                 const uint8_t *payload, size_t payload_len)
{
    fc_nal_t *nal = NULL;
    uint8_t *buf = NULL;
    size_t i;
    size_t out_len = 0u;

    if (list->count == list->capacity) {
        size_t new_cap = 0;
        size_t new_bytes = 0;
        fc_nal_t *grown = NULL;
        if (list->capacity == 0u) {
            new_cap = 16u;
        } else if (fc_checked_mul_size(list->capacity, 2u, &new_cap) != FC_OK) {
            return FC_ERR_OVERFLOW;
        }
        if (fc_checked_mul_size(new_cap, sizeof(*grown), &new_bytes) != FC_OK) {
            return FC_ERR_OVERFLOW;
        }
        grown = (fc_nal_t *)fc_mem_realloc(NULL, list->nals, new_bytes);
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
        if (i + 2u < payload_len && payload[i] == 0u &&
            payload[i + 1u] == 0u && payload[i + 2u] == 3u) {
            buf[out_len++] = 0u;
            buf[out_len++] = 0u;
            i += 2u; /* loop increment skips the 0x03 byte */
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

static fc_status_t fc_h264_split_annexb(const uint8_t *data, size_t len,
                                        fc_nal_list_t *list)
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
        /* A zero byte directly before a start code belongs to the
         * start code (00 00 00 01) or is a trailing_zero_byte; RBSP
         * data ends with the rbsp stop bit in a non-zero byte. */
        while (end > header_pos && data[end - 1u] == 0u) {
            end--;
        }
        if (end > header_pos + 1u) {
            uint8_t header = data[header_pos];
            st = fc_nal_append(list, (int)(header & 31u),
                               (int)((header >> 5) & 3u), data + header_pos + 1u,
                               end - (header_pos + 1u));
            if (st != FC_OK) {
                return st;
            }
        }
        if (next == len) {
            break;
        }
        /* step over any zero bytes forming a 4-byte start code */
        pos = next;
        while (pos > header_pos && data[pos - 1u] == 0u && pos >= 3u && next > 0u) {
            /* next is the first 00 of 00 00 01; a preceding 00 makes
             * the code 4 bytes long but pos already points at the
             * 3-byte code, which is all that matters. */
            break;
        }
    }
    return FC_OK;
}

static fc_status_t fc_h264_split_avcc(const uint8_t *data, size_t len,
                                      int length_size, fc_nal_list_t *list)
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
            /* tolerate zero padding at the very end */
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
        st = fc_nal_append(list, (int)(header & 31u),
                           (int)((header >> 5) & 3u), data + pos + 1u,
                           (size_t)nalu_len - 1u);
        if (st != FC_OK) {
            return st;
        }
        pos += (size_t)nalu_len;
    }
    return FC_OK;
}

/* Parses an avcC record from codec_private. On success returns the
 * length size and appends SPS/PPS pseudo-NALs (avcC stores them
 * without the NAL header byte; a leading 0x67/0x68 header, when
 * present, is recognised and stripped). */
static fc_status_t fc_h264_parse_avcc(const uint8_t *cp, size_t cp_len,
                                      fc_nal_list_t *list, int *length_size_out)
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
        if (sps_len >= 2u && (sps_data[0] & 31u) == 7u &&
            (sps_data[0] & 0xe0u) == 0x60u) {
            skip = 1u;
        }
        st = fc_nal_append(list, 7, 3, sps_data + skip, (size_t)sps_len - skip);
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
            if (pps_len >= 2u && (pps_data[0] & 31u) == 8u &&
                (pps_data[0] & 0xe0u) == 0x60u) {
                skip = 1u;
            }
            st = fc_nal_append(list, 8, 3, pps_data + skip,
                               (size_t)pps_len - skip);
            if (st != FC_OK) {
                return st;
            }
            pos += (size_t)pps_len;
        }
    }
    return FC_OK;
}

/* Builds the NAL list from the access unit plus any avcC parameter
 * sets. AVCC is used when codec_private holds an avcC record;
 * otherwise the stream is treated as Annex B. */
static fc_status_t fc_h264_build_nal_list(const uint8_t *data, size_t len,
                                          const uint8_t *cp, size_t cp_len,
                                          fc_nal_list_t *list)
{
    fc_status_t st;
    int is_avcc = 0;
    int length_size = 4;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(list, 0, sizeof(*list));
    if (cp != NULL && cp_len >= 1u && cp[0] == 1u) {
        is_avcc = 1;
        st = fc_h264_parse_avcc(cp, cp_len, list, &length_size);
        if (st != FC_OK) {
            fc_nal_list_free(list);
            return st;
        }
    }
    if (data == NULL || len == 0u) {
        return is_avcc ? FC_OK : FC_ERR_INVALID_ARG;
    }
    /* An access unit that starts with an Annex B start code is
     * Annex B even when an avcC record is also supplied (the avcC
     * parameter sets above are still used). */
    if ((len >= 4u && data[0] == 0u && data[1] == 0u && data[2] == 0u &&
         data[3] == 1u) ||
        (len >= 3u && data[0] == 0u && data[1] == 0u && data[2] == 1u)) {
        is_avcc = 0;
    }
    if (is_avcc) {
        /* A sample may also be Annex B wrapped even with avcC in
         * some containers; prefer AVCC, fall back if it yields no
         * NALs at all. */
        size_t before = list->count;
        st = fc_h264_split_avcc(data, len, length_size, list);
        if (st != FC_OK) {
            fc_nal_list_free(list);
            return st;
        }
        if (list->count == before) {
            st = fc_h264_split_annexb(data, len, list);
            if (st != FC_OK) {
                fc_nal_list_free(list);
                return st;
            }
        }
        return FC_OK;
    }
    st = fc_h264_split_annexb(data, len, list);
    if (st != FC_OK && cp != NULL && cp_len > 0u) {
        /* codec_private may itself be an Annex B parameter set
         * stream; data is then likely AVCC with 4-byte lengths. */
        fc_nal_list_free(list);
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(list, 0, sizeof(*list));
        st = fc_h264_split_annexb(cp, cp_len, list);
        if (st == FC_OK) {
            st = fc_h264_split_avcc(data, len, 4, list);
        }
    }
    if (st != FC_OK) {
        fc_nal_list_free(list);
    }
    return st;
}

static fc_status_t fc_h264_collect_param_sets(const fc_nal_list_t *list,
                                              fc_param_sets_t *sets)
{
    size_t i;
    fc_status_t st = FC_OK;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(sets, 0, sizeof(*sets));
    for (i = 0u; i < list->count; i++) {
        const fc_nal_t *nal = &list->nals[i];
        if (nal->type == 7 && nal->rbsp_len > 0u) {
            fc_sps_t *sps = NULL;
            st = fc_h264_parse_sps(nal->rbsp, nal->rbsp_len, &sps);
            if (st != FC_OK) {
                return st;
            }
            fc_mem_free(NULL, sets->sps[sps->id]);
            sets->sps[sps->id] = sps;
        }
    }
    for (i = 0u; i < list->count; i++) {
        const fc_nal_t *nal = &list->nals[i];
        if (nal->type == 8 && nal->rbsp_len > 0u) {
            fc_pps_t *pps = NULL;
            st = fc_h264_parse_pps(nal->rbsp, nal->rbsp_len, sets, &pps);
            if (st != FC_OK) {
                return st;
            }
            fc_mem_free(NULL, sets->pps[pps->id]);
            sets->pps[pps->id] = pps;
        }
    }
    return FC_OK;
}

static const fc_sps_t *fc_h264_first_sps(const fc_param_sets_t *sets)
{
    int i;
    for (i = 0; i < FC_H264_MAX_SPS; i++) {
        if (sets->sps[i] != NULL) {
            return sets->sps[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* dequantisation and inverse transform                               */
/* ------------------------------------------------------------------ */

static int32_t fc_h264_dequant_coeff(int32_t level, int qp,
                                     const uint8_t *scaling, int pos)
{
    int row = pos >> 2;
    int col = pos & 3;
    int cls;
    int64_t ls;
    int div6;
    int64_t v;

    if (level == 0) {
        return 0;
    }
    if ((row & 1) != 0 && (col & 1) != 0) {
        cls = 1;
    } else if ((row & 1) == 0 && (col & 1) == 0) {
        cls = 0;
    } else {
        cls = 2;
    }
    ls = (int64_t)scaling[pos] * (int64_t)fc_h264_norm_adjust4[qp % 6][cls];
    div6 = qp / 6;
    if (div6 >= 4) {
        /* Left-shifting a negative value is UB; shift the magnitude in
           unsigned arithmetic and clamp before applying the sign. */
        uint64_t mag_level = (level < 0) ? (uint64_t)(-(int64_t)level) : (uint64_t)level;
        uint64_t mag_ls = (ls < 0) ? (uint64_t)(-ls) : (uint64_t)ls;
        uint64_t mag = (mag_level * mag_ls) << (unsigned)(div6 - 4);
        int negative = (level < 0) != (ls < 0);
        if (mag > 2000000000ull) {
            v = negative ? -2000000000ll : 2000000000ll;
        } else {
            v = negative ? -(int64_t)mag : (int64_t)mag;
        }
    } else {
        int64_t add = 1ll << (unsigned)(3 - div6);
        v = ((int64_t)level * ls + add) >> (unsigned)(4 - div6);
    }
    if (v > 2000000000ll) {
        v = 2000000000ll;
    } else if (v < -2000000000ll) {
        v = -2000000000ll;
    }
    return (int32_t)v;
}

static void fc_h264_idct_add4(const int32_t *deq, uint8_t *plane,
                              uint32_t stride, uint32_t x0, uint32_t y0)
{
    int64_t b[16]; /* widened: transform sums can exceed int32 range */
    int i;
    int j;

    for (i = 0; i < 16; i++) {
        if (deq[i] == 0) {
            /* still need the generic path only when any coeff is
             * non-zero; handled by the caller skipping all-zero
             * blocks, but keep correctness here */
        }
        b[i] = deq[i];
    }
    b[0] += 32;
    /* horizontal transform on each row */
    for (i = 0; i < 4; i++) {
        int64_t v0 = b[i * 4 + 0];
        int64_t v1 = b[i * 4 + 1];
        int64_t v2 = b[i * 4 + 2];
        int64_t v3 = b[i * 4 + 3];
        int64_t z0 = v0 + v2;
        int64_t z1 = v0 - v2;
        int64_t z2 = (v1 >> 1) - v3;
        int64_t z3 = v1 + (v3 >> 1);
        b[i * 4 + 0] = z0 + z3;
        b[i * 4 + 1] = z1 + z2;
        b[i * 4 + 2] = z1 - z2;
        b[i * 4 + 3] = z0 - z3;
    }
    /* vertical transform on each column, adding to prediction */
    for (j = 0; j < 4; j++) {
        int64_t v0 = b[0 * 4 + j];
        int64_t v1 = b[1 * 4 + j];
        int64_t v2 = b[2 * 4 + j];
        int64_t v3 = b[3 * 4 + j];
        int64_t z0 = v0 + v2;
        int64_t z1 = v0 - v2;
        int64_t z2 = (v1 >> 1) - v3;
        int64_t z3 = v1 + (v3 >> 1);
        int64_t out[4];
        int r;
        out[0] = (z0 + z3) >> 6;
        out[1] = (z1 + z2) >> 6;
        out[2] = (z1 - z2) >> 6;
        out[3] = (z0 - z3) >> 6;
        for (r = 0; r < 4; r++) {
            uint8_t *dst = plane + (size_t)(y0 + (uint32_t)r) * stride +
                           (x0 + (uint32_t)j);
            *dst = (uint8_t)fc_h264_clip8((int)*dst + (int)out[r]);
        }
    }
}

static int fc_h264_block_all_zero(const int32_t *block, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if (block[i] != 0) {
            return 0;
        }
    }
    return 1;
}

/* Inverse Hadamard transform of the 4x4 luma DC block for Intra_16x16,
 * combined with DC dequantisation. out_dc[block] (raster block order
 * inside the macroblock) is the dequantised DC coefficient feeding
 * each 4x4 inverse transform. */
static void fc_h264_luma_dc_dequant(const int32_t *dc_raster, int qp,
                                    const uint8_t *scaling_y,
                                    int32_t *out_dc)
{
    int32_t temp[16];
    int32_t f[16];
    int64_t qmul;
    int i;
    int j;

    for (i = 0; i < 4; i++) {
        int32_t c0 = dc_raster[i * 4 + 0];
        int32_t c1 = dc_raster[i * 4 + 1];
        int32_t c2 = dc_raster[i * 4 + 2];
        int32_t c3 = dc_raster[i * 4 + 3];
        int32_t a = c0 + c2;
        int32_t b = c0 - c2;
        int32_t d = c1 - c3;
        int32_t e = c1 + c3;
        temp[i * 4 + 0] = a + e;
        temp[i * 4 + 1] = b + d;
        temp[i * 4 + 2] = b - d;
        temp[i * 4 + 3] = a - e;
    }
    for (j = 0; j < 4; j++) {
        int32_t t0 = temp[0 * 4 + j];
        int32_t t1 = temp[1 * 4 + j];
        int32_t t2 = temp[2 * 4 + j];
        int32_t t3 = temp[3 * 4 + j];
        int32_t a = t0 + t2;
        int32_t b = t0 - t2;
        int32_t d = t1 - t3;
        int32_t e = t1 + t3;
        f[0 * 4 + j] = a + e;
        f[1 * 4 + j] = b + d;
        f[2 * 4 + j] = b - d;
        f[3 * 4 + j] = a - e;
    }
    qmul = (int64_t)fc_h264_norm_adjust4[qp % 6][0] *
           (int64_t)scaling_y[0] << (unsigned)(qp / 6 + 2);
    for (i = 0; i < 16; i++) {
        int64_t v = ((int64_t)f[i] * qmul + 128) >> 8;
        if (v > 2000000000ll) {
            v = 2000000000ll;
        } else if (v < -2000000000ll) {
            v = -2000000000ll;
        }
        out_dc[i] = (int32_t)v;
    }
}

/* Inverse Hadamard transform of the 2x2 chroma DC block, combined
 * with DC dequantisation. */
static void fc_h264_chroma_dc_dequant(const int32_t *dc_in, int qp,
                                      const uint8_t *scaling,
                                      int32_t *out_dc)
{
    int32_t a = dc_in[0];
    int32_t b = dc_in[1];
    int32_t c = dc_in[2];
    int32_t d = dc_in[3];
    int32_t f[4];
    int64_t qmul;
    int i;

    f[0] = a + b + c + d;
    f[1] = a - b + c - d;
    f[2] = a + b - c - d;
    f[3] = a - b - c + d;
    qmul = (int64_t)fc_h264_norm_adjust4[qp % 6][0] *
           (int64_t)scaling[0] << (unsigned)(qp / 6 + 2);
    for (i = 0; i < 4; i++) {
        int64_t v = ((int64_t)f[i] * qmul) >> 7;
        if (v > 2000000000ll) {
            v = 2000000000ll;
        } else if (v < -2000000000ll) {
            v = -2000000000ll;
        }
        out_dc[i] = (int32_t)v;
    }
}

static int fc_h264_chroma_qp(int qp_y, int offset)
{
    int qpi = qp_y + offset;
    if (qpi < 0) {
        qpi = 0;
    }
    if (qpi > 51) {
        qpi = 51;
    }
    return (int)fc_h264_chroma_qp_table[qpi];
}

/* ------------------------------------------------------------------ */
/* CAVLC residual block decoding                                      */
/* ------------------------------------------------------------------ */

static fc_status_t fc_h264_decode_residual(fc_br_t *br, int32_t *coeff,
                                           int max_coeff, const uint8_t *scan,
                                           int start_idx, int nc,
                                           int is_chroma_dc, int *total_out)
{
    int symbol = -1;
    int total = 0;
    int trailing = 0;
    int32_t level[16];
    int run[16];
    int zeros_left = 0;
    int suffix_length;
    int i;
    fc_status_t st;

    for (i = 0; i < 16; i++) {
        level[i] = 0;
        run[i] = 0;
    }
    if (total_out != NULL) {
        *total_out = 0;
    }

    if (is_chroma_dc) {
        st = fc_h264_decode_vlc(br, fc_h264_chroma_dc_coeff_token_len,
                                fc_h264_chroma_dc_coeff_token_bits, 4 * 5,
                                &symbol);
    } else {
        int table = nc < 2 ? 0 : (nc < 4 ? 1 : (nc < 8 ? 2 : 3));
        st = fc_h264_decode_vlc(br, fc_h264_coeff_token_len[table],
                                fc_h264_coeff_token_bits[table], 4 * 17,
                                &symbol);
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
        st = fc_br_u1(br, &sign);
        if (st != FC_OK) {
            return st;
        }
        level[i] = sign != 0u ? -1 : 1;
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
            st = fc_br_u1(br, &bit);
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
            st = fc_br_read(br, suffix_size, &suffix);
            if (st != FC_OK) {
                return st;
            }
        }
        {
            int pmin = prefix < 15 ? prefix : 15;
            level_code = (int64_t)(pmin << (unsigned)suffix_length) +
                         (int64_t)suffix;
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
        level[i] = lev;
        if (suffix_length == 0) {
            suffix_length = 1;
        }
        {
            int32_t abs_lev = lev < 0 ? -lev : lev;
            if (suffix_length < 6 &&
                abs_lev > (3 << (unsigned)(suffix_length - 1))) {
                suffix_length++;
            }
        }
    }

    if (total == max_coeff) {
        zeros_left = 0;
    } else if (is_chroma_dc) {
        st = fc_h264_decode_vlc(
            br, fc_h264_chroma_dc_total_zeros_len[total - 1],
            fc_h264_chroma_dc_total_zeros_bits[total - 1], 4, &symbol);
        if (st != FC_OK) {
            return st;
        }
        zeros_left = symbol;
    } else {
        st = fc_h264_decode_vlc(br, fc_h264_total_zeros_len[total - 1],
                                fc_h264_total_zeros_bits[total - 1], 16,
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
                st = fc_h264_decode_vlc(
                    br, fc_h264_run_len[zeros_left - 1],
                    fc_h264_run_bits[zeros_left - 1], 16, &run_before);
            } else {
                st = fc_h264_decode_vlc(br, fc_h264_run_len[6],
                                        fc_h264_run_bits[6], 16, &run_before);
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
    run[total - 1] = zeros_left;

    {
        int coeff_num = -1;
        for (i = total - 1; i >= 0; i--) {
            int scan_pos;
            coeff_num += run[i] + 1;
            if (coeff_num >= max_coeff) {
                return FC_ERR_INVALID_FORMAT;
            }
            scan_pos = start_idx + coeff_num;
            if (scan_pos >= 16) {
                return FC_ERR_INVALID_FORMAT;
            }
            coeff[scan[scan_pos]] = level[i];
        }
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* CABAC arithmetic engine (H.264 clause 9.3)                         */
/*                                                                    */
/* Bit-serial spec model: range/offset are resynchronised by reading */
/* one stream bit at a time, so the underlying bit reader position   */
/* is always the spec conceptual position (this is what makes the    */
/* I_PCM byte alignment below exact). Contexts are initialised from  */
/* the I-slice (m, n) table via initValue = Clip3(1, 126,             */
/* ((m * SliceQPy) >> 4) + n), mapped to (pStateIdx, valMPS).        */
/* ------------------------------------------------------------------ */

#define FC_H264_CABAC_CTX_COUNT 460

static const uint8_t fc_h264_range_lps[64][4] = {
    {128, 176, 208, 240}, {128, 167, 197, 227},
    {128, 158, 187, 216}, {123, 150, 178, 205},
    {116, 142, 169, 195}, {111, 135, 160, 185},
    {105, 128, 152, 175}, {100, 122, 144, 166},
    {95, 116, 137, 158},  {90, 110, 130, 150},
    {85, 104, 123, 142},  {81, 99, 117, 135},
    {77, 94, 111, 128},   {73, 89, 105, 122},
    {69, 85, 100, 116},   {66, 80, 95, 110},
    {62, 76, 90, 104},    {59, 72, 86, 99},
    {56, 69, 81, 94},     {53, 65, 77, 89},
    {51, 62, 73, 85},     {48, 59, 69, 80},
    {46, 56, 66, 76},     {43, 53, 63, 72},
    {41, 50, 59, 69},     {39, 48, 56, 65},
    {37, 45, 54, 62},     {35, 43, 51, 59},
    {33, 41, 48, 56},     {32, 39, 46, 53},
    {30, 37, 43, 50},     {29, 35, 41, 48},
    {27, 33, 39, 45},     {26, 31, 37, 43},
    {24, 30, 35, 41},     {23, 28, 33, 39},
    {22, 27, 32, 37},     {21, 26, 30, 35},
    {20, 24, 29, 33},     {19, 23, 27, 31},
    {18, 22, 26, 30},     {17, 21, 25, 28},
    {16, 20, 23, 27},     {15, 19, 22, 25},
    {14, 18, 21, 24},     {14, 17, 20, 23},
    {13, 16, 19, 22},     {12, 15, 18, 21},
    {12, 14, 17, 20},     {11, 14, 16, 19},
    {11, 13, 15, 18},     {10, 12, 15, 17},
    {10, 12, 14, 16},     {9, 11, 13, 15},
    {9, 11, 12, 14},      {8, 10, 12, 14},
    {8, 9, 11, 13},       {7, 9, 11, 12},
    {7, 9, 10, 12},       {7, 8, 10, 11},
    {6, 8, 9, 11},        {6, 7, 9, 10},
    {6, 7, 8, 9},         {2, 2, 2, 2},
};

static const uint8_t fc_h264_trans_mps[64] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
    33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48,
    49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 62, 63,
};

static const uint8_t fc_h264_trans_lps[64] = {
    0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

/* I-slice context init (m, n) pairs, ctxIdx 0..459 (spec Table 9-5
 * init values for slice types I/SI, cabac_init_idc inferred 0). */
static const int8_t fc_h264_cabac_init_i[FC_H264_CABAC_CTX_COUNT][2] = {
    {20, -15}, {2, 54}, {3, 74}, {20, -15}, {2, 54}, {3, 74},
    {-28, 127}, {-23, 104}, {-6, 53}, {-1, 54}, {7, 51}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
    {0, 41}, {0, 63}, {0, 63}, {0, 63}, {-9, 83}, {4, 86},
    {0, 97}, {-7, 72}, {13, 41}, {3, 62}, {0, 11}, {1, 55},
    {0, 69}, {-17, 127}, {-13, 102}, {0, 82}, {-7, 74}, {-21, 107},
    {-27, 127}, {-31, 127}, {-24, 127}, {-18, 95}, {-27, 127}, {-21, 114},
    {-30, 127}, {-17, 123}, {-12, 115}, {-16, 122}, {-11, 115}, {-12, 63},
    {-2, 68}, {-15, 84}, {-13, 104}, {-3, 70}, {-8, 93}, {-10, 90},
    {-30, 127}, {-1, 74}, {-6, 97}, {-7, 91}, {-20, 127}, {-4, 56},
    {-5, 82}, {-7, 76}, {-22, 125}, {-7, 93}, {-11, 87}, {-3, 77},
    {-5, 71}, {-4, 63}, {-4, 68}, {-12, 84}, {-7, 62}, {-7, 65},
    {8, 61}, {5, 56}, {-2, 66}, {1, 64}, {0, 61}, {-2, 78},
    {1, 50}, {7, 52}, {10, 35}, {0, 44}, {11, 38}, {1, 45},
    {0, 46}, {5, 44}, {31, 17}, {1, 51}, {7, 50}, {28, 19},
    {16, 33}, {14, 62}, {-13, 108}, {-15, 100}, {-13, 101}, {-13, 91},
    {-12, 94}, {-10, 88}, {-16, 84}, {-10, 86}, {-7, 83}, {-13, 87},
    {-19, 94}, {1, 70}, {0, 72}, {-5, 74}, {18, 59}, {-8, 102},
    {-15, 100}, {0, 95}, {-4, 75}, {2, 72}, {-11, 75}, {-3, 71},
    {15, 46}, {-13, 69}, {0, 62}, {0, 65}, {21, 37}, {-15, 72},
    {9, 57}, {16, 54}, {0, 62}, {12, 72}, {24, 0}, {15, 9},
    {8, 25}, {13, 18}, {15, 9}, {13, 19}, {10, 37}, {12, 18},
    {6, 29}, {20, 33}, {15, 30}, {4, 45}, {1, 58}, {0, 62},
    {7, 61}, {12, 38}, {11, 45}, {15, 39}, {11, 42}, {13, 44},
    {16, 45}, {12, 41}, {10, 49}, {30, 34}, {18, 42}, {10, 55},
    {17, 51}, {17, 46}, {0, 89}, {26, -19}, {22, -17}, {26, -17},
    {30, -25}, {28, -20}, {33, -23}, {37, -27}, {33, -23}, {40, -28},
    {38, -17}, {33, -11}, {40, -15}, {41, -6}, {38, 1}, {41, 17},
    {30, -6}, {27, 3}, {26, 22}, {37, -16}, {35, -4}, {38, -8},
    {38, -3}, {37, 3}, {38, 5}, {42, 0}, {35, 16}, {39, 22},
    {14, 48}, {27, 37}, {21, 60}, {12, 68}, {2, 97}, {-3, 71},
    {-6, 42}, {-5, 50}, {-3, 54}, {-2, 62}, {0, 58}, {1, 63},
    {-2, 72}, {-1, 74}, {-9, 91}, {-5, 67}, {-5, 27}, {-3, 39},
    {-2, 44}, {0, 46}, {-16, 64}, {-8, 68}, {-10, 78}, {-6, 77},
    {-10, 86}, {-12, 92}, {-15, 55}, {-10, 60}, {-6, 62}, {-4, 65},
    {-12, 73}, {-8, 76}, {-7, 80}, {-9, 88}, {-17, 110}, {-11, 97},
    {-20, 84}, {-11, 79}, {-6, 73}, {-4, 74}, {-13, 86}, {-13, 96},
    {-11, 97}, {-19, 117}, {-8, 78}, {-5, 33}, {-4, 48}, {-2, 53},
    {-3, 62}, {-13, 71}, {-10, 79}, {-12, 86}, {-13, 90}, {-14, 97},
    {0, 0}, {-6, 93}, {-6, 84}, {-8, 79}, {0, 66}, {-1, 71},
    {0, 62}, {-2, 60}, {-2, 59}, {-5, 75}, {-3, 62}, {-4, 58},
    {-9, 66}, {-1, 79}, {0, 71}, {3, 68}, {10, 44}, {-7, 62},
    {15, 36}, {14, 40}, {16, 27}, {12, 29}, {1, 44}, {20, 36},
    {18, 32}, {5, 42}, {1, 48}, {10, 62}, {17, 46}, {9, 64},
    {-12, 104}, {-11, 97}, {-16, 96}, {-7, 88}, {-8, 85}, {-7, 85},
    {-9, 85}, {-13, 88}, {4, 66}, {-3, 77}, {-3, 76}, {-6, 76},
    {10, 58}, {-1, 76}, {-1, 83}, {-7, 99}, {-14, 95}, {2, 95},
    {0, 76}, {-5, 74}, {0, 70}, {-11, 75}, {1, 68}, {0, 65},
    {-14, 73}, {3, 62}, {4, 62}, {-1, 68}, {-13, 75}, {11, 55},
    {5, 64}, {12, 70}, {15, 6}, {6, 19}, {7, 16}, {12, 14},
    {18, 13}, {13, 11}, {13, 15}, {15, 16}, {12, 23}, {13, 23},
    {15, 20}, {14, 26}, {14, 44}, {17, 40}, {17, 47}, {24, 17},
    {21, 21}, {25, 22}, {31, 27}, {22, 29}, {19, 35}, {14, 50},
    {10, 57}, {7, 63}, {-2, 77}, {-4, 82}, {-3, 94}, {9, 69},
    {-12, 109}, {36, -35}, {36, -34}, {32, -26}, {37, -30}, {44, -32},
    {34, -18}, {34, -15}, {40, -15}, {33, -7}, {35, -5}, {33, 0},
    {38, 2}, {33, 13}, {23, 35}, {13, 58}, {29, -3}, {26, 0},
    {22, 30}, {31, -7}, {35, -15}, {34, -3}, {34, 3}, {36, -1},
    {34, 5}, {32, 11}, {35, 5}, {34, 12}, {39, 11}, {30, 29},
    {34, 26}, {29, 39}, {19, 66}, {31, 21}, {31, 31}, {25, 50},
    {-17, 120}, {-20, 112}, {-18, 114}, {-11, 85}, {-15, 92}, {-14, 89},
    {-26, 71}, {-15, 81}, {-14, 80}, {0, 68}, {-14, 70}, {-24, 56},
    {-23, 68}, {-24, 50}, {-11, 74}, {23, -13}, {26, -13}, {40, -15},
    {49, -14}, {44, 3}, {45, 6}, {44, 34}, {33, 54}, {19, 82},
    {-3, 75}, {-1, 23}, {1, 34}, {1, 43}, {0, 54}, {-2, 55},
    {0, 61}, {1, 64}, {0, 68}, {-9, 92}, {-14, 106}, {-13, 97},
    {-15, 90}, {-12, 90}, {-18, 88}, {-10, 73}, {-9, 79}, {-14, 86},
    {-10, 73}, {-10, 70}, {-10, 69}, {-5, 66}, {-9, 64}, {-5, 58},
    {2, 59}, {21, -10}, {24, -11}, {28, -8}, {28, -1}, {29, 3},
    {29, 9}, {35, 20}, {29, 36}, {14, 67},
};

typedef struct {
    uint8_t state; /* pStateIdx 0..63 */
    uint8_t mps;   /* valMPS 0/1 */
} fc_cabac_ctx_t;

typedef struct {
    fc_br_t *br;
    uint32_t range;
    uint32_t offset;
    int error; /* sticky: bitstream underrun */
    fc_cabac_ctx_t ctx[FC_H264_CABAC_CTX_COUNT];
} fc_cabac_t;

static uint32_t fc_h264_cabac_read_bit(fc_cabac_t *cab)
{
    uint32_t bit = 0u;
    fc_status_t st;

    if (cab->br == NULL) {
        cab->error = 1;
        return 0u;
    }
    st = fc_br_read(cab->br, 1, &bit);
    if (st != FC_OK) {
        cab->error = 1;
        return 0u;
    }
    return bit;
}

static void fc_h264_cabac_init_contexts(fc_cabac_t *cab, int qp)
{
    int i;

    if (qp < 0) {
        qp = 0;
    } else if (qp > 51) {
        qp = 51;
    }
    for (i = 0; i < FC_H264_CABAC_CTX_COUNT; i++) {
        int prod = (int)fc_h264_cabac_init_i[i][0] * qp;
        /* arithmetic (floor) shift by 4, portable for negative prod */
        int shifted = prod >= 0 ? (prod >> 4) : -((-prod + 15) >> 4);
        int pre = shifted + (int)fc_h264_cabac_init_i[i][1];
        if (pre < 1) {
            pre = 1;
        } else if (pre > 126) {
            pre = 126;
        }
        if (pre <= 63) {
            cab->ctx[i].state = (uint8_t)(63 - pre);
            cab->ctx[i].mps = 0u;
        } else {
            cab->ctx[i].state = (uint8_t)(pre - 64);
            cab->ctx[i].mps = 1u;
        }
    }
}

static void fc_h264_cabac_init_engine(fc_cabac_t *cab)
{
    int i;

    cab->range = 510u;
    cab->offset = 0u;
    for (i = 0; i < 9; i++) {
        cab->offset = (cab->offset << 1) | fc_h264_cabac_read_bit(cab);
    }
}

static int fc_h264_cabac_bin(fc_cabac_t *cab, int ctx_idx)
{
    fc_cabac_ctx_t *c;
    int state;
    int mps;
    int bin;
    uint32_t lps;

    if (ctx_idx < 0 || ctx_idx >= FC_H264_CABAC_CTX_COUNT) {
        cab->error = 1;
        return 0;
    }
    c = &cab->ctx[ctx_idx];
    state = (int)c->state;
    mps = (int)c->mps;
    lps = (uint32_t)fc_h264_range_lps[state][(cab->range >> 6) & 3u];
    cab->range -= lps;
    if (cab->offset >= cab->range) {
        bin = 1 - mps;
        cab->offset -= cab->range;
        cab->range = lps;
        if (state == 0) {
            mps = 1 - mps;
        }
        state = (int)fc_h264_trans_lps[state];
    } else {
        bin = mps;
        state = (int)fc_h264_trans_mps[state];
    }
    c->state = (uint8_t)state;
    c->mps = (uint8_t)mps;
    while (cab->range < 256u) {
        cab->range <<= 1;
        cab->offset = (cab->offset << 1) | fc_h264_cabac_read_bit(cab);
    }
    return bin;
}

static int fc_h264_cabac_bypass(fc_cabac_t *cab)
{
    cab->offset = (cab->offset << 1) | fc_h264_cabac_read_bit(cab);
    if (cab->offset >= cab->range) {
        cab->offset -= cab->range;
        return 1;
    }
    return 0;
}

static int fc_h264_cabac_terminate(fc_cabac_t *cab)
{
    cab->range -= 2u;
    if (cab->offset >= cab->range) {
        return 1;
    }
    while (cab->range < 256u) {
        cab->range <<= 1;
        cab->offset = (cab->offset << 1) | fc_h264_cabac_read_bit(cab);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* decode context and neighbour helpers                               */
/* ------------------------------------------------------------------ */

typedef struct {
    const fc_sps_t *sps;
    const fc_pps_t *pps;
    uint8_t *plane_y;
    uint8_t *plane_cb;
    uint8_t *plane_cr;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t mb_w;
    uint32_t mb_h;
    uint8_t *nnz_luma;  /* (mb_w*4) x (mb_h*4) */
    uint8_t *nnz_cb;    /* (mb_w*2) x (mb_h*2) */
    uint8_t *nnz_cr;
    uint8_t *mode4;     /* (mb_w*4) x (mb_h*4) intra4x4 modes */
    uint8_t *mb_kind;   /* per macroblock: 0 unknown, 1 I_4x4, 2 I_16x16, 3 I_PCM */
    int16_t *mb_slice;  /* per macroblock slice index, -1 = none */
    int slice_idx;
    int cur_qp;
    uint16_t *mb_cbp_packed;   /* per MB: cbp | DC coded flags (bits 6,7,8) */
    uint8_t *mb_chroma_pred;   /* per MB: raw intra_chroma_pred_mode */
    uint8_t *mb_qp;            /* per MB: QPY for deblocking (0 for I_PCM) */
    int db_idc;                /* current slice deblocking_filter idc */
    int db_alpha_off;          /* current slice alpha_c0 offset */
    int db_beta_off;           /* current slice beta offset */
    int last_qp_delta_nonzero; /* CABAC mb_qp_delta context state */
    fc_cabac_t cabac;
} fc_dec_ctx_t;

static int fc_h264_mb_available(const fc_dec_ctx_t *ctx, int mb_x, int mb_y)
{
    if (mb_x < 0 || mb_y < 0 || mb_x >= (int)ctx->mb_w ||
        mb_y >= (int)ctx->mb_h) {
        return 0;
    }
    return ctx->mb_slice[(size_t)mb_y * ctx->mb_w + (size_t)mb_x] ==
           ctx->slice_idx;
}

static int fc_h264_nc_combine(int avail_a, int na, int avail_b, int nb)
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

/* nC for a luma 4x4 block at global block coordinates (bx,by). */
static int fc_h264_nc_luma(const fc_dec_ctx_t *ctx, int bx, int by)
{
    int avail_a = 0;
    int avail_b = 0;
    int na = 0;
    int nb = 0;
    int gw = (int)ctx->mb_w * 4;

    if (bx > 0 &&
        fc_h264_mb_available(ctx, (bx - 1) / 4, by / 4)) {
        avail_a = 1;
        na = (int)ctx->nnz_luma[(size_t)by * (size_t)gw + (size_t)(bx - 1)];
    }
    if (by > 0 &&
        fc_h264_mb_available(ctx, bx / 4, (by - 1) / 4)) {
        avail_b = 1;
        nb = (int)ctx->nnz_luma[(size_t)(by - 1) * (size_t)gw + (size_t)bx];
    }
    return fc_h264_nc_combine(avail_a, na, avail_b, nb);
}

static int fc_h264_nc_chroma(const fc_dec_ctx_t *ctx, int comp, int bx, int by)
{
    int avail_a = 0;
    int avail_b = 0;
    int na = 0;
    int nb = 0;
    int gw = (int)ctx->mb_w * 2;
    const uint8_t *grid = comp == 0 ? ctx->nnz_cb : ctx->nnz_cr;

    if (bx > 0 && fc_h264_mb_available(ctx, (bx - 1) / 2, by / 2)) {
        avail_a = 1;
        na = (int)grid[(size_t)by * (size_t)gw + (size_t)(bx - 1)];
    }
    if (by > 0 && fc_h264_mb_available(ctx, bx / 2, (by - 1) / 2)) {
        avail_b = 1;
        nb = (int)grid[(size_t)(by - 1) * (size_t)gw + (size_t)bx];
    }
    return fc_h264_nc_combine(avail_a, na, avail_b, nb);
}

/* Spec block index (0..15) to raster block position inside a MB. */
static void fc_h264_spec_block_pos(int spec_idx, int *bx, int *by)
{
    int quad = spec_idx >> 2;
    int sub = spec_idx & 3;
    *bx = ((quad & 1) * 2) + (sub & 1);
    *by = ((quad >> 1) * 2) + (sub >> 1);
}

/* ------------------------------------------------------------------ */
/* intra prediction                                                   */
/* ------------------------------------------------------------------ */

/* Adjusted 4x4 modes: 0..8 as in the spec, 9 = left-DC, 10 = top-DC,
 * 11 = DC 128. Returns FC_ERR_INVALID_FORMAT when the raw mode needs
 * unavailable neighbours (a conforming stream cannot contain it). */
static fc_status_t fc_h264_adjust_mode4(int mode, int top_avail,
                                        int left_avail, int *out_mode)
{
    int m = mode;

    if (m < 0 || m > 8) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (!top_avail) {
        if (m == 0 || m == 3 || m == 4 || m == 5 || m == 6 || m == 7) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (m == 2) {
            m = 9; /* left DC */
        }
        /* 1 (horizontal) and 8 (horizontal-up) need no top samples */
    }
    if (!left_avail) {
        if (m == 2) {
            m = 10; /* top DC */
        } else if (m == 9) {
            m = 11; /* DC 128 */
        } else if (m == 1 || m == 4 || m == 5 || m == 6 || m == 8) {
            return FC_ERR_INVALID_FORMAT;
        }
        /* 0, 3, 7 need no left samples */
    }
    *out_mode = m;
    return FC_OK;
}

static void fc_h264_pred4x4(int mode, int lt, const int *left,
                            const int *top, int *pred)
{
    int l0 = left[0], l1 = left[1], l2 = left[2], l3 = left[3];
    int t0 = top[0], t1 = top[1], t2 = top[2], t3 = top[3];
    int t4 = top[4], t5 = top[5], t6 = top[6], t7 = top[7];
    int x;
    int y;

    switch (mode) {
    case 0: /* vertical */
        for (y = 0; y < 4; y++) {
            for (x = 0; x < 4; x++) {
                pred[y * 4 + x] = top[x];
            }
        }
        break;
    case 1: /* horizontal */
        for (y = 0; y < 4; y++) {
            for (x = 0; x < 4; x++) {
                pred[y * 4 + x] = left[y];
            }
        }
        break;
    case 2: /* DC */
        {
            int dc = (l0 + l1 + l2 + l3 + t0 + t1 + t2 + t3 + 4) >> 3;
            for (x = 0; x < 16; x++) {
                pred[x] = dc;
            }
        }
        break;
    case 9: /* left DC */
        {
            int dc = (l0 + l1 + l2 + l3 + 2) >> 2;
            for (x = 0; x < 16; x++) {
                pred[x] = dc;
            }
        }
        break;
    case 10: /* top DC */
        {
            int dc = (t0 + t1 + t2 + t3 + 2) >> 2;
            for (x = 0; x < 16; x++) {
                pred[x] = dc;
            }
        }
        break;
    case 11: /* DC 128 */
        for (x = 0; x < 16; x++) {
            pred[x] = 128;
        }
        break;
    case 3: /* diagonal down-left */
        pred[0 * 4 + 0] = (t0 + 2 * t1 + t2 + 2) >> 2;
        pred[0 * 4 + 1] = pred[1 * 4 + 0] = (t1 + 2 * t2 + t3 + 2) >> 2;
        pred[0 * 4 + 2] = pred[1 * 4 + 1] = pred[2 * 4 + 0] =
            (t2 + 2 * t3 + t4 + 2) >> 2;
        pred[0 * 4 + 3] = pred[1 * 4 + 2] = pred[2 * 4 + 1] =
            pred[3 * 4 + 0] = (t3 + 2 * t4 + t5 + 2) >> 2;
        pred[1 * 4 + 3] = pred[2 * 4 + 2] = pred[3 * 4 + 1] =
            (t4 + 2 * t5 + t6 + 2) >> 2;
        pred[2 * 4 + 3] = pred[3 * 4 + 2] = (t5 + 2 * t6 + t7 + 2) >> 2;
        pred[3 * 4 + 3] = (t6 + 3 * t7 + 2) >> 2;
        break;
    case 4: /* diagonal down-right */
        pred[3 * 4 + 0] = (l3 + 2 * l2 + l1 + 2) >> 2;
        pred[2 * 4 + 0] = pred[3 * 4 + 1] = (l2 + 2 * l1 + l0 + 2) >> 2;
        pred[1 * 4 + 0] = pred[2 * 4 + 1] = pred[3 * 4 + 2] =
            (l1 + 2 * l0 + lt + 2) >> 2;
        pred[0 * 4 + 0] = pred[1 * 4 + 1] = pred[2 * 4 + 2] =
            pred[3 * 4 + 3] = (l0 + 2 * lt + t0 + 2) >> 2;
        pred[0 * 4 + 1] = pred[1 * 4 + 2] = pred[2 * 4 + 3] =
            (lt + 2 * t0 + t1 + 2) >> 2;
        pred[0 * 4 + 2] = pred[1 * 4 + 3] = (t0 + 2 * t1 + t2 + 2) >> 2;
        pred[0 * 4 + 3] = (t1 + 2 * t2 + t3 + 2) >> 2;
        break;
    case 5: /* vertical-right */
        pred[0 * 4 + 0] = pred[2 * 4 + 1] = (lt + t0 + 1) >> 1;
        pred[0 * 4 + 1] = pred[2 * 4 + 2] = (t0 + t1 + 1) >> 1;
        pred[0 * 4 + 2] = pred[2 * 4 + 3] = (t1 + t2 + 1) >> 1;
        pred[0 * 4 + 3] = (t2 + t3 + 1) >> 1;
        pred[1 * 4 + 0] = pred[3 * 4 + 1] = (l0 + 2 * lt + t0 + 2) >> 2;
        pred[1 * 4 + 1] = pred[3 * 4 + 2] = (lt + 2 * t0 + t1 + 2) >> 2;
        pred[1 * 4 + 2] = pred[3 * 4 + 3] = (t0 + 2 * t1 + t2 + 2) >> 2;
        pred[1 * 4 + 3] = (t1 + 2 * t2 + t3 + 2) >> 2;
        pred[2 * 4 + 0] = (lt + 2 * l0 + l1 + 2) >> 2;
        pred[3 * 4 + 0] = (l0 + 2 * l1 + l2 + 2) >> 2;
        break;
    case 6: /* horizontal-down */
        pred[0 * 4 + 0] = pred[1 * 4 + 2] = (lt + l0 + 1) >> 1;
        pred[0 * 4 + 1] = pred[1 * 4 + 3] = (l0 + 2 * lt + t0 + 2) >> 2;
        pred[0 * 4 + 2] = (lt + 2 * t0 + t1 + 2) >> 2;
        pred[0 * 4 + 3] = (t0 + 2 * t1 + t2 + 2) >> 2;
        pred[1 * 4 + 0] = pred[2 * 4 + 2] = (l0 + l1 + 1) >> 1;
        pred[1 * 4 + 1] = pred[2 * 4 + 3] = (lt + 2 * l0 + l1 + 2) >> 2;
        pred[2 * 4 + 0] = pred[3 * 4 + 2] = (l1 + l2 + 1) >> 1;
        pred[2 * 4 + 1] = pred[3 * 4 + 3] = (l0 + 2 * l1 + l2 + 2) >> 2;
        pred[3 * 4 + 0] = (l2 + l3 + 1) >> 1;
        pred[3 * 4 + 1] = (l1 + 2 * l2 + l3 + 2) >> 2;
        break;
    case 7: /* vertical-left */
        pred[0 * 4 + 0] = (t0 + t1 + 1) >> 1;
        pred[0 * 4 + 1] = pred[2 * 4 + 0] = (t1 + t2 + 1) >> 1;
        pred[0 * 4 + 2] = pred[2 * 4 + 1] = (t2 + t3 + 1) >> 1;
        pred[0 * 4 + 3] = pred[2 * 4 + 2] = (t3 + t4 + 1) >> 1;
        pred[2 * 4 + 3] = (t4 + t5 + 1) >> 1;
        pred[1 * 4 + 0] = (t0 + 2 * t1 + t2 + 2) >> 2;
        pred[1 * 4 + 1] = pred[3 * 4 + 0] = (t1 + 2 * t2 + t3 + 2) >> 2;
        pred[1 * 4 + 2] = pred[3 * 4 + 1] = (t2 + 2 * t3 + t4 + 2) >> 2;
        pred[1 * 4 + 3] = (t3 + 2 * t4 + t5 + 2) >> 2;
        pred[3 * 4 + 3] = (t4 + 2 * t5 + t6 + 2) >> 2;
        break;
    case 8: /* horizontal-up */
        pred[0 * 4 + 0] = (l0 + l1 + 1) >> 1;
        pred[0 * 4 + 1] = (l0 + 2 * l1 + l2 + 2) >> 2;
        pred[0 * 4 + 2] = pred[1 * 4 + 0] = (l1 + l2 + 1) >> 1;
        pred[0 * 4 + 3] = pred[1 * 4 + 1] = (l1 + 2 * l2 + l3 + 2) >> 2;
        pred[1 * 4 + 2] = pred[2 * 4 + 0] = (l2 + l3 + 1) >> 1;
        pred[1 * 4 + 3] = pred[2 * 4 + 1] = (l2 + 2 * l3 + l3 + 2) >> 2;
        pred[2 * 4 + 2] = pred[2 * 4 + 3] = pred[3 * 4 + 0] =
            pred[3 * 4 + 1] = pred[3 * 4 + 2] = pred[3 * 4 + 3] = l3;
        break;
    default:
        for (x = 0; x < 16; x++) {
            pred[x] = 128;
        }
        break;
    }
    for (x = 0; x < 16; x++) {
        pred[x] = fc_h264_clip8(pred[x]);
    }
}

/* 16x16 modes (spec numbering plus adjusted DC variants):
 * 0 vertical, 1 horizontal, 2 DC, 3 plane, 4 left-DC, 5 top-DC, 6 DC128 */
static fc_status_t fc_h264_adjust_mode16(int mode, int top_avail,
                                         int left_avail, int *out_mode)
{
    int m = mode;

    if (m < 0 || m > 3) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (!top_avail) {
        if (m == 0 || m == 3) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (m == 2) {
            m = 4;
        }
    }
    if (!left_avail) {
        if (m == 1 || m == 3) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (m == 2) {
            m = 5;
        } else if (m == 4) {
            m = 6;
        }
    }
    *out_mode = m;
    return FC_OK;
}

static void fc_h264_pred16x16(int mode, const int *left, const int *top,
                              int *pred /* 16x16 raster */)
{
    int x;
    int y;

    if (mode == 0) { /* vertical */
        for (y = 0; y < 16; y++) {
            for (x = 0; x < 16; x++) {
                pred[y * 16 + x] = top[x];
            }
        }
    } else if (mode == 1) { /* horizontal */
        for (y = 0; y < 16; y++) {
            for (x = 0; x < 16; x++) {
                pred[y * 16 + x] = left[y];
            }
        }
    } else if (mode == 3) { /* plane */
        int h = 0;
        int v = 0;
        int a;
        int k;
        for (k = 0; k < 8; k++) {
            h += (k + 1) * (top[7 + k] - top[7 - k]);
            v += (k + 1) * (left[7 + k] - left[7 - k]);
        }
        h = (5 * h + 32) >> 6;
        v = (5 * v + 32) >> 6;
        a = 16 * (left[15] + top[15] + 1) - 7 * (v + h);
        for (y = 0; y < 16; y++) {
            int b = a + v * y;
            for (x = 0; x < 16; x++) {
                pred[y * 16 + x] = (b + h * x) >> 5;
            }
        }
    } else {
        int dc = 128;
        if (mode == 2) {
            int sum = 0;
            for (x = 0; x < 16; x++) {
                sum += top[x] + left[x];
            }
            dc = (sum + 16) >> 5;
        } else if (mode == 4) {
            int sum = 0;
            for (x = 0; x < 16; x++) {
                sum += left[x];
            }
            dc = (sum + 8) >> 4;
        } else if (mode == 5) {
            int sum = 0;
            for (x = 0; x < 16; x++) {
                sum += top[x];
            }
            dc = (sum + 8) >> 4;
        }
        for (x = 0; x < 256; x++) {
            pred[x] = dc;
        }
    }
    for (y = 0; y < 256; y++) {
        pred[y] = fc_h264_clip8(pred[y]);
    }
}

/* Chroma 8x8 modes (syntax numbering): 0 DC, 1 horizontal, 2 vertical,
 * 3 plane, plus adjusted 4 left-DC, 5 top-DC, 6 DC128. */
static fc_status_t fc_h264_adjust_mode_chroma(int mode, int top_avail,
                                              int left_avail, int *out_mode)
{
    int m = mode;

    if (m < 0 || m > 3) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (!top_avail) {
        if (m == 0) {
            m = 4;
        } else if (m == 2 || m == 3) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    if (!left_avail) {
        if (m == 0) {
            m = 5;
        } else if (m == 4) {
            m = 6;
        } else if (m == 1 || m == 3) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    *out_mode = m;
    return FC_OK;
}

static void fc_h264_pred_chroma(int mode, const int *left, const int *top,
                                int *pred /* 8x8 raster */)
{
    int x;
    int y;

    if (mode == 1) { /* horizontal */
        for (y = 0; y < 8; y++) {
            for (x = 0; x < 8; x++) {
                pred[y * 8 + x] = left[y];
            }
        }
    } else if (mode == 2) { /* vertical */
        for (y = 0; y < 8; y++) {
            for (x = 0; x < 8; x++) {
                pred[y * 8 + x] = top[x];
            }
        }
    } else if (mode == 3) { /* plane */
        int h = 0;
        int v = 0;
        int a;
        int k;
        for (k = 0; k < 4; k++) {
            h += (k + 1) * (top[3 + k] - top[3 - k]);
            v += (k + 1) * (left[3 + k] - left[3 - k]);
        }
        h = (17 * h + 16) >> 5;
        v = (17 * v + 16) >> 5;
        a = 16 * (left[7] + top[7] + 1) - 3 * (v + h);
        for (y = 0; y < 8; y++) {
            int b = a + v * y;
            for (x = 0; x < 8; x++) {
                pred[y * 8 + x] = (b + h * x) >> 5;
            }
        }
    } else if (mode == 4) { /* left DC */
        int dc0 = 0;
        int dc1 = 0;
        int i;
        for (i = 0; i < 4; i++) {
            dc0 += left[i];
            dc1 += left[i + 4];
        }
        dc0 = (dc0 + 2) >> 2;
        dc1 = (dc1 + 2) >> 2;
        for (y = 0; y < 8; y++) {
            int dc = y < 4 ? dc0 : dc1;
            for (x = 0; x < 8; x++) {
                pred[y * 8 + x] = dc;
            }
        }
    } else if (mode == 5) { /* top DC */
        int dc0 = 0;
        int dc1 = 0;
        int i;
        for (i = 0; i < 4; i++) {
            dc0 += top[i];
            dc1 += top[i + 4];
        }
        dc0 = (dc0 + 2) >> 2;
        dc1 = (dc1 + 2) >> 2;
        for (y = 0; y < 8; y++) {
            for (x = 0; x < 8; x++) {
                pred[y * 8 + x] = x < 4 ? dc0 : dc1;
            }
        }
    } else if (mode == 6) { /* DC 128 */
        for (x = 0; x < 64; x++) {
            pred[x] = 128;
        }
    } else { /* DC, quadrant based */
        int dc0 = 0;
        int dc1 = 0;
        int dc2 = 0;
        int i;
        for (i = 0; i < 4; i++) {
            dc0 += left[i] + top[i];
            dc1 += top[i + 4];
            dc2 += left[i + 4];
        }
        {
            int q0 = (dc0 + 4) >> 3;
            int q1 = (dc1 + 2) >> 2;
            int q2 = (dc2 + 2) >> 2;
            int q3 = (dc1 + dc2 + 4) >> 3;
            for (y = 0; y < 8; y++) {
                for (x = 0; x < 8; x++) {
                    pred[y * 8 + x] = y < 4 ? (x < 4 ? q0 : q1)
                                           : (x < 4 ? q2 : q3);
                }
            }
        }
    }
    for (y = 0; y < 64; y++) {
        pred[y] = fc_h264_clip8(pred[y]);
    }
}

/* I_16x16 mb_type table: spec prediction mode (0 vert, 1 horiz,
 * 2 DC, 3 plane) and coded block pattern for mb_type 1..24. */
static const struct {
    int pred_mode;
    int cbp;
} fc_h264_i16_mb_type[24] = {
    {0, 0},  {1, 0},  {2, 0},  {3, 0},
    {0, 16}, {1, 16}, {2, 16}, {3, 16},
    {0, 32}, {1, 32}, {2, 32}, {3, 32},
    {0, 15}, {1, 15}, {2, 15}, {3, 15},
    {0, 31}, {1, 31}, {2, 31}, {3, 31},
    {0, 47}, {1, 47}, {2, 47}, {3, 47},
};

/* CABAC neighbour context derivations. An unavailable neighbour MB
 * contributes the packed default 0x1CF (luma/DC bits set) and an
 * unavailable neighbour block counts as non-zero for intra pictures,
 * matching the spec condTermFlag derivations. */
static uint16_t fc_h264_cabac_neighbor_packed(const fc_dec_ctx_t *ctx,
                                              int mb_x, int mb_y,
                                              int dx, int dy)
{
    if (!fc_h264_mb_available(ctx, mb_x + dx, mb_y + dy)) {
        return 0x1cfu;
    }
    return ctx->mb_cbp_packed[(size_t)(mb_y + dy) * ctx->mb_w +
                               (size_t)(mb_x + dx)];
}

static int fc_h264_cabac_luma_cbf_inc(const fc_dec_ctx_t *ctx, int mb_x,
                                      int mb_y, int bx_rel, int by_rel)
{
    int inc = 0;
    int gbx = mb_x * 4 + bx_rel;
    int gby = mb_y * 4 + by_rel;
    uint32_t gw = ctx->mb_w * 4u;
    int left_nz;
    int top_nz;

    if (bx_rel > 0 || (gbx > 0 && fc_h264_mb_available(ctx, (gbx - 1) / 4, gby / 4))) {
        left_nz = ctx->nnz_luma[(size_t)gby * gw + (size_t)(gbx - 1)] != 0;
    } else {
        left_nz = 1;
    }
    if (by_rel > 0 || (gby > 0 && fc_h264_mb_available(ctx, gbx / 4, (gby - 1) / 4))) {
        top_nz = ctx->nnz_luma[(size_t)(gby - 1) * gw + (size_t)gbx] != 0;
    } else {
        top_nz = 1;
    }
    if (left_nz != 0) {
        inc += 1;
    }
    if (top_nz != 0) {
        inc += 2;
    }
    return inc;
}

static int fc_h264_cabac_chroma_cbf_inc(const fc_dec_ctx_t *ctx, int comp,
                                        int mb_x, int mb_y, int bx_rel,
                                        int by_rel)
{
    int inc = 0;
    int gbx = mb_x * 2 + bx_rel;
    int gby = mb_y * 2 + by_rel;
    uint32_t gw = ctx->mb_w * 2u;
    const uint8_t *grid = comp == 0 ? ctx->nnz_cb : ctx->nnz_cr;
    int left_nz;
    int top_nz;

    if (bx_rel > 0 || (gbx > 0 && fc_h264_mb_available(ctx, (gbx - 1) / 2, gby / 2))) {
        left_nz = grid[(size_t)gby * gw + (size_t)(gbx - 1)] != 0;
    } else {
        left_nz = 1;
    }
    if (by_rel > 0 || (gby > 0 && fc_h264_mb_available(ctx, gbx / 2, (gby - 1) / 2))) {
        top_nz = grid[(size_t)(gby - 1) * gw + (size_t)gbx] != 0;
    } else {
        top_nz = 1;
    }
    if (left_nz != 0) {
        inc += 1;
    }
    if (top_nz != 0) {
        inc += 2;
    }
    return inc;
}

/* CABAC residual_block_cabac for one 4x4 block. Categories:
 * 0 LumaDC (16), 1 LumaAC16 (15), 2 Luma4x4 (16), 3 ChromaDC (4),
 * 4 ChromaAC (15). coeff is raster indexed; scan/start_idx select the
 * scan position of the first coefficient (0 for full blocks, 1 for AC). */
static fc_status_t fc_h264_decode_residual_cabac(fc_dec_ctx_t *ctx,
                                                 int32_t *coeff,
                                                 int max_coeff,
                                                 const uint8_t *scan,
                                                 int start_idx, int cat,
                                                 int cbf_inc,
                                                 int *total_out)
{
    static const int cbf_base[5] = {85, 89, 93, 97, 101};
    static const int sig_base[5] = {105, 120, 134, 149, 152};
    static const int last_base[5] = {166, 181, 195, 210, 213};
    static const int level_base[5] = {227, 237, 247, 257, 266};
    static const uint8_t level1_ctx[8] = {1, 2, 3, 4, 0, 0, 0, 0};
    static const uint8_t level_gt1_ctx[8] = {5, 5, 5, 5, 6, 7, 8, 9};
    static const uint8_t level_trans[2][8] = {
        {1, 2, 3, 3, 4, 5, 6, 7},
        {4, 4, 4, 4, 5, 6, 7, 7},
    };
    fc_cabac_t *cab = &ctx->cabac;
    int index[16];
    int count = 0;
    int i;
    int node_ctx = 0;
    int last_found = 0;

    if (total_out != NULL) {
        *total_out = 0;
    }
    if (fc_h264_cabac_bin(cab, cbf_base[cat] + cbf_inc) == 0) {
        return cab->error != 0 ? FC_ERR_TRUNCATED : FC_OK;
    }
    for (i = 0; i < max_coeff - 1; i++) {
        if (fc_h264_cabac_bin(cab, sig_base[cat] + i) != 0) {
            index[count] = i;
            count++;
            if (fc_h264_cabac_bin(cab, last_base[cat] + i) != 0) {
                last_found = 1;
                break;
            }
        }
    }
    if (!last_found) {
        index[count] = max_coeff - 1;
        count++;
    }
    if (total_out != NULL) {
        *total_out = count;
    }
    while (count > 0) {
        int pos;
        int scan_pos;
        int abs_level;
        int level;
        if (cab->error != 0) {
            return FC_ERR_TRUNCATED;
        }
        count--;
        pos = index[count];
        scan_pos = start_idx + pos;
        if (scan_pos < 0 || scan_pos >= 16) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (fc_h264_cabac_bin(cab, level_base[cat] +
                                       (int)level1_ctx[node_ctx]) == 0) {
            node_ctx = (int)level_trans[0][node_ctx];
            abs_level = 1;
        } else {
            int gt_ctx = level_base[cat] + (int)level_gt1_ctx[node_ctx];
            node_ctx = (int)level_trans[1][node_ctx];
            abs_level = 2;
            while (abs_level < 15 &&
                   fc_h264_cabac_bin(cab, gt_ctx) != 0) {
                abs_level++;
            }
            if (abs_level >= 15) {
                int j = 0;
                while (fc_h264_cabac_bypass(cab) != 0 && j < 23) {
                    j++;
                }
                abs_level = 1;
                while (j > 0) {
                    j--;
                    abs_level = abs_level * 2 + fc_h264_cabac_bypass(cab);
                }
                abs_level += 14;
            }
        }
        if (abs_level > (1 << 20)) {
            return FC_ERR_INVALID_FORMAT;
        }
        level = fc_h264_cabac_bypass(cab) != 0 ? -abs_level : abs_level;
        coeff[scan[scan_pos]] = level;
    }
    return cab->error != 0 ? FC_ERR_TRUNCATED : FC_OK;
}

static fc_status_t fc_h264_decode_residual_any(fc_dec_ctx_t *ctx, fc_br_t *br,
                                               int32_t *coeff, int max_coeff,
                                               const uint8_t *scan,
                                               int start_idx, int nc,
                                               int is_chroma_dc, int cat,
                                               int cbf_inc, int *total_out)
{
    if (ctx->pps->entropy_coding_mode == 0) {
        return fc_h264_decode_residual(br, coeff, max_coeff, scan, start_idx,
                                       nc, is_chroma_dc, total_out);
    }
    return fc_h264_decode_residual_cabac(ctx, coeff, max_coeff, scan,
                                         start_idx, cat, cbf_inc, total_out);
}

/* ------------------------------------------------------------------ */
/* macroblock decoding                                                */
/* ------------------------------------------------------------------ */

static fc_status_t fc_h264_decode_mb(fc_dec_ctx_t *ctx, fc_br_t *br,
                                     int mb_x, int mb_y, int mb_addr)
{
    const fc_sps_t *sps = ctx->sps;
    const fc_pps_t *pps = ctx->pps;
    uint32_t mb_type_u = 0u;
    int mb_type;
    int is_cabac = pps->entropy_coding_mode != 0;
    int i;
    int j;
    fc_status_t st;

    (void)sps;
    ctx->mb_slice[(size_t)mb_addr] = (int16_t)ctx->slice_idx;

    if (pps->entropy_coding_mode != 0) {
        int inc = 0;
        int b;

        ctx->cabac.br = br;
        if (fc_h264_mb_available(ctx, mb_x - 1, mb_y) &&
            (ctx->mb_kind[(size_t)mb_y * ctx->mb_w + (size_t)(mb_x - 1)] == 2u ||
             ctx->mb_kind[(size_t)mb_y * ctx->mb_w + (size_t)(mb_x - 1)] == 3u)) {
            inc++;
        }
        if (fc_h264_mb_available(ctx, mb_x, mb_y - 1) &&
            (ctx->mb_kind[(size_t)(mb_y - 1) * ctx->mb_w + (size_t)mb_x] == 2u ||
             ctx->mb_kind[(size_t)(mb_y - 1) * ctx->mb_w + (size_t)mb_x] == 3u)) {
            inc++;
        }
        if (fc_h264_cabac_bin(&ctx->cabac, 3 + inc) == 0) {
            mb_type = 0;
        } else if (fc_h264_cabac_terminate(&ctx->cabac) != 0) {
            mb_type = 25;
        } else {
            mb_type = 1;
            b = fc_h264_cabac_bin(&ctx->cabac, 6);
            mb_type += 12 * b;
            if (fc_h264_cabac_bin(&ctx->cabac, 7) != 0) {
                b = fc_h264_cabac_bin(&ctx->cabac, 8);
                mb_type += 4 + 4 * b;
            }
            b = fc_h264_cabac_bin(&ctx->cabac, 9);
            mb_type += 2 * b;
            b = fc_h264_cabac_bin(&ctx->cabac, 10);
            mb_type += b;
        }
        if (ctx->cabac.error != 0) {
            return FC_ERR_TRUNCATED;
        }
    } else {
        st = fc_br_ue(br, &mb_type_u);
        if (st != FC_OK) {
            return st;
        }
        if (mb_type_u > 25u) {
            return FC_ERR_INVALID_FORMAT;
        }
        mb_type = (int)mb_type_u;
    }
    ctx->mb_kind[(size_t)mb_addr] =
        (uint8_t)(mb_type == 0 ? 1 : (mb_type == 25 ? 3 : 2));

    if (mb_type == 25) {
        /* I_PCM: byte-align, then raw samples */
        size_t byte_pos;
        uint32_t gy;

        br->bitpos = (br->bitpos + 7u) & ~(size_t)7u;
        byte_pos = br->bitpos >> 3;
        if (byte_pos > br->len || br->len - byte_pos < 256u + 64u + 64u) {
            return FC_ERR_TRUNCATED;
        }
        for (gy = 0u; gy < 16u; gy++) {
            const uint8_t *src = br->data + byte_pos + (size_t)gy * 16u;
            uint8_t *dst = ctx->plane_y +
                           (size_t)(mb_y * 16 + (int)gy) * ctx->coded_w +
                           (size_t)(mb_x * 16);
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(dst, src, 16u);
        }
        for (i = 0; i < 2; i++) {
            uint8_t *plane = i == 0 ? ctx->plane_cb : ctx->plane_cr;
            uint32_t cw = ctx->coded_w / 2u;
            for (gy = 0u; gy < 8u; gy++) {
                const uint8_t *src = br->data + byte_pos + 256u +
                                     (size_t)(i * 64) + (size_t)gy * 8u;
                uint8_t *dst = plane +
                               (size_t)(mb_y * 8 + (int)gy) * cw +
                               (size_t)(mb_x * 8);
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(dst, src, 8u);
            }
        }
        br->bitpos += (size_t)(256u + 64u + 64u) * 8u;
        if (is_cabac) {
            /* Arithmetic engine restarts after the PCM samples;
             * context variables are not reinitialised. */
            ctx->mb_cbp_packed[(size_t)mb_addr] = 0x1cfu;
            ctx->mb_chroma_pred[(size_t)mb_addr] = 0u;
            ctx->last_qp_delta_nonzero = 0;
            fc_h264_cabac_init_engine(&ctx->cabac);
            if (ctx->cabac.error != 0) {
                return FC_ERR_TRUNCATED;
            }
        }
        /* nnz and intra mode grids: PCM counts as 16 / DC */
        for (j = 0; j < 16; j++) {
            int bx = (j & 3);
            int by = (j >> 2);
            /* grid holds raster block order for nnz/mode purposes */
            ctx->nnz_luma[(size_t)(mb_y * 4 + by) * ((size_t)ctx->mb_w * 4u) +
                          (size_t)(mb_x * 4 + bx)] = 16u;
            ctx->mode4[(size_t)(mb_y * 4 + by) * ((size_t)ctx->mb_w * 4u) +
                       (size_t)(mb_x * 4 + bx)] = 2u;
        }
        for (i = 0; i < 2; i++) {
            uint8_t *grid = i == 0 ? ctx->nnz_cb : ctx->nnz_cr;
            for (j = 0; j < 4; j++) {
                int bx = j & 1;
                int by = (j >> 1) & 1;
                grid[(size_t)(mb_y * 2 + by) * ((size_t)ctx->mb_w * 2u) +
                     (size_t)(mb_x * 2 + bx)] = 16u;
            }
        }
        ctx->mb_qp[(size_t)mb_addr] = 0u; /* I_PCM: QpY is 0 for deblocking */
        return FC_OK;
    }

    {
        int is_i16 = mb_type != 0;
        int pred_mode16 = -1;
        int intra_modes[16];
        int cbp = 0;
        int chroma_pred_raw = 0;
        int chroma_pred = 0;
        int top_mb_avail;
        int left_mb_avail;
        int qp_y;
        int chroma_qp[2];
        int32_t luma_levels[16][16];
        int32_t luma_dc_raster[16];
        int32_t chroma_dc_levels[2][4];
        int32_t chroma_levels[2][4][16];
        int pos_in_mb_x = mb_x * 16;
        int pos_in_mb_y = mb_y * 16;

        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(intra_modes, 0, sizeof(intra_modes));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(luma_levels, 0, sizeof(luma_levels));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(luma_dc_raster, 0, sizeof(luma_dc_raster));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(chroma_dc_levels, 0, sizeof(chroma_dc_levels));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(chroma_levels, 0, sizeof(chroma_levels));

        top_mb_avail = fc_h264_mb_available(ctx, mb_x, mb_y - 1);
        left_mb_avail = fc_h264_mb_available(ctx, mb_x - 1, mb_y);

        if (!is_i16) {
            /* I_NxN: prev_intra4x4_pred_mode_flag / rem per block,
             * in spec block index order */
            if (pps->transform_8x8_mode) {
                return FC_ERR_UNSUPPORTED;
            }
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

                fc_h264_spec_block_pos(i, &bx_rel, &by_rel);
                gbx = mb_x * 4 + bx_rel;
                gby = mb_y * 4 + by_rel;
                if (gbx > 0 && fc_h264_mb_available(ctx, (gbx - 1) / 4,
                                                    gby / 4)) {
                    have_a = 1;
                }
                if (gby > 0 && fc_h264_mb_available(ctx, gbx / 4,
                                                    (gby - 1) / 4)) {
                    have_b = 1;
                }
                /* Spec 8.3.1.1: if either neighbour macroblock is
                 * unavailable, dcPredModePredictedFlag is set and
                 * both neighbour modes are substituted with DC.
                 * A neighbour coded other than Intra_4x4/8x8 also
                 * contributes DC. */
                if (!have_a || !have_b) {
                    mpm = 2;
                } else {
                    int kind_a = (int)ctx->mb_kind[(size_t)(gby / 4) *
                                                       (size_t)ctx->mb_w +
                                                   (size_t)((gbx - 1) / 4)];
                    int kind_b = (int)ctx->mb_kind[(size_t)((gby - 1) / 4) *
                                                       (size_t)ctx->mb_w +
                                                   (size_t)(gbx / 4)];

                    mode_a = kind_a == 1
                                 ? (int)ctx->mode4[(size_t)gby *
                                                       ((size_t)ctx->mb_w * 4u) +
                                                   (size_t)(gbx - 1)]
                                 : 2;
                    mode_b = kind_b == 1
                                 ? (int)ctx->mode4[(size_t)(gby - 1) *
                                                       ((size_t)ctx->mb_w * 4u) +
                                                   (size_t)gbx]
                                 : 2;
                    mpm = mode_a < mode_b ? mode_a : mode_b;
                }
                if (mpm > 8) {
                    mpm = 2;
                }
                if (is_cabac) {
                    if (fc_h264_cabac_bin(&ctx->cabac, 68) != 0) {
                        mode = mpm;
                    } else {
                        int b0 = fc_h264_cabac_bin(&ctx->cabac, 69);
                        int b1 = fc_h264_cabac_bin(&ctx->cabac, 69);
                        int b2 = fc_h264_cabac_bin(&ctx->cabac, 69);
                        mode = b0 + 2 * b1 + 4 * b2;
                        if (mode >= mpm) {
                            mode++;
                        }
                    }
                } else {
                    st = fc_br_u1(br, &flag);
                    if (st != FC_OK) {
                        return st;
                    }
                    if (flag != 0u) {
                        mode = mpm;
                    } else {
                        uint32_t rem = 0u;
                        st = fc_br_read(br, 3, &rem);
                        if (st != FC_OK) {
                            return st;
                        }
                        mode = (int)rem + ((int)rem >= mpm ? 1 : 0);
                    }
                }
                if (mode > 8) {
                    return FC_ERR_INVALID_FORMAT;
                }
                intra_modes[i] = mode;
                ctx->mode4[(size_t)gby * ((size_t)ctx->mb_w * 4u) + (size_t)gbx] =
                    (uint8_t)mode;
            }
        } else {
            pred_mode16 = fc_h264_i16_mb_type[mb_type - 1].pred_mode;
            cbp = fc_h264_i16_mb_type[mb_type - 1].cbp;
            for (j = 0; j < 16; j++) {
                int bx_rel = j & 3;
                int by_rel = (j >> 2) & 3;
                ctx->mode4[(size_t)(mb_y * 4 + by_rel) *
                               ((size_t)ctx->mb_w * 4u) +
                           (size_t)(mb_x * 4 + bx_rel)] = 2u;
            }
        }

        /* chroma prediction mode */
        if (is_cabac) {
            int cinc = 0;

            if (left_mb_avail &&
                ctx->mb_chroma_pred[(size_t)mb_y * ctx->mb_w +
                                     (size_t)(mb_x - 1)] != 0u) {
                cinc++;
            }
            if (top_mb_avail &&
                ctx->mb_chroma_pred[(size_t)(mb_y - 1) * ctx->mb_w +
                                     (size_t)mb_x] != 0u) {
                cinc++;
            }
            if (fc_h264_cabac_bin(&ctx->cabac, 64 + cinc) == 0) {
                chroma_pred_raw = 0;
            } else if (fc_h264_cabac_bin(&ctx->cabac, 67) == 0) {
                chroma_pred_raw = 1;
            } else if (fc_h264_cabac_bin(&ctx->cabac, 67) == 0) {
                chroma_pred_raw = 2;
            } else {
                chroma_pred_raw = 3;
            }
        } else {
            uint32_t cpm = 0u;
            st = fc_br_ue(br, &cpm);
            if (st != FC_OK) {
                return st;
            }
            if (cpm > 3u) {
                return FC_ERR_INVALID_FORMAT;
            }
            chroma_pred_raw = (int)cpm;
        }
        st = fc_h264_adjust_mode_chroma(chroma_pred_raw, top_mb_avail,
                                        left_mb_avail, &chroma_pred);
        if (st != FC_OK) {
            return st;
        }
        ctx->mb_chroma_pred[(size_t)mb_addr] = (uint8_t)chroma_pred_raw;

        if (!is_i16) {
            if (is_cabac) {
                int cbp_a = (int)fc_h264_cabac_neighbor_packed(ctx, mb_x, mb_y, -1, 0);
                int cbp_b = (int)fc_h264_cabac_neighbor_packed(ctx, mb_x, mb_y, 0, -1);
                int cinc;
                int ca = (cbp_a >> 4) & 3;
                int cb = (cbp_b >> 4) & 3;

                cinc = ((cbp_a & 0x02) == 0) + 2 * ((cbp_b & 0x04) == 0);
                cbp |= fc_h264_cabac_bin(&ctx->cabac, 73 + cinc);
                cinc = ((cbp & 0x01) == 0) + 2 * ((cbp_b & 0x08) == 0);
                cbp |= fc_h264_cabac_bin(&ctx->cabac, 73 + cinc) << 1;
                cinc = ((cbp_a & 0x08) == 0) + 2 * ((cbp & 0x01) == 0);
                cbp |= fc_h264_cabac_bin(&ctx->cabac, 73 + cinc) << 2;
                cinc = ((cbp & 0x04) == 0) + 2 * ((cbp & 0x02) == 0);
                cbp |= fc_h264_cabac_bin(&ctx->cabac, 73 + cinc) << 3;
                cinc = 0;
                if (ca > 0) {
                    cinc++;
                }
                if (cb > 0) {
                    cinc += 2;
                }
                if (fc_h264_cabac_bin(&ctx->cabac, 77 + cinc) != 0) {
                    int cc = 1 + fc_h264_cabac_bin(&ctx->cabac, 77 + 4 +
                                                         (ca == 2 ? 1 : 0) +
                                                         (cb == 2 ? 2 : 0));
                    cbp |= cc << 4;
                }
            } else {
                uint32_t cbp_ue = 0u;
                st = fc_br_ue(br, &cbp_ue);
                if (st != FC_OK) {
                    return st;
                }
                if (cbp_ue > 47u) {
                    return FC_ERR_INVALID_FORMAT;
                }
                cbp = (int)fc_h264_golomb_to_intra4x4_cbp[cbp_ue];
            }
        }
        ctx->mb_cbp_packed[(size_t)mb_addr] = (uint16_t)cbp;

        qp_y = ctx->cur_qp;
        if (cbp != 0 || is_i16) {
            int delta = 0;
            if (is_cabac) {
                if (fc_h264_cabac_bin(&ctx->cabac,
                                      60 + (ctx->last_qp_delta_nonzero != 0 ? 1 : 0)) == 0) {
                    ctx->last_qp_delta_nonzero = 0;
                } else {
                    int val = 1;
                    int cidx = 62;

                    for (;;) {
                        if (fc_h264_cabac_bin(&ctx->cabac, cidx) == 0) {
                            break;
                        }
                        cidx = 63;
                        val++;
                        if (val > 104) {
                            return FC_ERR_INVALID_FORMAT;
                        }
                    }
                    delta = (val & 1) != 0 ? (val + 1) / 2 : -((val + 1) / 2);
                    ctx->last_qp_delta_nonzero = 1;
                }
            } else {
                int32_t se_delta = 0;
                st = fc_br_se(br, &se_delta);
                if (st != FC_OK) {
                    return st;
                }
                delta = (int)se_delta;
            }
            qp_y = (ctx->cur_qp + delta) % 52;
            if (qp_y < 0) {
                qp_y += 52;
            }
            ctx->cur_qp = qp_y;
        } else if (is_cabac) {
            ctx->last_qp_delta_nonzero = 0;
        }
        chroma_qp[0] = fc_h264_chroma_qp(qp_y, pps->chroma_qp_index_offset[0]);
        chroma_qp[1] = fc_h264_chroma_qp(qp_y, pps->chroma_qp_index_offset[1]);

        if (cbp != 0 || is_i16) {
            if (qp_y == 0) {
                return FC_ERR_UNSUPPORTED;
            }
            if ((cbp & 0x30) != 0 &&
                (chroma_qp[0] == 0 || chroma_qp[1] == 0)) {
                return FC_ERR_UNSUPPORTED;
            }
        }

        /* ---- residual parsing ---- */
        if (is_i16) {
            int total_dc = 0;
            int nc_dc = fc_h264_nc_luma(ctx, mb_x * 4, mb_y * 4);
            {
                int dc_inc = ((fc_h264_cabac_neighbor_packed(ctx, mb_x, mb_y, -1, 0) & 0x100u) != 0u) +
                             2 * ((fc_h264_cabac_neighbor_packed(ctx, mb_x, mb_y, 0, -1) & 0x100u) != 0u);
                st = fc_h264_decode_residual_any(
                    ctx, br, luma_dc_raster, 16, fc_h264_zigzag_scan, 0,
                    nc_dc, 0, 0, dc_inc, &total_dc);
            }
            if (st != FC_OK) {
                return st;
            }
            if (total_dc > 0) {
                ctx->mb_cbp_packed[(size_t)mb_addr] |= 0x100u;
            }
            if ((cbp & 15) != 0) {
                for (i = 0; i < 16; i++) {
                    int bx_rel = 0;
                    int by_rel = 0;
                    int total = 0;
                    int nc;
                    fc_h264_spec_block_pos(i, &bx_rel, &by_rel);
                    nc = fc_h264_nc_luma(ctx, mb_x * 4 + bx_rel,
                                         mb_y * 4 + by_rel);
                    st = fc_h264_decode_residual_any(
                        ctx, br, luma_levels[i], 15, fc_h264_zigzag_scan, 1,
                        nc, 0, 1,
                        fc_h264_cabac_luma_cbf_inc(ctx, mb_x, mb_y, bx_rel,
                                                   by_rel),
                        &total);
                    if (st != FC_OK) {
                        return st;
                    }
                    ctx->nnz_luma[(size_t)(mb_y * 4 + by_rel) *
                                      ((size_t)ctx->mb_w * 4u) +
                                  (size_t)(mb_x * 4 + bx_rel)] =
                        (uint8_t)total;
                }
            } else {
                for (j = 0; j < 16; j++) {
                    int bx_rel = j & 3;
                    int by_rel = (j >> 2) & 3;
                    ctx->nnz_luma[(size_t)(mb_y * 4 + by_rel) *
                                      ((size_t)ctx->mb_w * 4u) +
                                  (size_t)(mb_x * 4 + bx_rel)] = 0u;
                }
            }
        } else {
            for (i = 0; i < 16; i++) {
                int bx_rel = 0;
                int by_rel = 0;
                int quad;
                int total = 0;
                int nc;
                fc_h264_spec_block_pos(i, &bx_rel, &by_rel);
                quad = i >> 2;
                if ((cbp & (1 << quad)) == 0) {
                    ctx->nnz_luma[(size_t)(mb_y * 4 + by_rel) *
                                      ((size_t)ctx->mb_w * 4u) +
                                  (size_t)(mb_x * 4 + bx_rel)] = 0u;
                    continue;
                }
                nc = fc_h264_nc_luma(ctx, mb_x * 4 + bx_rel,
                                     mb_y * 4 + by_rel);
                st = fc_h264_decode_residual_any(
                    ctx, br, luma_levels[i], 16, fc_h264_zigzag_scan, 0, nc,
                    0, 2,
                    fc_h264_cabac_luma_cbf_inc(ctx, mb_x, mb_y, bx_rel,
                                               by_rel),
                    &total);
                if (st != FC_OK) {
                    return st;
                }
                ctx->nnz_luma[(size_t)(mb_y * 4 + by_rel) *
                                  ((size_t)ctx->mb_w * 4u) +
                              (size_t)(mb_x * 4 + bx_rel)] = (uint8_t)total;
            }
        }

        if ((cbp & 0x30) != 0) {
            for (i = 0; i < 2; i++) {
                int total = 0;
                uint32_t dc_bit = 1u << (6 + i);
                int dc_inc = ((fc_h264_cabac_neighbor_packed(ctx, mb_x, mb_y, -1, 0) & dc_bit) != 0u) +
                             2 * ((fc_h264_cabac_neighbor_packed(ctx, mb_x, mb_y, 0, -1) & dc_bit) != 0u);
                st = fc_h264_decode_residual_any(
                    ctx, br, chroma_dc_levels[i], 4, fc_h264_scan2x2, 0, -1,
                    1, 3, dc_inc, &total);
                if (st != FC_OK) {
                    return st;
                }
                if (total > 0) {
                    ctx->mb_cbp_packed[(size_t)mb_addr] |= (uint16_t)dc_bit;
                }
            }
            if ((cbp & 0x20) != 0) {
                for (i = 0; i < 2; i++) {
                    for (j = 0; j < 4; j++) {
                        int bx_rel = j & 1;
                        int by_rel = (j >> 1) & 1;
                        int total = 0;
                        int nc = fc_h264_nc_chroma(ctx, i, mb_x * 2 + bx_rel,
                                                    mb_y * 2 + by_rel);
                        st = fc_h264_decode_residual_any(
                            ctx, br, chroma_levels[i][j], 15,
                            fc_h264_zigzag_scan, 1, nc, 0, 4,
                            fc_h264_cabac_chroma_cbf_inc(ctx, i, mb_x, mb_y,
                                                         bx_rel, by_rel),
                            &total);
                        if (st != FC_OK) {
                            return st;
                        }
                        {
                            uint8_t *grid = i == 0 ? ctx->nnz_cb : ctx->nnz_cr;
                            grid[(size_t)(mb_y * 2 + by_rel) *
                                     ((size_t)ctx->mb_w * 2u) +
                                 (size_t)(mb_x * 2 + bx_rel)] =
                                (uint8_t)total;
                        }
                    }
                }
            } else {
                for (i = 0; i < 2; i++) {
                    uint8_t *grid = i == 0 ? ctx->nnz_cb : ctx->nnz_cr;
                    for (j = 0; j < 4; j++) {
                        int bx_rel = j & 1;
                        int by_rel = (j >> 1) & 1;
                        grid[(size_t)(mb_y * 2 + by_rel) *
                                 ((size_t)ctx->mb_w * 2u) +
                             (size_t)(mb_x * 2 + bx_rel)] = 0u;
                    }
                }
            }
        } else {
            for (i = 0; i < 2; i++) {
                uint8_t *grid = i == 0 ? ctx->nnz_cb : ctx->nnz_cr;
                for (j = 0; j < 4; j++) {
                    int bx_rel = j & 1;
                    int by_rel = (j >> 1) & 1;
                    grid[(size_t)(mb_y * 2 + by_rel) *
                             ((size_t)ctx->mb_w * 2u) +
                         (size_t)(mb_x * 2 + bx_rel)] = 0u;
                }
            }
        }

        /* ---- reconstruction ---- */
        {
            uint32_t cw = ctx->coded_w / 2u;
            uint32_t luma_gw = ctx->mb_w * 4u;
            uint32_t chroma_gw = ctx->mb_w * 2u;

            if (is_i16) {
                int mode16 = 0;
                int pred[256];
                int left_sv[16];
                int top_sv[16];
                int32_t dc_out[16];
                int bx;
                int by;

                st = fc_h264_adjust_mode16(pred_mode16, top_mb_avail,
                                           left_mb_avail, &mode16);
                if (st != FC_OK) {
                    return st;
                }
                for (i = 0; i < 16; i++) {
                    top_sv[i] = top_mb_avail
                        ? (int)ctx->plane_y[(size_t)(pos_in_mb_y - 1) *
                                                ctx->coded_w +
                                            (size_t)(pos_in_mb_x + i)]
                        : 128;
                    left_sv[i] = left_mb_avail
                        ? (int)ctx->plane_y[(size_t)(pos_in_mb_y + i) *
                                                ctx->coded_w +
                                            (size_t)(pos_in_mb_x - 1)]
                        : 128;
                }
                fc_h264_pred16x16(mode16, left_sv, top_sv, pred);
                for (by = 0; by < 16; by++) {
                    for (bx = 0; bx < 16; bx++) {
                        ctx->plane_y[(size_t)(pos_in_mb_y + by) *
                                         ctx->coded_w +
                                     (size_t)(pos_in_mb_x + bx)] =
                            (uint8_t)pred[by * 16 + bx];
                    }
                }
                fc_h264_luma_dc_dequant(luma_dc_raster, qp_y,
                                        pps->scaling4[0], dc_out);
                for (i = 0; i < 16; i++) {
                    int32_t deq[16];
                    int rast_bx;
                    int rast_by;
                    int p;

                    /* luma_levels are stored by spec index; find the
                     * raster block matching this DC output slot */
                    rast_bx = i & 3;
                    rast_by = (i >> 2) & 3;
                    /* locate spec index for this raster block */
                    {
                        int spec_idx = 0;
                        for (j = 0; j < 16; j++) {
                            int tbx = 0;
                            int tby = 0;
                            fc_h264_spec_block_pos(j, &tbx, &tby);
                            if (tbx == rast_bx && tby == rast_by) {
                                spec_idx = j;
                                break;
                            }
                        }
                        for (p = 0; p < 16; p++) {
                            deq[p] = p == 0
                                ? dc_out[i]
                                : fc_h264_dequant_coeff(
                                      luma_levels[spec_idx][p], qp_y,
                                      pps->scaling4[0], p);
                        }
                    }
                    if (!fc_h264_block_all_zero(deq, 16)) {
                        fc_h264_idct_add4(
                            deq, ctx->plane_y, ctx->coded_w,
                            (uint32_t)(pos_in_mb_x + rast_bx * 4),
                            (uint32_t)(pos_in_mb_y + rast_by * 4));
                    }
                }
            } else {
                for (i = 0; i < 16; i++) {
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
                    int32_t deq[16];
                    int p;
                    int quad;

                    fc_h264_spec_block_pos(i, &bx_rel, &by_rel);
                    gbx = mb_x * 4 + bx_rel;
                    gby = mb_y * 4 + by_rel;
                    x0 = pos_in_mb_x + bx_rel * 4;
                    y0 = pos_in_mb_y + by_rel * 4;
                    top_avail = gby > 0 &&
                                fc_h264_mb_available(ctx, gbx / 4,
                                                     (gby - 1) / 4);
                    left_avail = gbx > 0 &&
                                 fc_h264_mb_available(ctx, (gbx - 1) / 4,
                                                      gby / 4);
                    for (j = 0; j < 4; j++) {
                        left_sv[j] = left_avail
                            ? (int)ctx->plane_y[(size_t)(y0 + j) *
                                                    ctx->coded_w +
                                                (size_t)(x0 - 1)]
                            : 128;
                    }
                    for (j = 0; j < 8; j++) {
                        int tx = x0 + j;
                        if (!top_avail) {
                            top_sv[j] = 128;
                        } else if (tx < (int)ctx->coded_w &&
                                   fc_h264_mb_available(
                                       ctx, tx / 16, (y0 - 1) / 16)) {
                            top_sv[j] = (int)ctx->plane_y[
                                (size_t)(y0 - 1) * ctx->coded_w +
                                (size_t)tx];
                        } else {
                            top_sv[j] = top_sv[3];
                        }
                    }
                    if (top_avail && left_avail) {
                        lt = (int)ctx->plane_y[(size_t)(y0 - 1) *
                                                   ctx->coded_w +
                                               (size_t)(x0 - 1)];
                    } else if (top_avail) {
                        lt = top_sv[0];
                    } else if (left_avail) {
                        lt = left_sv[0];
                    }
                    st = fc_h264_adjust_mode4(intra_modes[i], top_avail,
                                              left_avail, &adj_mode);
                    if (st != FC_OK) {
                        return st;
                    }
                    fc_h264_pred4x4(adj_mode, lt, left_sv, top_sv, pred);
                    for (p = 0; p < 16; p++) {
                        ctx->plane_y[(size_t)(y0 + (p >> 2)) *
                                         ctx->coded_w +
                                     (size_t)(x0 + (p & 3))] =
                            (uint8_t)pred[p];
                    }
                    quad = i >> 2;
                    if ((cbp & (1 << quad)) != 0) {
                        for (p = 0; p < 16; p++) {
                            deq[p] = fc_h264_dequant_coeff(luma_levels[i][p],
                                                           qp_y,
                                                           pps->scaling4[0],
                                                           p);
                        }
                        if (!fc_h264_block_all_zero(deq, 16)) {
                            fc_h264_idct_add4(deq, ctx->plane_y,
                                              ctx->coded_w,
                                              (uint32_t)x0, (uint32_t)y0);
                        }
                    }
                    (void)luma_gw;
                }
            }

            /* chroma prediction and residual, per component */
            for (i = 0; i < 2; i++) {
                uint8_t *plane = i == 0 ? ctx->plane_cb : ctx->plane_cr;
                int cx0 = mb_x * 8;
                int cy0 = mb_y * 8;
                int left_sv[8];
                int top_sv[8];
                int pred[64];
                int32_t dc_out[4];
                int bx;
                int by;

                for (j = 0; j < 8; j++) {
                    top_sv[j] = top_mb_avail
                        ? (int)plane[(size_t)(cy0 - 1) * cw +
                                     (size_t)(cx0 + j)]
                        : 128;
                    left_sv[j] = left_mb_avail
                        ? (int)plane[(size_t)(cy0 + j) * cw +
                                     (size_t)(cx0 - 1)]
                        : 128;
                }
                fc_h264_pred_chroma(chroma_pred, left_sv, top_sv, pred);
                for (by = 0; by < 8; by++) {
                    for (bx = 0; bx < 8; bx++) {
                        plane[(size_t)(cy0 + by) * cw + (size_t)(cx0 + bx)] =
                            (uint8_t)pred[by * 8 + bx];
                    }
                }
                if ((cbp & 0x30) != 0) {
                    fc_h264_chroma_dc_dequant(
                        chroma_dc_levels[i], chroma_qp[i],
                        pps->scaling4[i == 0 ? 1 : 2], dc_out);
                    for (j = 0; j < 4; j++) {
                        int32_t deq[16];
                        int p;
                        int subx = (j & 1) * 4;
                        int suby = ((j >> 1) & 1) * 4;
                        for (p = 0; p < 16; p++) {
                            deq[p] = p == 0
                                ? dc_out[j]
                                : fc_h264_dequant_coeff(
                                      chroma_levels[i][j][p], chroma_qp[i],
                                      pps->scaling4[i == 0 ? 1 : 2], p);
                        }
                        if (!fc_h264_block_all_zero(deq, 16)) {
                            fc_h264_idct_add4(deq, plane, cw,
                                              (uint32_t)(cx0 + subx),
                                              (uint32_t)(cy0 + suby));
                        }
                    }
                }
                (void)chroma_gw;
            }
        }
        if (is_cabac && ctx->cabac.error != 0) {
            return FC_ERR_TRUNCATED;
        }
        ctx->mb_qp[(size_t)mb_addr] = (uint8_t)qp_y;
        return FC_OK;
    }
}

/* ------------------------------------------------------------------ */
/* deblocking filter (spec 8.7, intra slices only)                    */
/*                                                                    */
/* All MBs are intra here, so boundary strengths are: bS=4 (strong   */
/* filter, 8.7.2.4) for macroblock edges, bS=3 (normal filter,       */
/* 8.7.2.3) for internal edges; chroma inherits the luma bS of the    */
/* corresponding edge. Tables 8-16 (alpha/beta) and the bS=3 row of  */
/* Table 8-17 (tC0). Applied per macroblock in raster order after    */
/* the whole picture is reconstructed (spec 8.7): luma vertical,     */
/* luma horizontal, then chroma vertical/horizontal, in place.       */
/* ------------------------------------------------------------------ */

static const uint8_t fc_h264_alpha_tab[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    4, 4, 5, 6, 7, 8, 9, 10, 12, 13, 15, 17, 20, 22,
    25, 28, 32, 36, 40, 45, 50, 56, 63, 71, 80, 90,
    101, 113, 127, 144, 162, 182, 203, 226, 255, 255
};

static const uint8_t fc_h264_beta_tab[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 6, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15,
    15, 16, 16, 17, 17, 18, 18
};

/* Table 8-17 t'C0 row for bS=3, indexed by indexA */

static const uint8_t fc_h264_tc0_bs3_tab[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3,
    4, 4, 4, 5, 6, 6, 7, 8, 9, 10, 11, 13, 14, 16, 18,
    20, 23, 25
};

static int fc_h264_clip3_db(int lo, int hi, int v)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static int fc_h264_db_index(int qp_av, int offset)
{
    return fc_h264_clip3_db(0, 51, qp_av + offset);
}

/* pix points at q0; samples across the edge are at pix[-k*xs] / pix[k*xs]. */

static void fc_h264_deblock_luma_normal(uint8_t *pix, int xs, int alpha,
                                        int beta, int tc0)
{
    int p2 = pix[-3 * (ptrdiff_t)xs], p1 = pix[-2 * (ptrdiff_t)xs], p0 = pix[-1 * (ptrdiff_t)xs];
    int q0 = pix[0], q1 = pix[xs], q2 = pix[2 * (ptrdiff_t)xs];
    int tc = tc0;
    int delta;

    if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta ||
        abs(q1 - q0) >= beta) {
        return;
    }
    if (abs(p2 - p0) < beta) {
        if (tc0 != 0) {
            pix[-2 * (ptrdiff_t)xs] = (uint8_t)fc_h264_clip8(
                p1 + fc_h264_clip3_db(-tc0, tc0,
                    (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1));
        }
        tc++;
    }
    if (abs(q2 - q0) < beta) {
        if (tc0 != 0) {
            pix[xs] = (uint8_t)fc_h264_clip8(
                q1 + fc_h264_clip3_db(-tc0, tc0,
                    (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1));
        }
        tc++;
    }
    delta = fc_h264_clip3_db(-tc, tc, (((q0 - p0) * 4) + (p1 - q1) + 4) >> 3);
    pix[-xs] = (uint8_t)fc_h264_clip8(p0 + delta);
    pix[0] = (uint8_t)fc_h264_clip8(q0 - delta);
}

static void fc_h264_deblock_luma_strong(uint8_t *pix, int xs, int alpha,
                                        int beta)
{
    int p2 = pix[-3 * (ptrdiff_t)xs], p1 = pix[-2 * (ptrdiff_t)xs], p0 = pix[-1 * (ptrdiff_t)xs];
    int q0 = pix[0], q1 = pix[xs], q2 = pix[2 * (ptrdiff_t)xs];

    if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta ||
        abs(q1 - q0) >= beta) {
        return;
    }
    if (abs(p0 - q0) < ((alpha >> 2) + 2)) {
        if (abs(p2 - p0) < beta) {
            int p3 = pix[-4 * (ptrdiff_t)xs];
            pix[-1 * (ptrdiff_t)xs] = (uint8_t)((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3);
            pix[-2 * (ptrdiff_t)xs] = (uint8_t)((p2 + p1 + p0 + q0 + 2) >> 2);
            pix[-3 * (ptrdiff_t)xs] = (uint8_t)((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3);
        } else {
            pix[-1 * (ptrdiff_t)xs] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
        }
        if (abs(q2 - q0) < beta) {
            int q3 = pix[3 * (ptrdiff_t)xs];
            pix[0] = (uint8_t)((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3);
            pix[xs] = (uint8_t)((p0 + q0 + q1 + q2 + 2) >> 2);
            pix[2 * (ptrdiff_t)xs] = (uint8_t)((2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3);
        } else {
            pix[0] = (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
        }
    } else {
        pix[-1 * (ptrdiff_t)xs] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
        pix[0] = (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
    }
}

/* chromaStyleFilteringFlag == 1 for 4:2:0: tc already includes the +1 */
static void fc_h264_deblock_chroma_normal(uint8_t *pix, int xs, int alpha,
                                          int beta, int tc)
{
    int p1 = pix[-2 * (ptrdiff_t)xs], p0 = pix[-1 * (ptrdiff_t)xs];
    int q0 = pix[0], q1 = pix[xs];
    int delta;

    if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta ||
        abs(q1 - q0) >= beta) {
        return;
    }
    delta = fc_h264_clip3_db(-tc, tc, (((q0 - p0) * 4) + (p1 - q1) + 4) >> 3);
    pix[-xs] = (uint8_t)fc_h264_clip8(p0 + delta);
    pix[0] = (uint8_t)fc_h264_clip8(q0 - delta);
}

static void fc_h264_deblock_chroma_strong(uint8_t *pix, int xs, int alpha,
                                          int beta)
{
    int p1 = pix[-2 * (ptrdiff_t)xs], p0 = pix[-1 * (ptrdiff_t)xs];
    int q0 = pix[0], q1 = pix[xs];

    if (abs(p0 - q0) >= alpha || abs(p1 - p0) >= beta ||
        abs(q1 - q0) >= beta) {
        return;
    }
    pix[-xs] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
    pix[0] = (uint8_t)((2 * q1 + q0 + p1 + 2) >> 2);
}

/* Filters one MB's edges in place. Vertical edges (left boundary then
 * internal) before horizontal edges (top boundary then internal), for
 * luma first and then each chroma component (spec 8.7). The left/top
 * boundary edges lie between the current MB (q side) and the already
 * reconstructed (and already filtered) neighbour above/left (p side);
 * with idc==2 they are skipped when the neighbour is in another slice. */
static void fc_h264_deblock_mb(fc_dec_ctx_t *ctx, int mb_x, int mb_y)
{
    int mb_addr = mb_y * (int)ctx->mb_w + mb_x;
    int qp_cur = (int)ctx->mb_qp[(size_t)mb_addr];
    int x0 = mb_x * 16;
    int y0 = mb_y * 16;
    int stride = (int)ctx->coded_w;
    int cw = stride / 2;
    int cx0 = mb_x * 8;
    int cy0 = mb_y * 8;
    int e, k, comp;

    if (ctx->db_idc == 1) {
        return;
    }

    /* ---- luma vertical edges ---- */
    if (mb_x > 0 &&
        !(ctx->db_idc == 2 &&
          ctx->mb_slice[(size_t)mb_y * ctx->mb_w + (size_t)(mb_x - 1)] !=
              ctx->slice_idx)) {
        int qp_av = ((int)ctx->mb_qp[(size_t)mb_y * ctx->mb_w +
                                     (size_t)(mb_x - 1)] +
                     qp_cur + 1) >> 1;
        int ia = fc_h264_db_index(qp_av, ctx->db_alpha_off);
        int ib = fc_h264_db_index(qp_av, ctx->db_beta_off);
        int alpha = fc_h264_alpha_tab[ia];
        int beta = fc_h264_beta_tab[ib];
        if (alpha != 0 && beta != 0) {
            for (k = 0; k < 16; k++) {
                fc_h264_deblock_luma_strong(
                    ctx->plane_y + (size_t)(y0 + k) * (size_t)stride +
                        (size_t)x0,
                    1, alpha, beta);
            }
        }
    }
    {
        int ia = fc_h264_db_index(qp_cur, ctx->db_alpha_off);
        int ib = fc_h264_db_index(qp_cur, ctx->db_beta_off);
        int alpha = fc_h264_alpha_tab[ia];
        int beta = fc_h264_beta_tab[ib];
        int tc0 = fc_h264_tc0_bs3_tab[ia];
        if (alpha != 0 && beta != 0) {
            for (e = 4; e <= 12; e += 4) {
                for (k = 0; k < 16; k++) {
                    fc_h264_deblock_luma_normal(
                        ctx->plane_y + (size_t)(y0 + k) * (size_t)stride +
                            (size_t)(x0 + e),
                        1, alpha, beta, tc0);
                }
            }
        }
    }

    /* ---- luma horizontal edges ---- */
    if (mb_y > 0 &&
        !(ctx->db_idc == 2 &&
          ctx->mb_slice[(size_t)(mb_y - 1) * ctx->mb_w + (size_t)mb_x] !=
              ctx->slice_idx)) {
        int qp_av = ((int)ctx->mb_qp[(size_t)(mb_y - 1) * ctx->mb_w +
                                     (size_t)mb_x] +
                     qp_cur + 1) >> 1;
        int ia = fc_h264_db_index(qp_av, ctx->db_alpha_off);
        int ib = fc_h264_db_index(qp_av, ctx->db_beta_off);
        int alpha = fc_h264_alpha_tab[ia];
        int beta = fc_h264_beta_tab[ib];
        if (alpha != 0 && beta != 0) {
            for (k = 0; k < 16; k++) {
                fc_h264_deblock_luma_strong(
                    ctx->plane_y + (size_t)y0 * (size_t)stride +
                        (size_t)(x0 + k),
                    stride, alpha, beta);
            }
        }
    }
    {
        int ia = fc_h264_db_index(qp_cur, ctx->db_alpha_off);
        int ib = fc_h264_db_index(qp_cur, ctx->db_beta_off);
        int alpha = fc_h264_alpha_tab[ia];
        int beta = fc_h264_beta_tab[ib];
        int tc0 = fc_h264_tc0_bs3_tab[ia];
        if (alpha != 0 && beta != 0) {
            for (e = 4; e <= 12; e += 4) {
                for (k = 0; k < 16; k++) {
                    fc_h264_deblock_luma_normal(
                        ctx->plane_y + (size_t)(y0 + e) * (size_t)stride +
                            (size_t)(x0 + k),
                        stride, alpha, beta, tc0);
                }
            }
        }
    }

    /* ---- chroma edges (bS mirrors luma: 4 boundary, 3 centre) ---- */
    for (comp = 0; comp < 2; comp++) {
        uint8_t *plane = comp == 0 ? ctx->plane_cb : ctx->plane_cr;
        int off = ctx->pps->chroma_qp_index_offset[comp];
        int qp_cur_c = fc_h264_chroma_qp(qp_cur, off);

        /* vertical: left boundary (strong), centre x=4 (normal) */
        if (mb_x > 0 &&
            !(ctx->db_idc == 2 &&
              ctx->mb_slice[(size_t)mb_y * ctx->mb_w + (size_t)(mb_x - 1)] !=
                  ctx->slice_idx)) {
            int qp_p_c = fc_h264_chroma_qp(
                (int)ctx->mb_qp[(size_t)mb_y * ctx->mb_w +
                                (size_t)(mb_x - 1)],
                off);
            int qp_av = (qp_p_c + qp_cur_c + 1) >> 1;
            int ia = fc_h264_db_index(qp_av, ctx->db_alpha_off);
            int ib = fc_h264_db_index(qp_av, ctx->db_beta_off);
            int alpha = fc_h264_alpha_tab[ia];
            int beta = fc_h264_beta_tab[ib];
            if (alpha != 0 && beta != 0) {
                for (k = 0; k < 8; k++) {
                    fc_h264_deblock_chroma_strong(
                        plane + (size_t)(cy0 + k) * (size_t)cw + (size_t)cx0,
                        1, alpha, beta);
                }
            }
        }
        {
            int ia = fc_h264_db_index(qp_cur_c, ctx->db_alpha_off);
            int ib = fc_h264_db_index(qp_cur_c, ctx->db_beta_off);
            int alpha = fc_h264_alpha_tab[ia];
            int beta = fc_h264_beta_tab[ib];
            int tc = (int)fc_h264_tc0_bs3_tab[ia] + 1;
            if (alpha != 0 && beta != 0) {
                for (k = 0; k < 8; k++) {
                    fc_h264_deblock_chroma_normal(
                        plane + (size_t)(cy0 + k) * (size_t)cw +
                            (size_t)(cx0 + 4),
                        1, alpha, beta, tc);
                }
            }
        }

        /* horizontal: top boundary (strong), centre y=4 (normal) */
        if (mb_y > 0 &&
            !(ctx->db_idc == 2 &&
              ctx->mb_slice[(size_t)(mb_y - 1) * ctx->mb_w + (size_t)mb_x] !=
                  ctx->slice_idx)) {
            int qp_p_c = fc_h264_chroma_qp(
                (int)ctx->mb_qp[(size_t)(mb_y - 1) * ctx->mb_w +
                                (size_t)mb_x],
                off);
            int qp_av = (qp_p_c + qp_cur_c + 1) >> 1;
            int ia = fc_h264_db_index(qp_av, ctx->db_alpha_off);
            int ib = fc_h264_db_index(qp_av, ctx->db_beta_off);
            int alpha = fc_h264_alpha_tab[ia];
            int beta = fc_h264_beta_tab[ib];
            if (alpha != 0 && beta != 0) {
                for (k = 0; k < 8; k++) {
                    fc_h264_deblock_chroma_strong(
                        plane + (size_t)cy0 * (size_t)cw + (size_t)(cx0 + k),
                        cw, alpha, beta);
                }
            }
        }
        {
            int ia = fc_h264_db_index(qp_cur_c, ctx->db_alpha_off);
            int ib = fc_h264_db_index(qp_cur_c, ctx->db_beta_off);
            int alpha = fc_h264_alpha_tab[ia];
            int beta = fc_h264_beta_tab[ib];
            int tc = (int)fc_h264_tc0_bs3_tab[ia] + 1;
            if (alpha != 0 && beta != 0) {
                for (k = 0; k < 8; k++) {
                    fc_h264_deblock_chroma_normal(
                        plane + (size_t)(cy0 + 4) * (size_t)cw +
                            (size_t)(cx0 + k),
                        cw, alpha, beta, tc);
                }
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* slice header                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    fc_br_t br;
    int nal_type;
    int first_mb;
    int slice_type_nos;
    int pps_id;
    int qp;
    int deblocking_idc;
    int deblock_alpha;
    int deblock_beta;
    int cabac_init_idc;
    const fc_pps_t *pps;
    const fc_sps_t *sps;
} fc_slice_hdr_t;

static void fc_h264_free_slices(fc_slice_hdr_t *slices, size_t count)
{
    fc_mem_free(NULL, slices);
    (void)count;
}

static fc_status_t fc_h264_parse_slice_header(const fc_nal_t *nal,
                                              const fc_param_sets_t *sets,
                                              fc_slice_hdr_t *hdr)
{
    fc_br_t br;
    uint32_t first_mb = 0u;
    uint32_t slice_type = 0u;
    uint32_t pps_id = 0u;
    const fc_pps_t *pps = NULL;
    const fc_sps_t *sps = NULL;
    int nos;
    int32_t se = 0;
    fc_status_t st;
    uint32_t v = 0u;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(hdr, 0, sizeof(*hdr));
    br.data = nal->rbsp;
    br.len = nal->rbsp_len;
    br.bitpos = 0u;

    st = fc_br_ue(&br, &first_mb);
    if (st != FC_OK) {
        return st;
    }
    st = fc_br_ue(&br, &slice_type);
    if (st != FC_OK) {
        return st;
    }
    if (slice_type > 9u) {
        return FC_ERR_INVALID_FORMAT;
    }
    nos = (int)(slice_type % 5u);
    hdr->first_mb = (int)first_mb;
    hdr->slice_type_nos = nos;
    hdr->nal_type = nal->type;
    hdr->deblocking_idc = 0;

    if (nos != 2) {
        /* P (0), B (1), SP (3), SI (4): unsupported for decode */
        return FC_ERR_UNSUPPORTED;
    }

    st = fc_br_ue(&br, &pps_id);
    if (st != FC_OK) {
        return st;
    }
    if (pps_id >= (uint32_t)FC_H264_MAX_PPS || sets->pps[pps_id] == NULL) {
        return FC_ERR_INVALID_FORMAT;
    }
    hdr->pps_id = (int)pps_id;
    pps = sets->pps[pps_id];
    sps = sets->sps[pps->sps_id];
    if (sps == NULL) {
        return FC_ERR_INVALID_FORMAT;
    }
    hdr->pps = pps;
    hdr->sps = sps;

    if (pps->transform_8x8_mode != 0) {
        return FC_ERR_UNSUPPORTED;
    }

    st = fc_br_read(&br, sps->log2_max_frame_num, &v); /* frame_num */
    if (st != FC_OK) {
        return st;
    }
    if (nal->type == 5) {
        st = fc_br_ue(&br, &v); /* idr_pic_id */
        if (st != FC_OK) {
            return st;
        }
    }
    if (sps->poc_type == 0) {
        st = fc_br_read(&br, sps->log2_max_poc_lsb_minus4 + 4, &v);
        if (st != FC_OK) {
            return st;
        }
        if (pps->pic_order_present != 0) {
            st = fc_br_se(&br, &se); /* delta_pic_order_cnt_bottom */
            if (st != FC_OK) {
                return st;
            }
        }
    } else if (sps->poc_type == 1 && sps->delta_pic_order_always_zero == 0) {
        st = fc_br_se(&br, &se);
        if (st != FC_OK) {
            return st;
        }
        if (pps->pic_order_present != 0) {
            st = fc_br_se(&br, &se);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    if (pps->redundant_pic_cnt_present != 0) {
        st = fc_br_ue(&br, &v);
        if (st != FC_OK) {
            return st;
        }
    }
    /* no ref-list reordering, weighted prediction or cabac_init_idc
     * for I slices */
    if (nal->ref_idc != 0) {
        if (nal->type == 5) {
            st = fc_br_read(&br, 2, &v); /* no_output + long_term flags */
            if (st != FC_OK) {
                return st;
            }
        } else {
            uint32_t adaptive = 0u;
            st = fc_br_u1(&br, &adaptive);
            if (st != FC_OK) {
                return st;
            }
            if (adaptive != 0u) {
                for (;;) {
                    uint32_t mmco = 0u;
                    st = fc_br_ue(&br, &mmco);
                    if (st != FC_OK) {
                        return st;
                    }
                    if (mmco == 0u) {
                        break;
                    }
                    if (mmco > 6u) {
                        return FC_ERR_INVALID_FORMAT;
                    }
                    if (mmco == 1u || mmco == 3u) {
                        st = fc_br_ue(&br, &v);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                    if (mmco == 2u || mmco == 3u) {
                        st = fc_br_ue(&br, &v);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                    if (mmco >= 4u) {
                        st = fc_br_ue(&br, &v);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                }
            }
        }
    }

    st = fc_br_se(&br, &se); /* slice_qp_delta */
    if (st != FC_OK) {
        return st;
    }
    hdr->qp = (pps->init_qp + (int)se) % 52;
    if (hdr->qp < 0) {
        hdr->qp += 52;
    }

    hdr->deblocking_idc = 0;
    if (pps->deblocking_present != 0) {
        uint32_t idc = 0u;
        st = fc_br_ue(&br, &idc);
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
            st = fc_br_se(&br, &alpha);
            if (st != FC_OK) {
                return st;
            }
            st = fc_br_se(&br, &beta);
            if (st != FC_OK) {
                return st;
            }
            if (alpha < -6 || alpha > 6 || beta < -6 || beta > 6) {
                return FC_ERR_INVALID_FORMAT;
            }
            hdr->deblock_alpha = (int)alpha;
            hdr->deblock_beta = (int)beta;
        }
    } else {
        /* deblocking_filter_control_present_flag == 0 infers
         * disable_deblocking_filter_idc == 0 (filtering enabled) */
        hdr->deblocking_idc = 0;
    }
    /* idc 0 (filter all), 1 (disabled) and 2 (no slice-boundary edges)
     * all decode; the filter itself runs per MB in fc_h264_deblock_mb. */
    hdr->br = br;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* public entry points                                                */
/* ------------------------------------------------------------------ */

fc_status_t fc_h264_probe(const uint8_t *data, size_t len,
                          const uint8_t *codec_private, size_t cp_len,
                          fc_video_stream_info_t *out)
{
    fc_nal_list_t list;
    fc_param_sets_t sets;
    const fc_sps_t *sps = NULL;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    out->duration_us = -1;
    out->codec = FC_VIDEO_CODEC_H264;

    if (data == NULL && (codec_private == NULL || cp_len == 0u)) {
        return FC_ERR_INVALID_ARG;
    }

    st = fc_h264_build_nal_list(data, len, codec_private, cp_len, &list);
    if (st != FC_OK) {
        return st;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&sets, 0, sizeof(sets));
    st = fc_h264_collect_param_sets(&list, &sets);
    if (st == FC_OK) {
        sps = fc_h264_first_sps(&sets);
        if (sps == NULL) {
            st = FC_ERR_INVALID_FORMAT;
        }
    }
    if (st == FC_OK && sps != NULL) {
        out->codec = FC_VIDEO_CODEC_H264;
        out->is_audio = 0;
        out->width = sps->width;
        out->height = sps->height;
        out->fps_num = sps->fps_num;
        out->fps_den = sps->fps_den;
        out->codec_private = codec_private;
        out->codec_private_size = cp_len;
    }
    fc_param_sets_free(&sets);
    fc_nal_list_free(&list);
    return st;
}

static uint8_t fc_h264_yuv_to_rgb_channel(int yv, int cb, int cr, int chan,
                                          int limited, int is709)
{
    int r = 0;
    int g = 0;
    int b = 0;

    if (limited) {
        int yy = yv - 16;
        int cbc = cb - 128;
        int crc = cr - 128;
        if (is709) {
            r = (298 * yy + 459 * crc + 128) >> 8;
            g = (298 * yy - 136 * cbc - 55 * crc + 128) >> 8;
            b = (298 * yy + 542 * cbc + 128) >> 8;
        } else {
            r = (298 * yy + 409 * crc + 128) >> 8;
            g = (298 * yy - 100 * cbc - 208 * crc + 128) >> 8;
            b = (298 * yy + 516 * cbc + 128) >> 8;
        }
    } else {
        int cbc = cb - 128;
        int crc = cr - 128;
        if (is709) {
            r = yv + ((403 * crc + 128) >> 8);
            g = yv - ((48 * cbc + 120 * crc + 128) >> 8);
            b = yv + ((475 * cbc + 128) >> 8);
        } else {
            r = yv + ((359 * crc + 128) >> 8);
            g = yv - ((88 * cbc + 183 * crc + 128) >> 8);
            b = yv + ((454 * cbc + 128) >> 8);
        }
    }
    if (chan == 0) {
        return (uint8_t)fc_h264_clip8(r);
    }
    if (chan == 1) {
        return (uint8_t)fc_h264_clip8(g);
    }
    return (uint8_t)fc_h264_clip8(b);
}

fc_status_t fc_h264_decode_frame(const uint8_t *data, size_t len,
                                 const uint8_t *codec_private, size_t cp_len,
                                 fc_image_t **out)
{
    fc_nal_list_t list;
    fc_param_sets_t sets;
    fc_status_t st = FC_OK;
    fc_slice_hdr_t *slices = NULL;
    size_t slice_count = 0u;
    size_t slice_capacity = 0u;
    const fc_sps_t *sps = NULL;
    fc_dec_ctx_t ctx;
    fc_image_t *image = NULL;
    size_t i;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&ctx, 0, sizeof(ctx));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&sets, 0, sizeof(sets));

    st = fc_h264_build_nal_list(data, len, codec_private, cp_len, &list);
    if (st != FC_OK) {
        return st;
    }
    st = fc_h264_collect_param_sets(&list, &sets);
    if (st != FC_OK) {
        goto done;
    }
    sps = fc_h264_first_sps(&sets);
    if (sps == NULL) {
        st = FC_ERR_INVALID_FORMAT;
        goto done;
    }

    /* pre-parse slice headers (also detects P/CABAC/deblocking) */
    for (i = 0u; i < list.count; i++) {
        const fc_nal_t *nal = &list.nals[i];
        fc_slice_hdr_t hdr;
        if (nal->type == 1 || nal->type == 5) {
            st = fc_h264_parse_slice_header(nal, &sets, &hdr);
            if (st != FC_OK) {
                goto done;
            }
            if (hdr.first_mb < 0 ||
                (uint32_t)hdr.first_mb >=
                    (uint32_t)sps->mb_width * (uint32_t)sps->mb_height_map) {
                st = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            if (slice_count == slice_capacity) {
                size_t new_cap = 0;
                size_t new_bytes = 0;
                fc_slice_hdr_t *grown = NULL;
                if (slice_capacity == 0u) {
                    new_cap = 8u;
                } else if (fc_checked_mul_size(slice_capacity, 2u, &new_cap) != FC_OK) {
                    st = FC_ERR_OVERFLOW;
                    goto done;
                }
                if (fc_checked_mul_size(new_cap, sizeof(*grown), &new_bytes) != FC_OK) {
                    st = FC_ERR_OVERFLOW;
                    goto done;
                }
                grown = (fc_slice_hdr_t *)fc_mem_realloc(NULL, slices, new_bytes);
                if (grown == NULL) {
                    st = FC_ERR_OOM;
                    goto done;
                }
                slices = grown;
                slice_capacity = new_cap;
            }
            slices[slice_count] = hdr;
            slice_count++;
        } else if (nal->type == 2 || nal->type == 3 || nal->type == 4) {
            st = FC_ERR_UNSUPPORTED;
            goto done;
        }
    }
    if (slice_count == 0u) {
        st = FC_ERR_INVALID_FORMAT;
        goto done;
    }
    if (slices[0].first_mb != 0) {
        st = FC_ERR_INVALID_FORMAT;
        goto done;
    }
    for (i = 1u; i < slice_count; i++) {
        if (slices[i].first_mb <= slices[i - 1u].first_mb) {
            st = FC_ERR_INVALID_FORMAT;
            goto done;
        }
    }

    ctx.sps = sps;
    ctx.coded_w = (uint32_t)sps->mb_width * 16u;
    ctx.coded_h = (uint32_t)sps->mb_height_map * 16u;
    ctx.mb_w = (uint32_t)sps->mb_width;
    ctx.mb_h = (uint32_t)sps->mb_height_map;
    ctx.slice_idx = -1;

    /* Reject coded planes absurdly larger than the displayed picture
       (a tiny SPS crop can otherwise force multi-gigabyte plane
       allocations): coded pixels must be within 4x the cropped size
       plus slack for macroblock padding. */
    {
        uint64_t coded_px = (uint64_t)ctx.coded_w * (uint64_t)ctx.coded_h;
        uint64_t cropped_px = (uint64_t)sps->width * (uint64_t)sps->height;
        if (coded_px > cropped_px * 4u + 4194304u) {
            st = FC_ERR_INVALID_FORMAT;
            goto done;
        }
    }
    {
        size_t y_count = 0;
        size_t c_count = 0;
        size_t luma_nnz_count = 0;
        size_t chroma_nnz_count = 0;
        size_t mb_count = 0;
        if (fc_checked_mul_size((size_t)ctx.coded_w, (size_t)ctx.coded_h, &y_count) != FC_OK ||
            fc_checked_mul_size((size_t)(ctx.coded_w / 2u), (size_t)(ctx.coded_h / 2u),
                                &c_count) != FC_OK ||
            fc_checked_mul_size((size_t)ctx.mb_w * 4u, (size_t)ctx.mb_h * 4u,
                                &luma_nnz_count) != FC_OK ||
            fc_checked_mul_size((size_t)ctx.mb_w * 2u, (size_t)ctx.mb_h * 2u,
                                &chroma_nnz_count) != FC_OK ||
            fc_checked_mul_size((size_t)ctx.mb_w, (size_t)ctx.mb_h, &mb_count) != FC_OK) {
            st = FC_ERR_OVERFLOW;
            goto done;
        }
        ctx.plane_y = (uint8_t *)fc_mem_calloc(NULL, y_count, 1u);
        ctx.plane_cb = (uint8_t *)fc_mem_calloc(NULL, c_count, 1u);
        ctx.plane_cr = (uint8_t *)fc_mem_calloc(NULL, c_count, 1u);
        ctx.nnz_luma = (uint8_t *)fc_mem_calloc(NULL, luma_nnz_count, 1u);
        ctx.nnz_cb = (uint8_t *)fc_mem_calloc(NULL, chroma_nnz_count, 1u);
        ctx.nnz_cr = (uint8_t *)fc_mem_calloc(NULL, chroma_nnz_count, 1u);
        ctx.mode4 = (uint8_t *)fc_mem_calloc(NULL, luma_nnz_count, 1u);
        ctx.mb_kind = (uint8_t *)fc_mem_calloc(NULL, mb_count, 1u);
        ctx.mb_slice = (int16_t *)fc_mem_calloc(NULL, mb_count, sizeof(int16_t));
        ctx.mb_cbp_packed = (uint16_t *)fc_mem_calloc(NULL, mb_count, sizeof(uint16_t));
        ctx.mb_chroma_pred = (uint8_t *)fc_mem_calloc(NULL, mb_count, 1u);
        ctx.mb_qp = (uint8_t *)fc_mem_calloc(NULL, mb_count, 1u);
    }
    if (ctx.plane_y == NULL || ctx.plane_cb == NULL || ctx.plane_cr == NULL ||
        ctx.nnz_luma == NULL || ctx.nnz_cb == NULL || ctx.nnz_cr == NULL ||
        ctx.mode4 == NULL || ctx.mb_kind == NULL || ctx.mb_slice == NULL ||
        ctx.mb_cbp_packed == NULL || ctx.mb_chroma_pred == NULL ||
        ctx.mb_qp == NULL) {
        st = FC_ERR_OOM;
        goto done;
    }
    {
        size_t k;
        size_t total_mb = (size_t)ctx.mb_w * ctx.mb_h;
        for (k = 0u; k < total_mb; k++) {
            ctx.mb_slice[k] = -1;
        }
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(ctx.plane_y, 128, (size_t)ctx.coded_w * ctx.coded_h);
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(ctx.plane_cb, 128,
               (size_t)(ctx.coded_w / 2u) * (ctx.coded_h / 2u));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(ctx.plane_cr, 128,
               (size_t)(ctx.coded_w / 2u) * (ctx.coded_h / 2u));
        /* start with DC intra modes everywhere (correct fallback
         * for I_16x16 / I_PCM neighbours as well) */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(ctx.mode4, 2, (size_t)ctx.mb_w * 4u * ctx.mb_h * 4u);
    }

    for (i = 0u; i < slice_count && st == FC_OK; i++) {
        int first_mb = slices[i].first_mb;
        int end_mb = (i + 1u < slice_count)
                         ? slices[i + 1u].first_mb
                         : (int)(ctx.mb_w * ctx.mb_h);
        int addr;

        ctx.pps = slices[i].pps;
        ctx.sps = slices[i].sps;
        ctx.slice_idx = (int)i;
        ctx.cur_qp = slices[i].qp;
        ctx.db_idc = slices[i].deblocking_idc;
        ctx.db_alpha_off = slices[i].deblock_alpha;
        ctx.db_beta_off = slices[i].deblock_beta;
        if (slices[i].pps->entropy_coding_mode != 0) {
            ctx.last_qp_delta_nonzero = 0;
            ctx.cabac.error = 0;
            ctx.cabac.br = &slices[i].br;
            fc_h264_cabac_init_contexts(&ctx.cabac, slices[i].qp);
            slices[i].br.bitpos =
                (slices[i].br.bitpos + 7u) & ~(size_t)7u;
            fc_h264_cabac_init_engine(&ctx.cabac);
            if (ctx.cabac.error != 0) {
                st = FC_ERR_TRUNCATED;
            }
        }
        for (addr = first_mb; addr < end_mb && st == FC_OK; addr++) {
            int mb_x = addr % (int)ctx.mb_w;
            int mb_y = addr / (int)ctx.mb_w;
            fc_br_t br = slices[i].br;

            st = fc_h264_decode_mb(&ctx, &br, mb_x, mb_y, addr);
            if (st == FC_OK && slices[i].pps->entropy_coding_mode != 0) {
                int term = fc_h264_cabac_terminate(&ctx.cabac);
                if (ctx.cabac.error != 0) {
                    st = FC_ERR_TRUNCATED;
                } else if ((term != 0) != (addr == end_mb - 1)) {
                    st = FC_ERR_INVALID_FORMAT;
                }
            }
            slices[i].br = br;
            if (st != FC_OK) {
                break;
            }
        }
        if (st != FC_OK) {
            break;
        }
    }
    if (st != FC_OK) {
        goto done;
    }

    /* Deblocking runs after the whole picture is reconstructed (spec
     * 8.7), in macroblock raster order, so intra prediction above used
     * unfiltered samples. Filter offsets are those of the slice that
     * contains the q-side (current) macroblock. */
    {
        size_t total_mb = (size_t)ctx.mb_w * ctx.mb_h;
        size_t addr;
        for (addr = 0u; addr < total_mb; addr++) {
            int si = (int)ctx.mb_slice[addr];
            if (si < 0 || (size_t)si >= slice_count) {
                st = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            ctx.slice_idx = si;
            ctx.pps = slices[si].pps;
            ctx.db_idc = slices[si].deblocking_idc;
            ctx.db_alpha_off = slices[si].deblock_alpha;
            ctx.db_beta_off = slices[si].deblock_beta;
            fc_h264_deblock_mb(&ctx, (int)(addr % ctx.mb_w),
                               (int)(addr / ctx.mb_w));
        }
    }

    st = fc_image_create(sps->width, sps->height, FC_PIXFMT_RGB24, &image);
    if (st != FC_OK) {
        goto done;
    }
    {
        int limited = sps->full_range != 1;
        int is709 = sps->matrix_coeffs == 1;
        uint32_t x;
        uint32_t y;
        uint32_t cw = ctx.coded_w / 2u;

        for (y = 0u; y < image->height; y++) {
            uint32_t sy = sps->crop_top + y;
            uint8_t *row = image->data + (size_t)y * image->stride;
            for (x = 0u; x < image->width; x++) {
                uint32_t sx = sps->crop_left + x;
                int yv = (int)ctx.plane_y[(size_t)sy * ctx.coded_w + sx];
                int cb = (int)ctx.plane_cb[(size_t)(sy / 2u) * cw +
                                           (sx / 2u)];
                int cr = (int)ctx.plane_cr[(size_t)(sy / 2u) * cw +
                                           (sx / 2u)];
                row[x * 3u + 0u] =
                    fc_h264_yuv_to_rgb_channel(yv, cb, cr, 0, limited, is709);
                row[x * 3u + 1u] =
                    fc_h264_yuv_to_rgb_channel(yv, cb, cr, 1, limited, is709);
                row[x * 3u + 2u] =
                    fc_h264_yuv_to_rgb_channel(yv, cb, cr, 2, limited, is709);
            }
        }
    }
    *out = image;
    image = NULL;

done:
    if (image != NULL) {
        fc_image_destroy(image);
    }
    fc_mem_free(NULL, ctx.plane_y);
    fc_mem_free(NULL, ctx.plane_cb);
    fc_mem_free(NULL, ctx.plane_cr);
    fc_mem_free(NULL, ctx.nnz_luma);
    fc_mem_free(NULL, ctx.nnz_cb);
    fc_mem_free(NULL, ctx.nnz_cr);
    fc_mem_free(NULL, ctx.mode4);
    fc_mem_free(NULL, ctx.mb_kind);
    fc_mem_free(NULL, ctx.mb_slice);
    fc_mem_free(NULL, ctx.mb_cbp_packed);
    fc_mem_free(NULL, ctx.mb_chroma_pred);
    fc_mem_free(NULL, ctx.mb_qp);
    fc_h264_free_slices(slices, slice_count);
    fc_param_sets_free(&sets);
    fc_nal_list_free(&list);
    return st;
}

