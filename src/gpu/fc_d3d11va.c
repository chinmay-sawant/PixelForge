#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fc_accel_internal.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"

/*
 * D3D11VA hardware H.264 decode (Windows, FC_GPU_ENABLED + _WIN32).
 *
 * This wave replaces the wave-5 probe (device creation only) with a
 * full single-access-unit decode path, compiled against the real
 * <d3d11.h>, <dxgi1_2.h> and <dxva.h> headers (verified present in
 * the mingw-w64 include tree on the development host; dxgi1_2.h is
 * present there, so the dxgi.h fallback is not needed):
 *
 *   1. Parse SPS/PPS/slice headers with the compact in-file parser
 *      below (field order/semantics mirror src/video/fc_h264.c).
 *      Supported subset: 8-bit 4:2:0 progressive (frame_mbs_only=1),
 *      I slices only (slice_type 2/7), no signalled scaling lists,
 *      num_slice_groups_minus1 == 0. Anything outside that subset,
 *      and every HRESULT failure below, returns FC_ERR_UNSUPPORTED:
 *      callers fall back to CPU decode. (*out then stays NULL.)
 *   2. D3D11CreateDevice (hardware, default adapter; no DXGI
 *      factory is needed for a decoder-only device), QueryInterface
 *      for ID3D11VideoDevice and ID3D11VideoContext.
 *   3. Select the DXVA2_ModeH264_VLD_NoFGT decoder-profile GUID by
 *      enumerating the device's profiles (the macro itself comes
 *      from <dxva2api.h>, included below; its value is GUID
 *      1b81be68-a0c7-11d3-b984-00c04f2e73c5, alias of
 *      DXVA2_ModeH264_E. mingw <d3d11.h> defines no
 *      D3D11_DECODER_PROFILE_H264* macro, checked by grep). Check
 *      the NV12 output format, pick decoder config 0,
 *      CreateVideoDecoder
 *      with coded dimensions and DXGI_FORMAT_NV12 output. The decoder
 *      texture array is sized clamp(max_num_ref_frames + 1, 2, 16),
 *      raised to ConfigMinRenderTargetBuffCount when the driver asks
 *      for more (D3D11_VIDEO_DECODER_DESC has no OutputArraySize
 *      field in mingw or MS SDK headers, so the texture ArraySize is
 *      where the count lives); CurrPic is array slice 0.
 *   4. Fill the DXVA decoder buffers. NOTE on names: mingw/MS SDK
 *      <d3d11.h> has no D3D11_VIDEO_DECODER_BUFFER_PICTURE_
 *      PARAMETERS_H264 / _QUANTIZATION_MATRIX_H264 /
 *      _SLICE_CONTROL structs; the driver expects the DXVA 1.0
 *      structures from <dxva.h>: DXVA_PicParams_H264,
 *      DXVA_Qmatrix_H264 and DXVA_Slice_H264_Long. Each buffer is
 *      obtained with GetDecoderBuffer, copied into, and released
 *      with ReleaseDecoderBuffer; SubmitDecoderBuffers then submits
 *      D3D11_VIDEO_DECODER_BUFFER_DESC entries (BufferType/DataSize/
 *      NumMBsInBuffer; BufferIndex/DataOffset/Width/Height/Stride
 *      stay zero per the D3D11_VIDEO_DECODER_BUFFER_DESC docs)
 *      between DecoderBeginFrame and DecoderEndFrame.
 *      The bitstream buffer holds, per slice, a 00 00 01 start code
 *      followed by the slice NAL (header byte included, emulation
 *      prevention bytes kept verbatim, as FFmpeg's DXVA2/D3D11VA
 *      code copies the NAL), padded so the total size is a
 *      multiple of 128 and BSNALunitDataLocation/
 *      SliceBytesInBuffer point at each slice's start code.
 *      BitOffsetToSliceData is the DXVA-spec RBSP-relative bit
 *      offset (emulation-prevention bytes before slice_data are
 *      excluded; the driver adds its own EP count K to locate the
 *      byte at BSNALunitDataLocation + (offset>>3) + 4 + K), and
 *      for CABAC it is rounded up past cabac_alignment_one_bit
 *      to a byte boundary (offset % 8 == 0) as the spec requires.
 *      This equals FFmpeg's dxva2_h264 fill_slice_long value
 *      get_bits_count(&sl->gb) - 8 (its bit reader counts the
 *      8-bit NAL header byte, ours starts after it); mingw
 *      <dxva.h> carries no comment defining the field, so this
 *      rests on the DXVA spec formula + FFmpeg behaviour and
 *      still needs a Windows runtime check (see the wave-9
 *      section of docs/GPU_D3D11VA.md).
 *      The QMatrix buffer carries the default lists in zig-zag
 *      scan order (DXVA spec section 5.2), permuted from the
 *      raster-order tables below that match fc_h264.c; see
 *      fc_d3d_fill_qmatrix.
 *   5. Readback: the decoder writes an NV12 texture-array slice.
 *      An ID3D11VideoProcessor (enumerator checked for NV12 input
 *      and B8G8R8A8 output; content desc uses coded input and
 *      display-cropped output dims, with the SPS VUI fixed frame
 *      rate when sane and 60/1 otherwise, equal in and out so the
 *      rate is always nonzero) blits that slice to a
 *      DXGI_FORMAT_B8G8R8A8_UNORM render-target texture sized to
 *      the displayed (cropped) dimensions, honouring SPS cropping
 *      via VideoProcessorSetStreamSourceRect. The BGRA texture is
 *      CopyResource'd to a staging texture, Map'd, and converted
 *      BGRA -> RGB24 (alpha dropped) into a new fc_image_t.
 *
 * Scope limits of this wave (all -> FC_ERR_UNSUPPORTED):
 *   - Stateless single-AU entry point: only I-slice AUs with a
 *     single picture are decoded, CurrPic is surface index 0 and
 *     every RefFrameList entry is 0xFF (unused). P/B/SP/SI slices
 *     are rejected; reference lists are therefore always empty.
 *   - Signalled SPS/PPS scaling lists (seq_scaling_matrix_present
 *     or pic_scaling_list_present) are rejected; when absent the
 *     H.264 spec's default intra/inter lists apply, so the QMatrix
 *     buffer is filled with those defaults (DXVA_Qmatrix_H264 has
 *     no present flags: the driver always consumes the lists).
 *   - Interlaced / MBAFF (frame_mbs_only=0), non-4:2:0 chroma and
 *     bit depths other than 8 are rejected (NV12 output only).
 *   - VUI full-range / colour fields are parsed and stored but the
 *     video-processor colour conversion is left at its default;
 *     applying them via VideoProcessorSetOutputColorSpace is a
 *     follow-up once runtime-verified on real hardware.
 *
 * Runtime status: COMPILE-VERIFIED ONLY (mingw-w64 cross-compile of
 * the _WIN32 branch). No Windows runner with a D3D11VA GPU was
 * available in this wave, so device creation, buffer submission and
 * readback are unverified at runtime; every failure path releases
 * all COM objects and returns FC_ERR_UNSUPPORTED.
 */

#if defined(FC_GPU_ENABLED) && defined(_WIN32)

#ifndef COBJMACROS
#define COBJMACROS 1
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
/* Emit the GUID definitions (IID_ID3D11VideoDevice/Context,
 * DXVA2_ModeH264_E, ...) in this TU instead of depending on
 * dxguid.lib/dxva2.lib import data symbols at link time. This is
 * the only TU that needs them, and static-archive consumers only
 * pull this object when they use the D3D11VA entry point. */
#ifndef INITGUID
#define INITGUID
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dxva.h>
#include <d3d9.h> /* before <dxva2api.h>: DXVA2 structs name D3DFORMAT/D3DPOOL */
#include <dxva2api.h>

#include "framecore/fc_alloc.h"

/* ------------------------------------------------------------------ */
/* Small bit reader over an RBSP copy (emulation prevention removed). */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bitpos;
} fc_d3d_br_t;

static int fc_d3d_br_bits(fc_d3d_br_t *br, int n, uint32_t *out)
{
    uint32_t value = 0u;
    int i;

    if (br == NULL || out == NULL || n < 0 || n > 32) {
        return 0;
    }
    *out = 0u;
    if (n == 0) {
        return 1;
    }
    if (br->bitpos > br->len * 8u || (size_t)n > br->len * 8u - br->bitpos) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        size_t byte_idx = br->bitpos >> 3;
        unsigned int bit_idx = 7u - (unsigned int)(br->bitpos & 7u);
        value = (value << 1) | (uint32_t)((br->data[byte_idx] >> bit_idx) & 1u);
        br->bitpos++;
    }
    *out = value;
    return 1;
}

static int fc_d3d_br_u1(fc_d3d_br_t *br, uint32_t *out)
{
    return fc_d3d_br_bits(br, 1, out);
}

