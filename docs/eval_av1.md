# AV1 Evaluation

Evaluation-tier support only: `fc_av1_probe` walks the OBU stream and parses
sequence headers far enough to report coded dimensions (and a frame rate
when the stream carries one). `fc_av1_decode_frame` always returns
`FC_ERR_UNSUPPORTED`. This document records what is implemented, what was
measured against a real fixture, and what a full decoder would require.

## Implemented (`src/video/fc_av1.c`, `include/framecore/fc_av1.h`)

### OBU walk

The low-overhead bitstream format (§4) is walked OBU by OBU:

- Header byte: `forbidden` bit must be 0, 4-bit type, `extension_flag`,
  `has_size_field`, reserved bit must be 0. With the extension flag, the
  extension header byte carries temporal_id (3 bits) and spatial_id (2
  bits); its reserved 3 bits must be 0. Violations are `FC_ERR_INVALID_FORMAT`.
- Size, when present, is AV1 leb128: 7 payload bits per byte, little-endian
  groups, high bit continues, at most 8 bytes. A continuation bit on the 8th
  byte is `FC_ERR_INVALID_FORMAT`; running off the end of the buffer mid-leb128
  or a declared size beyond the remaining bytes is `FC_ERR_TRUNCATED`. Without
  a size field the OBU extends to the end of the buffer.
- Types 2 (temporal delimiter), 5 (metadata) and 15 (padding) are skipped.
  Reserved types (0, 7–14) are skipped by size when a size field is present
  and rejected with `FC_ERR_INVALID_FORMAT` otherwise.
- The walk stops at the first frame header (3), frame (6), or tile group (4)
  OBU. Tile group is treated as frame-bearing because in a temporal unit it
  only follows a frame header; stopping there is the same observable point.
  The uncompressed header inside a frame header OBU is not parsed.
- If several sequence headers appear before the stopping OBU, the last one
  wins. Reaching the end of the buffer with a sequence header collected is a
  successful probe; reaching a frame-bearing OBU (or the end) with none is
  `FC_ERR_INVALID_FORMAT`.

### Sequence header (§5.5.1)

An MSB-first bit reader parses, in spec order:

- `seq_profile` (3, values above 2 rejected), `still_picture`,
  `reduced_still_picture_header`.
- Reduced path: timing info, decoder model info, initial display delay and
  the operating-point list are inferred (one operating point, idc 0);
  `seq_level_idx[0]` is read (5 bits) and a `seq_tier[0]` bit follows iff the
  level index is greater than 7.
- Non-reduced path: `timing_info_present`; when set, `num_units_in_tick` (32),
  `time_scale` (32), `equal_picture_count`, and when equal,
  `num_ticks_per_picture_minus_1` as uvlc. `decoder_model_info_present` when
  timing info is present, with its `buffer_delay_length_minus_1` (5),
  `num_units_in_decoding_order_minus_1` (32) and
  `frame_presentation_time_length_minus_1` (4) fields. Then
  `initial_display_delay_present`, the operating-point count (5 bits + 1),
  and per operating point: `operating_point_idc` (12), `seq_level_idx` (5)
  with a tier bit iff above 7, optional decoder-model parameters
  (`decoder_buffer_delay`/`encoder_buffer_delay` at `buffer_delay_length`
  bits each plus `low_delay_mode_flag`) when a decoder model is present, and
  optional `initial_display_delay_minus_1` (4) — implied present when the
  `initial_display_delay_present` flag is set and the operating point idc is
  0, otherwise gated by a per-point present bit.
- `frame_width_bits_minus_1`/`frame_height_bits_minus_1` (4 each) and the
  `max_frame_width_minus_1`/`max_frame_height_minus_1` fields at those widths.
  Parsing stops here; `frame_id_numbers_present` and everything after it
  (superblock size, filter/intra tool toggles, order hints, render size,
  color config, film grain) is not read.

Dimensions are the sequence header's maximum coded size. Individual frames
can be smaller (frame size override, render size cropping), so these are
upper-bound coded dimensions, which is what `fc_video_stream_info_t`
reports for a probe. Sizes beyond `FC_IMAGE_MAX_DIMENSION`/
`FC_IMAGE_MAX_PIXELS` are `FC_ERR_INVALID_FORMAT`.

