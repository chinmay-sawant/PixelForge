#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_audio.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_error.h"
#include "framecore/fc_wav.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        g_checks++;                                                                                \
        if (!(cond)) {                                                                             \
            g_failures++;                                                                          \
            printf("FAIL: %s (line %d)\n", (msg), __LINE__);                                       \
        }                                                                                          \
    } while (0)

static uint32_t load_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void patch_u16le(uint8_t *data, size_t off, uint16_t v)
{
    data[off] = (uint8_t)(v & 0xffu);
    data[off + 1u] = (uint8_t)((v >> 8) & 0xffu);
}

static void patch_u32le(uint8_t *data, size_t off, uint32_t v)
{
    data[off] = (uint8_t)(v & 0xffu);
    data[off + 1u] = (uint8_t)((v >> 8) & 0xffu);
    data[off + 2u] = (uint8_t)((v >> 16) & 0xffu);
    data[off + 3u] = (uint8_t)((v >> 24) & 0xffu);
}

static fc_status_t append_chunk(fc_buffer_t *body, const char id[4], const uint8_t *payload,
                                size_t len)
{
    fc_status_t st = fc_buffer_append(body, id, 4u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(body, (uint32_t)len);
    if (st != FC_OK) {
        return st;
    }
    if (len > 0u) {
        st = fc_buffer_append(body, payload, len);
        if (st != FC_OK) {
            return st;
        }
    }
    if ((len & 1u) != 0u) {
        st = fc_buffer_append_u8(body, 0u);
    }
    return st;
}

static fc_status_t append_fmt16(fc_buffer_t *body, uint16_t tag, uint16_t channels,
                                uint32_t sample_rate, uint32_t bits, uint16_t block_align)
{
    fc_buffer_t fmt;
    fc_status_t st = FC_OK;

    fc_buffer_init(&fmt);
    st = fc_buffer_append_u16le(&fmt, tag);
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, channels);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(&fmt, sample_rate);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(&fmt, sample_rate * (uint32_t)block_align);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, block_align);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, (uint16_t)bits);
    }
    if (st == FC_OK) {
        st = append_chunk(body, "fmt ", fmt.data, fmt.len);
    }
    fc_buffer_free(&fmt);
    return st;
}

static fc_status_t wrap_riff(const fc_buffer_t *body, fc_buffer_t *out)
{
    fc_status_t st = fc_buffer_append(out, "RIFF", 4u);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append_u32le(out, (uint32_t)body->len);
    if (st != FC_OK) {
        return st;
    }
    st = fc_buffer_append(out, "WAVE", 4u);
    if (st != FC_OK) {
        return st;
    }
    if (body->len > 0u) {
        st = fc_buffer_append(out, body->data, body->len);
    }
    return st;
}

static int audio_equal(const fc_audio_buffer_t *a, const fc_audio_buffer_t *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    if (a->sample_rate != b->sample_rate || a->channels != b->channels || a->frames != b->frames ||
        a->format != b->format || a->data_size != b->data_size) {
        return 0;
    }
    if (a->data_size > 0u) {
        if (a->data == NULL || b->data == NULL) {
            return 0;
        }
        if (memcmp(a->data, b->data, a->data_size) != 0) {
            return 0;
        }
    }
    return 1;
}