static int fc_d3d_br_ue(fc_d3d_br_t *br, uint32_t *out)
{
    uint32_t leading = 0u;
    uint32_t bit = 0u;
    uint32_t suffix = 0u;
    uint64_t value = 0u;

    if (out == NULL) {
        return 0;
    }
    *out = 0u;
    for (;;) {
        if (!fc_d3d_br_u1(br, &bit)) {
            return 0;
        }
        if (bit != 0u) {
            break;
        }
        leading++;
        if (leading > 31u) {
            return 0;
        }
    }
    if (leading == 0u) {
        *out = 0u;
        return 1;
    }
    if (!fc_d3d_br_bits(br, (int)leading, &suffix)) {
        return 0;
    }
    value = ((1ull << leading) - 1ull) + (uint64_t)suffix;
    if (value > 0xffffffffull) {
        return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

static int fc_d3d_br_se(fc_d3d_br_t *br, int32_t *out)
{
    uint32_t code_num = 0u;

    if (out == NULL || !fc_d3d_br_ue(br, &code_num)) {
        return 0;
    }
    if (code_num > 2000000000u) {
        return 0;
    }
    if ((code_num & 1u) != 0u) {
        *out = (int32_t)((code_num + 1u) >> 1);
    } else {
        *out = -(int32_t)(code_num >> 1);
    }
    return 1;
}

/* Bits of real RBSP content (excluding rbsp_stop_one_bit and the
 * zero alignment bits after it); used for the PPS more_rbsp_data()
 * test, mirroring fc_rbsp_content_bits in fc_h264.c. */
static size_t fc_d3d_rbsp_content_bits(const uint8_t *data, size_t len)
{
    size_t trailing_zeros = 0u;
    size_t i = len;

    while (i > 0u) {
        uint8_t b = data[i - 1u];
        if (b != 0u) {
            while ((b & 1u) == 0u) {
                trailing_zeros++;
                b = (uint8_t)(b >> 1);
            }
            break;
        }
        trailing_zeros += 8u;
        i--;
    }
    if (trailing_zeros >= len * 8u) {
        return 0u;
    }
    return len * 8u - trailing_zeros - 1u;
}

/* Copy payload bytes (NAL header already skipped by the caller when
 * has_header) with emulation-prevention bytes (00 00 03) removed, for
 * parsing only. The bytes copied to the GPU bitstream buffer keep
 * emulation prevention intact. Caller frees with fc_mem_free. */
static uint8_t *fc_d3d_copy_rbsp(const uint8_t *raw, size_t raw_len, size_t *out_len)
{
    uint8_t *copy = NULL;
    size_t i;
    size_t w = 0u;

    if (raw == NULL || out_len == NULL) {
        return NULL;
    }
    *out_len = 0u;
    copy = (uint8_t *)fc_mem_alloc(NULL, raw_len == 0u ? 1u : raw_len);
    if (copy == NULL) {
        return NULL;
    }
    for (i = 0u; i < raw_len; i++) {
        if (i + 2u < raw_len && raw[i] == 0u && raw[i + 1u] == 0u && raw[i + 2u] == 3u) {
            copy[w] = 0u;
            w++;
            copy[w] = 0u;
            w++;
            i += 2u; /* loop step consumes the 0x03 */
        } else {
            copy[w] = raw[i];
            w++;
        }
    }
    *out_len = w;
    return copy;
}

/* ------------------------------------------------------------------ */
/* Parsed parameter sets and slice headers (value structs).           */
/* ------------------------------------------------------------------ */

#define FC_D3D_MAX_SPS 32
#define FC_D3D_MAX_PPS 256

typedef struct {
    int valid;
    int id;
    int profile_idc;
    int constraint_flags; /* bits 0..5 = constraint_set0..5 flags */
    int level_idc;
    int chroma_format_idc;
    int separate_colour_plane;
    int bit_depth_luma_minus8;
    int bit_depth_chroma_minus8;
    int transform_bypass; /* qpprime_y_zero_transform_bypass_flag */
    int scaling_present;
    int log2_max_frame_num_minus4;
    int pic_order_cnt_type;
    int log2_max_pic_order_cnt_lsb_minus4;
    int delta_pic_order_always_zero;
    int max_num_ref_frames;
    uint32_t mb_width;      /* macroblocks */
    uint32_t mb_height_map; /* map units (= frame rows here) */
    int frame_mbs_only;
    int mb_aff; /* parsed only to reject interlaced streams */
    int direct_8x8;
    uint32_t crop_left; /* pixels */
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint32_t display_width;
    uint32_t display_height;
    int full_range;   /* VUI capture: -1 unknown, 0 limited, 1 full */
    int video_format; /* VUI capture: -1 unknown */
    int colour_primaries;
    int transfer_characteristics;
    int matrix_coeffs;
    uint32_t timing_num_units_in_tick; /* VUI timing, 0 when absent */
    uint32_t timing_time_scale;
    int timing_fixed_frame_rate;
} fc_d3d_sps_t;

typedef struct {
    int valid;
    int id;
    int sps_id;
    int entropy_coding_mode; /* 0 CAVLC, 1 CABAC */
    int bottom_field_pic_order_present;
    int num_slice_groups_minus1;
    int num_ref_idx_l0_default_minus1;
    int num_ref_idx_l1_default_minus1;
    int weighted_pred;
    int weighted_bipred_idc;
    int pic_init_qp_minus26;
    int pic_init_qs_minus26;
    int chroma_qp_index_offset;
    int second_chroma_qp_index_offset;
    int deblocking_present;
    int constrained_intra_pred;
    int redundant_pic_cnt_present;
    int transform_8x8_mode;
    int scaling_present;
} fc_d3d_pps_t;

typedef struct {
    uint32_t first_mb;
    uint32_t slice_type_raw; /* H.264 slice_type syntax value 0..9 */
    uint32_t pps_id;
    uint32_t frame_num;
    uint32_t idr_pic_id;
    uint32_t poc_lsb;
    int32_t delta_poc_bottom;
    int32_t delta_poc0;
    int32_t delta_poc1;
    uint32_t redundant_pic_cnt;
    int32_t slice_qp_delta;
    int disable_deblocking_idc;
    int32_t slice_alpha_c0_offset_div2;
    int32_t slice_beta_offset_div2;
    int nal_type; /* 1 = non-IDR, 5 = IDR */
    int nal_ref_idc;
    int no_output_prior_pics;          /* dec_ref_pic_marking (IDR) */
    int long_term_reference_flag;      /* dec_ref_pic_marking (IDR) */
    int adaptive_mmco_flag;            /* dec_ref_pic_marking (non-IDR) */
    uint32_t bit_offset_to_slice_data; /* header bits consumed (RBSP) */
    const uint8_t *raw_payload;        /* slice bytes after NAL header */
    size_t raw_payload_len;
    uint8_t header_byte;
} fc_d3d_slice_t;

typedef struct {
    int type;
    int ref_idc;
    int has_header;
    uint8_t header_byte;
    const uint8_t *payload; /* after the header byte when has_header */
    size_t payload_len;
} fc_d3d_nal_t;

typedef struct {
    fc_d3d_nal_t *nals;
    size_t nal_count;
    size_t nal_cap;
    fc_d3d_sps_t sps_by_id[FC_D3D_MAX_SPS];
    fc_d3d_pps_t pps_by_id[FC_D3D_MAX_PPS];
    fc_d3d_slice_t *slices;
    size_t slice_count;
    size_t slice_cap;
} fc_d3d_parse_t;

static int fc_d3d_append_nal(fc_d3d_parse_t *parse, int type, int ref_idc, int has_header,
                             uint8_t header_byte, const uint8_t *payload, size_t payload_len)
{
    fc_d3d_nal_t *nal = NULL;

    if (parse == NULL || payload == NULL) {
        return 0;
    }
    if (parse->nal_count == parse->nal_cap) {
        size_t new_cap = parse->nal_cap == 0u ? 16u : parse->nal_cap * 2u;
        fc_d3d_nal_t *grown = NULL;
        if (parse->nal_cap != 0u && new_cap < parse->nal_cap) {
            return 0;
        }
        if (new_cap > (size_t)0xffffffffu / sizeof(*grown)) {
            return 0;
        }
        grown = (fc_d3d_nal_t *)fc_mem_realloc(NULL, parse->nals, new_cap * sizeof(*grown));
        if (grown == NULL) {
            return 0;
        }
        parse->nals = grown;
        parse->nal_cap = new_cap;
    }
    nal = &parse->nals[parse->nal_count];
    nal->type = type;
    nal->ref_idc = ref_idc;
    nal->has_header = has_header;
    nal->header_byte = header_byte;
    nal->payload = payload;
    nal->payload_len = payload_len;
    parse->nal_count++;
    return 1;
}

/* Annex B scan: appends every NAL in [data,len). Returns the number
 * appended (0 when no start code is found; the caller decides whether
 * that is an error). Trailing zero bytes before a start code are
 * trimmed: they are the leading zero of a 4-byte start code or
 * trailing_zero_8bits, never RBSP content (which ends in a non-zero
 * byte holding the rbsp stop bit). Emulation-prevented payload bytes
 * (00 00 03 xx) cannot fake a start code. */
static size_t fc_d3d_append_annexb(fc_d3d_parse_t *parse, const uint8_t *data, size_t len)
{
    size_t appended = 0u;
    size_t pos = 0u;
    size_t first = len;
    size_t i;

    if (parse == NULL || data == NULL || len < 3u) {
        return 0u;
    }
    for (i = 0u; i + 2u < len; i++) {
        if (data[i] == 0u && data[i + 1u] == 0u && data[i + 2u] == 1u) {
            first = i;
            break;
        }
    }
    if (first == len) {
        return 0u;
    }
    pos = first;
    while (pos + 2u < len) {
        size_t header_pos;
        size_t next = len;
        size_t end;
        size_t j;

        if (!(data[pos] == 0u && data[pos + 1u] == 0u && data[pos + 2u] == 1u)) {
            break;
        }
        header_pos = pos + 3u;
        if (header_pos >= len) {
            break;
        }
        for (j = header_pos + 1u; j + 2u < len; j++) {
            if (data[j] == 0u && data[j + 1u] == 0u && data[j + 2u] == 1u) {
                next = j;
                break;
            }
        }
        end = next;
        while (end > header_pos && data[end - 1u] == 0u) {
            end--;
        }
        if (end > header_pos + 1u) {
            uint8_t header = data[header_pos];
            if (!fc_d3d_append_nal(parse, (int)(header & 31u), (int)((header >> 5) & 3u), 1, header,
                                   data + header_pos + 1u, end - (header_pos + 1u))) {
                return appended;
            }
            appended++;
        } else if (end == header_pos + 1u) {
            /* Header byte only, no payload: nothing to parse or send. */
        }
        if (next == len) {
            break;
        }
        pos = next;
    }
    return appended;
}

static int fc_d3d_append_avcc(fc_d3d_parse_t *parse, const uint8_t *data, size_t len,
                              int length_size)
{
    size_t pos = 0u;

    if (parse == NULL || data == NULL ||
        (length_size != 1 && length_size != 2 && length_size != 4)) {
        return 0;
    }
    while (pos < len) {
        uint32_t nalu_len = 0u;
        uint8_t header = 0u;
        int i;

        if (len - pos < (size_t)length_size) {
            for (i = 0; pos + (size_t)i < len; i++) {
                if (data[pos + (size_t)i] != 0u) {
                    return 0;
                }
            }
            break;
        }
        for (i = 0; i < length_size; i++) {
            nalu_len = (nalu_len << 8) | (uint32_t)data[pos + (size_t)i];
        }
        pos += (size_t)length_size;
        if (nalu_len == 0u) {
            continue;
        }
        if ((size_t)nalu_len > len - pos) {
            return 0;
        }
        header = data[pos];
        if (!fc_d3d_append_nal(parse, (int)(header & 31u), (int)((header >> 5) & 3u), 1, header,
                               data + pos + 1u, (size_t)nalu_len - 1u)) {
            return 0;
        }
        pos += (size_t)nalu_len;
    }
    return 1;
}

/* avcC codec_private: appends its SPS/PPS entries. Returns 1 when a
 * well-formed avcC record was consumed (*length_size_out set), 0 when
 * cp is not an avcC record at all, -1 when it starts like avcC but is
 * truncated/malformed. Entries normally include the NAL header byte;
 * a missing header (first byte not matching the expected type) is
 * tolerated by treating the whole entry as payload. */
static int fc_d3d_append_avcc_params(fc_d3d_parse_t *parse, const uint8_t *cp, size_t cp_len,
                                     int *length_size_out)
{
    size_t pos;
    uint32_t num_sps;
    uint32_t num_pps;
    uint32_t i;
    int length_size;

    if (length_size_out != NULL) {
        *length_size_out = 0;
    }
    if (parse == NULL || cp == NULL || cp_len < 7u || cp[0] != 1u) {
        return 0;
    }
    length_size = (int)(cp[4] & 3u) + 1;
    if (length_size == 3) {
        return -1;
    }
    if (length_size_out != NULL) {
        *length_size_out = length_size;
    }
    num_sps = (uint32_t)(cp[5] & 31u);
    pos = 6u;
    if (num_sps == 0u) {
        return -1;
    }
    for (i = 0u; i < num_sps; i++) {
        uint32_t entry_len;
        const uint8_t *entry;
        int has_header;
        if (cp_len - pos < 2u) {
            return -1;
        }
        entry_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
        pos += 2u;
        if (entry_len == 0u || (size_t)entry_len > cp_len - pos) {
            return -1;
        }
        entry = cp + pos;
        has_header = (int)((entry[0] & 31u) == 7u && (entry[0] & 0xe0u) == 0x60u);
        if (!fc_d3d_append_nal(parse, 7, 3, has_header, has_header != 0 ? entry[0] : (uint8_t)0x67u,
                               entry + (has_header != 0 ? 1u : 0u),
                               (size_t)entry_len - (has_header != 0 ? 1u : 0u))) {
            return -1;
        }
        pos += (size_t)entry_len;
    }
    if (pos >= cp_len) {
        return -1;
    }
    num_pps = (uint32_t)cp[pos];
    pos++;
    for (i = 0u; i < num_pps; i++) {
        uint32_t entry_len;
        const uint8_t *entry;
        int has_header;
        if (cp_len - pos < 2u) {
            return -1;
        }
        entry_len = ((uint32_t)cp[pos] << 8) | (uint32_t)cp[pos + 1u];
        pos += 2u;
        if (entry_len == 0u || (size_t)entry_len > cp_len - pos) {
            return -1;
        }
        entry = cp + pos;
        has_header = (int)((entry[0] & 31u) == 8u && (entry[0] & 0xe0u) == 0x60u);
        if (!fc_d3d_append_nal(parse, 8, 3, has_header, has_header != 0 ? entry[0] : (uint8_t)0x68u,
                               entry + (has_header != 0 ? 1u : 0u),
                               (size_t)entry_len - (has_header != 0 ? 1u : 0u))) {
            return -1;
        }
        pos += (size_t)entry_len;
    }
    return 1;
}

static int fc_d3d_starts_with_start_code(const uint8_t *data, size_t len)
{
    if (data == NULL || len < 3u) {
        return 0;
    }
    if (data[0] == 0u && data[1] == 0u && data[2] == 1u) {
        return 1;
    }
    if (len >= 4u && data[0] == 0u && data[1] == 0u && data[2] == 0u && data[3] == 1u) {
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* SPS / PPS parsing (field order mirrors fc_h264.c).                 */
/* ------------------------------------------------------------------ */

#define FC_D3D_CHECK(expr)                                                                         \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            return 0;                                                                              \
        }                                                                                          \
    } while (0)

static int fc_d3d_parse_sps(const uint8_t *rbsp, size_t len, fc_d3d_sps_t *sps)
{
    fc_d3d_br_t br;
    uint32_t v = 0u;
    uint32_t sps_id = 0u;
    int half_profile = 0;
    int i;

    if (rbsp == NULL || len == 0u || sps == NULL) {
        return 0;
    }
    memset(sps, 0, sizeof(*sps));
    sps->chroma_format_idc = 1;
    sps->full_range = -1;
    sps->video_format = -1;
    sps->colour_primaries = -1;
    sps->transfer_characteristics = -1;
    sps->matrix_coeffs = -1;
    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    FC_D3D_CHECK(fc_d3d_br_bits(&br, 8, &v));
    sps->profile_idc = (int)v;
    for (i = 0; i < 6; i++) {
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
        if (v != 0u) {
            sps->constraint_flags |= (1 << i);
        }
    }
    FC_D3D_CHECK(fc_d3d_br_bits(&br, 2, &v)); /* reserved_zero_2bits */
    FC_D3D_CHECK(fc_d3d_br_bits(&br, 8, &v));
    sps->level_idc = (int)v;
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &sps_id));
    if (sps_id >= (uint32_t)FC_D3D_MAX_SPS) {
        return 0;
    }
    sps->id = (int)sps_id;

    switch (sps->profile_idc) {
    case 100:
    case 110:
    case 122:
    case 244:
    case 44:
    case 83:
    case 86:
    case 118:
    case 128:
    case 138:
    case 139:
    case 134:
    case 135:
    case 144:
        half_profile = 1;
        break;
    default:
        break;
    }
    if (half_profile) {
        uint32_t chroma = 0u;
        uint32_t depth = 0u;

        FC_D3D_CHECK(fc_d3d_br_ue(&br, &chroma));
        if (chroma > 3u) {
            return 0;
        }
        sps->chroma_format_idc = (int)chroma;
        if (chroma == 3u) {
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
            sps->separate_colour_plane = (int)v;
        }
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &depth));
        sps->bit_depth_luma_minus8 = (int)depth;
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &depth));
        sps->bit_depth_chroma_minus8 = (int)depth;
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
        sps->transform_bypass = (int)v;
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* seq_scaling_matrix_present_flag */
        if (v != 0u) {
            sps->scaling_present = 1;
            return 0; /* signalled scaling lists: unsupported this wave */
        }
    }

    /* NV12 output restricts us to 8-bit 4:2:0 non-separate planes. */
    if (sps->chroma_format_idc != 1 || sps->separate_colour_plane != 0 ||
        sps->bit_depth_luma_minus8 != 0 || sps->bit_depth_chroma_minus8 != 0) {
        return 0;
    }

    {
        uint32_t log2fn = 0u;
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &log2fn));
        if (log2fn > 12u) {
            return 0;
        }
        sps->log2_max_frame_num_minus4 = (int)log2fn;
    }

    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v));
    if (v > 2u) {
        return 0;
    }
    sps->pic_order_cnt_type = (int)v;
    if (sps->pic_order_cnt_type == 0) {
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &v));
        if (v > 12u) {
            return 0;
        }
        sps->log2_max_pic_order_cnt_lsb_minus4 = (int)v;
    } else if (sps->pic_order_cnt_type == 1) {
        uint32_t cycle_len = 0u;
        uint32_t ci;
        int32_t se = 0;

        FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
        sps->delta_pic_order_always_zero = (int)v;
        FC_D3D_CHECK(fc_d3d_br_se(&br, &se));
        FC_D3D_CHECK(fc_d3d_br_se(&br, &se));
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &cycle_len));
        if (cycle_len > 255u) {
            return 0;
        }
        for (ci = 0u; ci < cycle_len; ci++) {
            FC_D3D_CHECK(fc_d3d_br_se(&br, &se));
        }
    }

    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v)); /* max_num_ref_frames */
    if (v > 255u) {
        return 0;
    }
    sps->max_num_ref_frames = (int)v;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* gaps_in_frame_num_value_allowed_flag */
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v));
    if (v >= 16384u) {
        return 0;
    }
    sps->mb_width = v + 1u;
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v));
    if (v >= 16384u) {
        return 0;
    }
    sps->mb_height_map = v + 1u;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
    sps->frame_mbs_only = (int)v;
    if (sps->frame_mbs_only == 0) {
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* mb_adaptive_frame_field_flag */
        sps->mb_aff = (int)v;
        return 0; /* interlaced/MBAFF: unsupported this wave */
    }
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* direct_8x8_inference_flag */
    sps->direct_8x8 = (int)v;

    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* frame_cropping_flag */
    if (v != 0u) {
        uint32_t cl = 0u, cr = 0u, ct = 0u, cb = 0u;
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &cl));
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &cr));
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &ct));
        FC_D3D_CHECK(fc_d3d_br_ue(&br, &cb));
        /* 4:2:0 progressive-frame cropping units are 2 luma samples
         * per axis (CropUnitX = SubWidthC = 2, CropUnitY = 2), so the
         * stored values are already luma pixels -- the same convention
         * as crop_left et al. in fc_h264.c. Even offsets also keep the
         * VP blit source rect chroma-aligned for NV12. */
        if (cl > 16384u || cr > 16384u || ct > 16384u || cb > 16384u) {
            return 0;
        }
        sps->crop_left = cl * 2u;
        sps->crop_right = cr * 2u;
        sps->crop_top = ct * 2u;
        sps->crop_bottom = cb * 2u;
    }
    {
        uint64_t coded_w = (uint64_t)sps->mb_width * 16ull;
        uint64_t coded_h = (uint64_t)sps->mb_height_map * 16ull;
        uint64_t crop_x = (uint64_t)sps->crop_left + (uint64_t)sps->crop_right;
        uint64_t crop_y = (uint64_t)sps->crop_top + (uint64_t)sps->crop_bottom;
        if (crop_x >= coded_w || crop_y >= coded_h) {
            return 0;
        }
        sps->display_width = (uint32_t)(coded_w - crop_x);
        sps->display_height = (uint32_t)(coded_h - crop_y);
        if (fc_image_validate_dimensions(sps->display_width, sps->display_height) != FC_OK) {
            return 0;
        }
    }

    /* VUI: parse up to and including colour description / timing
     * fields we capture or skip (mirrors the fc_h264.c walk). */
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* vui_parameters_present_flag */
    if (v != 0u) {
        uint32_t flag = 0u;

        FC_D3D_CHECK(fc_d3d_br_u1(&br, &flag)); /* aspect_ratio_info_present_flag */
        if (flag != 0u) {
            uint32_t idc = 0u;
            FC_D3D_CHECK(fc_d3d_br_bits(&br, 8, &idc));
            if (idc == 255u) {
                FC_D3D_CHECK(fc_d3d_br_bits(&br, 16, &v));
                FC_D3D_CHECK(fc_d3d_br_bits(&br, 16, &v));
            }
        }
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &flag)); /* overscan_info_present_flag */
        if (flag != 0u) {
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
        }
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &flag)); /* video_signal_type_present_flag */
        if (flag != 0u) {
            FC_D3D_CHECK(fc_d3d_br_bits(&br, 3, &v)); /* video_format */
            sps->video_format = (int)v;
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* video_full_range_flag */
            sps->full_range = (int)v;
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &flag)); /* colour_description_present_flag */
            if (flag != 0u) {
                FC_D3D_CHECK(fc_d3d_br_bits(&br, 8, &v));
                sps->colour_primaries = (int)v;
                FC_D3D_CHECK(fc_d3d_br_bits(&br, 8, &v));
                sps->transfer_characteristics = (int)v;
                FC_D3D_CHECK(fc_d3d_br_bits(&br, 8, &v));
                sps->matrix_coeffs = (int)v;
            }
        }
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &flag)); /* chroma_loc_info_present_flag */
        if (flag != 0u) {
            FC_D3D_CHECK(fc_d3d_br_ue(&br, &v));
            FC_D3D_CHECK(fc_d3d_br_ue(&br, &v));
        }
        FC_D3D_CHECK(fc_d3d_br_u1(&br, &flag)); /* timing_info_present_flag */
        if (flag != 0u) {
            uint32_t num_units = 0u;
            uint32_t time_scale = 0u;
            uint32_t fixed = 0u;

            FC_D3D_CHECK(fc_d3d_br_bits(&br, 32, &num_units));
            FC_D3D_CHECK(fc_d3d_br_bits(&br, 32, &time_scale));
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &fixed));
            sps->timing_num_units_in_tick = num_units;
            sps->timing_time_scale = time_scale;
            sps->timing_fixed_frame_rate = (int)fixed;
        }
    }
    return 1;
}

