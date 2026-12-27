# H.265/HEVC decoder evaluation

Status: stream probing is implemented (`fc_h265_probe` in
`src/video/fc_h265.c`): Annex B and hvcc NAL splitting, VPS/SPS/PPS
header parsing, coded dimensions after conformance-window crop, and
frame rate from SPS VUI timing. Frame decoding
(`fc_h265_decode_frame`) always returns `FC_ERR_UNSUPPORTED`.
No slice data is decoded.

## What a full decoder would require

These are the components of an H.265 decoder, in the order a picture
flows through them. None are exotic; the total is large because CABAC
sits underneath everything.

1. **Slice segment header parsing.** Slice type, POC derivation, the
   short/long-term reference picture sets (the same syntax the SPS
   probe already walks), reference picture list construction and
   reference picture marking (the decoded picture buffer, DPB:
   reorder buffer, bumping on output, "used for reference" flags,
   temporal sub-layer non-reference pictures), weighted prediction,
   temporal motion-vector prediction candidates, collocated picture
   selection. Errors here corrupt every following picture.

2. **CABAC arithmetic decoding.** The range coder itself is small
   (~150 lines), but the context models are not: roughly 150 context
   sets with initialisation tables (the spec's init tables are
   several hundred rows of (init-context, init-value) pairs that must
   be transcribed exactly), context increment tables per syntax
   element group, and per-CTU state reset rules. A single wrong init
   value desynchronises the whole slice. This is the largest
   correctness risk in the project, ahead of any algorithmic work.

3. **CTU traversal.** The coding tree unit quadtree (up to 64x64),
   split/merge/skip decisions, prediction unit partitioning
   (including asymmetric partitions for inter modes), intra/inter
   flag and transform-unit quadtree recursion. Tiles and wavefront
   parallel processing (WPP) change the traversal order and the
   CABAC/context availability rules (neighbouring CTUs above/left
   are unavailable across tile boundaries; WPP propagates state
   row to row).

4. **Intra prediction.** 35 directional modes for luma, DC/planar,
   the mode most-probable list, reference sample smoothing and
   filtering, chroma mode derivation from luma. Straightforward
   but mode-exact: the angular projection arithmetic must match the
   spec sample for sample.

5. **Inter prediction.** Motion vector prediction (AMVP candidates,
   merge/skip candidate list construction with its pruning rules),
   sub-sample interpolation filters (luma 7/8-tap, chroma),
   bi-prediction averaging with offset/clipping, weighted prediction
   (explicit and implicit). Merge candidate derivation is fiddly
   table-driven logic with many availability cases.

6. **Transforms and residual decoding.** Inverse transforms:
   4x4/8x8/16x32 integer DCT, DST for 4x4, plus the transform-skip
   path. Residual coefficient parsing from CABAC (last coefficient
   position, scan orders for the four context templates, significance/
   level/greater-than-1/greater-than-2 flags, Rice parameter update,
   sign hiding). This is the second-largest CABAC surface after the
   mode syntax.

7. **In-loop filters.** Deblocking (boundary strength, strong/weak
   filtering decisions per edge, pixel modifications), then sample
   adaptive offset (edge offset and band offset, CTU-level signalling
   and merge flags). Both operate across CTU boundaries, so the
   frame must be substantially complete before final output pixels
   exist; this rules out simple row-at-a-time output for filtered
   pictures.

8. **Scaling lists.** If the SPS carries explicit scaling lists
   (see the probe note below), the decoder must parse
   `scaling_list_data()` — 4 to 6 matrices of up to 64 coefficients
   with prediction/copy-from-previous logic — and apply them in the
   transform. The probe currently refuses such streams.

9. **Output colour conversion.** HEVC is natively YCbCr with
   8/10/12-bit depth and 4:0:0/4:2:0/4:2:2/4:4:4 chroma formats.
   The existing codebase outputs 8-bit RGB/gray. A decoder must map:
   bit-depth reduction (shift only if the container format is 8-bit —
   naive truncation darkens the image relative to a proper
   >> (depth-8) with the usual +rounding), chroma upsampling,
   YCbCr-to-RGB coefficients by colour description (BT.601/709/2020,
   full/limited range), and the `separate_colour_plane` case. This is
   mechanical but decides whether output matches ffmpeg's reference
   numerically.

10. **Error handling and conformance.** HEVC streams in the wild
    truncate, lose slices, and reference missing pictures. A robust
    decoder needs per-picture error concealment decisions (drop
    picture vs partial output) and must never read out of bounds on
    adversarial CABAC streams — CABAC state is driven directly by
    attacker-controlled bits, so every table index derived from the
    arithmetic decoder needs a bound argument.

