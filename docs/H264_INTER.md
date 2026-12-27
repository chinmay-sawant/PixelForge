# H.264 inter decoding. What remains after the P-slice probe

The intra decoder in `src/video/fc_h264.c` decodes I slices and
returns `FC_ERR_UNSUPPORTED` for P and B slices.
`src/video/fc_h264_p.c` is a separate evaluation probe. It parses
the first P slice of an access unit and reports macroblock types
and motion vectors for the first macroblock row. It does not
reconstruct pixels.

This note records what a full inter decoder still needs, what the
probe already proves, and how the work could be wired in later.
Nothing here changes the existing decode API.

## What the probe covers

The probe is a compact, self-contained reimplementation. It
duplicates the bit reader, NAL splitting (Annex B and AVCC),
SPS/PPS parsing, and the CAVLC tables from the intra decoder,
because the task for this wave was to avoid touching
`fc_h264.c`. A real integration should share that code instead of
keeping two copies.

Covered syntax, for CAVLC P slices:

- SPS fields needed to reach slice data: dimensions in
  macroblocks, `log2_max_frame_num`, picture order count type,
  `max_num_ref_frames`, `frame_mbs_only`. Scaling lists in
  high-profile SPS records are skipped, not stored.
- PPS fields: entropy mode (must be CAVLC), `pic_order_present`,
  default reference counts, `weighted_pred_flag`, initial QP,
  deblocking control presence, redundant picture count presence,
  and `transform_8x8_mode_flag` when trailing fields exist.
- Slice header for P slices: `num_ref_idx_active_override_flag`,
  the list 0 count it selects, `ref_pic_list_reordering_flag_l0`
  (entries are rejected), the weighted prediction table when
  `weighted_pred_flag` is set (parsed and skipped),
  `dec_ref_pic_marking` (adaptive memory management is rejected),
  `slice_qp_delta`, and deblocking fields (parsed, values ignored).
- Macroblock layer for the first row only: `mb_skip_run` runs,
  P_L0_16x16, P_L0_L0_16x8, P_L0_L0_8x16, P_8x8, P_8x8ref0, and
  the intra types inside a P slice (I_NxN, I_16x16, I_PCM).
  For `P_8x8` it reads the four `sub_mb_type` values first, then
  one reference index per 8x8 sub-macroblock, then the motion
  vector differences of every sub-partition (8x8, 8x4, 4x8, 4x4),
  matching the syntax order in clause 7.3.5.
- Reference indices are `te(v)` ( clause 7.3.5). With one active
  reference there is no syntax. With two, `te(v)` is a single
  inverted bit. With more, it is `ue(v)`.
- Motion vector differences are `se(v)` in CAVLC. One early
  assumption worth correcting here: `mvd` does not use the
  coeff_token style CAVLC tables. Those tables are for residual
  coefficients. The probe uses `se(v)`, and the fixture check
  below confirms that choice.
- Motion vector prediction follows clauses 8.4.1.1 (P_Skip),
  8.4.1.3 (directional predictors for 16x8 and 8x16 partitions),
  8.4.1.3.1 (median predictor, including the rule that copies
  neighbour A to B and C when both are unavailable), and
  8.4.1.3.2 (replacing an unavailable C with the top-left
  neighbour D). Neighbours carry a reference index, so the
  median step counts how many neighbours match the current
  partition reference index.
- Residual parsing is complete enough to stay bit-aligned for
  the whole first row. `mb_qp_delta`, coded block pattern, luma
  and chroma DC and AC blocks are all consumed with the clause
  9.2 tables, including the suffix length adaptation that
  depends on level magnitudes. Levels are discarded. The
  `nC` values used to pick coeff_token tables come from a
  non-zero count grid over the first row.

Rejected inputs return `FC_ERR_UNSUPPORTED` instead of wrong
results: CABAC streams, 8x8 transform mode, multiple slice
groups, field pictures, reference list reordering entries,
adaptive memory management, and a first P slice that does not
start at the first macroblock. Truncated or malformed input
returns clean errors. The probe was run under ASan and UBSan.

## Validation against ffmpeg

The test fixture is the first two access units of a 128x96
scrolling testsrc2 stream encoded with x264 as baseline profile,
CAVLC, no B frames, GOP 12 (`tests/test_h264_p.c` has the exact
ffmpeg command). The P frame is 1379 bytes.

Expected motion vectors were taken from libavcodec motion
vector side data, the data behind `export_mvs`, for that P
frame. The `ffprobe` build in the development environment
prints the side data type but does not expand the vector
entries, so the entries were read through libavcodec directly
in /tmp during development. That is the same exported data,
not a second decoder.