Frame rate: reported only when timing info is present,
`equal_picture_count` is set, and both timebase fields are non-zero. It is
`time_scale / (num_units_in_tick * num_ticks_per_picture)` reduced by gcd
and reported as `fps_num`/`fps_den`; if the reduced values still overflow
`uint32_t`, fps is reported as unknown (0/0) rather than saturated.
Otherwise fps is 0/0.

### Containers and av1C

The probe consumes a raw OBU stream. ISO-BMFF AV1 samples are
length-prefixed OBUs (optionally preceded by temporal delimiters in the
sample data) and their configuration lives in an
`AV1CodecConfigurationRecord` (av1C), which is not an OBU stream — among
other things its embedded `sequence_header_obu` has no OBU header and its
length is an explicit field. Since `fc_av1_probe` has no codec-private
parameter, a container layer that wants probing must extract
`sequence_header_obu` from av1C (and/or synthesize a stream of
TD + sequence header + samples) and pass that. Streams that rely solely on
an external sequence header (no in-band sequence header OBU before the
first frame) fail the probe with `FC_ERR_INVALID_FORMAT` by design.

## Fixture measurements

Generated under lock with the system ffmpeg (7.0.2-static, libaom enabled):

```
ffmpeg -y -f lavfi -i testsrc2=size=160x120:rate=10:duration=0.4 \
       -c:v libaom-av1 -lag-in-frames 0 -cpu-used 8 -crf 40 \
       -pix_fmt yuv420p -f obu /tmp/av1_160.obu
```

(ffmpeg's libaom wrapper caps `-cpu-used` at 8; the aomenc CLI's speed 10
setting has no equivalent here. The `.obu` muxer is named `obu`; there is no
`av1` muxer in this build.) The file is 3930 bytes: four temporal units,
each a temporal delimiter OBU, a 12-byte sequence header OBU (first unit
only), and a frame OBU. The first temporal unit (1675 bytes) is embedded in
`tests/test_av1.c`.

Independent parse of that sequence header: profile 0, still_picture 0,
reduced_still_picture_header 0, timing_info_present 0 (so no fps — the
probe correctly reports 0/0, even though ffprobe shows 25 fps from the
container-side default for raw OBU), initial_display_delay_present 0, one
operating point with idc 0 and seq_level_idx 0, frame_width_bits 8,
frame_height_bits 7, max_frame_width_minus_1 159, max_frame_height_minus_1
119. `fc_av1_probe` reports 160x120, fps 0/0, matching ffprobe's
width/height/profile. 81 checks pass in the standalone test, including:

- reduced-still-picture and timing/decoder-model/initial-display-delay
  synthetic sequence headers built bit-by-bit from §5.5.1 (64x48 reduced
  with level 9 exercising the tier bit; 80x60 with two operating points
  exercising every conditional read before the size fields, reporting
  fps 15000/1);
- reserved/forbidden header bits, reserved extension bits, leb128 past
  8 bytes, declared size past the buffer, truncated sequence header bits,
  frame-before-sequence-header, reserved type without size;
- walks skipping a sized reserved OBU, a duplicated sequence header plus a
  padding OBU, and an extended sequence header OBU.

Confidence note: the non-reduced path is validated against a real libaom
encode. The reduced path follows the spec's inferred-field list exactly as
the non-reduced path does, but it is only validated against a hand-built
bitstream written from the same reading of §5.5.1 — libaom through ffmpeg
does not emit reduced-still-picture headers for video. Before relying on
still-picture (AVIF) probing, confirm against a real AVIF/av1C fixture.
The tier rule is the same on both paths: `seq_tier` is present iff
`seq_level_idx > 7` (level 4.0 and above); level index 7 (3.3) is the last
tierless level, there is no special case at 7 in the syntax.

## What full decoding would require

AV1 is the largest of the codecs evaluated for FrameCore by a wide margin —
larger than H.265 or VP9. dav1d-class decoders run to tens of thousands of
lines of C before assembly; a clean-room implementation is a multi-month
effort with the AOM conformance vectors (thousands of test streams) as the
acceptance bar. None of the following exists in this repo today:

### Entropy decoding (§9)

