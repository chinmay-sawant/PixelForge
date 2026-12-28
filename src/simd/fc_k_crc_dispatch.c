#include "fc_k_crc.h"
#include <stdint.h>

/* Dispatcher always uses the scalar backend, now slicing-by-16
 * (wave 10; the 8..15 byte tail still uses its T0..T7 tables).
 *
 * Wave-2 benchmarks (benchmarks/RESULTS.md, measured 2026-12-27) showed
 * the AVX2 PSHUFB kernel at roughly 53 ms per 1 MiB against roughly
 * 0.9 ms for the scalar kernel, a 55-75x slowdown that also dragged
 * png_encode/png_decode with it, since both CRC every chunk through
 * fc_k_crc32. The _sse2 and _avx2 backend functions stay callable
 * directly for tests and benchmarks; only this dispatch path avoids
 * them. Revisit if the AVX2 kernel is fixed (see the wave-2 follow-up
 * note in benchmarks/RESULTS.md). */

uint32_t fc_k_crc32(const uint8_t *data, size_t len, uint32_t crc)
{
    return fc_k_crc32_scalar(data, len, crc);
}
