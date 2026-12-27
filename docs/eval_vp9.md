# VP9 Evaluation

## Scope implemented (`src/video/fc_vp9.c`, `include/framecore/fc_vp9.h`)

Evaluation tier only. `fc_vp9_probe` parses the VP9 uncompressed
frame header far enough to report the codec and, for keyframes, the
coded frame size. `fc_vp9_decode_frame` is a stub that always
returns `FC_ERR_UNSUPPORTED` with `*out == NULL`. No pixels are
decoded.

Implemented header order (VP9 Bitstream Specification §6.2,
cross-checked against libvpx `decoder_peek_si_internal`):

| Field | Bits | Handling |
|---|---|---|
| `frame_marker` | f(2) | must be 2, else `FC_ERR_INVALID_FORMAT` |
| `profile_low_bit`, `profile_high_bit` | f(1), f(1) | profile 0..3 |
| profile 3: `reserved_zero` | f(1) | must be 0, else invalid |
| `show_existing_frame` | f(1) | if 1: `frame_to_show_map_idx` f(3), probe returns OK with 0x0 dims |
| `frame_type` | f(1) | 0 = keyframe |
| `show_frame`, `error_resilient_mode` | f(1), f(1) | |
| keyframe: `frame_sync_code` | f(24) | must be `0x498342`, else invalid |
| keyframe: `color_config` | see below | consumed, not reported |
| keyframe: `frame_size` | f(16), f(16) | width-1, height-1 reported |
| inter: `intra_only` (if `!show_frame`), `reset_frame_context` f(2) (if `!error_resilient`) | | then, for intra-only frames only: sync code, `color_config` if profile > 0, `refresh_frame_flags` f(8), `frame_size` |

`color_config` consumption (§6.2.2): `ten_or_twelve_bit` f(1) iff
profile >= 2; `color_space` f(3); if `color_space != CS_RGB` (7):
`color_range` f(1) plus, for profiles 1/3, `subsampling_x`,
`subsampling_y`, `reserved_zero` f(1) each; if `color_space == 7`:
only the profile 1/3 `reserved_zero` bit. Profiles 0/2 are 4:2:0
by definition.

Probe stop point: after `frame_size`. `render_size` follows in real
streams (render/display size when it differs from coded size); the
probe does not read it, so reported width/height are always coded
size. Any read past the end of the buffer is `FC_ERR_TRUNCATED`.
Regular inter frames report 0x0: §6.2.5 `frame_size_with_refs`
takes the size from a reference frame buffer, which a single
stand-alone frame does not carry. Null arguments are
`FC_ERR_INVALID_ARG`.

### Correction to the initial task assumptions

Three assumptions in the task brief were wrong; the fixture settled
all three:

- The uncompressed header is **not** bool-coded. It is a plain
  MSB-first literal bit stream (`f(n)` reads, as in libvpx's
  `vpx_read_bit_buffer`). There is no bool-decoder initialisation
  at byte 1/2 for these fields, and no `still_picture` field.
  The bool (range) decoder starts later, at the compressed header
  (after `header_size_in_bytes` locates it) and again per tile.
- The keyframe sync code is the 24-bit `0x498342`
  (`frame_sync_byte_0/1/2 = 0x49, 0x83, 0x42`,
  §6.2.1), byte-aligned in our fixture because profile < 3 makes
  the preceding fields exactly 8 bits. It is not `0x49D806E6`,
  and not 32 bits.
- Profile 3 carries an extra `reserved_zero` bit before
  `show_existing_frame`, which the brief omitted.

Confidence: high. The independent Python prototype and the C code
implement the same §6.2 order and both recover the known 160x120
from the libvpx fixture, including the profile-1/CS_RGB
`reserved_zero` branch (see Validation).

## Validation (ffmpeg/libvpx-vp9 fixtures)

Generated under lock with

```
ffmpeg -y -f lavfi -i testsrc=size=160x120:rate=10:duration=0.4 \
       -c:v libvpx-vp9 -b:v 200k -f ivf /tmp/vp9_fixture.ivf
```

