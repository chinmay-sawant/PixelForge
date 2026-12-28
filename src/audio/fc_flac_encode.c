#include "framecore/fc_flac.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

/* Clean-room FLAC encoder (RFC 9639 / Xiph FLAC format), mirroring the
   expectations of fc_flac.c: fixed predictors orders 0..4 (decoder coeff
   table), LPC predictors orders 1..8 and 12 (autocorrelation Levinson-
   Durbin coefficients quantized per precision), Rice residuals (methods
   0/1, partition orders 0..4, escaped partitions), verbatim fallback,
   wasted-bits flag always 0. The decoder reads the wasted-bits flag as
   a single bit and only then a unary count (fc_flac.c subframe parsing:
   zeros+1 = wasted), so flag 0 is the whole encoding for "no wasted
   bits". The prediction for LPC is computed with the decoder's floor
   (arithmetic) shift semantics, so residuals reconstruct exactly.
   Stereo frames try independent / left+side / side+right / mid+side
   (channel assignments channels-1, 8, 9, 10) and keep the mode with the
   smallest exact simulated bit count; the side channel uses bps+1 bits.
   Block size is 4096, or the total frame count when that is smaller.
   Stream total samples and STREAMINFO MD5 cover the converted samples:
   U8 -> signed 8-bit (value-128), S16/S24/S32 as-is, F32 quantized to
   S32 by llround(clamp(v,-1,1) * 2147483647). */

#define FLACENC_BLOCKSIZE 4096u
#define FLACENC_MAX_PARTITIONS 16u

/* ---------- CRCs (FLAC: CRC-8 poly 0x07, CRC-16 poly 0x8005) ---------- */

