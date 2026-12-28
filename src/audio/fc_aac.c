#include "framecore/fc_aac.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include <stdint.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"

/*
 * Clean-room ADTS AAC LC decoder, written from the ISO/IEC 14496-3 syntax
 * structure (raw_data_block / individual_channel_stream / section_data /
 * scale_factor_data / spectral_data / pulse / TNS syntax) and the standard
 * MDCT filterbank with overlap-add. Supported subset (see fc_aac.h):
 * ADTS, AAC LC profile, channel configurations 1 (SCE mono) and 2 (CPE
 * stereo), S16 output. SBR/PS, LATM, LTP/prediction, SSR gain control and
 * PCE/CCE/LFE elements are unsupported (clean FC_ERR_UNSUPPORTED);
 * MS/IS/PNS, pulse, inverse TNS, and long/short window switching are
 * implemented. The ADTS CRC (protection_absent == 0) is skipped, not
 * verified.
 */

#define FC_AAC_MAX_SFB 51
#define FC_AAC_MAX_GROUPS 8
#define FC_AAC_FRAME 1024
#define FC_AAC_SHORT_FRAME 128
#define FC_AAC_TNS_MAX_WIN 8
#define FC_AAC_TNS_MAX_FILT 3
#define FC_AAC_TNS_MAX_ORDER 12
#define FC_AAC_HUFF_LUT_BITS 10
#define FC_AAC_HUFF_LUT_SIZE (1 << FC_AAC_HUFF_LUT_BITS)
#define FC_AAC_POW43_SIZE 8192

/* ------------------------------------------------------------------ */
/* Bit reader                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bitpos;
    int err; /* sticky: set on overrun */
} fc_aac_bits_t;

static void fc_aac_bits_init(fc_aac_bits_t *br, const uint8_t *data, size_t len)
{
    br->data = data;
    br->len = len;
    br->bitpos = 0;
    br->err = 0;
}

static uint32_t fc_aac_getbits(fc_aac_bits_t *br, int n)
{
    uint32_t v = 0;
    if (n <= 0) {
        return 0;
    }
    if (br->err) {
        return 0;
    }
    if (br->bitpos + (size_t)n > br->len * 8u) {
        br->err = 1;
        return 0;
    }
    /* Whole-byte-chunk extraction under the same upfront overrun check:
     * same returned value and same final bitpos as the per-bit loop. */
    {
        size_t p = br->bitpos;
        int rem = n;
        while (rem > 0) {
            int off = (int)(p & 7u);
            int take = 8 - off;
            uint32_t chunk;
            if (take > rem) {
                take = rem;
            }
            chunk = (uint32_t)((br->data[p >> 3u] >> (8 - off - take)) & ((1u << take) - 1u));
            v = (v << take) | chunk;
            p += (size_t)take;
            rem -= take;
        }
        br->bitpos = p;
    }
    return v;
}

/* Peek the next FC_AAC_HUFF_LUT_BITS bits without advancing bitpos or
 * setting err. Bits at or past the end peek as zero; the caller commits
 * a peeked codeword only when its length fits in the remaining real
 * bits, so padding bits can never manufacture a codeword the stream
 * does not contain. */
static uint32_t fc_aac_peek_lut(const fc_aac_bits_t *br)
{
    uint32_t v = 0;
    int i = 0;
    size_t total = br->len * 8u;
    for (i = 0; i < FC_AAC_HUFF_LUT_BITS; i++) {
        size_t bp = br->bitpos + (size_t)i;
        uint32_t bit = 0;
        if (bp < total) {
            bit = ((uint32_t)br->data[bp >> 3u] >> (7u - (bp & 7u))) & 1u;
        }
        v = (v << 1) | bit;
    }
    return v;
}

static void fc_aac_align_byte(fc_aac_bits_t *br)
{
    size_t rem = br->bitpos & 7u;
    if (rem != 0u) {
        (void)fc_aac_getbits(br, (int)(8u - rem));
    }
}

/* ------------------------------------------------------------------ */
/* Tables (normative constants, inserted)                              */
/* ------------------------------------------------------------------ */

/* Spectral/scalefactor Huffman codebooks and scalefactor-band tables.
 * These are normative constants from ISO/IEC 14496-3 (Tables 4.95/4.A.x
 * and 4.107-4.124); decoder logic in this file is original. */