First row, top-left partition per macroblock, in quarter-pel
units:

| MB | MV from export_mvs | Probe report |
| --- | --- | --- |
| 0 | (12, 0), 16x16 | (12, 0), type 0 |
| 1 | (12, 0), 16x16 | (12, 0), type 0 |
| 2 | (12, 0), 8x8 top-left | (12, 0), sub type 8x8 |
| 3 | (12, 0), 16x16 | (12, 0), type 0 |
| 4 | (13, 0), 16x8 top | (13, 0), type 1 |
| 5 | (12, 0), 16x16 | (12, 0), type 0 |
| 6 | (12, 0), 16x16 | (12, 0), type 0 |
| 7 | no MV entry (intra) | (0, 0), I_NxN type 5 |

MB4 is the useful check. Its predictor in the first row is the
left neighbour (12, 0), because the neighbours above are
unavailable. The coded difference is +1, giving (13, 0). A
predictor that defaulted to zero would report (1, 0) and fail.
MB2 checks the 8x8 path: its top-left partition is an 8x8
sub-partition, and the partitions after it have to be parsed
correctly for MB3 to MB6 to line up. MB7 has no motion vector
in the exported data and the probe reads it as an I_NxN
macroblock at the wrapped scroll edge, which agrees.

One table note for whoever integrates this. The
`coeff_token_len` copy in `fc_h264.c` stops at symbol 51 in
the nC >= 8 table (TotalCoeff 12), leaving symbols 52 to 67
with length zero. The clause 9.2 table has all 68 entries at
length 6, and the fixture needs them: one block in the first
row uses TotalCoeff 14 with nC 11. The probe's copy has the
missing final row restored. The shared intra table should
get the same fix, since an I slice block with nC >= 8 and
TotalCoeff >= 13 would fail to decode there too.

Two limits on this validation. The embedded test covers one
P frame of one x264 stream, first row only. And it validates
the reported top-left partition of each macroblock plus bit
alignment to the end of the row. It does not validate the
motion vectors of the lower and right partitions against
exported data in the test, although those partitions are
parsed and their vectors feed the predictor chain in their
own bands. During development the same probe was also run
under a throwaway harness in /tmp against three more x264
streams (plain testsrc2, scrolling testsrc, and a moving box
on white). The first-row top-left vectors matched the
exported data in all three, including a (12, -8) first
macroblock in the scrolling testsrc stream and the all-skip
first row of the moving box stream, which confirms the
first-row P_Skip result of (0, 0). Those streams are not
embedded in the test suite.

## What full P decoding still needs

Parsing is done for the first row. Turning P slices into
pixels needs the rest of the inter machinery.

Reference picture management comes first. A P slice predicts
from list 0, which the decoder has to build from previously
decoded pictures. That means keeping decoded pictures in a
decoded picture buffer, applying the marking rules from the
slice headers (the common sliding window case, plus the
adaptive mode the probe rejects), and handling IDR resets,
frame numbers, and picture order counts. The current intra
API is stateless, one access unit in, one image out. Inter
decode cannot work that way, because a P picture needs the
previous picture retained.

Motion compensation is the pixel work. For each partition,
samples are copied from the reference picture at the motion
vector position, with interpolation at half and quarter pel
offsets. Luma uses a 6-tap filter for half-pel positions and
an 8-tap filter for quarter-pel positions derived from those
half-pel samples. Chroma uses bilinear interpolation at
eighth-pel positions, which fall out of the luma vector by
halving. Rounding, clipping, and edge extension all follow
clause 8.4.2. This is a few hundred lines plus careful tests
against ffmpeg reference frames, including vectors that point
outside the reference picture.

Residual reconstruction can reuse the intra path. The levels
this probe throws away become dequantised coefficients,
inverse transformed, and added to the motion compensated
prediction instead of to an intra prediction. The intra
decoder already has dequantisation, the 4x4 inverse transform,
and the colour conversion. Inter residual parsing differs in
the coded block pattern mapping (the inter table is already
in the probe) and in that there is no intra prediction mode
syntax for inter macroblocks.

Weighted prediction is optional in most streams and the probe
already parses and skips the weight table. Applying it means
scaling and offsetting the prediction per reference picture
before adding the residual, for luma and chroma. It is a
small amount of arithmetic once motion compensation exists,
but it needs its own tests because x264 turns it on readily
at higher quality settings.