static void test_roundtrip_one(fc_audio_format_t format, uint32_t channels, uint32_t sample_rate,
                               uint64_t frames, const char *label)
{
    char msg[160];
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;
    fc_buffer_t encoded;
    fc_audio_info_t info;
    size_t expected_len = 0;

    fc_buffer_init(&encoded);
    snprintf(msg, sizeof(msg), "%s create", label);
    CHECK(fc_audio_create(sample_rate, channels, format, frames, &src) == FC_OK, msg);
    if (src == NULL) {
        fc_buffer_free(&encoded);
        return;
    }
    for (size_t i = 0; i < src->data_size; i++) {
        src->data[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
    }
    if (format == FC_AUDIO_FMT_S24 && src->data_size >= 3u) {
        /* -8388608 as packed little-endian 24-bit. */
        src->data[0] = 0x00u;
        src->data[1] = 0x00u;
        src->data[2] = 0x80u;
    }

    snprintf(msg, sizeof(msg), "%s encode", label);
    CHECK(fc_wav_encode(src, &encoded) == FC_OK, msg);
    expected_len = 44u + src->data_size + (src->data_size & 1u);
    snprintf(msg, sizeof(msg), "%s encoded length incl pad", label);
    CHECK(encoded.len == expected_len, msg);
    snprintf(msg, sizeof(msg), "%s RIFF size field", label);
    CHECK(encoded.len >= 8u && load_u32le(encoded.data + 4) == (uint32_t)(encoded.len - 8u), msg);
    if ((src->data_size & 1u) != 0u && encoded.len >= 1u) {
        snprintf(msg, sizeof(msg), "%s odd data pad byte is zero", label);
        CHECK(encoded.data[encoded.len - 1u] == 0u, msg);
    }

    snprintf(msg, sizeof(msg), "%s probe", label);
    CHECK(fc_wav_probe(encoded.data, encoded.len, &info, NULL) == FC_OK, msg);
    snprintf(msg, sizeof(msg), "%s probe fields", label);
    CHECK(info.sample_rate == sample_rate && info.channels == channels && info.frames == frames &&
              info.format == format && info.bits_per_sample == fc_audio_bits_per_sample(format) &&
              info.duration_seconds == (double)frames / (double)sample_rate,
          msg);

    snprintf(msg, sizeof(msg), "%s decode", label);
    CHECK(fc_wav_decode(encoded.data, encoded.len, &dec) == FC_OK, msg);
    snprintf(msg, sizeof(msg), "%s roundtrip exact", label);
    CHECK(audio_equal(src, dec), msg);

    fc_audio_destroy(dec);
    fc_buffer_free(&encoded);
    fc_audio_destroy(src);
}

static void test_roundtrips(void)
{
    /* Stereo, odd frame count, every supported format. Stereo totals are
       always even, so the pad byte is exercised by the mono cases below
       (U8: 5 bytes; S24: 5 frames * 3 = 15 bytes). */
    test_roundtrip_one(FC_AUDIO_FMT_U8, 2u, 48000u, 5u, "U8 stereo");
    test_roundtrip_one(FC_AUDIO_FMT_S16, 2u, 48000u, 5u, "S16 stereo");
    test_roundtrip_one(FC_AUDIO_FMT_S24, 2u, 48000u, 5u, "S24 stereo");
    test_roundtrip_one(FC_AUDIO_FMT_S32, 2u, 48000u, 5u, "S32 stereo");
    test_roundtrip_one(FC_AUDIO_FMT_F32, 2u, 48000u, 5u, "F32 stereo");
    test_roundtrip_one(FC_AUDIO_FMT_U8, 1u, 22050u, 5u, "U8 mono odd bytes");
    test_roundtrip_one(FC_AUDIO_FMT_S24, 1u, 44100u, 5u, "S24 mono odd bytes");
    test_roundtrip_one(FC_AUDIO_FMT_S16, 1u, 8000u, 1u, "S16 mono single frame");
}

static void test_handcrafted_minimal(void)
{
    /* Stereo S16 48000 Hz, 3 frames: (0,1000), (-1000,32767), (-32768,12345). */
    static const uint8_t payload[] = {0x00, 0x00, 0xE8, 0x03, 0x18, 0xFC,
                                      0xFF, 0x7F, 0x00, 0x80, 0x39, 0x30};
    fc_buffer_t body;
    fc_buffer_t wav;
    fc_audio_buffer_t *dec = NULL;
    fc_status_t st = FC_OK;

    fc_buffer_init(&body);
    fc_buffer_init(&wav);
    st = append_fmt16(&body, 1u, 2u, 48000u, 16u, 4u);
    if (st == FC_OK) {
        st = append_chunk(&body, "data", payload, sizeof(payload));
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, &wav);
    }
    CHECK(st == FC_OK, "manual S16 build");
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_OK, "manual S16 decode");
    CHECK(dec != NULL && dec->format == FC_AUDIO_FMT_S16 && dec->sample_rate == 48000u &&
              dec->channels == 2u && dec->frames == 3u && dec->data_size == sizeof(payload) &&
              dec->data != NULL && memcmp(dec->data, payload, sizeof(payload)) == 0,
          "manual S16 known samples");
    float sample = 0.0f;
    CHECK(dec != NULL && fc_audio_get_sample_f32(dec, 1u, 1u, &sample) == FC_OK &&
              fabsf(sample - (32767.0f / 32768.0f)) < 1e-6f,
          "manual S16 sample value 32767");
    fc_audio_destroy(dec);
    fc_buffer_free(&wav);
    fc_buffer_free(&body);

    /* Mono S24: -8388608 (00 00 80) and 8388607 (FF FF 7F), raw preserved. */
    static const uint8_t payload24[] = {0x00, 0x00, 0x80, 0xFF, 0xFF, 0x7F};
    fc_buffer_init(&body);
    fc_buffer_init(&wav);
    st = append_fmt16(&body, 1u, 1u, 8000u, 24u, 3u);
    if (st == FC_OK) {
        st = append_chunk(&body, "data", payload24, sizeof(payload24));
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, &wav);
    }
    CHECK(st == FC_OK, "manual S24 build");
    dec = NULL;
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_OK, "manual S24 decode");
    CHECK(dec != NULL && dec->format == FC_AUDIO_FMT_S24 && dec->frames == 2u &&
              dec->data != NULL && memcmp(dec->data, payload24, sizeof(payload24)) == 0,
          "manual S24 -8388608 raw bytes preserved");
    sample = 0.0f;
    CHECK(dec != NULL && fc_audio_get_sample_f32(dec, 0u, 0u, &sample) == FC_OK &&
              fabsf(sample - (-1.0f)) < 1e-6f,
          "manual S24 -8388608 decodes to -1");
    fc_audio_destroy(dec);
    fc_buffer_free(&wav);
    fc_buffer_free(&body);
}