static const uint32_t fc_aac_rates[13] = {96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
static const uint16_t fc_aac_swb1024_96[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64,
    72, 80, 88, 96, 108, 120, 132, 144, 156, 172, 188, 212, 240, 276, 320, 384,
    448, 512, 576, 640, 704, 768, 832, 896, 960, 1024
};
static const uint16_t fc_aac_swb1024_64[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64,
    72, 80, 88, 100, 112, 124, 140, 156, 172, 192, 216, 240, 268, 304, 344, 384,
    424, 464, 504, 544, 584, 624, 664, 704, 744, 784, 824, 864, 904, 944, 984, 1024
};
static const uint16_t fc_aac_swb1024_48[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80,
    88, 96, 108, 120, 132, 144, 160, 176, 196, 216, 240, 264, 292, 320, 352, 384,
    416, 448, 480, 512, 544, 576, 608, 640, 672, 704, 736, 768, 800, 832, 864, 896,
    928, 1024
};
static const uint16_t fc_aac_swb1024_32[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80,
    88, 96, 108, 120, 132, 144, 160, 176, 196, 216, 240, 264, 292, 320, 352, 384,
    416, 448, 480, 512, 544, 576, 608, 640, 672, 704, 736, 768, 800, 832, 864, 896,
    928, 960, 992, 1024
};
static const uint16_t fc_aac_swb1024_24[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 52, 60, 68, 76,
    84, 92, 100, 108, 116, 124, 136, 148, 160, 172, 188, 204, 220, 240, 260, 284,
    308, 336, 364, 396, 432, 468, 508, 552, 600, 652, 704, 768, 832, 896, 960, 1024
};
static const uint16_t fc_aac_swb1024_16[] = {
    0, 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 100, 112, 124, 136,
    148, 160, 172, 184, 196, 212, 228, 244, 260, 280, 300, 320, 344, 368, 396, 424,
    456, 492, 532, 572, 616, 664, 716, 772, 832, 896, 960, 1024
};
static const uint16_t fc_aac_swb1024_8[] = {
    0, 12, 24, 36, 48, 60, 72, 84, 96, 108, 120, 132, 144, 156, 172, 188,
    204, 220, 236, 252, 268, 288, 308, 328, 348, 372, 396, 420, 448, 476, 508, 544,
    580, 620, 664, 712, 764, 820, 880, 944, 1024
};
static const uint16_t fc_aac_swb128_96[] = {
    0, 4, 8, 12, 16, 20, 24, 32, 40, 48, 64, 92, 128
};
static const uint16_t fc_aac_swb128_48[] = {
    0, 4, 8, 12, 16, 20, 28, 36, 44, 56, 68, 80, 96, 112, 128
};
static const uint16_t fc_aac_swb128_24[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 64, 76, 92, 108, 128
};
static const uint16_t fc_aac_swb128_16[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 32, 40, 48, 60, 72, 88, 108, 128
};
static const uint16_t fc_aac_swb128_8[] = {
    0, 4, 8, 12, 16, 20, 24, 28, 36, 44, 52, 60, 72, 88, 108, 128
};
static const uint16_t *const fc_aac_swb1024_tab[13] = {fc_aac_swb1024_96,fc_aac_swb1024_96,fc_aac_swb1024_64,fc_aac_swb1024_48,fc_aac_swb1024_48,fc_aac_swb1024_32,fc_aac_swb1024_24,fc_aac_swb1024_24,fc_aac_swb1024_16,fc_aac_swb1024_16,fc_aac_swb1024_16,fc_aac_swb1024_8,fc_aac_swb1024_8};
static const uint16_t *const fc_aac_swb128_tab[13] = {fc_aac_swb128_96,fc_aac_swb128_96,fc_aac_swb128_96,fc_aac_swb128_48,fc_aac_swb128_48,fc_aac_swb128_48,fc_aac_swb128_24,fc_aac_swb128_24,fc_aac_swb128_16,fc_aac_swb128_16,fc_aac_swb128_16,fc_aac_swb128_8,fc_aac_swb128_8};
/* TNS reflection coefficients (normative sin-quantisation tables indexed
 * by the coded coefficient value; suffix is compress_coef_res, with
 * coef_bits = (coef_res ? 4 : 3) - compress). */
static const double fc_aac_tns_rq_0_3[8] = {
    0.0, 0.43388373, 0.78183150, 0.97492790, -0.98480773, -0.86602539, -0.64278758, -0.34202015};
static const double fc_aac_tns_rq_0_4[16] = {
    0.0, 0.20791170, 0.40673664, 0.58778524, 0.74314481, 0.86602539, 0.95105654, 0.99452192,
    -0.99573416, -0.96182561, -0.89516330, -0.79801720, -0.67369562, -0.52643216, -0.36124167,
    -0.18374951};
static const double fc_aac_tns_rq_1_3[4] = {0.0, 0.43388373, -0.64278758, -0.34202015};
static const double fc_aac_tns_rq_1_4[8] = {
    0.0, 0.20791170, 0.40673664, 0.58778524, -0.67369562, -0.52643216, -0.36124167, -0.18374951};
/* Max scalefactor bands TNS may operate on, per sample-rate index. */
static const uint8_t fc_aac_tns_max_bands_1024[13] = {31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39};
static const uint8_t fc_aac_tns_max_bands_128[13] = {9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14};
static const uint32_t fc_aac_sf_codes[121] = {
    262120, 262118, 262119, 262117, 524277, 524273, 524269, 524278,
    524270, 524271, 524272, 524284, 524285, 524287, 524286, 524279,
    524280, 524283, 524281, 262116, 524282, 262115, 131055, 131056,
    65525, 131054, 65522, 65523, 65524, 65521, 32758, 32759,
    16377, 16373, 16375, 16371, 16374, 16370, 8183, 8181,
    4089, 4087, 4086, 2041, 4084, 2040, 1017, 1015,
    1013, 504, 503, 250, 248, 246, 121, 58,
    56, 26, 11, 4, 0, 10, 12, 27,
    57, 59, 120, 122, 247, 249, 502, 505,
    1012, 1014, 1016, 2037, 2036, 2038, 2039, 4085,
    4088, 8180, 8182, 8184, 16376, 16372, 65520, 32756,
    65526, 32757, 262114, 524249, 524250, 524251, 524252, 524253,
    524254, 524248, 524242, 524243, 524244, 524245, 524246, 524274,
    524255, 524263, 524264, 524265, 524266, 524267, 524262, 524256,
    524257, 524258, 524259, 524260, 524261, 524247, 524268, 524276,
    524275
};
static const uint8_t fc_aac_sf_lens[121] = {
    18, 18, 18, 18, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
    19, 19, 19, 18, 19, 18, 17, 17, 16, 17, 16, 16, 16, 16, 15, 15,
    14, 14, 14, 14, 14, 14, 13, 13, 12, 12, 12, 11, 12, 11, 10, 10,
    10, 9, 9, 8, 8, 8, 7, 6, 6, 5, 4, 3, 1, 4, 4, 5,
    6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 10, 11, 11, 11, 11, 12,
    12, 13, 13, 13, 14, 14, 16, 15, 16, 15, 18, 19, 19, 19, 19, 19,
    19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19, 19,
    19, 19, 19, 19, 19, 19, 19, 19, 19
};
static const uint32_t fc_aac_cb1_codes[] = {
    2040, 497, 2045, 1013, 104, 1008, 2039, 492,
    2037, 1009, 114, 1012, 116, 17, 118, 491,
    108, 1014, 2044, 481, 2033, 496, 97, 502,
    2034, 490, 2043, 498, 105, 493, 119, 23,
    111, 486, 100, 485, 103, 21, 98, 18,
    0, 20, 101, 22, 109, 489, 99, 484,
    107, 19, 113, 483, 112, 499, 2046, 487,
    2035, 495, 96, 494, 2032, 482, 2042, 1011,
    106, 488, 117, 16, 115, 500, 110, 1015,
    2038, 480, 2041, 1010, 102, 501, 2047, 503,
    2036
};
static const uint8_t fc_aac_cb1_lens[] = {
    11, 9, 11, 10, 7, 10, 11, 9, 11, 10, 7, 10, 7, 5, 7, 9,
    7, 10, 11, 9, 11, 9, 7, 9, 11, 9, 11, 9, 7, 9, 7, 5,
    7, 9, 7, 9, 7, 5, 7, 5, 1, 5, 7, 5, 7, 9, 7, 9,
    7, 5, 7, 9, 7, 9, 11, 9, 11, 9, 7, 9, 11, 9, 11, 10,
    7, 9, 7, 5, 7, 9, 7, 10, 11, 9, 11, 10, 7, 9, 11, 9,
    11
};
static const uint32_t fc_aac_cb2_codes[] = {
    499, 111, 509, 235, 35, 234, 503, 232,
    506, 242, 45, 112, 32, 6, 43, 110,
    40, 233, 505, 102, 248, 231, 27, 241,
    500, 107, 501, 236, 42, 108, 44, 10,
    39, 103, 26, 245, 36, 8, 31, 9,
    0, 7, 29, 11, 48, 239, 28, 100,
    30, 12, 41, 243, 47, 240, 508, 113,
    498, 244, 33, 230, 247, 104, 504, 238,
    34, 101, 49, 2, 38, 237, 37, 106,
    507, 114, 510, 105, 46, 246, 511, 109,
    502
};
static const uint8_t fc_aac_cb2_lens[] = {
    9, 7, 9, 8, 6, 8, 9, 8, 9, 8, 6, 7, 6, 5, 6, 7,
    6, 8, 9, 7, 8, 8, 6, 8, 9, 7, 9, 8, 6, 7, 6, 5,
    6, 7, 6, 8, 6, 5, 6, 5, 3, 5, 6, 5, 6, 8, 6, 7,
    6, 5, 6, 8, 6, 8, 9, 7, 9, 8, 6, 8, 8, 7, 9, 8,
    6, 7, 6, 4, 6, 8, 6, 7, 9, 7, 9, 7, 6, 8, 9, 7,
    9
};
static const uint32_t fc_aac_cb3_codes[] = {
    0, 9, 239, 11, 25, 240, 491, 486,
    1010, 10, 53, 495, 52, 55, 489, 493,
    487, 1011, 494, 1005, 8186, 492, 498, 2041,
    2040, 1016, 4088, 8, 56, 1014, 54, 117,
    1009, 1003, 1004, 4084, 24, 118, 2036, 57,
    116, 1007, 499, 500, 2038, 488, 1002, 8188,
    242, 497, 4091, 1013, 2035, 4092, 238, 1015,
    32766, 496, 2037, 32765, 8187, 16378, 65535, 241,
    1008, 16380, 490, 1006, 16379, 4086, 4090, 32764,
    2034, 4085, 65534, 1012, 2039, 32763, 4087, 4089,
    32762
};
static const uint8_t fc_aac_cb3_lens[] = {
    1, 4, 8, 4, 5, 8, 9, 9, 10, 4, 6, 9, 6, 6, 9, 9,
    9, 10, 9, 10, 13, 9, 9, 11, 11, 10, 12, 4, 6, 10, 6, 7,
    10, 10, 10, 12, 5, 7, 11, 6, 7, 10, 9, 9, 11, 9, 10, 13,
    8, 9, 12, 10, 11, 12, 8, 10, 15, 9, 11, 15, 13, 14, 16, 8,
    10, 14, 9, 10, 14, 12, 12, 15, 11, 12, 16, 10, 11, 15, 12, 12,
    15
};
static const uint32_t fc_aac_cb4_codes[] = {
    7, 22, 246, 24, 8, 239, 495, 243,
    2040, 25, 23, 237, 21, 1, 226, 240,
    112, 1008, 494, 241, 2042, 238, 228, 1010,
    2038, 1007, 2045, 5, 20, 242, 9, 4,
    229, 244, 232, 1012, 6, 2, 231, 3,
    0, 107, 227, 105, 499, 235, 230, 1014,
    110, 106, 500, 1004, 496, 1017, 245, 236,
    2043, 234, 111, 1015, 2041, 1011, 4095, 233,
    109, 1016, 108, 104, 501, 1006, 498, 2036,
    2039, 1009, 4094, 1005, 497, 2037, 2046, 1013,
    2044
};
static const uint8_t fc_aac_cb4_lens[] = {
    4, 5, 8, 5, 4, 8, 9, 8, 11, 5, 5, 8, 5, 4, 8, 8,
    7, 10, 9, 8, 11, 8, 8, 10, 11, 10, 11, 4, 5, 8, 4, 4,
    8, 8, 8, 10, 4, 4, 8, 4, 4, 7, 8, 7, 9, 8, 8, 10,
    7, 7, 9, 10, 9, 10, 8, 8, 11, 8, 7, 10, 11, 10, 12, 8,
    7, 10, 7, 7, 9, 10, 9, 11, 11, 10, 12, 10, 9, 11, 11, 10,
    11
};
static const uint32_t fc_aac_cb5_codes[] = {
    8191, 4087, 2036, 2024, 1009, 2030, 2041, 4088,
    8189, 4093, 2033, 1000, 488, 240, 492, 1006,
    2034, 4090, 4084, 1007, 498, 232, 112, 236,
    496, 1002, 2035, 2027, 491, 234, 26, 8,
    25, 238, 495, 2029, 1008, 242, 115, 11,
    0, 10, 113, 243, 2025, 2031, 494, 239,
    24, 9, 27, 235, 489, 2028, 2038, 1003,
    499, 237, 114, 233, 497, 1005, 2039, 4086,
    2032, 1001, 493, 241, 490, 1004, 2040, 4089,
    8188, 4092, 4085, 2026, 1011, 1010, 2037, 4091,
    8190
};
static const uint8_t fc_aac_cb5_lens[] = {
    13, 12, 11, 11, 10, 11, 11, 12, 13, 12, 11, 10, 9, 8, 9, 10,
    11, 12, 12, 10, 9, 8, 7, 8, 9, 10, 11, 11, 9, 8, 5, 4,
    5, 8, 9, 11, 10, 8, 7, 4, 1, 4, 7, 8, 11, 11, 9, 8,
    5, 4, 5, 8, 9, 11, 11, 10, 9, 8, 7, 8, 9, 10, 11, 12,
    11, 10, 9, 8, 9, 10, 11, 12, 13, 12, 12, 11, 10, 10, 11, 12,
    13
};
static const uint32_t fc_aac_cb6_codes[] = {
    2046, 1021, 497, 491, 500, 490, 496, 1020,
    2045, 1014, 485, 234, 108, 113, 104, 240,
    486, 1015, 499, 239, 50, 39, 40, 38,
    49, 235, 503, 488, 111, 46, 8, 4,
    6, 41, 107, 494, 495, 114, 45, 2,
    0, 3, 47, 115, 506, 487, 110, 43,
    7, 1, 5, 44, 109, 492, 505, 238,
    48, 36, 42, 37, 51, 236, 498, 1016,
    484, 237, 106, 112, 105, 116, 241, 1018,
    2047, 1017, 502, 493, 504, 489, 501, 1019,
    2044
};
static const uint8_t fc_aac_cb6_lens[] = {
    11, 10, 9, 9, 9, 9, 9, 10, 11, 10, 9, 8, 7, 7, 7, 8,
    9, 10, 9, 8, 6, 6, 6, 6, 6, 8, 9, 9, 7, 6, 4, 4,
    4, 6, 7, 9, 9, 7, 6, 4, 4, 4, 6, 7, 9, 9, 7, 6,
    4, 4, 4, 6, 7, 9, 9, 8, 6, 6, 6, 6, 6, 8, 9, 10,
    9, 8, 7, 7, 7, 7, 8, 10, 11, 10, 9, 9, 9, 9, 9, 10,
    11
};
static const uint32_t fc_aac_cb7_codes[] = {
    0, 5, 55, 116, 242, 491, 1005, 2039,
    4, 12, 53, 113, 236, 238, 494, 501,
    54, 52, 114, 234, 241, 489, 499, 1013,
    115, 112, 235, 240, 497, 496, 1004, 1018,
    243, 237, 488, 495, 1007, 1009, 1017, 2043,
    493, 239, 490, 498, 1011, 1016, 2041, 2044,
    1006, 492, 500, 1012, 1015, 2040, 4093, 4094,
    2038, 1008, 1010, 1014, 2042, 2045, 4092, 4095
};
static const uint8_t fc_aac_cb7_lens[] = {
    1, 3, 6, 7, 8, 9, 10, 11, 3, 4, 6, 7, 8, 8, 9, 9,
    6, 6, 7, 8, 8, 9, 9, 10, 7, 7, 8, 8, 9, 9, 10, 10,
    8, 8, 9, 9, 10, 10, 10, 11, 9, 8, 9, 9, 10, 10, 11, 11,
    10, 9, 9, 10, 10, 11, 12, 12, 11, 10, 10, 10, 11, 11, 12, 12
};
static const uint32_t fc_aac_cb8_codes[] = {
    14, 5, 16, 48, 111, 241, 506, 1022,
    3, 0, 4, 18, 44, 106, 117, 248,
    15, 2, 6, 20, 46, 105, 114, 245,
    47, 17, 19, 42, 50, 108, 236, 250,
    113, 43, 45, 49, 109, 112, 242, 505,
    239, 104, 51, 107, 110, 238, 249, 1020,
    504, 116, 115, 237, 240, 246, 502, 509,
    1021, 243, 244, 247, 503, 507, 508, 1023
};
static const uint8_t fc_aac_cb8_lens[] = {
    5, 4, 5, 6, 7, 8, 9, 10, 4, 3, 4, 5, 6, 7, 7, 8,
    5, 4, 4, 5, 6, 7, 7, 8, 6, 5, 5, 6, 6, 7, 8, 8,
    7, 6, 6, 6, 7, 7, 8, 9, 8, 7, 6, 7, 7, 8, 8, 10,
    9, 7, 7, 8, 8, 8, 9, 9, 10, 8, 8, 8, 9, 9, 9, 10
};
static const uint32_t fc_aac_cb9_codes[] = {
    0, 5, 55, 231, 478, 974, 985, 1992,
    1997, 4040, 4061, 8164, 8172, 4, 12, 53,
    114, 234, 237, 482, 977, 979, 992, 2008,
    4047, 4053, 54, 52, 113, 232, 236, 481,
    975, 989, 987, 2000, 4039, 4052, 4068, 230,
    112, 233, 477, 483, 978, 988, 1996, 1994,
    2014, 4056, 4074, 8155, 479, 235, 476, 486,
    981, 990, 1995, 2013, 2012, 4045, 4066, 4071,
    8161, 976, 480, 484, 982, 1989, 2001, 2011,
    4050, 2016, 4057, 4075, 8163, 8169, 1988, 485,
    983, 1990, 1999, 2010, 4043, 4058, 4067, 4073,
    8166, 8179, 8183, 2003, 984, 993, 2004, 2009,
    4051, 4062, 8157, 8153, 8162, 8170, 8177, 8182,
    2002, 980, 986, 1991, 2007, 2018, 4046, 4059,
    8152, 8174, 16368, 8180, 16370, 2017, 991, 1993,
    2006, 4042, 4048, 4069, 4070, 8171, 8175, 16371,
    16372, 16373, 4064, 1998, 2005, 4038, 4049, 4065,
    8160, 8168, 8176, 16369, 16376, 16374, 32764, 4072,
    2015, 4041, 4055, 4060, 8156, 8159, 8173, 8181,
    16377, 16379, 32765, 32766, 8167, 4044, 4054, 4063,
    8158, 8154, 8165, 8178, 16378, 16375, 16380, 16381,
    32767
};
static const uint8_t fc_aac_cb9_lens[] = {
    1, 3, 6, 8, 9, 10, 10, 11, 11, 12, 12, 13, 13, 3, 4, 6,
    7, 8, 8, 9, 10, 10, 10, 11, 12, 12, 6, 6, 7, 8, 8, 9,
    10, 10, 10, 11, 12, 12, 12, 8, 7, 8, 9, 9, 10, 10, 11, 11,
    11, 12, 12, 13, 9, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 12,
    13, 10, 9, 9, 10, 11, 11, 11, 12, 11, 12, 12, 13, 13, 11, 9,
    10, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 11, 10, 10, 11, 11,
    12, 12, 13, 13, 13, 13, 13, 13, 11, 10, 10, 11, 11, 11, 12, 12,
    13, 13, 14, 13, 14, 11, 10, 11, 11, 12, 12, 12, 12, 13, 13, 14,
    14, 14, 12, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 12,
    11, 12, 12, 12, 13, 13, 13, 13, 14, 14, 15, 15, 13, 12, 12, 12,
    13, 13, 13, 13, 14, 14, 14, 14, 15
};
static const uint32_t fc_aac_cb10_codes[] = {
    34, 8, 29, 38, 95, 211, 463, 976,
    983, 1005, 2032, 2038, 4093, 7, 0, 1,
    9, 32, 84, 96, 213, 220, 468, 973,
    990, 2023, 28, 2, 6, 12, 30, 40,
    91, 205, 217, 462, 476, 985, 1009, 37,
    11, 10, 13, 36, 87, 97, 204, 221,
    460, 478, 979, 999, 93, 33, 31, 35,
    39, 89, 100, 216, 223, 466, 482, 989,
    1006, 209, 85, 41, 86, 88, 98, 206,
    224, 226, 474, 980, 995, 2027, 457, 94,
    90, 92, 99, 202, 218, 455, 458, 480,
    987, 1000, 2028, 483, 210, 203, 208, 215,
    219, 454, 469, 472, 970, 986, 2026, 2033,
    481, 212, 207, 214, 222, 225, 464, 470,
    977, 981, 1010, 2030, 2043, 1001, 461, 456,
    459, 465, 471, 479, 975, 992, 1007, 2022,
    2040, 4090, 1003, 477, 467, 473, 475, 978,
    972, 988, 1002, 2029, 2035, 2041, 4089, 2034,
    974, 484, 971, 984, 982, 994, 997, 2024,
    2036, 2037, 2039, 4091, 2042, 1004, 991, 993,
    996, 998, 1008, 2025, 2031, 4088, 4094, 4092,
    4095
};
static const uint8_t fc_aac_cb10_lens[] = {
    6, 5, 6, 6, 7, 8, 9, 10, 10, 10, 11, 11, 12, 5, 4, 4,
    5, 6, 7, 7, 8, 8, 9, 10, 10, 11, 6, 4, 5, 5, 6, 6,
    7, 8, 8, 9, 9, 10, 10, 6, 5, 5, 5, 6, 7, 7, 8, 8,
    9, 9, 10, 10, 7, 6, 6, 6, 6, 7, 7, 8, 8, 9, 9, 10,
    10, 8, 7, 6, 7, 7, 7, 8, 8, 8, 9, 10, 10, 11, 9, 7,
    7, 7, 7, 8, 8, 9, 9, 9, 10, 10, 11, 9, 8, 8, 8, 8,
    8, 9, 9, 9, 10, 10, 11, 11, 9, 8, 8, 8, 8, 8, 9, 9,
    10, 10, 10, 11, 11, 10, 9, 9, 9, 9, 9, 9, 10, 10, 10, 11,
    11, 12, 10, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 12, 11,
    10, 9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 12, 11, 10, 10, 10,
    10, 10, 10, 11, 11, 12, 12, 12, 12
};
static const uint32_t fc_aac_cb11_codes[] = {
    0, 6, 25, 61, 156, 198, 423, 912,
    962, 991, 2022, 2035, 4091, 2028, 4090, 4094,
    910, 5, 1, 8, 20, 55, 66, 146,
    175, 401, 421, 437, 926, 960, 930, 973,
    2006, 174, 23, 7, 9, 24, 57, 64,
    142, 163, 184, 409, 428, 449, 945, 918,
    958, 970, 157, 60, 21, 22, 26, 59,
    68, 145, 165, 190, 406, 430, 441, 929,
    913, 933, 981, 148, 154, 54, 56, 58,
    65, 140, 155, 176, 195, 414, 427, 444,
    927, 911, 937, 975, 147, 191, 62, 63,
    67, 69, 158, 167, 185, 404, 418, 442,
    451, 934, 935, 955, 980, 159, 416, 143,
    141, 144, 152, 166, 182, 196, 415, 431,
    447, 921, 959, 948, 969, 999, 168, 438,
    171, 164, 170, 178, 194, 197, 408, 420,
    440, 908, 932, 964, 966, 989, 1000, 173,
    943, 402, 189, 188, 398, 407, 410, 419,
    433, 909, 920, 951, 979, 977, 987, 2013,
    180, 990, 425, 411, 412, 417, 426, 429,
    435, 907, 946, 952, 974, 993, 992, 2002,
    2021, 183, 2019, 443, 424, 422, 432, 434,
    439, 923, 922, 954, 949, 982, 2007, 996,
    2008, 2026, 186, 2024, 928, 445, 436, 906,
    452, 914, 938, 944, 956, 983, 2004, 2012,
    2011, 2005, 2032, 193, 2043, 968, 931, 917,
    925, 940, 942, 965, 984, 994, 998, 2020,
    2023, 2016, 2025, 2039, 400, 2034, 915, 446,
    448, 916, 919, 941, 963, 961, 978, 2010,
    2009, 2015, 2027, 2036, 2042, 405, 2040, 957,
    924, 939, 936, 947, 953, 976, 995, 997,
    2018, 2014, 2029, 2033, 2041, 2044, 403, 4093,
    988, 950, 967, 972, 971, 985, 986, 2003,
    2017, 2030, 2031, 2037, 2038, 4092, 4095, 413,
    450, 181, 161, 150, 151, 149, 153, 160,
    162, 172, 169, 177, 179, 187, 192, 399,
    4
};
static const uint8_t fc_aac_cb11_lens[] = {
    4, 5, 6, 7, 8, 8, 9, 10, 10, 10, 11, 11, 12, 11, 12, 12,
    10, 5, 4, 5, 6, 7, 7, 8, 8, 9, 9, 9, 10, 10, 10, 10,
    11, 8, 6, 5, 5, 6, 7, 7, 8, 8, 8, 9, 9, 9, 10, 10,
    10, 10, 8, 7, 6, 6, 6, 7, 7, 8, 8, 8, 9, 9, 9, 10,
    10, 10, 10, 8, 8, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9,
    10, 10, 10, 10, 8, 8, 7, 7, 7, 7, 8, 8, 8, 9, 9, 9,
    9, 10, 10, 10, 10, 8, 9, 8, 8, 8, 8, 8, 8, 8, 9, 9,
    9, 10, 10, 10, 10, 10, 8, 9, 8, 8, 8, 8, 8, 8, 9, 9,
    9, 10, 10, 10, 10, 10, 10, 8, 10, 9, 8, 8, 9, 9, 9, 9,
    9, 10, 10, 10, 10, 10, 10, 11, 8, 10, 9, 9, 9, 9, 9, 9,
    9, 10, 10, 10, 10, 10, 10, 11, 11, 8, 11, 9, 9, 9, 9, 9,
    9, 10, 10, 10, 10, 10, 11, 10, 11, 11, 8, 11, 10, 9, 9, 10,
    9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 8, 11, 10, 10, 10,
    10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 9, 11, 10, 9,
    9, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 9, 11, 10,
    10, 10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 9, 12,
    10, 10, 10, 10, 10, 10, 10, 11, 11, 11, 11, 11, 11, 12, 12, 9,
    9, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 9,
    5
};
static const uint32_t *const fc_aac_book_codes[11] = {
    fc_aac_cb1_codes,
    fc_aac_cb2_codes,
    fc_aac_cb3_codes,
    fc_aac_cb4_codes,
    fc_aac_cb5_codes,
    fc_aac_cb6_codes,
    fc_aac_cb7_codes,
    fc_aac_cb8_codes,
    fc_aac_cb9_codes,
    fc_aac_cb10_codes,
    fc_aac_cb11_codes,
};
static const uint8_t *const fc_aac_book_lens[11] = {
    fc_aac_cb1_lens,
    fc_aac_cb2_lens,
    fc_aac_cb3_lens,
    fc_aac_cb4_lens,
    fc_aac_cb5_lens,
    fc_aac_cb6_lens,
    fc_aac_cb7_lens,
    fc_aac_cb8_lens,
    fc_aac_cb9_lens,
    fc_aac_cb10_lens,
    fc_aac_cb11_lens,
};


/* ------------------------------------------------------------------ */
/* Huffman tries (built lazily per decode call, freed afterwards)     */
/* ------------------------------------------------------------------ */

typedef struct {
    int16_t child[2];
    int16_t sym; /* >=0: leaf symbol; -1: internal */
} fc_aac_huff_node_t;

/* One primary-lookup entry: a codeword of len bits (1..10) decoding
 * to sym. len == 0 means "no codeword within 10 bits here" and the
 * caller falls back to the trie walk, which decides long/invalid codes
 * exactly as before. Entries are filled from the same codes/lens tables
 * the trie is built from, so a hit yields the same symbol consuming the
 * same number of bits by construction. Only the Huffman symbol index
 * is looked up; sign bits and (book 11) escape extensions are read by
 * the unchanged caller logic afterwards. */
typedef struct {
    int16_t sym;
    uint8_t len;
} fc_aac_huff_lut_entry_t;

typedef struct fc_aac_ctx {
    fc_aac_huff_node_t *sf_nodes;
    size_t sf_nnodes;
    int sf_built;
    fc_aac_huff_node_t *book_nodes[11];
    size_t book_nnodes[11];
    int book_built[11];
    fc_aac_huff_lut_entry_t sf_lut[FC_AAC_HUFF_LUT_SIZE];
    fc_aac_huff_lut_entry_t book_lut[11][FC_AAC_HUFF_LUT_SIZE];
    double pow43[FC_AAC_POW43_SIZE];
    double *cos_long;  /* 8*1024 entries */
    double *cos_short; /* 8*128 entries */
    double win_long[2][1024];  /* rising halves: [0]=sine, [1]=KBD */
    double win_short[2][128];
    uint32_t rng_r1;
    uint32_t rng_r2;
} fc_aac_ctx_t;

static fc_status_t fc_aac_huff_build(fc_aac_huff_node_t **out, size_t *out_n,
                                     const uint32_t *codes, const uint8_t *lens, size_t n)
{
    size_t total = 1;
    size_t i = 0;
    size_t nn = 1;
    fc_aac_huff_node_t *nodes = NULL;
    *out = NULL;
    *out_n = 0;
    for (i = 0; i < n; i++) {
        total += lens[i];
    }
    nodes = (fc_aac_huff_node_t *)fc_mem_calloc(NULL, total, sizeof(nodes[0]));
    if (nodes == NULL) {
        return FC_ERR_OOM;
    }
    for (i = 0; i < total; i++) {
        nodes[i].child[0] = -1;
        nodes[i].child[1] = -1;
        nodes[i].sym = -1;
    }
    for (i = 0; i < n; i++) {
        size_t node = 0;
        int j = 0;
        int len = lens[i];
        uint32_t code = codes[i];
        if (len <= 0 || len > 24) {
            fc_mem_free(NULL, nodes);
            return FC_ERR_INVALID_FORMAT;
        }
        for (j = len - 1; j >= 0; j--) {
            int bit = (int)((code >> (unsigned)j) & 1u);
            if (nodes[node].sym >= 0) {
                fc_mem_free(NULL, nodes);
                return FC_ERR_INVALID_FORMAT;
            }
            if (nodes[node].child[bit] < 0) {
                if (nn >= total) {
                    fc_mem_free(NULL, nodes);
                    return FC_ERR_INTERNAL;
                }
                nodes[node].child[bit] = (int16_t)nn++;
            }
            node = (size_t)nodes[node].child[bit];
        }
        nodes[node].sym = (int16_t)i;
    }
    *out = nodes;
    *out_n = nn;
    return FC_OK;
}

/* Fill a FC_AAC_HUFF_LUT_SIZE-entry primary LUT from codes/lens.
 * Returns 1 on success. On any table anomaly (code wider than its
 * length, or two codewords claiming one prefix -- impossible for the
 * normative prefix tables) the LUT is zeroed and 0 returned, which
 * disables the fast path; the trie walk remains the sole authority, so
 * behaviour is unchanged. */
static int fc_aac_huff_lut_build(
    fc_aac_huff_lut_entry_t lut[FC_AAC_HUFF_LUT_SIZE], const uint32_t *codes,
    const uint8_t *lens, size_t n)
{
    size_t i = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(lut, 0, sizeof(fc_aac_huff_lut_entry_t) * (size_t)FC_AAC_HUFF_LUT_SIZE);
    for (i = 0; i < n; i++) {
        int len = lens[i];
        uint32_t base = 0;
        uint32_t count = 0;
        uint32_t j = 0;
        if (len <= 0 || len > FC_AAC_HUFF_LUT_BITS) {
            continue; /* longer codewords are served by the trie walk */
        }
        if (codes[i] >= (1u << len)) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(lut, 0, sizeof(fc_aac_huff_lut_entry_t) * (size_t)FC_AAC_HUFF_LUT_SIZE);
            return 0;
        }
        base = codes[i] << (FC_AAC_HUFF_LUT_BITS - len);
        count = 1u << (FC_AAC_HUFF_LUT_BITS - len);
        for (j = 0; j < count; j++) {
            fc_aac_huff_lut_entry_t *e = &lut[base + j];
            if (e->len != 0 && (e->sym != (int16_t)i || e->len != (uint8_t)len)) {
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(lut, 0, sizeof(fc_aac_huff_lut_entry_t) * (size_t)FC_AAC_HUFF_LUT_SIZE);
                return 0;
            }
            e->sym = (int16_t)i;
            e->len = (uint8_t)len;
        }
    }
    return 1;
}