static uint8_t flacenc_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0;
    size_t i = 0;
    for (i = 0; i < len; i++) {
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

static uint16_t flacenc_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0;
    size_t i = 0;
    for (i = 0; i < len; i++) {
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

/* ---------- MD5 (RFC 1321) ---------- */

typedef struct {
    uint32_t h[4];
    uint64_t total_len;
    uint8_t block[64];
    size_t block_len;
} flacenc_md5_t;

static const uint32_t flacenc_md5_k[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u,
    0xfd469501u, 0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u,
    0xa679438eu, 0x49b40821u, 0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du,
    0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u, 0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au, 0xfffa3942u, 0x8771f681u, 0x6d9d6122u,
    0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u, 0x289b7ec6u, 0xeaa127fau,
    0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u, 0xf4292244u,
    0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu,
    0xeb86d391u};

static const uint32_t flacenc_md5_s[64] = {
    7,  12, 17, 22, 7,  12, 17, 22, 7,  12, 17, 22, 7,  12, 17, 22, 5,  9,  14, 20, 5,  9,
    14, 20, 5,  9,  14, 20, 5,  9,  14, 20, 4,  11, 16, 23, 4,  11, 16, 23, 4,  11, 16, 23,
    4,  11, 16, 23, 6,  10, 15, 21, 6,  10, 15, 21, 6,  10, 15, 21, 6,  10, 15, 21};

static uint32_t flacenc_rotl32(uint32_t v, uint32_t n)
{
    return (uint32_t)((v << n) | (v >> (32u - n)));
}

static void flacenc_md5_transform(flacenc_md5_t *ctx, const uint8_t *block)
{
    uint32_t m[16];
    uint32_t a = ctx->h[0];
    uint32_t b = ctx->h[1];
    uint32_t c = ctx->h[2];
    uint32_t d = ctx->h[3];
    uint32_t i = 0;

    for (i = 0; i < 16u; i++) {
        m[i] = (uint32_t)block[(size_t)i * 4u] | ((uint32_t)block[(size_t)i * 4u + 1u] << 8) |
               ((uint32_t)block[(size_t)i * 4u + 2u] << 16) | ((uint32_t)block[(size_t)i * 4u + 3u] << 24);
    }
    for (i = 0; i < 64u; i++) {
        uint32_t f = 0;
        uint32_t g = 0;
        uint32_t tmp = 0;
        if (i < 16u) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32u) {
            f = (d & b) | (~d & c);
            g = (5u * i + 1u) % 16u;
        } else if (i < 48u) {
            f = b ^ c ^ d;
            g = (3u * i + 5u) % 16u;
        } else {
            f = c ^ (b | ~d);
            g = (7u * i) % 16u;
        }
        {
            uint32_t new_b = b + flacenc_rotl32(a + f + flacenc_md5_k[i] + m[g], flacenc_md5_s[i]);
            tmp = d;
            d = c;
            c = b;
            b = new_b;
            a = tmp;
        }
    }
    ctx->h[0] += a;
    ctx->h[1] += b;
    ctx->h[2] += c;
    ctx->h[3] += d;
}

static void flacenc_md5_update(flacenc_md5_t *ctx, const uint8_t *data, size_t len)
{
    size_t i = 0;

    ctx->total_len += (uint64_t)len;
    for (i = 0; i < len; i++) {
        ctx->block[ctx->block_len] = data[i];
        ctx->block_len++;
        if (ctx->block_len == 64u) {
            flacenc_md5_transform(ctx, ctx->block);
            ctx->block_len = 0;
        }
    }
}

static void flacenc_md5_final(flacenc_md5_t *ctx, uint8_t digest[16])
{
    uint64_t bit_len = ctx->total_len * 8u;
    uint8_t pad = 0x80u;
    uint8_t zero = 0u;
    uint8_t len_bytes[8];
    uint32_t i = 0;

    flacenc_md5_update(ctx, &pad, 1u);
    while (ctx->block_len != 56u) {
        flacenc_md5_update(ctx, &zero, 1u);
    }
    for (i = 0; i < 8u; i++) {
        len_bytes[i] = (uint8_t)((bit_len >> (8u * i)) & 0xFFu);
    }
    flacenc_md5_update(ctx, len_bytes, sizeof(len_bytes));
    for (i = 0; i < 4u; i++) {
        digest[(size_t)i * 4u] = (uint8_t)(ctx->h[i] & 0xFFu);
        digest[(size_t)i * 4u + 1u] = (uint8_t)((ctx->h[i] >> 8) & 0xFFu);
        digest[(size_t)i * 4u + 2u] = (uint8_t)((ctx->h[i] >> 16) & 0xFFu);
        digest[(size_t)i * 4u + 3u] = (uint8_t)((ctx->h[i] >> 24) & 0xFFu);
    }
}

/* ---------- MSB-first bit writer over fc_buffer_t ---------- */

typedef struct {
    fc_buffer_t *out;
    uint8_t cur;
    uint32_t nbits; /* bits accumulated in cur, next bit is the LSB side */
} flacenc_bw_t;

static fc_status_t flacenc_bw_putbit(flacenc_bw_t *bw, uint32_t bit)
{
    bw->cur = (uint8_t)((bw->cur << 1) | (uint8_t)(bit & 1u));
    bw->nbits++;
    if (bw->nbits == 8u) {
        fc_status_t st = fc_buffer_append_u8(bw->out, bw->cur);
        bw->cur = 0;
        bw->nbits = 0;
        return st;
    }
    return FC_OK;
}

static fc_status_t flacenc_bw_write(flacenc_bw_t *bw, uint64_t value, uint32_t nbits)
{
    uint32_t i = 0;
    for (i = nbits; i > 0u; i--) {
        fc_status_t st = flacenc_bw_putbit(bw, (uint32_t)((value >> (i - 1u)) & 1ULL));
        if (st != FC_OK) {
            return st;
        }
    }
    return FC_OK;
}

static fc_status_t flacenc_bw_write_signed(flacenc_bw_t *bw, int64_t value, uint32_t nbits)
{
    uint64_t mask = 0;

    if (nbits == 0u) {
        return FC_OK;
    }
    mask = (nbits >= 64u) ? UINT64_MAX : ((1ULL << nbits) - 1ULL);
    return flacenc_bw_write(bw, (uint64_t)value & mask, nbits);
}

static fc_status_t flacenc_bw_align(flacenc_bw_t *bw)
{
    while (bw->nbits != 0u) {
        fc_status_t st = flacenc_bw_putbit(bw, 0u);
        if (st != FC_OK) {
            return st;
        }
    }
    return FC_OK;
}

/* UTF-8-like coded number, mirroring the decoder: 1 byte for values < 128
   (7 payload bits), else leading ones count = byte count (2..7), the first
   byte carries 7-count payload bits, continuations are 10xxxxxx. */
static fc_status_t flacenc_bw_write_coded_number(flacenc_bw_t *bw, uint64_t value)
{
    uint32_t nbytes = 0;
    uint8_t bytes[7];
    uint64_t v = value;
    uint32_t i = 0;
    uint32_t init_bits = 0;

    if (value < (1ULL << 7)) {
        nbytes = 1u;
    } else if (value < (1ULL << 11)) {
        nbytes = 2u;
    } else if (value < (1ULL << 16)) {
        nbytes = 3u;
    } else if (value < (1ULL << 21)) {
        nbytes = 4u;
    } else if (value < (1ULL << 26)) {
        nbytes = 5u;
    } else if (value < (1ULL << 31)) {
        nbytes = 6u;
    } else if (value < (1ULL << 36)) {
        nbytes = 7u;
    } else {
        return FC_ERR_INVALID_ARG;
    }
    if (nbytes == 1u) {
        return flacenc_bw_write(bw, value, 8u);
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(bytes, 0, sizeof(bytes));
    for (i = nbytes - 1u; i >= 1u; i--) {
        bytes[i] = (uint8_t)(0x80u | (uint8_t)(v & 0x3FULL));
        v >>= 6;
        if (i == 1u) {
            break;
        }
    }
    init_bits = 7u - nbytes;
    bytes[0] = (uint8_t)(((uint32_t)(0xFFu << (8u - nbytes)) & 0xFFu) |
                         (uint32_t)(init_bits != 0u ? (v & ((1ULL << init_bits) - 1ULL)) : 0ULL));
    for (i = 0; i < nbytes; i++) {
        fc_status_t st = flacenc_bw_write(bw, bytes[i], 8u);
        if (st != FC_OK) {
            return st;
        }
    }
    return FC_OK;
}

/* ---------- sample conversion ---------- */

static uint32_t flacenc_load_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Converted sample at interleaved index frame*channels+channel, in stream
   bits-per-sample signed range. Caller has validated data_size. */
static int64_t flacenc_sample(const fc_audio_buffer_t *buf, uint64_t index)
{
    size_t bps = fc_audio_bytes_per_sample(buf->format);
    const uint8_t *p = buf->data + (size_t)index * bps;

    switch (buf->format) {
    case FC_AUDIO_FMT_U8:
        return (int64_t)p[0] - 128;
    case FC_AUDIO_FMT_S16: {
        uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
        return (u >= 32768u) ? (int64_t)u - 65536 : (int64_t)u;
    }
    case FC_AUDIO_FMT_S24: {
        uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
        return (u >= 8388608u) ? (int64_t)u - 16777216 : (int64_t)u;
    }
    case FC_AUDIO_FMT_S32: {
        uint32_t u = flacenc_load_u32le(p);
        return (u >= 2147483648u) ? (int64_t)u - 4294967296LL : (int64_t)u;
    }
    case FC_AUDIO_FMT_F32: {
        uint32_t u = flacenc_load_u32le(p);
        float f = 0.0f;
        double d = 0.0;
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(&f, &u, sizeof(f));
        d = (double)f;
        if (isnan(d)) {
            return 0;
        }
        if (d > 1.0) {
            d = 1.0;
        } else if (d < -1.0) {
            d = -1.0;
        }
        return (int64_t)llround(d * 2147483647.0);
    }
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return 0;
    }
}

static fc_status_t flacenc_stream_bps(fc_audio_format_t format, uint32_t *out_bps)
{
    switch (format) {
    case FC_AUDIO_FMT_U8:
        *out_bps = 8u;
        return FC_OK;
    case FC_AUDIO_FMT_S16:
        *out_bps = 16u;
        return FC_OK;
    case FC_AUDIO_FMT_S24:
        *out_bps = 24u;
        return FC_OK;
    case FC_AUDIO_FMT_S32:
    case FC_AUDIO_FMT_F32:
        *out_bps = 32u;
        return FC_OK;
    case FC_AUDIO_FMT_UNKNOWN:
    default:
        return FC_ERR_INVALID_ARG;
    }
}

static void flacenc_compute_md5(const fc_audio_buffer_t *buf, uint32_t stream_bps,
                                uint8_t digest[16])
{
    flacenc_md5_t ctx;
    uint64_t total = buf->frames * (uint64_t)buf->channels;
    uint64_t index = 0;
    uint32_t nbytes = stream_bps / 8u;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&ctx, 0, sizeof(ctx));
    ctx.h[0] = 0x67452301u;
    ctx.h[1] = 0xefcdab89u;
    ctx.h[2] = 0x98badcfeu;
    ctx.h[3] = 0x10325476u;
    for (index = 0; index < total; index++) {
        int64_t v = flacenc_sample(buf, index);
        uint64_t uv = (uint64_t)v;
        uint8_t bytes[4];
        uint32_t i = 0;
        for (i = 0; i < nbytes; i++) {
            bytes[i] = (uint8_t)((uv >> (8u * i)) & 0xFFULL);
        }
        flacenc_md5_update(&ctx, bytes, nbytes);
    }
    flacenc_md5_final(&ctx, digest);
}

/* ---------- subframe choice ---------- */

typedef struct {
    uint32_t is_escape;
    uint32_t param;
    uint32_t rawbits;
} flacenc_part_t;

typedef struct {
    int verbatim;
    int is_lpc;
    uint32_t order;
    uint32_t partition_order;
    uint32_t method;
    uint32_t lpc_precision;
    int32_t lpc_shift;
    int32_t lpc_coeffs[12];
    uint64_t total_bits;
    flacenc_part_t parts[FLACENC_MAX_PARTITIONS];
} flacenc_choice_t;

static const int64_t flacenc_fixed_coeff[5][4] = {
    {0, 0, 0, 0}, {1, 0, 0, 0}, {2, -1, 0, 0}, {3, -3, 1, 0}, {4, -6, 4, -1}};

static uint64_t flacenc_fold(int64_t residual)
{
    if (residual >= 0) {
        return (uint64_t)residual * 2u;
    }
    return (uint64_t)(-(residual + 1)) * 2u + 1u;
}

static uint32_t flacenc_bit_length_u64(uint64_t v)
{
    uint32_t n = 0;
    while (v != 0u) {
        n++;
        v >>= 1;
    }
    return n;
}

/* Arithmetic (floor) right shift, matching the decoder reconstruction in
   fc_flac.c (flac_floor_shift_i64). Plain >> on a negative int64_t is
   arithmetic on gcc/clang, but this magnitude form is exact everywhere. */
static int64_t flacenc_floor_shift_i64(int64_t v, uint32_t shift)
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
        return (int64_t)((uint64_t)v >> shift);
    }
    mag = (uint64_t)(-(v + 1)) + 1ULL;
    q = (mag + ((1ULL << shift) - 1ULL)) >> shift;
    if (q == (1ULL << 63)) {
        return INT64_MIN;
    }
    return -(int64_t)q;
}