static int fc_d3d_parse_pps(const uint8_t *rbsp, size_t len, const fc_d3d_parse_t *sets,
                            fc_d3d_pps_t *pps)
{
    fc_d3d_br_t br;
    uint32_t v = 0u;
    uint32_t pps_id = 0u;
    uint32_t sps_id = 0u;
    int32_t se = 0;
    const fc_d3d_sps_t *sps = NULL;

    if (rbsp == NULL || len == 0u || sets == NULL || pps == NULL) {
        return 0;
    }
    memset(pps, 0, sizeof(*pps));
    br.data = rbsp;
    br.len = len;
    br.bitpos = 0u;

    FC_D3D_CHECK(fc_d3d_br_ue(&br, &pps_id));
    if (pps_id >= (uint32_t)FC_D3D_MAX_PPS) {
        return 0;
    }
    pps->id = (int)pps_id;
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &sps_id));
    if (sps_id >= (uint32_t)FC_D3D_MAX_SPS || !sets->sps_by_id[sps_id].valid) {
        return 0;
    }
    pps->sps_id = (int)sps_id;
    sps = &sets->sps_by_id[sps_id];

    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v));
    pps->entropy_coding_mode = (int)v;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* bottom_field_pic_order_in_frame_present_flag */
    pps->bottom_field_pic_order_present = (int)v;
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v)); /* num_slice_groups_minus1 */
    pps->num_slice_groups_minus1 = (int)v;
    if (v != 0u) {
        return 0; /* FMO slice groups: unsupported */
    }
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v)); /* num_ref_idx_l0_default_active_minus1 */
    if (v > 31u) {
        return 0;
    }
    pps->num_ref_idx_l0_default_minus1 = (int)v;
    FC_D3D_CHECK(fc_d3d_br_ue(&br, &v)); /* num_ref_idx_l1_default_active_minus1 */
    if (v > 31u) {
        return 0;
    }
    pps->num_ref_idx_l1_default_minus1 = (int)v;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* weighted_pred_flag */
    pps->weighted_pred = (int)v;
    FC_D3D_CHECK(fc_d3d_br_bits(&br, 2, &v)); /* weighted_bipred_idc */
    pps->weighted_bipred_idc = (int)v;
    FC_D3D_CHECK(fc_d3d_br_se(&br, &se)); /* pic_init_qp_minus26 */
    if (se < -128 || se > 127) {
        return 0;
    }
    pps->pic_init_qp_minus26 = (int)se;
    FC_D3D_CHECK(fc_d3d_br_se(&br, &se)); /* pic_init_qs_minus26 */
    if (se < -128 || se > 127) {
        return 0;
    }
    pps->pic_init_qs_minus26 = (int)se;
    FC_D3D_CHECK(fc_d3d_br_se(&br, &se)); /* chroma_qp_index_offset */
    if (se < -12 || se > 12) {
        return 0;
    }
    pps->chroma_qp_index_offset = (int)se;
    pps->second_chroma_qp_index_offset = (int)se;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* deblocking_filter_control_present_flag */
    pps->deblocking_present = (int)v;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* constrained_intra_pred_flag */
    pps->constrained_intra_pred = (int)v;
    FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* redundant_pic_cnt_present_flag */
    pps->redundant_pic_cnt_present = (int)v;

    /* Optional trailing fields, present only when more_rbsp_data(). */
    {
        int no_more = 0;
        if ((sps->profile_idc == 66 || sps->profile_idc == 77 || sps->profile_idc == 88) &&
            (sps->constraint_flags & 7) != 0) {
            no_more = 1;
        }
        if (!no_more && fc_d3d_rbsp_content_bits(rbsp, len) > br.bitpos) {
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* transform_8x8_mode_flag */
            pps->transform_8x8_mode = (int)v;
            FC_D3D_CHECK(fc_d3d_br_u1(&br, &v)); /* pic_scaling_list_present_flag */
            if (v != 0u) {
                pps->scaling_present = 1;
                return 0; /* signalled scaling lists: unsupported */
            }
            FC_D3D_CHECK(fc_d3d_br_se(&br, &se)); /* second_chroma_qp_index_offset */
            if (se < -12 || se > 12) {
                return 0;
            }
            pps->second_chroma_qp_index_offset = (int)se;
        }
    }
    return 1;
}

