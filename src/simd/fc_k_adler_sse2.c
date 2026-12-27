#include "fc_k_adler.h"
#include <stdint.h>

/* SSE2 entry point: intentionally scalar-identical.
 *
 * SSE2 has no PMADDUBSW, and the natural _mm_sad_epu8 trick only
 * accelerates the a-sum while the weighted b-sum would still be a
 * scalar byte loop, so this backend delegates to
 * fc_k_adler32_scalar() unchanged (same 5552-byte chunking, same
 * convention, bitwise identical output). It claims no speedup; the
 * dispatcher selects AVX2 for a genuine vector kernel where the
 * CPU has it. Keeping the symbol correct on every target lets the
 * dispatch chain treat SSE2/SSSE3 uniformly. */

uint32_t fc_k_adler32_sse2(const uint8_t *data, size_t len, uint32_t adler)
{
    return fc_k_adler32_scalar(data, len, adler);
}
