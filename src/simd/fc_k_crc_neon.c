#include "fc_k_crc.h"
#include <stdint.h>

#if (defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)) &&          \
    (defined(__ARM_NEON) || defined(__ARM_NEON__))

#include <arm_neon.h>
#include <string.h>
#include <threads.h>

/* NEON kernel: slicing-by-8 with vqtbl1q_u8 nibble lookups,
 * mirroring the SSSE3 kernel in fc_k_crc_sse2.c.
 *
 * crc_next = XOR_i T_{7-i}[b_i] for an 8-byte step (table family of
 * fc_k_crc_scalar.c). Each table byte lane is split by nibble --
 * byte_j(T_k[b]) = byte_j(T_k[b & 0x0F]) ^ byte_j(T_k[b & 0xF0]) by
 * GF(2) linearity -- so each lookup is one vqtbl1q_u8 against a
 * 16-entry table. The index vector carries the nibble in byte 0 and
 * zeroes elsewhere; nibble entry 0 is always 0, so only byte 0 of
 * each accumulator is meaningful. Tail (< 8 bytes) uses table 0
 * scalar-wise. Pre/post conditioning matches fc_crc32()
 * (see fc_k_crc.h). This file must compile on AArch64; it is not
 * exercised on the x86 wave-2 host. */

static uint32_t fc_k_crc_tbl[8][256];
static uint8_t fc_k_crc_nib[8][4][2][16];
static once_flag fc_k_crc_once = ONCE_FLAG_INIT;

static void fc_k_crc_build_tables(void)
{
    uint32_t n;
    int k;
    int j;
    int step;

    for (n = 0; n < 256u; n++) {
        uint32_t c = n;
        for (step = 0; step < 8; step++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        fc_k_crc_tbl[0][n] = c;
    }
    for (k = 1; k < 8; k++) {
        for (n = 0; n < 256u; n++) {
            const uint32_t prev = fc_k_crc_tbl[k - 1][n];
            fc_k_crc_tbl[k][n] = (prev >> 8) ^ fc_k_crc_tbl[0][prev & 0xFFu];
        }
    }
    for (k = 0; k < 8; k++) {
        for (j = 0; j < 4; j++) {
            for (n = 0; n < 16u; n++) {
                fc_k_crc_nib[k][j][0][n] = (uint8_t)((fc_k_crc_tbl[k][n] >> (8 * j)) & 0xFFu);
                fc_k_crc_nib[k][j][1][n] = (uint8_t)((fc_k_crc_tbl[k][n << 4] >> (8 * j)) & 0xFFu);
            }
        }
    }
}

uint32_t fc_k_crc32_neon(const uint8_t *data, size_t len, uint32_t crc)
{
    uint32_t c;

    if (len == 0) {
        return crc;
    }
    if (data == NULL) {
        return 0u;
    }

    call_once(&fc_k_crc_once, fc_k_crc_build_tables);
    c = crc ^ 0xFFFFFFFFu;

    while (len >= 8u) {
        uint8_t b[8];
        uint8x16_t acc0 = vdupq_n_u8(0u);
        uint8x16_t acc1 = vdupq_n_u8(0u);
        uint8x16_t acc2 = vdupq_n_u8(0u);
        uint8x16_t acc3 = vdupq_n_u8(0u);
        uint8_t tmp[4][16];
        int k;

        b[0] = (uint8_t)(data[0] ^ (uint8_t)(c & 0xFFu));
        b[1] = (uint8_t)(data[1] ^ (uint8_t)((c >> 8) & 0xFFu));
        b[2] = (uint8_t)(data[2] ^ (uint8_t)((c >> 16) & 0xFFu));
        b[3] = (uint8_t)(data[3] ^ (uint8_t)((c >> 24) & 0xFFu));
        b[4] = data[4];
        b[5] = data[5];
        b[6] = data[6];
        b[7] = data[7];

        for (k = 0; k < 8; k++) {
            uint8_t idxb[16];
            uint8x16_t idx_lo;
            uint8x16_t idx_hi;

            memset(idxb, 0, sizeof(idxb));
            idxb[0] = (uint8_t)(b[k] & 0x0Fu);
            idx_lo = vld1q_u8(idxb);
            idxb[0] = (uint8_t)((b[k] >> 4) & 0x0Fu);
            idx_hi = vld1q_u8(idxb);

            acc0 = veorq_u8(acc0, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][0][0][0]), idx_lo));
            acc0 = veorq_u8(acc0, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][0][1][0]), idx_hi));
            acc1 = veorq_u8(acc1, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][1][0][0]), idx_lo));
            acc1 = veorq_u8(acc1, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][1][1][0]), idx_hi));
            acc2 = veorq_u8(acc2, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][2][0][0]), idx_lo));
            acc2 = veorq_u8(acc2, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][2][1][0]), idx_hi));
            acc3 = veorq_u8(acc3, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][3][0][0]), idx_lo));
            acc3 = veorq_u8(acc3, vqtbl1q_u8(vld1q_u8(&fc_k_crc_nib[7 - k][3][1][0]), idx_hi));
        }

        vst1q_u8(&tmp[0][0], acc0);
        vst1q_u8(&tmp[1][0], acc1);
        vst1q_u8(&tmp[2][0], acc2);
        vst1q_u8(&tmp[3][0], acc3);
        c = (uint32_t)tmp[0][0] | ((uint32_t)tmp[1][0] << 8) | ((uint32_t)tmp[2][0] << 16) |
            ((uint32_t)tmp[3][0] << 24);

        data += 8;
        len -= 8;
    }
    while (len > 0) {
        c = fc_k_crc_tbl[0][(c ^ (uint32_t)*data) & 0xFFu] ^ (c >> 8);
        data++;
        len--;
    }
    return c ^ 0xFFFFFFFFu;
}

#else /* non-NEON: keep the symbol, fall back to scalar */

uint32_t fc_k_crc32_neon(const uint8_t *data, size_t len, uint32_t crc)
{
    return fc_k_crc32_scalar(data, len, crc);
}

#endif
