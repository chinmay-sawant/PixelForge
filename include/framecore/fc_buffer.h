#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Growable byte buffer. Zero-initialize or call fc_buffer_init before use. */
typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} fc_buffer_t;

void fc_buffer_init(fc_buffer_t *buf);
void fc_buffer_free(fc_buffer_t *buf);  /* frees storage, resets struct */
void fc_buffer_reset(fc_buffer_t *buf); /* len = 0, keeps storage */
fc_status_t fc_buffer_reserve(fc_buffer_t *buf, size_t extra);
fc_status_t fc_buffer_append(fc_buffer_t *buf, const void *data, size_t len);
fc_status_t fc_buffer_append_u8(fc_buffer_t *buf, uint8_t v);
fc_status_t fc_buffer_append_u16le(fc_buffer_t *buf, uint16_t v);
fc_status_t fc_buffer_append_u32le(fc_buffer_t *buf, uint32_t v);
fc_status_t fc_buffer_append_u16be(fc_buffer_t *buf, uint16_t v);
fc_status_t fc_buffer_append_u32be(fc_buffer_t *buf, uint32_t v);
fc_status_t fc_buffer_append_fill(fc_buffer_t *buf, uint8_t v, size_t count);

/* Bounds-checked cursor over immutable memory, for parsers. */
typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
} fc_reader_t;

void fc_reader_init(fc_reader_t *r, const uint8_t *data, size_t len);
size_t fc_reader_remaining(const fc_reader_t *r);
int fc_reader_eof(const fc_reader_t *r);
fc_status_t fc_reader_read_u8(fc_reader_t *r, uint8_t *out);
fc_status_t fc_reader_read_u16le(fc_reader_t *r, uint16_t *out);
fc_status_t fc_reader_read_u32le(fc_reader_t *r, uint32_t *out);
fc_status_t fc_reader_read_u16be(fc_reader_t *r, uint16_t *out);
fc_status_t fc_reader_read_u32be(fc_reader_t *r, uint32_t *out);
fc_status_t fc_reader_read_bytes(fc_reader_t *r, void *out, size_t len);
fc_status_t fc_reader_skip(fc_reader_t *r, size_t len);
fc_status_t fc_reader_peek_u8(const fc_reader_t *r, uint8_t *out);

#ifdef __cplusplus
}
#endif