ffprobe reports profile 1, `gbrp` (CS_RGB) because `testsrc`
feeds RGB; that exercises the profile-1 color-config branch. IVF
frames extracted with a Python script in /tmp and embedded in
`tests/test_vp9.c`:

| Embedded frame | Bytes | Probe result |
|---|---|---|
| IVF frame 0 (keyframe) | 3461 | OK, `FC_VIDEO_CODEC_VP9`, 160x120 |
| IVF frame 1 (regular inter) | 265 | OK, `FC_VIDEO_CODEC_VP9`, 0x0 |
| Hand-built `show_existing` (0x88…) | 2 | OK, VP9, 0x0 |
| Hand-built profile-3 reserved=1 | 4 | `FC_ERR_INVALID_FORMAT` |
| Garbage bytes, corrupt sync byte | — | `FC_ERR_INVALID_FORMAT` |
| Truncations at 0/1/4/8 bytes (key), 1 byte (inter) | — | `FC_ERR_TRUNCATED` |
| Either fixture through decode | — | `FC_ERR_UNSUPPORTED`, out NULL |

## What a full VP9 decode would require

### 1. Bool (arithmetic) decoder — for everything after the probe point

The compressed header and every tile partition are entropy-coded
with VP9's range bool decoder (§9.2). Per partition: initialise
from the first byte (`BoolValue = f(8)`, `BoolRange = 255`,
`BoolMaxBits = 8*sz - 8`), then read a marker bit with
`read_bool(128)` that must be 0. `read_bool(p)` splits the range
at `split = 1 + (((range-1) * p) >> 8)` (equivalently
`(range*p + (256-p)) >> 8`), picks 0 below the split and 1 at or
above it, then renormalises: while range < 128, shift one raw
MSB-first bit in from the partition bytes (zero bits past the
end). `read_literal(n)` is n × `read_bool(128)`; `read_ns(n, p)`,
`read_prob()`, `read_delta_q()` and symbol readers build on it.
Probability *updates* signalled in the compressed header rewrite
the tables below, so the decoder state is per-stream mutable
state, not constants alone.

### 2. Rest of the uncompressed header