/* Smallest signed bit count holding [lo, hi], at least 1. */
static uint32_t flacenc_signed_bits_needed(int64_t lo, int64_t hi)
{
    uint32_t need = 1u;

    if (hi > 0) {
        uint32_t n = flacenc_bit_length_u64((uint64_t)hi) + 1u;
        if (n > need) {
            need = n;
        }
    }
    if (lo < 0) {
        uint64_t mag = (uint64_t)(-(lo + 1)) + 1u;
        uint32_t n = (mag <= 1u) ? 1u : (flacenc_bit_length_u64(mag - 1u) + 1u);
        if (n > need) {
            need = n;
        }
    }
    return need;
}

static void flacenc_compute_residual(const int64_t *samples, uint32_t blocksize, uint32_t order,
                                     int64_t *resid, uint64_t *folded)
{
    uint32_t nres = blocksize - order;
    uint32_t i = 0;

    for (i = 0; i < nres; i++) {
        uint32_t n = order + i;
        int64_t pred = 0;
        uint32_t k = 0;
        for (k = 0; k < order; k++) {
            pred += flacenc_fixed_coeff[order][k] * samples[n - 1u - k];
        }
        resid[i] = samples[n] - pred;
        if (folded != NULL) {
            folded[i] = flacenc_fold(resid[i]);
        }
    }
}

static void flacenc_compute_lpc_residual(const int64_t *samples, uint32_t blocksize, uint32_t order,
                                         const int32_t *coeffs, int32_t shift, int64_t *resid,
                                         uint64_t *folded)
{
    uint32_t nres = blocksize - order;
    uint32_t i = 0;

    for (i = 0; i < nres; i++) {
        uint32_t n = order + i;
        int64_t sum = 0;
        uint32_t k = 0;
        for (k = 0; k < order; k++) {
            sum += (int64_t)coeffs[k] * samples[n - 1u - k];
        }
        resid[i] = samples[n] - flacenc_floor_shift_i64(sum, (uint32_t)shift);
        if (folded != NULL) {
            folded[i] = flacenc_fold(resid[i]);
        }
    }
}

/* Autocorrelation Levinson-Durbin: real_by_order[m][0..m-1] receives the
   order-m LPC coefficients (coeff[0] multiplies the most recent sample).
   Returns the highest order computed (0 when the block is silent or the
   recursion breaks down on a non-positive prediction error). */
static uint32_t flacenc_levinson(const int64_t *samples, uint32_t blocksize, uint32_t max_order,
                                 double real_by_order[13][12])
{
    double r[13];
    double a[12];
    double err = 0.0;
    uint32_t computed = 0;
    uint32_t m = 0;
    uint32_t k = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(r, 0, sizeof(r));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(a, 0, sizeof(a));
    if (max_order > 12u) {
        max_order = 12u;
    }
    for (k = 0; k <= max_order; k++) {
        double sum = 0.0;
        uint32_t n = 0;
        for (n = k; n < blocksize; n++) {
            sum += (double)samples[n] * (double)samples[n - k];
        }
        r[k] = sum;
    }
    if (!(r[0] > 0.0) || !isfinite(r[0])) {
        return 0;
    }
    err = r[0];
    for (m = 1u; m <= max_order; m++) {
        double numer = r[m];
        double lambda = 0.0;
        double next_a[12];
        uint32_t i = 0;
        if (!(err > 0.0) || !isfinite(err)) {
            break;
        }
        for (i = 0; i + 1u < m; i++) {
            numer -= a[i] * r[m - 1u - i];
        }
        lambda = numer / err;
        if (!isfinite(lambda)) {
            break;
        }
        if (lambda > 1.0) {
            lambda = 1.0;
        } else if (lambda < -1.0) {
            lambda = -1.0;
        }
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(next_a, 0, sizeof(next_a));
        for (i = 0; i + 1u < m; i++) {
            next_a[i] = a[i] - lambda * a[m - 2u - i];
        }
        next_a[m - 1u] = lambda;
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(a, next_a, sizeof(a));
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(real_by_order[m], a, (size_t)m * sizeof(double));
        computed = m;
        err *= 1.0 - lambda * lambda;
    }
    return computed;
}

/* Quantize real coefficients to `precision` signed bits. The shift is the
   largest in [0,15] whose rounded coefficients all fit the precision range
   (shift 0 failing means this precision cannot hold the coefficients).
   Returns 1 on success. Precision 15 is the maximum emittable (the 4-bit
   field stores precision-1; code 15 is reserved and never written). */