static void test_junk_before_fmt(void)
{
    static const uint8_t junk[] = {9u, 8u, 7u, 6u, 5u};            /* odd size, pad follows */
    static const uint8_t payload[] = {0x01u, 0x00u, 0xFFu, 0x7Fu}; /* samples 1, 32767 */
    fc_buffer_t body;
    fc_buffer_t wav;
    fc_audio_buffer_t *dec = NULL;
    fc_status_t st = FC_OK;

    fc_buffer_init(&body);
    fc_buffer_init(&wav);
    st = append_chunk(&body, "JUNK", junk, sizeof(junk));
    if (st == FC_OK) {
        st = append_fmt16(&body, 1u, 2u, 44100u, 16u, 4u);
    }
    if (st == FC_OK) {
        st = append_chunk(&body, "data", payload, sizeof(payload));
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, &wav);
    }
    CHECK(st == FC_OK, "JUNK build");
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_OK, "JUNK before fmt decode");
    CHECK(dec != NULL && dec->sample_rate == 44100u && dec->frames == 1u && dec->data != NULL &&
              memcmp(dec->data, payload, sizeof(payload)) == 0,
          "JUNK before fmt samples");
    fc_audio_destroy(dec);
    fc_buffer_free(&wav);
    fc_buffer_free(&body);
}

static fc_status_t build_wav_with_list(const fc_buffer_t *list_payload, fc_buffer_t *wav)
{
    static const uint8_t frame[] = {128u};
    fc_buffer_t body;
    fc_status_t st = FC_OK;

    fc_buffer_init(&body);
    st = append_fmt16(&body, 1u, 1u, 8000u, 8u, 1u);
    if (st == FC_OK) {
        st = append_chunk(&body, "data", frame, sizeof(frame));
    }
    if (st == FC_OK) {
        st = append_chunk(&body, "LIST", list_payload->data, list_payload->len);
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, wav);
    }
    fc_buffer_free(&body);
    return st;
}

