#include "framecore/fc_flac.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_error.h"
#include <stdint.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"

/* Clean-room FLAC decoder (RFC 9639 / Xiph FLAC format), streamable subset
   pinned by fc_flac.h: STREAMINFO + VORBIS_COMMENT metadata, constant /
   verbatim / fixed / LPC subframes, Rice residuals, wasted bits, stereo
   decorrelation, header CRC-8 and frame CRC-16 verification. There is no
   resynchronisation search mid-stream: a bad sync or CRC is an error.
   Mid-stream changes of channel count are rejected (single output buffer);
   per-frame sample-rate / bit-depth codes are honoured for decoding and
   samples are converted to the STREAMINFO output format. */

typedef struct {
    uint32_t sample_rate;
    uint32_t channels;
    int bits_per_sample;
    uint64_t total_samples;
    uint32_t min_blocksize;
    uint32_t max_blocksize;
    fc_audio_metadata_t meta;
    size_t frames_offset;
} flac_stream_t;

/* ---------- MSB-first bit reader (strict bounds, no OOB) ---------- */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t byte_pos; /* next byte to load into bitbuf */
    uint64_t bitbuf; /* valid bits live in the low bitcnt bits */
    uint32_t bitcnt; /* next bit is bit (bitcnt - 1) */
    uint64_t bits_consumed;
} flac_br_t;

static void flac_br_init(flac_br_t *br, const uint8_t *data, size_t len, size_t start_byte)
{
    br->data = data;
    br->len = len;
    br->byte_pos = start_byte;
    br->bitbuf = 0;
    br->bitcnt = 0;
    br->bits_consumed = (uint64_t)start_byte * 8u;
}

static void flac_br_refill(flac_br_t *br, uint32_t need)
{
    while (br->bitcnt < need && br->byte_pos < br->len && br->bitcnt <= 56u) {
        br->bitbuf = (br->bitbuf << 8) | (uint64_t)br->data[br->byte_pos];
        br->byte_pos++;
        br->bitcnt += 8u;
    }
}

