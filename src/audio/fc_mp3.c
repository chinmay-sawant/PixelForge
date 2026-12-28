/* MPEG-1/2/2.5 Layer III decoder (clean-room, written from ISO/IEC
 * 11172-3 and 13818-3 decoding structure). Layer I/II and free-format
 * streams return FC_ERR_UNSUPPORTED. Output is S16 interleaved.
 * A Xing/Info first frame carrying a LAME-extension tag (encoder string
 * "LAME"/"Lavc"/"Lavf", as written by libmp3lame and by the ffmpeg muxer
 * around it) trims encoder delay/padding from the decoded stream; see
 * fc_mp3_parse_lame_trim for the validated convention. */
#include "framecore/fc_mp3.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"

#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define FC_MP3_PI 3.14159265358979323846
#else
#define FC_MP3_PI M_PI
#endif

/* ------------------------------------------------------------------ */
/* Static spec tables                                                  */
/* ------------------------------------------------------------------ */

/* Bitrates (kbps) indexed by bitrate_index 1..14 (0 = free format). */
static const uint16_t fc_mp3_br_mpeg1_l3[16] = {0,  32, 40, 48, 56, 64, 80, 96,
                                                112, 128, 160, 192, 224, 256, 320, 0};
static const uint16_t fc_mp3_br_lsf_l3[16] = {0, 8, 16, 24, 32, 40, 48, 56,
                                              64, 80, 96, 112, 128, 144, 160, 0};
/* Layer I/II bitrates are only needed to recognise (and reject) those
 * streams; the frame length formulas for them are not used. */
static const uint32_t fc_mp3_sr_table[3][3] = {
    {44100u, 48000u, 32000u}, /* MPEG-1 */
    {22050u, 24000u, 16000u}, /* MPEG-2 */
    {11025u, 12000u, 8000u},  /* MPEG-2.5 */
};

/* Scalefactor band widths indexed by sample-rate slot:
 * 0=44100 1=48000 2=32000 3=22050 4=24000 5=16000 6=11025 7=12000 8=8000. */
static const uint8_t fc_mp3_sfb_long[9][22] = {
    {4, 4, 4, 4, 4, 4, 6, 6, 8, 8, 10, 12, 16, 20, 24, 28, 34, 42, 50, 54, 76, 158},
    {4, 4, 4, 4, 4, 4, 6, 6, 6, 8, 10, 12, 16, 18, 22, 28, 34, 40, 46, 54, 54, 192},
    {4, 4, 4, 4, 4, 4, 6, 6, 8, 10, 12, 16, 20, 24, 30, 38, 46, 56, 68, 84, 102, 26},
    {6, 6, 6, 6, 6, 6, 8, 10, 12, 14, 16, 20, 24, 28, 32, 38, 46, 52, 60, 68, 58, 54},
    {6, 6, 6, 6, 6, 6, 8, 10, 12, 14, 16, 18, 22, 26, 32, 38, 46, 54, 62, 70, 76, 36},
    {6, 6, 6, 6, 6, 6, 8, 10, 12, 14, 16, 20, 24, 28, 32, 38, 46, 52, 60, 68, 58, 54},
    {6, 6, 6, 6, 6, 6, 8, 10, 12, 14, 16, 20, 24, 28, 32, 38, 46, 52, 60, 68, 58, 54},
    {6, 6, 6, 6, 6, 6, 8, 10, 12, 14, 16, 20, 24, 28, 32, 38, 46, 52, 60, 68, 58, 54},
    {12, 12, 12, 12, 12, 12, 16, 20, 24, 28, 32, 40, 48, 56, 64, 76, 90, 2, 2, 2, 2, 2},
};
static const uint8_t fc_mp3_sfb_short[9][13] = {
    {4, 4, 4, 4, 6, 8, 10, 12, 14, 18, 22, 30, 56},
    {4, 4, 4, 4, 6, 6, 10, 12, 14, 16, 20, 26, 66},
    {4, 4, 4, 4, 6, 8, 12, 16, 20, 26, 34, 42, 12},
    {4, 4, 4, 6, 6, 8, 10, 14, 18, 26, 32, 42, 18},
    {4, 4, 4, 6, 8, 10, 12, 14, 18, 24, 32, 44, 12},
    {4, 4, 4, 6, 8, 10, 12, 14, 18, 24, 30, 40, 18},
    {4, 4, 4, 6, 8, 10, 12, 14, 18, 24, 30, 40, 18},
    {4, 4, 4, 6, 8, 10, 12, 14, 18, 24, 30, 40, 18},
    {8, 8, 8, 12, 16, 20, 24, 28, 36, 2, 2, 2, 26},
};

/* Pretab (MPEG-1 Table 23 / LSF equivalent), bands 0..21. */
static const uint8_t fc_mp3_pretab[22] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
                                         1, 1, 1, 2, 2, 3, 3, 3, 2, 0};

/* MPEG-1 slen1/slen2 by scalefac_compress (0..15). */
static const uint8_t fc_mp3_slen1_m1[16] = {0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4};
static const uint8_t fc_mp3_slen2_m1[16] = {0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3};

/* LSF nr_of_sfb partition counts: [table 0..5][long, short, mixed][4]. */
static const uint8_t fc_mp3_lsf_part[6][3][4] = {
    {{6, 5, 5, 5}, {9, 9, 9, 9}, {6, 9, 9, 9}},
    {{6, 5, 7, 3}, {9, 9, 12, 6}, {6, 9, 12, 6}},
    {{11, 10, 0, 0}, {18, 18, 0, 0}, {15, 18, 0, 0}},
    {{7, 7, 7, 0}, {12, 12, 12, 0}, {6, 15, 12, 0}},
    {{6, 6, 6, 3}, {12, 9, 9, 6}, {6, 12, 9, 6}},
    {{8, 8, 5, 0}, {15, 12, 9, 0}, {6, 18, 9, 0}},
};

/* Alias-reduction coefficients c[i] (Table B.9). */
static const float fc_mp3_alias_c[8] = {-0.6f, -0.535f, -0.33f, -0.185f,
                                        -0.095f, -0.041f, -0.0142f, -0.0037f};

/* Count1 table A: code lengths are variable; entries give the code value
 * bits (v w x y) as an integer and its bit length, patterns 0..15 in
 * binary order 0000..1111. */
static const uint8_t fc_mp3_count1a_code[16] = {1, 5, 4, 5, 6, 5, 4, 4, 7, 3, 6, 0, 7, 2, 3, 1};
static const uint8_t fc_mp3_count1a_len[16] = {1, 4, 4, 5, 4, 6, 5, 6, 4, 5, 5, 6, 5, 6, 6, 6};

/* Huffman decoding trees and the synthesis-window D table (first 257
 * values, scaled by 1/65536) are spec constants, inserted below. */