static void test_list_info_metadata(void)
{
    /* Title stops at the first NUL; bytes after it are not part of the string. */
    static const uint8_t inam[] = {'S', 'o', 'n', 'g', '\0', 'X', 'Y', 'Z'};
    fc_buffer_t list;
    fc_buffer_t wav;
    fc_audio_info_t info;
    fc_audio_metadata_t meta;
    fc_audio_buffer_t *dec = NULL;
    fc_status_t st = FC_OK;

    fc_buffer_init(&list);
    fc_buffer_init(&wav);
    st = fc_buffer_append(&list, "INFO", 4u);
    if (st == FC_OK) {
        st = append_chunk(&list, "INAM", inam, sizeof(inam));
    }
    if (st == FC_OK) {
        st = append_chunk(&list, "IART", (const uint8_t *)"The Artist", 10u);
    }
    if (st == FC_OK) {
        st = append_chunk(&list, "IPRD", (const uint8_t *)"Album Name", 10u);
    }
    if (st == FC_OK) {
        st = append_chunk(&list, "ICMT", (const uint8_t *)"A comment", 9u);
    }
    if (st == FC_OK) {
        st = append_chunk(&list, "IYEAR", (const uint8_t *)"2024", 4u);
    }
    if (st == FC_OK) {
        st = build_wav_with_list(&list, &wav);
    }
    CHECK(st == FC_OK, "LIST INFO build");

    memset(&meta, 0, sizeof(meta));
    CHECK(fc_wav_probe(wav.data, wav.len, &info, &meta) == FC_OK, "LIST INFO probe");
    CHECK(info.format == FC_AUDIO_FMT_U8 && info.channels == 1u && info.frames == 1u &&
              info.sample_rate == 8000u,
          "LIST INFO probe info");
    CHECK(strcmp(meta.title, "Song") == 0, "LIST INAM title null-trimmed");
    CHECK(strcmp(meta.artist, "The Artist") == 0, "LIST IART artist");
    CHECK(strcmp(meta.album, "Album Name") == 0, "LIST IPRD album");
    CHECK(strcmp(meta.comment, "A comment") == 0, "LIST ICMT comment");
    CHECK(meta.year == 2024u, "LIST IYEAR year");
    CHECK(fc_wav_probe(wav.data, wav.len, &info, NULL) == FC_OK, "LIST probe meta NULL");
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_OK && dec != NULL && dec->data != NULL &&
              dec->data[0] == 128u,
          "LIST after data decode still works");
    fc_audio_destroy(dec);
    fc_buffer_free(&wav);
    fc_buffer_free(&list);

    /* Over-long title is truncated to the 128-byte field (127 chars + NUL). */
    uint8_t long_title[200];
    memset(long_title, 'A', sizeof(long_title));
    fc_buffer_init(&list);
    fc_buffer_init(&wav);
    st = fc_buffer_append(&list, "INFO", 4u);
    if (st == FC_OK) {
        st = append_chunk(&list, "INAM", long_title, sizeof(long_title));
    }
    if (st == FC_OK) {
        st = build_wav_with_list(&list, &wav);
    }
    CHECK(st == FC_OK, "LIST long title build");
    memset(&meta, 0, sizeof(meta));
    CHECK(fc_wav_probe(wav.data, wav.len, &info, &meta) == FC_OK, "LIST long title probe");
    CHECK(strlen(meta.title) == 127u && meta.title[127] == '\0' && meta.title[0] == 'A' &&
              meta.title[126] == 'A',
          "LIST title truncated to field");
    fc_buffer_free(&wav);
    fc_buffer_free(&list);
}

