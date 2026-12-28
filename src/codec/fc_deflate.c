#include "framecore/fc_deflate.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

#include "../simd/fc_k_adler.h"
#include "../simd/fc_k_crc.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FC_MAXBITS 15
#define FC_MAX_OUTPUT ((size_t)512 * (size_t)1024 * (size_t)1024)
#define FC_LITLEN_SYMBOLS 288
#define FC_DIST_SYMBOLS 32

/* ------------------------------------------------------------------ CRC32 */

uint32_t fc_crc32(const uint8_t *data, size_t len)
{
    return fc_k_crc32(data, len, 0);
}

/* ---------------------------------------------------------------- Adler32 */

uint32_t fc_adler32(const uint8_t *data, size_t len)
{
    return fc_k_adler32(data, len, 1u);
}

/* ------------------------------------------------------------ Bit reader */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos; /* next byte not yet loaded into bitbuf */
    uint64_t bitbuf; /* low bitcnt bits valid, higher bits zero */
    int bitcnt;
} fc_bit_reader_t;

static void fc_br_init(fc_bit_reader_t *br, const uint8_t *data, size_t len)
{
    br->data = data;
    br->len = len;
    br->pos = 0;
    br->bitbuf = 0;
    br->bitcnt = 0;
}

/* Load up to 8 bytes into the accumulator. Bits above bitcnt stay zero,
 * so a peek past the end of the input reads as zero padding; callers
 * check bitcnt before trusting a peeked value (see fc_huff_decode). */
static void fc_br_fill(fc_bit_reader_t *br)
{
    while (br->bitcnt <= 56 && br->pos < br->len) {
        br->bitbuf |= (uint64_t)br->data[br->pos] << (unsigned)br->bitcnt;
        br->pos++;
        br->bitcnt += 8;
    }
}

static fc_status_t fc_br_bits(fc_bit_reader_t *br, int nbits, uint32_t *out)
{
    uint32_t mask;
    if (nbits == 0) {
        *out = 0;
        return FC_OK;
    }
    while (br->bitcnt < nbits) {
        if (br->pos >= br->len) {
            return FC_ERR_TRUNCATED;
        }
        br->bitbuf |= (uint64_t)br->data[br->pos] << (unsigned)br->bitcnt;
        br->pos++;
        br->bitcnt += 8;
    }
    mask = (nbits >= 32) ? 0xFFFFFFFFu : ((1u << (unsigned)nbits) - 1u);
    *out = (uint32_t)br->bitbuf & mask;
    br->bitbuf >>= (unsigned)nbits;
    br->bitcnt -= nbits;
    return FC_OK;
}

static void fc_br_align(fc_bit_reader_t *br)
{
    int discard = br->bitcnt % 8;
    br->bitbuf >>= (unsigned)discard;
    br->bitcnt -= discard;
}

static fc_status_t fc_br_read_aligned_byte(fc_bit_reader_t *br, uint8_t *out)
{
    if (br->bitcnt >= 8) {
        *out = (uint8_t)(br->bitbuf & 0xFFu);
        br->bitbuf >>= 8;
        br->bitcnt -= 8;
        return FC_OK;
    }
    if (br->pos >= br->len) {
        return FC_ERR_TRUNCATED;
    }
    *out = br->data[br->pos];
    br->pos++;
    return FC_OK;
}

/* -------------------------------------------------------- Overflow caps */

/* limit is an absolute ceiling on out->len for this decompress call:
   FC_MAX_OUTPUT for the unbounded entry points, or
   start_len + max_out for fc_zlib_decompress_bounded. */
static fc_status_t fc_out_check_cap(const fc_buffer_t *out, size_t amount, size_t limit)
{
    if (out->len > limit) {
        return FC_ERR_OVERFLOW;
    }
    if (amount > limit - out->len) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
}

static fc_status_t fc_out_append_byte(fc_buffer_t *out, uint8_t v, size_t limit)
{
    fc_status_t st = fc_out_check_cap(out, 1, limit);
    if (st != FC_OK) {
        return st;
    }
    return fc_buffer_append_u8(out, v);
}

static fc_status_t fc_out_append_bytes(fc_buffer_t *out, const uint8_t *data, size_t len,
                                       size_t limit)
{
    fc_status_t st = fc_out_check_cap(out, len, limit);
    if (st != FC_OK) {
        return st;
    }
    if (len == 0) {
        return FC_OK;
    }
    return fc_buffer_append(out, data, len);
}

/* ------------------------------------------------------------- Huffman */

/* lut holds 512 entries indexed by the bit-reversed next 9 stream bits.
 * Entry 0 means no code of length <= 9 matches (slow walk decides).
 * Otherwise entry is (code_len << 9) | (symbol + 1); symbol + 1 fits in
 * 9 bits because there are at most 288 symbols in any table here. */
typedef struct {
    uint16_t count[FC_MAXBITS + 1];
    uint16_t symbol[FC_LITLEN_SYMBOLS];
    uint16_t lut[512];
} fc_huffman_t;

/* allow_single_incomplete: dist (and CL) trees may have a single 1-bit code.
 * allow_empty: a dist tree may have no codes at all if never used. */
