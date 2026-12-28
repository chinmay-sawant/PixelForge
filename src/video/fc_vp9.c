#include "framecore/fc_vp9.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_video.h"
#include <stdint.h>

#include <string.h>

/* VP9 uncompressed-header probe (spec section 6.2).
   The uncompressed header is a plain MSB-first literal bit stream:
   fields are f(n) reads directly from the frame bytes, not bool-coded.
   The bool (range) decoder only starts at the compressed header,
   after header_size_in_bytes, and in each tile partition. Verified
   against a libvpx-vp9 keyframe: sync code 0x498342 at bit 8 and
   160x120 frame size. See docs/eval_vp9.md. */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bit_pos;
} fc_vp9_bit_reader_t;

static fc_status_t fc_vp9_read_bits(fc_vp9_bit_reader_t *br, uint32_t nbits, uint32_t *out)
{
    uint32_t value = 0;
    uint32_t i;
    if (nbits > 32u) {
        return FC_ERR_INVALID_ARG;
    }
    if (br->len > SIZE_MAX / 8u) {
        return FC_ERR_TRUNCATED; /* len * 8 would wrap on 32-bit size_t */
    }
    if (br->bit_pos > br->len * 8u || (size_t)nbits > br->len * 8u - br->bit_pos) {
        return FC_ERR_TRUNCATED;
    }
    for (i = 0; i < nbits; i++) {
        size_t pos = br->bit_pos + (size_t)i;
        uint32_t bit =
            (uint32_t)(((uint32_t)br->data[pos / 8u] >> (7u - (pos % 8u))) & 1u);
        value = (value << 1) | bit;
    }
    br->bit_pos += (size_t)nbits;
    *out = value;
    return FC_OK;
}

static fc_status_t fc_vp9_read_bit(fc_vp9_bit_reader_t *br, uint32_t *out)
{
    return fc_vp9_read_bits(br, 1u, out);
}

/* color_config() (spec 6.2.2): consumes the color fields; the probe
   does not report them (fc_video_stream_info_t has no slots for
   bit depth / color space / subsampling). CS_RGB is 7. */
static fc_status_t fc_vp9_skip_color_config(fc_vp9_bit_reader_t *br, uint32_t profile)
{
    fc_status_t st;
    uint32_t color_space;
    if (profile >= 2u) {
        uint32_t ten_or_twelve_bit;
        st = fc_vp9_read_bit(br, &ten_or_twelve_bit);
        if (st != FC_OK) {
            return st;
        }
    }
    st = fc_vp9_read_bits(br, 3u, &color_space);
    if (st != FC_OK) {
        return st;
    }
    if (color_space != 7u) {
        uint32_t color_range;
        st = fc_vp9_read_bit(br, &color_range);
        if (st != FC_OK) {
            return st;
        }
        if (profile == 1u || profile == 3u) {
            uint32_t subsampling[3];
            uint32_t i;
            for (i = 0; i < 3u; i++) { /* subsampling_x, subsampling_y, reserved_zero */
                st = fc_vp9_read_bit(br, &subsampling[i]);
                if (st != FC_OK) {
                    return st;
                }
            }
        }
    } else if (profile == 1u || profile == 3u) {
        uint32_t reserved_zero;
        st = fc_vp9_read_bit(br, &reserved_zero);
        if (st != FC_OK) {
            return st;
        }
    }
    return FC_OK;
}

/* frame_size() (spec 6.2.3): (width-1, height-1) as f(16) each.
   render_size() follows; the probe stops before it. */
static fc_status_t fc_vp9_read_frame_size(fc_vp9_bit_reader_t *br, uint32_t *width,
                                          uint32_t *height)
{
    fc_status_t st;
    uint32_t w;
    uint32_t h;
    st = fc_vp9_read_bits(br, 16u, &w);
    if (st != FC_OK) {
        return st;
    }
    st = fc_vp9_read_bits(br, 16u, &h);
    if (st != FC_OK) {
        return st;
    }
    *width = w + 1u;
    *height = h + 1u;
    return FC_OK;
}

static fc_status_t fc_vp9_read_sync_code(fc_vp9_bit_reader_t *br)
{
    fc_status_t st;
    uint32_t sync_code;
    st = fc_vp9_read_bits(br, 24u, &sync_code);
    if (st != FC_OK) {
        return st;
    }
    if (sync_code != 0x498342u) {
        return FC_ERR_INVALID_FORMAT;
    }
    return FC_OK;
}

