#include "fc_k_adler.h"
#include <stdint.h>
#include <stddef.h>

/* Scalar reference: the algorithm of fc_adler32() in fc_deflate.c,
 * generalised to a running (a, b) state unpacked from the incoming
 * finished value (see fc_k_adler.h for the convention). Chunks of
 * at most 5552 bytes keep b inside 32 bits between reductions:
 * b < 65521 and a < 65521 before a chunk, a stays < 65521 throughout
 * (subtract-once per byte: a + 255 < 2 * 65521), so after a chunk
 * b < 65521 + 5552 * 65520 < 2^32. */

#define FC_K_ADLER_MOD 65521u
#define FC_K_ADLER_NMAX 5552u

uint32_t fc_k_adler32_scalar(const uint8_t *data, size_t len, uint32_t adler)
{
    uint32_t a;
    uint32_t b;

    if (len == 0) {
        return adler;
    }
    if (data == NULL) {
        return 0u;
    }

    a = (adler & 0xFFFFu) % FC_K_ADLER_MOD;
    b = ((adler >> 16) & 0xFFFFu) % FC_K_ADLER_MOD;

    while (len > 0) {
        const size_t chunk = len < (size_t)FC_K_ADLER_NMAX ? len : (size_t)FC_K_ADLER_NMAX;
        size_t i;
        len -= chunk;
        for (i = 0; i < chunk; i++) {
            a += (uint32_t)data[i];
            if (a >= FC_K_ADLER_MOD) {
                a -= FC_K_ADLER_MOD;
            }
            b += a;
        }
        b %= FC_K_ADLER_MOD;
        data += chunk;
    }
    return (b << 16) | a;
}
