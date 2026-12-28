#include "framecore/fc_jpeg.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_thread.h"

#include "../simd/fc_k_dct.h"

/* Skip the thread pool for tiny images: below this many MCU rows the
   FDCT/IDCT phase runs serially (still through the SIMD kernels). */
#define JPEG_PARALLEL_MIN_MCU_ROWS 4u

/* Below this many MCUs in a row the per-row IDCT phase runs serially. */
#define JPEG_PARALLEL_MIN_MCUS_PER_ROW 16u

/* Peak decode-memory ceiling (#5): planes + one MCU row of int32
   coefficients + output image, estimated with checked arithmetic
   before any plane is allocated; an estimate above this is rejected
   with FC_ERR_OVERFLOW. 768 MiB admits the largest image
   fc_image_validate_dimensions allows (16384 per dimension, 64Mpx:
   e.g. 16384x4096 4:4:4 needs ~192 MiB of planes + ~192 MiB of
   RGB24 output + a few MiB of row coefficients, ~387 MiB total)
   with headroom for MCU-grid padding, so it is a backstop if those
   caps ever grow rather than a limit any currently-legal image hits.
   The full-frame coefficient buffer that used to be allocated here
   (768 MiB on its own for that same image, ~960 MiB with planes)
   is gone: decode now holds coefficients for one MCU row only. */
#define FC_JPEG_MAX_DECODE_BYTES ((size_t)768u * 1024u * 1024u)

/* Baseline JPEG (ITU T.81): SOF0 only, Huffman, 8-bit samples.
   Decode: 1 or 3 components, sampling factors 1..2 per axis,
   restart markers. Encode: 4:4:4 (or grayscale), standard
   Annex K tables, quality 1..100. */

/* Handbook tables are laid out one row per line; do not reflow. */
/* clang-format off */
static const uint8_t kZigzag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