static fc_status_t fc_huff_build(fc_huffman_t *h, const uint8_t *lengths, int n,
                                 int allow_single_incomplete, int allow_empty)
{
    int symbol;
    int len;
    int left = 1;
    int maxlen = 0;
    int offs[FC_MAXBITS + 1];

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(h, 0, sizeof(*h));
    for (symbol = 0; symbol < n; symbol++) {
        int l = lengths[symbol];
        if (l > FC_MAXBITS) {
            return FC_ERR_INVALID_FORMAT;
        }
        h->count[l]++;
        if (l > maxlen) {
            maxlen = l;
        }
    }
    if (h->count[0] == n) {
        return allow_empty ? FC_OK : FC_ERR_INVALID_FORMAT;
    }
    for (len = 1; len <= FC_MAXBITS; len++) {
        left <<= 1;
        left -= (int)h->count[len];
        if (left < 0) {
            return FC_ERR_INVALID_FORMAT; /* over-subscribed */
        }
    }
    if (left > 0 && !(allow_single_incomplete && maxlen == 1)) {
        return FC_ERR_INVALID_FORMAT; /* incomplete */
    }
    offs[1] = 0;
    for (len = 1; len < FC_MAXBITS; len++) {
        offs[len + 1] = offs[len] + (int)h->count[len];
    }
    for (symbol = 0; symbol < n; symbol++) {
        int l = lengths[symbol];
        if (l != 0) {
            h->symbol[offs[l]] = (uint16_t)symbol;
            offs[l]++;
        }
    }
    /* Primary 9-bit lookup table, built from the same canonical codes
     * the slow walk decodes. next[len] is the first code of that length
     * (RFC 1951 section 3.2.2). A code of length L occupies the top L
     * bits of the reversed peek (see fc_huff_decode), so it fills
     * lut[code << (9 - L) .. (code + 1) << (9 - L)). Codes longer than
     * 9 bits keep entry 0 in their range and take the slow walk. The
     * table was zeroed with the rest of *h above; a validated prefix
     * code assigns each entry at most once. */
    {
        uint32_t next[FC_MAXBITS + 1];
        int bits;
        next[1] = 0;
        for (bits = 2; bits <= FC_MAXBITS; bits++) {
            next[bits] = (next[bits - 1] + h->count[bits - 1]) << 1;
        }
        for (symbol = 0; symbol < n; symbol++) {
            int l = lengths[symbol];
            uint32_t code;
            if (l == 0) {
                continue;
            }
            code = next[l];
            next[l]++;
            if (l <= 9) {
                uint32_t base = code << (unsigned)(9 - l);
                uint32_t span = 1u << (unsigned)(9 - l);
                uint32_t j;
                for (j = 0; j < span; j++) {
                    h->lut[base + j] = (uint16_t)(((uint16_t)l << 9) | (uint16_t)(symbol + 1));
                }
            }
        }
    }
    return FC_OK;
}

static fc_status_t fc_huff_decode(fc_bit_reader_t *br, const fc_huffman_t *h, int *out)
{
    /* Fast path: with at least 9 real bits buffered, peek them without
     * consuming. Stream bits arrive MSB-of-code first, so reversing the
     * 9-bit peek puts the code in the top bits, which is how fc_huff_build
     * laid out the table. The bitcnt guard keeps zero padding past the
     * end of input from ever matching: with fewer than 9 real bits the
     * slow walk below decides (and reports truncation) exactly as before.
     * A table miss also falls through to the slow walk unchanged, so
     * codes longer than 9 bits and invalid inputs keep their old errors. */
    fc_br_fill(br);
    if (br->bitcnt >= 9) {
        uint32_t peek = (uint32_t)br->bitbuf & 0x1FFu;
        uint32_t rev = 0;
        uint16_t entry;
        int i;
        for (i = 0; i < 9; i++) {
            rev = (rev << 1) | ((peek >> (unsigned)i) & 1u);
        }
        entry = h->lut[rev];
        if (entry != 0) {
            int clen = (int)(entry >> 9);
            br->bitbuf >>= (unsigned)clen;
            br->bitcnt -= clen;
            *out = (int)(entry & 0x1FFu) - 1;
            return FC_OK;
        }
    }
    {
        uint32_t code = 0;
        uint32_t first = 0;
        int index = 0;
        int len;
        for (len = 1; len <= FC_MAXBITS; len++) {
            uint32_t bit = 0;
            fc_status_t st = fc_br_bits(br, 1, &bit);
            if (st != FC_OK) {
                return st;
            }
            code |= bit;
            if ((int)code - (int)h->count[len] < (int)first) {
                *out = (int)h->symbol[index + ((int)code - (int)first)];
                return FC_OK;
            }
            index += (int)h->count[len];
            first = (first + (uint32_t)h->count[len]) << 1;
            code <<= 1;
        }
        return FC_ERR_INVALID_FORMAT;
    }
}

/* ------------------------------------------------------- Length/dist tables */