## Estimated effort

For one experienced engineer working from the H.265 specification
alone (no reference-source copying):

| Component | Estimate |
|---|---|
| Slice header + reference picture management + DPB | 3-5 weeks |
| CABAC engine + context init tables | 2-3 weeks |
| CTU traversal, intra prediction | 2-3 weeks |
| Inter prediction (AMVP/merge, interpolation) | 3-4 weeks |
| Residual + inverse transforms | 2-3 weeks |
| Deblocking + SAO | 2-3 weeks |
| Colour conversion to 8-bit RGB | 0.5 week |
| Scaling lists, tiles, WPP | 3-5 weeks |
| Fuzzing, conformance stream debugging, optimisation | 4-8 weeks |
| **Total** | **~5-8 months** |

That range is for a correct, robust decoder, not a demo. A
subset decoder (no tiles/WPP, no scaling lists, single slice per
picture, no weighted prediction) could be made to decode typical
libx265 output in perhaps half that time, but would fail silently
or noisily on conformance streams and other encoders' output, and
the omitted pieces tend to be needed by the very next test file.

For comparison, the probe implemented in this wave (NAL splitting,
VPS/SPS/PPS parsing, VUI timing) is roughly 600 lines including the
bit reader, versus an estimated 8,000-15,000 lines for a full
decoder. Public decoders exist at that scale
(ffmpeg's HEVC decoder is ~10k lines; libde265 similar), which is
also a sanity check on the estimate.

## Why probe-only this wave

- The probe answers the container-level questions (codec, display
  dimensions, frame rate) that `fc_video` needs, with bounded,
  fuzzable parsing code (every read is bounds-checked; truncations
  and bit flips are exercised in the test).
- A decoder is a multi-month commitment. Starting it as one
  subagent deliverable in a parallel wave cannot produce a correct
  CABAC implementation, and an incorrect one would be worse than an
  honest `FC_ERR_UNSUPPORTED`: it would return wrong pixels with no
  error signal.
- The evaluation above is the deliverable that lets a later decision
  be made with the costs visible, including the option of licensing
  or integrating an existing BSD decoder, which at this size is
  likely cheaper than writing one.

## Recommendation order (if full decode is commissioned later)

1. CABAC engine + context tables, verified against hand-built
   streams with known syntax-element sequences. Everything depends
   on this being bit-exact.
2. Intra-only decode (I slices, no reference management beyond the
   current picture): CTU traversal, intra prediction, residual,
   transforms, deblock/SAO off initially. This validates CABAC and
   transforms on the smallest surface.
3. Deblocking + SAO.
4. Reference picture management + inter prediction. Largest step.
5. Tiles, then WPP, then scaling lists, then 10/12-bit and
   4:2:2/4:4:4 output formats.

## Probe limitations (current implementation)

- Explicit scaling lists in the SPS (`scaling_list_data_present_flag`
  set) return `FC_ERR_UNSUPPORTED` from the probe: the syntax to skip
  to the following fields is long and no fixture in this wave needs
  it (libx265's default is scaling lists off). Streams with the flag
  set but no explicit data probe normally.
- VPS parsing stops after `profile_tier_level`; the remaining
  sub-layer ordering, layer identity and extension fields are not
  read and RBSP trailing bits are not validated.
- PPS parsing stops after the first 16 syntax elements
  (`pps_deblocking_filter_disabled_flag`).
- SPS parsing stops after the VUI timing fields; HRD parameters and
  the remainder of VUI are not read. The reported frame rate is
  `time_scale / num_units_in_tick` reduced by gcd, whenever both
  timing fields are present and non-zero, regardless of the
  `fixed_frame_rate_flag` that follows the HRD block (it is not read).
  (The factor of 2 in the H.264 formula is a field-tick convention;
  HEVC ticks are picture intervals. Empirically, libx265 writes
  `time_scale=25, num_units_in_tick=1` for a 25 fps stream and
  ffprobe reports 25/1 for the raw stream, which the
  `/ num_units_in_tick` form reproduces and the H.264 form would
  report as 12.5 fps.)
- `profile_tier_level` skips the constraint-indicator area as a flat
  48 bits. The named/reserved breakdown varies by profile in the
  current specification but the total width is 48 bits, so the skip
  is exact for the profiles libx265 emits (verified against the
  fixture: level, dimensions and timing all parse to the encoder's
  known values).
- Conformance crop uses the progressive subsampling grid
  (`cropUnitX/Y` from chroma format); field-picture crop units from
  VUI `frame_field_info` are not accounted for. x265 progressive
  fixtures are unaffected.