/* Standard quantization tables, natural (raster) order. */
static const uint8_t kQuantLum[64] = {
    16, 11, 10, 16, 24,  40,  51,  61,
    12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,
    14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68, 109, 103,  77,
    24, 35, 55, 64, 81, 104, 113,  92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103,  99
};
static const uint8_t kQuantChrom[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

/* Annex K Huffman specs: code counts per length (1..16) and symbols. */
static const uint8_t kBitsDcLum[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t kValsDcLum[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t kBitsDcChrom[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t kValsDcChrom[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t kBitsAcLum[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125};
static const uint8_t kValsAcLum[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
    0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16,
    0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79,
    0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
    0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4,
    0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa
};
static const uint8_t kBitsAcChrom[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119};
static const uint8_t kValsAcChrom[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21,
    0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34,
    0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38,
    0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78,
    0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96,
    0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
    0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2,
    0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9,
    0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa
};

typedef struct {
    const uint8_t *bits;
    const uint8_t *vals;
    int nvals;
} huff_spec_t;

/* Order: 0 lum DC, 1 lum AC, 2 chrom DC, 3 chrom AC. */
static const huff_spec_t kHuffSpecs[4] = {
    {kBitsDcLum, kValsDcLum, 12},
    {kBitsAcLum, kValsAcLum, 162},
    {kBitsDcChrom, kValsDcChrom, 12},
    {kBitsAcChrom, kValsAcChrom, 162}
};
/* clang-format on */

/* Round to nearest (the same v + 0.5 double as floor(v + 0.5)
   before), then clamp, without a floor() call per sample. The
   tests run on the already-rounded sum r, so they match the old
   floor form at every boundary, including r values that round up
   to exactly 1.0 or 255.0: r < 1.0 means floor(r) <= 0 and clamps
   to 0, r >= 255.0 means floor(r) >= 255 and clamps to 255, and in
   between 1.0 <= r < 255.0 truncation toward zero equals floor for
   a positive r, giving the same byte. +/-inf take the two clamp
   branches as before; NaN falls through to the cast exactly as it
   did through the old comparisons (unreachable for the bounded
   inputs here). */
static inline uint8_t clamp_round_255(double v)
{
    double r = v + 0.5;
    if (r < 1.0) {
        return 0;
    }
    if (r >= 255.0) {
        return 255;
    }
    return (uint8_t)r;
}

/* Quantize an unscaled FDCT result (fc_k_fdct8x8 output, natural
   order) in place of the original double fdct_quantize tail: the
   0.25*C(u)*C(v) factor now lives in the kernel, so this is just
   round-to-nearest of fdct/qt, truncation toward zero as before. */
static void quantize_fdct(const float fdct[64], const uint8_t qt[64], int32_t coeff[64])
{
    int i;
    for (i = 0; i < 64; ++i) {
        float q = fdct[i] / (float)qt[i];
        if (q >= 0.0f) {
            coeff[i] = (int32_t)(q + 0.5f);
        } else {
            coeff[i] = (int32_t)(q - 0.5f);
        }
    }
}

/* ------------------------------- decoder ------------------------------- */

/* 10-bit primary Huffman lookup, built at SOS from the canonical
   codes already in huff_table_t (9-bit in wave 10, widened in
   wave 11). Codes longer than 10 bits have no entry and fall back
   to the bit-by-bit walk below. */
#define FC_JPEG_HUFF_LUT_BITS 10u
#define FC_JPEG_HUFF_LUT_SIZE (1u << FC_JPEG_HUFF_LUT_BITS)
#define FC_JPEG_HUFF_LUT_HISTORY 16u

typedef struct {
    uint8_t sym;
    uint8_t len; /* 0 = no code of <= LUT bits under this prefix */
} huff_lut_entry_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos; /* file offset of the next byte to load into acc */
    /* Top-aligned accumulator: the next stream bit is bit 63.
       avail_bits counts the real bits loaded into acc; bits below
       them in a peeked 64-bit window are zero padding, never
       consumable. Consume is refused (via the fill error) when it
       would pass avail_bits, exactly as the old per-bit reader
       failed when it ran out of entropy bytes. */
    uint64_t acc;
    int avail_bits;
    /* File offset just past each loaded logical byte, ring indexed
       by load sequence. A peek may load bytes the next symbol does
       not consume; br_expect_restart rewinds pos over the whole
       unconsumed bytes using this history, so it sees exactly the
       position the old reader (which loaded bytes only on demand)
       would have seen. nloads and start_pos reset at each restart
       boundary, and the accumulator holds at most 8 bytes, well
       inside the 16-entry ring. */
    size_t load_ends[FC_JPEG_HUFF_LUT_HISTORY];
    size_t nloads;
    size_t start_pos; /* pos when nloads was last reset */
    /* Set once a load fails at the current pos (end of buffer or a
       marker where entropy data was expected). Data is immutable
       and pos does not move on failure, so retrying would return
       the same status; caching it keeps a long 0xFF run at a
       truncated end from being rescanned on every peek. Cleared
       when pos is reset at a restart boundary. */
    int fill_blocked;
    fc_status_t fill_err;
} bit_reader_t;

typedef struct {
    uint8_t symbols[256];
    uint16_t codes[256];
    uint8_t lens[256];
    int nsyms;
    int defined;
    huff_lut_entry_t lut[FC_JPEG_HUFF_LUT_SIZE];
    int lut_valid; /* cleared on (re)definition, set by SOS build */
    /* Per-length canonical ranges for the slow walk (wave 11):
       symbols of one length occupy the contiguous index range
       [len_first_idx[len], +len_count[len]) with consecutive codes
       starting at len_first_code[len], so a code of that length
       resolves arithmetically instead of by scanning every symbol
       per bit. huff_build_lut verifies that contiguity and clears
       range_valid if it does not hold, which keeps the old scan. */
    uint16_t len_first_code[17];
    uint16_t len_first_idx[17];
    uint16_t len_count[17];
    int range_valid; /* cleared on (re)definition, set by SOS build */
} huff_table_t;

typedef struct {
    uint8_t id;
    uint8_t h;
    uint8_t v;
    uint8_t qid;
    uint8_t dc_id;
    uint8_t ac_id;
    uint8_t *plane;
    size_t plane_stride; /* samples per row (= blocks_x*8) */
    size_t plane_h;      /* samples per column (= blocks_y*8) */
    int64_t dc_pred;
} jpeg_comp_t;

/* Parallel IDCT phase (decode): entropy coding fills coeffs[] in
   sequential MCU order for a single MCU row; this recovers each
   block's plane position from its MCU column (the fc_parallel_for
   range over the row) and dequantizes + IDCTs it. coeffs[] is
   row-local: block (mx,ci,vv,hh) sits at
   mx*per_mcu + comp_offset[ci] + vv*h+hh within the row, and the
   row's absolute MCU row is row_y. comp_offset[ci] is block ci's
   offset within one MCU. */
typedef struct {
    jpeg_comp_t *comps;
    int ncomp;
    const int32_t *coeffs; /* one MCU row, sequential MCU order, 64/block */
    const uint32_t *quant; /* [4][64] flattened */
    uint32_t mcus_x;
    uint32_t per_mcu;
    uint32_t comp_offset[3];
    uint32_t row_y;
} jpeg_idct_ctx_t;

static void jpeg_idct_range(void *vctx, size_t begin, size_t end)
{
    jpeg_idct_ctx_t *ctx = (jpeg_idct_ctx_t *)vctx;
    size_t mx_sz;
    for (mx_sz = begin; mx_sz < end; ++mx_sz) {
        uint32_t mx = (uint32_t)mx_sz;
        uint32_t my = ctx->row_y;
        int ci;
        for (ci = 0; ci < ctx->ncomp; ++ci) {
            jpeg_comp_t *comp = &ctx->comps[ci];
            uint32_t vv;
            uint32_t hh;
            for (vv = 0; vv < (uint32_t)comp->v; ++vv) {
                for (hh = 0; hh < (uint32_t)comp->h; ++hh) {
                    uint32_t bx = mx * (uint32_t)comp->h + hh;
                    uint32_t by = my * (uint32_t)comp->v + vv;
                    size_t seq = (size_t)mx * (size_t)ctx->per_mcu +
                                 (size_t)ctx->comp_offset[ci] +
                                 (size_t)(vv * (uint32_t)comp->h + hh);
                    const int32_t *coeff = &ctx->coeffs[seq * 64u];
                    const uint32_t *qt = &ctx->quant[(size_t)comp->qid * 64u];
                    float freq[64];
                    float spatial[64];
                    size_t base;
                    int k;
                    int yy;
                    int xx;
                    for (k = 0; k < 64; ++k) {
                        freq[k] = (float)coeff[k] * (float)qt[k];
                    }
                    fc_k_idct8x8(freq, spatial);
                    base = (size_t)by * 8u * comp->plane_stride + (size_t)bx * 8u;
                    for (yy = 0; yy < 8; ++yy) {
                        uint8_t *dst = comp->plane + base + (size_t)yy * comp->plane_stride;
                        const float *srow = &spatial[yy * 8];
                        for (xx = 0; xx < 8; ++xx) {
                            dst[xx] = clamp_round_255((double)srow[xx] + 128.0);
                        }
                    }
                }
            }
        }
    }
}

static fc_status_t br_fill_byte(bit_reader_t *br, uint8_t *out)
{
    for (;;) {
        uint8_t b;
        size_t p;
        uint8_t nb;
        if (br->pos >= br->len) {
            return FC_ERR_TRUNCATED;
        }
        b = br->data[br->pos];
        if (b != 0xFF) {
            br->pos += 1u;
            *out = b;
            return FC_OK;
        }
        p = br->pos + 1u;
        while (p < br->len && br->data[p] == 0xFF) {
            p += 1u;
        }
        if (p >= br->len) {
            return FC_ERR_TRUNCATED;
        }
        nb = br->data[p];
        if (nb == 0x00) {
            br->pos = p + 1u;
            *out = 0xFF;
            return FC_OK;
        }
        /* Restart marker or other marker inside entropy data: at this
           point restart markers are handled at MCU boundaries and any
           other marker means the scan ended early. */
        return FC_ERR_INVALID_FORMAT;
    }
}

/* Load one entropy byte into the accumulator (wave 10). Byte
   extraction, 0xFF00 unstuffing and failure statuses are exactly
   br_fill_byte as before, and pos advances only on success, so a
   marker or the buffer end is never loaded as entropy data. */
static fc_status_t br_load_byte(bit_reader_t *br)
{
    uint8_t b = 0;
    fc_status_t st;
    if (br->fill_blocked) {
        return br->fill_err;
    }
    st = br_fill_byte(br, &b);
    if (st != FC_OK) {
        br->fill_blocked = 1;
        br->fill_err = st;
        return st;
    }
    /* Caller invariant: avail_bits <= 56, so the shift is in range
       and avail_bits afterwards is at most 64. */
    br->acc |= ((uint64_t)b) << (unsigned)(56 - br->avail_bits);
    br->avail_bits += 8;
    br->load_ends[br->nloads & (FC_JPEG_HUFF_LUT_HISTORY - 1u)] = br->pos;
    br->nloads += 1u;
    return FC_OK;
}

/* Fill until at least min_bits real bits are loaded or no further
   entropy byte can be loaded. A failed load at this point is not
   yet an error: it becomes one only if a consume asks for bits
   past avail_bits, which is where the old reader failed too. */
static void br_fill(bit_reader_t *br, int min_bits)
{
    while (br->avail_bits < min_bits && br->avail_bits <= 56) {
        if (br_load_byte(br) != FC_OK) {
            break;
        }
    }
}

/* 64-bit lookahead window: real bits at the top, zero padding below
   avail_bits. Peeking loads bytes but consumes nothing. */
static uint64_t br_peek64(bit_reader_t *br)
{
    br_fill(br, 64);
    return br->acc;
}

/* Consume n already-loaded bits. Callers guarantee n <= avail_bits
   (checked against avail_bits here as the guard for every path). */
static void br_consume(bit_reader_t *br, int n)
{
    br->acc <<= (unsigned)n;
    br->avail_bits -= n;
}

static fc_status_t br_get_bits(bit_reader_t *br, int n, uint32_t *out)
{
    if (n == 0) {
        *out = 0;
        return FC_OK;
    }
    br_fill(br, n);
    if (br->avail_bits < n) {
        /* Same status the old reader returned when its next byte
           load failed (truncated at buffer end, invalid format at
           a marker). fill_blocked caches that load outcome. */
        return br_load_byte(br);
    }
    *out = (uint32_t)(br->acc >> (unsigned)(64 - n));
    br_consume(br, n);
    return FC_OK;
}

static fc_status_t br_expect_restart(bit_reader_t *br)
{
    size_t p;
    uint8_t m;
    /* Rewind over whole bytes a peek loaded but no symbol consumed
       (avail_bits/8 of them; any remaining avail_bits%8 bits belong
       to the partially consumed byte the old reader also discarded
       here). pos afterwards is the offset just past the byte
       holding the last consumed bit, matching the old reader. */
    {
        int full = br->avail_bits / 8;
        if (full > 0) {
            int64_t target = (int64_t)br->nloads - (int64_t)full - 1;
            if (target >= 0) {
                br->pos = br->load_ends[(size_t)target & (FC_JPEG_HUFF_LUT_HISTORY - 1u)];
            } else {
                br->pos = br->start_pos;
            }
        }
    }
    br->acc = 0;
    br->avail_bits = 0;
    br->nloads = 0;
    br->start_pos = br->pos;
    br->fill_blocked = 0;
    br->fill_err = FC_OK;
    if (br->pos >= br->len) {
        return FC_ERR_TRUNCATED;
    }
    if (br->data[br->pos] != 0xFF) {
        return FC_ERR_INVALID_FORMAT;
    }
    p = br->pos;
    while (p < br->len && br->data[p] == 0xFF) {
        p += 1u;
    }
    if (p >= br->len) {
        return FC_ERR_TRUNCATED;
    }
    m = br->data[p];
    if (m < 0xD0 || m > 0xD7) {
        return FC_ERR_INVALID_FORMAT;
    }
    br->pos = p + 1u;
    return FC_OK;
}

/* Build the 10-bit lookup from the canonical codes in tab (wave 10
   at 9 bits, widened in wave 11; called at SOS). A code of length
   L <= 10 fills every index whose top L bits equal the code, so one
   peek resolves it. Codes longer than 10 bits get no entry and keep
   the slow walk below. Any overlap or out-of-range code (impossible
   for the canonical assignment the DHT parser builds, but checked
   anyway) clears lut_valid, which disables the fast path entirely.
   The per-length ranges for the slow walk are built and verified
   first, independently of the lookup fill. */
static void huff_build_lut(huff_table_t *tab)
{
    int i;
    int li;
    for (li = 0; li <= 16; ++li) {
        tab->len_first_code[li] = 0;
        tab->len_first_idx[li] = 0;
        tab->len_count[li] = 0;
    }
    tab->range_valid = 1;
    for (i = 0; i < tab->nsyms; ++i) {
        int len = (int)tab->lens[i];
        if (len < 1 || len > 16) {
            tab->range_valid = 0;
            break;
        }
        if (tab->len_count[len] == 0) {
            tab->len_first_code[len] = tab->codes[i];
            tab->len_first_idx[len] = (uint16_t)i;
        } else if ((uint32_t)tab->codes[i] !=
                       (uint32_t)tab->len_first_code[len] + (uint32_t)tab->len_count[len] ||
                   (uint32_t)i !=
                       (uint32_t)tab->len_first_idx[len] + (uint32_t)tab->len_count[len]) {
            /* Codes of this length are not consecutive, or their
               symbols are not contiguous: the arithmetic lookup
               would not match the old scan, so keep the scan. */
            tab->range_valid = 0;
            break;
        }
        tab->len_count[len] = (uint16_t)(tab->len_count[len] + 1u);
    }
    for (i = 0; i < (int)FC_JPEG_HUFF_LUT_SIZE; ++i) {
        tab->lut[i].sym = 0;
        tab->lut[i].len = 0;
    }
    tab->lut_valid = 1;
    for (i = 0; i < tab->nsyms; ++i) {
        int len = (int)tab->lens[i];
        uint32_t code;
        uint32_t base;
        uint32_t count;
        uint32_t k;
        if (len > (int)FC_JPEG_HUFF_LUT_BITS) {
            continue;
        }
        if (len <= 0) {
            tab->lut_valid = 0;
            return;
        }
        code = (uint32_t)tab->codes[i];
        if (code >= ((uint32_t)1u << (unsigned)len)) {
            tab->lut_valid = 0;
            return;
        }
        base = code << (FC_JPEG_HUFF_LUT_BITS - (uint32_t)len);
        count = (uint32_t)1u << (FC_JPEG_HUFF_LUT_BITS - (uint32_t)len);
        for (k = 0; k < count; ++k) {
            if (tab->lut[base + k].len != 0) {
                tab->lut_valid = 0;
                return;
            }
            tab->lut[base + k].sym = tab->symbols[i];
            tab->lut[base + k].len = (uint8_t)len;
        }
    }
}

static fc_status_t huff_decode(bit_reader_t *br, const huff_table_t *tab, uint8_t *sym)
{
    uint32_t code = 0;
    int len;
    int i;
    /* Fast path (wave 10, 10-bit since wave 11): peek without
       consuming. An entry is taken only when its length fits in
       the real bits loaded (len <= avail_bits), so zero padding
       below avail_bits can never manufacture a match the slow walk
       would not also find after reading exactly len bits. On a miss
       nothing has been consumed and the walk below runs unchanged,
       including its error statuses at end of buffer or at a
       marker. */
    if (tab->lut_valid) {
        uint64_t peek = br_peek64(br);
        if (br->avail_bits > 0) {
            huff_lut_entry_t entry =
                tab->lut[(size_t)(peek >> (64u - FC_JPEG_HUFF_LUT_BITS))];
            if (entry.len != 0 && (int)entry.len <= br->avail_bits) {
                br_consume(br, (int)entry.len);
                *sym = entry.sym;
                return FC_OK;
            }
        }
    }
    for (len = 1; len <= 16; ++len) {
        uint32_t bit = 0;
        fc_status_t st = br_get_bits(br, 1, &bit);
        if (st != FC_OK) {
            return st;
        }
        code = (code << 1) | bit;
        if (tab->range_valid) {
            /* Wave 11 arithmetic form of the scan below: with the
               verified per-length ranges, a match at this length
               exists exactly when code falls in
               [first_code, first_code + count), and its symbol
               index is first_idx + (code - first_code) -- the same
               index the scan reaches, since codes within a length
               are consecutive and their symbols contiguous (the
               build checks both, and clears range_valid otherwise).
               No match here means the scan would also find none at
               this length, so the walk continues to the next bit
               exactly as before. */
            uint32_t first = (uint32_t)tab->len_first_code[len];
            uint32_t count = (uint32_t)tab->len_count[len];
            if (count != 0u && code >= first && code - first < count) {
                *sym = tab->symbols[(size_t)tab->len_first_idx[len] + (code - first)];
                return FC_OK;
            }
        } else {
            for (i = 0; i < tab->nsyms; ++i) {
                if ((int)tab->lens[i] == len && (uint32_t)tab->codes[i] == code) {
                    *sym = tab->symbols[i];
                    return FC_OK;
                }
            }
        }
    }
    return FC_ERR_INVALID_FORMAT;
}

static fc_status_t receive_extend(bit_reader_t *br, int t, int32_t *out)
{
    uint32_t v = 0;
    fc_status_t st;
    if (t == 0) {
        *out = 0;
        return FC_OK;
    }
    /* Callers pass a validated magnitude category (DC sym <= 11, AC
     * size <= 10); bound t here so the shifts below stay in range. */
    if (t < 0 || t > 15) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = br_get_bits(br, t, &v);
    if (st != FC_OK) {
        return st;
    }
    if (v < ((uint32_t)1u << (unsigned)(t - 1))) {
        *out = (int32_t)v - (int32_t)(((uint32_t)1u << (unsigned)t) - 1u);
    } else {
        *out = (int32_t)v;
    }
    return FC_OK;
}

/* Entropy-decode one block into icoeff[] (natural order, DC stored
   absolute via comp->dc_pred). Dequantize+IDCT moved to the parallel
   jpeg_idct_range phase; all validation here is unchanged. */
static fc_status_t decode_block_coeffs(bit_reader_t *br, jpeg_comp_t *comp,
                                       const huff_table_t *dc_tab, const huff_table_t *ac_tab,
                                       int32_t icoeff[64])
{
    uint8_t sym = 0;
    int32_t diff = 0;
    int k;
    int i;
    fc_status_t st;

    for (i = 0; i < 64; ++i) {
        icoeff[i] = 0;
    }

    st = huff_decode(br, dc_tab, &sym);
    if (st != FC_OK) {
        return st;
    }
    if (sym > 11) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = receive_extend(br, (int)sym, &diff);
    if (st != FC_OK) {
        return st;
    }
    comp->dc_pred += (int64_t)diff;
    if (comp->dc_pred > 1000000 || comp->dc_pred < -1000000) {
        return FC_ERR_INVALID_FORMAT;
    }
    icoeff[0] = (int32_t)comp->dc_pred; /* absolute DC, dequantized later */
    k = 1;
    while (k < 64) {
        int run;
        int size;
        int32_t val = 0;
        st = huff_decode(br, ac_tab, &sym);
        if (st != FC_OK) {
            return st;
        }
        if (sym == 0x00) {
            break;
        }
        if (sym == 0xF0) {
            k += 16;
            if (k > 63) {
                return FC_ERR_INVALID_FORMAT;
            }
            continue;
        }
        run = (int)(sym >> 4);
        size = (int)(sym & 0x0Fu);
        if (size == 0 || size > 10) {
            return FC_ERR_INVALID_FORMAT;
        }
        k += run;
        if (k > 63) {
            return FC_ERR_INVALID_FORMAT;
        }
        st = receive_extend(br, size, &val);
        if (st != FC_OK) {
            return st;
        }
        icoeff[kZigzag[k]] = val;
        k += 1;
    }

    return FC_OK;
}

static int is_sof_marker(uint8_t m)
{
    return (m == 0xC0 || m == 0xC1 || m == 0xC2 || m == 0xC3 || m == 0xC5 || m == 0xC6 ||
            m == 0xC7 || m == 0xC9 || m == 0xCA || m == 0xCB || m == 0xCD || m == 0xCE ||
            m == 0xCF);
}

fc_status_t fc_jpeg_decode(const uint8_t *data, size_t len, fc_image_t **out)
{
    uint32_t quant[4][64];
    uint8_t quant_defined[4];
    huff_table_t dc_tabs[4];
    huff_table_t ac_tabs[4];
    jpeg_comp_t comps[3];
    int have_frame = 0;
    int ncomp = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t hmax = 1;
    uint32_t vmax = 1;
    uint32_t restart_interval = 0;
    size_t pos = 0;
    fc_image_t *img = NULL;
    int32_t *row_coeffs = NULL; /* one MCU row of coefficients, freed in done: */
    fc_status_t status = FC_OK;
    int i;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len < 2u) {
        return FC_ERR_TRUNCATED;
    }
    if (data[0] != 0xFF || data[1] != 0xD8) {
        return FC_ERR_INVALID_FORMAT;
    }

    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(quant, 0, sizeof(quant));
    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(quant_defined, 0, sizeof(quant_defined));
    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(dc_tabs, 0, sizeof(dc_tabs));
    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(ac_tabs, 0, sizeof(ac_tabs));
    /* Length is sizeof() of the stack object it zeroes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(comps, 0, sizeof(comps));
    pos = 2u;

    for (;;) {
        uint8_t marker;
        size_t p;
        size_t seglen;
        size_t seg_end;
        const uint8_t *seg;
        size_t seg_payload;

        if (pos >= len) {
            status = FC_ERR_TRUNCATED;
            goto done;
        }
        if (data[pos] != 0xFF) {
            status = FC_ERR_INVALID_FORMAT;
            goto done;
        }
        p = pos + 1u;
        while (p < len && data[p] == 0xFF) {
            p += 1u;
        }
        if (p >= len) {
            status = FC_ERR_TRUNCATED;
            goto done;
        }
        marker = data[p];
        pos = p + 1u;

        if (marker == 0x00) {
            status = FC_ERR_INVALID_FORMAT;
            goto done;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            continue; /* TEM / stray RST outside scan */
        }
        if (marker == 0xD8) {
            status = FC_ERR_INVALID_FORMAT;
            goto done;
        }
        if (marker == 0xD9) {
            status = FC_ERR_INVALID_FORMAT;
            goto done;
        }

        if (pos + 2u > len) {
            status = FC_ERR_TRUNCATED;
            goto done;
        }
        seglen = ((size_t)data[pos] << 8) | (size_t)data[pos + 1u];
        if (seglen < 2u) {
            status = FC_ERR_INVALID_FORMAT;
            goto done;
        }
        if (pos + seglen > len) {
            status = FC_ERR_TRUNCATED;
            goto done;
        }
        seg_end = pos + seglen;
        seg = data + pos + 2u;
        seg_payload = seglen - 2u;

        if (is_sof_marker(marker) && marker != 0xC0) {
            status = FC_ERR_UNSUPPORTED;
            goto done;
        }
        if (marker == 0xCC) { /* DAC arithmetic conditioning */
            status = FC_ERR_UNSUPPORTED;
            goto done;
        }

        if (marker == 0xDB) { /* DQT */
            size_t off = 0;
            while (off < seg_payload) {
                uint8_t idbyte = seg[off];
                uint8_t prec = (uint8_t)(idbyte >> 4);
                uint8_t id = (uint8_t)(idbyte & 0x0Fu);
                size_t need;
                int k2;
                if (id > 3) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                if (prec > 1) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                need = (prec == 0) ? (1u + 64u) : (1u + 128u);
                if (off + need > seg_payload) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                off += 1u;
                for (k2 = 0; k2 < 64; ++k2) {
                    uint32_t v;
                    if (prec == 0) {
                        v = (uint32_t)seg[off];
                        off += 1u;
                    } else {
                        v = ((uint32_t)seg[off] << 8) | (uint32_t)seg[off + 1u];
                        off += 2u;
                    }
                    quant[id][kZigzag[k2]] = v;
                }
                quant_defined[id] = 1;
            }
        } else if (marker == 0xC4) { /* DHT */
            size_t off = 0;
            while (off < seg_payload) {
                uint8_t tc;
                uint8_t th;
                uint8_t counts[16];
                int total = 0;
                int li;
                huff_table_t *tab;
                uint32_t code = 0;
                int idx = 0;
                if (seg_payload - off < 17u) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                tc = (uint8_t)(seg[off] >> 4);
                th = (uint8_t)(seg[off] & 0x0Fu);
                if (tc > 1 || th > 3) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                for (li = 0; li < 16; ++li) {
                    counts[li] = seg[off + 1u + (size_t)li];
                    total += (int)counts[li];
                }
                if (total == 0 || total > 256) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                if (off + 17u + (size_t)total > seg_payload) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                /* Reject overfull code spaces. */
                {
                    uint32_t c = 0;
                    int l2;
                    for (l2 = 1; l2 <= 16; ++l2) {
                        c += (uint32_t)counts[l2 - 1];
                        if (c > ((uint32_t)1u << (unsigned)l2)) {
                            status = FC_ERR_INVALID_FORMAT;
                            goto done;
                        }
                        c <<= 1;
                    }
                }
                tab = (tc == 0) ? &dc_tabs[th] : &ac_tabs[th];
                tab->nsyms = total;
                tab->defined = 1;
                tab->lut_valid = 0; /* codes replaced; SOS rebuilds */
                tab->range_valid = 0;
                for (li = 0; li < 16; ++li) {
                    int j;
                    for (j = 0; j < (int)counts[li]; ++j) {
                        tab->symbols[idx] = seg[off + 17u + (size_t)idx];
                        tab->codes[idx] = (uint16_t)code;
                        tab->lens[idx] = (uint8_t)(li + 1);
                        idx += 1;
                        code += 1u;
                    }
                    code <<= 1;
                }
                off += 17u + (size_t)total;
            }
        } else if (marker == 0xDD) { /* DRI */
            if (seg_payload < 2u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            restart_interval = ((uint32_t)seg[0] << 8) | (uint32_t)seg[1];
        } else if (marker == 0xC0) { /* SOF0 */
            uint8_t precision;
            uint32_t total_blocks = 0;
            int ci;
            if (have_frame) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            if (seg_payload < 6u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            precision = seg[0];
            height = ((uint32_t)seg[1] << 8) | (uint32_t)seg[2];
            width = ((uint32_t)seg[3] << 8) | (uint32_t)seg[4];
            ncomp = (int)seg[5];
            if (precision != 8) {
                status = FC_ERR_UNSUPPORTED;
                goto done;
            }
            if (height == 0u || width == 0u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            if (ncomp == 4) {
                status = FC_ERR_UNSUPPORTED;
                goto done;
            }
            if (ncomp != 1 && ncomp != 3) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            if (seg_payload < 6u + (size_t)ncomp * 3u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            status = fc_image_validate_dimensions(width, height);
            if (status != FC_OK) {
                goto done;
            }
            hmax = 1;
            vmax = 1;
            for (ci = 0; ci < ncomp; ++ci) {
                uint8_t samp = seg[6u + (size_t)ci * 3u + 1u];
                uint8_t hh = (uint8_t)(samp >> 4);
                uint8_t vv = (uint8_t)(samp & 0x0Fu);
                if (hh < 1 || hh > 2 || vv < 1 || vv > 2) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                if (seg[6u + (size_t)ci * 3u + 2u] > 3) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                comps[ci].id = seg[6u + (size_t)ci * 3u];
                comps[ci].h = hh;
                comps[ci].v = vv;
                comps[ci].qid = seg[6u + (size_t)ci * 3u + 2u];
                comps[ci].dc_pred = 0;
                total_blocks += (uint32_t)hh * (uint32_t)vv;
                if ((uint32_t)hh > hmax) {
                    hmax = hh;
                }
                if ((uint32_t)vv > vmax) {
                    vmax = vv;
                }
            }
            if (total_blocks > 10u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            have_frame = 1;
        } else if (marker == 0xDA) { /* SOS */
            int ns;
            int si;
            bit_reader_t br;
            uint32_t mcus_x;
            uint32_t mcus_y;
            uint32_t per_mcu = 0;
            uint32_t comp_offset[3] = {0, 0, 0};
            size_t row_coeff_bytes = 0;

            if (!have_frame) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            if (seg_payload < 1u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            ns = (int)seg[0];
            if (ns == 0) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            if (ns != ncomp) {
                status = FC_ERR_UNSUPPORTED;
                goto done;
            }
            if (seg_payload < 1u + (size_t)ns * 2u + 3u) {
                status = FC_ERR_INVALID_FORMAT;
                goto done;
            }
            for (si = 0; si < ns; ++si) {
                uint8_t sel = seg[1u + (size_t)si * 2u];
                uint8_t tt = seg[1u + (size_t)si * 2u + 1u];
                int found = -1;
                int ci2;
                for (ci2 = 0; ci2 < ncomp; ++ci2) {
                    if (comps[ci2].id == sel) {
                        found = ci2;
                        break;
                    }
                }
                if (found < 0) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
                comps[found].dc_id = (uint8_t)(tt >> 4);
                comps[found].ac_id = (uint8_t)(tt & 0x0Fu);
                if (comps[found].dc_id > 3 || comps[found].ac_id > 3) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
            }
            {
                size_t tail = 1u + (size_t)ns * 2u;
                if (seg[tail] != 0 || seg[tail + 1u] != 63 || seg[tail + 2u] != 0) {
                    status = FC_ERR_UNSUPPORTED;
                    goto done;
                }
            }
            for (i = 0; i < ncomp; ++i) {
                if (!quant_defined[comps[i].qid] || !dc_tabs[comps[i].dc_id].defined ||
                    !ac_tabs[comps[i].ac_id].defined) {
                    status = FC_ERR_INVALID_FORMAT;
                    goto done;
                }
            }
            /* Lookup tables for the tables this scan uses, built
               from the canonical codes the DHT parser stored. */
            for (i = 0; i < ncomp; ++i) {
                huff_build_lut(&dc_tabs[comps[i].dc_id]);
                huff_build_lut(&ac_tabs[comps[i].ac_id]);
            }

            mcus_x =
                (uint32_t)(((uint64_t)width + (uint64_t)(8u * hmax) - 1u) / (uint64_t)(8u * hmax));
            mcus_y =
                (uint32_t)(((uint64_t)height + (uint64_t)(8u * vmax) - 1u) / (uint64_t)(8u * vmax));
            {
                /* Total MCUs must fit in a uint32_t count (the bound
                   the old per-MCU index check enforced). */
                uint64_t tot = (uint64_t)mcus_x * (uint64_t)mcus_y;
                if (tot > 0xFFFFFFFFull) {
                    status = FC_ERR_OVERFLOW;
                    goto done;
                }
            }
            for (i = 0; i < ncomp; ++i) {
                comp_offset[i] = per_mcu;
                per_mcu += (uint32_t)comps[i].h * (uint32_t)comps[i].v;
            }

            /* Peak-memory ceiling (#5), checked before allocating
               anything: component planes at MCU-grid size + one MCU
               row of coefficients + the output image (GRAY8 for one
               component, RGB24 otherwise, stride*height with no row
               padding). Any size arithmetic overflow also lands here
               as FC_ERR_OVERFLOW. */
            {
                size_t peak = 0;
                size_t nblocks_row = 0;
                size_t ncoeff_row = 0;
                size_t pixels = 0;
                size_t out_bytes = 0;
                for (i = 0; i < ncomp; ++i) {
                    size_t pw = (size_t)mcus_x * (size_t)comps[i].h * 8u;
                    size_t ph = (size_t)mcus_y * (size_t)comps[i].v * 8u;
                    size_t sz = 0;
                    status = fc_checked_mul_size(pw, ph, &sz);
                    if (status == FC_OK) {
                        status = fc_checked_add_size(peak, sz, &peak);
                    }
                    if (status != FC_OK) {
                        goto done;
                    }
                }
                status = fc_checked_mul_size((size_t)mcus_x, (size_t)per_mcu, &nblocks_row);
                if (status == FC_OK) {
                    status = fc_checked_mul_size(nblocks_row, 64u, &ncoeff_row);
                }
                if (status == FC_OK) {
                    status =
                        fc_checked_mul_size(ncoeff_row, sizeof(int32_t), &row_coeff_bytes);
                }
                if (status == FC_OK) {
                    status = fc_checked_add_size(peak, row_coeff_bytes, &peak);
                }
                if (status == FC_OK) {
                    status = fc_checked_mul_size((size_t)width, (size_t)height, &pixels);
                }
                if (status == FC_OK) {
                    status = fc_checked_mul_size(pixels, (size_t)(ncomp == 1 ? 1u : 3u),
                                                 &out_bytes);
                }
                if (status == FC_OK) {
                    status = fc_checked_add_size(peak, out_bytes, &peak);
                }
                if (status != FC_OK) {
                    goto done;
                }
                if (peak > FC_JPEG_MAX_DECODE_BYTES) {
                    status = FC_ERR_OVERFLOW;
                    goto done;
                }
            }

            /* Residual risk (documented, #5): component planes are
               still allocated full-frame before any entropy data is
               validated, so a header claiming legal maximum dimensions
               with a tiny scan still commits the planes (~192 MiB
               worst case at the dimension caps) before the scan proves
               truncated. That is bounded by
               fc_image_validate_dimensions plus the ceiling above.
               Streaming planes in MCU-row bands (with on-the-fly
               conversion, which chroma upsampling across rows makes a
               larger redesign) is deferred. What this change removes
               is the extra full-frame coefficient array that took the
               same header to ~960 MiB. */
            /* Allocate component planes sized to the MCU grid:
               mcus_x * H_i blocks wide, mcus_y * V_i blocks tall. */
            for (i = 0; i < ncomp; ++i) {
                size_t pw = (size_t)mcus_x * (size_t)comps[i].h * 8u;
                size_t ph = (size_t)mcus_y * (size_t)comps[i].v * 8u;
                size_t sz = 0;
                status = fc_checked_mul_size(pw, ph, &sz);
                if (status != FC_OK) {
                    goto done;
                }
                comps[i].plane = (uint8_t *)fc_mem_calloc(NULL, sz == 0 ? 1u : sz, 1u);
                if (comps[i].plane == NULL) {
                    status = FC_ERR_OOM;
                    goto done;
                }
                comps[i].plane_stride = pw;
                comps[i].plane_h = ph;
                comps[i].dc_pred = 0;
            }

            /* Length is sizeof() of the stack object it zeroes. */
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(&br, 0, sizeof(br));
            br.data = data;
            br.len = len;
            br.pos = seg_end;
            br.start_pos = seg_end;

            /* Coefficient buffer for one MCU row only, in sequential
               MCU order within the row. The loop below entropy-decodes
               one row into it, IDCTs that row into the planes, then
               reuses it for the next row. MCU order is row-major, so
               decoding row by row consumes the bitstream in exactly
               the original order: DC prediction (in comps[]) carries
               across rows and restart markers are still expected at
               the same MCU indices, mid-row included. */
            row_coeffs =
                (int32_t *)fc_mem_calloc(NULL, row_coeff_bytes == 0 ? 1u : row_coeff_bytes, 1u);
            if (row_coeffs == NULL) {
                status = FC_ERR_OOM;
                goto done;
            }

            {
                jpeg_idct_ctx_t idct_ctx;
                int ci4;
                uint32_t my;
                /* Length is sizeof() of the stack object it zeroes. */
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(&idct_ctx, 0, sizeof(idct_ctx));
                idct_ctx.comps = comps;
                idct_ctx.ncomp = ncomp;
                idct_ctx.coeffs = row_coeffs;
                idct_ctx.quant = &quant[0][0];
                idct_ctx.mcus_x = mcus_x;
                idct_ctx.per_mcu = per_mcu;
                for (ci4 = 0; ci4 < ncomp; ++ci4) {
                    idct_ctx.comp_offset[ci4] = comp_offset[ci4];
                }
                /* MCUs decoded since the scan start or the last
                   restart marker (wave 11 countdown in place of the
                   per-MCU mcu_idx % restart_interval division). At
                   the start of MCU k (0-based, in decode order) the
                   count is k mod restart_interval for k == 0 and
                   ((k - 1) mod restart_interval) + 1 afterwards, so
                   it equals restart_interval exactly at the positive
                   multiples of the interval -- the same MCUs the
                   modulo test fired on. The count is incremented
                   once per MCU, after the check, and reset by the
                   check itself, so it never exceeds the interval
                   (at most 65535 from DRI). */
                uint32_t mcus_since_restart = 0;
                for (my = 0; my < mcus_y; ++my) {
                    size_t dec_seq = 0;
                    uint32_t mx;
                    for (mx = 0; mx < mcus_x; ++mx) {
                        if (restart_interval > 0u) {
                            if (mcus_since_restart == restart_interval) {
                                status = br_expect_restart(&br);
                                if (status != FC_OK) {
                                    goto done;
                                }
                                for (i = 0; i < ncomp; ++i) {
                                    comps[i].dc_pred = 0;
                                }
                                mcus_since_restart = 0;
                            }
                            mcus_since_restart += 1u;
                        }
                        for (i = 0; i < ncomp; ++i) {
                            uint32_t vv;
                            uint32_t hh;
                            for (vv = 0; vv < (uint32_t)comps[i].v; ++vv) {
                                for (hh = 0; hh < (uint32_t)comps[i].h; ++hh) {
                                    status = decode_block_coeffs(
                                        &br, &comps[i], &dc_tabs[comps[i].dc_id],
                                        &ac_tabs[comps[i].ac_id], &row_coeffs[dec_seq * 64u]);
                                    dec_seq += 1u;
                                    if (status != FC_OK) {
                                        goto done;
                                    }
                                }
                            }
                        }
                    }
                    /* IDCT this row into the component planes before
                       the next row overwrites row_coeffs. Entropy
                       stayed serial (DC prediction and restart
                       markers are inherently sequential); the IDCT
                       itself parallelizes across the row's MCUs. */
                    idct_ctx.row_y = my;
                    if (mcus_x >= JPEG_PARALLEL_MIN_MCUS_PER_ROW) {
                        status = fc_parallel_for(NULL, (size_t)mcus_x, 1u, jpeg_idct_range,
                                                 &idct_ctx);
                        if (status != FC_OK) {
                            jpeg_idct_range(&idct_ctx, 0, (size_t)mcus_x);
                        }
                    } else {
                        jpeg_idct_range(&idct_ctx, 0, (size_t)mcus_x);
                    }
                }
            }

            /* Build output image at exact frame dimensions. */
            {
                fc_pixel_format_t fmt = (ncomp == 1) ? FC_PIXFMT_GRAY8 : FC_PIXFMT_RGB24;
                uint32_t y;
                status = fc_image_create(width, height, fmt, &img);
                if (status != FC_OK) {
                    goto done;
                }
                /* Sample coordinates hoisted (wave 11): the old loop
                   recomputed cx and cy with a 64-bit division per
                   component per axis for every pixel. With one
                   component hmax/vmax are that component's own
                   factors, and when every component samples at
                   hmax/vmax the coordinates are cx == x, cy == y, so
                   both cases walk the plane rows directly. Otherwise
                   cy keeps its old expression but runs once per row,
                   and cx advances incrementally: cx_i(x) is
                   floor(x*h_i/hmax) with h_i <= hmax, kept via
                   rem_i in [0, hmax) -- adding h_i per step crosses
                   the threshold at most once and lands on exactly
                   the divided value. The YCbCr expressions, their
                   operand order, and the clamp are unchanged. */
                if (ncomp == 1) {
                    const uint8_t *plane = comps[0].plane;
                    size_t pstride = comps[0].plane_stride;
                    for (y = 0; y < height; ++y) {
                        const uint8_t *srow = plane + (size_t)y * pstride;
                        uint8_t *outrow = img->data + (size_t)y * img->stride;
                        uint32_t x;
                        for (x = 0; x < width; ++x) {
                            *outrow++ = *srow++;
                        }
                    }
                } else if (comps[0].h == hmax && comps[0].v == vmax && comps[1].h == hmax &&
                           comps[1].v == vmax && comps[2].h == hmax && comps[2].v == vmax) {
                    for (y = 0; y < height; ++y) {
                        const uint8_t *yrow =
                            comps[0].plane + (size_t)y * comps[0].plane_stride;
                        const uint8_t *cbrow =
                            comps[1].plane + (size_t)y * comps[1].plane_stride;
                        const uint8_t *crrow =
                            comps[2].plane + (size_t)y * comps[2].plane_stride;
                        uint8_t *outrow = img->data + (size_t)y * img->stride;
                        uint32_t x;
                        for (x = 0; x < width; ++x) {
                            double yy = (double)*yrow++;
                            double cb = (double)*cbrow++ - 128.0;
                            double cr = (double)*crrow++ - 128.0;
                            *outrow++ = clamp_round_255(yy + 1.402 * cr);
                            *outrow++ =
                                clamp_round_255(yy - 0.344136286 * cb - 0.714136286 * cr);
                            *outrow++ = clamp_round_255(yy + 1.772 * cb);
                        }
                    }
                } else {
                    for (y = 0; y < height; ++y) {
                        const uint8_t *prow[3];
                        uint32_t cxv[3] = {0u, 0u, 0u};
                        uint32_t rem[3] = {0u, 0u, 0u};
                        uint8_t *outrow = img->data + (size_t)y * img->stride;
                        uint32_t x;
                        int ci3;
                        for (ci3 = 0; ci3 < 3; ++ci3) {
                            uint32_t cy = (uint32_t)(((uint64_t)y * (uint64_t)comps[ci3].v) /
                                                     (uint64_t)vmax);
                            prow[ci3] =
                                comps[ci3].plane + (size_t)cy * comps[ci3].plane_stride;
                        }
                        for (x = 0; x < width; ++x) {
                            double yy;
                            double cb;
                            double cr;
                            if (x != 0u) {
                                for (ci3 = 0; ci3 < 3; ++ci3) {
                                    rem[ci3] += (uint32_t)comps[ci3].h;
                                    if (rem[ci3] >= hmax) {
                                        cxv[ci3] += 1u;
                                        rem[ci3] -= hmax;
                                    }
                                }
                            }
                            yy = (double)prow[0][(size_t)cxv[0]];
                            cb = (double)prow[1][(size_t)cxv[1]] - 128.0;
                            cr = (double)prow[2][(size_t)cxv[2]] - 128.0;
                            *outrow++ = clamp_round_255(yy + 1.402 * cr);
                            *outrow++ =
                                clamp_round_255(yy - 0.344136286 * cb - 0.714136286 * cr);
                            *outrow++ = clamp_round_255(yy + 1.772 * cb);
                        }
                    }
                }
            }
            *out = img;
            img = NULL;
            status = FC_OK;
            goto done;
        }

        /* APPn, COM, DNL, JPG, EXP and other length segments: skip. */
        pos = seg_end;
    }

done:
    if (row_coeffs != NULL) {
        fc_mem_free(NULL, row_coeffs);
        row_coeffs = NULL;
    }
    for (i = 0; i < 3; ++i) {
        if (comps[i].plane != NULL) {
            fc_mem_free(NULL, comps[i].plane);
            comps[i].plane = NULL;
        }
    }
    if (img != NULL) {
        fc_image_destroy(img);
    }
    return status;
}

fc_status_t fc_jpeg_decode_file(const char *path, fc_image_t **out)
{
    FILE *fp;
    fc_buffer_t buf;
    fc_status_t st;
    uint8_t chunk[8192];

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fp = fopen(path, "rb");
    if (fp == NULL) {
        return FC_ERR_IO;
    }
    fc_buffer_init(&buf);
    st = FC_OK;
    for (;;) {
        size_t n = fread(chunk, 1u, sizeof(chunk), fp);
        if (n > 0u) {
            st = fc_buffer_append(&buf, chunk, n);
            if (st != FC_OK) {
                break;
            }
        }
        if (n < sizeof(chunk)) {
            if (ferror(fp)) {
                st = FC_ERR_IO;
            }
            break;
        }
    }
    fclose(fp);
    if (st == FC_OK) {
        st = fc_jpeg_decode(buf.data, buf.len, out);
    }
    fc_buffer_free(&buf);
    return st;
}

/* ------------------------------- encoder ------------------------------- */

typedef struct {
    uint16_t code[256];
    uint8_t len[256];
} enc_huff_t;

typedef struct {
    fc_buffer_t *out;
    /* Low bitcnt bits valid, bitcnt < 32 between calls (wave 10):
       bw_put flushes 4 bytes at a time, so the 64-bit accumulator
       holds at most 31 buffered bits plus one code of up to 16. */
    uint64_t bitbuf;
    int bitcnt;
} bit_writer_t;

static void build_enc_table(const huff_spec_t *spec, enc_huff_t *tab)
{
    uint32_t code = 0;
    int idx = 0;
    int li;
    int j;
    for (j = 0; j < 256; ++j) {
        tab->code[j] = 0;
        tab->len[j] = 0;
    }
    for (li = 0; li < 16; ++li) {
        for (j = 0; j < (int)spec->bits[li]; ++j) {
            uint8_t sym = spec->vals[idx];
            tab->code[sym] = (uint16_t)code;
            tab->len[sym] = (uint8_t)(li + 1);
            idx += 1;
            code += 1u;
        }
        code <<= 1;
    }
}

/* Emit nbytes (1..4) taken from the low bits of value, most
   significant byte first, inserting the 0x00 stuffing byte after
   every 0xFF exactly as the old per-byte writer did. The staged
   bytes go out in one append, so the byte stream is identical;
   only the append call count drops. */
static fc_status_t bw_emit(bit_writer_t *bw, uint64_t value, int nbytes)
{
    uint8_t stage[8];
    int nstage = 0;
    int i;
    for (i = 0; i < nbytes; ++i) {
        uint8_t b = (uint8_t)((value >> (unsigned)(8 * (nbytes - 1 - i))) & 0xFFu);
        stage[nstage] = b;
        ++nstage;
        if (b == 0xFF) {
            stage[nstage] = 0x00;
            ++nstage;
        }
    }
    return fc_buffer_append(bw->out, stage, (size_t)nstage);
}

static fc_status_t bw_put(bit_writer_t *bw, uint32_t code, int nbits)
{
    uint64_t mask;
    if (nbits == 0) {
        return FC_OK;
    }
    if (nbits < 0 || nbits > 32) {
        return FC_ERR_INTERNAL;
    }
    mask = (nbits >= 32) ? 0xFFFFFFFFull : (((uint64_t)1u << (unsigned)nbits) - 1ull);
    bw->bitbuf = (bw->bitbuf << (unsigned)nbits) | ((uint64_t)code & mask);
    bw->bitcnt += nbits;
    while (bw->bitcnt >= 32) {
        int shift = bw->bitcnt - 32;
        fc_status_t st = bw_emit(bw, bw->bitbuf >> (unsigned)shift, 4);
        if (st != FC_OK) {
            return st;
        }
        bw->bitcnt -= 32;
        if (bw->bitcnt == 0) {
            bw->bitbuf = 0;
        } else {
            bw->bitbuf &= (((uint64_t)1u << (unsigned)bw->bitcnt) - 1ull);
        }
    }
    return FC_OK;
}

static fc_status_t bw_flush(bit_writer_t *bw)
{
    int rem;
    int nbytes;
    fc_status_t st;
    if (bw->bitcnt == 0) {
        return FC_OK;
    }
    /* Pad with one bits to a byte boundary, as before. bitcnt was
       < 32, so the padded total is a multiple of 8 up to 32. */
    rem = bw->bitcnt & 7;
    if (rem != 0) {
        int pad = 8 - rem;
        bw->bitbuf = (bw->bitbuf << (unsigned)pad) | (((uint64_t)1u << (unsigned)pad) - 1ull);
        bw->bitcnt += pad;
    }
    nbytes = bw->bitcnt / 8;
    st = bw_emit(bw, bw->bitbuf, nbytes);
    if (st != FC_OK) {
        return st;
    }
    bw->bitbuf = 0;
    bw->bitcnt = 0;
    return FC_OK;
}

static int coeff_size(int32_t v)
{
    uint32_t a;
    int n = 0;
    if (v < 0) {
        a = (uint32_t)(-(int64_t)v);
    } else {
        a = (uint32_t)v;
    }
    while (a != 0u) {
        ++n;
        a >>= 1;
    }
    return n;
}

static uint32_t coeff_bits(int32_t v, int nbits)
{
    if (v >= 0) {
        return (uint32_t)v;
    }
    return (uint32_t)(v + (((int32_t)1 << nbits) - 1));
}

static fc_status_t emit_symbol(bit_writer_t *bw, const enc_huff_t *tab, int sym)
{
    if (sym < 0 || sym > 255 || tab->len[sym] == 0) {
        return FC_ERR_INTERNAL;
    }
    return bw_put(bw, (uint32_t)tab->code[sym], (int)tab->len[sym]);
}

static fc_status_t put_marker(fc_buffer_t *buf, uint8_t marker)
{
    fc_status_t st = fc_buffer_append_u8(buf, 0xFF);
    if (st != FC_OK) {
        return st;
    }
    return fc_buffer_append_u8(buf, marker);
}

static fc_status_t put_marker_len(fc_buffer_t *buf, uint8_t marker, uint32_t seglen)
{
    fc_status_t st = put_marker(buf, marker);
    if (st != FC_OK) {
        return st;
    }
    return fc_buffer_append_u16be(buf, (uint16_t)seglen);
}

static fc_status_t write_dht(fc_buffer_t *buf, uint8_t class_id, const huff_spec_t *spec)
{
    fc_status_t st = put_marker_len(buf, 0xC4, (uint32_t)(2 + 1 + 16 + spec->nvals));
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u8(buf, class_id);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append(buf, spec->bits, 16u);
    if (st != FC_OK) {
        return st;
    }
    return fc_buffer_append(buf, spec->vals, (size_t)spec->nvals);
}

/* Parallel FDCT phase (encode): one MCU row band per range. Writes
   quantized, zigzag-ordered coefficients in MCU order (the order the
   serial Huffman pass below consumes them), so output bytes are
   independent of how ranges are scheduled. */
typedef struct {
    uint8_t *const *planes;
    int ncomp;
    uint32_t pw;
    uint32_t blocks_x;
    const uint8_t *qt; /* [2][64] flattened */
    int32_t *coeffs;   /* MCU order, 64/block, zigzag */
} jpeg_fdct_ctx_t;

static void jpeg_fdct_range(void *vctx, size_t begin, size_t end)
{
    jpeg_fdct_ctx_t *ctx = (jpeg_fdct_ctx_t *)vctx;
    size_t row_sz;
    for (row_sz = begin; row_sz < end; ++row_sz) {
        uint32_t by = (uint32_t)row_sz * 8u;
        uint32_t bxblock;
        int ci;
        for (bxblock = 0; bxblock < ctx->blocks_x; ++bxblock) {
            uint32_t bx = bxblock * 8u;
            for (ci = 0; ci < ctx->ncomp; ++ci) {
                float in[64];
                float fdct[64];
                int32_t coeff[64];
                const uint8_t *qtab = &ctx->qt[(size_t)(ci == 0 ? 0 : 1) * 64u];
                int32_t *dst =
                    &ctx->coeffs[(((size_t)row_sz * (size_t)ctx->blocks_x + (size_t)bxblock) *
                                      (size_t)ctx->ncomp +
                                  (size_t)ci) *
                                 64u];
                int yy;
                int xx;
                int k2;
                /* Row pointer hoisted (wave 11): same plane bytes in
                   the same order, one multiply per gathered row
                   instead of one per sample. */
                {
                    const uint8_t *plane = ctx->planes[ci];
                    for (yy = 0; yy < 8; ++yy) {
                        const uint8_t *srow =
                            plane + (size_t)(by + (uint32_t)yy) * (size_t)ctx->pw + bx;
                        for (xx = 0; xx < 8; ++xx) {
                            in[yy * 8 + xx] = (float)srow[xx] - 128.0f;
                        }
                    }
                }
                fc_k_fdct8x8(in, fdct);
                quantize_fdct(fdct, qtab, coeff);
                for (k2 = 0; k2 < 64; ++k2) {
                    dst[k2] = coeff[kZigzag[k2]];
                }
            }
        }
    }
}

fc_status_t fc_jpeg_encode(const fc_image_t *image, fc_buffer_t *out, int quality)
{
    fc_image_t *rgb = NULL;
    const fc_image_t *src = NULL;
    int gray;
    uint32_t pw;
    uint32_t ph;
    uint8_t *planes[3];
    uint8_t qt[2][64];
    enc_huff_t enc_tabs[4];
    int32_t prev_dc[3];
    int32_t *enc_coeffs = NULL; /* freed in cleanup */
    bit_writer_t bw;
    fc_status_t st = FC_OK;
    int scale;
    int ti;
    int ci;
    uint32_t y;
    uint32_t x;

    planes[0] = NULL;
    planes[1] = NULL;
    planes[2] = NULL;

    if (image == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (quality < 1 || quality > 100) {
        return FC_ERR_INVALID_ARG;
    }
    if (image->data == NULL || image->width == 0u || image->height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_image_validate_dimensions(image->width, image->height);
    if (st != FC_OK) {
        return st;
    }
    if (fc_image_num_channels(image->format) == 0) {
        return FC_ERR_INVALID_ARG;
    }
    /* #16: the plane-fill loop below (directly for grayscale, via
       fc_image_convert for other formats) reads every row at
       data + y*stride, so require data_size to cover the last row's
       packed pixels: stride*(height-1) + packed_row_bytes. That is
       the exact minimum -- padding after the last row's pixels is
       never read. data_size==0 therefore rejects rather than being
       treated as unknown, and a stride below the packed row width
       rejects as well. */
    {
        size_t packed = 0;
        size_t last_row = 0;
        size_t needed = 0;
        st = fc_image_stride_for_width(image->width, image->format, &packed);
        if (st != FC_OK) {
            return st;
        }
        if (image->stride < packed) {
            return FC_ERR_INVALID_ARG;
        }
        st = fc_checked_mul_size(image->stride, (size_t)(image->height - 1u), &last_row);
        if (st == FC_OK) {
            st = fc_checked_add_size(last_row, packed, &needed);
        }
        if (st != FC_OK) {
            return st;
        }
        if (image->data_size < needed) {
            return FC_ERR_INVALID_ARG;
        }
    }

    gray = (image->format == FC_PIXFMT_GRAY8);
    if (gray) {
        src = image;
    } else {
        st = fc_image_convert(image, FC_PIXFMT_RGB24, &rgb);
        if (st != FC_OK) {
            return st;
        }
        src = rgb;
    }

    /* Scaled quantization tables (natural order). */
    scale = (quality < 50) ? (5000 / quality) : (200 - 2 * quality);
    for (ti = 0; ti < 2; ++ti) {
        const uint8_t *base = (ti == 0) ? kQuantLum : kQuantChrom;
        int k2;
        for (k2 = 0; k2 < 64; ++k2) {
            int v = ((int)base[k2] * scale + 50) / 100;
            if (v < 1) {
                v = 1;
            }
            if (v > 255) {
                v = 255;
            }
            qt[ti][k2] = (uint8_t)v;
        }
    }
    for (ti = 0; ti < 4; ++ti) {
        build_enc_table(&kHuffSpecs[ti], &enc_tabs[ti]);
    }

    /* Pad to the MCU grid: ceil(w/8)*8 (edge replication fills the
       partial edge blocks; SOF carries the true dimensions). */
    pw = ((src->width + 7u) / 8u) * 8u;
    ph = ((src->height + 7u) / 8u) * 8u;

    {
        int nplanes = gray ? 1 : 3;
        size_t psz = 0;
        st = fc_checked_mul_size((size_t)pw, (size_t)ph, &psz);
        if (st != FC_OK) {
            goto cleanup;
        }
        for (ci = 0; ci < nplanes; ++ci) {
            planes[ci] = (uint8_t *)fc_mem_calloc(NULL, psz == 0 ? 1u : psz, 1u);
            if (planes[ci] == NULL) {
                st = FC_ERR_OOM;
                goto cleanup;
            }
        }
    }

    /* Fill padded planes by edge replication; RGB -> YCbCr (JFIF).
       Split by region (wave 11) instead of a per-pixel clamp of sx
       and a per-pixel idx multiply: pw >= src->width by
       construction, so the main span is exactly the old
       x < src->width iterations (sx == x) walked by pointer bumps,
       and the tail span is the old x >= src->width iterations with
       sx == src->width - 1 fixed, whose converted bytes are
       computed once and stored repeatedly (the same values). Rows
       past the last source row clamped sy to src->height - 1, so
       their bytes equal the previous plane row and copy it with
       memcpy. The conversion expressions and their order are
       unchanged. */
    for (y = 0; y < ph; ++y) {
        if (y >= src->height) {
            int ci2;
            int npl = gray ? 1 : 3;
            for (ci2 = 0; ci2 < npl; ++ci2) {
                memcpy(planes[ci2] + (size_t)y * (size_t)pw,
                       planes[ci2] + (size_t)(y - 1u) * (size_t)pw, (size_t)pw);
            }
            continue;
        }
        {
            const uint8_t *srow = src->data + (size_t)y * src->stride;
            uint32_t tail = pw - src->width;
            uint32_t t;
            if (gray) {
                const uint8_t *spx = srow;
                uint8_t *dpx = planes[0] + (size_t)y * (size_t)pw;
                for (x = 0; x < src->width; ++x) {
                    *dpx++ = *spx++;
                }
                if (tail != 0u) {
                    uint8_t last = srow[(size_t)(src->width - 1u)];
                    for (t = 0; t < tail; ++t) {
                        *dpx++ = last;
                    }
                }
            } else {
                const uint8_t *spx = srow;
                uint8_t *d0 = planes[0] + (size_t)y * (size_t)pw;
                uint8_t *d1 = planes[1] + (size_t)y * (size_t)pw;
                uint8_t *d2 = planes[2] + (size_t)y * (size_t)pw;
                for (x = 0; x < src->width; ++x) {
                    double r = (double)spx[0];
                    double g = (double)spx[1];
                    double b = (double)spx[2];
                    *d0++ = clamp_round_255(0.299 * r + 0.587 * g + 0.114 * b);
                    *d1++ = clamp_round_255(128.0 - 0.16873589 * r - 0.33126411 * g + 0.5 * b);
                    *d2++ = clamp_round_255(128.0 + 0.5 * r - 0.41868759 * g - 0.08131241 * b);
                    spx += 3;
                }
                if (tail != 0u) {
                    const uint8_t *px = srow + (size_t)(src->width - 1u) * 3u;
                    double r = (double)px[0];
                    double g = (double)px[1];
                    double b = (double)px[2];
                    uint8_t yv = clamp_round_255(0.299 * r + 0.587 * g + 0.114 * b);
                    uint8_t cbv = clamp_round_255(128.0 - 0.16873589 * r - 0.33126411 * g + 0.5 * b);
                    uint8_t crv = clamp_round_255(128.0 + 0.5 * r - 0.41868759 * g - 0.08131241 * b);
                    for (t = 0; t < tail; ++t) {
                        *d0++ = yv;
                        *d1++ = cbv;
                        *d2++ = crv;
                    }
                }
            }
        }
    }

    /* SOI */
    st = put_marker(out, 0xD8);
    if (st != FC_OK) {
        goto cleanup;
    }
    /* APP0 JFIF 1.1, no thumbnail */
    st = put_marker_len(out, 0xE0, 16u);
    if (st == FC_OK) {
        static const uint8_t jfif_hdr[14] = {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
        st = fc_buffer_append(out, jfif_hdr, sizeof(jfif_hdr));
    }
    if (st != FC_OK) {
        goto cleanup;
    }
    /* DQT */
    {
        int nqt = gray ? 1 : 2;
        int qi;
        for (qi = 0; qi < nqt && st == FC_OK; ++qi) {
            int k2;
            st = put_marker_len(out, 0xDB, 67u);
            if (st != FC_OK) {
                break;
            }
            st = fc_buffer_append_u8(out, (uint8_t)qi);
            if (st != FC_OK) {
                break;
            }
            for (k2 = 0; k2 < 64; ++k2) {
                st = fc_buffer_append_u8(out, qt[qi][kZigzag[k2]]);
                if (st != FC_OK) {
                    break;
                }
            }
        }
        if (st != FC_OK) {
            goto cleanup;
        }
    }
    /* SOF0 */
    {
        int ncomp = gray ? 1 : 3;
        st = put_marker_len(out, 0xC0, (uint32_t)(8 + 3 * ncomp));
        if (st == FC_OK) {
            st = fc_buffer_append_u8(out, 8);
        }
        if (st == FC_OK) {
            st = fc_buffer_append_u16be(out, (uint16_t)src->height);
        }
        if (st == FC_OK) {
            st = fc_buffer_append_u16be(out, (uint16_t)src->width);
        }
        if (st == FC_OK) {
            st = fc_buffer_append_u8(out, (uint8_t)ncomp);
        }
        if (st == FC_OK) {
            if (gray) {
                static const uint8_t comp1[3] = {1, 0x11, 0};
                st = fc_buffer_append(out, comp1, sizeof(comp1));
            } else {
                static const uint8_t comp3[9] = {1, 0x11, 0, 2, 0x11, 1, 3, 0x11, 1};
                st = fc_buffer_append(out, comp3, sizeof(comp3));
            }
        }
        if (st != FC_OK) {
            goto cleanup;
        }
    }
    /* DHT */
    st = write_dht(out, 0x00, &kHuffSpecs[0]);
    if (st == FC_OK) {
        st = write_dht(out, 0x10, &kHuffSpecs[1]);
    }
    if (st == FC_OK && !gray) {
        st = write_dht(out, 0x01, &kHuffSpecs[2]);
    }
    if (st == FC_OK && !gray) {
        st = write_dht(out, 0x11, &kHuffSpecs[3]);
    }
    if (st != FC_OK) {
        goto cleanup;
    }
    /* SOS */
    {
        int ncomp = gray ? 1 : 3;
        st = put_marker_len(out, 0xDA, (uint32_t)(6 + 2 * ncomp));
        if (st == FC_OK) {
            st = fc_buffer_append_u8(out, (uint8_t)ncomp);
        }
        if (st == FC_OK) {
            if (gray) {
                static const uint8_t scan1[2] = {1, 0x00};
                st = fc_buffer_append(out, scan1, sizeof(scan1));
            } else {
                static const uint8_t scan3[6] = {1, 0x00, 2, 0x11, 3, 0x11};
                st = fc_buffer_append(out, scan3, sizeof(scan3));
            }
        }
        if (st == FC_OK) {
            static const uint8_t tail3[3] = {0, 63, 0};
            st = fc_buffer_append(out, tail3, sizeof(tail3));
        }
        if (st != FC_OK) {
            goto cleanup;
        }
    }

    /* FDCT+quantize+zigzag for every block first (parallel over MCU
       rows on larger images), into enc_coeffs in MCU order. The
       Huffman pass below then runs serially over that buffer, so the
       emitted bytes do not depend on scheduling. */
    {
        int ncomp = gray ? 1 : 3;
        uint32_t blocks_x = pw / 8u;
        uint32_t blocks_y = ph / 8u;
        size_t nblocks = 0;
        size_t ncoeff = 0;
        size_t nbytes = 0;
        jpeg_fdct_ctx_t fdct_ctx;
        st = fc_checked_mul_size((size_t)blocks_x, (size_t)blocks_y, &nblocks);
        if (st == FC_OK) {
            st = fc_checked_mul_size(nblocks, (size_t)ncomp, &nblocks);
        }
        if (st == FC_OK) {
            st = fc_checked_mul_size(nblocks, 64u, &ncoeff);
        }
        if (st == FC_OK) {
            st = fc_checked_mul_size(ncoeff, sizeof(int32_t), &nbytes);
        }
        if (st == FC_OK) {
            enc_coeffs = (int32_t *)fc_mem_calloc(NULL, nbytes == 0 ? 1u : nbytes, 1u);
            if (enc_coeffs == NULL) {
                st = FC_ERR_OOM;
            }
        }
        if (st != FC_OK) {
            goto cleanup;
        }
        /* Length is sizeof() of the stack object it zeroes. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(&fdct_ctx, 0, sizeof(fdct_ctx));
        fdct_ctx.planes = planes;
        fdct_ctx.ncomp = ncomp;
        fdct_ctx.pw = pw;
        fdct_ctx.blocks_x = blocks_x;
        fdct_ctx.qt = &qt[0][0];
        fdct_ctx.coeffs = enc_coeffs;
        if (blocks_y >= JPEG_PARALLEL_MIN_MCU_ROWS) {
            st = fc_parallel_for(NULL, (size_t)blocks_y, 1u, jpeg_fdct_range, &fdct_ctx);
            if (st != FC_OK) {
                jpeg_fdct_range(&fdct_ctx, 0, (size_t)blocks_y);
                st = FC_OK;
            }
        } else {
            jpeg_fdct_range(&fdct_ctx, 0, (size_t)blocks_y);
        }
    }

    /* Entropy-coded data: one block per component per 8x8 MCU tile. */
    bw.out = out;
    bw.bitbuf = 0;
    bw.bitcnt = 0;
    prev_dc[0] = 0;
    prev_dc[1] = 0;
    prev_dc[2] = 0;
    {
        int ncomp = gray ? 1 : 3;
        const int32_t *enc_cp = enc_coeffs;
        uint32_t by;
        for (by = 0; by + 8u <= ph && st == FC_OK; by += 8u) {
            uint32_t bx;
            for (bx = 0; bx + 8u <= pw && st == FC_OK; bx += 8u) {
                for (ci = 0; ci < ncomp && st == FC_OK; ++ci) {
                    const int32_t *zz = enc_cp;
                    const enc_huff_t *dc_tab = (ci == 0) ? &enc_tabs[0] : &enc_tabs[2];
                    const enc_huff_t *ac_tab = (ci == 0) ? &enc_tabs[1] : &enc_tabs[3];
                    int k2;
                    int32_t diff;
                    int dsize;
                    int run;
                    enc_cp += 64;
                    diff = zz[0] - prev_dc[ci];
                    prev_dc[ci] = zz[0];
                    dsize = coeff_size(diff);
                    if (dsize > 11) {
                        st = FC_ERR_INTERNAL;
                        break;
                    }
                    st = emit_symbol(&bw, dc_tab, dsize);
                    if (st != FC_OK) {
                        break;
                    }
                    if (dsize > 0) {
                        st = bw_put(&bw, coeff_bits(diff, dsize), dsize);
                        if (st != FC_OK) {
                            break;
                        }
                    }
                    run = 0;
                    for (k2 = 1; k2 < 64; ++k2) {
                        int32_t v = zz[k2];
                        if (v == 0) {
                            run += 1;
                        } else {
                            while (run > 15) {
                                st = emit_symbol(&bw, ac_tab, 0xF0);
                                if (st != FC_OK) {
                                    break;
                                }
                                run -= 16;
                            }
                            if (st != FC_OK) {
                                break;
                            }
                            {
                                int sz = coeff_size(v);
                                if (sz == 0 || sz > 10) {
                                    st = FC_ERR_INTERNAL;
                                    break;
                                }
                                st = emit_symbol(&bw, ac_tab, (run << 4) | sz);
                                if (st == FC_OK) {
                                    st = bw_put(&bw, coeff_bits(v, sz), sz);
                                }
                                if (st != FC_OK) {
                                    break;
                                }
                            }
                            run = 0;
                        }
                    }
                    if (st != FC_OK) {
                        break;
                    }
                    if (run > 0) {
                        st = emit_symbol(&bw, ac_tab, 0x00);
                    }
                }
            }
        }
    }
    if (st == FC_OK) {
        st = bw_flush(&bw);
    }
    if (st == FC_OK) {
        st = put_marker(out, 0xD9);
    }

cleanup:
    if (enc_coeffs != NULL) {
        fc_mem_free(NULL, enc_coeffs);
        enc_coeffs = NULL;
    }
    for (ci = 0; ci < 3; ++ci) {
        if (planes[ci] != NULL) {
            fc_mem_free(NULL, planes[ci]);
        }
    }
    if (rgb != NULL) {
        fc_image_destroy(rgb);
    }
    return st;
}

fc_status_t fc_jpeg_encode_file(const fc_image_t *image, const char *path, int quality)
{
    fc_buffer_t buf;
    fc_status_t st;
    FILE *fp;

    if (path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_init(&buf);
    st = fc_jpeg_encode(image, &buf, quality);
    if (st != FC_OK) {
        fc_buffer_free(&buf);
        return st;
    }
    fp = fopen(path, "wb");
    if (fp == NULL) {
        fc_buffer_free(&buf);
        return FC_ERR_IO;
    }
    if (buf.len > 0u && fwrite(buf.data, 1u, buf.len, fp) != buf.len) {
        fclose(fp);
        fc_buffer_free(&buf);
        return FC_ERR_IO;
    }
    if (fclose(fp) != 0) {
        fc_buffer_free(&buf);
        return FC_ERR_IO;
    }
    fc_buffer_free(&buf);
    return FC_OK;
}
