#include "fc_k_crc.h"

#include <stdint.h>
#include <string.h>
#include <threads.h>

/* Scalar reference: slicing-by-8 (8 tables x 256 entries).
 *
 * Table 0 is the classic byte table for polynomial 0xEDB88320 (the
 * same table fc_crc32() in fc_deflate.c builds). Table k > 0 is
 * derived by advancing table k-1 by one byte step:
 *     T_k[x] = (T_{k-1}[x] >> 8) ^ T_0[T_{k-1}[x] & 0xFF]
 * Processing 8 bytes at once then XORs one lookup per byte position:
 *     c' = T7[b0] ^ T6[b1] ^ T5[b2] ^ T4[b3] ^ T3[d4] ^ T2[d5] ^ T1[d6]
 *          ^ T0[d7]
 * where b0..b3 are the little-endian bytes of (c ^ first_word) and
 * d4..d7 are the remaining input bytes. This is algebraically the
 * same unrolled byte loop; the tail (< 8 bytes) uses table 0.
 *
 * Pre/post conditioning (see fc_k_crc.h) matches fc_crc32(): the
 * incoming externally-conditioned crc is XORed with 0xFFFFFFFF to
 * recover the internal register, and the result is XORed back. */

static uint32_t fc_k_crc_tbl[8][256];
/* ONCE_FLAG_INIT/once_flag come from <threads.h>; include-cleaner maps them to C++ <mutex>, wrong for C. */
// NOLINTNEXTLINE(misc-include-cleaner)
static once_flag fc_k_crc_tbl_once = ONCE_FLAG_INIT;

static void fc_k_crc_build_tbl(void)
{
    uint32_t n;
    int k;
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
}

uint32_t fc_k_crc32_scalar(const uint8_t *data, size_t len, uint32_t crc)
{
    uint32_t c;

    if (len == 0) {
        return crc;
    }
    if (data == NULL) {
        return 0u;
    }

    call_once(&fc_k_crc_tbl_once, fc_k_crc_build_tbl);
    c = crc ^ 0xFFFFFFFFu;

    while (len >= 8u) {
        uint32_t lo;
        /* Loop guard len >= 8 covers the 4-byte word load. */
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy(&lo, data, sizeof(lo));
#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) &&                                    \
    (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
        /* Unaligned load on a big-endian host gives the word in
           reverse byte order; swap so lo's bytes are data[0..3]
           from least significant. The shifts below then address
           data[0] as the low byte, matching the little-endian
           byte order of the reflected algorithm. */
        lo = ((lo & 0x000000FFu) << 24) | ((lo & 0x0000FF00u) << 8) | ((lo & 0x00FF0000u) >> 8) |
             ((lo & 0xFF000000u) >> 24);
#endif
        lo ^= c;
        c = fc_k_crc_tbl[7][lo & 0xFFu] ^ fc_k_crc_tbl[6][(lo >> 8) & 0xFFu] ^
            fc_k_crc_tbl[5][(lo >> 16) & 0xFFu] ^ fc_k_crc_tbl[4][(lo >> 24) & 0xFFu] ^
            fc_k_crc_tbl[3][data[4]] ^ fc_k_crc_tbl[2][data[5]] ^ fc_k_crc_tbl[1][data[6]] ^
            fc_k_crc_tbl[0][data[7]];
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