#undef FC_D3D_CHECK

/* Slice header for I slices only (field order mirrors fc_h264.c).
 * For slice_type%5==2 there are no num_ref_idx overrides, no
 * ref-list reordering, no pred_weight_table and cabac_init_idc is
 * not present in the syntax (it is present only for CABAC
 * non-I/SI slices), so those DXVA fields take PPS defaults / 0.
 * Adaptive memory-management (MMCO) operations for non-IDR
 * reference slices are consumed so slice_qp_delta stays aligned,
 * but are not otherwise acted on: this stateless entry point keeps
 * no reference pictures between calls. */
static int fc_d3d_parse_slice(const fc_d3d_nal_t *nal, const fc_d3d_parse_t *sets,
                              fc_d3d_slice_t *slice)
{
    fc_d3d_br_t br;
    uint32_t first_mb = 0u;
    uint32_t slice_type = 0u;
    uint32_t pps_id = 0u;
    const fc_d3d_pps_t *pps = NULL;
    const fc_d3d_sps_t *sps = NULL;
    int32_t se = 0;
    uint8_t *rbsp = NULL;
    size_t rbsp_len = 0u;
    int ok = 0;

    if (nal == NULL || sets == NULL || slice == NULL) {
        return 0;
    }
    memset(slice, 0, sizeof(*slice));
    slice->nal_type = nal->type;
    slice->nal_ref_idc = nal->ref_idc;
    slice->header_byte = nal->has_header != 0 ? nal->header_byte : (uint8_t)0;
    slice->raw_payload = nal->payload;
    slice->raw_payload_len = nal->payload_len;

    rbsp = fc_d3d_copy_rbsp(nal->payload, nal->payload_len, &rbsp_len);
    if (rbsp == NULL) {
        return 0;
    }
    br.data = rbsp;
    br.len = rbsp_len;
    br.bitpos = 0u;

    do {
        uint32_t v = 0u;
        int nos;

        if (!fc_d3d_br_ue(&br, &first_mb)) {
            break;
        }
        if (!fc_d3d_br_ue(&br, &slice_type)) {
            break;
        }
        if (slice_type > 9u) {
            break;
        }
        nos = (int)(slice_type % 5u);
        if (nos != 2) {
            break; /* I slices only this wave (raw slice_type 2 or 7) */
        }
        slice->first_mb = first_mb;
        slice->slice_type_raw = slice_type;
        if (!fc_d3d_br_ue(&br, &pps_id)) {
            break;
        }
        if (pps_id >= (uint32_t)FC_D3D_MAX_PPS || !sets->pps_by_id[pps_id].valid) {
            break;
        }
        slice->pps_id = pps_id;
        pps = &sets->pps_by_id[pps_id];
        sps = &sets->sps_by_id[pps->sps_id];
        if (!sps->valid) {
            break;
        }
        if (!fc_d3d_br_bits(&br, sps->log2_max_frame_num_minus4 + 4, &slice->frame_num)) {
            break;
        }
        if (nal->type == 5) {
            if (!fc_d3d_br_ue(&br, &slice->idr_pic_id)) {
                break;
            }
        }
        if (sps->pic_order_cnt_type == 0) {
            if (!fc_d3d_br_bits(&br, sps->log2_max_pic_order_cnt_lsb_minus4 + 4, &slice->poc_lsb)) {
                break;
            }
            if (pps->bottom_field_pic_order_present != 0) {
                if (!fc_d3d_br_se(&br, &slice->delta_poc_bottom)) {
                    break;
                }
            }
        } else if (sps->pic_order_cnt_type == 1 && sps->delta_pic_order_always_zero == 0) {
            if (!fc_d3d_br_se(&br, &slice->delta_poc0)) {
                break;
            }
            if (pps->bottom_field_pic_order_present != 0) {
                if (!fc_d3d_br_se(&br, &slice->delta_poc1)) {
                    break;
                }
            }
        }
        if (pps->redundant_pic_cnt_present != 0) {
            if (!fc_d3d_br_ue(&br, &slice->redundant_pic_cnt)) {
                break;
            }
            if (slice->redundant_pic_cnt > 255u) {
                break;
            }
        }
        if (nal->ref_idc != 0) {
            if (nal->type == 5) {
                uint32_t flag = 0u;
                if (!fc_d3d_br_u1(&br, &flag)) {
                    break;
                }
                slice->no_output_prior_pics = (int)flag;
                if (!fc_d3d_br_u1(&br, &flag)) {
                    break;
                }
                slice->long_term_reference_flag = (int)flag;
            } else {
                uint32_t adaptive = 0u;
                if (!fc_d3d_br_u1(&br, &adaptive)) {
                    break;
                }
                slice->adaptive_mmco_flag = (int)adaptive;
                if (adaptive != 0u) {
                    int failed = 0;
                    int iter;
                    for (iter = 0; iter < 64 && !failed; iter++) {
                        uint32_t mmco = 0u;
                        if (!fc_d3d_br_ue(&br, &mmco)) {
                            failed = 1;
                            break;
                        }
                        if (mmco == 0u) {
                            break;
                        }
                        if (mmco > 6u) {
                            failed = 1;
                            break;
                        }
                        if (mmco == 1u || mmco == 3u) {
                            if (!fc_d3d_br_ue(&br, &v)) {
                                failed = 1;
                                break;
                            }
                        }
                        if (mmco == 2u || mmco == 3u) {
                            if (!fc_d3d_br_ue(&br, &v)) {
                                failed = 1;
                                break;
                            }
                        }
                        if (mmco >= 4u) {
                            if (!fc_d3d_br_ue(&br, &v)) {
                                failed = 1;
                                break;
                            }
                        }
                    }
                    if (failed) {
                        break;
                    }
                }
            }
        }
        if (!fc_d3d_br_se(&br, &se)) {
            break;
        }
        if (se < -128 || se > 127) {
            break;
        }
        {
            int qp = pps->pic_init_qp_minus26 + 26 + (int)se;
            if (qp < 0 || qp > 51) {
                break;
            }
        }
        slice->slice_qp_delta = se;
        slice->disable_deblocking_idc = 0;
        if (pps->deblocking_present != 0) {
            uint32_t idc = 0u;
            if (!fc_d3d_br_ue(&br, &idc)) {
                break;
            }
            if (idc > 2u) {
                break;
            }
            slice->disable_deblocking_idc = (int)idc;
            if (idc != 1u) {
                if (!fc_d3d_br_se(&br, &slice->slice_alpha_c0_offset_div2)) {
                    break;
                }
                if (!fc_d3d_br_se(&br, &slice->slice_beta_offset_div2)) {
                    break;
                }
                if (slice->slice_alpha_c0_offset_div2 < -6 ||
                    slice->slice_alpha_c0_offset_div2 > 6 || slice->slice_beta_offset_div2 < -6 ||
                    slice->slice_beta_offset_div2 > 6) {
                    break;
                }
            }
        }
        if (pps->entropy_coding_mode != 0) {
            /* CABAC: slice_data() repeats cabac_alignment_one_bit
             * while not byte-aligned, so the header pads up to the
             * next byte boundary (zero alignment bits when it already
             * ends on one). DXVA requires BitOffsetToSliceData % 8 == 0
             * in this case (mirrors the byte-align step in fc_h264.c
             * and FFmpeg's align_get_bits before CABAC init). */
            br.bitpos = (br.bitpos + 7u) & ~(size_t)7u;
            if (br.bitpos > rbsp_len * 8u) {
                break;
            }
        }
        if (br.bitpos > 0xffffffffull) {
            break;
        }
        /* RBSP-relative offset from the first slice_header bit to the
         * first slice_data bit, emulation-prevention bytes before
         * slice_data excluded (this reader runs on the EP-stripped
         * copy). That is the DXVA definition of the field. */
        slice->bit_offset_to_slice_data = (uint32_t)br.bitpos;
        ok = 1;
    } while (0);

    fc_mem_free(NULL, rbsp);
    return ok;
}

static int fc_d3d_append_slice(fc_d3d_parse_t *parse, const fc_d3d_slice_t *slice)
{
    if (parse->slice_count == parse->slice_cap) {
        size_t new_cap = parse->slice_cap == 0u ? 8u : parse->slice_cap * 2u;
        fc_d3d_slice_t *grown = NULL;
        if (parse->slice_cap != 0u && new_cap < parse->slice_cap) {
            return 0;
        }
        if (new_cap > (size_t)0xffffffffu / sizeof(*grown)) {
            return 0;
        }
        grown = (fc_d3d_slice_t *)fc_mem_realloc(NULL, parse->slices, new_cap * sizeof(*grown));
        if (grown == NULL) {
            return 0;
        }
        parse->slices = grown;
        parse->slice_cap = new_cap;
    }
    parse->slices[parse->slice_count] = *slice;
    parse->slice_count++;
    return 1;
}

static void fc_d3d_parse_free(fc_d3d_parse_t *parse)
{
    if (parse == NULL) {
        return;
    }
    fc_mem_free(NULL, parse->nals);
    fc_mem_free(NULL, parse->slices);
    parse->nals = NULL;
    parse->slices = NULL;
    parse->nal_count = 0u;
    parse->nal_cap = 0u;
    parse->slice_count = 0u;
    parse->slice_cap = 0u;
}

/* Build the NAL list, then SPS (pass 1), PPS (pass 2) and slice
 * headers (pass 3). Every failure is a plain 0 here; the caller maps
 * it to FC_ERR_UNSUPPORTED (fallback contract). */