static const uint16_t fc_length_base[29] = {3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                            15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                            67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t fc_length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                            2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t fc_dist_base[30] = {
    1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t fc_dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                          6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* ------------------------------------------------------------ Blocks */

static fc_status_t fc_inflate_stored(fc_bit_reader_t *br, fc_buffer_t *out, size_t limit)
{
    uint8_t hdr[4];
    uint16_t len;
    uint16_t nlen;
    fc_status_t st;
    size_t k;

    fc_br_align(br);
    for (k = 0; k < 4; k++) {
        st = fc_br_read_aligned_byte(br, &hdr[k]);
        if (st != FC_OK) {
            return st;
        }
    }
    len = (uint16_t)((uint16_t)hdr[0] | ((uint16_t)hdr[1] << 8));
    nlen = (uint16_t)((uint16_t)hdr[2] | ((uint16_t)hdr[3] << 8));
    if ((uint16_t)(len ^ nlen) != 0xFFFFu) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_out_check_cap(out, (size_t)len, limit);
    if (st != FC_OK) {
        return st;
    }
    /* Copy buffered whole bytes first, then the contiguous input slice. */
    {
        size_t buffered = (size_t)(br->bitcnt / 8);
        size_t remaining = (size_t)len;
        if (buffered > 0) {
            uint8_t tmp[512];
            size_t take = buffered < remaining ? buffered : remaining;
            size_t j;
            for (j = 0; j < take; j++) {
                uint8_t b = 0;
                (void)fc_br_read_aligned_byte(br, &b);
                tmp[j] = b;
            }
            st = fc_out_append_bytes(out, tmp, take, limit);
            if (st != FC_OK) {
                return st;
            }
            remaining -= take;
        }
        if (remaining > 0) {
            if (remaining > br->len - br->pos) {
                return FC_ERR_TRUNCATED;
            }
            st = fc_out_append_bytes(out, br->data + br->pos, remaining, limit);
            if (st != FC_OK) {
                return st;
            }
            br->pos += remaining;
        }
    }
    return FC_OK;
}

static fc_status_t fc_inflate_compressed(fc_bit_reader_t *br, fc_buffer_t *out,
                                         const fc_huffman_t *lit, const fc_huffman_t *dist,
                                         size_t start_len, size_t limit)
{
    for (;;) {
        int sym = 0;
        fc_status_t st = fc_huff_decode(br, lit, &sym);
        if (st != FC_OK) {
            return st;
        }
        if (sym < 256) {
            st = fc_out_append_byte(out, (uint8_t)sym, limit);
            if (st != FC_OK) {
                return st;
            }
        } else if (sym == 256) {
            return FC_OK;
        } else {
            int li = sym - 257;
            uint32_t extra = 0;
            uint32_t length;
            int dsym = 0;
            uint32_t dextra = 0;
            uint32_t distance;
            uint32_t k;
            size_t produced;

            if (li > 28) {
                return FC_ERR_INVALID_FORMAT;
            }
            st = fc_br_bits(br, fc_length_extra[li], &extra);
            if (st != FC_OK) {
                return st;
            }
            length = (uint32_t)fc_length_base[li] + extra;

            st = fc_huff_decode(br, dist, &dsym);
            if (st != FC_OK) {
                return st;
            }
            if (dsym < 0 || dsym > 29) {
                return FC_ERR_INVALID_FORMAT;
            }
            st = fc_br_bits(br, fc_dist_extra[dsym], &dextra);
            if (st != FC_OK) {
                return st;
            }
            distance = (uint32_t)fc_dist_base[dsym] + dextra;

            produced = out->len - start_len;
            if ((size_t)distance > produced) {
                return FC_ERR_INVALID_FORMAT;
            }
            /* Whole match must fit under the limit before any of it is
             * emitted; the per-byte appends below are then within cap. */
            st = fc_out_check_cap(out, (size_t)length, limit);
            if (st != FC_OK) {
                return st;
            }
            if (length >= 8u && distance >= length) {
                /* Non-overlapping: the source bytes are all already
                 * produced, so one memcpy copies exactly the bytes the
                 * byte loop would. Reserve first, then take the source
                 * pointer, since reserve may realloc out->data. */
                st = fc_buffer_reserve(out, (size_t)length);
                if (st != FC_OK) {
                    return st;
                }
                // NOLINTNEXTLINE
                memcpy(out->data + out->len, out->data + (out->len - (size_t)distance),
                       (size_t)length);
                out->len += (size_t)length;
            } else {
                for (k = 0; k < length; k++) {
                    size_t src = out->len - (size_t)distance;
                    uint8_t b = out->data[src];
                    st = fc_buffer_append_u8(out, b);
                    if (st != FC_OK) {
                        return st;
                    }
                }
            }
        }
    }
}

static fc_status_t fc_inflate_fixed_block(fc_bit_reader_t *br, fc_buffer_t *out, size_t start_len,
                                          size_t limit)
{
    uint8_t lit_lengths[FC_LITLEN_SYMBOLS];
    uint8_t dist_lengths[FC_DIST_SYMBOLS];
    fc_huffman_t lit;
    fc_huffman_t dist;
    int i;
    fc_status_t st;

    for (i = 0; i < 144; i++) {
        lit_lengths[i] = 8;
    }
    for (i = 144; i < 256; i++) {
        lit_lengths[i] = 9;
    }
    for (i = 256; i < 280; i++) {
        lit_lengths[i] = 7;
    }
    for (i = 280; i < 288; i++) {
        lit_lengths[i] = 8;
    }
    for (i = 0; i < FC_DIST_SYMBOLS; i++) {
        dist_lengths[i] = 5;
    }
    st = fc_huff_build(&lit, lit_lengths, FC_LITLEN_SYMBOLS, 0, 0);
    if (st != FC_OK) {
        return st;
    }
    st = fc_huff_build(&dist, dist_lengths, FC_DIST_SYMBOLS, 0, 0);
    if (st != FC_OK) {
        return st;
    }
    return fc_inflate_compressed(br, out, &lit, &dist, start_len, limit);
}

static fc_status_t fc_inflate_dynamic_block(fc_bit_reader_t *br, fc_buffer_t *out, size_t start_len,
                                            size_t limit)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};
    uint32_t v = 0;
    int nlit;
    int ndist;
    int nclen;
    int i;
    uint8_t cl_lengths[19];
    uint8_t lengths[FC_LITLEN_SYMBOLS + FC_DIST_SYMBOLS];
    fc_huffman_t clh;
    fc_huffman_t lit;
    fc_huffman_t dist;
    fc_status_t st;
    int total;
    int idx = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(lengths, 0, sizeof(lengths));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(cl_lengths, 0, sizeof(cl_lengths));

    st = fc_br_bits(br, 5, &v);
    if (st != FC_OK) {
        return st;
    }
    nlit = (int)v + 257;
    st = fc_br_bits(br, 5, &v);
    if (st != FC_OK) {
        return st;
    }
    ndist = (int)v + 1;
    st = fc_br_bits(br, 4, &v);
    if (st != FC_OK) {
        return st;
    }
    nclen = (int)v + 4;
    if (nlit > 286 || ndist > 32 || nclen > 19) {
        return FC_ERR_INVALID_FORMAT;
    }

    for (i = 0; i < nclen; i++) {
        st = fc_br_bits(br, 3, &v);
        if (st != FC_OK) {
            return st;
        }
        cl_lengths[order[i]] = (uint8_t)v;
    }
    st = fc_huff_build(&clh, cl_lengths, 19, 1, 0);
    if (st != FC_OK) {
        return st;
    }

    total = nlit + ndist;
    while (idx < total) {
        int sym = 0;
        st = fc_huff_decode(br, &clh, &sym);
        if (st != FC_OK) {
            return st;
        }
        if (sym < 0 || sym > 18) {
            return FC_ERR_INVALID_FORMAT;
        }
        if (sym < 16) {
            lengths[idx] = (uint8_t)sym;
            idx++;
        } else if (sym == 16) {
            uint8_t prev;
            uint32_t rep;
            uint32_t k;
            if (idx == 0) {
                return FC_ERR_INVALID_FORMAT;
            }
            st = fc_br_bits(br, 2, &v);
            if (st != FC_OK) {
                return st;
            }
            rep = 3u + v;
            if ((size_t)rep > (size_t)(total - idx)) {
                return FC_ERR_INVALID_FORMAT;
            }
            prev = lengths[idx - 1];
            for (k = 0; k < rep; k++) {
                lengths[idx] = prev;
                idx++;
            }
        } else if (sym == 17) {
            uint32_t rep;
            uint32_t k;
            st = fc_br_bits(br, 3, &v);
            if (st != FC_OK) {
                return st;
            }
            rep = 3u + v;
            if ((size_t)rep > (size_t)(total - idx)) {
                return FC_ERR_INVALID_FORMAT;
            }
            for (k = 0; k < rep; k++) {
                lengths[idx] = 0;
                idx++;
            }
        } else { /* 18 */
            uint32_t rep;
            uint32_t k;
            st = fc_br_bits(br, 7, &v);
            if (st != FC_OK) {
                return st;
            }
            rep = 11u + v;
            if ((size_t)rep > (size_t)(total - idx)) {
                return FC_ERR_INVALID_FORMAT;
            }
            for (k = 0; k < rep; k++) {
                lengths[idx] = 0;
                idx++;
            }
        }
    }

    if (lengths[256] == 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_huff_build(&lit, lengths, nlit, 0, 0);
    if (st != FC_OK) {
        return st;
    }
    st = fc_huff_build(&dist, lengths + nlit, ndist, 1, 1);
    if (st != FC_OK) {
        return st;
    }
    return fc_inflate_compressed(br, out, &lit, &dist, start_len, limit);
}

static fc_status_t fc_deflate_decompress_capped(const uint8_t *in, size_t in_len, size_t limit,
                                                fc_buffer_t *out)
{
    fc_bit_reader_t br;
    size_t start_len;
    int final_block = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (in == NULL && in_len > 0) {
        return FC_ERR_INVALID_ARG;
    }
    start_len = out->len;
    fc_br_init(&br, in, in_len);

    while (!final_block) {
        uint32_t v = 0;
        uint32_t btype = 0;
        fc_status_t st = fc_br_bits(&br, 1, &v);
        if (st != FC_OK) {
            return st;
        }
        final_block = (v != 0);
        st = fc_br_bits(&br, 2, &btype);
        if (st != FC_OK) {
            return st;
        }
        if (btype == 0) {
            st = fc_inflate_stored(&br, out, limit);
        } else if (btype == 1) {
            st = fc_inflate_fixed_block(&br, out, start_len, limit);
        } else if (btype == 2) {
            st = fc_inflate_dynamic_block(&br, out, start_len, limit);
        } else {
            return FC_ERR_INVALID_FORMAT;
        }
        if (st != FC_OK) {
            return st;
        }
    }
    return FC_OK;
}

fc_status_t fc_deflate_decompress(const uint8_t *in, size_t in_len, fc_buffer_t *out)
{
    return fc_deflate_decompress_capped(in, in_len, FC_MAX_OUTPUT, out);
}

static fc_status_t fc_zlib_decompress_capped(const uint8_t *in, size_t in_len, size_t limit,
                                             fc_buffer_t *out)
{
    uint32_t cmf;
    uint32_t flg;
    uint32_t expected_adler;
    size_t start_len;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (in == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (in_len < 6) {
        return FC_ERR_TRUNCATED;
    }
    cmf = in[0];
    flg = in[1];
    if (((cmf << 8) + flg) % 31u != 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((cmf & 0x0Fu) != 8u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((cmf >> 4) > 7u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if ((flg & 0x20u) != 0) {
        return FC_ERR_UNSUPPORTED; /* FDICT: preset dictionary */
    }

    start_len = out->len;
    st = fc_deflate_decompress_capped(in + 2, in_len - 6, limit, out);
    if (st != FC_OK) {
        return st;
    }
    expected_adler = ((uint32_t)in[in_len - 4] << 24) | ((uint32_t)in[in_len - 3] << 16) |
                     ((uint32_t)in[in_len - 2] << 8) | (uint32_t)in[in_len - 1];
    {
        const uint8_t *produced = out->data;
        size_t produced_len = out->len - start_len;
        uint32_t actual;
        if (produced_len == 0) {
            actual = fc_adler32((const uint8_t *)"", 0);
        } else {
            actual = fc_adler32(produced + start_len, produced_len);
        }
        if (actual != expected_adler) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    return FC_OK;
}

fc_status_t fc_zlib_decompress(const uint8_t *in, size_t in_len, fc_buffer_t *out)
{
    return fc_zlib_decompress_capped(in, in_len, FC_MAX_OUTPUT, out);
}

fc_status_t fc_zlib_decompress_bounded(const uint8_t *in, size_t in_len, size_t max_out,
                                       fc_buffer_t *out)
{
    size_t limit = 0;
    fc_status_t st;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    /* max_out bounds bytes produced by this call on top of what is
     * already in *out, so the absolute limit is out->len + max_out. */
    st = fc_checked_add_size(out->len, max_out, &limit);
    if (st != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    return fc_zlib_decompress_capped(in, in_len, limit, out);
}

/* ------------------------------------------------------------ Compress */

#include "framecore/fc_alloc.h"

/* Real DEFLATE compression: LZ77 (hash chains over a 32 KiB window,
 * greedy with one step of lazy matching) + fixed Huffman coding
 * (RFC 1951 section 3.2.6). Input is split into 65535-byte blocks; per
 * block the exact fixed-block bit cost is compared against the stored
 * cost and the cheaper encoding is emitted, so incompressible data
 * never expands by more than the stored-block overhead. */
#define FC_CMP_HASH_BITS 15
#define FC_CMP_HASH_SIZE (1 << FC_CMP_HASH_BITS)
#define FC_CMP_WINDOW_SIZE 32768
#define FC_CMP_WINDOW_MASK (FC_CMP_WINDOW_SIZE - 1)
#define FC_CMP_MAX_CHAIN 128
#define FC_CMP_MIN_MATCH 3
#define FC_CMP_MAX_MATCH 258
#define FC_CMP_BLOCK_INPUT 65535

typedef struct {
    uint16_t len;  /* 0 => literal in lit */
    uint16_t dist; /* match distance, valid when len != 0 */
    uint8_t lit;
} fc_cmp_token_t;

typedef struct {
    const uint8_t *in;
    size_t in_len;
    int32_t *head; /* hash bucket -> newest position, -1 if none */
    int32_t *prev; /* ring by position & window mask -> older position */
    size_t inserted; /* positions in [0, inserted) are in the chains */
} fc_cmp_matcher_t;

typedef struct {
    uint16_t lit_code[FC_LITLEN_SYMBOLS];
    uint8_t lit_len[FC_LITLEN_SYMBOLS];
    uint16_t dist_code[FC_DIST_SYMBOLS];
} fc_cmp_fixed_t;

/* ------------------------------------------------------- Bit writer (LSB) */

typedef struct {
    fc_buffer_t *out;
    uint32_t bitbuf;
    int bitcnt; /* bits buffered but not yet flushed; < 32 between calls */
} fc_cmp_bw_t;

/* Flushes the low 32 buffered bits as 4 bytes, least-significant byte
 * first: the same byte order fc_cmp_bw_put used to emit one by one. */
static fc_status_t fc_cmp_bw_flush32(fc_cmp_bw_t *bw)
{
    uint8_t bytes[4];
    int i;
    for (i = 0; i < 4; i++) {
        bytes[i] = (uint8_t)((bw->bitbuf >> (unsigned)(i * 8)) & 0xFFu);
    }
    bw->bitbuf = 0;
    bw->bitcnt = 0;
    return fc_buffer_append(bw->out, bytes, sizeof(bytes));
}

/* Appends the low nbits bits of value, least-significant bit first.
 * Bits accumulate in the 32-bit buffer across calls and leave in
 * batches of 4 bytes, so the emitted byte stream is unchanged. */
static fc_status_t fc_cmp_bw_put(fc_cmp_bw_t *bw, uint32_t value, int nbits)
{
    if (nbits <= 0) {
        return FC_OK;
    }
    while (nbits > 0) {
        int space = 32 - bw->bitcnt;
        int take = nbits < space ? nbits : space;
        uint32_t mask = take >= 32 ? 0xFFFFFFFFu : ((1u << (unsigned)take) - 1u);
        bw->bitbuf |= (value & mask) << (unsigned)bw->bitcnt;
        bw->bitcnt += take;
        value = take >= 32 ? 0u : value >> (unsigned)take;
        nbits -= take;
        if (bw->bitcnt == 32) {
            fc_status_t st = fc_cmp_bw_flush32(bw);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

/* Pads with zero bits to the next byte boundary (stored-block align,
 * and the final partial byte of the stream). Complete bytes still in
 * the buffer leave first, then the padded partial byte if any. */
static fc_status_t fc_cmp_bw_align(fc_cmp_bw_t *bw)
{
    while (bw->bitcnt >= 8) {
        fc_status_t st = fc_buffer_append_u8(bw->out, (uint8_t)(bw->bitbuf & 0xFFu));
        if (st != FC_OK) {
            return st;
        }
        bw->bitbuf >>= 8;
        bw->bitcnt -= 8;
    }
    if (bw->bitcnt == 0) {
        return FC_OK;
    }
    {
        fc_status_t st = fc_buffer_append_u8(bw->out, (uint8_t)(bw->bitbuf & 0xFFu));
        bw->bitbuf = 0;
        bw->bitcnt = 0;
        return st;
    }
}

static uint32_t fc_cmp_reverse_bits(uint32_t code, int len)
{
    uint32_t rev = 0;
    int i;
    for (i = 0; i < len; i++) {
        rev = (rev << 1) | ((code >> (unsigned)i) & 1u);
    }
    return rev;
}

/* Huffman codes are written most-significant bit first, so the code is
 * bit-reversed and then the LSB-first writer emits it in order. */
static fc_status_t fc_cmp_bw_put_huff(fc_cmp_bw_t *bw, uint32_t code, int len)
{
    return fc_cmp_bw_put(bw, fc_cmp_reverse_bits(code, len), len);
}

/* --------------------------------------------------------- Fixed Huffman */

/* Canonical code assignment (RFC 1951 section 3.2.2) for given lengths. */
static void fc_cmp_build_codes(const uint8_t *lengths, int n, uint16_t *codes)
{
    uint16_t count[FC_MAXBITS + 1];
    uint16_t next[FC_MAXBITS + 1];
    uint32_t code = 0;
    int bits;
    int sym;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(count, 0, sizeof(count));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(next, 0, sizeof(next));
    for (sym = 0; sym < n; sym++) {
        count[lengths[sym]]++;
    }
    for (bits = 1; bits <= FC_MAXBITS; bits++) {
        code = (code + count[bits - 1]) << 1;
        next[bits] = (uint16_t)code;
    }
    for (sym = 0; sym < n; sym++) {
        if (lengths[sym] != 0) {
            codes[sym] = next[lengths[sym]];
            next[lengths[sym]]++;
        }
    }
}

static void fc_cmp_fixed_init(fc_cmp_fixed_t *fixed)
{
    uint8_t dist_lengths[FC_DIST_SYMBOLS];
    int i;

    for (i = 0; i < 144; i++) {
        fixed->lit_len[i] = 8;
    }
    for (i = 144; i < 256; i++) {
        fixed->lit_len[i] = 9;
    }
    for (i = 256; i < 280; i++) {
        fixed->lit_len[i] = 7;
    }
    for (i = 280; i < 288; i++) {
        fixed->lit_len[i] = 8;
    }
    for (i = 0; i < FC_DIST_SYMBOLS; i++) {
        dist_lengths[i] = 5;
    }
    fc_cmp_build_codes(fixed->lit_len, FC_LITLEN_SYMBOLS, fixed->lit_code);
    fc_cmp_build_codes(dist_lengths, FC_DIST_SYMBOLS, fixed->dist_code);
}

/* Index (0..28) into fc_length_base/extra for a match length. Length
 * 258 must use symbol 285 (index 28, no extra bits). */
static int fc_cmp_length_index(int length)
{
    int li;
    if (length >= 258) {
        return 28;
    }
    for (li = 0; li < 28; li++) {
        if (length < (int)fc_length_base[li + 1]) {
            return li;
        }
    }
    return 28;
}

/* Index (0..29) into fc_dist_base/extra for a match distance. */
static int fc_cmp_dist_index(int dist)
{
    int ds;
    for (ds = 0; ds < 29; ds++) {
        if (dist < (int)fc_dist_base[ds + 1]) {
            return ds;
        }
    }
    return 29;
}

/* ------------------------------------------------------------ LZ77 match */

static uint32_t fc_cmp_hash3(const uint8_t *p)
{
    return ((((uint32_t)p[0] << 10) ^ ((uint32_t)p[1] << 5) ^ (uint32_t)p[2]) &
            (uint32_t)(FC_CMP_HASH_SIZE - 1));
}

static void fc_cmp_insert_pos(fc_cmp_matcher_t *m, size_t pos)
{
    uint32_t h;
    if (pos + 2 >= m->in_len) {
        return; /* fewer than 3 bytes left in the whole input */
    }
    h = fc_cmp_hash3(m->in + pos);
    m->prev[pos & (size_t)FC_CMP_WINDOW_MASK] = m->head[h];
    m->head[h] = (int32_t)pos;
}

static void fc_cmp_insert_until(fc_cmp_matcher_t *m, size_t target)
{
    while (m->inserted < target) {
        fc_cmp_insert_pos(m, m->inserted);
        m->inserted++;
    }
}

/* Longest match at pos within [pos, block_end), searching the hash
 * chain of earlier positions. Sets out_len/out_dist to 0 if none. */
static void fc_cmp_find_match(const fc_cmp_matcher_t *m, size_t pos, size_t block_end,
                              int *out_len, int *out_dist)
{
    size_t max_len;
    int32_t cand;
    int best_len = 0;
    int best_dist = 0;
    int chain = FC_CMP_MAX_CHAIN;

    *out_len = 0;
    *out_dist = 0;
    if (block_end <= pos || block_end - pos < (size_t)FC_CMP_MIN_MATCH) {
        return;
    }
    if (pos + 2 >= m->in_len) {
        return;
    }
    max_len = block_end - pos;
    if (max_len > (size_t)FC_CMP_MAX_MATCH) {
        max_len = (size_t)FC_CMP_MAX_MATCH;
    }
    cand = m->head[fc_cmp_hash3(m->in + pos)];
    while (cand >= 0 && chain > 0) {
        size_t c = (size_t)cand;
        size_t dist;
        int len;
        chain--;
        if (c >= pos) {
            break; /* chains only hold positions already passed */
        }
        dist = pos - c;
        if (dist == 0 || dist > (size_t)FC_CMP_WINDOW_SIZE) {
            break; /* older candidates are only further away */
        }
        /* A longer match must agree at offset best_len; cheap reject. */
        if (best_len >= FC_CMP_MIN_MATCH && (size_t)best_len < max_len &&
            m->in[c + (size_t)best_len] != m->in[pos + (size_t)best_len]) {
            cand = m->prev[c & (size_t)FC_CMP_WINDOW_MASK];
            continue;
        }
        len = 0;
        while ((size_t)len < max_len && m->in[c + (size_t)len] == m->in[pos + (size_t)len]) {
            len++;
        }
        if (len >= FC_CMP_MIN_MATCH && len > best_len) {
            best_len = len;
            best_dist = (int)dist;
            if ((size_t)len >= max_len) {
                break;
            }
        }
        cand = m->prev[c & (size_t)FC_CMP_WINDOW_MASK];
    }
    if (best_len >= FC_CMP_MIN_MATCH) {
        *out_len = best_len;
        *out_dist = best_dist;
    }
}

/* Tokenizes [start, end) with greedy matching plus one lazy step: if
 * the match at pos+1 is longer than the match at pos, emit pos as a
 * literal instead. On entry m->inserted == start; on exit it is end.
 * toks must hold at least (end - start) tokens. */
static void fc_cmp_tokenize_block(fc_cmp_matcher_t *m, size_t start, size_t end,
                                  fc_cmp_token_t *toks, size_t *out_count)
{
    size_t i = start;
    size_t n = 0;

    while (i < end) {
        int len = 0;
        int dist = 0;
        fc_cmp_find_match(m, i, end, &len, &dist);
        if (len >= FC_CMP_MIN_MATCH) {
            int use_match = 1;
            if (i + 1 < end) {
                int len2 = 0;
                int dist2 = 0;
                fc_cmp_insert_until(m, i + 1);
                fc_cmp_find_match(m, i + 1, end, &len2, &dist2);
                if (len2 > len) {
                    toks[n].len = 0;
                    toks[n].dist = 0;
                    toks[n].lit = m->in[i];
                    n++;
                    i++;
                    use_match = 0;
                }
            }
            if (use_match) {
                toks[n].len = (uint16_t)len;
                toks[n].dist = (uint16_t)dist;
                toks[n].lit = 0;
                n++;
                if (len >= 32 && m->inserted < i + (size_t)len - 1u) {
                    /* Long match (zlib-style skip): do not insert hash
                     * entries for the interior positions. Jump the
                     * inserted cursor to the last matched position so
                     * the insert below adds only that one, and the next
                     * search still sees a candidate ending at i + len.
                     * Later matches may be missed where an interior
                     * position would have won, so output may grow
                     * slightly; every token still encodes a real match
                     * or literal, hence the stream stays valid.
                     * Inserted still ends at i + len on this path,
                     * keeping the entry invariant. */
                    m->inserted = i + (size_t)len - 1u;
                }
                fc_cmp_insert_until(m, i + (size_t)len);
                i += (size_t)len;
            }
        } else {
            toks[n].len = 0;
            toks[n].dist = 0;
            toks[n].lit = m->in[i];
            n++;
            fc_cmp_insert_until(m, i + 1);
            i++;
        }
    }
    *out_count = n;
}

/* ------------------------------------------------------------- Emitters */

/* Exact bit cost of a fixed block holding these tokens (3-bit header,
 * tokens, 7-bit end-of-block), excluding any final byte padding. */
static size_t fc_cmp_fixed_bits(const fc_cmp_fixed_t *fixed, const fc_cmp_token_t *toks,
                                size_t count)
{
    size_t bits = 3u + fixed->lit_len[256];
    size_t i;

    for (i = 0; i < count; i++) {
        if (toks[i].len == 0) {
            bits += fixed->lit_len[toks[i].lit];
        } else {
            int li = fc_cmp_length_index(toks[i].len);
            int ds = fc_cmp_dist_index(toks[i].dist);
            bits += (size_t)fixed->lit_len[257 + li] + fc_length_extra[li] + 5u +
                    fc_dist_extra[ds];
        }
    }
    return bits;
}

static fc_status_t fc_cmp_emit_token(fc_cmp_bw_t *bw, const fc_cmp_fixed_t *fixed,
                                     const fc_cmp_token_t *tok)
{
    fc_status_t st;
    int li;
    int ds;

    if (tok->len == 0) {
        return fc_cmp_bw_put_huff(bw, fixed->lit_code[tok->lit], fixed->lit_len[tok->lit]);
    }
    li = fc_cmp_length_index(tok->len);
    st = fc_cmp_bw_put_huff(bw, fixed->lit_code[257 + li], fixed->lit_len[257 + li]);
    if (st != FC_OK) {
        return st;
    }
    st = fc_cmp_bw_put(bw, (uint32_t)(tok->len - (int)fc_length_base[li]),
                       fc_length_extra[li]);
    if (st != FC_OK) {
        return st;
    }
    ds = fc_cmp_dist_index(tok->dist);
    st = fc_cmp_bw_put_huff(bw, fixed->dist_code[ds], 5);
    if (st != FC_OK) {
        return st;
    }
    return fc_cmp_bw_put(bw, (uint32_t)(tok->dist - (int)fc_dist_base[ds]),
                         fc_dist_extra[ds]);
}

static fc_status_t fc_cmp_emit_fixed_block(fc_cmp_bw_t *bw, const fc_cmp_fixed_t *fixed,
                                           const fc_cmp_token_t *toks, size_t count, int last)
{
    fc_status_t st = fc_cmp_bw_put(bw, last ? 1u : 0u, 1); /* BFINAL */
    size_t i;

    if (st != FC_OK) {
        return st;
    }
    st = fc_cmp_bw_put(bw, 1u, 2); /* BTYPE = 01 (fixed Huffman) */
    if (st != FC_OK) {
        return st;
    }
    for (i = 0; i < count; i++) {
        st = fc_cmp_emit_token(bw, fixed, &toks[i]);
        if (st != FC_OK) {
            return st;
        }
    }
    return fc_cmp_bw_put_huff(bw, fixed->lit_code[256], fixed->lit_len[256]);
}

/* len must be <= 65535. */
static fc_status_t fc_cmp_emit_stored_block(fc_cmp_bw_t *bw, const uint8_t *data, size_t len,
                                            int last)
{
    fc_status_t st = fc_cmp_bw_put(bw, last ? 1u : 0u, 1); /* BFINAL */

    if (st != FC_OK) {
        return st;
    }
    st = fc_cmp_bw_put(bw, 0u, 2); /* BTYPE = 00 (stored) */
    if (st != FC_OK) {
        return st;
    }
    st = fc_cmp_bw_align(bw);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u16le(bw->out, (uint16_t)len);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u16le(bw->out, (uint16_t) ~(uint16_t)len);
    if (st != FC_OK) {
        return st;
    }
    if (len == 0) {
        return FC_OK;
    }
    return fc_buffer_append(bw->out, data, len);
}

fc_status_t fc_deflate_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out)
{
    fc_cmp_fixed_t fixed;
    fc_cmp_bw_t bw;
    fc_status_t st;
    size_t offset = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (in == NULL && in_len > 0) {
        return FC_ERR_INVALID_ARG;
    }
    fc_cmp_fixed_init(&fixed);
    bw.out = out;
    bw.bitbuf = 0;
    bw.bitcnt = 0;

    if (in_len == 0) {
        /* One final fixed block holding only the end-of-block symbol. */
        st = fc_cmp_bw_put(&bw, 1u, 1);
        if (st != FC_OK) {
            return st;
        }
        st = fc_cmp_bw_put(&bw, 1u, 2);
        if (st != FC_OK) {
            return st;
        }
        st = fc_cmp_bw_put_huff(&bw, fixed.lit_code[256], fixed.lit_len[256]);
        if (st != FC_OK) {
            return st;
        }
        return fc_cmp_bw_align(&bw);
    }

    if (in_len > (size_t)INT32_MAX) {
        /* Chain positions are int32; stay valid with stored blocks. */
        while (offset < in_len) {
            size_t remaining = in_len - offset;
            size_t chunk = remaining < (size_t)FC_CMP_BLOCK_INPUT
                               ? remaining
                               : (size_t)FC_CMP_BLOCK_INPUT;
            int last = (offset + chunk == in_len);
            st = fc_cmp_emit_stored_block(&bw, in + offset, chunk, last);
            if (st != FC_OK) {
                return st;
            }
            offset += chunk;
        }
        return FC_OK;
    }

    {
        int32_t *head = (int32_t *)fc_mem_calloc(NULL, (size_t)FC_CMP_HASH_SIZE,
                                                 sizeof(int32_t));
        int32_t *prev = (int32_t *)fc_mem_calloc(NULL, (size_t)FC_CMP_HASH_SIZE,
                                                 sizeof(int32_t));
        size_t tok_cap = in_len < (size_t)FC_CMP_BLOCK_INPUT ? in_len
                                                              : (size_t)FC_CMP_BLOCK_INPUT;
        fc_cmp_token_t *toks =
            (fc_cmp_token_t *)fc_mem_alloc(NULL, tok_cap * sizeof(fc_cmp_token_t));
        fc_cmp_matcher_t matcher;
        size_t hi;

        if (head == NULL || prev == NULL || toks == NULL) {
            fc_mem_free(NULL, head);
            fc_mem_free(NULL, prev);
            fc_mem_free(NULL, toks);
            return FC_ERR_OOM;
        }
        for (hi = 0; hi < (size_t)FC_CMP_HASH_SIZE; hi++) {
            head[hi] = -1;
            prev[hi] = -1;
        }
        matcher.in = in;
        matcher.in_len = in_len;
        matcher.head = head;
        matcher.prev = prev;
        matcher.inserted = 0;

        while (offset < in_len) {
            size_t remaining = in_len - offset;
            size_t chunk = remaining < (size_t)FC_CMP_BLOCK_INPUT
                               ? remaining
                               : (size_t)FC_CMP_BLOCK_INPUT;
            int last = (offset + chunk == in_len);
            size_t ntok = 0;
            size_t fixed_bits;
            size_t used;
            size_t pad;
            size_t stored_bits;

            fc_cmp_tokenize_block(&matcher, offset, offset + chunk, toks, &ntok);
            fixed_bits = fc_cmp_fixed_bits(&fixed, toks, ntok);
            used = (size_t)((bw.bitcnt + 3) % 8);
            pad = used == 0 ? 0 : 8 - used;
            stored_bits = 3 + pad + 32 + chunk * 8;
            if (fixed_bits <= stored_bits) {
                st = fc_cmp_emit_fixed_block(&bw, &fixed, toks, ntok, last);
            } else {
                st = fc_cmp_emit_stored_block(&bw, in + offset, chunk, last);
            }
            if (st != FC_OK) {
                fc_mem_free(NULL, toks);
                fc_mem_free(NULL, prev);
                fc_mem_free(NULL, head);
                return st;
            }
            offset += chunk;
        }
        st = fc_cmp_bw_align(&bw);
        fc_mem_free(NULL, toks);
        fc_mem_free(NULL, prev);
        fc_mem_free(NULL, head);
        return st;
    }
}

fc_status_t fc_zlib_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out)
{
    fc_status_t st;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (in == NULL && in_len > 0) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_buffer_append_u8(out, 0x78u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u8(out, 0x9Cu);
    if (st != FC_OK) {
        return st;
    }
    st = fc_deflate_compress(in, in_len, out);
    if (st != FC_OK) {
        return st;
    }
    return fc_buffer_append_u32be(out, fc_adler32(in, in_len));
}