static fc_status_t flac_br_read(flac_br_t *br, uint32_t nbits, uint64_t *out)
{
    uint64_t mask = 0;
    uint32_t shift = 0;

    if (br == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (nbits == 0u) {
        *out = 0;
        return FC_OK;
    }
    if (nbits > 64u) {
        return FC_ERR_INVALID_ARG;
    }
    flac_br_refill(br, nbits);
    if (br->bitcnt < nbits) {
        return FC_ERR_TRUNCATED;
    }
    shift = br->bitcnt - nbits;
    mask = (nbits == 64u) ? UINT64_MAX : ((1ULL << nbits) - 1ULL);
    *out = (br->bitbuf >> shift) & mask;
    br->bitcnt -= nbits;
    if (br->bitcnt == 0u) {
        br->bitbuf = 0;
    } else {
        br->bitbuf &= ((1ULL << br->bitcnt) - 1ULL);
    }
    br->bits_consumed += (uint64_t)nbits;
    return FC_OK;
}

static fc_status_t flac_br_read_bit(flac_br_t *br, uint32_t *out)
{
    uint64_t v = 0;
    fc_status_t st = flac_br_read(br, 1u, &v);
    if (st == FC_OK) {
        *out = (uint32_t)v;
    }
    return st;
}

static uint32_t flac_u64_msb_index(uint64_t v)
{
    uint32_t i = 0;
    while (v > 1u) {
        v >>= 1;
        i++;
    }
    return i;
}

/* Count zero bits up to and excluding the terminating one bit. */
static fc_status_t flac_br_count_unary_zeros(flac_br_t *br, uint64_t *out)
{
    uint64_t count = 0;

    if (br == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    for (;;) {
        flac_br_refill(br, 8u);
        if (br->bitcnt == 0u) {
            return FC_ERR_TRUNCATED;
        }
        if (br->bitbuf == 0u) {
            count += (uint64_t)br->bitcnt;
            br->bits_consumed += (uint64_t)br->bitcnt;
            br->bitcnt = 0;
            br->bitbuf = 0;
            continue;
        }
        {
            uint32_t msb = flac_u64_msb_index(br->bitbuf);
            uint32_t zeros = (br->bitcnt - 1u) - msb;
            uint32_t consume = zeros + 1u;
            count += (uint64_t)zeros;
            br->bits_consumed += (uint64_t)consume;
            br->bitcnt -= consume;
            if (br->bitcnt == 0u) {
                br->bitbuf = 0;
            } else {
                br->bitbuf &= ((1ULL << br->bitcnt) - 1ULL);
            }
            *out = count;
            return FC_OK;
        }
    }
}

static fc_status_t flac_br_align_byte(flac_br_t *br)
{
    uint32_t rem = (uint32_t)(br->bits_consumed & 7ULL);
    uint64_t discard = 0;
    if (rem == 0u) {
        return FC_OK;
    }
    return flac_br_read(br, 8u - rem, &discard);
}

/* Signed big-endian read of nbits (1..33 enough for every FLAC field here). */
static fc_status_t flac_br_read_signed(flac_br_t *br, uint32_t nbits, int64_t *out)
{
    uint64_t u = 0;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (nbits == 0u) {
        *out = 0;
        return FC_OK;
    }
    if (nbits > 33u) {
        return FC_ERR_INVALID_ARG;
    }
    st = flac_br_read(br, nbits, &u);
    if (st != FC_OK) {
        return st;
    }
    if ((u & (1ULL << (nbits - 1u))) != 0u) {
        *out = (int64_t)u - (int64_t)(1ULL << nbits);
    } else {
        *out = (int64_t)u;
    }
    return FC_OK;
}

/* UTF-8-like coded frame/sample number: returns the value, caller ignores it. */
static fc_status_t flac_br_read_coded_number(flac_br_t *br, uint64_t *out)
{
    uint64_t first = 0;
    uint64_t value = 0;
    uint32_t leading = 0;
    uint32_t nbytes = 0;
    uint32_t init_bits = 0;
    uint32_t i = 0;
    fc_status_t st = flac_br_read(br, 8u, &first);

    if (st != FC_OK) {
        return st;
    }
    while (leading < 8u && ((first >> (7u - leading)) & 1ULL) != 0u) {
        leading++;
    }
    if (leading == 1u || leading > 7u) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (leading == 0u) {
        nbytes = 1u;
        init_bits = 7u;
    } else {
        nbytes = leading;
        init_bits = 7u - leading;
    }
    value = (init_bits == 0u) ? 0u : (first & ((1ULL << init_bits) - 1ULL));
    for (i = 1u; i < nbytes; i++) {
        uint64_t b = 0;
        st = flac_br_read(br, 8u, &b);
        if (st != FC_OK) {
            return st;
        }
        if ((b & 0xC0ULL) != 0x80ULL) {
            return FC_ERR_INVALID_FORMAT;
        }
        value = (value << 6) | (b & 0x3FULL);
    }
    *out = value;
    return FC_OK;
}

/* ---------- CRCs ---------- */

static uint8_t flac_crc8(const uint8_t *data, size_t start, size_t end)
{
    uint8_t crc = 0;
    size_t i = 0;
    for (i = start; i < end; i++) {
        int bit = 0;
        crc = (uint8_t)(crc ^ data[i]);
        for (bit = 0; bit < 8; bit++) {
            if ((crc & 0x80u) != 0u) {
                crc = (uint8_t)(((unsigned int)crc << 1) ^ 0x07u);
            } else {
                crc = (uint8_t)((unsigned int)crc << 1);
            }
        }
    }
    return crc;
}

static uint16_t flac_crc16(const uint8_t *data, size_t start, size_t end)
{
    uint16_t crc = 0;
    size_t i = 0;
    for (i = start; i < end; i++) {
        int bit = 0;
        crc = (uint16_t)(crc ^ ((uint16_t)data[i] << 8));
        for (bit = 0; bit < 8; bit++) {
            if ((crc & 0x8000u) != 0u) {
                crc = (uint16_t)(((unsigned int)crc << 1) ^ 0x8005u);
            } else {
                crc = (uint16_t)((unsigned int)crc << 1);
            }
        }
    }
    return crc;
}

/* ---------- integer helpers ---------- */

/* Arithmetic (floor) right shift, correct for negative values. */
static int64_t flac_floor_shift_i64(int64_t v, uint32_t shift)
{
    uint64_t mag = 0;
    uint64_t q = 0;

    if (shift == 0u) {
        return v;
    }
    if (shift >= 64u) {
        return (v < 0) ? -1 : 0;
    }
    if (v >= 0) {
        return v >> shift;
    }
    mag = (uint64_t)(-(v + 1)) + 1ULL;
    q = (mag + ((1ULL << shift) - 1ULL)) >> shift;
    if (q == (1ULL << 63)) {
        return INT64_MIN;
    }
    return -(int64_t)q;
}

static int64_t flac_shift_left_i64(int64_t v, uint32_t shift)
{
    uint64_t mag = 0;
    uint64_t limit = 0;
    uint64_t shifted = 0;

    if (shift == 0u || v == 0) {
        return v;
    }
    if (v > 0) {
        mag = (uint64_t)v;
        if (shift >= 64u || mag > (uint64_t)INT64_MAX >> shift) {
            return INT64_MAX;
        }
        return (int64_t)(mag << shift);
    }
    mag = (uint64_t)(-(v + 1)) + 1ULL;
    limit = (uint64_t)INT64_MAX + 1ULL;
    if (shift >= 64u || mag > (limit >> shift)) {
        return INT64_MIN;
    }
    shifted = mag << shift;
    if (shifted == (1ULL << 63)) {
        return INT64_MIN;
    }
    return -(int64_t)shifted;
}

static int flac_sample_fits_bps(int64_t v, uint32_t bps)
{
    int64_t lo = 0;
    int64_t hi = 0;

    if (bps == 0u || bps > 62u) {
        return 0;
    }
    lo = -(int64_t)(1ULL << (bps - 1u));
    hi = (int64_t)((1ULL << (bps - 1u)) - 1ULL);
    return (v >= lo && v <= hi) ? 1 : 0;
}

static fc_audio_format_t flac_format_for_bps(int bps)
{
    if (bps <= 16) {
        return FC_AUDIO_FMT_S16;
    }
    if (bps <= 24) {
        return FC_AUDIO_FMT_S24;
    }
    return FC_AUDIO_FMT_S32;
}

/* ---------- metadata ---------- */

static uint16_t flac_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t flac_be24(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static uint32_t flac_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void flac_parse_streaminfo(const uint8_t *blk, flac_stream_t *info)
{
    info->min_blocksize = flac_be16(blk + 0);
    info->max_blocksize = flac_be16(blk + 2);
    /* bytes 4..9 min/max frame size: not needed */
    info->sample_rate =
        ((uint32_t)blk[10] << 12) | ((uint32_t)blk[11] << 4) | ((uint32_t)blk[12] >> 4);
    info->channels = (uint32_t)(((blk[12] >> 1) & 0x7u) + 1u);
    info->bits_per_sample = (int)((((blk[12] & 1u) << 4) | (blk[13] >> 4)) + 1u);
    info->total_samples = (((uint64_t)(blk[13] & 0xFu)) << 32) | (uint64_t)flac_be32(blk + 14);
    /* bytes 18..33 MD5: not verified (frame CRCs still guard the stream) */
}

static int flac_key_equals_ci(const uint8_t *key, size_t key_len, const char *word)
{
    size_t wlen = strlen(word);
    size_t i = 0;
    if (key_len != wlen) {
        return 0;
    }
    for (i = 0; i < key_len; i++) {
        char c = (char)key[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        if (c != word[i]) {
            return 0;
        }
    }
    return 1;
}

static void flac_copy_tag(char *dst, size_t dst_size, const uint8_t *value, size_t value_len)
{
    size_t n = 0;
    if (dst == NULL || dst_size == 0u) {
        return;
    }
    n = (value_len < dst_size - 1u) ? value_len : (dst_size - 1u);
    if (n > 0u && value != NULL) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(dst, value, n);
    }
    dst[n] = '\0';
}

static uint32_t flac_parse_year_prefix(const uint8_t *value, size_t value_len)
{
    size_t i = 0;
    uint64_t v = 0;
    int any_digit = 0;
    int negative = 0;

    while (i < value_len && (value[i] == ' ' || value[i] == '\t')) {
        i++;
    }
    if (i < value_len && (value[i] == '-' || value[i] == '+')) {
        negative = (value[i] == '-');
        i++;
    }
    while (i < value_len && value[i] >= '0' && value[i] <= '9') {
        any_digit = 1;
        if (v <= (uint64_t)UINT32_MAX) {
            v = v * 10u + (uint64_t)(value[i] - '0');
            if (v > (uint64_t)UINT32_MAX) {
                v = (uint64_t)UINT32_MAX;
            }
        }
        i++;
    }
    if (!any_digit || negative) {
        return 0;
    }
    return (uint32_t)v;
}

static fc_status_t flac_parse_vorbis_comment(const uint8_t *blk, size_t blk_len,
                                             fc_audio_metadata_t *meta)
{
    size_t pos = 0;
    uint32_t vendor_len = 0;
    uint32_t count = 0;
    uint32_t idx = 0;

    /* Local LE32 reader bounds-checked against the block. */
    if (blk_len - pos < 4u) {
        return FC_ERR_INVALID_FORMAT;
    }
    vendor_len = (uint32_t)blk[pos] | ((uint32_t)blk[pos + 1u] << 8) |
                 ((uint32_t)blk[pos + 2u] << 16) | ((uint32_t)blk[pos + 3u] << 24);
    pos += 4u;
    if ((size_t)vendor_len > blk_len - pos) {
        return FC_ERR_INVALID_FORMAT;
    }
    pos += (size_t)vendor_len;
    if (blk_len - pos < 4u) {
        return FC_ERR_INVALID_FORMAT;
    }
    count = (uint32_t)blk[pos] | ((uint32_t)blk[pos + 1u] << 8) | ((uint32_t)blk[pos + 2u] << 16) |
            ((uint32_t)blk[pos + 3u] << 24);
    pos += 4u;
    for (idx = 0; idx < count; idx++) {
        uint32_t entry_len = 0;
        const uint8_t *entry = NULL;
        const uint8_t *eq = NULL;
        const uint8_t *value = NULL;
        size_t key_len = 0;
        size_t value_len = 0;
        size_t j = 0;

        if (blk_len - pos < 4u) {
            return FC_ERR_INVALID_FORMAT;
        }
        entry_len = (uint32_t)blk[pos] | ((uint32_t)blk[pos + 1u] << 8) |
                    ((uint32_t)blk[pos + 2u] << 16) | ((uint32_t)blk[pos + 3u] << 24);
        pos += 4u;
        if ((size_t)entry_len > blk_len - pos) {
            return FC_ERR_INVALID_FORMAT;
        }
        entry = blk + pos;
        for (j = 0; j < (size_t)entry_len; j++) {
            if (entry[j] == '=') {
                eq = entry + j;
                break;
            }
        }
        pos += (size_t)entry_len;
        if (eq == NULL) {
            continue;
        }
        key_len = (size_t)(eq - entry);
        value = eq + 1;
        value_len = (size_t)entry_len - key_len - 1u;
        if (flac_key_equals_ci(entry, key_len, "title")) {
            flac_copy_tag(meta->title, sizeof(meta->title), value, value_len);
        } else if (flac_key_equals_ci(entry, key_len, "artist")) {
            flac_copy_tag(meta->artist, sizeof(meta->artist), value, value_len);
        } else if (flac_key_equals_ci(entry, key_len, "album")) {
            flac_copy_tag(meta->album, sizeof(meta->album), value, value_len);
        } else if (flac_key_equals_ci(entry, key_len, "comment") ||
                   flac_key_equals_ci(entry, key_len, "description")) {
            flac_copy_tag(meta->comment, sizeof(meta->comment), value, value_len);
        } else if (flac_key_equals_ci(entry, key_len, "date") ||
                   flac_key_equals_ci(entry, key_len, "year")) {
            meta->year = flac_parse_year_prefix(value, value_len);
        }
    }
    return FC_OK;
}

static fc_status_t flac_parse_metadata(const uint8_t *data, size_t len, flac_stream_t *out)
{
    size_t pos = 4u;
    int first = 1;
    int done = 0;

    if (len < 4u) {
        return FC_ERR_TRUNCATED;
    }
    if (memcmp(data, "fLaC", 4u) != 0) {
        return FC_ERR_INVALID_FORMAT;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    while (!done) {
        uint8_t b0 = 0;
        uint32_t type = 0;
        uint32_t blk_len = 0;
        int is_last = 0;
        const uint8_t *blk = NULL;

        if (len - pos < 4u) {
            return FC_ERR_TRUNCATED;
        }
        b0 = data[pos];
        is_last = ((b0 >> 7) & 1u) != 0u ? 1 : 0;
        type = (uint32_t)(b0 & 0x7Fu);
        blk_len = flac_be24(data + pos + 1u);
        if (type == 127u) {
            return FC_ERR_INVALID_FORMAT;
        }
        pos += 4u;
        if ((size_t)blk_len > len - pos) {
            return FC_ERR_TRUNCATED;
        }
        blk = data + pos;
        if (first) {
            if (type != 0u) {
                return FC_ERR_INVALID_FORMAT;
            }
            if (blk_len != 34u) {
                return FC_ERR_INVALID_FORMAT;
            }
            flac_parse_streaminfo(blk, out);
        } else if (type == 4u) {
            fc_status_t st = flac_parse_vorbis_comment(blk, (size_t)blk_len, &out->meta);
            if (st != FC_OK) {
                return st;
            }
        }
        /* All other block types (padding, application, seek table, cuesheet,
           picture, reserved 7..126, later streaminfo) are skipped by length. */
        pos += (size_t)blk_len;
        first = 0;
        if (is_last) {
            done = 1;
        }
    }
    out->frames_offset = pos;
    return FC_OK;
}

/* ---------- residual coding ---------- */

static fc_status_t flac_decode_residual(flac_br_t *br, uint32_t blocksize, uint32_t predictor_order,
                                        int64_t *out_residual)
{
    uint64_t method = 0;
    uint64_t param_bits = 0;
    uint64_t escape = 0;
    uint64_t po64 = 0;
    uint32_t partition_order = 0;
    uint32_t npartitions = 0;
    uint32_t base = 0;
    uint32_t written = 0;
    uint32_t part = 0;
    fc_status_t st = flac_br_read(br, 2u, &method);

    if (st != FC_OK) {
        return st;
    }
    if (method == 0u) {
        param_bits = 4u;
        escape = 15u;
    } else if (method == 1u) {
        param_bits = 5u;
        escape = 31u;
    } else {
        return FC_ERR_UNSUPPORTED;
    }
    st = flac_br_read(br, 4u, &po64);
    if (st != FC_OK) {
        return st;
    }
    partition_order = (uint32_t)po64;
    npartitions = 1u << partition_order;
    if (npartitions == 0u || (blocksize % npartitions) != 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    base = blocksize >> partition_order;
    if (base <= predictor_order) {
        return FC_ERR_INVALID_FORMAT;
    }
    for (part = 0; part < npartitions; part++) {
        uint32_t count = (part == 0u) ? (base - predictor_order) : base;
        uint64_t param = 0;
        uint32_t s = 0;

        st = flac_br_read(br, (uint32_t)param_bits, &param);
        if (st != FC_OK) {
            return st;
        }
        if (param == escape) {
            uint64_t rawbits64 = 0;
            uint32_t rawbits = 0;
            st = flac_br_read(br, 5u, &rawbits64);
            if (st != FC_OK) {
                return st;
            }
            rawbits = (uint32_t)rawbits64;
            for (s = 0; s < count; s++) {
                int64_t v = 0;
                st = flac_br_read_signed(br, rawbits, &v);
                if (st != FC_OK) {
                    return st;
                }
                out_residual[written++] = v;
            }
        } else {
            uint32_t rice_param = (uint32_t)param;
            for (s = 0; s < count; s++) {
                uint64_t quotient = 0;
                uint64_t remainder = 0;
                uint64_t folded = 0;
                int64_t residual = 0;

                st = flac_br_count_unary_zeros(br, &quotient);
                if (st != FC_OK) {
                    return st;
                }
                if (rice_param > 0u) {
                    st = flac_br_read(br, rice_param, &remainder);
                    if (st != FC_OK) {
                        return st;
                    }
                }
                if (quotient > (UINT64_MAX >> rice_param)) {
                    return FC_ERR_INVALID_FORMAT;
                }
                folded = (quotient << rice_param) | remainder;
                if (folded > UINT64_C(0xFFFFFFFE)) {
                    return FC_ERR_INVALID_FORMAT;
                }
                if ((folded & 1ULL) == 0u) {
                    residual = (int64_t)(folded >> 1);
                } else {
                    residual = -((int64_t)(folded >> 1) + 1);
                }
                out_residual[written++] = residual;
            }
        }
    }
    return FC_OK;
}

/* ---------- subframes ---------- */

static fc_status_t flac_decode_subframe(flac_br_t *br, uint32_t blocksize, int frame_bps,
                                        int is_side, int64_t *out)
{
    uint32_t pad_bit = 0;
    uint64_t type64 = 0;
    uint32_t type = 0;
    uint32_t wasted_flag = 0;
    uint32_t base_bps = (uint32_t)frame_bps + (is_side ? 1u : 0u);
    uint32_t wasted = 0;
    uint32_t eff_bps = 0;
    uint32_t i = 0;
    fc_status_t st = FC_OK;

    st = flac_br_read_bit(br, &pad_bit);
    if (st != FC_OK) {
        return st;
    }
    if (pad_bit != 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = flac_br_read(br, 6u, &type64);
    if (st != FC_OK) {
        return st;
    }
    type = (uint32_t)type64;
    st = flac_br_read_bit(br, &wasted_flag);
    if (st != FC_OK) {
        return st;
    }
    if (wasted_flag != 0u) {
        uint64_t zeros = 0;
        st = flac_br_count_unary_zeros(br, &zeros);
        if (st != FC_OK) {
            return st;
        }
        /* zeros = wasted - 1; effective bps must stay > 0. */
        if (zeros + 1u >= (uint64_t)base_bps) {
            return FC_ERR_INVALID_FORMAT;
        }
        wasted = (uint32_t)(zeros + 1u);
    }
    eff_bps = base_bps - wasted;
    if (eff_bps == 0u) {
        return FC_ERR_INVALID_FORMAT;
    }

    if (type == 0u) {
        int64_t v = 0;
        st = flac_br_read_signed(br, eff_bps, &v);
        if (st != FC_OK) {
            return st;
        }
        for (i = 0; i < blocksize; i++) {
            out[i] = v;
        }
    } else if (type == 1u) {
        for (i = 0; i < blocksize; i++) {
            st = flac_br_read_signed(br, eff_bps, &out[i]);
            if (st != FC_OK) {
                return st;
            }
        }
    } else if (type >= 8u && type <= 12u) {
        static const int64_t fixed_coeff[5][4] = {
            {0, 0, 0, 0}, {1, 0, 0, 0}, {2, -1, 0, 0}, {3, -3, 1, 0}, {4, -6, 4, -1}};
        uint32_t order = type - 8u;
        uint32_t nres = 0;
        int64_t *resid = NULL;

        if (blocksize < order) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (i = 0; i < order; i++) {
            st = flac_br_read_signed(br, eff_bps, &out[i]);
            if (st != FC_OK) {
                return st;
            }
        }
        nres = blocksize - order;
        if (nres > 0u) {
            size_t resid_bytes = 0;
            uint32_t idx = 0;
            st = fc_checked_mul_size((size_t)nres, sizeof(int64_t), &resid_bytes);
            if (st != FC_OK) {
                return st;
            }
            resid = (int64_t *)fc_mem_calloc(NULL, 1, resid_bytes);
            if (resid == NULL) {
                return FC_ERR_OOM;
            }
            st = flac_decode_residual(br, blocksize, order, resid);
            if (st != FC_OK) {
                fc_mem_free(NULL, resid);
                return st;
            }
            for (idx = 0; idx < nres; idx++) {
                uint32_t n = order + idx;
                int64_t pred = 0;
                int64_t sample = 0;
                uint32_t k = 0;
                for (k = 0; k < order; k++) {
                    pred += fixed_coeff[order][k] * out[n - 1u - k];
                }
                sample = pred + resid[idx];
                if (!flac_sample_fits_bps(sample, eff_bps)) {
                    fc_mem_free(NULL, resid);
                    return FC_ERR_INVALID_FORMAT;
                }
                out[n] = sample;
            }
            fc_mem_free(NULL, resid);
        }
    } else if (type >= 32u) {
        uint32_t order = type - 31u;
        uint32_t nres = 0;
        int64_t *resid = NULL;
        int64_t coeffs[32];
        uint64_t prec_code = 0;
        uint32_t precision = 0;
        uint64_t shift_u = 0;
        int32_t lpc_shift = 0;
        uint32_t k = 0;

        if (blocksize < order) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (i = 0; i < order; i++) {
            st = flac_br_read_signed(br, eff_bps, &out[i]);
            if (st != FC_OK) {
                return st;
            }
        }
        st = flac_br_read(br, 4u, &prec_code);
        if (st != FC_OK) {
            return st;
        }
        if (prec_code == 15u) {
            return FC_ERR_INVALID_FORMAT;
        }
        precision = (uint32_t)prec_code + 1u;
        st = flac_br_read(br, 5u, &shift_u);
        if (st != FC_OK) {
            return st;
        }
        lpc_shift = ((shift_u & 0x10ULL) != 0u) ? (int32_t)shift_u - 32 : (int32_t)shift_u;
        if (lpc_shift < 0) {
            return FC_ERR_INVALID_FORMAT;
        }
        for (k = 0; k < order; k++) {
            st = flac_br_read_signed(br, precision, &coeffs[k]);
            if (st != FC_OK) {
                return st;
            }
        }
        nres = blocksize - order;
        if (nres > 0u) {
            size_t resid_bytes = 0;
            uint32_t idx = 0;
            st = fc_checked_mul_size((size_t)nres, sizeof(int64_t), &resid_bytes);
            if (st != FC_OK) {
                return st;
            }
            resid = (int64_t *)fc_mem_calloc(NULL, 1, resid_bytes);
            if (resid == NULL) {
                return FC_ERR_OOM;
            }
            st = flac_decode_residual(br, blocksize, order, resid);
            if (st != FC_OK) {
                fc_mem_free(NULL, resid);
                return st;
            }
            for (idx = 0; idx < nres; idx++) {
                uint32_t n = order + idx;
                int64_t sum = 0;
                int64_t sample = 0;
                for (k = 0; k < order; k++) {
                    sum += coeffs[k] * out[n - 1u - k];
                }
                sample = flac_floor_shift_i64(sum, (uint32_t)lpc_shift) + resid[idx];
                if (!flac_sample_fits_bps(sample, eff_bps)) {
                    fc_mem_free(NULL, resid);
                    return FC_ERR_INVALID_FORMAT;
                }
                out[n] = sample;
            }
            fc_mem_free(NULL, resid);
        }
    } else {
        return FC_ERR_UNSUPPORTED;
    }

    if (wasted > 0u) {
        for (i = 0; i < blocksize; i++) {
            out[i] = flac_shift_left_i64(out[i], wasted);
        }
    }
    return FC_OK;
}

/* ---------- frames ---------- */

typedef enum {
    FLAC_CH_INDEP = 0,
    FLAC_CH_LEFT_SIDE = 1,
    FLAC_CH_SIDE_RIGHT = 2,
    FLAC_CH_MID_SIDE = 3
} flac_ch_mode_t;

static fc_status_t flac_decode_frame(flac_br_t *br, const flac_stream_t *info,
                                     int64_t **out_samples, uint32_t *out_blocksize,
                                     uint32_t *out_channels, int *out_bps, uint32_t *out_rate)
{
    uint64_t frame_start_byte = 0;
    uint64_t sync = 0;
    uint64_t reserved1 = 0;
    uint64_t blocking = 0;
    uint64_t bs_code = 0;
    uint64_t sr_code = 0;
    uint64_t chan_assign = 0;
    uint64_t bps_code = 0;
    uint64_t reserved2 = 0;
    uint64_t coded_number = 0;
    uint64_t crc_at_byte = 0;
    uint64_t stored_crc8 = 0;
    uint32_t blocksize = 0;
    uint64_t uncommon_bs = 0;
    int has_uncommon_bs = 0;
    uint32_t sample_rate = 0;
    uint32_t channels = 0;
    flac_ch_mode_t mode = FLAC_CH_INDEP;
    int frame_bps = 0;
    int64_t *samples = NULL;
    size_t sample_count = 0;
    size_t sample_bytes = 0;
    uint32_t ch = 0;
    fc_status_t st = FC_OK;

    *out_samples = NULL;
    *out_blocksize = 0;
    *out_channels = 0;
    *out_bps = 0;
    *out_rate = 0;

    if ((br->bits_consumed & 7ULL) != 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    frame_start_byte = br->bits_consumed / 8u;

    st = flac_br_read(br, 14u, &sync);
    if (st != FC_OK) {
        return st;
    }
    if (sync != 0x3FFEULL) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = flac_br_read(br, 1u, &reserved1);
    if (st != FC_OK) {
        return st;
    }
    st = flac_br_read(br, 1u, &blocking);
    if (st != FC_OK) {
        return st;
    }
    (void)blocking;
    st = flac_br_read(br, 4u, &bs_code);
    if (st != FC_OK) {
        return st;
    }
    st = flac_br_read(br, 4u, &sr_code);
    if (st != FC_OK) {
        return st;
    }
    st = flac_br_read(br, 4u, &chan_assign);
    if (st != FC_OK) {
        return st;
    }
    st = flac_br_read(br, 3u, &bps_code);
    if (st != FC_OK) {
        return st;
    }
    st = flac_br_read(br, 1u, &reserved2);
    if (st != FC_OK) {
        return st;
    }
    st = flac_br_read_coded_number(br, &coded_number);
    if (st != FC_OK) {
        return st;
    }
    (void)coded_number;
    if (bs_code == 6u) {
        st = flac_br_read(br, 8u, &uncommon_bs);
        if (st != FC_OK) {
            return st;
        }
        has_uncommon_bs = 1;
    } else if (bs_code == 7u) {
        st = flac_br_read(br, 16u, &uncommon_bs);
        if (st != FC_OK) {
            return st;
        }
        has_uncommon_bs = 1;
    }
    if (sr_code == 12u) {
        uint64_t v = 0;
        st = flac_br_read(br, 8u, &v);
        if (st != FC_OK) {
            return st;
        }
        sample_rate = (uint32_t)v * 1000u;
    } else if (sr_code == 13u) {
        uint64_t v = 0;
        st = flac_br_read(br, 16u, &v);
        if (st != FC_OK) {
            return st;
        }
        sample_rate = (uint32_t)v;
    } else if (sr_code == 14u) {
        uint64_t v = 0;
        st = flac_br_read(br, 16u, &v);
        if (st != FC_OK) {
            return st;
        }
        sample_rate = (uint32_t)v * 10u;
    }

    if ((br->bits_consumed & 7ULL) != 0u) {
        return FC_ERR_INVALID_FORMAT;
    }
    crc_at_byte = br->bits_consumed / 8u;
    st = flac_br_read(br, 8u, &stored_crc8);
    if (st != FC_OK) {
        return st;
    }
    if ((uint64_t)flac_crc8(br->data, (size_t)frame_start_byte, (size_t)crc_at_byte) !=
        stored_crc8) {
        return FC_ERR_INVALID_FORMAT;
    }
    if (reserved1 != 0u || reserved2 != 0u) {
        return FC_ERR_INVALID_FORMAT;
    }

    if (bs_code == 0u) {
        /* Subset choice: block size code 0 takes the blocksize from STREAMINFO. */
        blocksize = (info->max_blocksize != 0u) ? info->max_blocksize : info->min_blocksize;
    } else if (bs_code == 1u) {
        blocksize = 192u;
    } else if (bs_code >= 2u && bs_code <= 5u) {
        blocksize = 144u * (1u << (uint32_t)bs_code);
    } else if (has_uncommon_bs) {
        blocksize = (uint32_t)uncommon_bs + 1u;
    } else {
        blocksize = 1u << (uint32_t)bs_code;
    }
    if (blocksize == 0u || blocksize > 65535u) {
        return FC_ERR_INVALID_FORMAT;
    }

    if (sr_code == 0u) {
        sample_rate = info->sample_rate;
    } else if (sr_code == 1u) {
        sample_rate = 88200u;
    } else if (sr_code == 2u) {
        sample_rate = 176400u;
    } else if (sr_code == 3u) {
        sample_rate = 192000u;
    } else if (sr_code == 4u) {
        sample_rate = 8000u;
    } else if (sr_code == 5u) {
        sample_rate = 16000u;
    } else if (sr_code == 6u) {
        sample_rate = 22050u;
    } else if (sr_code == 7u) {
        sample_rate = 24000u;
    } else if (sr_code == 8u) {
        sample_rate = 32000u;
    } else if (sr_code == 9u) {
        sample_rate = 44100u;
    } else if (sr_code == 10u) {
        sample_rate = 48000u;
    } else if (sr_code == 11u) {
        sample_rate = 96000u;
    } else if (sr_code == 15u) {
        return FC_ERR_INVALID_FORMAT;
    }
    /* codes 12..14 already stored sample_rate above */

    if (chan_assign <= 7u) {
        channels = (uint32_t)chan_assign + 1u;
        mode = FLAC_CH_INDEP;
    } else if (chan_assign == 8u) {
        channels = 2u;
        mode = FLAC_CH_LEFT_SIDE;
    } else if (chan_assign == 9u) {
        channels = 2u;
        mode = FLAC_CH_SIDE_RIGHT;
    } else if (chan_assign == 10u) {
        channels = 2u;
        mode = FLAC_CH_MID_SIDE;
    } else {
        return FC_ERR_UNSUPPORTED;
    }
    if (channels != info->channels) {
        return FC_ERR_INVALID_FORMAT;
    }

    if (bps_code == 0u) {
        frame_bps = info->bits_per_sample;
    } else if (bps_code == 1u) {
        frame_bps = 8;
    } else if (bps_code == 2u) {
        frame_bps = 12;
    } else if (bps_code == 4u) {
        frame_bps = 16;
    } else if (bps_code == 5u) {
        frame_bps = 20;
    } else if (bps_code == 6u) {
        frame_bps = 24;
    } else if (bps_code == 7u) {
        frame_bps = 32;
    } else {
        return FC_ERR_UNSUPPORTED;
    }
    if (frame_bps <= 0 || frame_bps > 32) {
        return FC_ERR_INVALID_FORMAT;
    }

    st = fc_checked_mul_size((size_t)channels, (size_t)blocksize, &sample_count);
    if (st != FC_OK) {
        return st;
    }
    st = fc_checked_mul_size(sample_count, sizeof(int64_t), &sample_bytes);
    if (st != FC_OK) {
        return st;
    }
    samples = (int64_t *)fc_mem_calloc(NULL, 1, sample_bytes);
    if (samples == NULL) {
        return FC_ERR_OOM;
    }

    for (ch = 0; ch < channels; ch++) {
        int is_side = 0;
        if ((mode == FLAC_CH_LEFT_SIDE && ch == 1u) ||
            (mode == FLAC_CH_SIDE_RIGHT && ch == 0u) || (mode == FLAC_CH_MID_SIDE && ch == 1u)) {
            is_side = 1;
        }
        st = flac_decode_subframe(br, blocksize, frame_bps, is_side,
                                  samples + (size_t)ch * (size_t)blocksize);
        if (st != FC_OK) {
            fc_mem_free(NULL, samples);
            return st;
        }
    }

    if (mode == FLAC_CH_LEFT_SIDE) {
        uint32_t i = 0;
        for (i = 0; i < blocksize; i++) {
            int64_t left = samples[i];
            int64_t side = samples[(size_t)blocksize + i];
            samples[i] = left;
            samples[(size_t)blocksize + i] = left - side;
        }
    } else if (mode == FLAC_CH_SIDE_RIGHT) {
        uint32_t i = 0;
        for (i = 0; i < blocksize; i++) {
            int64_t side = samples[i];
            int64_t right = samples[(size_t)blocksize + i];
            samples[i] = right + side;
            samples[(size_t)blocksize + i] = right;
        }
    } else if (mode == FLAC_CH_MID_SIDE) {
        uint32_t i = 0;
        for (i = 0; i < blocksize; i++) {
            int64_t mid = samples[i];
            int64_t side = samples[(size_t)blocksize + i];
            int64_t mid2 = flac_shift_left_i64(mid, 1u) + (((uint64_t)side & 1ULL) != 0u ? 1 : 0);
            samples[i] = flac_floor_shift_i64(mid2 + side, 1u);
            samples[(size_t)blocksize + i] = flac_floor_shift_i64(mid2 - side, 1u);
        }
    }

    st = flac_br_align_byte(br);
    if (st != FC_OK) {
        fc_mem_free(NULL, samples);
        return st;
    }
    {
        uint64_t footer_byte = br->bits_consumed / 8u;
        uint64_t hi = 0;
        uint64_t lo = 0;
        uint16_t stored_crc16 = 0;
        uint16_t computed_crc16 = 0;

        st = flac_br_read(br, 8u, &hi);
        if (st != FC_OK) {
            fc_mem_free(NULL, samples);
            return st;
        }
        st = flac_br_read(br, 8u, &lo);
        if (st != FC_OK) {
            fc_mem_free(NULL, samples);
            return st;
        }
        stored_crc16 = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
        computed_crc16 = flac_crc16(br->data, (size_t)frame_start_byte, (size_t)footer_byte);
        if (computed_crc16 != stored_crc16) {
            fc_mem_free(NULL, samples);
            return FC_ERR_INVALID_FORMAT;
        }
    }

    *out_samples = samples;
    *out_blocksize = blocksize;
    *out_channels = channels;
    *out_bps = frame_bps;
    *out_rate = sample_rate;
    return FC_OK;
}

/* ---------- output conversion ---------- */

static int64_t flac_convert_sample(int64_t v, int frame_bps, uint32_t target_bits)
{
    if ((uint32_t)frame_bps < target_bits) {
        return flac_shift_left_i64(v, target_bits - (uint32_t)frame_bps);
    }
    if ((uint32_t)frame_bps > target_bits) {
        return flac_floor_shift_i64(v, (uint32_t)frame_bps - target_bits);
    }
    return v;
}

static fc_status_t flac_append_frame(fc_buffer_t *buf, const int64_t *samples, uint32_t blocksize,
                                     uint32_t channels, int frame_bps, fc_audio_format_t out_format)
{
    size_t bytes_per_sample = fc_audio_bytes_per_sample(out_format);
    uint32_t target_bits = (uint32_t)fc_audio_bits_per_sample(out_format);
    size_t frame_bytes = 0;
    uint32_t i = 0;
    uint32_t ch = 0;
    fc_status_t st = FC_OK;

    st = fc_checked_mul_size3((size_t)blocksize, (size_t)channels, bytes_per_sample, &frame_bytes);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_reserve(buf, frame_bytes);
    if (st != FC_OK) {
        return st;
    }
    for (i = 0; i < blocksize; i++) {
        for (ch = 0; ch < channels; ch++) {
            int64_t v = samples[(size_t)ch * (size_t)blocksize + i];
            int64_t converted = flac_convert_sample(v, frame_bps, target_bits);
            if (out_format == FC_AUDIO_FMT_S16) {
                uint16_t u = (uint16_t)((uint64_t)converted & 0xFFFFULL);
                st = fc_buffer_append_u16le(buf, u);
            } else if (out_format == FC_AUDIO_FMT_S24) {
                uint32_t u = (uint32_t)((uint64_t)converted & 0xFFFFFFULL);
                uint8_t bytes[3];
                bytes[0] = (uint8_t)(u & 0xFFu);
                bytes[1] = (uint8_t)((u >> 8) & 0xFFu);
                bytes[2] = (uint8_t)((u >> 16) & 0xFFu);
                st = fc_buffer_append(buf, bytes, sizeof(bytes));
            } else {
                uint32_t u = (uint32_t)((uint64_t)converted & 0xFFFFFFFFULL);
                st = fc_buffer_append_u32le(buf, u);
            }
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

/* ---------- public API ---------- */

fc_status_t fc_flac_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)
{
    flac_stream_t info;
    fc_buffer_t bytes;
    flac_br_t br;
    uint64_t total_frames = 0;
    uint32_t effective_rate = 0;
    fc_audio_format_t out_format = FC_AUDIO_FMT_UNKNOWN;
    fc_audio_buffer_t *result = NULL;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = flac_parse_metadata(data, len, &info);
    if (st != FC_OK) {
        return st;
    }
    /* Reject a declared total past the audio ceiling up front,
     * before any frame is decoded or the output buffer grows.
     * A zero total means unknown and is checked per frame below. */
    if (info.total_samples > (uint64_t)FC_AUDIO_MAX_FRAMES) {
        return FC_ERR_OVERFLOW;
    }
    out_format = flac_format_for_bps(info.bits_per_sample);
    effective_rate = info.sample_rate;
    fc_buffer_init(&bytes);
    flac_br_init(&br, data, len, info.frames_offset);

    while (br.bits_consumed < (uint64_t)len * 8ULL) {
        int64_t *frame_samples = NULL;
        uint32_t blocksize = 0;
        uint32_t channels = 0;
        int frame_bps = 0;
        uint32_t frame_rate = 0;

        st = flac_decode_frame(&br, &info, &frame_samples, &blocksize, &channels, &frame_bps,
                               &frame_rate);
        if (st != FC_OK) {
            break;
        }
        if (effective_rate == 0u && frame_rate != 0u) {
            effective_rate = frame_rate;
        }
        if ((uint64_t)blocksize > (uint64_t)FC_AUDIO_MAX_FRAMES - total_frames) {
            fc_mem_free(NULL, frame_samples);
            st = FC_ERR_OVERFLOW;
            break;
        }
        st = flac_append_frame(&bytes, frame_samples, blocksize, channels, frame_bps, out_format);
        fc_mem_free(NULL, frame_samples);
        if (st != FC_OK) {
            break;
        }
        total_frames += (uint64_t)blocksize;
    }

    if (st == FC_OK) {
        if (total_frames == 0u) {
            st = FC_ERR_TRUNCATED;
        } else if ((info.total_samples != 0u && total_frames != info.total_samples) ||
                   effective_rate == 0u) {
            /* Decoded frame count must match STREAMINFO total when known,
               and a rate must be known. */
            st = FC_ERR_INVALID_FORMAT;
        } else if (effective_rate > FC_AUDIO_MAX_SAMPLE_RATE) {
            st = FC_ERR_UNSUPPORTED;
        }
    }
    if (st == FC_OK) {
        st = fc_audio_create(effective_rate, info.channels, out_format, total_frames, &result);
    }
    if (st == FC_OK) {
        if (result == NULL || result->data_size != bytes.len) {
            st = FC_ERR_INTERNAL;
        } else if (bytes.len > 0u) {
            if (result->data == NULL) {
                st = FC_ERR_INTERNAL;
            } else {
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(result->data, bytes.data, bytes.len);
            }
        }
        if (st != FC_OK) {
            fc_audio_destroy(result);
            result = NULL;
        }
    }
    fc_buffer_free(&bytes);
    if (st == FC_OK) {
        *out = result;
    }
    return st;
}

static fc_status_t flac_read_entire_file(const char *path, fc_buffer_t *buf)
{
    FILE *f = fopen(path, "rb");
    uint8_t chunk[8192];

    if (f == NULL) {
        return (errno == ENOENT) ? FC_ERR_NOT_FOUND : FC_ERR_IO;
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

fc_status_t fc_flac_decode_file(const char *path, fc_audio_buffer_t **out)
{
    fc_buffer_t buf;
    fc_status_t st = FC_OK;

    if (path == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    fc_buffer_init(&buf);
    st = flac_read_entire_file(path, &buf);
    if (st == FC_OK) {
        st = fc_flac_decode(buf.data, buf.len, out);
    }
    fc_buffer_free(&buf);
    return st;
}

fc_status_t fc_flac_probe(const uint8_t *data, size_t len, fc_audio_info_t *out,
                          fc_audio_metadata_t *meta)
{
    flac_stream_t info;
    fc_status_t st = FC_OK;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = flac_parse_metadata(data, len, &info);
    if (st != FC_OK) {
        return st;
    }
    out->sample_rate = info.sample_rate;
    out->channels = info.channels;
    out->frames = info.total_samples;
    out->format = flac_format_for_bps(info.bits_per_sample);
    out->bits_per_sample = fc_audio_bits_per_sample(out->format);
    out->duration_seconds =
        (info.sample_rate != 0u) ? (double)info.total_samples / (double)info.sample_rate : 0.0;
    if (meta != NULL) {
        *meta = info.meta;
    }
    return FC_OK;
}
