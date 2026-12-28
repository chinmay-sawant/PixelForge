#include "framecore/fc_error.h"

const char *fc_status_str(fc_status_t status)
{
    switch (status) {
    case FC_OK:
        return "ok";
    case FC_ERR_INVALID_ARG:
        return "invalid argument";
    case FC_ERR_OOM:
        return "out of memory";
    case FC_ERR_IO:
        return "i/o error";
    case FC_ERR_INVALID_FORMAT:
        return "invalid format";
    case FC_ERR_TRUNCATED:
        return "truncated input";
    case FC_ERR_UNSUPPORTED:
        return "unsupported";
    case FC_ERR_OVERFLOW:
        return "overflow";
    case FC_ERR_BOUNDS:
        return "out of bounds";
    case FC_ERR_NOT_FOUND:
        return "not found";
    case FC_ERR_INTERNAL:
        return "internal error";
    case FC_ERR_CANCELED:
        return "cancelled";
    default:
        return "unknown error";
    }
}