After `frame_size`/`render_size`: `refresh_frame_context` f(1)
and `frame_parallel_decoding_mode` f(1) (when not error
resilient), `frame_context_idx` f(2) (4 frame contexts, saved/
restored), literal `loop_filter_params` (level f(6), sharpness
f(3), delta enables/signs), literal `quantization_params`
(`base_q_idx` f(8) plus signed DC/AC deltas), `segmentation_params`
(in the bool-coded compressed header in libvpx's layout),
`tile_info` (uniform column/row spacing, `tile_cols_log2`,
`tile_rows_log2` from picture size in superblocks), and
`header_size_in_bytes` f(16) — the offset at which bool coding
and the tile partitions begin.

### 3. Probability tables (the large constant bulk)

Spec §9/§10 and libvpx `vp9/entropymode.h` define default tables
for: keyframe Y mode, Y mode (by neighbour-mode context), UV
mode, partition, block size / tx size and tx split, segment
feature active/data and segment prediction, inter mode, reference
count, switchable interpolation, joint MV and MV difference
(probabilities per component/context, sign and drift), dc/dc-ac
quantizer deltas, loop-filter deltas, and the coefficient syntax
(`coef_probs` indexed by plane type, coefficient context, band
and EOB context; `eob_multi_probs`, `coeff_base_eob_probs`,
`coeff_base_probs`, `coeff_br_probs`, `dc_sign_probs`). This is
tens of KB of spec constants plus the machinery to apply
in-stream updates to most of them. It is the single largest
correctness risk: one wrong table entry desynchronises the whole
partition.

### 4. Tiling and the partition tree

Pictures are tiled by 64x64 superblocks (32x32 superblocks when
the picture is small, per the §6.2 rule on `sb_size`). Each
superblock splits recursively (`BLOCK_64X64` → halves → `8X8`
minimum partition) along `PARTITION_NONE/HORZ/VERT/SPLIT`. Up to
4 tile contexts carry probability state across superblock rows;
tiles are byte-aligned independent bool streams. Inter frames
add a second partition level for prediction blocks inside
inter partitions.

### 5. Intra prediction

8 Y modes: DC, V, H, D45, D135, D116, D203, TM, each with
above/left neighbour mode contexts and boundary-pixel handling
(mode-dependent filtering of the reference samples above/left).
UV uses the same family (plus an MV-derived DC mode in inter
blocks), selected per partition by its own context model.

### 6. Inter prediction

LAST/GOLDEN/ALTREF reference selection (8 reference slots,
`refresh_frame_flags`, `frame_refs` f(3) + sign bias per ref),
single/compound prediction, new-MV / nearest-MV / MV-context
modes with neighbour MV prediction and MV clamping/filtering,
per-block switchable interpolation filter (8-tap, smooth, sharp,
regular, bilinear frame-level choices plus 8 subpel phases of
filter kernels), and motion-vector scaling when ref sizes
differ. Alt-ref invisible frames (`show_frame = 0`) and
superframe packing (trailing superframe index byte, marker
`0b110`) are part of the frame model a decoder must track even
to decode a single displayed frame correctly.

### 7. Transforms and coefficients

Transform sizes `4x4` to `32x32` (DCT and ADST variants chosen
per block, Hadamard on the 32x32 DC subblock), `tx_mode`
restricting allowed sizes, dequantization via
qindex→DC/AC quantizer tables (256-entry tables, scaled for
10/12-bit), and EOB-driven coefficient decoding with the
context tables in §3. Skip flags and lossless mode
(`base_q_idx == 0` forcing TX_4X4) interact with segmentation.

### 8. Segmentation and loop filter

8 segments with per-segment features (alternate quantizer and
loop-filter offsets, skip, reference-frame selection), a
segment map predicted from neighbours and updated by entropy
probabilities. The in-loop deblocking filter then runs over
block edges with level/sharpness/delta parameters from the
header, per plane. (There is no CDEF or restoration filter in
VP9 — those are AV1 features; VP9's only in-loop filter is this
deblocker.)

### 9. Color and output

Profiles 0–3 cover 8/10/12-bit, 4:2:0 / 4:2:2 / 4:4:0 / 4:4:4 /
RGB (CS_RGB, profiles 1/3), studio/full range, and BT.601/709/
SMPTE-170/240/2020 primaries signalling. A decoder must
normalise bit depth, upsample chroma (with the bitstream's
collocation assumptions), and convert YUV/RGB to the library's
`fc_image_t` formats. Reference-frame storage (up to 8 frames)
plus the superframe/alt-ref machinery above is required state,
not optional.

## Effort estimate vs VP8

| Aspect | VP8-class decoder | VP9 full decode |
|---|---|---|
| Header parsing | small literal header | larger, but still the easy part |
| Entropy syntax | 1 bool stream, modest tables | bool streams per tile + 4 frame contexts + in-stream prob updates |
| Block structure | 16x16 macroblocks, 4 intra modes | 64x64 superblock partition tree, 8 intra modes, compound inter |
| Transforms | 4x4 WHT/DCT only | 4x4–32x32 DCT/ADST/WHT, tx size signalling |
| Filters | loop filter only | loop filter + subpel interpolation kernel sets, segmentation |
| Constant tables | a few KB | tens of KB of probability/quantizer/filter tables |
| Reference state | 3 frames | 8 slots, alt-ref/superframes, MV scaling |

A clean-room scalar VP9 decoder is realistically 2–3x a VP8
decoder's code (≈8–15k lines including tables, vs ≈3–5k for
VP8), with the probability-table and MV/inter machinery
dominating both size and bug risk. libvpx's optimised decoder
is far larger. Testing needs are also heavier: the VP9
conformance/verification streams, per-feature crafted streams
(all profiles, tile counts, segment maps), and fuzzing of the
bool decoder and partition walker, none of which a probe can
validate.

## Recommendation

Keep VP9 at probe tier (as implemented) unless a product need
for pixel decode appears; if it does, budget for the bool
decoder + probability tables first (they gate everything),
then intra-only decode for profiles 0/1 as a milestone, with
inter/superframe support as a separate, larger step.