static int flacenc_quantize_lpc(const double *real_coeffs, uint32_t order, uint32_t precision,
                                int32_t *out_coeffs, int32_t *out_shift)
{
    int32_t lo = 0;
    int32_t hi = 0;
    int32_t shift = 0;

    if (precision == 0u || precision > 15u) {
        return 0;
    }
    lo = -(int32_t)(1u << (precision - 1u));
    hi = (int32_t)((1u << (precision - 1u)) - 1u);
    for (shift = 15; shift >= 0; shift--) {
        double scale = ldexp(1.0, (int)shift);
        int fits = 1;
        uint32_t i = 0;
        for (i = 0; i < order; i++) {
            double scaled = real_coeffs[i] * scale;
            int64_t q = 0;
            if (!isfinite(scaled) || scaled > 3000000000.0 || scaled < -3000000000.0) {
                fits = 0;
                break;
            }
            q = (int64_t)llround(scaled);
            if (q < (int64_t)lo || q > (int64_t)hi) {
                fits = 0;
                break;
            }
            out_coeffs[i] = (int32_t)q;
        }
        if (fits) {
            *out_shift = shift;
            return 1;
        }
    }
    return 0;
}

/* Evaluate one residual candidate over all Rice partition orders and
   methods by exact simulated bit count. header_bits covers the subframe
   header (8), warm-up samples, and for LPC the precision/shift/coefficient
   fields. A per-sample lower bound sum(max(1, bitlen(folded))) -- no Rice
   parameter or escape width codes a sample in fewer bits -- prunes
   candidates that provably cannot beat *best_bits_io. The bound adds the
   4-bit minimum partition parameter field (method 0 has at least one
   partition). Inside a partition order, a partition left to cost needs at
   least its parameter bits plus one bit per sample, so the search also
   prunes when the running total plus those minima for the current and
   remaining partitions reaches *best_bits_io. Every residual encoding
   costs at least that much, so a pruned (partition order, method) pair
   could not have produced a total below *best_bits_io. The winning
   candidate and the strict-less-than update stay the same as a full
   search. */
static void flacenc_eval_rice_candidate(const int64_t *resid, const uint64_t *folded,
                                        uint32_t blocksize, uint32_t order, uint64_t header_bits,
                                        int is_lpc, const int32_t *lpc_coeffs,
                                        uint32_t lpc_precision, int32_t lpc_shift,
                                        uint64_t *best_bits_io, flacenc_choice_t *choice)
{
    uint32_t nres = (blocksize > order) ? (blocksize - order) : 0u;
    uint64_t lower = header_bits + 6u + 4u;
    uint32_t i = 0;
    uint32_t po = 0;

    for (i = 0; i < nres; i++) {
        uint32_t bl = flacenc_bit_length_u64(folded[i]);
        lower += (bl != 0u) ? (uint64_t)bl : 1u;
        if (lower >= *best_bits_io) {
            return;
        }
    }
    for (po = 0; po <= 4u; po++) {
        uint32_t npart = 1u << po;
        uint32_t base = 0;
        uint32_t method = 0;

        if ((blocksize % npart) != 0u) {
            continue;
        }
        base = blocksize >> po;
        if (base <= order) {
            continue;
        }
        for (method = 0; method <= 1u; method++) {
            uint32_t param_bits = (method == 0u) ? 4u : 5u;
            uint32_t max_param = (method == 0u) ? 14u : 30u;
            uint64_t total = header_bits + 6u;
            flacenc_part_t parts[FLACENC_MAX_PARTITIONS];
            uint32_t part = 0;
            int valid = 1;

            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(parts, 0, sizeof(parts));
            for (part = 0; part < npart; part++) {
                uint32_t start = (part == 0u) ? 0u : ((base - order) + (part - 1u) * base);
                uint32_t count = (part == 0u) ? (base - order) : base;
                uint32_t s = 0;
                int64_t lo = 0;
                int64_t hi = 0;
                uint64_t sum_folded = 0;
                int folded_ok = 1;
                uint64_t best_part_bits = UINT64_MAX;
                flacenc_part_t best_part;
                uint32_t rawbits = 0;
                uint32_t samples_before =
                    (part == 0u) ? 0u : ((base - order) + (part - 1u) * base);
                uint32_t samples_after = nres - samples_before - count;
                uint64_t min_after = (uint64_t)(npart - part - 1u) * (uint64_t)param_bits +
                                     (uint64_t)samples_after;
                uint64_t this_min = (uint64_t)param_bits + (uint64_t)count;
                uint64_t remaining_budget = 0;
                uint64_t part_limit = 0;

                if (total >= *best_bits_io) {
                    valid = 0;
                    break;
                }
                remaining_budget = *best_bits_io - total;
                if (this_min >= remaining_budget ||
                    min_after >= remaining_budget - this_min) {
                    valid = 0;
                    break;
                }
                part_limit = remaining_budget - min_after;

                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(&best_part, 0, sizeof(best_part));
                for (s = 0; s < count; s++) {
                    int64_t r = resid[start + s];
                    uint64_t f = folded[start + s];
                    if (s == 0u || r < lo) {
                        lo = r;
                    }
                    if (s == 0u || r > hi) {
                        hi = r;
                    }
                    sum_folded += f;
                    if (f > UINT64_C(0xFFFFFFFE)) {
                        folded_ok = 0;
                    }
                }
                if (folded_ok) {
                    uint64_t mean = (count != 0u) ? (sum_folded / count) : 0u;
                    int64_t est = (mean == 0u) ? 0 : (int64_t)(flacenc_bit_length_u64(mean) - 1u);
                    int64_t lo_p = est - 2;
                    int64_t hi_p = est + 2;
                    int64_t p = 0;

                    if (lo_p < 0) {
                        lo_p = 0;
                    }
                    if (hi_p > (int64_t)max_param) {
                        hi_p = (int64_t)max_param;
                    }
                    if (lo_p > (int64_t)max_param) {
                        lo_p = (int64_t)max_param;
                    }
                    if (hi_p < 0) {
                        hi_p = 0;
                    }
                    for (p = lo_p; p <= hi_p; p++) {
                        uint64_t limit =
                            (best_part_bits < part_limit) ? best_part_bits : part_limit;
                        uint64_t bits = (uint64_t)param_bits;
                        int complete = 1;
                        for (s = 0; s < count; s++) {
                            uint64_t q = folded[start + s] >> (uint32_t)p;
                            bits += q + 1u + (uint64_t)p;
                            if (bits >= limit) {
                                complete = 0;
                                break;
                            }
                        }
                        if (complete && bits < best_part_bits) {
                            best_part_bits = bits;
                            best_part.is_escape = 0;
                            best_part.param = (uint32_t)p;
                            best_part.rawbits = 0;
                        }
                    }
                }
                rawbits = flacenc_signed_bits_needed(lo, hi);
                if (rawbits >= 1u && rawbits <= 31u) {
                    uint64_t bits = (uint64_t)param_bits + 5u + (uint64_t)count * rawbits;
                    if (bits < best_part_bits) {
                        best_part_bits = bits;
                        best_part.is_escape = 1;
                        best_part.param = 0;
                        best_part.rawbits = rawbits;
                    }
                }
                if (best_part_bits == UINT64_MAX) {
                    valid = 0;
                    break;
                }
                if (best_part_bits >= remaining_budget ||
                    min_after >= remaining_budget - best_part_bits) {
                    valid = 0;
                    break;
                }
                parts[part] = best_part;
                total += best_part_bits;
                if (total >= *best_bits_io) {
                    valid = 0;
                    break;
                }
            }
            if (valid && total < *best_bits_io) {
                *best_bits_io = total;
                choice->verbatim = 0;
                choice->is_lpc = is_lpc;
                choice->order = order;
                choice->partition_order = po;
                choice->method = method;
                choice->lpc_precision = lpc_precision;
                choice->lpc_shift = lpc_shift;
                if (is_lpc && lpc_coeffs != NULL) {
                    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                    memcpy(choice->lpc_coeffs, lpc_coeffs, (size_t)order * sizeof(int32_t));
                } else {
                    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                    memset(choice->lpc_coeffs, 0, sizeof(choice->lpc_coeffs));
                }
                choice->total_bits = total;
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(choice->parts, parts, sizeof(parts));
            }
        }
    }
}

