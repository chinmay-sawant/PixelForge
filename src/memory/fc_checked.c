#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__has_builtin)
#if __has_builtin(__builtin_add_overflow)
#define FC_HAS_BUILTIN_OVERFLOW 1
#endif
#endif

int fc_is_power_of_two_size(size_t v)
{
    return (v != 0) && ((v & (v - 1)) == 0);
}

fc_status_t fc_checked_add_size(size_t a, size_t b, size_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
#if defined(FC_HAS_BUILTIN_OVERFLOW)
    if (__builtin_add_overflow(a, b, out)) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
#else
    if (a > ((size_t)-1) - b) {
        return FC_ERR_OVERFLOW;
    }
    *out = a + b;
    return FC_OK;
#endif
}

fc_status_t fc_checked_mul_size(size_t a, size_t b, size_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
#if defined(FC_HAS_BUILTIN_OVERFLOW)
    if (__builtin_mul_overflow(a, b, out)) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
#else
    if (a != 0 && b > ((size_t)-1) / a) {
        return FC_ERR_OVERFLOW;
    }
    *out = a * b;
    return FC_OK;
#endif
}

fc_status_t fc_checked_mul_size3(size_t a, size_t b, size_t c, size_t *out)
{
    size_t tmp = 0;
    fc_status_t st = fc_checked_mul_size(a, b, &tmp);
    if (st != FC_OK) {
        return st;
    }
    return fc_checked_mul_size(tmp, c, out);
}

fc_status_t fc_checked_add_u32(uint32_t a, uint32_t b, uint32_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
#if defined(FC_HAS_BUILTIN_OVERFLOW)
    if (__builtin_add_overflow(a, b, out)) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
#else
    uint32_t r = a + b;
    if (r < a) {
        return FC_ERR_OVERFLOW;
    }
    *out = r;
    return FC_OK;
#endif
}

fc_status_t fc_checked_mul_u32(uint32_t a, uint32_t b, uint32_t *out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
#if defined(FC_HAS_BUILTIN_OVERFLOW)
    if (__builtin_mul_overflow(a, b, out)) {
        return FC_ERR_OVERFLOW;
    }
    return FC_OK;
#else
    uint64_t r = (uint64_t)a * (uint64_t)b;
    if (r > (uint64_t)UINT32_MAX) {
        return FC_ERR_OVERFLOW;
    }
    *out = (uint32_t)r;
    return FC_OK;
#endif
}

fc_status_t fc_checked_align_up(size_t value, size_t alignment, size_t *out)
{
    size_t mask = 0;
    size_t result = 0;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (alignment == 0 || !fc_is_power_of_two_size(alignment)) {
        return FC_ERR_INVALID_ARG;
    }
    mask = alignment - 1;
    /* value + mask would overflow */
    if (value > ((size_t)-1) - mask) {
        /* Still aligned if value already multiple? No: value+mask overflow
           means aligned result > SIZE_MAX unless value is already aligned
           and ... value alone is <= SIZE_MAX, so if value is already a
           multiple, result == value. Handle that. */
        if ((value & mask) == 0) {
            *out = value;
            return FC_OK;
        }
        return FC_ERR_OVERFLOW;
    }
    result = value + mask;
    *out = result & ~mask;
    return FC_OK;
}