static void test_extensible_float(void)
{
    /* Stereo F32 via WAVE_FORMAT_EXTENSIBLE, fmt chunk 40 bytes.
       Samples: 0.5, -0.25, 1.0, -1.0 as little-endian IEEE floats. */
    static const uint8_t payload[] = {0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x80, 0xBE,
                                      0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0xBF};
    static const uint8_t guid_tail[] = {0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
                                        0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
    fc_buffer_t body;
    fc_buffer_t wav;
    fc_buffer_t fmt;
    fc_audio_buffer_t *dec = NULL;
    fc_audio_info_t info;
    fc_status_t st = FC_OK;

    fc_buffer_init(&body);
    fc_buffer_init(&wav);
    fc_buffer_init(&fmt);
    st = fc_buffer_append_u16le(&fmt, 0xFFFEu);
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, 2u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(&fmt, 44100u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(&fmt, 44100u * 8u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, 8u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, 32u);
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, 22u); /* cbSize */
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u16le(&fmt, 32u); /* valid bits */
    }
    if (st == FC_OK) {
        st = fc_buffer_append_u32le(&fmt, 3u); /* channel mask */
    }
    if (st == FC_OK) {
        /* SubFormat GUID {00000003-0000-0010-8000-00AA00389B71}. */
        uint8_t guid[16];
        memset(guid, 0, sizeof(guid));
        guid[0] = 0x03u;
        memcpy(guid + 4, guid_tail, sizeof(guid_tail));
        st = fc_buffer_append(&fmt, guid, sizeof(guid));
    }
    CHECK(st == FC_OK && fmt.len == 40u, "extensible fmt is 40 bytes");
    if (st == FC_OK) {
        st = append_chunk(&body, "fmt ", fmt.data, fmt.len);
    }
    fc_buffer_free(&fmt);
    if (st == FC_OK) {
        st = append_chunk(&body, "data", payload, sizeof(payload));
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, &wav);
    }
    CHECK(st == FC_OK, "extensible float build");
    CHECK(fc_wav_probe(wav.data, wav.len, &info, NULL) == FC_OK, "extensible float probe");
    CHECK(info.format == FC_AUDIO_FMT_F32 && info.bits_per_sample == 32 && info.channels == 2u &&
              info.frames == 2u && info.sample_rate == 44100u,
          "extensible float probe fields");
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_OK, "extensible float decode");
    CHECK(dec != NULL && dec->format == FC_AUDIO_FMT_F32 && dec->data != NULL &&
              memcmp(dec->data, payload, sizeof(payload)) == 0,
          "extensible float samples exact");
    fc_audio_destroy(dec);
    fc_buffer_free(&wav);
    fc_buffer_free(&body);
}

