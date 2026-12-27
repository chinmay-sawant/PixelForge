# VP8 evaluation: header probe now, full decode later

Status: evaluation tier. `fc_vp8_probe` parses one frame's headers;
`fc_vp8_decode_frame` always returns `FC_ERR_UNSUPPORTED`.
No coefficient or macroblock decoding is implemented.
Normative reference: RFC 6386, "VP8 Data Format and Decoding Guide"
(the RFC itself says the reference decoder source in its
Attachment One wins on any conflict with the narrative text).

## Correction to the task brief's assumptions

The brief described the sync code and dimensions as bool-decoded
literal reads. That is not the format, and a parser built that way
fails on real streams. Per RFC 6386 sections 9.1/19.1, verified
against the libvpx fixture below byte for byte:

- The 3-byte frame tag, and for keyframes the 3-byte start code
  `9d 01 2a` plus two 16-bit little-endian size fields, are an
  *uncompressed* chunk (`f(n)` fields). There is a direct physical
  correspondence between conceptual and stored bits only here.
- The bool (arithmetic) decoder starts at the first partition,
  i.e. at byte 10 for a keyframe and byte 3 for an interframe.
- Frame-tag layout is 1-bit type, **3-bit** version, 1-bit
  `show_frame`, 19-bit `first_part_size` (bits 5..23), not
  2-bit version / bit-3 show as sketched in the brief.
- Keyframe header order after the uncompressed chunk is
  `color_space`, `clamping_type` (keyframe only), then
  `segmentation_enabled`, the loop-filter fields, partition count
  and quantizer indices, and `refresh_entropy_probs` only near the
  end (section 19.2). A python prototype implementing the
  section 7.2 bit-at-a-time bool decoder reads the fixture
  keyframe as color_space=0, clamping=0, segmentation=0,
  filter_type=0, loop_filter_level=5, sharpness=0,
  log2_partitions=0, y_ac_qi=4, refresh_entropy_probs=1, and the
  first interframe as filter_level=9, refresh_last=1 — all
  plausible, which is the evidence the field order and decoder
  are right. The C probe consumes exactly the same fields (and
  discards them except for the coded size).

## What the probe does now

`fc_vp8_probe(data, len, out)` (src/video/fc_vp8.c):

1. Frame tag: rejects version > 3 (only 0..3 are defined profiles),
   records `first_part_size`; `show_frame` is parsed but does not
   gate probing — a hidden frame's header, including a keyframe
   size, is still reported.
2. Keyframe only: start code must be `9d 01 2a`; width/height are
   the low 14 bits of the two LE16 fields (top 2 bits are a display
   scale: 0 = none, 1 = 5/4, 2 = 5/3, 3 = 2; it does not change the
   coded size). Zero or over-limit sizes (via
   `fc_image_validate_dimensions`) are `FC_ERR_INVALID_FORMAT`.
3. The first partition must be fully present
   (`first_part_size >= 2` and within `len`, else
   `FC_ERR_INVALID_FORMAT` / `FC_ERR_TRUNCATED`), and a bool
   decoder bounded to that partition (section 7.2 form: range=255,
   value = first 16 bits, MSB-first bit refill, renormalize while
   range < 128; `read_literal(n)` = n reads at probability 128)
   consumes, in section 19.2 order: color/clamping (keyframe),
   segmentation block if enabled, filter_type/level/sharpness,
   `mb_lf_adjustments()` (adj flag, optional update flag, then
   4 reference-frame + 4 mode deltas of 6-bit magnitude + sign),
   `log2_nbr_of_dct_partitions`, `quant_indices()` (y_ac_qi plus
   five optional 4-bit-magnitude deltas), and the refresh flags
   (keyframe: entropy only; interframe: golden/altref refresh,
   optional buffer copies, sign biases, entropy, last).
4. Interframe success reports codec VP8 with width/height 0: an
   interframe header carries no size; the size comes from the most
   recent keyframe, which a single-frame probe does not have.
   Note an interframe tag has no magic bytes, so acceptance there
   only means its header fields were consumable within bounds.

Verification fixture (embedded in tests/test_vp8.c):
`ffmpeg -f lavfi -i testsrc=size=160x120:rate=10:duration=0.4
-c:v libvpx -b:v 200k -f ivf out.ivf`, first frame extracted from
the IVF. Keyframe 3108 bytes, tag value 0x003ab0 stored as bytes
`b0 3a 00` (key, version 0, show, first part 469),
`9d012a`, then `a000 7800` = 160x120 → probe reports VP8 160x120.
Second frame 837 bytes, inter, first part 94 → probe reports VP8
with 0x0 dims. The segmentation-enabled branch is not exercised
by this fixture (libvpx encoded segmentation=0); its field order
comes from the RFC text only.

## Full decode requirements

Everything below is required before `fc_vp8_decode_frame` can
return pixels. The frame is: uncompressed chunk, a first partition
holding the compressed header **and all per-macroblock prediction
records**, then 1/2/4/8 coefficient (token) partitions whose
3-byte little-endian sizes (all but the last) are stored right
after the first partition when there is more than one
(sections 4, 9.5). Each partition gets its own bool decoder.