static const int16_t fc_mp3_huff_t1[] = {
    -5, -3, -1, 17, 1, 16, 0,
};
#define FC_MP3_LEN_T1 7
static const int16_t fc_mp3_huff_t2[] = {
    -15, -11, -9, -5, -3, -1, 34, 2, 18, -1, 33, 32,
    17, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T2 17
static const int16_t fc_mp3_huff_t3[] = {
    -13, -11, -9, -5, -3, -1, 34, 2, 18, -1, 33, 32,
    16, 17, -1, 1, 0,
};
#define FC_MP3_LEN_T3 17
static const int16_t fc_mp3_huff_t5[] = {
    -29, -25, -23, -15, -7, -5, -3, -1, 51, 35, 50, 49,
    -3, -1, 19, 3, -1, 48, 34, -3, -1, 18, 33, -1,
    2, 32, 17, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T5 31
static const int16_t fc_mp3_huff_t6[] = {
    -25, -19, -13, -9, -5, -3, -1, 51, 3, 35, -1, 50,
    48, -1, 19, 49, -3, -1, 34, 2, 18, -3, -1, 33,
    32, 1, -1, 17, -1, 16, 0,
};
#define FC_MP3_LEN_T6 31
static const int16_t fc_mp3_huff_t7[] = {
    -69, -65, -57, -39, -29, -17, -11, -7, -3, -1, 85, 69,
    -1, 84, 83, -1, 53, 68, -3, -1, 37, 82, 21, -5,
    -1, 81, -1, 5, 52, -1, 80, -1, 67, 51, -5, -3,
    -1, 36, 66, 20, -1, 65, 64, -11, -7, -3, -1, 4,
    35, -1, 50, 3, -1, 19, 49, -3, -1, 48, 34, 18,
    -5, -1, 33, -1, 2, 32, 17, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T7 71
static const int16_t fc_mp3_huff_t8[] = {
    -65, -63, -59, -45, -31, -19, -13, -7, -5, -3, -1, 85,
    84, 69, 83, -3, -1, 53, 68, 37, -3, -1, 82, 5,
    21, -5, -1, 81, -1, 52, 67, -3, -1, 80, 51, 36,
    -5, -3, -1, 66, 20, 65, -3, -1, 4, 64, -1, 35,
    50, -9, -7, -3, -1, 19, 49, -1, 3, 48, 34, -1,
    2, 32, -1, 18, 33, 17, -3, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T8 71
static const int16_t fc_mp3_huff_t9[] = {
    -63, -53, -41, -29, -19, -11, -5, -3, -1, 85, 69, 53,
    -1, 83, -1, 84, 5, -3, -1, 68, 37, -1, 82, 21,
    -3, -1, 81, 52, -1, 67, -1, 80, 4, -7, -3, -1,
    36, 66, -1, 51, 64, -1, 20, 65, -5, -3, -1, 35,
    50, 19, -1, 49, -1, 3, 48, -5, -3, -1, 34, 2,
    18, -1, 33, 32, -3, -1, 17, 1, -1, 16, 0,
};
#define FC_MP3_LEN_T9 71
static const int16_t fc_mp3_huff_t10[] = {
    -125, -121, -111, -83, -55, -35, -21, -13, -7, -3, -1, 119,
    103, -1, 118, 87, -3, -1, 117, 102, 71, -3, -1, 116,
    86, -1, 101, 55, -9, -3, -1, 115, 70, -3, -1, 85,
    84, 99, -1, 39, 114, -11, -5, -3, -1, 100, 7, 112,
    -1, 98, -1, 69, 53, -5, -1, 6, -1, 83, 68, 23,
    -17, -5, -1, 113, -1, 54, 38, -5, -3, -1, 37, 82,
    21, -1, 81, -1, 52, 67, -3, -1, 22, 97, -1, 96,
    -1, 5, 80, -19, -11, -7, -3, -1, 36, 66, -1, 51,
    4, -1, 20, 65, -3, -1, 64, 35, -1, 50, 3, -3,
    -1, 19, 49, -1, 48, 34, -7, -3, -1, 18, 33, -1,
    2, 32, 17, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T10 127
static const int16_t fc_mp3_huff_t11[] = {
    -121, -113, -89, -59, -43, -27, -17, -7, -3, -1, 119, 103,
    -1, 118, 117, -3, -1, 102, 71, -1, 116, -1, 87, 85,
    -5, -3, -1, 86, 101, 55, -1, 115, 70, -9, -7, -3,
    -1, 69, 84, -1, 53, 83, 39, -1, 114, -1, 100, 7,
    -5, -1, 113, -1, 23, 112, -3, -1, 54, 99, -1, 96,
    -1, 68, 37, -13, -7, -5, -3, -1, 82, 5, 21, 98,
    -3, -1, 38, 6, 22, -5, -1, 97, -1, 81, 52, -5,
    -1, 80, -1, 67, 51, -1, 36, 66, -15, -11, -7, -3,
    -1, 20, 65, -1, 4, 64, -1, 35, 50, -1, 19, 49,
    -5, -3, -1, 3, 48, 34, 33, -5, -1, 18, -1, 2,
    32, 17, -3, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T11 127
static const int16_t fc_mp3_huff_t12[] = {
    -115, -99, -73, -45, -27, -17, -9, -5, -3, -1, 119, 103,
    118, -1, 87, 117, -3, -1, 102, 71, -1, 116, 101, -3,
    -1, 86, 55, -3, -1, 115, 85, 39, -7, -3, -1, 114,
    70, -1, 100, 23, -5, -1, 113, -1, 7, 112, -1, 54,
    99, -13, -9, -3, -1, 69, 84, -1, 68, -1, 6, 5,
    -1, 38, 98, -5, -1, 97, -1, 22, 96, -3, -1, 53,
    83, -1, 37, 82, -17, -7, -3, -1, 21, 81, -1, 52,
    67, -5, -3, -1, 80, 4, 36, -1, 66, 20, -3, -1,
    51, 65, -1, 35, 50, -11, -7, -5, -3, -1, 64, 3,
    48, 19, -1, 49, 34, -1, 18, 33, -7, -5, -3, -1,
    2, 32, 0, 17, -1, 1, 16,
};
#define FC_MP3_LEN_T12 127
static const int16_t fc_mp3_huff_t13[] = {
    -509, -503, -475, -405, -333, -265, -205, -153, -115, -83, -53, -35,
    -21, -13, -9, -7, -5, -3, -1, 254, 252, 253, 237, 255,
    -1, 239, 223, -3, -1, 238, 207, -1, 222, 191, -9, -3,
    -1, 251, 206, -1, 220, -1, 175, 233, -1, 236, 221, -9,
    -5, -3, -1, 250, 205, 190, -1, 235, 159, -3, -1, 249,
    234, -1, 189, 219, -17, -9, -3, -1, 143, 248, -1, 204,
    -1, 174, 158, -5, -1, 142, -1, 127, 126, 247, -5, -1,
    218, -1, 173, 188, -3, -1, 203, 246, 111, -15, -7, -3,
    -1, 232, 95, -1, 157, 217, -3, -1, 245, 231, -1, 172,
    187, -9, -3, -1, 79, 244, -3, -1, 202, 230, 243, -1,
    63, -1, 141, 216, -21, -9, -3, -1, 47, 242, -3, -1,
    110, 156, 15, -5, -3, -1, 201, 94, 171, -3, -1, 125,
    215, 78, -11, -5, -3, -1, 200, 214, 62, -1, 185, -1,
    155, 170, -1, 31, 241, -23, -13, -5, -1, 240, -1, 186,
    229, -3, -1, 228, 140, -1, 109, 227, -5, -1, 226, -1,
    46, 14, -1, 30, 225, -15, -7, -3, -1, 224, 93, -1,
    213, 124, -3, -1, 199, 77, -1, 139, 184, -7, -3, -1,
    212, 154, -1, 169, 108, -1, 198, 61, -37, -21, -9, -5,
    -3, -1, 211, 123, 45, -1, 210, 29, -5, -1, 183, -1,
    92, 197, -3, -1, 153, 122, 195, -7, -5, -3, -1, 167,
    151, 75, 209, -3, -1, 13, 208, -1, 138, 168, -11, -7,
    -3, -1, 76, 196, -1, 107, 182, -1, 60, 44, -3, -1,
    194, 91, -3, -1, 181, 137, 28, -43, -23, -11, -5, -1,
    193, -1, 152, 12, -1, 192, -1, 180, 106, -5, -3, -1,
    166, 121, 59, -1, 179, -1, 136, 90, -11, -5, -1, 43,
    -1, 165, 105, -1, 164, -1, 120, 135, -5, -1, 148, -1,
    119, 118, 178, -11, -3, -1, 27, 177, -3, -1, 11, 176,
    -1, 150, 74, -7, -3, -1, 58, 163, -1, 89, 149, -1,
    42, 162, -47, -23, -9, -3, -1, 26, 161, -3, -1, 10,
    104, 160, -5, -3, -1, 134, 73, 147, -3, -1, 57, 88,
    -1, 133, 103, -9, -3, -1, 41, 146, -3, -1, 87, 117,
    56, -5, -1, 131, -1, 102, 71, -3, -1, 116, 86, -1,
    101, 115, -11, -3, -1, 25, 145, -3, -1, 9, 144, -1,
    72, 132, -7, -5, -1, 114, -1, 70, 100, 40, -1, 130,
    24, -41, -27, -11, -5, -3, -1, 55, 39, 23, -1, 113,
    -1, 85, 7, -7, -3, -1, 112, 54, -1, 99, 69, -3,
    -1, 84, 38, -1, 98, 53, -5, -1, 129, -1, 8, 128,
    -3, -1, 22, 97, -1, 6, 96, -13, -9, -5, -3, -1,
    83, 68, 37, -1, 82, 5, -1, 21, 81, -7, -3, -1,
    52, 67, -1, 80, 36, -3, -1, 66, 51, 20, -19, -11,
    -5, -1, 65, -1, 4, 64, -3, -1, 35, 50, 19, -3,
    -1, 49, 3, -1, 48, 34, -3, -1, 18, 33, -1, 2,
    32, -3, -1, 17, 1, 16, 0,
};
#define FC_MP3_LEN_T13 511
static const int16_t fc_mp3_huff_t15[] = {
    -495, -445, -355, -263, -183, -115, -77, -43, -27, -13, -7, -3,
    -1, 255, 239, -1, 254, 223, -1, 238, -1, 253, 207, -7,
    -3, -1, 252, 222, -1, 237, 191, -1, 251, -1, 206, 236,
    -7, -3, -1, 221, 175, -1, 250, 190, -3, -1, 235, 205,
    -1, 220, 159, -15, -7, -3, -1, 249, 234, -1, 189, 219,
    -3, -1, 143, 248, -1, 204, 158, -7, -3, -1, 233, 127,
    -1, 247, 173, -3, -1, 218, 188, -1, 111, -1, 174, 15,
    -19, -11, -3, -1, 203, 246, -3, -1, 142, 232, -1, 95,
    157, -3, -1, 245, 126, -1, 231, 172, -9, -3, -1, 202,
    187, -3, -1, 217, 141, 79, -3, -1, 244, 63, -1, 243,
    216, -33, -17, -9, -3, -1, 230, 47, -1, 242, -1, 110,
    240, -3, -1, 31, 241, -1, 156, 201, -7, -3, -1, 94,
    171, -1, 186, 229, -3, -1, 125, 215, -1, 78, 228, -15,
    -7, -3, -1, 140, 200, -1, 62, 109, -3, -1, 214, 227,
    -1, 155, 185, -7, -3, -1, 46, 170, -1, 226, 30, -5,
    -1, 225, -1, 14, 224, -1, 93, 213, -45, -25, -13, -7,
    -3, -1, 124, 199, -1, 77, 139, -1, 212, -1, 184, 154,
    -7, -3, -1, 169, 108, -1, 198, 61, -1, 211, 210, -9,
    -5, -3, -1, 45, 13, 29, -1, 123, 183, -5, -1, 209,
    -1, 92, 208, -1, 197, 138, -17, -7, -3, -1, 168, 76,
    -1, 196, 107, -5, -1, 182, -1, 153, 12, -1, 60, 195,
    -9, -3, -1, 122, 167, -1, 166, -1, 192, 11, -1, 194,
    -1, 44, 91, -55, -29, -15, -7, -3, -1, 181, 28, -1,
    137, 152, -3, -1, 193, 75, -1, 180, 106, -5, -3, -1,
    59, 121, 179, -3, -1, 151, 136, -1, 43, 90, -11, -5,
    -1, 178, -1, 165, 27, -1, 177, -1, 176, 105, -7, -3,
    -1, 150, 74, -1, 164, 120, -3, -1, 135, 58, 163, -17,
    -7, -3, -1, 89, 149, -1, 42, 162, -3, -1, 26, 161,
    -3, -1, 10, 160, 104, -7, -3, -1, 134, 73, -1, 148,
    57, -5, -1, 147, -1, 119, 9, -1, 88, 133, -53, -29,
    -13, -7, -3, -1, 41, 103, -1, 118, 146, -1, 145, -1,
    25, 144, -7, -3, -1, 72, 132, -1, 87, 117, -3, -1,
    56, 131, -1, 102, 71, -7, -3, -1, 40, 130, -1, 24,
    129, -7, -3, -1, 116, 8, -1, 128, 86, -3, -1, 101,
    55, -1, 115, 70, -17, -7, -3, -1, 39, 114, -1, 100,
    23, -3, -1, 85, 113, -3, -1, 7, 112, 54, -7, -3,
    -1, 99, 69, -1, 84, 38, -3, -1, 98, 22, -3, -1,
    6, 96, 53, -33, -19, -9, -5, -1, 97, -1, 83, 68,
    -1, 37, 82, -3, -1, 21, 81, -3, -1, 5, 80, 52,
    -7, -3, -1, 67, 36, -1, 66, 51, -1, 65, -1, 20,
    4, -9, -3, -1, 35, 50, -3, -1, 64, 3, 19, -3,
    -1, 49, 48, 34, -9, -7, -3, -1, 18, 33, -1, 2,
    32, 17, -3, -1, 1, 16, 0,
};
#define FC_MP3_LEN_T15 511
static const int16_t fc_mp3_huff_t16[] = {
    -509, -503, -461, -323, -103, -37, -27, -15, -7, -3, -1, 239,
    254, -1, 223, 253, -3, -1, 207, 252, -1, 191, 251, -5,
    -1, 175, -1, 250, 159, -3, -1, 249, 248, 143, -7, -3,
    -1, 127, 247, -1, 111, 246, 255, -9, -5, -3, -1, 95,
    245, 79, -1, 244, 243, -53, -1, 240, -1, 63, -29, -19,
    -13, -7, -5, -1, 206, -1, 236, 221, 222, -1, 233, -1,
    234, 217, -1, 238, -1, 237, 235, -3, -1, 190, 205, -3,
    -1, 220, 219, 174, -11, -5, -1, 204, -1, 173, 218, -3,
    -1, 126, 172, 202, -5, -3, -1, 201, 125, 94, 189, 242,
    -93, -5, -3, -1, 47, 15, 31, -1, 241, -49, -25, -13,
    -5, -1, 158, -1, 188, 203, -3, -1, 142, 232, -1, 157,
    231, -7, -3, -1, 187, 141, -1, 216, 110, -1, 230, 156,
    -13, -7, -3, -1, 171, 186, -1, 229, 215, -1, 78, -1,
    228, 140, -3, -1, 200, 62, -1, 109, -1, 214, 155, -19,
    -11, -5, -3, -1, 185, 170, 225, -1, 212, -1, 184, 169,
    -5, -1, 123, -1, 183, 208, 227, -7, -3, -1, 14, 224,
    -1, 93, 213, -3, -1, 124, 199, -1, 77, 139, -75, -45,
    -27, -13, -7, -3, -1, 154, 108, -1, 198, 61, -3, -1,
    92, 197, 13, -7, -3, -1, 138, 168, -1, 153, 76, -3,
    -1, 182, 122, 60, -11, -5, -3, -1, 91, 137, 28, -1,
    192, -1, 152, 121, -1, 226, -1, 46, 30, -15, -7, -3,
    -1, 211, 45, -1, 210, 209, -5, -1, 59, -1, 151, 136,
    29, -7, -3, -1, 196, 107, -1, 195, 167, -1, 44, -1,
    194, 181, -23, -13, -7, -3, -1, 193, 12, -1, 75, 180,
    -3, -1, 106, 166, 179, -5, -3, -1, 90, 165, 43, -1,
    178, 27, -13, -5, -1, 177, -1, 11, 176, -3, -1, 105,
    150, -1, 74, 164, -5, -3, -1, 120, 135, 163, -3, -1,
    58, 89, 42, -97, -57, -33, -19, -11, -5, -3, -1, 149,
    104, 161, -3, -1, 134, 119, 148, -5, -3, -1, 73, 87,
    103, 162, -5, -1, 26, -1, 10, 160, -3, -1, 57, 147,
    -1, 88, 133, -9, -3, -1, 41, 146, -3, -1, 118, 9,
    25, -5, -1, 145, -1, 144, 72, -3, -1, 132, 117, -1,
    56, 131, -21, -11, -5, -3, -1, 102, 40, 130, -3, -1,
    71, 116, 24, -3, -1, 129, 128, -3, -1, 8, 86, 55,
    -9, -5, -1, 115, -1, 101, 70, -1, 39, 114, -5, -3,
    -1, 100, 85, 7, 23, -23, -13, -5, -1, 113, -1, 112,
    54, -3, -1, 99, 69, -1, 84, 38, -3, -1, 98, 22,
    -1, 97, -1, 6, 96, -9, -5, -1, 83, -1, 53, 68,
    -1, 37, 82, -1, 81, -1, 21, 5, -33, -23, -13, -7,
    -3, -1, 52, 67, -1, 80, 36, -3, -1, 66, 51, 20,
    -5, -1, 65, -1, 4, 64, -1, 35, 50, -3, -1, 19,
    49, -3, -1, 3, 48, 34, -3, -1, 18, 33, -1, 2,
    32, -3, -1, 17, 1, 16, 0,
};
#define FC_MP3_LEN_T16 511
static const int16_t fc_mp3_huff_t24[] = {
    -451, -117, -43, -25, -15, -7, -3, -1, 239, 254, -1, 223,
    253, -3, -1, 207, 252, -1, 191, 251, -5, -1, 250, -1,
    175, 159, -1, 249, 248, -9, -5, -3, -1, 143, 127, 247,
    -1, 111, 246, -3, -1, 95, 245, -1, 79, 244, -71, -7,
    -3, -1, 63, 243, -1, 47, 242, -5, -1, 241, -1, 31,
    240, -25, -9, -1, 15, -3, -1, 238, 222, -1, 237, 206,
    -7, -3, -1, 236, 221, -1, 190, 235, -3, -1, 205, 220,
    -1, 174, 234, -15, -7, -3, -1, 189, 219, -1, 204, 158,
    -3, -1, 233, 173, -1, 218, 188, -7, -3, -1, 203, 142,
    -1, 232, 157, -3, -1, 217, 126, -1, 231, 172, 255, -235,
    -143, -77, -45, -25, -15, -7, -3, -1, 202, 187, -1, 141,
    216, -5, -3, -1, 14, 224, 13, 230, -5, -3, -1, 110,
    156, 201, -1, 94, 186, -9, -5, -1, 229, -1, 171, 125,
    -1, 215, 228, -3, -1, 140, 200, -3, -1, 78, 46, 62,
    -15, -7, -3, -1, 109, 214, -1, 227, 155, -3, -1, 185,
    170, -1, 226, 30, -7, -3, -1, 225, 93, -1, 213, 124,
    -3, -1, 199, 77, -1, 139, 184, -31, -15, -7, -3, -1,
    212, 154, -1, 169, 108, -3, -1, 198, 61, -1, 211, 45,
    -7, -3, -1, 210, 29, -1, 123, 183, -3, -1, 209, 92,
    -1, 197, 138, -17, -7, -3, -1, 168, 153, -1, 76, 196,
    -3, -1, 107, 182, -3, -1, 208, 12, 60, -7, -3, -1,
    195, 122, -1, 167, 44, -3, -1, 194, 91, -1, 181, 28,
    -57, -35, -19, -7, -3, -1, 137, 152, -1, 193, 75, -5,
    -3, -1, 192, 11, 59, -3, -1, 176, 10, 26, -5, -1,
    180, -1, 106, 166, -3, -1, 121, 151, -3, -1, 160, 9,
    144, -9, -3, -1, 179, 136, -3, -1, 43, 90, 178, -7,
    -3, -1, 165, 27, -1, 177, 105, -1, 150, 164, -17, -9,
    -5, -3, -1, 74, 120, 135, -1, 58, 163, -3, -1, 89,
    149, -1, 42, 162, -7, -3, -1, 161, 104, -1, 134, 119,
    -3, -1, 73, 148, -1, 57, 147, -63, -31, -15, -7, -3,
    -1, 88, 133, -1, 41, 103, -3, -1, 118, 146, -1, 25,
    145, -7, -3, -1, 72, 132, -1, 87, 117, -3, -1, 56,
    131, -1, 102, 40, -17, -7, -3, -1, 130, 24, -1, 71,
    116, -5, -1, 129, -1, 8, 128, -1, 86, 101, -7, -5,
    -1, 23, -1, 7, 112, 115, -3, -1, 55, 39, 114, -15,
    -7, -3, -1, 70, 100, -1, 85, 113, -3, -1, 54, 99,
    -1, 69, 84, -7, -3, -1, 38, 98, -1, 22, 97, -5,
    -3, -1, 6, 96, 53, -1, 83, 68, -51, -37, -23, -15,
    -9, -3, -1, 37, 82, -1, 21, -1, 5, 80, -1, 81,
    -1, 52, 67, -3, -1, 36, 66, -1, 51, 20, -9, -5,
    -1, 65, -1, 4, 64, -1, 35, 50, -1, 19, 49, -7,
    -5, -3, -1, 3, 48, 34, 18, -1, 33, -1, 2, 32,
    -3, -1, 17, 1, -1, 16, 0,
};
#define FC_MP3_LEN_T24 511
static const int32_t fc_mp3_dtab[257] = {
    0, -1, -1, -1, -1, -1, -1, -2, -2, -2, -2, -3,
    -3, -4, -4, -5, -5, -6, -7, -7, -8, -9, -10, -11,
    -13, -14, -16, -17, -19, -21, -24, -26, -29, -31, -35, -38,
    -41, -45, -49, -53, -58, -63, -68, -73, -79, -85, -91, -97,
    -104, -111, -117, -125, -132, -139, -147, -154, -161, -169, -176, -183,
    -190, -196, -202, -208, 213, 218, 222, 225, 227, 228, 228, 227,
    224, 221, 215, 208, 200, 189, 177, 163, 146, 127, 106, 83,
    57, 29, -2, -36, -72, -111, -153, -197, -244, -294, -347, -401,
    -459, -519, -581, -645, -711, -779, -848, -919, -991, -1064, -1137, -1210,
    -1283, -1356, -1428, -1498, -1567, -1634, -1698, -1759, -1817, -1870, -1919, -1962,
    -2001, -2032, -2057, -2075, -2085, -2087, -2080, -2063, 2037, 2000, 1952, 1893,
    1822, 1739, 1644, 1535, 1414, 1280, 1131, 970, 794, 605, 402, 185,
    -45, -288, -545, -814, -1095, -1388, -1692, -2006, -2330, -2663, -3004, -3351,
    -3705, -4063, -4425, -4788, -5153, -5517, -5879, -6237, -6589, -6935, -7271, -7597,
    -7910, -8209, -8491, -8755, -8998, -9219, -9416, -9585, -9727, -9838, -9916, -9959,
    -9966, -9935, -9863, -9750, -9592, -9389, -9139, -8840, -8492, -8092, -7640, -7134,
    6574, 5959, 5288, 4561, 3776, 2935, 2037, 1082, 70, -998, -2122, -3300,
    -4533, -5818, -7154, -8540, -9975, -11455, -12980, -14548, -16155, -17799, -19478, -21189,
    -22929, -24694, -26482, -28289, -30112, -31947, -33791, -35640, -37489, -39336, -41176, -43006,
    -44821, -46617, -48390, -50137, -51853, -53534, -55178, -56778, -58333, -59838, -61289, -62684,
    -64019, -65290, -66494, -67629, -68692, -69679, -70590, -71420, -72169, -72835, -73415, -73908,
    -74313, -74630, -74856, -74992, 75038,
};

typedef struct {
    const int16_t *tree;
    int len;
    int linbits;
} fc_mp3_huff_t;

static const fc_mp3_huff_t fc_mp3_huff[32] = {
    {NULL, 0, 0},                              /* 0: all zero */
    {fc_mp3_huff_t1, FC_MP3_LEN_T1, 0},        /* 1 */
    {fc_mp3_huff_t2, FC_MP3_LEN_T2, 0},        /* 2 */
    {fc_mp3_huff_t3, FC_MP3_LEN_T3, 0},        /* 3 */
    {NULL, 0, 0},                              /* 4: unused */
    {fc_mp3_huff_t5, FC_MP3_LEN_T5, 0},        /* 5 */
    {fc_mp3_huff_t6, FC_MP3_LEN_T6, 0},        /* 6 */
    {fc_mp3_huff_t7, FC_MP3_LEN_T7, 0},        /* 7 */
    {fc_mp3_huff_t8, FC_MP3_LEN_T8, 0},        /* 8 */
    {fc_mp3_huff_t9, FC_MP3_LEN_T9, 0},        /* 9 */
    {fc_mp3_huff_t10, FC_MP3_LEN_T10, 0},      /* 10 */
    {fc_mp3_huff_t11, FC_MP3_LEN_T11, 0},      /* 11 */
    {fc_mp3_huff_t12, FC_MP3_LEN_T12, 0},      /* 12 */
    {fc_mp3_huff_t13, FC_MP3_LEN_T13, 0},      /* 13 */
    {NULL, 0, 0},                              /* 14: unused */
    {fc_mp3_huff_t15, FC_MP3_LEN_T15, 0},      /* 15 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 1},      /* 16 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 2},      /* 17 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 3},      /* 18 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 4},      /* 19 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 6},      /* 20 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 8},      /* 21 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 10},     /* 22 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16, 13},     /* 23 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 4},      /* 24 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 5},      /* 25 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 6},      /* 26 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 7},      /* 27 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 8},      /* 28 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 9},      /* 29 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 11},     /* 30 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24, 13},     /* 31 */
};

/* ------------------------------------------------------------------ */
/* Huffman primary lookup tables (built at decoder init)               */
/* ------------------------------------------------------------------ */

/* One 9-bit primary-lookup entry: a codeword of len bits (1..9) decoding
 * to (x, y). len == 0 marks "no codeword within 9 bits here": the caller
 * falls back to the original tree walk, which consumes and validates the
 * bits exactly as before. Entries are derived by simulating that walk on
 * every 9-bit prefix, so a hit returns the same (x, y) consuming the same
 * number of bits by construction. Tables 16..23 share one tree and
 * 24..31 share another, so there are 15 distinct trees to index. */
typedef struct {
    int16_t x;
    int16_t y;
    uint8_t len;
} fc_mp3_huff_lut_entry_t;

typedef struct {
    const int16_t *tree;
    int len;
} fc_mp3_huff_tree_t;

static const fc_mp3_huff_tree_t fc_mp3_huff_trees[15] = {
    {fc_mp3_huff_t1, FC_MP3_LEN_T1},   /* 0: table 1 */
    {fc_mp3_huff_t2, FC_MP3_LEN_T2},   /* 1: table 2 */
    {fc_mp3_huff_t3, FC_MP3_LEN_T3},   /* 2: table 3 */
    {fc_mp3_huff_t5, FC_MP3_LEN_T5},   /* 3: table 5 */
    {fc_mp3_huff_t6, FC_MP3_LEN_T6},   /* 4: table 6 */
    {fc_mp3_huff_t7, FC_MP3_LEN_T7},   /* 5: table 7 */
    {fc_mp3_huff_t8, FC_MP3_LEN_T8},   /* 6: table 8 */
    {fc_mp3_huff_t9, FC_MP3_LEN_T9},   /* 7: table 9 */
    {fc_mp3_huff_t10, FC_MP3_LEN_T10}, /* 8: table 10 */
    {fc_mp3_huff_t11, FC_MP3_LEN_T11}, /* 9: table 11 */
    {fc_mp3_huff_t12, FC_MP3_LEN_T12}, /* 10: table 12 */
    {fc_mp3_huff_t13, FC_MP3_LEN_T13}, /* 11: table 13 */
    {fc_mp3_huff_t15, FC_MP3_LEN_T15}, /* 12: table 15 */
    {fc_mp3_huff_t16, FC_MP3_LEN_T16}, /* 13: tables 16..23 */
    {fc_mp3_huff_t24, FC_MP3_LEN_T24}, /* 14: tables 24..31 */
};

static int fc_mp3_huff_lut_index(int table)
{
    switch (table) {
    case 1: return 0;
    case 2: return 1;
    case 3: return 2;
    case 5: return 3;
    case 6: return 4;
    case 7: return 5;
    case 8: return 6;
    case 9: return 7;
    case 10: return 8;
    case 11: return 9;
    case 12: return 10;
    case 13: return 11;
    case 15: return 12;
    case 16: case 17: case 18: case 19:
    case 20: case 21: case 22: case 23:
        return 13;
    case 24: case 25: case 26: case 27:
    case 28: case 29: case 30: case 31:
        return 14;
    default: return -1; /* tables 0, 4, 14 are handled before any lookup */
    }
}

/* Count1 table A primary lookup (6-bit peek): pattern index and code
 * length, or len == 0 for the original bit-by-bit search fallback. */
typedef struct {
    int16_t pat;
    uint8_t len;
} fc_mp3_count1_lut_entry_t;

/* ------------------------------------------------------------------ */
/* Parsed structures                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    int version_bits; /* 3=MPEG-1, 2=MPEG-2, 0=MPEG-2.5 */
    int layer;        /* 3, 2, 1 */
    int bitrate_index;
    int sr_index;
    int padding;
    int crc_present;
    int mode;      /* 0 stereo, 1 joint, 2 dual, 3 mono */
    int mode_ext;  /* bit0 intensity, bit1 MS */
    uint32_t bitrate;
    uint32_t sample_rate;
    int rate_slot; /* 0..8 sfb table slot */
    int channels;
    int frame_len;
    int sideinfo_len;
    int granules;       /* 2 for MPEG-1, 1 for LSF */
    int samples_frame;  /* 1152 or 576 */
} fc_mp3_header_t;

typedef struct {
    int part2_3_length;
    int big_values;
    int global_gain;
    int scalefac_compress;
    int window_switching;
    int block_type; /* 0 long, 1 start, 2 short, 3 stop */
    int mixed_block_flag;
    int table_select[3];
    int region0_count;
    int region1_count;
    int subblock_gain[3];
    int preflag; /* effective (MPEG-1 bit or LSF-derived) */
    int scalefac_scale;
    int count1table_select;
    int intensity_scale; /* LSF right channel only */
    int long_scf[21];
    int short_scf[3][12];
    uint8_t long_slen[21];
    uint8_t short_slen[3][12];
} fc_mp3_gc_t;

typedef struct {
    int main_data_begin;
    int scfsi[2][4];
    fc_mp3_gc_t gc[2][2];
} fc_mp3_sideinfo_t;

typedef struct {
    size_t offset;
    int frame_len;
    int is_xing;
} fc_mp3_frame_t;

/* Priming samples this decoder emits before the first sample that the
 * encoder-delayed stream carries: IMDCT overlap plus synthesis FIFO
 * warm-up. This is the constant ffmpeg calls MP3_DECODER_DELAY
 * (528 + 1) when it applies LAME-tag gapless trimming. Measured on
 * ffmpeg/libmp3lame fixtures: the pre-trim best alignment against
 * ffmpeg's trimmed reference decode was +1105 samples at 44100 Hz
 * (MPEG-1) and at 22050 Hz (MPEG-2), i.e. tag delay 576 + 529. */
#define FC_MP3_DECODER_DELAY 529u

/* Ceiling on frames recorded by the scan pass. Bounds the frame
 * table (4M entries) before the decoded-sample ceiling in
 * fc_mp3_decode applies; 4M frames is roughly 29 hours at
 * 1152 samples per frame, far past any real stream. */
#define FC_MP3_MAX_SCAN_FRAMES 4000000u

/* Ceiling for fc_mp3_decode_file, mirroring fc_buffer's 1 GiB cap.
 * That reader allocates with fc_mem_alloc directly rather than
 * appending through an fc_buffer_t, so it needs its own bound. */
#define FC_MP3_MAX_FILE_SIZE ((size_t)1024u * 1024u * 1024u)

typedef struct {
    fc_mp3_header_t header;
    fc_mp3_frame_t *frames;
    size_t frame_count;
    size_t audio_frames; /* excluding a Xing/Info header frame */
    size_t start_offset;
    size_t eff_end;
    uint32_t lame_delay;    /* encoder delay from the LAME tag, if any */
    uint32_t lame_padding;  /* encoder end padding from the LAME tag */
    int has_lame_trim;      /* lame_delay/lame_padding are valid */
} fc_mp3_scan_t;

/* Bit reader over the concatenated main-data reservoir. pos is a
 * logical bit position relative to reservoir byte 0 and may be
 * negative when main_data_begin reaches before the reservoir start
 * (those bits read as zero). */
typedef struct {
    const uint8_t *data;
    size_t len; /* bytes */
    int64_t pos;
    int overflow;
} fc_mp3_bits_t;

static uint32_t fc_mp3_br_get(fc_mp3_bits_t *br, int nbits)
{
    uint32_t v = 0;
    int i;
    if (nbits <= 0) {
        return 0;
    }
    /* len does not change during this call, so the total bit count is
     * computed once and reused by both the fast path and the loop below
     * instead of being recomputed per call and per bit. */
    uint64_t total_bits = (uint64_t)br->len * 8u;
    /* Fast path: every requested bit is in range. Extract whole byte
     * chunks instead of testing bounds per bit; the extracted value and
     * the final position are identical to the per-bit loop below. */
    if (br->pos >= 0 && (uint64_t)br->pos + (uint64_t)nbits <= total_bits) {
        int64_t p = br->pos;
        int rem = nbits;
        while (rem > 0) {
            size_t byte = (size_t)(p >> 3);
            int off = (int)(p & 7);
            int take = 8 - off;
            uint32_t chunk;
            if (take > rem) {
                take = rem;
            }
            chunk = (uint32_t)((br->data[byte] >> (8 - off - take)) & ((1u << take) - 1u));
            v = (v << take) | chunk;
            p += take;
            rem -= take;
        }
        br->pos = p;
        return v;
    }
    for (i = 0; i < nbits; i++) {
        uint32_t bit = 0;
        if (br->pos >= 0 && (uint64_t)br->pos < total_bits) {
            size_t byte = (size_t)(br->pos >> 3);
            int shift = 7 - (int)(br->pos & 7);
            bit = (uint32_t)((br->data[byte] >> shift) & 1u);
        } else {
            br->overflow = 1;
        }
        v = (v << 1) | bit;
        br->pos++;
    }
    return v;
}

/* Peek the next nbits (nbits <= 32) starting at br->pos without advancing
 * pos or setting overflow. Bits outside the data (including before byte
 * 0, when pos is negative) peek as zero, exactly as fc_mp3_br_get would
 * return them. Pair with fc_mp3_br_drop to commit a peeked field. This
 * replaces a persistent accumulator cache: decode code rewrites br->pos
 * directly between granules, so a cache would need invalidation on every
 * such rewrite, while a direct peek has no state to invalidate. */
static uint32_t fc_mp3_br_peek(fc_mp3_bits_t *br, int nbits)
{
    uint64_t acc = 0;
    uint64_t total_bits = (uint64_t)br->len * 8u;
    int i;
    for (i = 0; i < nbits; i++) {
        int64_t p = br->pos + i;
        uint32_t bit = 0;
        if (p >= 0 && (uint64_t)p < total_bits) {
            bit = (uint32_t)((br->data[(size_t)(p >> 3)] >> (7 - (int)(p & 7))) & 1u);
        }
        acc = (acc << 1) | (uint64_t)bit;
    }
    return (uint32_t)acc;
}

/* Advance pos by nbits as if those bits had been read one by one,
 * including setting overflow when any dropped bit was out of range. */
static void fc_mp3_br_drop(fc_mp3_bits_t *br, int nbits)
{
    if (nbits <= 0) {
        return;
    }
    if (br->pos < 0 || (uint64_t)br->pos + (uint64_t)nbits > (uint64_t)br->len * 8u) {
        br->overflow = 1;
    }
    br->pos += nbits;
}

/* Bit reader over a fixed byte block (side information). */
typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos; /* bits, clamped on over-read (returns zero) */
} fc_mp3_sbits_t;

static uint32_t fc_mp3_sb_get(fc_mp3_sbits_t *br, int nbits)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < nbits; i++) {
        uint32_t bit = 0;
        if (br->pos < br->len * 8u) {
            size_t byte = br->pos >> 3;
            int shift = 7 - (int)(br->pos & 7);
            bit = (uint32_t)((br->data[byte] >> shift) & 1u);
        }
        v = (v << 1) | bit;
        br->pos++;
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* Header / stream scanning                                            */
/* ------------------------------------------------------------------ */

static int fc_mp3_rate_slot(uint32_t sample_rate)
{
    switch (sample_rate) {
    case 44100u: return 0;
    case 48000u: return 1;
    case 32000u: return 2;
    case 22050u: return 3;
    case 24000u: return 4;
    case 16000u: return 5;
    case 11025u: return 6;
    case 12000u: return 7;
    default: return 8; /* 8000 */
    }
}

/* Parse a 4-byte header at pos. Returns FC_OK and fills *h when the
 * header is well formed (Layer I/II and free-format are reported as
 * FC_ERR_UNSUPPORTED, anything else malformed is FC_ERR_INVALID_FORMAT).
 * Caller must ensure pos+4 <= len. */
static fc_status_t fc_mp3_parse_header(const uint8_t *data, size_t len, size_t pos,
                                       fc_mp3_header_t *h)
{
    uint32_t w;
    int ver_bits, layer_bits, br_idx, sr_idx, crc_bit;

    if (h == NULL || pos + 4u > len) {
        return FC_ERR_INVALID_FORMAT;
    }
    w = ((uint32_t)data[pos] << 24) | ((uint32_t)data[pos + 1] << 16) |
        ((uint32_t)data[pos + 2] << 8) | (uint32_t)data[pos + 3];
    if ((w >> 21) != 0x7FFu) {
        return FC_ERR_INVALID_FORMAT;
    }
    ver_bits = (int)((w >> 19) & 3u);
    layer_bits = (int)((w >> 17) & 3u);
    crc_bit = (int)((w >> 16) & 1u);
    br_idx = (int)((w >> 12) & 15u);
    sr_idx = (int)((w >> 10) & 3u);
    if (ver_bits == 1 || layer_bits == 0 || sr_idx == 3) {
        return FC_ERR_INVALID_FORMAT;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(h, 0, sizeof(*h));
    h->version_bits = ver_bits;
    h->layer = 4 - layer_bits;
    h->bitrate_index = br_idx;
    h->sr_index = sr_idx;
    h->padding = (int)((w >> 9) & 1u);
    h->crc_present = (crc_bit == 0);
    h->mode = (int)((w >> 6) & 3u);
    h->mode_ext = (int)((w >> 4) & 3u);
    h->channels = (h->mode == 3) ? 1 : 2;
    if (ver_bits == 3) {
        h->sample_rate = fc_mp3_sr_table[0][sr_idx];
        h->granules = 2;
        h->samples_frame = 1152;
        h->sideinfo_len = (h->channels == 1) ? 17 : 32;
    } else if (ver_bits == 2) {
        h->sample_rate = fc_mp3_sr_table[1][sr_idx];
        h->granules = 1;
        h->samples_frame = 576;
        h->sideinfo_len = (h->channels == 1) ? 9 : 17;
    } else {
        h->sample_rate = fc_mp3_sr_table[2][sr_idx];
        h->granules = 1;
        h->samples_frame = 576;
        h->sideinfo_len = (h->channels == 1) ? 9 : 17;
    }
    h->rate_slot = fc_mp3_rate_slot(h->sample_rate);
    if (br_idx == 0) {
        return FC_ERR_UNSUPPORTED; /* free format */
    }
    if (br_idx == 15) {
        return FC_ERR_INVALID_FORMAT; /* reserved */
    }
    if (h->layer != 3) {
        return FC_ERR_UNSUPPORTED;
    }
    if (ver_bits == 3) {
        h->bitrate = (uint32_t)fc_mp3_br_mpeg1_l3[br_idx] * 1000u;
        h->frame_len = (int)(144u * h->bitrate / h->sample_rate) + h->padding;
    } else {
        h->bitrate = (uint32_t)fc_mp3_br_lsf_l3[br_idx] * 1000u;
        h->frame_len = (int)(72u * h->bitrate / h->sample_rate) + h->padding;
    }
    if (h->frame_len < 4 + (h->crc_present ? 2 : 0) + h->sideinfo_len) {
        return FC_ERR_INVALID_FORMAT;
    }
    return FC_OK;
}

static int fc_mp3_has_id3v1(const uint8_t *data, size_t len)
{
    return len >= 128u && memcmp(data + len - 128u, "TAG", 3) == 0;
}

/* Returns offset where frame scanning starts (after ID3v2), or a
 * negative status cast via *err. */
static size_t fc_mp3_skip_id3v2(const uint8_t *data, size_t len, fc_status_t *err)
{
    size_t size_sz;
    uint32_t tag_size;
    size_t total;

    *err = FC_OK;
    if (len < 10u || memcmp(data, "ID3", 3) != 0) {
        return 0;
    }
    size_sz = ((size_t)(data[6] & 0x7F) << 21) | ((size_t)(data[7] & 0x7F) << 14) |
              ((size_t)(data[8] & 0x7F) << 7) | (size_t)(data[9] & 0x7F);
    tag_size = (uint32_t)size_sz;
    total = 10u + (size_t)tag_size + ((data[5] & 0x10) ? 10u : 0u);
    if (total > len) {
        *err = FC_ERR_TRUNCATED;
        return 0;
    }
    return total;
}

static int fc_mp3_is_xing_frame(const uint8_t *data, size_t frame_end,
                                const fc_mp3_header_t *h, size_t pos)
{
    size_t off = pos + 4u + (h->crc_present ? 2u : 0u) + (size_t)h->sideinfo_len;
    if (off + 4u > frame_end) {
        return 0;
    }
    return memcmp(data + off, "Xing", 4) == 0 || memcmp(data + off, "Info", 4) == 0;
}

/* Parse encoder delay/padding from the LAME extension of a Xing/Info
 * first frame. Layout, relative to the "Xing"/"Info" tag (located with
 * the same offset logic as fc_mp3_is_xing_frame: 4-byte header + CRC +
 * side info, which depends on MPEG version and channel mode):
 *
 *   tag+0   "Xing" / "Info" (4)
 *   tag+4   flags (4, big-endian): bit0 frame count, bit1 byte count,
 *           bit2 100-byte TOC, bit3 quality
 *   then the flag-selected fields in that order, then the extension:
 *   ext+0   encoder string (9), e.g. "LAME3.100"
 *   ext+9   revision (1), lowpass (1), peak amplitude (4),
 *           radio replay gain (2), audiophile replay gain (2),
 *           encoding flags (1), ABR/min bitrate (1)
 *   ext+21  encoder delay (12 bits) and end padding (12 bits), packed
 *           into 3 big-endian bytes: delay = v >> 12, padding = v & 0xFFF
 *
 * The extension is accepted only when the first four bytes of the
 * encoder string are "LAME", "Lavc" or "Lavf": libmp3lame writes
 * "LAME...", while the ffmpeg muxer rewrites that string to its own
 * "Lavc..."/"Lavf..." vendor while preserving the delay bytes after
 * it (ffmpeg's demuxer accepts the same three prefixes). A tag whose
 * delay and padding are both zero carries no information and is
 * treated as absent, as is a short/malformed tag; neither fails the
 * decode. VBRI headers carry no delay/padding fields, so VBRI-only
 * streams are never trimmed.
 *
 * Returns 1 and fills both outputs on success, else 0. */
static int fc_mp3_parse_lame_trim(const uint8_t *data, const fc_mp3_header_t *h,
                                  size_t pos, size_t frame_len,
                                  uint32_t *delay_out, uint32_t *padding_out)
{
    size_t xing_off = pos + 4u + (h->crc_present ? 2u : 0u) +
                      (size_t)h->sideinfo_len;
    size_t frame_end = pos + frame_len;
    size_t p;
    uint32_t flags;
    uint32_t v;

    if (xing_off + 8u > frame_end) {
        return 0;
    }
    flags = ((uint32_t)data[xing_off + 4u] << 24) |
            ((uint32_t)data[xing_off + 5u] << 16) |
            ((uint32_t)data[xing_off + 6u] << 8) |
            (uint32_t)data[xing_off + 7u];
    p = xing_off + 8u;
    if (flags & 0x1u) {
        p += 4u; /* frame count */
    }
    if (flags & 0x2u) {
        p += 4u; /* byte count */
    }
    if (flags & 0x4u) {
        p += 100u; /* TOC */
    }
    if (flags & 0x8u) {
        p += 4u; /* quality / VBR scale */
    }
    if (p > frame_end || frame_end - p < 24u) {
        return 0; /* encoder string (9) + fields (12) + delay/padding (3) */
    }
    if (memcmp(data + p, "LAME", 4) != 0 && memcmp(data + p, "Lavc", 4) != 0 &&
        memcmp(data + p, "Lavf", 4) != 0) {
        return 0;
    }
    v = ((uint32_t)data[p + 21u] << 16) | ((uint32_t)data[p + 22u] << 8) |
        (uint32_t)data[p + 23u];
    *delay_out = v >> 12;
    *padding_out = v & 0xFFFu;
    if (*delay_out == 0u && *padding_out == 0u) {
        return 0;
    }
    return 1;
}

/* Head/tail sample counts (per channel) to drop from a stream of
 * total_frames untrimmed decoded samples, given a parsed scan.
 * Validated convention (see FC_MP3_DECODER_DELAY): the Xing frame is
 * not emitted, and the tag delay counts from the first emitted
 * sample, so drop delay + FC_MP3_DECODER_DELAY at the head and
 * padding - FC_MP3_DECODER_DELAY at the tail (clamped at zero); the
 * total dropped is then exactly delay + padding. A tag that would
 * drop the whole stream is degenerate/hostile and is ignored. */
static void fc_mp3_gapless_trim(const fc_mp3_scan_t *scan, uint64_t total_frames,
                                uint64_t *head_out, uint64_t *tail_out)
{
    uint64_t head;
    uint64_t tail;

    *head_out = 0;
    *tail_out = 0;
    if (!scan->has_lame_trim) {
        return;
    }
    head = (uint64_t)scan->lame_delay + (uint64_t)FC_MP3_DECODER_DELAY;
    tail = (uint64_t)scan->lame_padding > (uint64_t)FC_MP3_DECODER_DELAY
               ? (uint64_t)scan->lame_padding - (uint64_t)FC_MP3_DECODER_DELAY
               : 0;
    if (head + tail >= total_frames) {
        return;
    }
    *head_out = head;
    *tail_out = tail;
}

/* Scan the whole stream: locate frames, validate consistency, and
 * collect frame offsets. On success res->frames is allocated (caller
 * frees with fc_mem_free). */
static fc_status_t fc_mp3_scan(const uint8_t *data, size_t len, fc_mp3_scan_t *res)
{
    fc_status_t err = FC_OK;
    fc_status_t st;
    size_t start;
    size_t eff_end;
    size_t pos;
    size_t cap = 0;
    fc_mp3_header_t first;
    int have_first = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(res, 0, sizeof(*res));
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    start = fc_mp3_skip_id3v2(data, len, &err);
    if (err != FC_OK) {
        return err;
    }
    eff_end = fc_mp3_has_id3v1(data, len) ? len - 128u : len;
    if (start > eff_end) {
        return FC_ERR_INVALID_FORMAT;
    }
    res->start_offset = start;
    res->eff_end = eff_end;

    /* Find the first frame. Prefer a well-formed Layer III header; a
     * well-formed Layer I/II or free-format header means unsupported. */
    pos = start;
    have_first = 0;
    {
        size_t i;
        int found_unsupported = 0;
        for (i = start; i + 4u <= eff_end; i++) {
            fc_mp3_header_t h;
            st = fc_mp3_parse_header(data, eff_end, i, &h);
            if (st == FC_OK) {
                if ((size_t)h.frame_len <= eff_end - i) {
                    first = h;
                    pos = i;
                    have_first = 1;
                    break;
                }
                return FC_ERR_TRUNCATED;
            }
            if (st == FC_ERR_UNSUPPORTED) {
                found_unsupported = 1;
            }
        }
        if (!have_first) {
            return found_unsupported ? FC_ERR_UNSUPPORTED : FC_ERR_INVALID_FORMAT;
        }
    }

    /* Walk frames from the first one. */
    for (;;) {
        fc_mp3_header_t h;
        int is_xing = 0;

        if (pos + 4u > eff_end) {
            break;
        }
        st = fc_mp3_parse_header(data, eff_end, pos, &h);
        if (st == FC_ERR_UNSUPPORTED) {
            fc_mem_free(NULL, res->frames);
            res->frames = NULL;
            return FC_ERR_UNSUPPORTED;
        }
        if (st != FC_OK) {
            /* Resynchronise: scan for the next plausible Layer III frame. */
            size_t i;
            int resynced = 0;
            for (i = pos + 1u; i + 4u <= eff_end; i++) {
                fc_mp3_header_t rh;
                if (fc_mp3_parse_header(data, eff_end, i, &rh) == FC_OK &&
                    (size_t)rh.frame_len <= eff_end - i) {
                    pos = i;
                    resynced = 1;
                    break;
                }
            }
            if (!resynced) {
                break;
            }
            continue;
        }
        if ((size_t)h.frame_len > eff_end - pos) {
            fc_mem_free(NULL, res->frames);
            res->frames = NULL;
            return FC_ERR_TRUNCATED;
        }
        if (!have_first) {
            first = h;
            have_first = 1;
        } else if (h.sample_rate != first.sample_rate || h.channels != first.channels ||
                   h.version_bits != first.version_bits || h.layer != first.layer) {
            fc_mem_free(NULL, res->frames);
            res->frames = NULL;
            return FC_ERR_INVALID_FORMAT;
        }
        if (res->frame_count == 0) {
            is_xing = fc_mp3_is_xing_frame(data, pos + (size_t)h.frame_len, &h, pos);
            if (is_xing &&
                fc_mp3_parse_lame_trim(data, &h, pos, (size_t)h.frame_len,
                                       &res->lame_delay, &res->lame_padding)) {
                res->has_lame_trim = 1;
            }
        }
        if (res->frame_count >= FC_MP3_MAX_SCAN_FRAMES) {
            fc_mem_free(NULL, res->frames);
            res->frames = NULL;
            return FC_ERR_OVERFLOW;
        }
        if (res->frame_count == cap) {
            size_t ncap = 0;
            size_t nbytes = 0;
            fc_mp3_frame_t *nf = NULL;
            if (cap == 0u) {
                ncap = 16u;
            } else if (fc_checked_mul_size(cap, 2u, &ncap) != FC_OK) {
                fc_mem_free(NULL, res->frames);
                res->frames = NULL;
                return FC_ERR_OVERFLOW;
            }
            if (ncap > (size_t)FC_MP3_MAX_SCAN_FRAMES) {
                ncap = (size_t)FC_MP3_MAX_SCAN_FRAMES;
            }
            if (fc_checked_mul_size(ncap, sizeof(fc_mp3_frame_t), &nbytes) != FC_OK) {
                fc_mem_free(NULL, res->frames);
                res->frames = NULL;
                return FC_ERR_OVERFLOW;
            }
            nf = (fc_mp3_frame_t *)fc_mem_realloc(NULL, res->frames, nbytes);
            if (nf == NULL) {
                fc_mem_free(NULL, res->frames);
                res->frames = NULL;
                return FC_ERR_OOM;
            }
            res->frames = nf;
            cap = ncap;
        }
        res->frames[res->frame_count].offset = pos;
        res->frames[res->frame_count].frame_len = h.frame_len;
        res->frames[res->frame_count].is_xing = is_xing;
        res->frame_count++;
        if (!is_xing) {
            res->audio_frames++;
        }
        pos += (size_t)h.frame_len;
    }
    if (res->frame_count == 0 || res->audio_frames == 0) {
        /* A lone Xing frame carries no audio. */
        if (res->frame_count == 0) {
            fc_mem_free(NULL, res->frames);
            res->frames = NULL;
            return FC_ERR_INVALID_FORMAT;
        }
    }
    res->header = first;
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Side information                                                    */
/* ------------------------------------------------------------------ */

static int fc_mp3_long_start(int rate_slot, int band)
{
    int s = 0;
    int i;
    if (band >= 22) {
        return 576;
    }
    if (band < 0) {
        return 0;
    }
    for (i = 0; i < band; i++) {
        s += fc_mp3_sfb_long[rate_slot][i];
    }
    return s;
}

static int fc_mp3_short_start(int rate_slot, int band)
{
    int s = 0;
    int i;
    if (band >= 13) {
        return 192;
    }
    if (band < 0) {
        return 0;
    }
    for (i = 0; i < band; i++) {
        s += fc_mp3_sfb_short[rate_slot][i];
    }
    return s;
}

static int fc_mp3_switch_point(const fc_mp3_header_t *h)
{
    return h->sample_rate == 8000u ? 72 : 36;
}

static int fc_mp3_mixed_long_bands(const fc_mp3_header_t *h)
{
    return h->version_bits == 3 ? 8 : 6;
}

/* Scalefactor slot: kind 0 = long band, kind 1 = short[win][band]. */
typedef struct {
    int kind;
    int band;
    int win;
} fc_mp3_slot_t;

static int fc_mp3_build_slots(const fc_mp3_header_t *h, const fc_mp3_gc_t *gc,
                              fc_mp3_slot_t *slots, int max_slots)
{
    int n = 0;
    int b, w;
    if (gc->block_type != 2) {
        for (b = 0; b < 21 && n < max_slots; b++) {
            slots[n].kind = 0;
            slots[n].band = b;
            slots[n].win = 0;
            n++;
        }
    } else if (!gc->mixed_block_flag) {
        for (b = 0; b < 12 && n < max_slots; b++) {
            for (w = 0; w < 3 && n < max_slots; w++) {
                slots[n].kind = 1;
                slots[n].band = b;
                slots[n].win = w;
                n++;
            }
        }
    } else {
        int nl = fc_mp3_mixed_long_bands(h);
        for (b = 0; b < nl && n < max_slots; b++) {
            slots[n].kind = 0;
            slots[n].band = b;
            slots[n].win = 0;
            n++;
        }
        for (b = 3; b < 12 && n < max_slots; b++) {
            for (w = 0; w < 3 && n < max_slots; w++) {
                slots[n].kind = 1;
                slots[n].band = b;
                slots[n].win = w;
                n++;
            }
        }
    }
    return n;
}

/* LSF slen/partition/preflag decoding for one granule-channel. */
static void fc_mp3_lsf_slen(const fc_mp3_header_t *h, int ch, int mode_ext,
                            int scalefac_compress, int *slen4, int *part_table,
                            int *preflag, int *intensity_scale)
{
    int c = scalefac_compress;
    int is_right = (ch == 1 && (mode_ext & 1));

    *preflag = 0;
    *intensity_scale = 0;
    if (is_right) {
        int cc = c >> 1;
        *intensity_scale = c & 1;
        if (cc < 180) {
            slen4[0] = cc / 36;
            slen4[1] = (cc % 36) / 6;
            slen4[2] = (cc % 36) % 6;
            slen4[3] = 0;
            *part_table = 3;
        } else if (cc < 244) {
            int d = cc - 180;
            slen4[0] = (d % 64) >> 4;
            slen4[1] = (d % 16) >> 2;
            slen4[2] = d % 4;
            slen4[3] = 0;
            *part_table = 4;
        } else {
            int d = cc - 244;
            slen4[0] = d / 3;
            slen4[1] = d % 3;
            slen4[2] = 0;
            slen4[3] = 0;
            *part_table = 5;
        }
    } else if (c < 400) {
        slen4[0] = (c >> 4) / 5;
        slen4[1] = (c >> 4) % 5;
        slen4[2] = (c & 15) >> 2;
        slen4[3] = c & 3;
        *part_table = 0;
    } else if (c < 500) {
        int d = c - 400;
        slen4[0] = (d >> 2) / 5;
        slen4[1] = (d >> 2) % 5;
        slen4[2] = d & 3;
        slen4[3] = 0;
        *part_table = 1;
    } else {
        slen4[0] = (c - 500) / 3;
        slen4[1] = (c - 500) % 3;
        slen4[2] = 0;
        slen4[3] = 0;
        *preflag = 1;
        *part_table = 2;
    }
    (void)h;
}

static int fc_mp3_slot_group(const fc_mp3_slot_t *slot)
{
    int b = slot->band;
    if (b <= 5) {
        return 0;
    }
    if (b <= 10) {
        return 1;
    }
    if (b <= 15) {
        return 2;
    }
    return 3;
}

/* Look up a scalefactor slot in a previous granule (for scfsi copy).
 * Returns 0 when the previous granule has no such slot. */
static int fc_mp3_prev_slot_value(const fc_mp3_header_t *h, const fc_mp3_gc_t *prev,
                                  const fc_mp3_slot_t *slot)
{
    if (slot->kind == 0) {
        if (prev->block_type != 2) {
            return prev->long_scf[slot->band];
        }
        if (prev->mixed_block_flag && slot->band < fc_mp3_mixed_long_bands(h)) {
            return prev->long_scf[slot->band];
        }
        return 0;
    }
    if (prev->block_type == 2) {
        if (!prev->mixed_block_flag || slot->band >= 3) {
            return prev->short_scf[slot->win][slot->band];
        }
    }
    return 0;
}

static fc_status_t fc_mp3_parse_sideinfo(const uint8_t *data, size_t len, size_t pos,
                                         const fc_mp3_header_t *h, fc_mp3_sideinfo_t *si)
{
    fc_mp3_sbits_t br;
    int gr, ch;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(si, 0, sizeof(*si));
    br.data = data + pos;
    br.len = (size_t)h->sideinfo_len;
    br.pos = 0;
    (void)len;

    if (h->version_bits == 3) {
        si->main_data_begin = (int)fc_mp3_sb_get(&br, 9);
        fc_mp3_sb_get(&br, h->channels == 1 ? 5 : 3); /* private bits */
        for (ch = 0; ch < h->channels; ch++) {
            si->scfsi[ch][0] = (int)fc_mp3_sb_get(&br, 4);
            /* scfsi is a 4-bit field per channel; its four bits are the
             * band-group flags. Unpack below by re-reading semantics:
             * bit3 = group0 ... bit0 = group3. */
            {
                int v = si->scfsi[ch][0];
                si->scfsi[ch][0] = (v >> 3) & 1;
                si->scfsi[ch][1] = (v >> 2) & 1;
                si->scfsi[ch][2] = (v >> 1) & 1;
                si->scfsi[ch][3] = v & 1;
            }
        }
    } else {
        si->main_data_begin = (int)fc_mp3_sb_get(&br, 8);
        fc_mp3_sb_get(&br, h->channels == 1 ? 1 : 2); /* private bits */
    }

    for (gr = 0; gr < h->granules; gr++) {
        for (ch = 0; ch < h->channels; ch++) {
            fc_mp3_gc_t *gc = &si->gc[gr][ch];
            gc->part2_3_length = (int)fc_mp3_sb_get(&br, 12);
            gc->big_values = (int)fc_mp3_sb_get(&br, 9);
            gc->global_gain = (int)fc_mp3_sb_get(&br, 8);
            gc->scalefac_compress =
                (int)fc_mp3_sb_get(&br, h->version_bits == 3 ? 4 : 9);
            gc->window_switching = (int)fc_mp3_sb_get(&br, 1);
            if (gc->window_switching) {
                gc->block_type = (int)fc_mp3_sb_get(&br, 2);
                gc->mixed_block_flag = (int)fc_mp3_sb_get(&br, 1);
                gc->table_select[0] = (int)fc_mp3_sb_get(&br, 5);
                gc->table_select[1] = (int)fc_mp3_sb_get(&br, 5);
                gc->table_select[2] = gc->table_select[1];
                gc->subblock_gain[0] = (int)fc_mp3_sb_get(&br, 3);
                gc->subblock_gain[1] = (int)fc_mp3_sb_get(&br, 3);
                gc->subblock_gain[2] = (int)fc_mp3_sb_get(&br, 3);
                if (gc->block_type == 0) {
                    return FC_ERR_INVALID_FORMAT;
                }
            } else {
                gc->block_type = 0;
                gc->mixed_block_flag = 0;
                gc->table_select[0] = (int)fc_mp3_sb_get(&br, 5);
                gc->table_select[1] = (int)fc_mp3_sb_get(&br, 5);
                gc->table_select[2] = (int)fc_mp3_sb_get(&br, 5);
                gc->region0_count = (int)fc_mp3_sb_get(&br, 4);
                gc->region1_count = (int)fc_mp3_sb_get(&br, 3);
            }
            if (h->version_bits == 3) {
                gc->preflag = (int)fc_mp3_sb_get(&br, 1);
            } else {
                int slen4[4], ptab, pre, iscale;
                fc_mp3_lsf_slen(h, ch, h->mode_ext, gc->scalefac_compress, slen4,
                                &ptab, &pre, &iscale);
                gc->preflag = pre;
                gc->intensity_scale = iscale;
            }
            gc->scalefac_scale = (int)fc_mp3_sb_get(&br, 1);
            gc->count1table_select = (int)fc_mp3_sb_get(&br, 1);
            if (gc->big_values > 288) {
                return FC_ERR_INVALID_FORMAT;
            }
        }
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Scalefactors, Huffman decoding, requantization                      */
/* ------------------------------------------------------------------ */

/* Native-order frequency groups for requantization/stereo. */
typedef struct {
    int band;
    int win;     /* short window, or 0 for long */
    int lane;    /* intensity-bound lane: long=0, mixed-long=3, short=win */
    int kind;    /* 0 long, 1 short */
    int start;   /* first native-order line */
    int count;
    int scf;     /* effective scalefactor (top band reuses previous) */
    int raw_scf; /* scalefactor as transmitted (intensity position) */
    int slen;    /* bits of raw_scf (LSF illegal-position detection) */
    int pretab_band; /* band index for pretab, -1 when not applicable */
    int subblock_gain;
} fc_mp3_group_t;

static int fc_mp3_build_groups(const fc_mp3_header_t *h, const fc_mp3_gc_t *gc,
                               fc_mp3_group_t *groups, int max_groups)
{
    int n = 0;
    int b, w;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(groups, 0, sizeof(fc_mp3_group_t) * (size_t)max_groups);
    if (gc->block_type != 2) {
        for (b = 0; b < 22 && n < max_groups; b++) {
            fc_mp3_group_t *g = &groups[n++];
            g->band = b;
            g->win = 0;
            g->lane = 0;
            g->kind = 0;
            g->start = fc_mp3_long_start(h->rate_slot, b);
            g->count = fc_mp3_sfb_long[h->rate_slot][b];
            g->raw_scf = (b < 21) ? gc->long_scf[b] : gc->long_scf[20];
            g->scf = g->raw_scf;
            g->slen = (b < 21) ? gc->long_slen[b] : gc->long_slen[20];
            g->pretab_band = b;
            g->subblock_gain = 0;
        }
    } else if (!gc->mixed_block_flag) {
        for (b = 0; b < 13 && n < max_groups; b++) {
            for (w = 0; w < 3 && n < max_groups; w++) {
                fc_mp3_group_t *g = &groups[n++];
                int width = fc_mp3_sfb_short[h->rate_slot][b];
                g->band = b;
                g->win = w;
                g->lane = w;
                g->kind = 1;
                g->start = 3 * fc_mp3_short_start(h->rate_slot, b) + w * width;
                g->count = width;
                g->raw_scf = (b < 12) ? gc->short_scf[w][b] : gc->short_scf[w][11];
                g->scf = g->raw_scf;
                g->slen = (b < 12) ? gc->short_slen[w][b] : gc->short_slen[w][11];
                g->pretab_band = -1;
                g->subblock_gain = gc->subblock_gain[w];
            }
        }
    } else {
        int nl = fc_mp3_mixed_long_bands(h);
        int sw = fc_mp3_switch_point(h);
        for (b = 0; b < nl && n < max_groups; b++) {
            fc_mp3_group_t *g = &groups[n++];
            g->band = b;
            g->win = 0;
            g->lane = 3;
            g->kind = 0;
            g->start = fc_mp3_long_start(h->rate_slot, b);
            g->count = fc_mp3_sfb_long[h->rate_slot][b];
            g->raw_scf = gc->long_scf[b];
            g->scf = g->raw_scf;
            g->slen = gc->long_slen[b];
            g->pretab_band = b;
            g->subblock_gain = 0;
        }
        for (b = 3; b < 13 && n < max_groups; b++) {
            for (w = 0; w < 3 && n < max_groups; w++) {
                fc_mp3_group_t *g = &groups[n++];
                int width = fc_mp3_sfb_short[h->rate_slot][b];
                g->band = b;
                g->win = w;
                g->lane = w;
                g->kind = 1;
                g->start = sw + 3 * (fc_mp3_short_start(h->rate_slot, b) -
                                     fc_mp3_short_start(h->rate_slot, 3)) +
                           w * width;
                g->count = width;
                g->raw_scf = (b < 12) ? gc->short_scf[w][b] : gc->short_scf[w][11];
                g->scf = g->raw_scf;
                g->slen = (b < 12) ? gc->short_slen[w][b] : gc->short_slen[w][11];
                g->pretab_band = -1;
                g->subblock_gain = gc->subblock_gain[w];
            }
        }
    }
    return n;
}

static double fc_mp3_group_factor(const fc_mp3_gc_t *gc, const fc_mp3_group_t *g)
{
    double gain = (double)(gc->global_gain - 8 * g->subblock_gain - 210) * 0.25;
    double mult = gc->scalefac_scale ? 1.0 : 0.5;
    double scf = (double)g->scf;
    if (gc->preflag && g->pretab_band >= 0 && g->pretab_band < 22) {
        scf += (double)fc_mp3_pretab[g->pretab_band];
    }
    return pow(2.0, gain - mult * scf);
}

/* Read scalefactors for one granule-channel from the main-data bit
 * reader. si/gr/ch identify the granule for scfsi copies. */
static void fc_mp3_read_scalefactors(fc_mp3_bits_t *br, const fc_mp3_header_t *h,
                                     fc_mp3_sideinfo_t *si, int gr, int ch)
{
    fc_mp3_gc_t *gc = &si->gc[gr][ch];
    fc_mp3_slot_t slots[36];
    int nslots = fc_mp3_build_slots(h, gc, slots, 36);
    int slen4[4] = {0, 0, 0, 0};
    int part_table = 0;
    int pre = 0, iscale = 0;
    int i;

    if (h->version_bits == 3) {
        slen4[0] = fc_mp3_slen1_m1[gc->scalefac_compress & 15];
        slen4[1] = fc_mp3_slen2_m1[gc->scalefac_compress & 15];
    } else {
        fc_mp3_lsf_slen(h, ch, h->mode_ext, gc->scalefac_compress, slen4, &part_table,
                        &pre, &iscale);
    }

    for (i = 0; i < nslots; i++) {
        const fc_mp3_slot_t *slot = &slots[i];
        int slen;
        int value;

        if (h->version_bits == 3) {
            if (slot->kind == 0) {
                slen = (slot->band <= 10) ? slen4[0] : slen4[1];
            } else {
                slen = (slot->band <= 5) ? slen4[0] : slen4[1];
            }
        } else {
            int category = (gc->block_type != 2) ? 0 : (gc->mixed_block_flag ? 2 : 1);
            int acc = 0;
            int part;
            slen = 0;
            for (part = 0; part < 4; part++) {
                acc += fc_mp3_lsf_part[part_table][category][part];
                if (i < acc) {
                    slen = slen4[part];
                    break;
                }
            }
        }

        if (h->version_bits == 3 && gr == 1 &&
            si->scfsi[ch][fc_mp3_slot_group(slot)]) {
            value = fc_mp3_prev_slot_value(h, &si->gc[0][ch], slot);
        } else {
            value = (int)fc_mp3_br_get(br, slen);
        }
        if (slot->kind == 0) {
            gc->long_scf[slot->band] = value;
            gc->long_slen[slot->band] = (uint8_t)slen;
        } else {
            gc->short_scf[slot->win][slot->band] = value;
            gc->short_slen[slot->win][slot->band] = (uint8_t)slen;
        }
    }
}

/* Decode one Huffman pair. Returns 0 on success. lut (nullable) is the
 * 512-entry primary table for this table's tree; a hit consumes exactly
 * the codeword length the tree walk below would consume. */
static int fc_mp3_huff_pair(fc_mp3_bits_t *br, int table,
                            const fc_mp3_huff_lut_entry_t lut[512], int *x, int *y)
{
    const fc_mp3_huff_t *ht;
    size_t idx = 0;
    int guard;

    *x = 0;
    *y = 0;
    if (table < 0 || table > 31) {
        return -1;
    }
    ht = &fc_mp3_huff[table];
    if (table == 0) {
        return 0;
    }
    if (ht->tree == NULL) {
        return -1; /* tables 4 and 14 are unused */
    }
    if (lut != NULL) {
        const fc_mp3_huff_lut_entry_t *e = &lut[fc_mp3_br_peek(br, 9)];
        if (e->len != 0) {
            fc_mp3_br_drop(br, e->len);
            *x = e->x;
            *y = e->y;
            return 0;
        }
        /* Longer codeword or invalid path: the walk below decides. */
    }
    for (guard = 0; guard < ht->len + 2; guard++) {
        int16_t e;
        if (idx >= (size_t)ht->len) {
            return -1;
        }
        e = ht->tree[idx++];
        if (e < 0) {
            uint32_t bit = fc_mp3_br_get(br, 1);
            if (bit) {
                idx += (size_t)(-e);
            }
            if (idx > (size_t)ht->len) {
                return -1;
            }
        } else {
            *x = (int)e / 16;
            *y = (int)e % 16;
            return 0;
        }
    }
    return -1;
}

static int fc_mp3_decode_value(fc_mp3_bits_t *br, int *value, int linbits)
{
    int v = *value;
    if (v == 15 && linbits > 0) {
        v += (int)fc_mp3_br_get(br, linbits);
    }
    if (v != 0 && fc_mp3_br_get(br, 1)) {
        v = -v;
    }
    *value = v;
    return 0;
}

/* Huffman-decode the spectral values (part 3) of one granule-channel
 * into is[] (native order). seg_start_bit / seg_bits bound the count1
 * region. Returns 0 on success. */
static int fc_mp3_huffman_decode(fc_mp3_bits_t *br, const fc_mp3_header_t *h,
                                 const fc_mp3_gc_t *gc, int64_t seg_start_bit,
                                 int seg_bits, int32_t is[576],
                                 const fc_mp3_huff_lut_entry_t huff_luts[15][512],
                                 const fc_mp3_count1_lut_entry_t count1_lut[64])
{
    int big2 = gc->big_values * 2;
    int r0, r1;
    int line = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(is, 0, sizeof(int32_t) * 576);
    if (gc->window_switching && gc->block_type == 2) {
        r0 = 3 * fc_mp3_short_start(h->rate_slot, 3);
        r1 = big2;
    } else if (gc->window_switching) {
        r0 = fc_mp3_long_start(h->rate_slot, 8);
        r1 = big2;
    } else {
        r0 = fc_mp3_long_start(h->rate_slot, gc->region0_count + 1);
        r1 = fc_mp3_long_start(h->rate_slot,
                               gc->region0_count + gc->region1_count + 2);
    }
    if (r0 > big2) {
        r0 = big2;
    }
    if (r1 > big2) {
        r1 = big2;
    }
    if (r0 < 0) {
        r0 = 0;
    }
    if (r1 < r0) {
        r1 = r0;
    }

    while (line < big2) {
        int region = (line < r0) ? 0 : ((line < r1) ? 1 : 2);
        int table = gc->table_select[region];
        int x, y, lb;
        {
            int lut_idx = fc_mp3_huff_lut_index(table);
            const fc_mp3_huff_lut_entry_t *lut =
                (huff_luts != NULL && lut_idx >= 0) ? huff_luts[lut_idx] : NULL;
            if (fc_mp3_huff_pair(br, table, lut, &x, &y) != 0) {
                return -1;
            }
        }
        lb = fc_mp3_huff[table].linbits;
        fc_mp3_decode_value(br, &x, lb);
        fc_mp3_decode_value(br, &y, lb);
        if (line < 576) {
            is[line] = x;
        }
        if (line + 1 < 576) {
            is[line + 1] = y;
        }
        line += 2;
    }

    /* Count1 region: quadruples of -1/0/+1 until the segment bits run
     * out or the spectrum is full. */
    while (line < 576) {
        int64_t consumed = br->pos - seg_start_bit;
        int vbits;
        int k;
        if (consumed >= (int64_t)seg_bits) {
            break;
        }
        if (gc->count1table_select == 0) {
            uint32_t acc = 0;
            int len = 0;
            int found = -1;
            if (count1_lut != NULL) {
                const fc_mp3_count1_lut_entry_t *ce = &count1_lut[fc_mp3_br_peek(br, 6)];
                if (ce->len != 0) {
                    fc_mp3_br_drop(br, ce->len);
                    found = ce->pat;
                }
            }
            if (found >= 0) {
                vbits = found;
            } else {
                for (len = 1; len <= 6; len++) {
                    int p;
                    acc = (acc << 1) | fc_mp3_br_get(br, 1);
                    for (p = 0; p < 16; p++) {
                        if (fc_mp3_count1a_len[p] == len && fc_mp3_count1a_code[p] == acc) {
                            found = p;
                            break;
                        }
                    }
                    if (found >= 0) {
                        break;
                    }
                }
            }
            if (found < 0) {
                return -1;
            }
            vbits = found;
        } else {
            uint32_t code = fc_mp3_br_get(br, 4);
            vbits = (int)((~code) & 15u);
        }
        for (k = 0; k < 4 && line < 576; k++) {
            int bit = (vbits >> (3 - k)) & 1;
            int val = bit ? 1 : 0;
            if (bit && fc_mp3_br_get(br, 1)) {
                val = -1;
            }
            is[line++] = val;
        }
    }
    return 0;
}

/* Requantize power table, filled at decoder init with
 * pow((double)i, 4.0 / 3.0) for i in [0, FC_MP3_POW43_SIZE). Cached values
 * are the same libm results the old per-coefficient pow call returned, so
 * a table hit is bit-identical. Magnitudes at or past the table size fall
 * back to the same pow expression. Rewriting pow(x, 4/3) as x * cbrt(x)
 * was considered and skipped: cbrt and pow round differently in libm, so
 * that change would be tolerance-class, not bit-identical. */
#define FC_MP3_POW43_SIZE 8192

static void fc_mp3_requantize(const double pow43[FC_MP3_POW43_SIZE],
                              const fc_mp3_header_t *h, const fc_mp3_gc_t *gc,
                              const int32_t is[576], float xr[576])
{
    fc_mp3_group_t groups[40];
    int ngroups = fc_mp3_build_groups(h, gc, groups, 40);
    int gi, l;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(xr, 0, sizeof(float) * 576);
    for (gi = 0; gi < ngroups; gi++) {
        const fc_mp3_group_t *g = &groups[gi];
        double factor = fc_mp3_group_factor(gc, g);
        for (l = g->start; l < g->start + g->count && l < 576; l++) {
            int32_t v = is[l];
            double mag;
            if (v == 0) {
                xr[l] = 0.0f;
                continue;
            }
            {
                int64_t av = (v < 0) ? -(int64_t)v : (int64_t)v;
                /* av widens through int64_t so the table test cannot
                 * overflow on negation. For every v except INT32_MIN the
                 * fallback converts to the same double the old
                 * (double)(v < 0 ? -v : v) expression produced. INT32_MIN
                 * cannot occur here (see the bound in the wave 11 doc
                 * section) and negating it as int32_t was undefined. */
                mag = (av < FC_MP3_POW43_SIZE) ? pow43[av] : pow((double)av, 4.0 / 3.0);
            }
            xr[l] = (float)((v < 0 ? -mag : mag) * factor);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Stereo processing, reordering, alias reduction                      */
/* ------------------------------------------------------------------ */

static int fc_mp3_is_illegal_pos(const fc_mp3_header_t *h, const fc_mp3_group_t *g)
{
    if (h->version_bits == 3) {
        return g->raw_scf >= 7;
    }
    if (g->slen <= 0) {
        return 0;
    }
    return g->raw_scf == ((1 << g->slen) - 1);
}

static void fc_mp3_stereo(const fc_mp3_header_t *h, const fc_mp3_gc_t *gcl,
                          const fc_mp3_gc_t *gcr, float xr[2][576])
{
    fc_mp3_group_t gl[40], gr[40];
    int nl, nr;
    int bound[4];
    int intensity_enabled, ms_enabled;
    int gi, l, lane;

    if (h->mode != 1 || h->channels != 2) {
        return;
    }
    intensity_enabled = (h->mode_ext & 1) != 0;
    ms_enabled = (h->mode_ext & 2) != 0;
    if (!intensity_enabled && !ms_enabled) {
        return;
    }
    /* MS/intensity require equal block types in both channels. */
    if (gcl->block_type != gcr->block_type ||
        gcl->window_switching != gcr->window_switching ||
        gcl->mixed_block_flag != gcr->mixed_block_flag) {
        return;
    }
    nl = fc_mp3_build_groups(h, gcl, gl, 40);
    nr = fc_mp3_build_groups(h, gcr, gr, 40);
    if (nl != nr) {
        return;
    }

    /* Intensity bound per lane: last band (in the right channel) that
     * has a non-zero line and (LSF) does not carry the illegal
     * intensity position. */
    for (lane = 0; lane < 4; lane++) {
        bound[lane] = -1;
    }
    for (gi = 0; gi < nr; gi++) {
        const fc_mp3_group_t *g = &gr[gi];
        int any = 0;
        for (l = g->start; l < g->start + g->count && l < 576; l++) {
            if (xr[1][l] != 0.0f) {
                any = 1;
                break;
            }
        }
        if (any) {
            if (h->version_bits == 3 || !fc_mp3_is_illegal_pos(h, g)) {
                if (g->band > bound[g->lane]) {
                    bound[g->lane] = g->band;
                }
            }
        }
    }

    for (gi = 0; gi < nl; gi++) {
        const fc_mp3_group_t *g = &gl[gi];
        int is_intensity = intensity_enabled && g->band > bound[g->lane];
        int legal = !fc_mp3_is_illegal_pos(h, g);
        double kl = 1.0, kr = 1.0;

        if (is_intensity && legal) {
            const fc_mp3_group_t *rg = &gr[gi];
            int pos = rg->raw_scf;
            if (h->version_bits == 3) {
                double ratio;
                if (pos < 0) {
                    pos = 0;
                }
                if (pos > 6) {
                    pos = 6;
                }
                ratio = tan((double)pos * FC_MP3_PI / 12.0);
                kl = ratio / (1.0 + ratio);
                kr = 1.0 / (1.0 + ratio);
            } else {
                double i0 = gcr->intensity_scale ? 0.70710678118654752440
                                                 : 0.84089641525371454303;
                if (pos == 0) {
                    kl = 1.0;
                    kr = 1.0;
                } else if (pos & 1) {
                    kl = pow(i0, (pos + 1) / 2.0);
                    kr = 1.0;
                } else {
                    kl = 1.0;
                    kr = pow(i0, pos / 2.0);
                }
            }
            for (l = g->start; l < g->start + g->count && l < 576; l++) {
                float left = xr[0][l];
                xr[0][l] = (float)(left * kl);
                xr[1][l] = (float)(left * kr);
            }
        } else if (ms_enabled) {
            const double inv_sqrt2 = 0.70710678118654752440;
            for (l = g->start; l < g->start + g->count && l < 576; l++) {
                float left = xr[0][l];
                float right = xr[1][l];
                xr[0][l] = (float)((left + right) * inv_sqrt2);
                xr[1][l] = (float)((left - right) * inv_sqrt2);
            }
        }
    }
}

static void fc_mp3_reorder(const fc_mp3_header_t *h, const fc_mp3_gc_t *gc,
                           float xr[576])
{
    float tmp[576];
    int b, k, w;

    if (gc->block_type != 2) {
        return;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(tmp, xr, sizeof(float) * 576);
    if (!gc->mixed_block_flag) {
        for (b = 0; b < 13; b++) {
            int len = fc_mp3_sfb_short[h->rate_slot][b];
            int base = 3 * fc_mp3_short_start(h->rate_slot, b);
            for (k = 0; k < len; k++) {
                for (w = 0; w < 3; w++) {
                    xr[base + 3 * k + w] = tmp[base + w * len + k];
                }
            }
        }
    } else {
        int sw = fc_mp3_switch_point(h);
        int s0 = fc_mp3_short_start(h->rate_slot, 3);
        for (b = 3; b < 13; b++) {
            int len = fc_mp3_sfb_short[h->rate_slot][b];
            int base = sw + 3 * (fc_mp3_short_start(h->rate_slot, b) - s0);
            for (k = 0; k < len; k++) {
                for (w = 0; w < 3; w++) {
                    xr[base + 3 * k + w] = tmp[base + w * len + k];
                }
            }
        }
    }
}

static void fc_mp3_alias_reduce(const fc_mp3_header_t *h, const fc_mp3_gc_t *gc,
                                float xr[576])
{
    float cs[8], ca[8];
    int sb_amount;
    int sb, i;

    for (i = 0; i < 8; i++) {
        double c = (double)fc_mp3_alias_c[i];
        double den = sqrt(1.0 + c * c);
        cs[i] = (float)(1.0 / den);
        ca[i] = (float)(c / den);
    }
    if (gc->block_type != 2) {
        sb_amount = 32;
    } else if (!gc->mixed_block_flag) {
        return;
    } else {
        sb_amount = (h->version_bits != 3 && h->sample_rate == 8000u) ? 4 : 2;
    }
    for (sb = 1; sb < sb_amount; sb++) {
        for (i = 0; i < 8; i++) {
            int lo = 18 * sb - 1 - i;
            int hi = 18 * sb + i;
            float ulo = xr[lo];
            float uhi = xr[hi];
            xr[lo] = ulo * cs[i] - uhi * ca[i];
            xr[hi] = uhi * cs[i] + ulo * ca[i];
        }
    }
}

/* ------------------------------------------------------------------ */
/* IMDCT + synthesis filterbank                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    float cos_long[36][18];
    float cos_short[12][6];
    float synth_n[64][32];
    float synth_d[512];
    float overlap[2][32][18];
    float vbuf[2][1024];
    /* Precomputed at init from the same formulas the hot loops used to
     * evaluate per sample (fc_mp3_long_window, and the short-window sine
     * in fc_mp3_imdct_granule): identical float values, hoisted sin()
     * calls out of the IMDCT loops. Index [bt][i], bt in 0..3. */
    float win_long[4][36];
    float win_short[12];
    fc_mp3_huff_lut_entry_t huff_lut[15][512];
    fc_mp3_count1_lut_entry_t count1_lut[64];
    double pow43[FC_MP3_POW43_SIZE];
} fc_mp3_decoder_t;

static float fc_mp3_long_window(int bt, int i);

/* Build the 9-bit Huffman LUTs and the count1 table-A LUT into dec by
 * simulating the original decoding walks on synthetic prefixes. Built
 * per allocated decoder (no shared mutable state); the cost is a few
 * tens of thousands of table steps once per decode call. */
static void fc_mp3_build_huff_luts(fc_mp3_decoder_t *dec)
{
    int t, p;
    for (t = 0; t < 15; t++) {
        const int16_t *tree = fc_mp3_huff_trees[t].tree;
        int tlen = fc_mp3_huff_trees[t].len;
        for (p = 0; p < 512; p++) {
            fc_mp3_huff_lut_entry_t *e = &dec->huff_lut[t][p];
            size_t idx = 0;
            int consumed = 0;
            e->x = 0;
            e->y = 0;
            e->len = 0;
            for (;;) {
                int16_t ev;
                if (idx >= (size_t)tlen) {
                    break;
                }
                ev = tree[idx++];
                if (ev < 0) {
                    int bit;
                    if (consumed >= 9) {
                        break;
                    }
                    bit = (p >> (8 - consumed)) & 1;
                    consumed++;
                    if (bit) {
                        idx += (size_t)(-ev);
                    }
                    if (idx > (size_t)tlen) {
                        break;
                    }
                } else {
                    e->x = (int16_t)((int)ev / 16);
                    e->y = (int16_t)((int)ev % 16);
                    e->len = (uint8_t)consumed;
                    break;
                }
            }
        }
    }
    for (p = 0; p < 64; p++) {
        dec->count1_lut[p].pat = -1;
        dec->count1_lut[p].len = 0;
    }
    for (p = 0; p < 16; p++) {
        int len = fc_mp3_count1a_len[p];
        int code = fc_mp3_count1a_code[p];
        int suffixes = 1 << (6 - len);
        int s;
        if (len <= 0 || len > 6 || code >= (1 << len)) {
            continue;
        }
        for (s = 0; s < suffixes; s++) {
            int idx = (code << (6 - len)) | s;
            if (dec->count1_lut[idx].len != 0 && dec->count1_lut[idx].pat != p) {
                dec->count1_lut[idx].pat = -1;
                dec->count1_lut[idx].len = 0;
            } else {
                dec->count1_lut[idx].pat = (int16_t)p;
                dec->count1_lut[idx].len = (uint8_t)len;
            }
        }
    }
}

static void fc_mp3_decoder_init(fc_mp3_decoder_t *dec)
{
    int i, k;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dec, 0, sizeof(*dec));
    for (i = 0; i < 36; i++) {
        for (k = 0; k < 18; k++) {
            dec->cos_long[i][k] = (float)cos(FC_MP3_PI / 72.0 *
                                             (double)(2 * i + 1 + 18) *
                                             (double)(2 * k + 1));
        }
    }
    for (i = 0; i < 12; i++) {
        for (k = 0; k < 6; k++) {
            dec->cos_short[i][k] =
                (float)cos(FC_MP3_PI / 24.0 * (double)(2 * i + 1 + 6) *
                           (double)(2 * k + 1));
        }
    }
    for (i = 0; i < 64; i++) {
        for (k = 0; k < 32; k++) {
            dec->synth_n[i][k] = (float)cos((double)(16 + i) * (double)(2 * k + 1) *
                                            FC_MP3_PI / 64.0);
        }
    }
    for (i = 0; i < 257; i++) {
        dec->synth_d[i] = (float)fc_mp3_dtab[i] / 65536.0f;
    }
    for (i = 1; i < 256; i++) {
        dec->synth_d[512 - i] = (i % 64 == 0) ? dec->synth_d[i] : -dec->synth_d[i];
    }
    for (i = 0; i < 4; i++) {
        for (k = 0; k < 36; k++) {
            dec->win_long[i][k] = fc_mp3_long_window(i, k);
        }
    }
    for (i = 0; i < 12; i++) {
        dec->win_short[i] = (float)sin(FC_MP3_PI / 12.0 * ((double)i + 0.5));
    }
    for (i = 0; i < FC_MP3_POW43_SIZE; i++) {
        dec->pow43[i] = pow((double)i, 4.0 / 3.0);
    }
    fc_mp3_build_huff_luts(dec);
}

/* Long-block IMDCT window value for block type bt at output i (36). */
static float fc_mp3_long_window(int bt, int i)
{
    if (bt == 1) { /* start */
        if (i < 18) {
            return (float)sin(FC_MP3_PI / 36.0 * ((double)i + 0.5));
        }
        if (i < 24) {
            return 1.0f;
        }
        if (i < 30) {
            return (float)sin(FC_MP3_PI / 12.0 * ((double)(i - 18) + 0.5));
        }
        return 0.0f;
    }
    if (bt == 3) { /* stop */
        if (i < 6) {
            return 0.0f;
        }
        if (i < 12) {
            return (float)sin(FC_MP3_PI / 12.0 * ((double)(i - 6) + 0.5));
        }
        if (i < 18) {
            return 1.0f;
        }
        return (float)sin(FC_MP3_PI / 36.0 * ((double)i + 0.5));
    }
    return (float)sin(FC_MP3_PI / 36.0 * ((double)i + 0.5));
}

/* Run IMDCT+overlap for one granule-channel, producing the 32x18
 * subband sample matrix (before frequency inversion+synthesis). */
static void fc_mp3_imdct_granule(fc_mp3_decoder_t *dec, int ch, const fc_mp3_header_t *h,
                                 const fc_mp3_gc_t *gc, const float xr[576],
                                 float sb_samples[32][18])
{
    int sb, i, k, w;
    int long_subbands;

    if (gc->block_type != 2) {
        long_subbands = 32;
    } else if (gc->mixed_block_flag) {
        long_subbands = fc_mp3_switch_point(h) / 18;
    } else {
        long_subbands = 0;
    }

    for (sb = 0; sb < 32; sb++) {
        float z[36];
        /* Hoisted bases only: the k-ascending accumulation order (and
         * hence every float partial sum) is unchanged from before. */
        const float *xr_sb = xr + sb * 18;
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(z, 0, sizeof(z));
        if (sb < long_subbands) {
            int bt = (gc->block_type == 2) ? 0 : gc->block_type;
            const float *win = dec->win_long[bt];
            for (i = 0; i < 36; i++) {
                float acc = 0.0f;
                const float *cos_row = dec->cos_long[i];
                for (k = 0; k < 18; k++) {
                    acc += xr_sb[k] * cos_row[k];
                }
                z[i] = acc * win[i];
            }
        } else {
            for (w = 0; w < 3; w++) {
                const float *xr_w = xr_sb + w;
                for (i = 0; i < 12; i++) {
                    float acc = 0.0f;
                    const float *cos_row = dec->cos_short[i];
                    for (k = 0; k < 6; k++) {
                        acc += xr_w[3 * k] * cos_row[k];
                    }
                    z[6 + 6 * w + i] += acc * dec->win_short[i];
                }
            }
        }
        for (i = 0; i < 18; i++) {
            float out = z[i] + dec->overlap[ch][sb][i];
            dec->overlap[ch][sb][i] = z[18 + i];
            if ((sb & 1) && (i & 1)) {
                out = -out;
            }
            sb_samples[sb][i] = out;
        }
    }
}

/* One synthesis-filterbank step: 32 subband samples -> 32 PCM samples. */
static void fc_mp3_synth_step(fc_mp3_decoder_t *dec, int ch, const float s[32],
                              float out[32])
{
    float *v = dec->vbuf[ch];
    const float *synth_d = dec->synth_d;
    float u[512];
    float wbuf[512];
    int i, j, k;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memmove(v + 64, v, sizeof(float) * (1024u - 64u));
    for (i = 0; i < 64; i++) {
        float acc = 0.0f;
        const float *nrow = dec->synth_n[i];
        for (k = 0; k < 32; k++) {
            acc += nrow[k] * s[k];
        }
        v[i] = acc;
    }
    for (i = 0; i < 8; i++) {
        for (j = 0; j < 32; j++) {
            u[64 * i + j] = v[128 * i + j];
            u[64 * i + 32 + j] = v[128 * i + 96 + j];
        }
    }
    for (i = 0; i < 512; i++) {
        wbuf[i] = u[i] * synth_d[i];
    }
    for (j = 0; j < 32; j++) {
        float acc = 0.0f;
        for (i = 0; i < 16; i++) {
            acc += wbuf[j + 32 * i];
        }
        out[j] = acc;
    }
}

static int16_t fc_mp3_to_s16(float x)
{
    double d = (double)x * 32768.0;
    long v;
    if (!(d > -40000.0 && d < 40000.0)) { /* also catches NaN */
        if (d != d) {
            return 0;
        }
        return d > 0 ? 32767 : -32768;
    }
    v = lround(d);
    if (v > 32767) {
        v = 32767;
    } else if (v < -32768) {
        v = -32768;
    }
    return (int16_t)v;
}

static void fc_mp3_store_s16le(uint8_t *p, int16_t v)
{
    uint16_t u = (uint16_t)v;
    p[0] = (uint8_t)(u & 0xFFu);
    p[1] = (uint8_t)((u >> 8) & 0xFFu);
}

/* ------------------------------------------------------------------ */
/* Reservoir + frame decode                                            */
/* ------------------------------------------------------------------ */

/* Reservoir compaction bounds. main_data_begin is 9 bits in MPEG-1
 * and 8 bits in MPEG-2/2.5, so a frame can reference at most 511 bytes
 * before its own main_data. Compaction between frames therefore keeps
 * only the last 511 appended bytes; everything older is never read
 * again. The start cursor advances over that dead prefix cheaply and
 * the buffer is memmoved back to the front only once the cursor passes
 * FC_MP3_RESERVOIR_COMPACT_THRESHOLD, which amortises the copy.
 * FC_MP3_RESERVOIR_MAX_UNCONSUMED is a hard ceiling on live bytes
 * (len - start): a legitimate frame holds at most the 511-byte
 * lookback plus one frame of main_data (under 6 KiB for any
 * header the tables can produce), so 64 KiB is generous headroom and
 * anything past it means the append/compaction accounting is broken
 * or the stream is corrupt. */
#define FC_MP3_RESERVOIR_LOOKBACK 511u
#define FC_MP3_RESERVOIR_COMPACT_THRESHOLD 65536u
#define FC_MP3_RESERVOIR_MAX_UNCONSUMED (64u * 1024u)

typedef struct {
    uint8_t *data;
    size_t len;   /* physical end of appended data */
    size_t cap;
    size_t start; /* physical offset of the oldest byte still needed */
} fc_mp3_reservoir_t;

static fc_status_t fc_mp3_reservoir_append(fc_mp3_reservoir_t *res, const uint8_t *src,
                                           size_t n)
{
    size_t needed = 0;
    if (fc_checked_add_size(res->len, n, &needed) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    if (needed - res->start > (size_t)FC_MP3_RESERVOIR_MAX_UNCONSUMED) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (needed > res->cap) {
        size_t ncap = res->cap ? res->cap : 4096u;
        uint8_t *nd;
        while (ncap < needed) {
            size_t doubled = 0;
            if (fc_checked_mul_size(ncap, 2u, &doubled) != FC_OK) {
                return FC_ERR_OVERFLOW;
            }
            ncap = doubled;
        }
        nd = (uint8_t *)fc_mem_realloc(NULL, res->data, ncap);
        if (nd == NULL) {
            return FC_ERR_OOM;
        }
        res->data = nd;
        res->cap = ncap;
    }
    if (n > 0 && res->data == NULL) {
        return FC_ERR_INTERNAL;
    }
    if (n > 0) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(res->data + res->len, src, n);
        res->len += n;
    }
    return FC_OK;
}

/* Advance the start cursor past bytes no future frame can reference
 * (see FC_MP3_RESERVOIR_LOOKBACK) and, past the threshold, memmove the
 * retained suffix to the front. Called between frames only, never
 * mid-frame: the current frame may still need bytes up to 511 bytes
 * before its own main_data start. */
static void fc_mp3_reservoir_compact(fc_mp3_reservoir_t *res)
{
    size_t drop;
    size_t keep;
    if (res->len <= (size_t)FC_MP3_RESERVOIR_LOOKBACK) {
        return;
    }
    drop = res->len - (size_t)FC_MP3_RESERVOIR_LOOKBACK;
    if (drop > res->start) {
        res->start = drop;
    }
    if (res->start > (size_t)FC_MP3_RESERVOIR_COMPACT_THRESHOLD ||
        res->start == res->len) {
        keep = res->len - res->start;
        if (keep > 0u && res->data != NULL) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memmove(res->data, res->data + res->start, keep);
        }
        res->len = keep;
        res->start = 0u;
    }
}

/* Decode one granule (both channels) from the reservoir bit reader. */
static fc_status_t fc_mp3_decode_granule(fc_mp3_bits_t *br, fc_mp3_decoder_t *dec,
                                         const fc_mp3_header_t *h,
                                         fc_mp3_sideinfo_t *si, int gr,
                                         int64_t frame_bit_start, int64_t *seg_offset,
                                         uint8_t *out_data, uint64_t out_frame_pos,
                                         int channels)
{
    float xr[2][576];
    int ch;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(xr, 0, sizeof(xr));
    for (ch = 0; ch < channels; ch++) {
        fc_mp3_gc_t *gc = &si->gc[gr][ch];
        int32_t is[576];
        int64_t seg_start = frame_bit_start + *seg_offset;
        br->pos = seg_start;
        fc_mp3_read_scalefactors(br, h, si, gr, ch);
        if (fc_mp3_huffman_decode(br, h, gc, seg_start, gc->part2_3_length, is,
                                  (const fc_mp3_huff_lut_entry_t (*)[512])dec->huff_lut,
                                  dec->count1_lut) != 0) {
            return FC_ERR_INVALID_FORMAT;
        }
        fc_mp3_requantize(dec->pow43, h, gc, is, xr[ch]);
        *seg_offset += (int64_t)gc->part2_3_length;
    }

    if (channels == 2) {
        fc_mp3_stereo(h, &si->gc[gr][0], &si->gc[gr][1], xr);
    }
    for (ch = 0; ch < channels; ch++) {
        float sb_samples[32][18];
        float pcm[576];
        int t, j;
        fc_mp3_reorder(h, &si->gc[gr][ch], xr[ch]);
        fc_mp3_alias_reduce(h, &si->gc[gr][ch], xr[ch]);
        fc_mp3_imdct_granule(dec, ch, h, &si->gc[gr][ch], xr[ch], sb_samples);
        for (t = 0; t < 18; t++) {
            float s[32];
            float o[32];
            for (j = 0; j < 32; j++) {
                s[j] = sb_samples[j][t];
            }
            fc_mp3_synth_step(dec, ch, s, o);
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(pcm + (size_t)t * 32u, o, sizeof(float) * 32);
        }
        for (t = 0; t < 576; t++) {
            int16_t v = fc_mp3_to_s16(pcm[t]);
            size_t off = ((size_t)(out_frame_pos + (uint64_t)t) * (size_t)channels +
                          (size_t)ch) *
                         2u;
            fc_mp3_store_s16le(out_data + off, v);
        }
    }
    return FC_OK;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

static void fc_mp3_copy_tag_field(char *dst, size_t dst_size, const uint8_t *src,
                                  size_t src_len)
{
    size_t n = 0;
    while (n < src_len && src[n] != 0) {
        n++;
    }
    while (n > 0 && (src[n - 1] == ' ' || src[n - 1] == 0)) {
        n--;
    }
    if (n >= dst_size) {
        n = dst_size - 1;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void fc_mp3_fill_id3v1(const uint8_t *data, size_t len,
                              fc_audio_metadata_t *meta)
{
    const uint8_t *tag;
    size_t comment_len;
    uint32_t year = 0;
    int i;

    fc_audio_metadata_init(meta);
    if (!fc_mp3_has_id3v1(data, len)) {
        return;
    }
    tag = data + len - 128u;
    fc_mp3_copy_tag_field(meta->title, sizeof(meta->title), tag + 3, 30);
    fc_mp3_copy_tag_field(meta->artist, sizeof(meta->artist), tag + 33, 30);
    fc_mp3_copy_tag_field(meta->album, sizeof(meta->album), tag + 63, 30);
    for (i = 0; i < 4; i++) {
        uint8_t c = tag[93 + i];
        if (c >= '0' && c <= '9') {
            year = year * 10u + (uint32_t)(c - '0');
        } else {
            break;
        }
    }
    meta->year = year;
    comment_len = 30;
    if (tag[125] == 0 && tag[126] != 0) {
        comment_len = 28;
    }
    fc_mp3_copy_tag_field(meta->comment, sizeof(meta->comment), tag + 97, comment_len);
}

fc_status_t fc_mp3_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                         fc_audio_metadata_t *meta)
{
    fc_mp3_scan_t scan;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (meta != NULL) {
        fc_mp3_fill_id3v1(data, len, meta);
    }
    st = fc_mp3_scan(data, len, &scan);
    if (st != FC_OK) {
        return st;
    }
    out->sample_rate = scan.header.sample_rate;
    out->channels = (uint32_t)scan.header.channels;
    out->frames = (uint64_t)scan.audio_frames * (uint64_t)scan.header.samples_frame;
    {
        uint64_t head = 0;
        uint64_t tail = 0;
        fc_mp3_gapless_trim(&scan, out->frames, &head, &tail);
        out->frames -= head + tail;
    }
    out->format = FC_AUDIO_FMT_S16;
    out->bits_per_sample = 16;
    out->duration_seconds = out->sample_rate
                                ? (double)out->frames / (double)out->sample_rate
                                : 0.0;
    fc_mem_free(NULL, scan.frames);
    return FC_OK;
}

fc_status_t fc_mp3_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)
{
    fc_mp3_scan_t scan;
    fc_mp3_reservoir_t reservoir;
    fc_mp3_decoder_t *dec = NULL;
    fc_audio_buffer_t *buf = NULL;
    fc_status_t st;
    uint64_t total_frames;
    size_t fi;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_mp3_scan(data, len, &scan);
    if (st != FC_OK) {
        return st;
    }
    total_frames = (uint64_t)scan.audio_frames * (uint64_t)scan.header.samples_frame;
    if (total_frames > FC_AUDIO_MAX_FRAMES) {
        fc_mem_free(NULL, scan.frames);
        return FC_ERR_OVERFLOW;
    }
    st = fc_audio_create(scan.header.sample_rate, (uint32_t)scan.header.channels,
                         FC_AUDIO_FMT_S16, total_frames, &buf);
    if (st != FC_OK) {
        fc_mem_free(NULL, scan.frames);
        return st;
    }
    dec = (fc_mp3_decoder_t *)fc_mem_calloc(NULL, 1, sizeof(*dec));
    if (dec == NULL) {
        fc_audio_destroy(buf);
        fc_mem_free(NULL, scan.frames);
        return FC_ERR_OOM;
    }
    fc_mp3_decoder_init(dec);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&reservoir, 0, sizeof(reservoir));

    {
        uint64_t out_frame_pos = 0;
        for (fi = 0; fi < scan.frame_count; fi++) {
            fc_mp3_frame_t *fr = &scan.frames[fi];
            fc_mp3_header_t h;
            fc_mp3_sideinfo_t si;
            size_t main_off;
            size_t main_len;
            size_t reservoir_before;
            fc_mp3_bits_t br;
            int64_t frame_bit_start;
            int64_t seg_offset = 0;
            int gr;

            st = fc_mp3_parse_header(data, scan.eff_end, fr->offset, &h);
            if (st != FC_OK) {
                goto fail;
            }
            main_off = fr->offset + 4u + (h.crc_present ? 2u : 0u) +
                       (size_t)h.sideinfo_len;
            main_len = (size_t)h.frame_len - (main_off - fr->offset);
            reservoir_before = reservoir.len;
            st = fc_mp3_reservoir_append(&reservoir, data + main_off, main_len);
            if (st != FC_OK) {
                goto fail;
            }
            if (fr->is_xing) {
                fc_mp3_reservoir_compact(&reservoir);
                continue; /* reservoir timing only; no samples emitted */
            }
            st = fc_mp3_parse_sideinfo(data, len, fr->offset + 4u +
                                                    (h.crc_present ? 2u : 0u),
                                      &h, &si);
            if (st != FC_OK) {
                goto fail;
            }
            if (si.main_data_begin < 0 ||
                (size_t)si.main_data_begin > reservoir_before + main_len) {
                /* Reservoir does not reach back far enough: the bits
                 * before the reservoir read as zero via negative pos. */
            }
            frame_bit_start = ((int64_t)reservoir_before -
                               (int64_t)si.main_data_begin) *
                              8;

            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(&br, 0, sizeof(br));
            br.data = reservoir.data;
            br.len = reservoir.len;

            for (gr = 0; gr < h.granules; gr++) {
                st = fc_mp3_decode_granule(&br, dec, &h, &si, gr, frame_bit_start,
                                           &seg_offset, buf->data, out_frame_pos,
                                           h.channels);
                if (st != FC_OK) {
                    goto fail;
                }
                out_frame_pos += 576u;
            }
            fc_mp3_reservoir_compact(&reservoir);
        }
    }

    /* Gapless trim: drop encoder delay (+ decoder priming) at the head
     * and encoder padding (- decoder priming) at the tail, shifting the
     * kept samples to the start of the buffer. No-op without a valid
     * LAME-extension tag (plain Xing/Info, VBRI-only, zeroed or short
     * tag), in which case the untrimmed stream is returned. */
    {
        uint64_t head = 0;
        uint64_t tail = 0;

        fc_mp3_gapless_trim(&scan, total_frames, &head, &tail);
        if ((head + tail) > 0u && buf->data != NULL) {
            uint64_t kept = total_frames - head - tail;
            size_t skip_bytes =
                (size_t)(head * (uint64_t)buf->channels) * 2u;
            size_t kept_bytes = (size_t)(kept * (uint64_t)buf->channels) * 2u;

            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memmove(buf->data, buf->data + skip_bytes, kept_bytes);
            buf->frames = kept;
            buf->data_size = kept_bytes;
        }
    }

    fc_mem_free(NULL, reservoir.data);
    fc_mem_free(NULL, dec);
    fc_mem_free(NULL, scan.frames);
    *out = buf;
    return FC_OK;

fail:
    fc_mem_free(NULL, reservoir.data);
    fc_mem_free(NULL, dec);
    fc_mem_free(NULL, scan.frames);
    fc_audio_destroy(buf);
    return st;
}

fc_status_t fc_mp3_decode_file(const char *path, fc_audio_buffer_t **out)
{
    FILE *fp;
    long sz_long;
    size_t sz;
    uint8_t *data = NULL;
    fc_status_t st;

    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    fp = fopen(path, "rb");
    if (fp == NULL) {
        return FC_ERR_IO;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return FC_ERR_IO;
    }
    sz_long = ftell(fp);
    if (sz_long < 0) {
        fclose(fp);
        return FC_ERR_IO;
    }
    sz = (size_t)sz_long;
    if (sz > FC_MP3_MAX_FILE_SIZE) {
        fclose(fp);
        return FC_ERR_OVERFLOW;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return FC_ERR_IO;
    }
    if (sz > 0) {
        data = (uint8_t *)fc_mem_alloc(NULL, sz);
        if (data == NULL) {
            fclose(fp);
            return FC_ERR_OOM;
        }
        if (fread(data, 1, sz, fp) != sz) {
            fc_mem_free(NULL, data);
            fclose(fp);
            return FC_ERR_IO;
        }
    }
    fclose(fp);
    st = fc_mp3_decode(data, sz, out);
    fc_mem_free(NULL, data);
    return st;
}