static void test_rejects(void)
{
    /* Base material: our encoder takes fmt offsets asserted below. */
    fc_audio_buffer_t *src = NULL;
    fc_buffer_t base;
    fc_buffer_t copy;
    fc_audio_buffer_t *dec = NULL;
    fc_audio_info_t info;

    fc_buffer_init(&base);
    CHECK(fc_audio_create(48000u, 2u, FC_AUDIO_FMT_S16, 5u, &src) == FC_OK, "rejects create");
    if (src == NULL) {
        fc_buffer_free(&base);
        return;
    }
    for (size_t i = 0; i < src->data_size; i++) {
        src->data[i] = (uint8_t)(i + 1u);
    }
    CHECK(fc_wav_encode(src, &base) == FC_OK, "rejects base encode");
    /* Offsets: tag 20, byteRate 28, blockAlign 32. */

    /* Truncated: every shorter prefix must fail cleanly (full sweep in the
       external mutation run); checked here at representative cuts. */
    CHECK(fc_wav_decode(base.data, 0u, &dec) == FC_ERR_TRUNCATED && dec == NULL,
          "empty decode truncated");
    CHECK(fc_wav_decode(base.data, 5u, &dec) == FC_ERR_TRUNCATED, "short RIFF truncated");
    CHECK(fc_wav_decode(base.data, 20u, &dec) == FC_ERR_TRUNCATED, "mid-fmt truncated");
    CHECK(fc_wav_decode(base.data, base.len - 1u, &dec) == FC_ERR_TRUNCATED,
          "last data byte missing truncated");
    CHECK(fc_wav_probe(base.data, base.len - 1u, &info, NULL) == FC_ERR_TRUNCATED,
          "probe truncated");
    CHECK(fc_wav_probe(base.data, 10u, &info, NULL) == FC_ERR_TRUNCATED, "probe short header");

    fc_buffer_init(&copy);
    CHECK(fc_buffer_append(&copy, base.data, base.len) == FC_OK, "copy for patches");

    copy.data[0] = (uint8_t)'X';
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_ERR_INVALID_FORMAT,
          "garbage RIFF magic invalid format");
    CHECK(fc_wav_probe(copy.data, copy.len, &info, NULL) == FC_ERR_INVALID_FORMAT,
          "probe garbage magic");
    copy.data[0] = (uint8_t)'R';

    copy.data[8] = (uint8_t)'X';
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_ERR_INVALID_FORMAT, "bad WAVE form type");
    copy.data[8] = (uint8_t)'W';

    memcpy(copy.data, "RF64", 4u);
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_ERR_UNSUPPORTED, "RF64 unsupported");
    memcpy(copy.data, "RIFX", 4u);
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_ERR_UNSUPPORTED, "RIFX unsupported");
    memcpy(copy.data, "RIFF", 4u);

    patch_u16le(copy.data, 20u, 6u); /* A-law */
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_ERR_UNSUPPORTED, "a-law tag unsupported");
    CHECK(fc_wav_probe(copy.data, copy.len, &info, NULL) == FC_ERR_UNSUPPORTED,
          "probe a-law unsupported");
    patch_u16le(copy.data, 20u, 1u);

    patch_u16le(copy.data, 32u, 99u); /* blockAlign for stereo S16 must be 4 */
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_ERR_INVALID_FORMAT,
          "blockAlign mismatch invalid");
    patch_u16le(copy.data, 32u, 4u);

    /* byteRate is ignored by design. */
    patch_u32le(copy.data, 28u, 12345u);
    dec = NULL;
    CHECK(fc_wav_decode(copy.data, copy.len, &dec) == FC_OK && dec != NULL &&
              dec->data_size == src->data_size,
          "byteRate mismatch tolerated");
    fc_audio_destroy(dec);
    dec = NULL;
    patch_u32le(copy.data, 28u, 48000u * 4u);

    fc_buffer_free(&copy);
    fc_buffer_free(&base);
    fc_audio_destroy(src);

    /* data before fmt -> INVALID_FORMAT, for both probe and decode. */
    static const uint8_t payload[] = {0x01u, 0x00u, 0x02u, 0x00u};
    fc_buffer_t body;
    fc_buffer_t wav;

    fc_buffer_init(&body);
    fc_buffer_init(&wav);
    fc_status_t st = append_chunk(&body, "data", payload, sizeof(payload));
    if (st == FC_OK) {
        st = append_fmt16(&body, 1u, 1u, 8000u, 16u, 2u);
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, &wav);
    }
    CHECK(st == FC_OK, "fmt-after-data build");
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_ERR_INVALID_FORMAT && dec == NULL,
          "fmt after data rejected");
    CHECK(fc_wav_probe(wav.data, wav.len, &info, NULL) == FC_ERR_INVALID_FORMAT,
          "probe fmt after data rejected");
    fc_buffer_free(&wav);
    fc_buffer_free(&body);

    /* data size not a multiple of blockAlign -> INVALID_FORMAT. */
    fc_buffer_init(&body);
    fc_buffer_init(&wav);
    st = append_fmt16(&body, 1u, 1u, 8000u, 16u, 2u);
    if (st == FC_OK) {
        static const uint8_t odd_payload[] = {0x01u, 0x00u, 0x02u};
        st = append_chunk(&body, "data", odd_payload, sizeof(odd_payload));
    }
    if (st == FC_OK) {
        st = wrap_riff(&body, &wav);
    }
    CHECK(st == FC_OK, "odd data size build");
    CHECK(fc_wav_decode(wav.data, wav.len, &dec) == FC_ERR_INVALID_FORMAT,
          "data size not multiple of blockAlign");
    fc_buffer_free(&wav);
    fc_buffer_free(&body);

    /* NULL arguments. */
    CHECK(fc_wav_decode(NULL, 0u, &dec) == FC_ERR_TRUNCATED, "decode NULL data len 0");
    CHECK(fc_wav_decode(NULL, 4u, &dec) == FC_ERR_INVALID_ARG, "decode NULL data");
    CHECK(fc_wav_decode((const uint8_t *)"RIFF", 4u, NULL) == FC_ERR_INVALID_ARG,
          "decode NULL out");
    CHECK(fc_wav_probe(NULL, 4u, &info, NULL) == FC_ERR_INVALID_ARG, "probe NULL data");
    CHECK(fc_wav_probe((const uint8_t *)"RIFF", 4u, NULL, NULL) == FC_ERR_INVALID_ARG,
          "probe NULL out");
    CHECK(fc_wav_encode(NULL, &body) == FC_ERR_INVALID_ARG, "encode NULL buf");
    CHECK(fc_wav_encode_file(NULL, "/tmp/fc_test_wav.wav") == FC_ERR_INVALID_ARG,
          "encode_file NULL buf");
}