static int fc_d3d_parse_stream(fc_d3d_parse_t *parse, const uint8_t *data, size_t len,
                               const uint8_t *codec_private, size_t cp_len)
{
    int avcc_length_size = 4;
    int avcc_params = 0;
    size_t data_nals_before = 0u;
    size_t i;

    if (parse == NULL || data == NULL || len == 0u) {
        return 0;
    }
    memset(parse, 0, sizeof(*parse));

    if (codec_private != NULL && cp_len >= 1u && codec_private[0] == 1u) {
        avcc_params = fc_d3d_append_avcc_params(parse, codec_private, cp_len, &avcc_length_size);
        if (avcc_params < 0) {
            return 0;
        }
    } else if (codec_private != NULL && cp_len > 0u) {
        /* codec_private may be an Annex B parameter-set stream. */
        (void)fc_d3d_append_annexb(parse, codec_private, cp_len);
    }

    data_nals_before = parse->nal_count;
    if (fc_d3d_starts_with_start_code(data, len)) {
        if (fc_d3d_append_annexb(parse, data, len) == 0u) {
            return 0;
        }
    } else if (avcc_params > 0) {
        if (!fc_d3d_append_avcc(parse, data, len, avcc_length_size)) {
            return 0;
        }
        if (parse->nal_count == data_nals_before) {
            if (fc_d3d_append_annexb(parse, data, len) == 0u) {
                return 0;
            }
        }
    } else {
        if (fc_d3d_append_annexb(parse, data, len) == 0u) {
            if (!fc_d3d_append_avcc(parse, data, len, 4)) {
                return 0;
            }
        }
    }

    for (i = 0u; i < parse->nal_count; i++) {
        const fc_d3d_nal_t *nal = &parse->nals[i];
        fc_d3d_sps_t sps;
        uint8_t *rbsp = NULL;
        size_t rbsp_len = 0u;

        if (nal->type != 7) {
            continue;
        }
        rbsp = fc_d3d_copy_rbsp(nal->payload, nal->payload_len, &rbsp_len);
        if (rbsp == NULL || !fc_d3d_parse_sps(rbsp, rbsp_len, &sps)) {
            fc_mem_free(NULL, rbsp);
            return 0;
        }
        fc_mem_free(NULL, rbsp);
        sps.valid = 1;
        parse->sps_by_id[sps.id] = sps;
    }
    for (i = 0u; i < parse->nal_count; i++) {
        const fc_d3d_nal_t *nal = &parse->nals[i];
        fc_d3d_pps_t pps;
        uint8_t *rbsp = NULL;
        size_t rbsp_len = 0u;

        if (nal->type != 8) {
            continue;
        }
        rbsp = fc_d3d_copy_rbsp(nal->payload, nal->payload_len, &rbsp_len);
        if (rbsp == NULL || !fc_d3d_parse_pps(rbsp, rbsp_len, parse, &pps)) {
            fc_mem_free(NULL, rbsp);
            return 0;
        }
        fc_mem_free(NULL, rbsp);
        pps.valid = 1;
        parse->pps_by_id[pps.id] = pps;
    }
    for (i = 0u; i < parse->nal_count; i++) {
        const fc_d3d_nal_t *nal = &parse->nals[i];
        fc_d3d_slice_t slice;

        if (nal->type == 1 || nal->type == 5) {
            if (!fc_d3d_parse_slice(nal, parse, &slice)) {
                return 0;
            }
            if (!fc_d3d_append_slice(parse, &slice)) {
                return 0;
            }
        } else if (nal->type == 2 || nal->type == 3 || nal->type == 4) {
            return 0; /* partitioned / coded slice extensions */
        }
    }
    if (parse->slice_count == 0u) {
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* DXVA buffer filling.                                               */
/* ------------------------------------------------------------------ */

/* Profile GUID: DXVA2_ModeH264_VLD_NoFGT from <dxva2api.h> (macro
 * for DXVA2_ModeH264_E, 1b81be68-a0c7-11d3-b984-00c04f2e73c5 in both
 * mingw-w64 dxva2api.h lines 105-106 and the MS SDK header).
 * Wave 9 replaced the hand-transcribed GUID that lived here with
 * the header macro, eliminating transcription risk; the profile is
 * still additionally verified by enumerating the device's decoder
 * profiles, so an unsupported profile fails cleanly. */

/* H.264 default scaling lists (intra/inter) in raster (row-major)
 * order, same values as the CPU decoder's fc_h264_default_scaling4/8
 * tables in fc_h264.c (verified identical entry by entry). These are
 * the internal layout fc_h264.c dequantises with; the DXVA buffer
 * below permutes them (see fc_d3d_fill_qmatrix). */
static const uint8_t fc_d3d_scaling4_intra[16] = {6,  13, 20, 28, 13, 20, 28, 32,
                                                  20, 28, 32, 37, 28, 32, 37, 42};
static const uint8_t fc_d3d_scaling4_inter[16] = {10, 14, 20, 24, 14, 20, 24, 27,
                                                  20, 24, 27, 30, 24, 27, 30, 34};
static const uint8_t fc_d3d_scaling8_intra[64] = {
    6,  10, 13, 16, 18, 23, 25, 27, 10, 11, 16, 18, 23, 25, 27, 29, 13, 16, 18, 23, 25, 27,
    29, 31, 16, 18, 23, 25, 27, 29, 31, 33, 18, 23, 25, 27, 29, 31, 33, 36, 23, 25, 27, 29,
    31, 33, 36, 38, 25, 27, 29, 31, 33, 36, 38, 40, 27, 29, 31, 33, 36, 38, 40, 42};
static const uint8_t fc_d3d_scaling8_inter[64] = {
    9,  13, 15, 17, 19, 21, 22, 24, 13, 13, 17, 19, 21, 22, 24, 25, 15, 17, 19, 21, 22, 24,
    25, 27, 17, 19, 21, 22, 24, 25, 27, 28, 19, 21, 22, 24, 25, 27, 28, 30, 21, 22, 24, 25,
    27, 28, 30, 32, 22, 24, 25, 27, 28, 30, 32, 33, 24, 25, 27, 28, 30, 32, 33, 35};

/* Raster index (row*width+col) of each position in zig-zag scan
 * order. The 4x4 table is fc_h264_zigzag_scan (H.264 Table 8-13
 * frame scan); the 8x8 table is the Table 8-14 frame zig-zag scan,
 * the same table FFmpeg uses as ff_zigzag_direct and RetroArch as
 * dxva_h264_zigzag8. */
static const uint8_t fc_d3d_zigzag4[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
static const uint8_t fc_d3d_zigzag8[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

/* DXVA spec section 5.2: each list in DXVA_Qmatrix_H264 is ordered
 * in zig-zag scan order (the Tables 7-3/7-4 coding order, before the
 * inverse scanning of H.264 8.5.5/8.5.6), and the host fills in the
 * default lists when the bitstream signals none -- this struct has
 * no present flags, so the driver always consumes what is sent.
 * FFmpeg's ff_dxva2_h264_fill_scaling_lists makes the same raster ->
 * zig-zag permutation (paired with Reserved16Bits == 3) from its
 * raster-ordered internal tables; permuting fc_d3d_scaling4/8_intra/
 * inter here reproduces the Tables 7-3/7-4 sequences exactly.
 * Slot order is H.264 Table 7-2 order, as in FFmpeg's direct
 * scaling_matrix4[i] -> bScalingLists4x4[i] copy: 4x4 slots 0..2 are
 * the intra lists (Y, Cb, Cr) and 3..5 the inter lists; the 8x8
 * slots are [0] intra Y and [1] inter Y only (8x8 chroma lists exist
 * only for 4:4:4, which this backend rejects). */
static void fc_d3d_fill_qmatrix(DXVA_Qmatrix_H264 *qm)
{
    int i;
    int j;

    memset(qm, 0, sizeof(*qm));
    for (i = 0; i < 6; i++) {
        const uint8_t *src = i < 3 ? fc_d3d_scaling4_intra : fc_d3d_scaling4_inter;
        for (j = 0; j < 16; j++) {
            qm->bScalingLists4x4[i][j] = src[fc_d3d_zigzag4[j]];
        }
    }
    for (j = 0; j < 64; j++) {
        qm->bScalingLists8x8[0][j] = fc_d3d_scaling8_intra[fc_d3d_zigzag8[j]];
        qm->bScalingLists8x8[1][j] = fc_d3d_scaling8_inter[fc_d3d_zigzag8[j]];
    }
}

static void fc_d3d_fill_pic_params(DXVA_PicParams_H264 *pp, const fc_d3d_sps_t *sps,
                                   const fc_d3d_pps_t *pps, const fc_d3d_slice_t *first_slice)
{
    int i;
    int poc_top = 0;
    int poc_bottom = 0;
    uint32_t w_bits = 0u;

    memset(pp, 0, sizeof(*pp));
    pp->wFrameWidthInMbsMinus1 = (USHORT)(sps->mb_width - 1u);
    pp->wFrameHeightInMbsMinus1 = (USHORT)(sps->mb_height_map - 1u);
    /* CurrPic: surface index 0, AssociatedFlag 0 (frame picture). */
    pp->CurrPic.bPicEntry = 0u;
    pp->num_ref_frames = (UCHAR)sps->max_num_ref_frames;

    /* wBitFields union bit order per mingw <dxva.h> (bit 0 first, as
     * FFmpeg packs it): 0 field_pic_flag, 1 MbaffFrameFlag,
     * 2 residual_colour_transform_flag, 3 sp_for_switch_flag,
     * 4-5 chroma_format_idc, 6 RefPicFlag, 7 constrained_intra_pred,
     * 8 weighted_pred_flag, 9-10 weighted_bipred_idc,
     * 11 MbsConsecutiveFlag, 12 frame_mbs_only_flag,
     * 13 transform_8x8_mode_flag, 14 MinLumaBipredSize8x8Flag,
     * 15 IntraPicFlag. Bits 0, 1 and 3 stay 0 here by construction
     * (frame pictures only, MBAFF/interlace rejected in the SPS
     * parser, I slices only so never SP-for-switch). Manual shifts
     * rather than the named bitfields: mingw names the union members
     * via DUMMYUNIONNAME/DUMMYSTRUCTNAME, and every Windows target is
     * little-endian, so LSB-first packing matches the header. */
    w_bits |= (uint32_t)((sps->transform_bypass & 1) << 2);  /* residual_colour_transform */
    w_bits |= (uint32_t)((sps->chroma_format_idc & 3) << 4); /* chroma_format_idc */
    w_bits |= (uint32_t)(((first_slice->nal_ref_idc != 0) ? 1 : 0) << 6); /* RefPicFlag */
    w_bits |= (uint32_t)((pps->constrained_intra_pred & 1) << 7);
    w_bits |= (uint32_t)((pps->weighted_pred & 1) << 8);
    w_bits |= (uint32_t)((pps->weighted_bipred_idc & 3) << 9);
    w_bits |= (uint32_t)(1u << 11); /* MbsConsecutiveFlag */
    w_bits |= (uint32_t)((sps->frame_mbs_only & 1) << 12);
    w_bits |= (uint32_t)((pps->transform_8x8_mode & 1) << 13);
    w_bits |= (uint32_t)(((sps->level_idc >= 31) ? 1 : 0) << 14); /* MinLumaBipredSize8x8 */
    w_bits |= (uint32_t)(1u << 15);                               /* IntraPicFlag (I slices only) */
    pp->wBitFields = (USHORT)w_bits;

    pp->bit_depth_luma_minus8 = (UCHAR)sps->bit_depth_luma_minus8;
    pp->bit_depth_chroma_minus8 = (UCHAR)sps->bit_depth_chroma_minus8;
    /* Not a generic reserved field: the DXVA H.264 spec enumerates
     * 0..3 for Reserved16Bits (values assigned before successive
     * 2007/2009 spec revisions) and says software decoders should
     * set 3 as soon as feasible; 3 is the value paired with the
     * zig-zag QMatrix ordering in fc_d3d_fill_qmatrix. Driver-specific
     * exceptions FFmpeg detects (0 for old zig-zag-workaround drivers,
     * 0x34c for Intel ClearVideo) are not detected here. */
    pp->Reserved16Bits = 3u;
    pp->StatusReportFeedbackNumber = 1u;

    /* Stateless single-frame decode: no reference surfaces. 0xFF is
     * the DXVA "entry not used" marker (the -1 sentinel). */
    for (i = 0; i < 16; i++) {
        pp->RefFrameList[i].bPicEntry = 0xffu;
    }

    if (sps->pic_order_cnt_type == 0) {
        poc_top = (int)first_slice->poc_lsb;
        poc_bottom = poc_top + (int)first_slice->delta_poc_bottom;
    } else if (sps->pic_order_cnt_type == 1) {
        poc_top = (int)first_slice->delta_poc0;
        poc_bottom = poc_top + (int)first_slice->delta_poc1;
    } else {
        poc_top = (int)(2u * first_slice->frame_num);
        poc_bottom = poc_top;
    }
    pp->CurrFieldOrderCnt[0] = poc_top;
    pp->CurrFieldOrderCnt[1] = poc_bottom;

    pp->pic_init_qs_minus26 = (CHAR)pps->pic_init_qs_minus26;
    pp->chroma_qp_index_offset = (CHAR)pps->chroma_qp_index_offset;
    pp->second_chroma_qp_index_offset = (CHAR)pps->second_chroma_qp_index_offset;
    /* 1 = the remainder of this struct is present and valid (we
     * submit the full sizeof(*pp)); with 0 the driver would ignore
     * every field after this one, which are the off-host-parse
     * copies of the SPS/PPS/slice values filled below. */
    pp->ContinuationFlag = 1u;
    pp->pic_init_qp_minus26 = (CHAR)pps->pic_init_qp_minus26;
    pp->num_ref_idx_l0_active_minus1 = (UCHAR)pps->num_ref_idx_l0_default_minus1;
    pp->num_ref_idx_l1_active_minus1 = (UCHAR)pps->num_ref_idx_l1_default_minus1;
    pp->Reserved8BitsA = 0u;

    /* FieldOrderCntList[]/FrameNumList[] stay at the memset zero:
     * every RefFrameList entry above is the 0xFF unused sentinel,
     * so there are no reference POCs/frame numbers to report (the
     * same zeroing FFmpeg applies to unused RefFrameList slots). */
    pp->UsedForReferenceFlags = 0u;
    pp->NonExistingFrameFlags = 0u;
    pp->frame_num = (USHORT)first_slice->frame_num;
    pp->log2_max_frame_num_minus4 = (UCHAR)sps->log2_max_frame_num_minus4;
    pp->pic_order_cnt_type = (UCHAR)sps->pic_order_cnt_type;
    pp->log2_max_pic_order_cnt_lsb_minus4 =
        (UCHAR)(sps->pic_order_cnt_type == 0 ? sps->log2_max_pic_order_cnt_lsb_minus4 : 0);
    pp->delta_pic_order_always_zero_flag =
        (UCHAR)(sps->pic_order_cnt_type == 1 ? sps->delta_pic_order_always_zero : 0);
    pp->direct_8x8_inference_flag = (UCHAR)sps->direct_8x8;
    pp->entropy_coding_mode_flag = (UCHAR)pps->entropy_coding_mode;
    pp->pic_order_present_flag = (UCHAR)pps->bottom_field_pic_order_present;
    pp->num_slice_groups_minus1 = (UCHAR)pps->num_slice_groups_minus1;
    pp->slice_group_map_type = 0u;
    pp->deblocking_filter_control_present_flag = (UCHAR)pps->deblocking_present;
    pp->redundant_pic_cnt_present_flag = (UCHAR)pps->redundant_pic_cnt_present;
    pp->Reserved8BitsB = 0u;
    /* num_slice_groups_minus1 == 0 is enforced by the PPS parser, so
     * slice_group_map_type/change_rate and SliceGroupMap[] (memset
     * zero) are never consulted. */
    pp->slice_group_change_rate_minus1 = 0u;
}

/* ------------------------------------------------------------------ */
/* COM helpers.                                                       */
/* ------------------------------------------------------------------ */

/* IUnknown::Release (vtable slot 2) for any COM object. NULL-safe. */
static void fc_d3d_release(void *object)
{
    typedef ULONG(STDMETHODCALLTYPE * fc_d3d_release_fn)(void *);
    const void *const *vtable = NULL;
    void *raw_slot = NULL;
    fc_d3d_release_fn release = NULL;

    if (object == NULL) {
        return;
    }
    memcpy(&vtable, object, sizeof(vtable));
    if (vtable == NULL) {
        return;
    }
    memcpy(&raw_slot, &vtable[2], sizeof(raw_slot));
    memcpy(&release, &raw_slot,
           sizeof(release) < sizeof(raw_slot) ? sizeof(release) : sizeof(raw_slot));
    if (release != NULL) {
        (void)release(object);
    }
}

/* Copy one decoder buffer through GetDecoderBuffer/Release. The
 * driver-owned buffer is always released once obtained, including
 * on size/copy failure. Returns 1 on success. */
static int fc_d3d_put_decoder_buffer(ID3D11VideoContext *video_context, ID3D11VideoDecoder *decoder,
                                     D3D11_VIDEO_DECODER_BUFFER_TYPE type, const void *data,
                                     size_t data_size)
{
    UINT buffer_size = 0u;
    void *buffer = NULL;

    if (video_context == NULL || decoder == NULL || data == NULL || data_size == 0u ||
        data_size > 0xffffffffu) {
        return 0;
    }
    if (FAILED(ID3D11VideoContext_GetDecoderBuffer(video_context, decoder, type, &buffer_size,
                                                   &buffer))) {
        return 0;
    }
    if (buffer == NULL || (size_t)buffer_size < data_size) {
        (void)ID3D11VideoContext_ReleaseDecoderBuffer(video_context, decoder, type);
        return 0;
    }
    memcpy(buffer, data, data_size);
    if (FAILED(ID3D11VideoContext_ReleaseDecoderBuffer(video_context, decoder, type))) {
        return 0;
    }
    return 1;
}

/* Fence between ReleaseDecoderBuffer and SubmitDecoderBuffers
 * (FFmpeg waits for the copies to reach the GPU with an event query;
 * without it some drivers submit stale data). Bounded poll: at most
 * FC_D3D_FENCE_MAX_ATTEMPTS attempts. Returns 1 once the event has
 * signalled (GetData == S_OK); query creation failure, a GetData
 * error other than S_FALSE (not yet signalled), or exhausting the
 * attempt cap all return 0 so the caller maps the decode to
 * FC_ERR_UNSUPPORTED instead of submitting possibly stale buffers.
 * The cap is 200 attempts * 2 ms of sleep ~= 400 ms worst case. */
#define FC_D3D_FENCE_MAX_ATTEMPTS 200

static int fc_d3d_fence(ID3D11Device *device, ID3D11DeviceContext *context)
{
    D3D11_QUERY_DESC query_desc;
    ID3D11Query *query = NULL;
    int iter;
    int signalled = 0;

    if (device == NULL || context == NULL) {
        return 0;
    }
    memset(&query_desc, 0, sizeof(query_desc));
    query_desc.Query = D3D11_QUERY_EVENT;
    query_desc.MiscFlags = 0u;
    if (FAILED(ID3D11Device_CreateQuery(device, &query_desc, &query)) || query == NULL) {
        fc_d3d_release(query);
        return 0;
    }
    ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    for (iter = 0; iter < FC_D3D_FENCE_MAX_ATTEMPTS; iter++) {
        HRESULT hr =
            ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query, NULL, 0u, 0u);
        if (hr == S_OK) {
            signalled = 1;
            break;
        }
        if (hr != S_FALSE) {
            break;
        }
        if (iter + 1 < FC_D3D_FENCE_MAX_ATTEMPTS) {
            Sleep(2u);
        }
    }
    fc_d3d_release(query);
    return signalled;
}

/* ------------------------------------------------------------------ */
/* Windows decode.                                                    */
/* ------------------------------------------------------------------ */

static fc_status_t fc_d3d11va_windows_decode(const uint8_t *data, size_t len,
                                             const uint8_t *codec_private, size_t cp_len,
                                             fc_image_t **out)
{
    fc_d3d_parse_t *parse = NULL;
    fc_d3d_slice_t *slices = NULL;
    const fc_d3d_slice_t *first_slice = NULL;
    const fc_d3d_sps_t *sps = NULL;
    const fc_d3d_pps_t *pps = NULL;
    DXVA_PicParams_H264 pic_params;
    DXVA_Qmatrix_H264 qmatrix;
    DXVA_Slice_H264_Long *dxva_slices = NULL;
    uint8_t *bitstream = NULL;
    size_t bitstream_size = 0u;
    uint32_t coded_width = 0u;
    uint32_t coded_height = 0u;
    uint32_t mb_count = 0u;
    fc_image_t *image = NULL;
    fc_status_t result = FC_ERR_UNSUPPORTED;
    size_t i;

    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11VideoDevice *video_device = NULL;
    ID3D11VideoContext *video_context = NULL;
    ID3D11VideoDecoder *decoder = NULL;
    ID3D11Texture2D *decoder_texture = NULL;
    ID3D11VideoDecoderOutputView *decoder_output_view = NULL;
    ID3D11VideoProcessorEnumerator *vp_enumerator = NULL;
    ID3D11VideoProcessor *processor = NULL;
    ID3D11Texture2D *bgra_texture = NULL;
    ID3D11VideoProcessorOutputView *vp_output_view = NULL;
    ID3D11VideoProcessorInputView *vp_input_view = NULL;
    ID3D11Texture2D *staging_texture = NULL;
    int mapped = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    memset(&pic_params, 0, sizeof(pic_params));
    memset(&qmatrix, 0, sizeof(qmatrix));

    /* Parse context holds 256 PPS slots: keep it on the heap rather
     * than on the (possibly small) calling thread's stack. */
    parse = (fc_d3d_parse_t *)fc_mem_calloc(NULL, 1u, sizeof(*parse));
    if (parse == NULL) {
        goto done;
    }

    /* ------- parse (all failures -> FC_ERR_UNSUPPORTED) ------- */
    if (!fc_d3d_parse_stream(parse, data, len, codec_private, cp_len)) {
        goto done;
    }
    slices = parse->slices;
    if (parse->slice_count == 0u) {
        goto done;
    }
    if (slices[0].first_mb != 0u) {
        goto done;
    }
    first_slice = &slices[0];
    if (first_slice->pps_id >= (uint32_t)FC_D3D_MAX_PPS ||
        !parse->pps_by_id[first_slice->pps_id].valid) {
        goto done;
    }
    pps = &parse->pps_by_id[first_slice->pps_id];
    sps = &parse->sps_by_id[pps->sps_id];
    if (!sps->valid) {
        goto done;
    }
    coded_width = sps->mb_width * 16u;
    coded_height = sps->mb_height_map * 16u;
    if (coded_width == 0u || coded_height == 0u) {
        goto done;
    }
    if (sps->mb_width > 0xffffffffu / sps->mb_height_map) {
        goto done;
    }
    /* VP source-rect units are luma samples and the NV12 input is
     * 2x2 chroma-subsampled, so crop origins must be even. The SPS
     * parser stores crops already multiplied by the 2-sample crop
     * unit (cl/cr/ct/cb * 2), so every value reaching this guard is
     * even by construction and a valid stream is never rejected
     * here. Keep it as the guard that documents the alignment the
     * rect at the blit relies on, in case the parser ever changes. */
    if ((sps->crop_left | sps->crop_right | sps->crop_top | sps->crop_bottom) & 1u) {
        goto done;
    }
    mb_count = sps->mb_width * sps->mb_height_map;
    for (i = 0u; i < parse->slice_count; i++) {
        /* The header byte copied into the GPU bitstream must be the
         * slice's own NAL header (forbidden_zero_bit clear, type
         * matching the parsed slice), not a synthesised zero. */
        if ((slices[i].header_byte & 0x80u) != 0u ||
            (int)(slices[i].header_byte & 31u) != slices[i].nal_type) {
            goto done;
        }
        if (slices[i].first_mb >= mb_count) {
            goto done;
        }
        if (slices[i].pps_id != first_slice->pps_id ||
            slices[i].frame_num != first_slice->frame_num ||
            slices[i].idr_pic_id != first_slice->idr_pic_id ||
            slices[i].poc_lsb != first_slice->poc_lsb) {
            goto done;
        }
        if (slices[i].bit_offset_to_slice_data > 0xffffu || slices[i].first_mb > 0xffffu) {
            goto done;
        }
        if (i > 0u && slices[i].first_mb <= slices[i - 1u].first_mb) {
            goto done;
        }
    }

    /* ------- DXVA slice structs + GPU bitstream layout ------- */
    if (parse->slice_count > (size_t)0xffffffffu / sizeof(DXVA_Slice_H264_Long)) {
        goto done;
    }
    dxva_slices =
        (DXVA_Slice_H264_Long *)fc_mem_calloc(NULL, parse->slice_count, sizeof(*dxva_slices));
    if (dxva_slices == NULL) {
        goto done;
    }
    {
        size_t total = 0u;
        static const uint8_t start_code[3] = {0u, 0u, 1u};

        for (i = 0u; i < parse->slice_count; i++) {
            DXVA_Slice_H264_Long *dxva = &dxva_slices[i];
            const fc_d3d_slice_t *slice = &slices[i];
            uint32_t next_mb = 0u;

            if (slice->raw_payload == NULL && slice->raw_payload_len != 0u) {
                goto done;
            }
            if (3u + 1u + slice->raw_payload_len < slice->raw_payload_len) {
                goto done;
            }
            if (total > 0xffffffffu) {
                goto done;
            }
            memset(dxva, 0, sizeof(*dxva));
            dxva->BSNALunitDataLocation = (UINT)total;
            dxva->SliceBytesInBuffer = (UINT)(3u + 1u + slice->raw_payload_len);
            dxva->wBadSliceChopping = 0u;
            dxva->first_mb_in_slice = (USHORT)slice->first_mb;
            next_mb = (i + 1u < parse->slice_count) ? slices[i + 1u].first_mb : mb_count;
            if (next_mb - slice->first_mb > 0xffffu) {
                goto done;
            }
            /* Next slice's first MB, or the coded MB count for the
             * last slice: a final slice that ends mid-row still owns
             * every remaining MB (its slice_data carries the
             * end_of_slice terminator), matching FFmpeg's
             * mb_count - first_mb_in_slice for the last slice. */
            dxva->NumMbsForSlice = (USHORT)(next_mb - slice->first_mb);
            /* RBSP-relative bits from slice_header start to
             * slice_data start (EP bytes excluded, CABAC-aligned);
             * see the file-header note. The 00 00 01 prefix and NAL
             * header byte in the buffer are accounted for by the
             * driver's +4 in the DXVA byte-location formula, so they
             * are deliberately not added here. */
            dxva->BitOffsetToSliceData = (USHORT)slice->bit_offset_to_slice_data;
            dxva->slice_type = (UCHAR)slice->slice_type_raw;
            dxva->luma_log2_weight_denom = 0u;
            dxva->chroma_log2_weight_denom = 0u;
            dxva->num_ref_idx_l0_active_minus1 = (UCHAR)pps->num_ref_idx_l0_default_minus1;
            dxva->num_ref_idx_l1_active_minus1 = (UCHAR)pps->num_ref_idx_l1_default_minus1;
            dxva->slice_alpha_c0_offset_div2 = (CHAR)slice->slice_alpha_c0_offset_div2;
            dxva->slice_beta_offset_div2 = (CHAR)slice->slice_beta_offset_div2;
            dxva->Reserved8Bits = 0u;
            /* RefPicList is only specified for non-I/SI slices (DXVA
             * spec section 6.0); an I slice has no reference list, so
             * every entry takes the 0xFF unused sentinel (FFmpeg's
             * fill_slice_long does the same for empty slots) instead
             * of the memset 0, which would mean "RefFrameList[0]".
             * Weights stay zero: no weighted prediction on I slices. */
            {
                int list;
                int ref;
                for (list = 0; list < 2; list++) {
                    for (ref = 0; ref < 32; ref++) {
                        dxva->RefPicList[list][ref].bPicEntry = 0xffu;
                    }
                }
            }
            /* slice_qs_delta is signalled only in SP/SI slice headers
             * (H.264 syntax; FFmpeg parses it there and only there),
             * so I slices infer 0. */
            dxva->slice_qs_delta = 0;
            dxva->slice_qp_delta = (CHAR)slice->slice_qp_delta;
            dxva->redundant_pic_cnt = (UCHAR)slice->redundant_pic_cnt;
            dxva->direct_spatial_mv_pred_flag = 0u;
            dxva->cabac_init_idc = 0u; /* not signalled for I slices */
            dxva->disable_deblocking_filter_idc = (UCHAR)slice->disable_deblocking_idc;
            dxva->slice_id = (USHORT)i;
            total += 3u + 1u + slice->raw_payload_len;
        }
        /* Pad the last slice so the total is a multiple of 128
         * (FFmpeg adds 128 - (total & 127) bytes, i.e. a full 128
         * when already aligned; mirrored here). */
        {
            size_t padding = 128u - (total & 127u);
            if (total > (size_t)0xffffffffu - padding) {
                goto done;
            }
            total += padding;
            if (parse->slice_count > 0u) {
                dxva_slices[parse->slice_count - 1u].SliceBytesInBuffer += (UINT)padding;
            }
            bitstream_size = total;
        }
        bitstream = (uint8_t *)fc_mem_calloc(NULL, bitstream_size, 1u);
        if (bitstream == NULL) {
            goto done;
        }
        {
            size_t offset = 0u;
            for (i = 0u; i < parse->slice_count; i++) {
                memcpy(bitstream + offset, start_code, sizeof(start_code));
                offset += sizeof(start_code);
                bitstream[offset] = slices[i].header_byte;
                offset += 1u;
                if (slices[i].raw_payload_len > 0u) {
                    memcpy(bitstream + offset, slices[i].raw_payload, slices[i].raw_payload_len);
                    offset += slices[i].raw_payload_len;
                }
            }
        }
    }
    fc_d3d_fill_pic_params(&pic_params, sps, pps, first_slice);
    fc_d3d_fill_qmatrix(&qmatrix);

    /* ------- device / video interfaces ------- */
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0u, NULL, 0u,
                                 D3D11_SDK_VERSION, &device, NULL, &context)) ||
        device == NULL || context == NULL) {
        goto done;
    }
    if (FAILED(
            ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice, (void **)&video_device)) ||
        video_device == NULL) {
        goto done;
    }
    if (FAILED(ID3D11Device_QueryInterface(device, &IID_ID3D11VideoContext,
                                           (void **)&video_context)) ||
        video_context == NULL) {
        goto done;
    }

    /* ------- decoder profile / config / decoder ------- */
    {
        D3D11_VIDEO_DECODER_DESC decoder_desc;
        D3D11_VIDEO_DECODER_CONFIG decoder_config;
        UINT profile_count = 0u;
        UINT config_count = 0u;
        UINT array_size = 0u;
        UINT min_render = 0u;
        UINT needed = 0u;
        BOOL format_supported = FALSE;
        int profile_found = 0;
        GUID decoder_profile;
        UINT pi;

        memset(&decoder_profile, 0, sizeof(decoder_profile));
        profile_count = ID3D11VideoDevice_GetVideoDecoderProfileCount(video_device);
        for (pi = 0u; pi < profile_count; pi++) {
            GUID profile;
            memset(&profile, 0, sizeof(profile));
            if (SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(video_device, pi, &profile)) &&
                memcmp(&profile, &DXVA2_ModeH264_VLD_NoFGT, sizeof(profile)) == 0) {
                /* Keep the GUID the device enumerated at index pi.
                 * No later D3D11VA call takes a profile index (the
                 * decoder desc, format check and output view all take
                 * the GUID), so the enumerated GUID, verified equal
                 * to the macro above, is what creation below uses.
                 * Index 0 is never assumed. */
                decoder_profile = profile;
                profile_found = 1;
                break;
            }
        }
        if (!profile_found) {
            goto done;
        }
        memset(&decoder_desc, 0, sizeof(decoder_desc));
        decoder_desc.Guid = decoder_profile;
        decoder_desc.SampleWidth = coded_width;
        decoder_desc.SampleHeight = coded_height;
        decoder_desc.OutputFormat = DXGI_FORMAT_NV12;
        if (FAILED(ID3D11VideoDevice_CheckVideoDecoderFormat(
                video_device, &decoder_desc.Guid, DXGI_FORMAT_NV12, &format_supported)) ||
            !format_supported) {
            goto done;
        }
        memset(&decoder_config, 0, sizeof(decoder_config));
        if (FAILED(ID3D11VideoDevice_GetVideoDecoderConfigCount(video_device, &decoder_desc,
                                                                &config_count)) ||
            config_count == 0u) {
            goto done;
        }
        if (FAILED(ID3D11VideoDevice_GetVideoDecoderConfig(video_device, &decoder_desc, 0u,
                                                           &decoder_config))) {
            goto done;
        }
        if (FAILED(ID3D11VideoDevice_CreateVideoDecoder(video_device, &decoder_desc,
                                                        &decoder_config, &decoder)) ||
            decoder == NULL) {
            goto done;
        }
        /* Output surface count. D3D11_VIDEO_DECODER_DESC has no
         * OutputArraySize field (mingw d3d11.h lines 2136-2141 list
         * only Guid, SampleWidth, SampleHeight and OutputFormat, and
         * the MS SDK struct is the same), so the count lives in the
         * decoder texture ArraySize below. Drivers commonly require
         * at least max_num_ref_frames + 1 surfaces even for intra-only
         * decode, so size the array clamp(max_num_ref_frames + 1, 2,
         * 16), then raise it to the config minimum when the driver
         * asks for more. CurrPic stays surface index 0 (array slice
         * 0); the extra slices are never named as references. */
        {
            int capped_refs = sps->max_num_ref_frames + 1;

            if (capped_refs < 2) {
                capped_refs = 2;
            }
            if (capped_refs > 16) {
                capped_refs = 16;
            }
            needed = (UINT)capped_refs;
        }
        min_render = (UINT)decoder_config.ConfigMinRenderTargetBuffCount;
        array_size = min_render > needed ? min_render : needed;
        {
            D3D11_TEXTURE2D_DESC texture_desc;
            D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC view_desc;

            memset(&texture_desc, 0, sizeof(texture_desc));
            texture_desc.Width = coded_width;
            texture_desc.Height = coded_height;
            texture_desc.MipLevels = 1u;
            texture_desc.ArraySize = array_size;
            texture_desc.Format = DXGI_FORMAT_NV12;
            texture_desc.SampleDesc.Count = 1u;
            texture_desc.SampleDesc.Quality = 0u;
            texture_desc.Usage = D3D11_USAGE_DEFAULT;
            texture_desc.BindFlags = (UINT)D3D11_BIND_DECODER;
            texture_desc.CPUAccessFlags = 0u;
            texture_desc.MiscFlags = 0u;
            if (FAILED(
                    ID3D11Device_CreateTexture2D(device, &texture_desc, NULL, &decoder_texture)) ||
                decoder_texture == NULL) {
                goto done;
            }
            memset(&view_desc, 0, sizeof(view_desc));
            view_desc.DecodeProfile = decoder_profile;
            view_desc.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
            view_desc.Texture2D.ArraySlice = 0u;
            if (FAILED(ID3D11VideoDevice_CreateVideoDecoderOutputView(
                    video_device, (ID3D11Resource *)decoder_texture, &view_desc,
                    &decoder_output_view)) ||
                decoder_output_view == NULL) {
                goto done;
            }
        }
    }

    /* ------- decoder buffers + submit ------- */
    if (!fc_d3d_put_decoder_buffer(video_context, decoder,
                                   D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS, &pic_params,
                                   sizeof(pic_params))) {
        goto done;
    }
    if (!fc_d3d_put_decoder_buffer(video_context, decoder,
                                   D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX, &qmatrix,
                                   sizeof(qmatrix))) {
        goto done;
    }
    if (!fc_d3d_put_decoder_buffer(video_context, decoder, D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL,
                                   dxva_slices, parse->slice_count * sizeof(*dxva_slices))) {
        goto done;
    }
    if (!fc_d3d_put_decoder_buffer(video_context, decoder, D3D11_VIDEO_DECODER_BUFFER_BITSTREAM,
                                   bitstream, bitstream_size)) {
        goto done;
    }
    if (!fc_d3d_fence(device, context)) {
        goto done;
    }
    {
        D3D11_VIDEO_DECODER_BUFFER_DESC descs[4];
        HRESULT hr_submit = E_FAIL;
        HRESULT hr_end = E_FAIL;

        memset(descs, 0, sizeof(descs));
        descs[0].BufferType = D3D11_VIDEO_DECODER_BUFFER_PICTURE_PARAMETERS;
        descs[0].DataSize = (UINT)sizeof(pic_params);
        descs[0].NumMBsInBuffer = mb_count;
        descs[1].BufferType = D3D11_VIDEO_DECODER_BUFFER_INVERSE_QUANTIZATION_MATRIX;
        descs[1].DataSize = (UINT)sizeof(qmatrix);
        descs[1].NumMBsInBuffer = mb_count;
        descs[2].BufferType = D3D11_VIDEO_DECODER_BUFFER_SLICE_CONTROL;
        descs[2].DataSize = (UINT)(parse->slice_count * sizeof(*dxva_slices));
        descs[2].NumMBsInBuffer = mb_count;
        descs[3].BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM;
        descs[3].DataSize = (UINT)bitstream_size;
        descs[3].NumMBsInBuffer = mb_count;

        if (FAILED(ID3D11VideoContext_DecoderBeginFrame(video_context, decoder, decoder_output_view,
                                                        0u, NULL))) {
            goto done;
        }
        /* A successful BeginFrame must be paired with EndFrame even
         * when SubmitDecoderBuffers fails, so EndFrame runs
         * unconditionally next and there is no return path between
         * the two calls. A failed BeginFrame opened no frame, so
         * the goto above correctly skips EndFrame. */
        hr_submit = ID3D11VideoContext_SubmitDecoderBuffers(video_context, decoder, 4u, descs);
        hr_end = ID3D11VideoContext_DecoderEndFrame(video_context, decoder);
        if (FAILED(hr_submit) || FAILED(hr_end)) {
            goto done;
        }
    }

    /* ------- video processor: NV12 array slice -> BGRA ------- */
    {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC content_desc;
        D3D11_TEXTURE2D_DESC texture_desc;
        UINT format_flags = 0u;
        UINT rate_num = 60u;
        UINT rate_den = 1u;

        /* Frame rates must be nonzero or enumerator creation can
         * fail. When the SPS VUI signals fixed timing, the frame
         * rate is time_scale / (2 * num_units_in_tick); use it for
         * both input and output (a single-frame blit needs no rate
         * conversion) when it lands in a sane 1..240 fps range.
         * Otherwise fall back to 60/1, never 0/0. */
        if (sps->timing_fixed_frame_rate != 0 && sps->timing_num_units_in_tick != 0u &&
            sps->timing_time_scale != 0u && sps->timing_num_units_in_tick <= 0x7fffffffu) {
            uint64_t den = 2ull * (uint64_t)sps->timing_num_units_in_tick;
            uint64_t num = (uint64_t)sps->timing_time_scale;

            if (num >= den && num <= den * 240ull) {
                rate_num = (UINT)num;
                rate_den = (UINT)den;
            }
        }
        memset(&content_desc, 0, sizeof(content_desc));
        content_desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        content_desc.InputFrameRate.Numerator = rate_num;
        content_desc.InputFrameRate.Denominator = rate_den;
        content_desc.InputWidth = coded_width;
        content_desc.InputHeight = coded_height;
        content_desc.OutputFrameRate.Numerator = rate_num;
        content_desc.OutputFrameRate.Denominator = rate_den;
        content_desc.OutputWidth = sps->display_width;
        content_desc.OutputHeight = sps->display_height;
        content_desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessorEnumerator(video_device, &content_desc,
                                                                    &vp_enumerator)) ||
            vp_enumerator == NULL) {
            goto done;
        }
        format_flags = 0u;
        if (FAILED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(
                vp_enumerator, DXGI_FORMAT_NV12, &format_flags)) ||
            (format_flags & (UINT)D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) == 0u) {
            goto done;
        }
        format_flags = 0u;
        if (FAILED(ID3D11VideoProcessorEnumerator_CheckVideoProcessorFormat(
                vp_enumerator, DXGI_FORMAT_B8G8R8A8_UNORM, &format_flags)) ||
            (format_flags & (UINT)D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) == 0u) {
            goto done;
        }
        if (FAILED(ID3D11VideoDevice_CreateVideoProcessor(video_device, vp_enumerator, 0u,
                                                          &processor)) ||
            processor == NULL) {
            goto done;
        }

        memset(&texture_desc, 0, sizeof(texture_desc));
        texture_desc.Width = sps->display_width;
        texture_desc.Height = sps->display_height;
        texture_desc.MipLevels = 1u;
        texture_desc.ArraySize = 1u;
        texture_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        texture_desc.SampleDesc.Count = 1u;
        texture_desc.SampleDesc.Quality = 0u;
        texture_desc.Usage = D3D11_USAGE_DEFAULT;
        texture_desc.BindFlags = (UINT)D3D11_BIND_RENDER_TARGET;
        texture_desc.CPUAccessFlags = 0u;
        texture_desc.MiscFlags = 0u;
        if (FAILED(ID3D11Device_CreateTexture2D(device, &texture_desc, NULL, &bgra_texture)) ||
            bgra_texture == NULL) {
            goto done;
        }
        {
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view_desc;
            memset(&view_desc, 0, sizeof(view_desc));
            view_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            view_desc.Texture2D.MipSlice = 0u;
            if (FAILED(ID3D11VideoDevice_CreateVideoProcessorOutputView(
                    video_device, (ID3D11Resource *)bgra_texture, vp_enumerator, &view_desc,
                    &vp_output_view)) ||
                vp_output_view == NULL) {
                goto done;
            }
        }
        {
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view_desc;
            memset(&view_desc, 0, sizeof(view_desc));
            view_desc.FourCC = 0u;
            view_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            view_desc.Texture2D.MipSlice = 0u;
            view_desc.Texture2D.ArraySlice = 0u;
            if (FAILED(ID3D11VideoDevice_CreateVideoProcessorInputView(
                    video_device, (ID3D11Resource *)decoder_texture, vp_enumerator, &view_desc,
                    &vp_input_view)) ||
                vp_input_view == NULL) {
                goto done;
            }
        }
        /* Source rect units are luma samples of the coded NV12
         * surface. crop_* were stored by the SPS parser already
         * multiplied by the 2-sample crop unit (luma pixels, exactly
         * as fc_h264.c stores them), so no further scaling: left/
         * top are the crop offsets and right/bottom land on
         * coded - opposite crop. The destination is the whole
         * display-sized BGRA texture (the default dest rect), so no
         * VideoProcessorSetStreamDestRect is needed. */
        if (sps->crop_left != 0u || sps->crop_top != 0u || sps->display_width != coded_width ||
            sps->display_height != coded_height) {
            RECT src_rect;
            src_rect.left = (LONG)sps->crop_left;
            src_rect.top = (LONG)sps->crop_top;
            src_rect.right = (LONG)(sps->crop_left + sps->display_width);
            src_rect.bottom = (LONG)(sps->crop_top + sps->display_height);
            ID3D11VideoContext_VideoProcessorSetStreamSourceRect(video_context, processor, 0u, TRUE,
                                                                 &src_rect);
        }
        {
            D3D11_VIDEO_PROCESSOR_STREAM stream;
            memset(&stream, 0, sizeof(stream));
            stream.Enable = TRUE;
            stream.OutputIndex = 0u;
            stream.InputFrameOrField = 0u;
            stream.PastFrames = 0u;
            stream.FutureFrames = 0u;
            stream.ppPastSurfaces = NULL;
            stream.pInputSurface = vp_input_view;
            stream.ppFutureSurfaces = NULL;
            stream.ppPastSurfacesRight = NULL;
            stream.pInputSurfaceRight = NULL;
            stream.ppFutureSurfacesRight = NULL;
            if (FAILED(ID3D11VideoContext_VideoProcessorBlt(video_context, processor,
                                                            vp_output_view, 0u, 1u, &stream))) {
                goto done;
            }
        }

        /* ------- staging readback + BGRA -> RGB24 ------- */
        memset(&texture_desc, 0, sizeof(texture_desc));
        texture_desc.Width = sps->display_width;
        texture_desc.Height = sps->display_height;
        texture_desc.MipLevels = 1u;
        texture_desc.ArraySize = 1u;
        texture_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        texture_desc.SampleDesc.Count = 1u;
        texture_desc.SampleDesc.Quality = 0u;
        texture_desc.Usage = D3D11_USAGE_STAGING;
        texture_desc.BindFlags = 0u;
        texture_desc.CPUAccessFlags = (UINT)D3D11_CPU_ACCESS_READ;
        texture_desc.MiscFlags = 0u;
        if (FAILED(ID3D11Device_CreateTexture2D(device, &texture_desc, NULL, &staging_texture)) ||
            staging_texture == NULL) {
            goto done;
        }
    }
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging_texture,
                                     (ID3D11Resource *)bgra_texture);
    {
        D3D11_MAPPED_SUBRESOURCE mapped_sub;
        uint32_t y;

        memset(&mapped_sub, 0, sizeof(mapped_sub));
        if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging_texture, 0u,
                                           D3D11_MAP_READ, 0u, &mapped_sub)) ||
            mapped_sub.pData == NULL) {
            goto done;
        }
        mapped = 1;
        /* RowPitch may exceed display_width*4 (driver row alignment
         * padding): reject a pitch too small to hold one row, then
         * copy row by row through RowPitch below -- never a flat
         * width*height*4 memcpy over the mapped block. */
        if ((size_t)mapped_sub.RowPitch < (size_t)sps->display_width * 4u) {
            goto done;
        }
        result = fc_image_create(sps->display_width, sps->display_height, FC_PIXFMT_RGB24, &image);
        if (result != FC_OK) {
            goto done;
        }
        for (y = 0u; y < sps->display_height; y++) {
            const uint8_t *src_row =
                (const uint8_t *)mapped_sub.pData + (size_t)y * mapped_sub.RowPitch;
            uint8_t *dst_row = image->data + (size_t)y * image->stride;
            uint32_t x;
            for (x = 0u; x < sps->display_width; x++) {
                const uint8_t *px = src_row + (size_t)x * 4u; /* B,G,R,A */
                uint8_t *dst = dst_row + (size_t)x * 3u;

                dst[0] = px[2];
                dst[1] = px[1];
                dst[2] = px[0];
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging_texture, 0u);
        mapped = 0;
        *out = image;
        image = NULL;
        result = FC_OK;
    }