static fc_status_t fc_aac_huff_decode(fc_aac_bits_t *br, const fc_aac_huff_node_t *nodes,
                                       size_t nnodes, int maxlen, int *out_sym,
                                       const fc_aac_huff_lut_entry_t lut[FC_AAC_HUFF_LUT_SIZE])
{
    size_t node = 0;
    int steps = 0;
    (void)nnodes;
    if (lut != NULL && !br->err) {
        const fc_aac_huff_lut_entry_t *e = &lut[fc_aac_peek_lut(br)];
        size_t total = br->len * 8u;
        size_t remaining = (br->bitpos <= total) ? (total - br->bitpos) : 0u;
        if (e->len != 0 && (size_t)e->len <= remaining) {
            br->bitpos += e->len;
            *out_sym = e->sym;
            return FC_OK;
        }
        /* Long codeword, invalid prefix, or truncated stream: the trie
         * walk below consumes bits and reports errors as before. */
    }
    for (;;) {
        int bit = 0;
        if (br->err) {
            return FC_ERR_TRUNCATED;
        }
        if (nodes[node].sym >= 0) {
            *out_sym = nodes[node].sym;
            return FC_OK;
        }
        if (++steps > maxlen + 1) {
            return FC_ERR_INVALID_FORMAT;
        }
        bit = (int)fc_aac_getbits(br, 1);
        if (br->err) {
            return FC_ERR_TRUNCATED;
        }
        if (nodes[node].child[bit] < 0) {
            return FC_ERR_INVALID_FORMAT;
        }
        node = (size_t)nodes[node].child[bit];
    }
}