fc_status_t fc_vp9_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out)
{
    fc_vp9_bit_reader_t br;
    fc_status_t st;
    uint32_t frame_marker;
    uint32_t profile_low_bit;
    uint32_t profile_high_bit;
    uint32_t profile;
    uint32_t show_existing_frame;
    uint32_t frame_type;
    uint32_t show_frame;
    uint32_t error_resilient_mode;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (len == 0u) {
        return FC_ERR_TRUNCATED;
    }
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out, 0, sizeof(*out));
    out->codec = FC_VIDEO_CODEC_VP9;
    out->duration_us = -1;

    br.data = data;
    br.len = len;
    br.bit_pos = 0;

    st = fc_vp9_read_bits(&br, 2u, &frame_marker);
    if (st != FC_OK) {
        return st;
    }
    if (frame_marker != 2u) {
        return FC_ERR_INVALID_FORMAT;
    }
    st = fc_vp9_read_bit(&br, &profile_low_bit);
    if (st != FC_OK) {
        return st;
    }
    st = fc_vp9_read_bit(&br, &profile_high_bit);
    if (st != FC_OK) {
        return st;
    }
    profile = (profile_high_bit << 1) | profile_low_bit;
    if (profile == 3u) {
        uint32_t reserved_zero;
        st = fc_vp9_read_bit(&br, &reserved_zero);
        if (st != FC_OK) {
            return st;
        }
        if (reserved_zero != 0u) {
            return FC_ERR_INVALID_FORMAT;
        }
    }
    st = fc_vp9_read_bit(&br, &show_existing_frame);
    if (st != FC_OK) {
        return st;
    }
    if (show_existing_frame != 0u) {
        uint32_t frame_to_show_map_idx;
        st = fc_vp9_read_bits(&br, 3u, &frame_to_show_map_idx);
        if (st != FC_OK) {
            return st;
        }
        /* Width/height belong to the referenced buffered frame and
           are not signalled here: leave them 0. */
        return FC_OK;
    }
    st = fc_vp9_read_bit(&br, &frame_type);
    if (st != FC_OK) {
        return st;
    }
    st = fc_vp9_read_bit(&br, &show_frame);
    if (st != FC_OK) {
        return st;
    }
    st = fc_vp9_read_bit(&br, &error_resilient_mode);
    if (st != FC_OK) {
        return st;
    }

    if (frame_type == 0u) { /* KEY_FRAME */
        st = fc_vp9_read_sync_code(&br);
        if (st != FC_OK) {
            return st;
        }
        st = fc_vp9_skip_color_config(&br, profile);
        if (st != FC_OK) {
            return st;
        }
        st = fc_vp9_read_frame_size(&br, &out->width, &out->height);
        if (st != FC_OK) {
            return st;
        }
        return FC_OK;
    }

    /* INTER_FRAME. A regular inter frame takes its size from a
       reference buffer (frame_size_with_refs), so width/height stay
       0; an intra-only inter frame carries its own frame_size(). */
    {
        uint32_t intra_only = 0u;
        if (show_frame == 0u) {
            st = fc_vp9_read_bit(&br, &intra_only);
            if (st != FC_OK) {
                return st;
            }
        }
        if (error_resilient_mode == 0u) {
            uint32_t reset_frame_context;
            st = fc_vp9_read_bits(&br, 2u, &reset_frame_context);
            if (st != FC_OK) {
                return st;
            }
        }
        if (intra_only != 0u) {
            uint32_t refresh_frame_flags;
            st = fc_vp9_read_sync_code(&br);
            if (st != FC_OK) {
                return st;
            }
            if (profile > 0u) {
                st = fc_vp9_skip_color_config(&br, profile);
                if (st != FC_OK) {
                    return st;
                }
            }
            st = fc_vp9_read_bits(&br, 8u, &refresh_frame_flags);
            if (st != FC_OK) {
                return st;
            }
            st = fc_vp9_read_frame_size(&br, &out->width, &out->height);
            if (st != FC_OK) {
                return st;
            }
        }
    }
    return FC_OK;
}

fc_status_t fc_vp9_decode_frame(const uint8_t *data, size_t len, fc_image_t **out)
{
    (void)len;
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (data == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    return FC_ERR_UNSUPPORTED;
}