done:
    /* COM objects are released in reverse creation order: views
     * (which AddRef their textures) before the textures they view,
     * the processor before its enumerator, and the decoder output
     * view before the decoder texture array it views. COM refcounting
     * would tolerate other orders; this one also keeps every object
     * alive until its last user is gone. The staging mapping is
     * dropped before its texture/context are released. */
    if (mapped) {
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging_texture, 0u);
        mapped = 0;
    }
    fc_image_destroy(image);
    fc_d3d_release(vp_input_view);
    fc_d3d_release(vp_output_view);
    fc_d3d_release(processor);
    fc_d3d_release(vp_enumerator);
    fc_d3d_release(staging_texture);
    fc_d3d_release(bgra_texture);
    fc_d3d_release(decoder_output_view);
    fc_d3d_release(decoder_texture);
    fc_d3d_release(decoder);
    fc_d3d_release(video_context);
    fc_d3d_release(video_device);
    fc_d3d_release(context);
    fc_d3d_release(device);
    fc_mem_free(NULL, bitstream);
    fc_mem_free(NULL, dxva_slices);
    fc_d3d_parse_free(parse);
    fc_mem_free(NULL, parse);
    if (result != FC_OK && out != NULL) {
        *out = NULL;
    }
    return result;
}

#endif /* defined(FC_GPU_ENABLED) && defined(_WIN32) */