- A multi-symbol boolean arithmetic decoder: 15-bit-probability CDFs,
  adaptive probability updates with spec update-rate tables, a byte reader
  with bit reservoir and renormalization, literal (uniform) decoding paths,
  and per-tile independent decoder state. The spec defines on the order of
  hundreds of CDF tables (partition, skip, intra/inter mode, uv mode, angle
  delta, coefficient contexts, motion vector contexts, and more), each
  typically with several context tiles. Transcribing these init/update
  tables correctly is most of the sheer volume.
- Tile header parsing: tile start/end boundaries, context tile counts,
  explicit tile sizes in bytes, and the uniform-spacing computation.

### Frame header (§5.11)

The uncompressed header is the single largest syntax structure in AV1:
frame size and render size, `frame_id` and delta frame ids, order hints,
error-resilient mode, `disable_cdf_update`, screen content tools, reference
frame selection/refresh and long-term references, buffer-removal timing,
primary reference frame, refresh-frame flags and per-reference order hints,
showable/show-existing frame handling. Then per-frame tool configuration:
quantization parameters, segmentation parameters (8 segments x 8 features),
delta-Q, loop filter parameters (including segmentation-driven loop filter
delta mapping), CDEF parameters, loop restoration unit sizes and filter
types, super-resolution parameters, interpolated filter selection, transform
mode, skip mode, warped motion, reduced transform set, and global motion
parameters (affine matrices per reference). A decoder must implement all of
it to parse interoperably.

### Block decoding (§8, §6)

- Recursive partitioning (128x128 superblocks split down to 4x4, including
  rectangular and asymmetric splits) with context-coded decisions.
- Intra prediction: 13 directional modes with angle delta, smooth modes,
  Paeth, luma-mode-derived chroma modes, CFL (chroma from luma) prediction,
  and intra block copy with motion-vector prediction from neighbors.
- Inter prediction: single and compound reference prediction (including
  masked/wedge compound), reference motion-vector candidates and
  differential coding against large range/fraction tables, fractional-pel
  interpolation filter switching, global and local (per-block affine) warped
  motion, and motion-vector stacking for intra-frame MV prediction.
- Transform and coefficients: rectangular transform sizes, DCT/ADST/
  identity/flip-ADST selection, context-coded coefficient level parsing
  (EOB groups, base/range level tables, sign bits, DC sign handling) and
  dequantization with per-segment/per-block QIndex adjustments.

### Reconstruction and post-processing (§5.12, §7)

- Prediction/residual combination, intra edge rules, and the reference frame
  store: up to 8 reference buffers with refresh masks, order-hint-based
  tracking, reference scaling, and the motion field that later frames read.
- Loop filter (deblocking, simple and sharp, H and V, with per-block
  segmentation deltas), CDEF (constrained directional enhancement search
  over 8 directions with quantization-dependent padding), and loop
  restoration (Wiener and sub-sampled/self-guided projection filters with
  per-unit filter derivation).
- Film grain synthesis: per-frame grain parameters, a 512-entry random
  table from the spec, luma/chroma scaling functions, and optional overlap
  blending. Skipping grain changes output pixels on grain-flagged streams.

### Color and output

Profiles 0–2, 4:2:0/4:2:2/4:4:4 and monochrome, 8/10/12-bit depth, full or
limited range, the color config (primaries/transfer/matrix including the
identity matrix, chroma sample position, separate UV delta Q). Frames can
also be super-resolved and cropped to render size. Mapping any of that to
`fc_image_t` formats (8-bit RGBA/BGRA/RGB24, gray) needs the matrix/range/
bit-depth conversion stack, which does not exist yet for 10/12-bit sources.

### Operating points and still pictures

Multi-operating-point streams require selecting the operating point to
decode (temporal/spatial idc filtering of OBUs is also part of the extension
header semantics this probe ignores). Still pictures use the reduced header
path and may be monochrome-chrome 4:4:4 — simpler at the frame level, but
they still require the full intra entropy, prediction, transform and
filter stack; there is no cheap "intra-only subset" that avoids the CDF
machinery.

## Recommendation

Keep AV1 at probe tier. If decoded AV1 output becomes a product
requirement, the realistic options are (a) link or dlopen an existing
decoder (libdav1d or libaom) behind `fc_av1_decode_frame`, accepting the
dependency, or (b) fund a clean-room decoder as a standalone multi-month
project validated against the AOM conformance suite. A from-scratch
in-tree decoder should not be attempted as a side task.
