#include "fc_k_adler.h"
#include <stdint.h>

/* NEON entry point: intentionally scalar-identical.
 *
 * No NEON intrinsics are used (and <arm_neon.h> is deliberately not
 * included, so this file compiles on every target): the entry point
 * delegates to fc_k_adler32_scalar() unchanged, giving bitwise
 * identical output with no speedup claimed. A vectorised NEON
 * adler (vpadalq / vmull weighted sums) can replace this body once
 * it can be validated on AArch64 hardware; until then the scalar
 * delegation keeps the NEON backend correct by construction. */

uint32_t fc_k_adler32_neon(const uint8_t *data, size_t len, uint32_t adler)
{
    return fc_k_adler32_scalar(data, len, adler);
}