int fc_gpu_d3d11va_probe_device(char *name_out, size_t name_cap)
{
#if defined(FC_GPU_ENABLED) && defined(_WIN32)
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11VideoDevice *video_device = NULL;
    int ok = 0;

    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0u, NULL, 0u,
                                 D3D11_SDK_VERSION, &device, NULL, &context)) ||
        device == NULL) {
        return 0;
    }
    if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice,
                                              (void **)&video_device)) &&
        video_device != NULL) {
        ID3D11VideoDevice_Release(video_device);
        ok = 1;
    }
    if (context != NULL) {
        ID3D11DeviceContext_Release(context);
    }
    ID3D11Device_Release(device);
    if (ok && name_out != NULL && name_cap > 0u) {
        const char *label = "Direct3D 11 Video Acceleration";
        size_t i = 0u;
        while (label[i] != '\0' && i + 1u < name_cap) {
            name_out[i] = label[i];
            i++;
        }
        name_out[i] = '\0';
    }
    return ok;
#else
    (void)name_out;
    (void)name_cap;
    return 0;
#endif
}

fc_status_t fc_gpu_d3d11va_decode_frame(const uint8_t *data, size_t len,
                                        const uint8_t *codec_private, size_t cp_len,
                                        fc_image_t **out)
{
    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (data == NULL || len == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (cp_len > 0u && codec_private == NULL) {
        return FC_ERR_INVALID_ARG;
    }

#if defined(FC_GPU_ENABLED) && defined(_WIN32)
    return fc_d3d11va_windows_decode(data, len, codec_private, cp_len, out);
#else
    (void)data;
    (void)codec_private;
    return FC_ERR_UNSUPPORTED;
#endif
}