static fc_status_t flacenc_choose_subframe(const int64_t *samples, uint32_t blocksize, uint32_t bps,
                                           uint64_t budget_bits, int64_t *resid, uint64_t *folded,
                                           flacenc_choice_t *choice)
{
    static const uint32_t lpc_orders[] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 12u};
    static const uint32_t lpc_precisions[] = {8u, 10u, 12u, 14u, 15u};
    uint64_t verbatim_bits = 8u + (uint64_t)blocksize * (uint64_t)bps;
    uint64_t best_bits = verbatim_bits;
    uint32_t order = 0;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(choice, 0, sizeof(*choice));
    choice->verbatim = 1;
    choice->total_bits = verbatim_bits;
    if (budget_bits < best_bits) {
        best_bits = budget_bits;
    }

    for (order = 0; order <= 4u && order <= blocksize; order++) {
        uint32_t nres = blocksize - order;
        uint64_t header_bits = 8u + (uint64_t)order * (uint64_t)bps;

        flacenc_compute_residual(samples, blocksize, order, resid, folded);
        if (nres == 0u) {
            if (header_bits < best_bits) {
                best_bits = header_bits;
                choice->verbatim = 0;
                choice->is_lpc = 0;
                choice->order = order;
                choice->partition_order = 0;
                choice->method = 0;
                choice->lpc_precision = 0;
                choice->lpc_shift = 0;
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(choice->lpc_coeffs, 0, sizeof(choice->lpc_coeffs));
                choice->total_bits = header_bits;
            }
            continue;
        }
        flacenc_eval_rice_candidate(resid, folded, blocksize, order, header_bits, 0, NULL, 0u, 0,
                                    &best_bits, choice);
    }

    if (blocksize > 1u) {
        double real_by_order[13][12];
        uint32_t max_order = blocksize - 1u;
        uint32_t computed = 0;
        size_t oi = 0;

        if (max_order > 12u) {
            max_order = 12u;
        }
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(real_by_order, 0, sizeof(real_by_order));
        computed = flacenc_levinson(samples, blocksize, max_order, real_by_order);
        for (oi = 0; oi < sizeof(lpc_orders) / sizeof(lpc_orders[0]); oi++) {
            uint32_t lpc_order = lpc_orders[oi];
            size_t pi = 0;
            if (lpc_order >= blocksize || lpc_order > computed) {
                continue;
            }
            for (pi = 0; pi < sizeof(lpc_precisions) / sizeof(lpc_precisions[0]); pi++) {
                uint32_t precision = lpc_precisions[pi];
                int32_t coeffs[12];
                int32_t shift = 0;
                uint64_t header_bits = 0;
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memset(coeffs, 0, sizeof(coeffs));
                if (!flacenc_quantize_lpc(real_by_order[lpc_order], lpc_order, precision, coeffs,
                                          &shift)) {
                    continue;
                }
                header_bits = 8u + (uint64_t)lpc_order * (uint64_t)bps + 4u + 5u +
                              (uint64_t)lpc_order * (uint64_t)precision;
                flacenc_compute_lpc_residual(samples, blocksize, lpc_order, coeffs, shift, resid,
                                             folded);
                flacenc_eval_rice_candidate(resid, folded, blocksize, lpc_order, header_bits, 1,
                                            coeffs, precision, shift, &best_bits, choice);
            }
        }
    }
    return FC_OK;
}