static fc_status_t fc_aac_ctx_book(fc_aac_ctx_t *ctx, int book,
                                   const fc_aac_huff_node_t **out_nodes)
{
    /* book: 1..11 */
    if (!ctx->book_built[book - 1]) {
        fc_status_t st = fc_aac_huff_build(&ctx->book_nodes[book - 1],
                                           &ctx->book_nnodes[book - 1],
                                           fc_aac_book_codes[book - 1],
                                           fc_aac_book_lens[book - 1],
                                           (book == 1 || book == 2 || book == 3 || book == 4 ||
                                            book == 5 || book == 6)
                                               ? 81u
                                               : (book == 7 || book == 8)
                                                     ? 64u
                                                     : (book == 9 || book == 10) ? 169u : 289u);
        if (st != FC_OK) {
            return st;
        }
        (void)fc_aac_huff_lut_build(
            ctx->book_lut[book - 1], fc_aac_book_codes[book - 1], fc_aac_book_lens[book - 1],
            (book == 1 || book == 2 || book == 3 || book == 4 || book == 5 || book == 6)
                ? 81u
                : (book == 7 || book == 8) ? 64u : (book == 9 || book == 10) ? 169u : 289u);
        ctx->book_built[book - 1] = 1;
    }
    *out_nodes = ctx->book_nodes[book - 1];
    return FC_OK;
}

static fc_status_t fc_aac_ctx_sf(fc_aac_ctx_t *ctx, const fc_aac_huff_node_t **out_nodes)
{
    if (!ctx->sf_built) {
        fc_status_t st = fc_aac_huff_build(&ctx->sf_nodes, &ctx->sf_nnodes, fc_aac_sf_codes,
                                           fc_aac_sf_lens, 121u);
        if (st != FC_OK) {
            return st;
        }
        (void)fc_aac_huff_lut_build(ctx->sf_lut, fc_aac_sf_codes, fc_aac_sf_lens, 121u);
        ctx->sf_built = 1;
    }
    *out_nodes = ctx->sf_nodes;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Windows and IMDCT                                                   */
/* ------------------------------------------------------------------ */

static double fc_aac_bessel_i0(double x)
{
    double sum = 1.0;
    double term = 1.0;
    int k = 0;
    for (k = 1; k <= 100; k++) {
        double half = (x * 0.5) / (double)k;
        term *= half * half;
        sum += term;
        if (term < 1e-13 * sum) {
            break;
        }
    }
    return sum;
}

static void fc_aac_kbd_half(int n, double alpha, double *out)
{
    /* KBD window rising half from the cumulative-sum definition. */
    double pi_alpha = 3.14159265358979323846 * alpha;
    double denom = fc_aac_bessel_i0(pi_alpha);
    double acc = 0.0;
    double total = 0.0;
    int i = 0;
    /* prefix values are needed twice (total first); compute into out as
       unnormalised prefix, then normalise in a second pass. */
    for (i = 0; i <= n; i++) {
        double ratio = (2.0 * (double)i) / (double)n - 1.0;
        double arg = 1.0 - ratio * ratio;
        if (arg < 0.0) {
            arg = 0.0;
        }
        acc += fc_aac_bessel_i0(pi_alpha * sqrt(arg)) / denom;
        if (i < n) {
            out[i] = acc;
        }
    }
    total = acc;
    for (i = 0; i < n; i++) {
        out[i] = sqrt(out[i] / total);
    }
}

static fc_status_t fc_aac_ctx_init(fc_aac_ctx_t *ctx)
{
    int i = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(ctx, 0, sizeof(*ctx));
    ctx->cos_long = (double *)fc_mem_alloc(NULL, sizeof(double) * 8192u);
    ctx->cos_short = (double *)fc_mem_alloc(NULL, sizeof(double) * 1024u);
    if (ctx->cos_long == NULL || ctx->cos_short == NULL) {
        return FC_ERR_OOM;
    }
    for (i = 0; i < 8192; i++) {
        ctx->cos_long[i] = cos(3.14159265358979323846 * (double)i / (4.0 * 1024.0));
    }
    for (i = 0; i < 1024; i++) {
        ctx->cos_short[i] = cos(3.14159265358979323846 * (double)i / (4.0 * 128.0));
    }
    for (i = 0; i < FC_AAC_POW43_SIZE; i++) {
        ctx->pow43[i] = pow((double)i, 4.0 / 3.0);
    }
    for (i = 0; i < 1024; i++) {
        ctx->win_long[0][i] =
            sin(3.14159265358979323846 / (2.0 * 1024.0) * ((double)i + 0.5));
    }
    for (i = 0; i < 128; i++) {
        ctx->win_short[0][i] =
            sin(3.14159265358979323846 / (2.0 * 128.0) * ((double)i + 0.5));
    }
    fc_aac_kbd_half(1024, 4.0, ctx->win_long[1]);
    fc_aac_kbd_half(128, 6.0, ctx->win_short[1]);
    ctx->rng_r1 = 0x9E3779B9u;
    ctx->rng_r2 = 0x243F6A89u;
    return FC_OK;
}

static void fc_aac_ctx_free(fc_aac_ctx_t *ctx)
{
    int b = 0;
    if (ctx == NULL) {
        return;
    }
    for (b = 0; b < 11; b++) {
        fc_mem_free(NULL, ctx->book_nodes[b]);
    }
    fc_mem_free(NULL, ctx->sf_nodes);
    fc_mem_free(NULL, ctx->cos_long);
    fc_mem_free(NULL, ctx->cos_short);
    fc_mem_free(NULL, ctx);
}

/* Direct IMDCT: y[n] = (1/N) * sum_k X[k] cos(pi*(2n+1+N)*(2k+1)/(4N)).
 * The 1/N factor is the spec normalization (2/(2N)); output samples are
 * in the 2^15-scaled domain (see store conversion). N is 1024 or 128. */
static void fc_aac_imdct(const fc_aac_ctx_t *ctx, const double *x, int n_half, double *y)
{
    const double *tab = (n_half == 1024) ? ctx->cos_long : ctx->cos_short;
    int period = 8 * n_half;
    int n = 0;
    int k = 0;
    /* The cosine index for fixed n is j_k = (a*(2k+1)) mod period with
     * a = 2n+1+n_half. Consecutive k advance it by the constant step
     * (2a) mod period, so j is maintained incrementally (one conditional
     * subtract per k; j and the step are both < period in magnitude
     * after the mod, so their sum is < 2*period) instead of a multiply
     * and modulo per term. The index sequence is identical by induction
     * on k (j_0 = a mod period = a, since a <= 5*n_half-1 < period), the
     * k-ascending accumulation and zero-skip are unchanged, so every
     * float partial sum -- and hence every output sample -- is
     * bit-identical to the direct form. FFT-based IMDCT was considered
     * and deferred this wave (see docs/PERF_IMPROVEMENTS.md): fc_fft is
     * float while this transform is double, so switching would be a
     * tolerance-class change that cannot be verified compile-only. */
    for (n = 0; n < 2 * n_half; n++) {
        int a = 2 * n + 1 + n_half;
        int step = (2 * a) % period;
        int j = a;
        double s = 0.0;
        for (k = 0; k < n_half; k++) {
            double xk = x[k];
            if (xk != 0.0) {
                s += xk * tab[j];
            }
            j += step;
            if (j >= period) {
                j -= period;
            }
        }
        y[n] = s / (double)n_half;
    }
}

/* ------------------------------------------------------------------ */
/* Per-channel synthesis state (overlap-add delay line)                */
/* ------------------------------------------------------------------ */

typedef struct {
    double delay[1024];
    int prev_shape; /* 0 sine, 1 KBD */
} fc_aac_synth_t;

static void fc_aac_synth_init(fc_aac_synth_t *s)
{
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(s, 0, sizeof(*s));
    s->prev_shape = 0;
}

/* Synthesise one 1024-sample frame into dst (float, S16-domain scale).
 * pcm_long/pcm_short are scratch buffers owned by the caller. */
static void fc_aac_synth(const fc_aac_ctx_t *ctx, fc_aac_synth_t *st, const double *spec,
                         int seq, int shape, double *pcm_long, double *pcm_short,
                         double *dst)
{
    const double *long_win = ctx->win_long[shape];
    const double *short_win = ctx->win_short[shape];
    const double *prev_long = ctx->win_long[st->prev_shape];
    const double *prev_short = ctx->win_short[st->prev_shape];
    const int p0 = 448;
    const int p1 = 576;
    int i = 0;
    int w = 0;

    if (seq != 2) {
        fc_aac_imdct(ctx, spec, 1024, pcm_long);
    } else {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(pcm_short, 0, sizeof(double) * 1152u);
        for (w = 0; w < 8; w++) {
            double blk[256];
            fc_aac_imdct(ctx, spec + (size_t)w * 128u, 128, blk);
            if (w > 0) {
                for (i = 0; i < 128; i++) {
                    pcm_short[w * 128 + i] += blk[i] * short_win[i];
                    pcm_short[w * 128 + i + 128] += blk[i + 128] * short_win[127 - i];
                }
            } else {
                for (i = 0; i < 128; i++) {
                    pcm_short[i] = blk[i] * prev_short[i];
                    pcm_short[i + 128] = blk[i + 128] * short_win[127 - i];
                }
            }
        }
    }

    if (seq == 0 || seq == 1) {
        for (i = 0; i < 1024; i++) {
            dst[i] = st->delay[i] + pcm_long[i] * prev_long[i];
        }
    } else if (seq == 2) {
        for (i = 0; i < p0; i++) {
            dst[i] = st->delay[i];
        }
        for (i = p0; i < 1024; i++) {
            dst[i] = st->delay[i] + pcm_short[i - p0];
        }
    } else { /* seq == 3 */
        for (i = 0; i < p0; i++) {
            dst[i] = st->delay[i];
        }
        for (i = p0; i < p1; i++) {
            dst[i] = st->delay[i] + pcm_long[i] * prev_short[i - p0];
        }
        for (i = p1; i < 1024; i++) {
            dst[i] = st->delay[i] + pcm_long[i];
        }
    }

    if (seq == 0 || seq == 3) {
        for (i = 0; i < 1024; i++) {
            st->delay[i] = pcm_long[i + 1024] * long_win[1023 - i];
        }
    } else if (seq == 2) {
        for (i = 0; i < p1; i++) {
            st->delay[i] = pcm_short[i + 512 + 64];
        }
        for (i = p1; i < 1024; i++) {
            st->delay[i] = 0.0;
        }
    } else { /* seq == 1 */
        for (i = 0; i < p0; i++) {
            st->delay[i] = pcm_long[1024 + i];
        }
        for (i = p0; i < p1; i++) {
            st->delay[i] = pcm_long[1024 + i] * short_win[127 - (i - p0)];
        }
        for (i = p1; i < 1024; i++) {
            st->delay[i] = 0.0;
        }
    }
    st->prev_shape = shape;
}

/* ------------------------------------------------------------------ */
/* ICS parsing                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    int seq;
    int shape;
    int max_sfb;
    int num_swb;
    int num_groups;
    int group_len[FC_AAC_MAX_GROUPS];
    int swb_off[FC_AAC_MAX_SFB + 1];            /* per-window band offsets */
    int sect_off[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB + 1]; /* grouped layout */
} fc_aac_info_t;