static void test_probe_no_alloc_and_unknown_format(void)
{
    fc_audio_buffer_t *src = NULL;
    fc_buffer_t encoded;
    fc_audio_info_t info;
    fc_mem_stats_t before;
    fc_mem_stats_t after;

    fc_buffer_init(&encoded);
    CHECK(fc_audio_create(44100u, 1u, FC_AUDIO_FMT_U8, 3u, &src) == FC_OK, "probe-alloc create");
    if (src == NULL) {
        fc_buffer_free(&encoded);
        return;
    }
    src->data[0] = 10u;
    src->data[1] = 128u;
    src->data[2] = 250u;
    CHECK(fc_wav_encode(src, &encoded) == FC_OK, "probe-alloc encode");

    memset(&before, 0, sizeof(before));
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&before);
    CHECK(fc_wav_probe(encoded.data, encoded.len, &info, NULL) == FC_OK, "probe-alloc probe");
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == before.live_allocations &&
              after.live_bytes == before.live_bytes,
          "probe allocates no audio buffer");

    /* A hand-made buffer with an unknown format cannot be encoded. */
    uint8_t raw[3] = {1u, 2u, 3u};
    fc_audio_buffer_t bogus;
    memset(&bogus, 0, sizeof(bogus));
    bogus.sample_rate = 8000u;
    bogus.channels = 1u;
    bogus.frames = 3u;
    bogus.format = FC_AUDIO_FMT_UNKNOWN;
    bogus.data = raw;
    bogus.data_size = sizeof(raw);
    fc_buffer_t out;
    fc_buffer_init(&out);
    CHECK(fc_wav_encode(&bogus, &out) == FC_ERR_INVALID_ARG, "encode unknown format rejected");
    CHECK(out.len == 0u, "encode unknown format writes nothing");
    fc_buffer_free(&out);

    fc_buffer_free(&encoded);
    fc_audio_destroy(src);
}

static void test_file_roundtrip(void)
{
    const char *path = "/tmp/fc_test_wav.wav";
    fc_audio_buffer_t *src = NULL;
    fc_audio_buffer_t *dec = NULL;

    CHECK(fc_audio_create(48000u, 2u, FC_AUDIO_FMT_S16, 5u, &src) == FC_OK, "file create");
    if (src == NULL) {
        return;
    }
    for (size_t i = 0; i < src->data_size; i++) {
        src->data[i] = (uint8_t)((i * 53u + 7u) & 0xffu);
    }
    CHECK(fc_wav_encode_file(src, path) == FC_OK, "encode_file");
    CHECK(fc_wav_decode_file(path, &dec) == FC_OK, "decode_file");
    CHECK(audio_equal(src, dec), "file roundtrip exact");
    fc_audio_destroy(dec);
    dec = NULL;
    CHECK(remove(path) == 0, "wav file removed");

    remove("/tmp/fc_test_wav_missing.wav");
    CHECK(fc_wav_decode_file("/tmp/fc_test_wav_missing.wav", &dec) == FC_ERR_NOT_FOUND &&
              dec == NULL,
          "missing file NOT_FOUND");
    CHECK(fc_wav_encode_file(src, "/tmp/fc_test_wav_no_such_dir/out.wav") == FC_ERR_IO,
          "encode_file bad directory IO");
    CHECK(fc_wav_decode_file(NULL, &dec) == FC_ERR_INVALID_ARG, "decode_file NULL path");
    CHECK(fc_wav_encode_file(src, NULL) == FC_ERR_INVALID_ARG, "encode_file NULL path");

    fc_audio_destroy(src);
}

int main(void)
{
    fc_mem_stats_t baseline;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    test_roundtrips();
    test_handcrafted_minimal();
    test_junk_before_fmt();
    test_list_info_metadata();
    test_extensible_float();
    test_rejects();
    test_probe_no_alloc_and_unknown_format();
    test_file_roundtrip();

    fc_mem_stats_t after;
    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    if (g_failures == 0) {
        printf("PASS (%d checks)\n", g_checks);
        return 0;
    }
    printf("FAIL (%d of %d checks failed)\n", g_failures, g_checks);
    return 1;
}
