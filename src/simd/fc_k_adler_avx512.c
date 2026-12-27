#include "fc_k_adler.h"
#include <stdint.h>

/* AVX-512 entry point: intentionally scalar-identical.
 *
 * A 512-bit variant of fc_k_adler_avx2.c (64-byte blocks,
 * _mm512_maddubs_epi16 weighted sums) is possible, but the wave-2
 * host has no AVX-512 silicon to validate it on, and correctness
 * outranks speed here. This backend therefore delegates to
 * fc_k_adler32_scalar() unchanged: bitwise identical output, no
 * speedup claimed. The dispatcher only reaches this symbol on
 * machines where AVX512F+BW were detected, and the result matches
 * every other backend exactly. Compiles cleanly with
 * -mavx512f -mavx512bw (build-system per-file flags). */

uint32_t fc_k_adler32_avx512(const uint8_t *data, size_t len, uint32_t adler)
{
    return fc_k_adler32_scalar(data, len, adler);
}