1. **Rest of the frame header** (section 19.2, after the fields
   the probe already consumes): `token_prob_update()` —
   4×8×3×11 = 1056 flag+optional-probability entries;
   `mb_no_skip_coeff` and optional `prob_skip_false`;
   interframe-only `prob_intra`/`prob_last`/`prob_gf`, intra
   luma/chroma probability updates, and `mv_prob_update()`
   (2 contexts × 19 probabilities, coded as 7-bit values where
   the stored probability is `x ? x<<1 : 1`). Probability
   handling is frame-level table replacement, not per-symbol
   adaptation: `read_bool(d, p)` takes p by value, tables persist
   across frames until changed, `refresh_entropy_probs` decides
   whether updates survive the frame, and a keyframe resets
   tables to defaults.
2. **Probability and quantizer tables, transcribed exactly**
   (the largest clerical risk): default coefficient probabilities
   and their update probabilities, each 4×8×3×11 = 1056 bytes
   (sections 13.4/13.5); mode-tree probabilities for keyframe
   luma/chroma/subblock modes (sections 11.5) and the interframe
   mode/ref trees (section 16.3); segment-id tree defaults
   (255); MV context defaults (section 17.2); the two 128-entry
   DC/AC dequantizer lookup tables plus per-plane scaling and
   clamping rules (section 14.1), also affected by per-segment
   quantizer overrides (section 10).
3. **Macroblock prediction records** (sections 11, 16, in the
   first partition, raster order, contexts from already-decoded
   neighbours above/left): segment id (if segmentation enabled),
   skip-coeff flag, then modes. Keyframe: 5 luma MB modes
   (DC/V/H/TM/B_PRED, the last expanding to 10 subblock modes)
   and 4 chroma modes. Interframe: intra-16x16 vs inter
   (ZERO_MV/MV/SPLIT_MV, the last with per-subblock modes and
   MVs), reference selection among last/golden/altref, and full
   motion-vector decoding (section 17: median predictor from
   neighbours, short/long tree coding, sign, 19-probability
   contexts per component) and prediction (section 18: MV
   clamping to the frame, chroma MV derivation, 6-tap sub-pixel
   interpolation filters, edge handling).
4. **Intra prediction** (section 12): predictors built from
   reconstructed pixels above/left (with fixed defaults at the
   frame edges), per-mode restrictions at macroblock-row/column
   edges, for luma MB modes, 10 B_PRED subblock modes, and
   chroma modes. Uses the current frame's not-yet-filtered
   reconstruction.
5. **Coefficient decoding** (section 13, token partitions): the
   12-token tree (EOB, zero, small values, categories with extra
   bits and sign), contexts from block type (Y-after-Y2, Y2, U/V,
   Y-without-Y2), coefficient band (fixed 16-position mapping),
   and neighbour non-zero state / previous coefficient magnitude
   (requires maintaining above-row and left predictor state per
   plane/subblock), zigzag scan, early EOB, and the Y2 special
   case (Y2 decoded first, inverse-WHT output becomes Y DCs).
6. **Inverse transforms and reconstruction** (section 14): exact
   integer 4x4 inverse DCT and inverse WHT algorithms (the
   narrative gives shapes; bit-exact shift/rounding behaviour is
   in the reference `idct_add.c`/`dixie.c`, since VP8 forbids
   decoder drift), dequantizer multiplies, predictor+residue
   addition, saturation to 0..255 unless `clamping_type` says the
   encoder guarantees range, and keeping the padded macroblock
   excess pixels in the reconstruction buffer while cropping
   them from output.
7. **Loop filter** (section 15): applied to the fully
   reconstructed frame before it becomes a reference/display
   frame. Simple and normal filter variants, level/sharpness
   thresholds, per-macroblock deltas by reference frame/mode/
   segment, and the specified edge scan order.
8. **Frame-buffer management**: four YUV 4:2:0 buffers (current,
   last, golden, altref) at macroblock-padded resolution,
   refresh/copy/sign-bias semantics (sections 9.7/9.8), hidden
   (`show_frame==0`) frames updating references without display,
   optional display upscaling from the scale bits, and finally
   YUV420→output-format conversion (color_space 0 is BT.601)
   cropped to the coded (or scaled display) size.
9. **Robustness**: every bool read bounded by its partition
   (reference feeds zero bits past the end and flags error),
   EOB ≤ 16 per block, MV clamping, overflow-safe transform
   intermediates, allocation limits from `fc_image.h`, and
   golden-frame comparison against libvpx on many fixtures
   (sizes not divisible by 16, segmentation on, 1..8 token
   partitions, error-resilient mode) plus fuzzing.

## Effort estimate and recommendation

The RFC's own reference decoder attachment spans roughly
sections 20.4–20.19 (well over a hundred pages of C). For a
clean-room implementation in this codebase, budget roughly:
header completion + table transcription/verification, a few
days; intra-only keyframe decode (items 3–7 for keyframes,
golden-tested), about one to two weeks; loop filter for exact
keyframe pixels included above; interframe prediction/MV/
buffers another one to three weeks; hardening and fuzzing on
top. Treat these as order-of-magnitude planning numbers, not
commitments — the table transcription and bit-exact transforms
are where estimates usually slip.

Recommended staging if this is pursued: (1) finish the header
and probability tables with unit checks that table indices
line up; (2) keyframe-only decode to `fc_image_t`, compared
pixel-exactly against libvpx/ffmpeg frames; (3) loop filter;
(4) interframes and reference buffers; (5) container wiring in
`fc_video.c` (VP8-in-WebM is the realistic source) only after
standalone frame decode is golden-clean.