Deblocking for inter pictures is separate work, owned by
another agent in this wave. The intra decoder currently
accepts only pictures with deblocking disabled and the probe
ignores deblocking fields entirely. A pixel correct inter
decoder needs the filter applied between macroblocks of the
decoded picture, with boundary strength derived from motion
vector differences and reference indices of neighbouring
partitions, which is more state than the intra filter needs.

CABAC inter decoding is the largest remaining block. The
probe rejects CABAC outright. The intra decoder has a CABAC
engine for I slices. P slices add context models for skip
flags, reference indices, motion vector differences, coded
block patterns, and sub-macroblock types, plus the P and B
slice context initialisation tables. None of that exists yet.

B slices are a further step again: two prediction lists,
direct mode (spatial and temporal), bi-predictive partitions,
and list reordering that is common rather than rare. Nothing
in the probe helps there beyond the bit reader and the
neighbour predictor structure.

Two smaller gaps sit inside the P scope. The probe parses
only the first row, so a decoder needs the neighbour grids
extended to full height, including macroblocks above the
current row for prediction and residual `nC` derivation.
And `mb_field_decoding_flag` syntax for MBAFF pictures is
not handled, deliberately, since field pictures are a
separate feature from inter prediction itself.

## Effort estimate

Rough sizes, based on the existing intra decoder as the base:

- Stateful decoder shell with a decoded picture buffer and
  sliding window marking: 300 to 500 lines, plus API design
  and tests. The risk is not the line count, it is getting
  picture lifetime and error recovery right.
- Motion compensation (luma 6-tap and 8-tap, chroma bilinear,
  edge handling): 300 to 500 lines. Test material needs
  fractional pel vectors in both directions, which the
  scrolling fixture already produces.
- Inter residual reconstruction reusing intra dequant and
  transform code: 200 to 300 lines of adaptation.
- Weighted prediction: about 100 lines once motion
  compensation lands.
- CABAC inter context models: 500 lines or more, mostly
  tables and context selection rules.
- Deblocking for inter pictures: another agent's estimate,
  but the boundary strength derivation is the hard part.

A CAVLC P decoder that matches ffmpeg reference frames on
scrolling and testsrc material looks like one to two focused
weeks of work in this codebase. CABAC inter on top of that is
comparable again.

## Proposed API shape

Inter decoding needs state across calls, so the stateless
`fc_h264_decode_frame` cannot grow it cleanly. A future
stateful decoder could look like this:

```c
typedef struct fc_h264_decoder fc_h264_decoder_t;

fc_status_t fc_h264_decoder_create(fc_h264_decoder_t **out);
void fc_h264_decoder_destroy(fc_h264_decoder_t *dec);
/* Feed one access unit. Decoded pictures are returned in
 * presentation order through out, which the caller destroys.
 * Pictures still buffered for reordering stay inside. */
fc_status_t fc_h264_decoder_push(fc_h264_decoder_t *dec,
                                 const uint8_t *data, size_t len,
                                 const uint8_t *codec_private,
                                 size_t cp_len, fc_image_t **out);
fc_status_t fc_h264_decoder_flush(fc_h264_decoder_t *dec,
                                  fc_image_t **out);
```

The decoder would own SPS and PPS state, the decoded picture
buffer, and reference lists. `push` would route by slice type:
I slices decode through the existing intra path into a
decoded picture, P slices decode through the new inter path
reusing the probe's syntax parsing, and the result is marked
as a reference if the NAL header says so. Output happens when
a picture is complete and no later picture can be inserted
before it, which for baseline streams without B frames is
simply the previous picture. Calling `flush` at end of stream
releases any buffered pictures in order.

This matches how the probe would be wired in. The probe's
header and macroblock parsing become the front half of the
P slice decoder. Its first-row neighbour grid becomes a
full-frame grid. Its discarded residual levels become the
input to dequantisation. The duplicated readers would be
replaced by calls into the shared code in `fc_h264.c`, and
this file would then mostly disappear.

One design point to settle early: errors mid-stream. A
damaged P slice leaves the reference buffer in an unknown
state, because later pictures predict from it. The decoder
should report the error, mark the affected picture as
unusable, and resynchronise at the next IDR. Silently
continuing with a corrupted reference produces plausible
looking wrong pictures, which is worse than an error.

## Recommendation

Do the CAVLC path first, behind the stateful API, against
ffmpeg reference frames. The probe suggests the syntax work
is the smaller half. The picture buffer and motion
compensation are where the time goes, and they are testable
independently: motion compensation can be checked on skip
macroblocks alone, where the output is a pure copy from the
reference picture and any error is visible immediately.