/* Per-window TNS parameters as transmitted (coef[] holds the coded
 * coefficient indices, mapped to reflection coefficients at apply time). */
typedef struct {
    int n_filt[FC_AAC_TNS_MAX_WIN];
    int coef_res[FC_AAC_TNS_MAX_WIN];
    int length[FC_AAC_TNS_MAX_WIN][FC_AAC_TNS_MAX_FILT];
    int order[FC_AAC_TNS_MAX_WIN][FC_AAC_TNS_MAX_FILT];
    int direction[FC_AAC_TNS_MAX_WIN][FC_AAC_TNS_MAX_FILT]; /* 1: backward */
    int compress[FC_AAC_TNS_MAX_WIN][FC_AAC_TNS_MAX_FILT];
    uint8_t coef[FC_AAC_TNS_MAX_WIN][FC_AAC_TNS_MAX_FILT][FC_AAC_TNS_MAX_ORDER];
} fc_aac_tns_t;

typedef struct {
    fc_aac_info_t info;
    int sfidx;
    fc_aac_tns_t tns;
    int global_gain;
    uint8_t sfb_cb[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB];
    uint8_t sec_cb[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB];
    uint8_t sec_start[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB];
    uint8_t sec_end[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB];
    int nsections[FC_AAC_MAX_GROUPS];
    int sf[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB];
    int pulse_present;
    int pulse_start_sfb;
    int pulse_num; /* number of pulses (1..4 when present) */
    int pulse_off[4];
    int pulse_amp[4];
    int16_t spec[1024];
} fc_aac_ics_t;

/* Book parameters by section codebook number (1..11):
 * dim, LAV, signed (1) / unsigned+sign-bits (0). */
static const struct {
    uint8_t dim;
    uint8_t lav;
    uint8_t is_signed;
} fc_aac_book_param[12] = {
    {0, 0, 0},   {4, 1, 1},  {4, 1, 1},  {4, 2, 0},  {4, 2, 0},  {2, 4, 1},
    {2, 4, 1},   {2, 7, 0},  {2, 7, 0},  {2, 12, 0}, {2, 12, 0}, {2, 16, 0},
};

