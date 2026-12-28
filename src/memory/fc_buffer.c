#include "framecore/fc_buffer.h"
#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

#include <stdint.h>
#include <string.h>

/* Hard ceiling on a growable buffer's logical size (len + extra):
 * requests past 1 GiB fail with FC_ERR_OVERFLOW before allocating.
 * 1 GiB is deliberate headroom, not a tight bound: image encoders are
 * already limited to 64M pixels * 4 bytes = 256 MiB, PNG inflate is
 * capped at 512 MiB by the decompress layer, and the audio decoders
 * cap decoded frames well below this for their formats. Whole-file
 * readers that append into an fc_buffer_t (FLAC, AAC, WAV, PNG, BMP,
 * PPM and friends) are bounded indirectly by the same ceiling.
 * Callers that need more than 1 GiB must stream or chunk instead. */
#define FC_BUFFER_MAX_SIZE ((size_t)1024u * 1024u * 1024u)

void fc_buffer_init(fc_buffer_t *buf)
{
    if (buf == NULL) {
        return;
    }
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void fc_buffer_free(fc_buffer_t *buf)
{
    if (buf == NULL) {
        return;
    }
    fc_mem_free(NULL, buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void fc_buffer_reset(fc_buffer_t *buf)
{
    if (buf == NULL) {
        return;
    }
    buf->len = 0;
}

fc_status_t fc_buffer_reserve(fc_buffer_t *buf, size_t extra)
{
    size_t needed = 0;
    size_t new_cap = 0;
    uint8_t *new_data = NULL;

    if (buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_checked_add_size(buf->len, extra, &needed) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    if (needed > FC_BUFFER_MAX_SIZE) {
        return FC_ERR_OVERFLOW;
    }
    if (needed <= buf->cap) {
        return FC_OK;
    }
    new_cap = (buf->cap > 64) ? buf->cap : 64;
    while (new_cap < needed) {
        size_t doubled = 0;
        if (fc_checked_mul_size(new_cap, 2u, &doubled) != FC_OK) {
            new_cap = needed;
            break;
        }
        if (doubled > FC_BUFFER_MAX_SIZE) {
            new_cap = FC_BUFFER_MAX_SIZE;
            break;
        }
        new_cap = doubled;
    }
    new_data = (uint8_t *)fc_mem_realloc(NULL, buf->data, new_cap);
    if (new_data == NULL) {
        return FC_ERR_OOM;
    }
    buf->data = new_data;
    buf->cap = new_cap;
    return FC_OK;
}

fc_status_t fc_buffer_append(fc_buffer_t *buf, const void *data, size_t len)
{
    size_t new_len = 0;
    fc_status_t st = FC_OK;

    if (buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return FC_OK;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_checked_add_size(buf->len, len, &new_len) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    /* Fast path: when the bytes already fit, write directly instead of
       calling fc_buffer_reserve (which would redo the checked add and
       the ceiling check, then return without allocating). The ceiling
       check stays in the condition, so an over-ceiling request still
       goes through reserve and fails there exactly as before. */
    if (new_len > buf->cap || new_len > FC_BUFFER_MAX_SIZE) {
        st = fc_buffer_reserve(buf, len);
        if (st != FC_OK) {
            return st;
        }
    }
    /* reserve above ensured cap >= buf->len + len. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(buf->data + buf->len, data, len);
    buf->len = new_len;
    return FC_OK;
}

fc_status_t fc_buffer_append_u8(fc_buffer_t *buf, uint8_t v)
{
    return fc_buffer_append(buf, &v, 1);
}

fc_status_t fc_buffer_append_u16le(fc_buffer_t *buf, uint16_t v)
{
    uint8_t bytes[2];
    bytes[0] = (uint8_t)(v & 0xFFu);
    bytes[1] = (uint8_t)((v >> 8) & 0xFFu);
    return fc_buffer_append(buf, bytes, sizeof(bytes));
}

fc_status_t fc_buffer_append_u32le(fc_buffer_t *buf, uint32_t v)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)(v & 0xFFu);
    bytes[1] = (uint8_t)((v >> 8) & 0xFFu);
    bytes[2] = (uint8_t)((v >> 16) & 0xFFu);
    bytes[3] = (uint8_t)((v >> 24) & 0xFFu);
    return fc_buffer_append(buf, bytes, sizeof(bytes));
}

fc_status_t fc_buffer_append_u16be(fc_buffer_t *buf, uint16_t v)
{
    uint8_t bytes[2];
    bytes[0] = (uint8_t)((v >> 8) & 0xFFu);
    bytes[1] = (uint8_t)(v & 0xFFu);
    return fc_buffer_append(buf, bytes, sizeof(bytes));
}

fc_status_t fc_buffer_append_u32be(fc_buffer_t *buf, uint32_t v)
{
    uint8_t bytes[4];
    bytes[0] = (uint8_t)((v >> 24) & 0xFFu);
    bytes[1] = (uint8_t)((v >> 16) & 0xFFu);
    bytes[2] = (uint8_t)((v >> 8) & 0xFFu);
    bytes[3] = (uint8_t)(v & 0xFFu);
    return fc_buffer_append(buf, bytes, sizeof(bytes));
}

fc_status_t fc_buffer_append_fill(fc_buffer_t *buf, uint8_t v, size_t count)
{
    size_t new_len = 0;
    fc_status_t st = FC_OK;

    if (buf == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (count == 0) {
        return FC_OK;
    }
    if (fc_checked_add_size(buf->len, count, &new_len) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    /* Same fast path as fc_buffer_append: skip the reserve call when
       the fill already fits under cap and under the size ceiling. */
    if (new_len > buf->cap || new_len > FC_BUFFER_MAX_SIZE) {
        st = fc_buffer_reserve(buf, count);
        if (st != FC_OK) {
            return st;
        }
    }
    /* reserve above ensured cap >= buf->len + count. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(buf->data + buf->len, v, count);
    buf->len = new_len;
    return FC_OK;
}

/* Reader */

void fc_reader_init(fc_reader_t *r, const uint8_t *data, size_t len)
{
    if (r == NULL) {
        return;
    }
    r->data = data;
    r->len = len;
    r->pos = 0;
}

size_t fc_reader_remaining(const fc_reader_t *r)
{
    if (r == NULL || r->pos >= r->len) {
        return 0;
    }
    return r->len - r->pos;
}

int fc_reader_eof(const fc_reader_t *r)
{
    return fc_reader_remaining(r) == 0;
}

static fc_status_t fc_reader_require(const fc_reader_t *r, size_t need)
{
    if (need > fc_reader_remaining(r)) {
        return FC_ERR_TRUNCATED;
    }
    return FC_OK;
}

fc_status_t fc_reader_read_u8(fc_reader_t *r, uint8_t *out)
{
    if (r == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, 1) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    *out = r->data[r->pos];
    r->pos += 1;
    return FC_OK;
}

fc_status_t fc_reader_read_u16le(fc_reader_t *r, uint16_t *out)
{
    if (r == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, 2) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    *out = (uint16_t)((uint16_t)r->data[r->pos] | (uint16_t)(((uint16_t)r->data[r->pos + 1]) << 8));
    r->pos += 2;
    return FC_OK;
}

fc_status_t fc_reader_read_u32le(fc_reader_t *r, uint32_t *out)
{
    if (r == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, 4) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    *out = (uint32_t)r->data[r->pos] | ((uint32_t)r->data[r->pos + 1] << 8) |
           ((uint32_t)r->data[r->pos + 2] << 16) | ((uint32_t)r->data[r->pos + 3] << 24);
    r->pos += 4;
    return FC_OK;
}

fc_status_t fc_reader_read_u16be(fc_reader_t *r, uint16_t *out)
{
    if (r == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, 2) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    *out = (uint16_t)(((uint16_t)r->data[r->pos] << 8) | (uint16_t)r->data[r->pos + 1]);
    r->pos += 2;
    return FC_OK;
}

fc_status_t fc_reader_read_u32be(fc_reader_t *r, uint32_t *out)
{
    if (r == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, 4) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    *out = ((uint32_t)r->data[r->pos] << 24) | ((uint32_t)r->data[r->pos + 1] << 16) |
           ((uint32_t)r->data[r->pos + 2] << 8) | (uint32_t)r->data[r->pos + 3];
    r->pos += 4;
    return FC_OK;
}

fc_status_t fc_reader_read_bytes(fc_reader_t *r, void *out, size_t len)
{
    if (r == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return FC_OK;
    }
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, len) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    /* require above ensured len bytes remain; out holds len bytes by contract. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(out, r->data + r->pos, len);
    r->pos += len;
    return FC_OK;
}

fc_status_t fc_reader_skip(fc_reader_t *r, size_t len)
{
    if (r == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, len) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    r->pos += len;
    return FC_OK;
}

fc_status_t fc_reader_peek_u8(const fc_reader_t *r, uint8_t *out)
{
    if (r == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (r->data == NULL && r->len != 0) {
        return FC_ERR_INVALID_ARG;
    }
    if (fc_reader_require(r, 1) != FC_OK) {
        return FC_ERR_TRUNCATED;
    }
    *out = r->data[r->pos];
    return FC_OK;
}