static fc_status_t flacenc_write_subframe(flacenc_bw_t *bw, const int64_t *samples,
                                          uint32_t blocksize, uint32_t bps,
                                          const flacenc_choice_t *choice, int64_t *resid)
{
    fc_status_t st = FC_OK;
    uint32_t i = 0;

    st = flacenc_bw_putbit(bw, 0u); /* padding bit */
    if (st != FC_OK) {
        return st;
    }
    st = flacenc_bw_write(
        bw, choice->verbatim ? 1u : (choice->is_lpc ? (31u + choice->order) : (8u + choice->order)),
        6u);
    if (st != FC_OK) {
        return st;
    }
    st = flacenc_bw_putbit(bw, 0u); /* wasted-bits flag: none */
    if (st != FC_OK) {
        return st;
    }
    if (choice->verbatim) {
        for (i = 0; i < blocksize; i++) {
            st = flacenc_bw_write_signed(bw, samples[i], bps);
            if (st != FC_OK) {
                return st;
            }
        }
        return FC_OK;
    }
    for (i = 0; i < choice->order; i++) {
        st = flacenc_bw_write_signed(bw, samples[i], bps);
        if (st != FC_OK) {
            return st;
        }
    }
    if (choice->is_lpc) {
        /* Precision code is precision-1 (15 is reserved, never emitted:
           precision is at most 15 so the code is at most 14). The shift
           is a signed 5-bit field; only 0..15 is emitted. */
        st = flacenc_bw_write(bw, (uint64_t)(choice->lpc_precision - 1u), 4u);
        if (st != FC_OK) {
            return st;
        }
        st = flacenc_bw_write(bw, (uint64_t)(uint32_t)choice->lpc_shift, 5u);
        if (st != FC_OK) {
            return st;
        }
        for (i = 0; i < choice->order; i++) {
            st = flacenc_bw_write_signed(bw, (int64_t)choice->lpc_coeffs[i], choice->lpc_precision);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    if (blocksize == choice->order) {
        return FC_OK;
    }
    {
        uint32_t param_bits = (choice->method == 0u) ? 4u : 5u;
        uint32_t escape = (choice->method == 0u) ? 15u : 31u;
        uint32_t npart = 1u << choice->partition_order;
        uint32_t base = blocksize >> choice->partition_order;
        uint32_t part = 0;
        uint32_t offset = 0;

        if (choice->is_lpc) {
            flacenc_compute_lpc_residual(samples, blocksize, choice->order, choice->lpc_coeffs,
                                         choice->lpc_shift, resid, NULL);
        } else {
            flacenc_compute_residual(samples, blocksize, choice->order, resid, NULL);
        }
        /* folded values are recomputed per sample below */
        st = flacenc_bw_write(bw, choice->method, 2u);
        if (st != FC_OK) {
            return st;
        }
        st = flacenc_bw_write(bw, choice->partition_order, 4u);
        if (st != FC_OK) {
            return st;
        }
        for (part = 0; part < npart; part++) {
            uint32_t count = (part == 0u) ? (base - choice->order) : base;
            uint32_t s = 0;
            const flacenc_part_t *pp = &choice->parts[part];

            if (pp->is_escape) {
                st = flacenc_bw_write(bw, escape, param_bits);
                if (st != FC_OK) {
                    return st;
                }
                st = flacenc_bw_write(bw, pp->rawbits, 5u);
                if (st != FC_OK) {
                    return st;
                }
                for (s = 0; s < count; s++) {
                    st = flacenc_bw_write_signed(bw, resid[offset + s], pp->rawbits);
                    if (st != FC_OK) {
                        return st;
                    }
                }
            } else {
                st = flacenc_bw_write(bw, pp->param, param_bits);
                if (st != FC_OK) {
                    return st;
                }
                for (s = 0; s < count; s++) {
                    uint64_t folded = flacenc_fold(resid[offset + s]);
                    uint64_t quotient = (pp->param != 0u) ? (folded >> pp->param) : folded;
                    uint64_t z = 0;
                    for (z = 0; z < quotient; z++) {
                        st = flacenc_bw_putbit(bw, 0u);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                    st = flacenc_bw_putbit(bw, 1u);
                    if (st != FC_OK) {
                        return st;
                    }
                    if (pp->param != 0u) {
                        uint64_t rem = folded & ((1ULL << pp->param) - 1ULL);
                        st = flacenc_bw_write(bw, rem, pp->param);
                        if (st != FC_OK) {
                            return st;
                        }
                    }
                }
            }
            offset += count;
        }
    }
    return FC_OK;
}

/* ---------- frame / stream ---------- */

static uint32_t flacenc_blocksize_code(uint32_t blocksize, uint32_t *extra_bits)
{
    *extra_bits = 0;
    switch (blocksize) {
    case 192u:
        return 1u;
    case 576u:
        return 2u;
    case 1152u:
        return 3u;
    case 2304u:
        return 4u;
    case 4608u:
        return 5u;
    default:
        break;
    }
    if (blocksize <= 256u) {
        *extra_bits = 8u;
        return 6u;
    }
    *extra_bits = 16u;
    return 7u;
}

static void flacenc_put_be16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void flacenc_put_be32(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

/* Stereo decorrelation modes, inverting fc_flac.c reconstruction:
   left+side: right = left - side; side+right: left = right + side;
   mid+side: left/right = ((mid<<1)|(side&1) +/- side) >> 1 (floor), so
   the encoder emits mid = (left+right) >> 1 (floor) and side = left-right
   (verified: floor((2*mid + (side&1) + side)/2) == left). */
#define FLACENC_CH_INDEP 0u
#define FLACENC_CH_LEFT_SIDE 1u
#define FLACENC_CH_SIDE_RIGHT 2u
#define FLACENC_CH_MID_SIDE 3u

static uint32_t flacenc_stereo_assign(uint32_t mode)
{
    switch (mode) {
    case FLACENC_CH_LEFT_SIDE:
        return 8u;
    case FLACENC_CH_SIDE_RIGHT:
        return 9u;
    case FLACENC_CH_MID_SIDE:
        return 10u;
    case FLACENC_CH_INDEP:
    default:
        return 1u;
    }
}

static uint32_t flacenc_stereo_channel_bps(uint32_t bps, uint32_t mode, uint32_t ch)
{
    if ((mode == FLACENC_CH_LEFT_SIDE && ch == 1u) || (mode == FLACENC_CH_SIDE_RIGHT && ch == 0u) ||
        (mode == FLACENC_CH_MID_SIDE && ch == 1u)) {
        return bps + 1u;
    }
    return bps;
}

/* Lower bound on the total_bits any subframe choice can report for one
   channel of this blocksize. Verbatim costs 8 + blocksize*bps with bps at
   least 8. A Rice choice costs a header of at least 8 bits, the 6 method
   and partition bits, at least one 4-bit partition parameter, and at
   least one bit per residual sample. Order is at most 12, so at least
   blocksize-12 samples remain when blocksize exceeds 12. That gives
   blocksize+6. At or below 12 the no-residual header case can cost as
   little as the 8-bit subframe header, so the bound is 8 there. */
static uint64_t flacenc_min_subframe_bits(uint32_t blocksize)
{
    return (blocksize <= 12u) ? 8u : (uint64_t)blocksize + 6u;
}

static void flacenc_transform_stereo(const int64_t *planar, uint32_t blocksize, uint32_t mode,
                                     int64_t *trans)
{
    uint32_t i = 0;

    for (i = 0; i < blocksize; i++) {
        int64_t left = planar[i];
        int64_t right = planar[(size_t)blocksize + i];
        int64_t side = left - right;
        int64_t a = left;
        int64_t b = right;

        if (mode == FLACENC_CH_LEFT_SIDE) {
            a = left;
            b = side;
        } else if (mode == FLACENC_CH_SIDE_RIGHT) {
            a = side;
            b = right;
        } else if (mode == FLACENC_CH_MID_SIDE) {
            a = flacenc_floor_shift_i64(left + right, 1u);
            b = side;
        }
        trans[i] = a;
        trans[(size_t)blocksize + i] = b;
    }
}

static fc_status_t flacenc_write_frame(fc_buffer_t *frame, const int64_t *planar,
                                       uint32_t blocksize, uint32_t channels, uint32_t bps,
                                       uint64_t frame_index, int64_t *resid, uint64_t *folded,
                                       int64_t *trans)
{
    flacenc_bw_t bw;
    uint32_t extra_bits = 0;
    uint32_t bs_code = flacenc_blocksize_code(blocksize, &extra_bits);
    uint32_t ch = 0;
    uint32_t assign = channels - 1u;
    uint32_t stereo_mode = FLACENC_CH_INDEP;
    flacenc_choice_t stereo_choices[2];
    uint16_t crc16 = 0;
    fc_status_t st = FC_OK;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(stereo_choices, 0, sizeof(stereo_choices));
    if (channels == 2u) {
        static const uint32_t modes[] = {FLACENC_CH_INDEP, FLACENC_CH_MID_SIDE,
                                         FLACENC_CH_LEFT_SIDE, FLACENC_CH_SIDE_RIGHT};
        uint64_t best_total = UINT64_MAX;
        uint64_t min_subframe_bits = flacenc_min_subframe_bits(blocksize);
        size_t mi = 0;

        if (trans == NULL) {
            return FC_ERR_OOM;
        }
        for (mi = 0; mi < sizeof(modes) / sizeof(modes[0]); mi++) {
            uint32_t mode = modes[mi];
            flacenc_choice_t cand[2];
            uint64_t budget0 = UINT64_MAX;
            uint64_t budget1 = UINT64_MAX;
            uint64_t mode_total = 0;

            /* A mode replacing the current best needs a two-channel total
               below best_total, and each channel costs at least
               min_subframe_bits. So a mode cannot win once best_total is
               at most twice that bound. When it can still win, channel 0
               must cost less than best_total minus the channel 1 bound.
               Passing that tighter budget only prunes channel 0 choices
               that could not win the mode. Mode order and the strict
               less-than update stay as they were, so ties keep the
               first mode that reached the total. */
            if (best_total != UINT64_MAX && best_total <= 2u * min_subframe_bits) {
                continue;
            }
            if (best_total != UINT64_MAX) {
                budget0 = best_total - min_subframe_bits;
            }

            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memset(cand, 0, sizeof(cand));
            flacenc_transform_stereo(planar, blocksize, mode, trans);
            st =
                flacenc_choose_subframe(trans, blocksize, flacenc_stereo_channel_bps(bps, mode, 0u),
                                        budget0, resid, folded, &cand[0]);
            if (st != FC_OK) {
                return st;
            }
            if (best_total != UINT64_MAX && cand[0].total_bits >= best_total) {
                continue;
            }
            if (budget0 != UINT64_MAX && cand[0].total_bits >= budget0) {
                continue;
            }
            if (best_total != UINT64_MAX) {
                budget1 = best_total - cand[0].total_bits;
            }
            st = flacenc_choose_subframe(trans + (size_t)blocksize, blocksize,
                                         flacenc_stereo_channel_bps(bps, mode, 1u), budget1, resid,
                                         folded, &cand[1]);
            if (st != FC_OK) {
                return st;
            }
            mode_total = cand[0].total_bits + cand[1].total_bits;
            if (mode_total < best_total) {
                best_total = mode_total;
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(stereo_choices, cand, sizeof(stereo_choices));
                stereo_mode = mode;
                assign = flacenc_stereo_assign(mode);
            }
        }
    }

    bw.out = frame;
    bw.cur = 0;
    bw.nbits = 0;

    st = flacenc_bw_write(&bw, 0x3FFEULL, 14u); /* sync */
    if (st == FC_OK) {
        st = flacenc_bw_putbit(&bw, 0u); /* reserved */
    }
    if (st == FC_OK) {
        st = flacenc_bw_putbit(&bw, 0u); /* blocking strategy: fixed */
    }
    if (st == FC_OK) {
        st = flacenc_bw_write(&bw, bs_code, 4u);
    }
    if (st == FC_OK) {
        st = flacenc_bw_write(&bw, 0u, 4u); /* sample rate code 0: STREAMINFO */
    }
    if (st == FC_OK) {
        st = flacenc_bw_write(&bw, assign, 4u); /* channel assignment */
    }
    if (st == FC_OK) {
        st = flacenc_bw_write(&bw, 0u, 3u); /* bps code 0: STREAMINFO */
    }
    if (st == FC_OK) {
        st = flacenc_bw_putbit(&bw, 0u); /* reserved */
    }
    if (st == FC_OK) {
        st = flacenc_bw_write_coded_number(&bw, frame_index);
    }
    if (st == FC_OK && extra_bits != 0u) {
        st = flacenc_bw_write(&bw, (uint64_t)blocksize - 1u, extra_bits);
    }
    if (st == FC_OK) {
        st = flacenc_bw_align(&bw);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u8(frame, flacenc_crc8(frame->data, frame->len));
    }
    if (channels == 2u && st == FC_OK) {
        flacenc_transform_stereo(planar, blocksize, stereo_mode, trans);
        for (ch = 0; st == FC_OK && ch < channels; ch++) {
            st = flacenc_write_subframe(&bw, trans + (size_t)ch * blocksize, blocksize,
                                        flacenc_stereo_channel_bps(bps, stereo_mode, ch),
                                        &stereo_choices[ch], resid);
        }
    } else {
        for (ch = 0; st == FC_OK && ch < channels; ch++) {
            flacenc_choice_t choice;
            st = flacenc_choose_subframe(planar + (size_t)ch * blocksize, blocksize, bps,
                                         UINT64_MAX, resid, folded, &choice);
            if (st == FC_OK) {
                st = flacenc_write_subframe(&bw, planar + (size_t)ch * blocksize, blocksize, bps,
                                            &choice, resid);
            }
        }
    }
    if (st == FC_OK) {
        st = flacenc_bw_align(&bw);
    }
    if (st == FC_OK) {
        crc16 = flacenc_crc16(frame->data, frame->len);
        st = fc_buffer_append_u8(frame, (uint8_t)((crc16 >> 8) & 0xFFu));
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u8(frame, (uint8_t)(crc16 & 0xFFu));
    }
    return st;
}

static fc_status_t flacenc_write_streaminfo(fc_buffer_t *out, const fc_audio_buffer_t *buf,
                                            uint32_t blocksize, uint32_t bps,
                                            const uint8_t digest[16])
{
    uint8_t si[34];
    uint32_t rate = buf->sample_rate;
    fc_status_t st = FC_OK;

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(si, 0, sizeof(si));
    flacenc_put_be16(si + 0, blocksize);
    flacenc_put_be16(si + 2, blocksize);
    /* si[4..9]: min/max frame size, unknown = 0 */
    si[10] = (uint8_t)((rate >> 12) & 0xFFu);
    si[11] = (uint8_t)((rate >> 4) & 0xFFu);
    si[12] = (uint8_t)(((rate & 0xFu) << 4) | (((buf->channels - 1u) & 0x7u) << 1) |
                       (((bps - 1u) >> 4) & 0x1u));
    si[13] = (uint8_t)((((bps - 1u) & 0xFu) << 4) | (uint8_t)((buf->frames >> 32) & 0xFu));
    flacenc_put_be32(si + 14, buf->frames & 0xFFFFFFFFULL);
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(si + 18, digest, 16u);

    st = fc_buffer_append(out, "fLaC", 4u);
    if (st == FC_OK) {
        st = fc_buffer_append_u8(out, 0x80u); /* last metadata block, STREAMINFO */
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u8(out, 0u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u8(out, 0u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u8(out, 34u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append(out, si, sizeof(si));
    }
    return st;
}

fc_status_t fc_flac_encode(const fc_audio_buffer_t *buf, fc_buffer_t *out)
{
    size_t in_bps = 0;
    size_t expected = 0;
    uint32_t bps = 0;
    uint32_t blocksize = 0;
    uint8_t digest[16];
    fc_buffer_t stream;
    int64_t *planar = NULL;
    int64_t *resid = NULL;
    uint64_t *folded = NULL;
    int64_t *trans = NULL;
    size_t planar_bytes = 0;
    size_t resid_bytes = 0;
    size_t folded_bytes = 0;
    size_t trans_bytes = 0;
    uint64_t frame_start = 0;
    uint64_t frame_index = 0;
    fc_status_t st = FC_OK;

    if (buf == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    st = flacenc_stream_bps(buf->format, &bps);
    if (st != FC_OK) {
        return st;
    }
    /* FLAC streams hold at most 8 channels (buffers allow up to 64). */
    if (buf->channels == 0u || buf->channels > 8u) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->frames == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->sample_rate == 0u || buf->sample_rate > 655350u) {
        return FC_ERR_INVALID_ARG;
    }
    if (buf->frames > ((1ULL << 36) - 1ULL)) {
        return FC_ERR_INVALID_ARG;
    }
    /* The (size_t)buf->frames cast in the checked-size computation below
       would truncate on a 32-bit size_t build for frames in
       (SIZE_MAX, 2^36), letting a hand-built buffer pass the data_size
       comparison with wrapped arithmetic. Reject before the cast. */
    if (buf->frames > (uint64_t)((size_t)-1)) {
        return FC_ERR_INVALID_ARG;
    }
    in_bps = fc_audio_bytes_per_sample(buf->format);
    if (in_bps == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    st = fc_checked_mul_size3((size_t)buf->frames, (size_t)buf->channels, in_bps, &expected);
    if (st != FC_OK) {
        return st;
    }
    if (buf->data_size != expected || buf->data == NULL) {
        return FC_ERR_INVALID_ARG;
    }

    blocksize =
        (buf->frames < (uint64_t)FLACENC_BLOCKSIZE) ? (uint32_t)buf->frames : FLACENC_BLOCKSIZE;
    flacenc_compute_md5(buf, bps, digest);

    fc_buffer_init(&stream);
    st = flacenc_write_streaminfo(&stream, buf, blocksize, bps, digest);
    if (st != FC_OK) {
        fc_buffer_free(&stream);
        return st;
    }

    st = fc_checked_mul_size3((size_t)buf->channels, (size_t)blocksize, sizeof(int64_t),
                              &planar_bytes);
    if (st == FC_OK) {
        st = fc_checked_mul_size((size_t)blocksize, sizeof(int64_t), &resid_bytes);
    }
    if (st == FC_OK) {
        st = fc_checked_mul_size((size_t)blocksize, sizeof(uint64_t), &folded_bytes);
    }
    if (st == FC_OK && buf->channels == 2u) {
        st = fc_checked_mul_size3(2u, (size_t)blocksize, sizeof(int64_t), &trans_bytes);
    }
    if (st == FC_OK) {
        planar = (int64_t *)fc_mem_calloc(NULL, 1, planar_bytes);
        resid = (int64_t *)fc_mem_calloc(NULL, 1, resid_bytes);
        folded = (uint64_t *)fc_mem_calloc(NULL, 1, folded_bytes);
        if (planar == NULL || resid == NULL || folded == NULL) {
            st = FC_ERR_OOM;
        }
        if (st == FC_OK && buf->channels == 2u) {
            trans = (int64_t *)fc_mem_calloc(NULL, 1, trans_bytes);
            if (trans == NULL) {
                st = FC_ERR_OOM;
            }
        }
    }

    while (st == FC_OK && frame_start < buf->frames) {
        uint32_t cur = (uint32_t)((buf->frames - frame_start < (uint64_t)FLACENC_BLOCKSIZE)
                                      ? (buf->frames - frame_start)
                                      : (uint64_t)FLACENC_BLOCKSIZE);
        fc_buffer_t frame;
        uint32_t ch = 0;
        uint32_t i = 0;

        for (ch = 0; ch < buf->channels; ch++) {
            for (i = 0; i < cur; i++) {
                planar[(size_t)ch * cur + i] =
                    flacenc_sample(buf, (frame_start + i) * (uint64_t)buf->channels + ch);
            }
        }
        fc_buffer_init(&frame);
        st = flacenc_write_frame(&frame, planar, cur, buf->channels, bps, frame_index, resid,
                                 folded, trans);
        if (st == FC_OK && frame.len > 0u) {
            st = fc_buffer_append(&stream, frame.data, frame.len);
        }
        fc_buffer_free(&frame);
        frame_start += (uint64_t)cur;
        frame_index++;
    }

    fc_mem_free(NULL, planar);
    fc_mem_free(NULL, resid);
    fc_mem_free(NULL, folded);
    fc_mem_free(NULL, trans);
    if (st == FC_OK) {
        st = fc_buffer_append(out, stream.data, stream.len);
    }
    fc_buffer_free(&stream);
    return st;
}

static fc_status_t flacenc_write_entire_file(const char *path, const uint8_t *data, size_t len)
{
    FILE *f = fopen(path, "wb");

    if (f == NULL) {
        return FC_ERR_IO;
    }
    if (len > 0u && fwrite(data, 1u, len, f) != len) {
        fclose(f);
        return FC_ERR_IO;
    }
    if (fclose(f) != 0) {
        return FC_ERR_IO;
    }
    return FC_OK;
}

fc_status_t fc_flac_encode_file(const fc_audio_buffer_t *buf, const char *path)
{
    fc_buffer_t out;
    fc_status_t st = FC_OK;

    if (buf == NULL || path == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_buffer_init(&out);
    st = fc_flac_encode(buf, &out);
    if (st == FC_OK) {
        st = flacenc_write_entire_file(path, out.data, out.len);
    }
    fc_buffer_free(&out);
    return st;
}