static fc_status_t fc_aac_parse_info(fc_aac_bits_t *br, int sfidx, fc_aac_info_t *info)
{
    int seq = 0;
    int i = 0;
    int g = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(info, 0, sizeof(*info));
    (void)fc_aac_getbits(br, 1); /* reserved */
    seq = (int)fc_aac_getbits(br, 2);
    info->seq = seq;
    info->shape = (int)fc_aac_getbits(br, 1);
    if (seq == 2) {
        int grouping = 0;
        info->max_sfb = (int)fc_aac_getbits(br, 4);
        grouping = (int)fc_aac_getbits(br, 7);
        info->num_swb = 0;
        while (fc_aac_swb128_tab[sfidx][info->num_swb] != 128) {
            info->num_swb++;
        }
        for (i = 0; i <= info->num_swb; i++) {
            info->swb_off[i] = fc_aac_swb128_tab[sfidx][i];
        }
        info->group_len[0] = 1;
        info->num_groups = 1;
        for (i = 0; i < 7; i++) {
            int bit = (grouping >> (6 - i)) & 1;
            if (bit == 0) {
                if (info->num_groups >= FC_AAC_MAX_GROUPS) {
                    return FC_ERR_INVALID_FORMAT;
                }
                info->num_groups++;
                info->group_len[info->num_groups - 1] = 1;
            } else {
                info->group_len[info->num_groups - 1]++;
            }
        }
        for (g = 0; g < info->num_groups; g++) {
            int off = 0;
            int ng = 0;
            info->sect_off[g][0] = 0;
            for (i = 0; i < info->num_swb; i++) {
                int width = info->swb_off[i + 1] - info->swb_off[i];
                off += width * info->group_len[g];
                info->sect_off[g][++ng] = off;
            }
            if (off != 128 * info->group_len[g]) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
    } else {
        info->max_sfb = (int)fc_aac_getbits(br, 6);
        info->num_swb = 0;
        while (fc_aac_swb1024_tab[sfidx][info->num_swb] != 1024) {
            info->num_swb++;
        }
        for (i = 0; i <= info->num_swb; i++) {
            info->swb_off[i] = fc_aac_swb1024_tab[sfidx][i];
        }
        info->num_groups = 1;
        info->group_len[0] = 1;
        for (i = 0; i <= info->num_swb; i++) {
            info->sect_off[0][i] = info->swb_off[i];
        }
        if ((int)fc_aac_getbits(br, 1) != 0) {
            /* predictor_data_present: Main/LTP prediction in an LC stream */
            return FC_ERR_UNSUPPORTED;
        }
    }
    if (br->err) {
        return FC_ERR_TRUNCATED;
    }
    if (info->max_sfb < 0 || info->max_sfb > info->num_swb) {
        return FC_ERR_INVALID_FORMAT;
    }
    return FC_OK;
}

static fc_status_t fc_aac_read_escape(fc_aac_bits_t *br, int *out_mag)
{
    int ones = 0;
    int width = 0;
    uint32_t off = 0;
    while (fc_aac_getbits(br, 1) == 1u) {
        ones++;
        if (ones > 8) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (br->err) {
            return FC_ERR_TRUNCATED;
        }
    }
    if (br->err) {
        return FC_ERR_TRUNCATED;
    }
    width = ones + 4;
    off = fc_aac_getbits(br, width);
    if (br->err) {
        return FC_ERR_TRUNCATED;
    }
    *out_mag = (1 << width) + (int)off;
    return FC_OK;
}

/* Decode one spectral tuple from section codebook book (1..11) into vals. */
static fc_status_t fc_aac_decode_tuple(fc_aac_ctx_t *ctx, fc_aac_bits_t *br, int book,
                                       int *vals)
{
    const fc_aac_huff_node_t *nodes = NULL;
    int dim = fc_aac_book_param[book].dim;
    int lav = fc_aac_book_param[book].lav;
    int is_signed = fc_aac_book_param[book].is_signed;
    int idx = 0;
    int ds[4];
    int i = 0;
    fc_status_t st = fc_aac_ctx_book(ctx, book, &nodes);
    static const int maxlen_tab[12] = {0, 11, 9, 16, 12, 13, 11, 12, 10, 15, 12, 12};
    if (st != FC_OK) {
        return st;
    }
    st = fc_aac_huff_decode(br, nodes, ctx->book_nnodes[book - 1], maxlen_tab[book], &idx,
                            ctx->book_lut[book - 1]);
    if (st != FC_OK) {
        return st;
    }
    if (is_signed) {
        int base = 2 * lav + 1;
        int n = idx;
        for (i = dim - 1; i >= 0; i--) {
            ds[i] = (n % base) - lav;
            n /= base;
        }
        for (i = 0; i < dim; i++) {
            vals[i] = ds[i];
        }
        return FC_OK;
    }
    /* unsigned: digits are magnitudes; sign bits follow the codeword */
    {
        int base = lav + 1;
        int n = idx;
        int signs[4];
        for (i = dim - 1; i >= 0; i--) {
            ds[i] = n % base;
            n /= base;
        }
        for (i = 0; i < dim; i++) {
            signs[i] = 0;
            if (ds[i] > 0) {
                signs[i] = (int)fc_aac_getbits(br, 1);
                if (br->err) {
                    return FC_ERR_TRUNCATED;
                }
            }
            vals[i] = signs[i] ? -ds[i] : ds[i];
        }
        if (book == 11) {
            /* Escape extensions follow all sign bits, one per escaped
             * (magnitude 16) component in order. */
            for (i = 0; i < dim; i++) {
                if (ds[i] == 16) {
                    int mag = 0;
                    st = fc_aac_read_escape(br, &mag);
                    if (st != FC_OK) {
                        return st;
                    }
                    vals[i] = signs[i] ? -mag : mag;
                }
            }
        }
    }
    return FC_OK;
}

static fc_status_t fc_aac_huff_sf_delta(fc_aac_ctx_t *ctx, fc_aac_bits_t *br, int *out)
{
    const fc_aac_huff_node_t *nodes = NULL;
    int sym = 0;
    fc_status_t st = fc_aac_ctx_sf(ctx, &nodes);
    if (st != FC_OK) {
        return st;
    }
    st = fc_aac_huff_decode(br, nodes, ctx->sf_nnodes, 19, &sym, ctx->sf_lut);
    if (st != FC_OK) {
        return st;
    }
    *out = sym - 60;
    return FC_OK;
}

/* Parse TNS syntax into per-window filter parameters for later inverse
 * filtering (see fc_aac_apply_tns). */
static fc_status_t fc_aac_parse_tns(fc_aac_bits_t *br, int seq, fc_aac_tns_t *tns)
{
    int n_filter_bits = (seq == 2) ? 1 : 2;
    int len_bits = (seq == 2) ? 4 : 6;
    int ord_bits = (seq == 2) ? 3 : 5;
    int nwin = (seq == 2) ? 8 : 1;
    int w = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(tns, 0, sizeof(*tns));
    for (w = 0; w < nwin; w++) {
        int nf = (int)fc_aac_getbits(br, n_filter_bits);
        int f = 0;
        if (br->err) {
            return FC_ERR_TRUNCATED;
        }
        tns->n_filt[w] = nf;
        if (nf == 0) {
            continue;
        }
        tns->coef_res[w] = (int)fc_aac_getbits(br, 1);
        for (f = 0; f < nf; f++) {
            int length = (int)fc_aac_getbits(br, len_bits);
            int order = (int)fc_aac_getbits(br, ord_bits);
            int max_order = (seq == 2) ? 7 : FC_AAC_TNS_MAX_ORDER;
            int i = 0;
            if (br->err) {
                return FC_ERR_TRUNCATED;
            }
            if (length > ((seq == 2) ? 128 : 1024) || order > max_order) {
                return FC_ERR_INVALID_FORMAT;
            }
            tns->length[w][f] = length;
            tns->order[w][f] = order;
            if (order > 0) {
                int compress = 0;
                int coef_bits = 0;
                tns->direction[w][f] = (int)fc_aac_getbits(br, 1);
                compress = (int)fc_aac_getbits(br, 1);
                tns->compress[w][f] = compress;
                coef_bits = (tns->coef_res[w] ? 4 : 3) - compress;
                if (coef_bits < 1 || coef_bits > 4) {
                    return FC_ERR_INVALID_FORMAT;
                }
                for (i = 0; i < order; i++) {
                    tns->coef[w][f][i] = (uint8_t)fc_aac_getbits(br, coef_bits);
                }
            }
            if (br->err) {
                return FC_ERR_TRUNCATED;
            }
        }
    }
    return FC_OK;
}

/* Parse one individual channel stream (global_gain, sections, scale
 * factors, pulse/TNS/gain syntax, spectral data). info must already be
 * filled when do_info is 0. */
static fc_status_t fc_aac_parse_ics(fc_aac_ctx_t *ctx, fc_aac_bits_t *br, int sfidx,
                                    fc_aac_ics_t *ics, int do_info)
{
    fc_aac_info_t *info = &ics->info;
    int sect_bits = 0;
    int escv = 0;
    int g = 0;
    int s = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(ics->spec, 0, sizeof(ics->spec));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&ics->tns, 0, sizeof(ics->tns));
    ics->sfidx = sfidx;
    ics->global_gain = (int)fc_aac_getbits(br, 8);
    if (do_info) {
        fc_status_t st = fc_aac_parse_info(br, sfidx, info);
        if (st != FC_OK) {
            return st;
        }
    }
    sect_bits = (info->seq == 2) ? 3 : 5;
    escv = (1 << sect_bits) - 1;
    /* section data */
    for (g = 0; g < info->num_groups; g++) {
        int k = 0;
        int nsec = 0;
        while (k < info->max_sfb) {
            int cb = 0;
            int len = 0;
            int j = 0;
            if (nsec >= FC_AAC_MAX_SFB) {
                return FC_ERR_INVALID_FORMAT;
            }
            cb = (int)fc_aac_getbits(br, 4);
            for (;;) {
                int inc = (int)fc_aac_getbits(br, sect_bits);
                len += inc;
                if (br->err) {
                    return FC_ERR_TRUNCATED;
                }
                if (inc != escv) {
                    break;
                }
                if (len > FC_AAC_MAX_SFB + 16) {
                    return FC_ERR_INVALID_FORMAT;
                }
            }
            if (k + len > info->max_sfb) {
                return FC_ERR_INVALID_FORMAT;
            }
            ics->sec_cb[g][nsec] = (uint8_t)cb;
            ics->sec_start[g][nsec] = (uint8_t)k;
            ics->sec_end[g][nsec] = (uint8_t)(k + len);
            nsec++;
            for (j = k; j < k + len; j++) {
                ics->sfb_cb[g][j] = (uint8_t)cb;
            }
            k += len;
            if (len == 0 && nsec > info->max_sfb + 2) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
        ics->nsections[g] = nsec;
    }
    /* scale factor data */
    {
        int sf_cur = ics->global_gain;
        int is_pos = 0;
        int noise_e = ics->global_gain - 90;
        int noise_pcm = 1;
        for (g = 0; g < info->num_groups; g++) {
            for (s = 0; s < info->max_sfb; s++) {
                int cb = ics->sfb_cb[g][s];
                int v = 0;
                if (cb == 0) {
                    v = 0;
                } else if (cb == 14 || cb == 15) {
                    int d = 0;
                    fc_status_t st = fc_aac_huff_sf_delta(ctx, br, &d);
                    if (st != FC_OK) {
                        return st;
                    }
                    is_pos += d;
                    v = is_pos;
                } else if (cb == 13) {
                    int d = 0;
                    if (noise_pcm) {
                        noise_pcm = 0;
                        d = (int)fc_aac_getbits(br, 9) - 256;
                        if (br->err) {
                            return FC_ERR_TRUNCATED;
                        }
                    } else {
                        fc_status_t st = fc_aac_huff_sf_delta(ctx, br, &d);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                    noise_e += d;
                    v = noise_e;
                } else {
                    int d = 0;
                    fc_status_t st = fc_aac_huff_sf_delta(ctx, br, &d);
                    if (st != FC_OK) {
                        return st;
                    }
                    sf_cur += d;
                    v = sf_cur;
                }
                ics->sf[g][s] = v;
            }
        }
    }
    /* pulse syntax */
    ics->pulse_present = (int)fc_aac_getbits(br, 1);
    ics->pulse_num = 0;
    if (ics->pulse_present) {
        int i = 0;
        ics->pulse_num = (int)fc_aac_getbits(br, 2) + 1;
        ics->pulse_start_sfb = (int)fc_aac_getbits(br, 6);
        if (ics->pulse_start_sfb > info->num_swb) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (i = 0; i < ics->pulse_num; i++) {
            ics->pulse_off[i] = (int)fc_aac_getbits(br, 5);
            ics->pulse_amp[i] = (int)fc_aac_getbits(br, 4);
        }
        if (br->err) {
            return FC_ERR_TRUNCATED;
        }
    }
    /* TNS syntax (inverse filtering applied after dequantisation) */
    if ((int)fc_aac_getbits(br, 1) != 0) {
        fc_status_t st = fc_aac_parse_tns(br, info->seq, &ics->tns);
        if (st != FC_OK) {
            return st;
        }
    }
    /* gain control: SSR-only in practice; unsupported when present */
    if ((int)fc_aac_getbits(br, 1) != 0) {
        return FC_ERR_UNSUPPORTED;
    }
    if (br->err) {
        return FC_ERR_TRUNCATED;
    }
    /* spectral data */
    for (g = 0; g < info->num_groups; g++) {
        int p = 0;
        int gi = 0;
        if (info->seq == 2) {
            for (gi = 0; gi < g; gi++) {
                p += 128 * info->group_len[gi];
            }
        }
        {
            int si = 0;
            for (si = 0; si < ics->nsections[g]; si++) {
                int cb = ics->sec_cb[g][si];
                int a = info->sect_off[g][ics->sec_start[g][si]];
                int b = info->sect_off[g][ics->sec_end[g][si]];
                if (cb == 12) {
                    return FC_ERR_UNSUPPORTED;
                }
                if (cb == 0 || cb == 13 || cb == 14 || cb == 15) {
                    p += (b - a);
                    continue;
                }
                if (cb > 11) {
                    return FC_ERR_INVALID_FORMAT;
                }
                {
                    int dim = fc_aac_book_param[cb].dim;
                    int k = 0;
                    if ((b - a) % dim != 0) {
                        return FC_ERR_INVALID_FORMAT;
                    }
                    for (k = a; k < b; k += dim) {
                        int vals[4];
                        int j = 0;
                        fc_status_t st = fc_aac_decode_tuple(ctx, br, cb, vals);
                        if (st != FC_OK) {
                            return st;
                        }
                        for (j = 0; j < dim; j++) {
                            if (p + j >= 1024) {
                                return FC_ERR_INVALID_FORMAT;
                            }
                            ics->spec[p + j] = (int16_t)vals[j];
                        }
                        p += dim;
                    }
                }
            }
        }
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Reconstruction                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    fc_aac_synth_t synth[2];
    double pcm_long[2048];
    double pcm_short[1152];
    double spec1[1024];
    double spec2[1024];
    double dst1[1024];
    double dst2[1024];
    fc_aac_ics_t ics1;
    fc_aac_ics_t ics2;
    uint8_t ms_used[FC_AAC_MAX_GROUPS][FC_AAC_MAX_SFB];
    int ms_mask;
} fc_aac_work_t;

static int fc_aac_parity32(uint32_t x)
{
    x ^= x >> 16;
    x ^= x >> 8;
    x ^= x >> 4;
    x &= 0xFu;
    return (int)((0x6996u >> x) & 1u);
}

/* Polycounter noise generator (signal-level description in the AAC
 * reconstruction notes): two counter registers with opposite rotation,
 * XORed. State zero-initialised per decode. */
static int32_t fc_aac_rand_int(fc_aac_ctx_t *ctx)
{
    uint32_t t1 = ctx->rng_r1;
    uint32_t t2 = ctx->rng_r2;
    uint32_t t3 = t1;
    uint32_t t4 = t2;
    t1 &= 0xF5u;
    t2 >>= 25;
    t1 = (uint32_t)fc_aac_parity32(t1);
    t2 &= 0x63u;
    t1 <<= 31;
    t2 = (uint32_t)fc_aac_parity32(t2);
    ctx->rng_r1 = (t3 >> 1) | t1;
    ctx->rng_r2 = (t4 + t4) | t2;
    return (int32_t)(ctx->rng_r1 ^ ctx->rng_r2);
}

static fc_status_t fc_aac_apply_pulse(fc_aac_ics_t *ics)
{
    int k = 0;
    int i = 0;
    if (!ics->pulse_present || ics->info.seq == 2) {
        return FC_OK;
    }
    k = ics->info.swb_off[ics->pulse_start_sfb];
    for (i = 0; i < ics->pulse_num; i++) {
        k += ics->pulse_off[i];
        if (k >= 1024) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (ics->spec[k] > 0) {
            ics->spec[k] = (int16_t)(ics->spec[k] + ics->pulse_amp[i]);
        } else {
            ics->spec[k] = (int16_t)(ics->spec[k] - ics->pulse_amp[i]);
        }
    }
    return FC_OK;
}

/* Inverse quantisation + scalefactors, in grouped layout. The per-band
 * scale pow(2.0, 0.25 * (sf - 100.0)) was already computed once per band
 * below, not per coefficient. The remaining per-coefficient pow is the
 * 4/3 power over the integer spectral values. Magnitudes below
 * FC_AAC_POW43_SIZE read ctx->pow43, filled at init with the same pow
 * calls and therefore the same double results. Larger magnitudes fall
 * back to the original expression, so the result is bit-identical for
 * every input, including values outside the reachable range. */
static void fc_aac_dequant(const fc_aac_ctx_t *ctx, const fc_aac_ics_t *ics, double *out)
{
    const fc_aac_info_t *info = &ics->info;
    int i = 0;
    int g = 0;
    int s = 0;
    for (i = 0; i < 1024; i++) {
        int v = ics->spec[i];
        if (v == 0) {
            out[i] = 0.0;
        } else {
            int av = (v < 0) ? -v : v;
            double mag = (av < FC_AAC_POW43_SIZE)
                             ? ctx->pow43[av]
                             : pow(fabs((double)v), 4.0 / 3.0);
            out[i] = copysign(mag, (double)v);
        }
    }
    for (g = 0; g < info->num_groups; g++) {
        int base = 0;
        int gi = 0;
        if (info->seq == 2) {
            for (gi = 0; gi < g; gi++) {
                base += 128 * info->group_len[gi];
            }
        }
        {
            const int *sect_off = info->sect_off[g];
            for (s = 0; s < info->max_sfb; s++) {
                int sf = ics->sf[g][s];
                double scale = (sf >= 0 && sf <= 255)
                                   ? pow(2.0, 0.25 * ((double)sf - 100.0))
                                   : 1.0;
                int k = 0;
                double *dst = out + base;
                for (k = sect_off[s]; k < sect_off[s + 1]; k++) {
                    dst[k] *= scale;
                }
            }
        }
    }
}

/* Grouped -> per-window layout (short sequences only). */
static void fc_aac_quant_to_spec(const fc_aac_ics_t *ics, const double *in, double *out)
{
    const fc_aac_info_t *info = &ics->info;
    int g = 0;
    int sfb = 0;
    int w = 0;
    int src_base = 0;
    int win_index = 0;
    if (info->seq != 2) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(out, in, sizeof(double) * 1024u);
        return;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(double) * 1024u);
    for (g = 0; g < info->num_groups; g++) {
        int k = src_base;
        for (sfb = 0; sfb < info->num_swb; sfb++) {
            int width = info->swb_off[sfb + 1] - info->swb_off[sfb];
            for (w = 0; w < info->group_len[g]; w++) {
                int dst = (win_index + w) * 128 + info->swb_off[sfb];
                int i = 0;
                for (i = 0; i < width; i++) {
                    out[dst + i] = in[k + i];
                }
                k += width;
            }
        }
        src_base += 128 * info->group_len[g];
        win_index += info->group_len[g];
    }
}

static double fc_aac_tns_reflection(int compress, int coef_res, unsigned idx)
{
    if (compress == 0) {
        return coef_res ? fc_aac_tns_rq_0_4[idx] : fc_aac_tns_rq_0_3[idx];
    }
    return coef_res ? fc_aac_tns_rq_1_4[idx] : fc_aac_tns_rq_1_3[idx];
}

/* Inverse TNS on the dequantised spectrum (per-window layout, before
 * IMDCT): all-pole synthesis y[n] = x[n] - sum_i a[i]*y[n-i] in scan
 * direction, with a[] from the step-up conversion of the transmitted
 * reflection coefficients. Zero filter state at each region start. */
static void fc_aac_apply_tns(fc_aac_ics_t *ics, double *spec)
{
    const fc_aac_info_t *info = &ics->info;
    const fc_aac_tns_t *tns = &ics->tns;
    const int *swb_off = info->swb_off;
    int is8 = (info->seq == 2);
    int nwin = is8 ? 8 : 1;
    int max_bands = 0;
    int mmm = 0;
    int w = 0;
    if (ics->sfidx < 0 || ics->sfidx > 12) {
        return;
    }
    max_bands = is8 ? (int)fc_aac_tns_max_bands_128[ics->sfidx]
                    : (int)fc_aac_tns_max_bands_1024[ics->sfidx];
    mmm = max_bands < info->max_sfb ? max_bands : info->max_sfb;
    if (mmm <= 0) {
        return;
    }
    for (w = 0; w < nwin; w++) {
        int bottom = info->num_swb;
        int f = 0;
        for (f = 0; f < tns->n_filt[w] && f < FC_AAC_TNS_MAX_FILT; f++) {
            int top = bottom;
            int order = tns->order[w][f];
            int start = 0;
            int end = 0;
            int size = 0;
            int inc = 1;
            int p0 = 0;
            int m = 0;
            double a[FC_AAC_TNS_MAX_ORDER + 1];
            double b[FC_AAC_TNS_MAX_ORDER + 1];
            bottom = top - tns->length[w][f];
            if (bottom < 0) {
                bottom = 0;
            }
            if (order <= 0) {
                continue;
            }
            if (order > FC_AAC_TNS_MAX_ORDER) {
                order = FC_AAC_TNS_MAX_ORDER;
            }
            /* Hoisted once per filter instead of indexed per step-up
             * stage. Same values, same order, same reflection calls. */
            const uint8_t *coef = tns->coef[w][f];
            int compress = tns->compress[w][f];
            int coef_res = tns->coef_res[w];
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(a, 0, sizeof(a));
            a[0] = 1.0;
            for (m = 1; m <= order; m++) {
                double k = fc_aac_tns_reflection(compress, coef_res, coef[m - 1]);
                int j = 0;
                for (j = 1; j < m; j++) {
                    b[j] = a[j] + k * a[m - j];
                }
                for (j = 1; j < m; j++) {
                    a[j] = b[j];
                }
                a[m] = k;
            }
            start = swb_off[bottom < mmm ? bottom : mmm];
            end = swb_off[top < mmm ? top : mmm];
            size = end - start;
            if (size <= 0) {
                continue;
            }
            if (tns->direction[w][f]) {
                inc = -1;
                p0 = end - 1;
            } else {
                inc = 1;
                p0 = start;
            }
            p0 += w * 128;
            {
                /* row[m * inc] is spec[p0 + m * inc] and
                 * row[m * inc - i * inc] is spec[p - i * inc] for the old
                 * p. Same elements, same subtraction order. */
                double *row = spec + p0;
                for (m = 0; m < size; m++) {
                    double y = row[m * inc];
                    int lim = m < order ? m : order;
                    int i = 0;
                    for (i = 1; i <= lim; i++) {
                        y -= a[i] * row[m * inc - i * inc];
                    }
                    row[m * inc] = y;
                }
            }
        }
    }
}

static void fc_aac_window_group_map(const fc_aac_info_t *info, int *map, int *nwin_out)
{
    int g = 0;
    int w = 0;
    int nwin = (info->seq == 2) ? 8 : 1;
    for (g = 0; g < info->num_groups; g++) {
        int j = 0;
        for (j = 0; j < info->group_len[g]; j++) {
            if (w < 8) {
                map[w++] = g;
            }
        }
    }
    *nwin_out = nwin;
}

static void fc_aac_pns_fill(fc_aac_ctx_t *ctx, double *spec, int lo, int hi, int nrg)
{
    int n = hi - lo;
    int i = 0;
    double energy = 0.0;
    double scale = 0.0;
    double *vals = NULL;
    (void)ctx;
    if (n <= 0) {
        return;
    }
    /* Two passes over the generator would change the sequence; collect
     * the random vector first using a stack buffer sized for one band
     * (max band width 128 in short windows, 1024/.. long: bounded by
     * the largest sfb width, well under 1024). */
    {
        double stackbuf[1024];
        vals = stackbuf;
        for (i = 0; i < n; i++) {
            double v = (double)fc_aac_rand_int(ctx) / 2147483648.0;
            vals[i] = v;
            energy += v * v;
        }
        if (energy <= 0.0) {
            for (i = 0; i < n; i++) {
                spec[lo + i] = 0.0;
            }
            return;
        }
        scale = pow(2.0, 0.25 * (double)nrg) / sqrt(energy);
        for (i = 0; i < n; i++) {
            spec[lo + i] = vals[i] * scale;
        }
    }
}

static void fc_aac_store_s16(uint8_t *p, double v)
{
    long r = 0;
    uint16_t u = 0;
    if (isnan(v)) {
        v = 0.0;
    }
    if (v > 32767.0) {
        v = 32767.0;
    } else if (v < -32768.0) {
        v = -32768.0;
    }
    r = lrint(v);
    if (r > 32767L) {
        r = 32767L;
    } else if (r < -32768L) {
        r = -32768L;
    }
    u = (uint16_t)(int16_t)r;
    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)((u >> 8) & 0xFFu);
}

/* CPE reconstruction: PNS, then MS (when present), then intensity. */
static void fc_aac_reconstruct_pair(fc_aac_ctx_t *ctx, fc_aac_work_t *wk)
{
    fc_aac_ics_t *a = &wk->ics1;
    fc_aac_ics_t *b = &wk->ics2;
    double *sa = wk->spec1;
    double *sb = wk->spec2;
    int map_a[8];
    int map_b[8];
    int nwin_a = 0;
    int nwin_b = 0;
    int pair_ok = (a->info.seq == b->info.seq);
    int w = 0;
    int sfb = 0;
    fc_aac_window_group_map(&a->info, map_a, &nwin_a);
    fc_aac_window_group_map(&b->info, map_b, &nwin_b);

    /* PNS, channel 1 */
    for (w = 0; w < nwin_a; w++) {
        int g = map_a[w];
        int base = (a->info.seq == 2) ? w * 128 : 0;
        for (sfb = 0; sfb < a->info.max_sfb; sfb++) {
            if (a->sfb_cb[g][sfb] == 13) {
                fc_aac_pns_fill(ctx, sa, base + a->info.swb_off[sfb],
                                base + a->info.swb_off[sfb + 1], a->sf[g][sfb]);
            }
        }
    }
    /* PNS, channel 2 (copied from channel 1 when MS-correlated) */
    for (w = 0; w < nwin_b; w++) {
        int g = map_b[w];
        int ga = (w < nwin_a) ? map_a[w] : g;
        int base = (b->info.seq == 2) ? w * 128 : 0;
        for (sfb = 0; sfb < b->info.max_sfb; sfb++) {
            if (b->sfb_cb[g][sfb] == 13) {
                int use_ms = pair_ok && (wk->ms_mask == 2 ||
                                         (wk->ms_mask == 1 && wk->ms_used[ga][sfb] != 0));
                if (use_ms) {
                    int lo = base + b->info.swb_off[sfb];
                    int hi = base + b->info.swb_off[sfb + 1];
                    int i = 0;
                    for (i = lo; i < hi; i++) {
                        sb[i] = sa[i];
                    }
                } else {
                    fc_aac_pns_fill(ctx, sb, base + b->info.swb_off[sfb],
                                    base + b->info.swb_off[sfb + 1], b->sf[g][sfb]);
                }
            }
        }
    }
    /* MS decode */
    if (pair_ok && wk->ms_mask != 0) {
        for (w = 0; w < nwin_a; w++) {
            int g = map_a[w];
            int base = (a->info.seq == 2) ? w * 128 : 0;
            for (sfb = 0; sfb < a->info.max_sfb; sfb++) {
                int used = (wk->ms_mask == 2) || (wk->ms_used[g][sfb] != 0);
                int lo = 0;
                int hi = 0;
                int i = 0;
                if (!used) {
                    continue;
                }
                if (a->sfb_cb[g][sfb] == 13) {
                    continue;
                }
                if (b->sfb_cb[g][sfb] == 14 || b->sfb_cb[g][sfb] == 15) {
                    continue;
                }
                if (sfb >= b->info.max_sfb) {
                    continue;
                }
                lo = base + a->info.swb_off[sfb];
                hi = base + a->info.swb_off[sfb + 1];
                for (i = lo; i < hi; i++) {
                    double tmp = sa[i] - sb[i];
                    sa[i] = sa[i] + sb[i];
                    sb[i] = tmp;
                }
            }
        }
    }
    /* Intensity decode */
    if (pair_ok) {
        for (w = 0; w < nwin_b; w++) {
            int g = map_b[w];
            int base = (b->info.seq == 2) ? w * 128 : 0;
            for (sfb = 0; sfb < b->info.max_sfb; sfb++) {
                int cb = b->sfb_cb[g][sfb];
                int lo = 0;
                int hi = 0;
                int i = 0;
                double scale = 0.0;
                if (cb != 14 && cb != 15) {
                    continue;
                }
                scale = pow(2.0, 0.25 * (double)b->sf[g][sfb]);
                if (cb == 14) {
                    scale = -scale;
                }
                lo = base + b->info.swb_off[sfb];
                hi = base + b->info.swb_off[sfb + 1];
                for (i = lo; i < hi; i++) {
                    sb[i] = sa[i] * scale;
                }
            }
        }
    }
    /* Inverse TNS, after stereo reconstruction and before IMDCT. */
    fc_aac_apply_tns(a, sa);
    fc_aac_apply_tns(b, sb);
}

/* SCE PNS (mono): fill NOISE bands with energy-matched noise. */
static void fc_aac_pns_mono(fc_aac_ctx_t *ctx, fc_aac_ics_t *ics, double *spec)
{
    int map[8];
    int nwin = 0;
    int w = 0;
    int sfb = 0;
    fc_aac_window_group_map(&ics->info, map, &nwin);
    for (w = 0; w < nwin; w++) {
        int g = map[w];
        int base = (ics->info.seq == 2) ? w * 128 : 0;
        for (sfb = 0; sfb < ics->info.max_sfb; sfb++) {
            if (ics->sfb_cb[g][sfb] == 13) {
                fc_aac_pns_fill(ctx, spec, base + ics->info.swb_off[sfb],
                                base + ics->info.swb_off[sfb + 1], ics->sf[g][sfb]);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Raw data block                                                      */
/* ------------------------------------------------------------------ */

static fc_status_t fc_aac_store_mono(fc_aac_work_t *wk, fc_aac_ctx_t *ctx,
                                     fc_aac_ics_t *ics, uint8_t *out)
{
    double grouped[1024];
    double spec[1024];
    int i = 0;
    fc_status_t st = fc_aac_apply_pulse(ics);
    if (st != FC_OK) {
        return st;
    }
    fc_aac_dequant(ctx, ics, grouped);
    fc_aac_quant_to_spec(ics, grouped, spec);
    fc_aac_pns_mono(ctx, ics, spec);
    fc_aac_apply_tns(ics, spec);
    fc_aac_synth(ctx, &wk->synth[0], spec, ics->info.seq, ics->info.shape, wk->pcm_long,
                 wk->pcm_short, wk->dst1);
    for (i = 0; i < 1024; i++) {
        fc_aac_store_s16(out + (size_t)i * 2u, wk->dst1[i]);
    }
    return FC_OK;
}

static fc_status_t fc_aac_store_pair(fc_aac_ctx_t *ctx, fc_aac_work_t *wk, uint8_t *out)
{
    double ga[1024];
    double gb[1024];
    int i = 0;
    fc_status_t st = fc_aac_apply_pulse(&wk->ics1);
    if (st != FC_OK) {
        return st;
    }
    st = fc_aac_apply_pulse(&wk->ics2);
    if (st != FC_OK) {
        return st;
    }
    fc_aac_dequant(ctx, &wk->ics1, ga);
    fc_aac_dequant(ctx, &wk->ics2, gb);
    fc_aac_quant_to_spec(&wk->ics1, ga, wk->spec1);
    fc_aac_quant_to_spec(&wk->ics2, gb, wk->spec2);
    fc_aac_reconstruct_pair(ctx, wk);
    fc_aac_synth(ctx, &wk->synth[0], wk->spec1, wk->ics1.info.seq, wk->ics1.info.shape,
                 wk->pcm_long, wk->pcm_short, wk->dst1);
    fc_aac_synth(ctx, &wk->synth[1], wk->spec2, wk->ics2.info.seq, wk->ics2.info.shape,
                 wk->pcm_long, wk->pcm_short, wk->dst2);
    for (i = 0; i < 1024; i++) {
        fc_aac_store_s16(out + (size_t)i * 4u, wk->dst1[i]);
        fc_aac_store_s16(out + (size_t)i * 4u + 2u, wk->dst2[i]);
    }
    return FC_OK;
}

static fc_status_t fc_aac_decode_block(fc_aac_ctx_t *ctx, fc_aac_work_t *wk,
                                       const uint8_t *data, size_t len, int sfidx,
                                       int channels, uint8_t *out)
{
    fc_aac_bits_t br;
    int produced = 0;
    int guard = 0;
    fc_aac_bits_init(&br, data, len);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&wk->ics1, 0, sizeof(wk->ics1));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&wk->ics2, 0, sizeof(wk->ics2));
    wk->ms_mask = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(wk->ms_used, 0, sizeof(wk->ms_used));
    for (;;) {
        int eid = 0;
        if (++guard > 64) {
            return FC_ERR_INVALID_FORMAT;
        }
        eid = (int)fc_aac_getbits(&br, 3);
        if (br.err) {
            return FC_ERR_TRUNCATED;
        }
        if (eid == 7) {
            break;
        } else if (eid == 0) {
            fc_status_t st = FC_OK;
            (void)fc_aac_getbits(&br, 4); /* tag */
            if (channels != 1 || produced != 0) {
                return FC_ERR_INVALID_FORMAT;
            }
            st = fc_aac_parse_ics(ctx, &br, sfidx, &wk->ics1, 1);
            if (st != FC_OK) {
                return st;
            }
            st = fc_aac_store_mono(wk, ctx, &wk->ics1, out);
            if (st != FC_OK) {
                return st;
            }
            produced += 1;
        } else if (eid == 1) {
            fc_status_t st = FC_OK;
            int common = 0;
            (void)fc_aac_getbits(&br, 4); /* tag */
            common = (int)fc_aac_getbits(&br, 1);
            if (channels != 2 || produced != 0) {
                return FC_ERR_INVALID_FORMAT;
            }
            wk->ms_mask = 0;
            if (common) {
                int g = 0;
                int s = 0;
                st = fc_aac_parse_info(&br, sfidx, &wk->ics1.info);
                if (st != FC_OK) {
                    return st;
                }
                wk->ms_mask = (int)fc_aac_getbits(&br, 2);
                if (wk->ms_mask == 1) {
                    for (g = 0; g < wk->ics1.info.num_groups; g++) {
                        for (s = 0; s < wk->ics1.info.max_sfb; s++) {
                            wk->ms_used[g][s] = (uint8_t)fc_aac_getbits(&br, 1);
                        }
                    }
                    if (br.err) {
                        return FC_ERR_TRUNCATED;
                    }
                }
                wk->ics2.info = wk->ics1.info;
                st = fc_aac_parse_ics(ctx, &br, sfidx, &wk->ics1, 0);
                if (st != FC_OK) {
                    return st;
                }
                st = fc_aac_parse_ics(ctx, &br, sfidx, &wk->ics2, 0);
                if (st != FC_OK) {
                    return st;
                }
            } else {
                st = fc_aac_parse_ics(ctx, &br, sfidx, &wk->ics1, 1);
                if (st != FC_OK) {
                    return st;
                }
                st = fc_aac_parse_ics(ctx, &br, sfidx, &wk->ics2, 1);
                if (st != FC_OK) {
                    return st;
                }
            }
            st = fc_aac_store_pair(ctx, wk, out);
            if (st != FC_OK) {
                return st;
            }
            produced += 2;
        } else if (eid == 4) {
            /* DSE: tag, align flag, count bytes of data */
            int align_flag = 0;
            int count = 0;
            int i = 0;
            (void)fc_aac_getbits(&br, 4);
            align_flag = (int)fc_aac_getbits(&br, 1);
            count = (int)fc_aac_getbits(&br, 8);
            if (count == 255) {
                count += (int)fc_aac_getbits(&br, 8) - 1;
            }
            if (align_flag) {
                fc_aac_align_byte(&br);
            }
            for (i = 0; i < count; i++) {
                (void)fc_aac_getbits(&br, 8);
            }
            if (br.err) {
                return FC_ERR_TRUNCATED;
            }
        } else if (eid == 6) {
            /* FIL: count, then that many fill bytes (no byte alignment) */
            int count = (int)fc_aac_getbits(&br, 4);
            int i = 0;
            if (count == 15) {
                count += (int)fc_aac_getbits(&br, 8) - 1;
            }
            for (i = 0; i < count; i++) {
                (void)fc_aac_getbits(&br, 8);
            }
            if (br.err) {
                return FC_ERR_TRUNCATED;
            }
        } else {
            /* 2=CCE, 3=LFE, 5=PCE */
            return FC_ERR_UNSUPPORTED;
        }
    }
    if (produced != channels) {
        return FC_ERR_INVALID_FORMAT;
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* ADTS framing                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    int profile;
    int sfidx;
    uint32_t sample_rate;
    int channels;
    int protection_absent;
    size_t frame_len;
    size_t header_len;
    int num_blocks;
} fc_aac_adts_t;

static fc_status_t fc_aac_parse_adts(const uint8_t *d, size_t len, fc_aac_adts_t *h)
{
    int sfidx = 0;
    if (len < 7u) {
        return FC_ERR_TRUNCATED;
    }
    if (d[0] != 0xFFu || (d[1] & 0xF0u) != 0xF0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (((d[1] >> 1) & 3u) != 0u) {
        return FC_ERR_INVALID_FORMAT; /* layer bits must be 0 */
    }
    h->protection_absent = (int)(d[1] & 1u);
    h->profile = (d[2] >> 6) & 3;
    sfidx = (d[2] >> 2) & 15;
    h->channels = (int)(((d[2] & 1u) << 2) | ((d[3] >> 6) & 3u));
    h->frame_len = (size_t)(((uint32_t)(d[3] & 3u) << 11) | ((uint32_t)d[4] << 3) |
                            ((uint32_t)(d[5] >> 5) & 7u));
    h->header_len = h->protection_absent ? 7u : 9u;
    h->num_blocks = (int)(d[6] & 3u) + 1;
    h->sfidx = sfidx;
    if (h->profile != 1) {
        return FC_ERR_UNSUPPORTED;
    }
    if (sfidx > 12) {
        return FC_ERR_UNSUPPORTED;
    }
    if (h->channels != 1 && h->channels != 2) {
        return FC_ERR_UNSUPPORTED;
    }
    if (h->frame_len < h->header_len) {
        return FC_ERR_INVALID_FORMAT;
    }
    h->sample_rate = fc_aac_rates[sfidx];
    return FC_OK;
}

/* Walk ADTS headers. strict=1 (decode): any truncation/config mismatch
 * is an error. strict=0 (probe): stop at the first bad/truncated frame
 * after at least one good frame and report the count walked. */
static fc_status_t fc_aac_scan(const uint8_t *data, size_t len, int strict,
                               fc_aac_adts_t *first, uint64_t *total_frames)
{
    size_t off = 0;
    int have_first = 0;
    uint64_t frames = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(first, 0, sizeof(*first));
    *total_frames = 0;
    while (off < len) {
        fc_aac_adts_t h;
        fc_status_t st = FC_OK;
        if (len - off < 7u) {
            if (strict) {
                return FC_ERR_TRUNCATED;
            }
            break;
        }
        st = fc_aac_parse_adts(data + off, len - off, &h);
        if (st != FC_OK) {
            if (strict || !have_first) {
                return st;
            }
            break;
        }
        if (!have_first) {
            *first = h;
            have_first = 1;
        } else if (h.profile != first->profile || h.sfidx != first->sfidx ||
                   h.channels != first->channels) {
            if (strict) {
                return FC_ERR_UNSUPPORTED;
            }
            break;
        }
        if (h.frame_len > len - off) {
            if (strict) {
                return FC_ERR_TRUNCATED;
            }
            if ((uint64_t)h.num_blocks * 1024u > (uint64_t)FC_AUDIO_MAX_FRAMES - frames) {
                return FC_ERR_OVERFLOW;
            }
            frames += (uint64_t)h.num_blocks * 1024u;
            break;
        }
        if ((uint64_t)h.num_blocks * 1024u > (uint64_t)FC_AUDIO_MAX_FRAMES - frames) {
            return FC_ERR_OVERFLOW;
        }
        frames += (uint64_t)h.num_blocks * 1024u;
        off += h.frame_len;
    }
    if (!have_first) {
        return FC_ERR_INVALID_FORMAT;
    }
    *total_frames = frames;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

fc_status_t fc_aac_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)
{
    fc_aac_adts_t first;
    uint64_t total_frames = 0;
    fc_audio_buffer_t *buf = NULL;
    fc_aac_ctx_t *ctx = NULL;
    fc_aac_work_t *wk = NULL;
    fc_status_t st = FC_OK;
    size_t off = 0;
    uint64_t written = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_aac_scan(data, len, 1, &first, &total_frames);
    if (st != FC_OK) {
        return st;
    }
    /* The scan already enforces this; keep the explicit check here so
     * the output allocation below is never sized past the ceiling. */
    if (total_frames > (uint64_t)FC_AUDIO_MAX_FRAMES) {
        return FC_ERR_OVERFLOW;
    }
    ctx = (fc_aac_ctx_t *)fc_mem_calloc(NULL, 1, sizeof(*ctx));
    wk = (fc_aac_work_t *)fc_mem_calloc(NULL, 1, sizeof(*wk));
    if (ctx == NULL || wk == NULL) {
        fc_mem_free(NULL, ctx);
        fc_mem_free(NULL, wk);
        return FC_ERR_OOM;
    }
    st = fc_aac_ctx_init(ctx);
    if (st != FC_OK) {
        goto done;
    }
    fc_aac_synth_init(&wk->synth[0]);
    fc_aac_synth_init(&wk->synth[1]);
    st = fc_audio_create(first.sample_rate, (uint32_t)first.channels, FC_AUDIO_FMT_S16,
                           total_frames, &buf);
    if (st != FC_OK) {
        goto done;
    }
    while (off < len) {
        fc_aac_adts_t h;
        int blk = 0;
        st = fc_aac_parse_adts(data + off, len - off, &h);
        if (st != FC_OK) {
            goto done;
        }
        for (blk = 0; blk < h.num_blocks; blk++) {
            size_t bps = 2u;
            size_t byte_off = (size_t)written * (size_t)first.channels * bps;
            st = fc_aac_decode_block(ctx, wk, data + off + h.header_len,
                                     h.frame_len - h.header_len, h.sfidx, first.channels,
                                     buf->data + byte_off);
            if (st != FC_OK) {
                goto done;
            }
            written += 1024u;
        }
        off += h.frame_len;
    }
    if (written != total_frames) {
        st = FC_ERR_INTERNAL;
        goto done;
    }
    *out = buf;
    buf = NULL;

done:
    if (buf != NULL) {
        fc_audio_destroy(buf);
    }
    fc_aac_ctx_free(ctx);
    fc_mem_free(NULL, wk);
    return st;
}

static fc_status_t fc_aac_read_file(const char *path, fc_buffer_t *buf)
{
    FILE *f = fopen(path, "rb");
    uint8_t chunk[8192];
    if (f == NULL) {
        return FC_ERR_IO;
    }
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f);
        if (n > 0u) {
            fc_status_t st = fc_buffer_append(buf, chunk, n);
            if (st != FC_OK) {
                fclose(f);
                return st;
            }
        }
        if (n < sizeof(chunk)) {
            if (ferror(f)) {
                fclose(f);
                return FC_ERR_IO;
            }
            break;
        }
    }
    if (fclose(f) != 0) {
        return FC_ERR_IO;
    }
    return FC_OK;
}

fc_status_t fc_aac_decode_file(const char *path, fc_audio_buffer_t **out)
{
    fc_buffer_t buf;
    fc_status_t st = FC_OK;
    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    fc_buffer_init(&buf);
    st = fc_aac_read_file(path, &buf);
    if (st == FC_OK) {
        st = fc_aac_decode(buf.data, buf.len, out);
    }
    fc_buffer_free(&buf);
    return st;
}

fc_status_t fc_aac_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                         fc_audio_metadata_t *meta)
{
    fc_aac_adts_t first;
    uint64_t frames = 0;
    fc_status_t st = FC_OK;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    if (meta != NULL) {
        fc_audio_metadata_init(meta);
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_aac_scan(data, len, 0, &first, &frames);
    if (st != FC_OK) {
        return st;
    }
    out->sample_rate = first.sample_rate;
    out->channels = (uint32_t)first.channels;
    out->frames = frames;
    out->format = FC_AUDIO_FMT_S16;
    out->bits_per_sample = 16;
    out->duration_seconds =
        (first.sample_rate != 0u) ? (double)frames / (double)first.sample_rate : 0.0;
    return FC_OK;
}
