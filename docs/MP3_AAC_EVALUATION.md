# MP3 / AAC Evaluation

## MP3

### Scope implemented (`src/audio/fc_mp3.c`)

Clean-room MPEG Layer III decoder written from the ISO/IEC 11172-3 and
13818-3 decoding structure (frame/side-info syntax, Huffman trees as
spec constants, scalefactor partitions, requantization, stereo
processing, reordering, alias reduction, IMDCT, 32-subband polyphase
synthesis). Implemented subset matches `include/framecore/fc_mp3.h`:

- MPEG-1, MPEG-2 and MPEG-2.5 Layer III, mono / stereo / joint stereo
  (MS and intensity), CBR and VBR frame walking.
- Bit reservoir (`main_data_begin`), CRC-header skipping (CRC value is
  not verified), `scfsi` reuse in granule 2.
- All standard Huffman tables (big-value trees 1–3, 5–13, 15, 16–23
  sharing tree 16, 24–31 sharing tree 24; tables 4/14 are unused and
  rejected if selected), escape (`linmax`) handling, both count1
  tables; tables 16–23/24–31 differ only in linbits.
- Scalefactors: MPEG-1 `slen1/slen2` table, LSF four-partition
  `slen1..4` decoding including the right-channel intensity mapping
  (`scalefac_compress >> 1`, `intensity_scale` = low bit) and the
  LSF-implied `preflag`; `pretab` applied for long blocks.
- Requantization with `pow(|is|, 4/3)`, short-block
  `subblock_gain`, and `scalefac_scale` multiplier.
- Stereo: MS for `mode_extension` bit 1, intensity for bit 0 (bound =
  last right-channel band with a non-zero line — per short window —
  that does not carry the illegal intensity position; top band reuses
  the previous band's position). MPEG-1 intensity gains are
  `tan(pos*pi/12)` ratios; LSF gains use the `2^(-1/2)` / `2^(-1/4)`
  steps from `intensity_scale`; illegal positions fall back to MS or
  independent channels.
- Short-block reordering, alias-reduction butterflies (all boundaries
  for long blocks, boundary 0–1 for mixed blocks, 0–3 at 8 kHz LSF),
  IMDCT with normal/start/stop/short windows, overlap-add, frequency
  inversion, and the synthesis filterbank (window `D` generated from
  the 257 spec values scaled by 1/65536 with the `512-i` sign rule).
  Output is clipped/rounded S16 interleaved.
- Xing/Info first frame: detected at the computed main-data offset,
  counted for reservoir timing (its main data is appended) but its
  samples are not emitted. No LAME delay/padding trim is applied, so
  decoded output starts with the encoder delay (1105 samples for the
  ffmpeg/LAME fixtures below); callers/tests must align.
- ID3v2 tags skipped (synchsafe size, optional footer). ID3v1 trailer
  fills probe metadata (title/artist/album/year/comment, with the
  28-byte comment form when byte 125 is zero and byte 126 non-zero).
- Probe counts frames by walking frame lengths (excluding a Xing
  frame) and reports S16/16-bit info.

### Unsupported / error behaviour

- Layer I and Layer II streams: `FC_ERR_UNSUPPORTED` from both probe
  and decode.
- Free-format headers (bitrate index 0): `FC_ERR_UNSUPPORTED`.
- Reserved bitrate index 15, reserved version/layer/sample-rate:
  `FC_ERR_INVALID_FORMAT` (no valid frame), treated as stream damage
  mid-stream.
- Frames extending past the effective end (excluding an ID3v1
  trailer): `FC_ERR_TRUNCATED`, no partial buffer returned.
- `big_values > 288`, window-switching with `block_type` 0, unused
  Huffman tables 4/14 when selected: `FC_ERR_INVALID_FORMAT`.

### Validation (ffmpeg/libmp3lame fixtures, reference decode to s16le)

All fixtures are ffmpeg `libmp3lame` encodes of 0.5 s sines (or noise);
reference PCM is ffmpeg's decoded output (delay-trimmed). Correlation
is the best-shift cosine similarity over a steady segment; the best
shift for every fixture is +1105 samples (our output delayed by the
encoder delay we deliberately do not trim).

| Fixture | Format | Result |
|---|---|---|
| `mono1.mp3` | MPEG-1 mono 44100, 128k CBR, 440 Hz | correlation 1.000000 at +1105; segment RMS/peak/ZC identical to reference (2750.42 / 3891 / zc-rate 0.020003) |
| `stereo.mp3` | MPEG-1 stereo 44100, 128k, joint stereo (MS in 2 frames), 440/880 Hz | correlation 1.000000 both channels at +1105; full-buffer RMS −4.5% vs trimmed reference (encoder-delay silence, expected) |
| `mono2.mp3` | MPEG-2 mono 22050, VBR (≈32k audio frames), 440 Hz | correlation 1.000000 at +1105; full-buffer RMS −6.8% vs trimmed reference |
| `stereo_noise.mp3` (not embedded) | MPEG-1 stereo 64k white noise, MS in all frames | correlation 1.000000 both channels |
| `stereo_mpeg2.mp3` (not embedded) | MPEG-2 stereo 22050, MS in all frames | correlation 1.000000 both channels |
| `layer2.mp2` | Layer II 128k | `FC_ERR_UNSUPPORTED` (probe and decode) |
| `clicks.mp3` (not embedded) | MPEG-1 mono 44100, 128k, decaying 3 kHz click train (many pure short blocks) | correlation 0.999358 at +1105; segment RMS ratio 0.99927 |
| `vbr.mp3` (not embedded) | MPEG-1 mono 44100, VBR (`-q:a 2`), 440 Hz | correlation 1.000000 at +1105 |
| `m25.mp3` (not embedded) | MPEG-2.5 mono 11025, 32k, 440 Hz | correlation 1.000000 at +1105 |
| `m8k.mp3` (not embedded) | MPEG-2.5 mono 8000, 24k, 440 Hz | correlation 1.000000 at +1105 |

The embedded test (`tests/test_mp3.c`) asserts: probe fields; mono
correlation > 0.9 against the first 8192 reference samples with offset
search in [-1500, 1500] (measured 1.000000 at +1105); aligned-segment
RMS within 5%, peak within 15%, zero-crossing rate within 3% (all
measured exact); stereo per-channel RMS within 10% (measured −4.5%);
MPEG-2 RMS within 10% (measured −6.8%); Layer II and free-format
rejection; garbage/truncated/empty/NULL rejection; ID3v2-prefixed
decode byte-identical to the bare stream; ID3v1 probe metadata;
200-flip mutation sweep. Verified standalone with gcc and clang
under ASan+UBSan (`-Wall -Wextra -Werror`) including the mutation
sweep, and through the CMake `fc_mp3` target. An independent
re-verification (second agent, same fixtures regenerated with a
newer ffmpeg build) reproduced correlation 1.000000 / RMS ratio
1.00000 on MPEG-1 mono/stereo, MPEG-2 mono/stereo, MPEG-2.5
11025 Hz and 8000 Hz, and VBR; a 7000-case randomized mutation
sweep (bit flips plus truncations, both decode and probe, under
ASan/UBSan across mono/stereo/LSF fixtures) is clean. That sweep
found and fixed one leak: `fc_mp3_scan` returned
`FC_ERR_UNSUPPORTED` mid-stream without freeing its frame array.

Table confidence: high. The Huffman trees, scalefactor-band widths,
slens, pretab, alias coefficients and synthesis-window values are
ISO/IEC 11172-3 / 13818-3 spec constants; they were cross-checked
against the observed bitstreams (e.g. side-info field sanity across
all fixture frames constrains layout, `count1table_select` position
inside the per-channel loop, mono `scfsi` presence, LSF partition
alignment) and are validated end-to-end by the exact-match
correlations above, which would collapse if any exercised table,
window or ordering were wrong. Pure short blocks, start/stop
windows and MS paths are exercised by the fixtures (onset granules,
the click train and the noise fixture); correlation ~1.0 in those
segments covers them. Mixed blocks (`block_type` 2 with
`switch_point` 1) were not produced by any local libmp3lame encode
tried (sines, AM bursts, click trains, gated HF, noise), so the
mixed long/short IMDCT path is implemented from the spec but not
fixture-validated.

### Remaining / not validated

- Intensity stereo: implemented from the spec (MPEG-1 tan ratios,
  LSF power-law gains, illegal-position fallback, per-window bounds,
  top-band position reuse) but no fixture was found that the local
  libmp3lame build encodes with `mode_extension` bit 0 set (tried
  48k/64k stereo, noise, high-frequency and MPEG-2 stereo encodes;
  LAME used plain joint or MS only). The path is therefore
  unit-unvalidated by audio comparison; treat as spec-derived,
  pending a fixture from an encoder that emits intensity bands.
- `scfsi` copy for granule 2 when the two granules use different
  block types (long vs short/mixed): copies by matching slot kind
  and falls back to 0 where the previous granule has no such slot.
  Encoders normally only set `scfsi` for matching long granules
  (covered); the mixed-type case is not fixture-validated.
- CRC-16 in protected frames is skipped, not verified; damaged CRC
  payloads decode as-is.
- No LAME/Xing delay/padding trim and no Xing frame-count based
  length reconciliation: output length is
  `audio_frames * samples_per_frame`, which for LAME files includes
  encoder-delay samples at the head (and padding at the tail).
- APEv2 or other trailing tags after the last frame are handled only
  by resynchronisation failure (they end the scan successfully);
  a trailing tag containing a byte pattern that parses as a valid
  frame header with a plausible length could be miscounted.
- MPEG-2.5 at 12000 Hz is implemented from the spec tables but not
  fixture-validated (11025 Hz and 8000 Hz are validated above,
  including the 8 kHz alias-reduction span).
- Performance is a straightforward scalar implementation (`pow` per
  non-zero spectral line, direct IMDCT/synthesis matrixing); no
  benchmarks were run for this milestone.

### Checklist evidence summary for Phase 7 (MP3 half)

- Parser/probe: complete (rate/channels/frames, ID3v2 skip, ID3v1
  meta, Xing handling, Layer I/II + free-format rejection).
- Decoder: bit-exact (to float rounding) against ffmpeg on MPEG-1
  mono/stereo/MS and MPEG-2 mono/stereo fixtures; segment stats
  identical, correlation 1.000000.
- Known gaps: intensity-stereo and mixed-block audio paths are
  implemented from the spec but not fixture-validated (no encoder
  output with `mode_extension` intensity bits or mixed blocks was
  obtainable from the local libmp3lame; pure short blocks and MS
  are validated). MPEG-2.5 12000 Hz unvalidated.

## AAC

### Scope implemented (`src/audio/fc_aac.c`)

Clean-room ADTS AAC LC decoder written from the ISO/IEC 14496-3
structure (ADTS headers, raw_data_block syntax elements, ICS info,
section/scalefactor data, pulse/TNS syntax, spectral Huffman data,
inverse quantization, inverse TNS, MDCT filterbank with
overlap-add). Spectral/scalefactor Huffman codebooks, scalefactor
band offsets and TNS reflection tables are reproduced as normative
constant tables; all parsing and decoding logic is original.
IMDCT is computed with the public `fc_fft()` inverse FFT
(size 2*M, M = 1024 long / 128 short) with pre/post rotations
derived from the MDCT definition. Implemented subset matches
`include/framecore/fc_aac.h`:

- ADTS only: syncword `0xFFF`, layer 0 required, `protection_absent`
  (16-bit CRC skipped, not verified, when present), LC profile
  only (Main/SSR/LTP -> `FC_ERR_UNSUPPORTED`), all 13 sampling
  frequency indices (index >= 13 rejected), channel configurations
  1 (mono SCE) and 2 (stereo CPE) only (0/PCE and >2 ->
  `FC_ERR_UNSUPPORTED`), multiple raw data blocks per ADTS frame.
- Syntax elements: SCE, CPE, DSE (skipped), FIL (skipped; SBR
  extension payloads -> `FC_ERR_UNSUPPORTED`), END. CCE/LFE/PCE
  -> `FC_ERR_UNSUPPORTED`.
- ICS: long-start/long-stop/only-long/eight-short sequences with
  window grouping, sine and KBD windows (KBD via the Bessel-I0
  kernel integral, alpha 4 long / 6 short), section data
  (run-length with escape, cb 12 rejected), differentially coded
  scalefactors (normal / first-PNS-band 9-bit preamble / intensity
  streams), pulse data applied to quantized values (rejected for
  short blocks), inverse TNS (per-window filters, band-counted
  lengths clamped by the per-rate TNS band caps, forward and
  backward all-pole filtering with step-up LPC conversion from
  the quantized reflection coefficients).
- Spectral codebooks 1-11: signed quads/pairs direct; unsigned
  books with per-value sign bits after the codeword; book 11
  pairs with sign bits and the unary escape sequence for
  magnitudes above 16. (Escape sequences exist only in book 11;
  books 7-10 have hard magnitude limits 7 and 12.)
- Stereo: MS decoding (mask modes 1 and 2, skipped for
  noise/intensity bands), intensity stereo for right-channel
  bands 14/15 (phase from 15 vs 14, flipped when the band is
  MS-coded), PNS bands filled with deterministic LCG noise
  normalized to the band scalefactor energy (perceptual
  substitution; not bit-exact noise by design).
- `predictor_present` (incl. LTP) and `gain_control_data_present`
  -> `FC_ERR_UNSUPPORTED`. Output is S16 interleaved, 1024
  samples per channel per raw data block, encoder priming
  included (first frame is mostly priming, as in the reference
  decode).

### Fixture validation (ffmpeg native AAC encoder)

Fixtures are embedded in `tests/test_aac.c`; generation commands
and flags are documented there. The decoder was verified
offline against full ffmpeg reference decodes of the same
streams: correlation 1.000000 and RMS ratio 1.0000 on every
fixture below (bit-accurate to float rounding), at 44100 Hz and
48000 Hz, with and without ADTS CRC (`protection_absent=0`
patched stream). In-test checks use analytic sine references
with offset search (correlation > 0.9, RMS within tolerance).

- Mono sine (48 kbps, `-aac_tns 0 -aac_pns 0`): long windows,
  KBD window, long-start/short/long-stop priming sequence.
- Stereo sines (64 kbps, encoder-default MS/IS): MS mask mode 1
  in 21 of 23 frames and hundreds of intensity bands (cb 14 and
  15) exercised, both channels bit-accurate.
- Transient bursts (48 kbps): sustained EIGHT_SHORT frames with
  3-4 window groups, bit-accurate.
- TNS (64 kbps, `-aac_tns 1`, decaying noise bursts): bit-accurate;
  the fixture carries one active backward TNS filter
  (order 7, long window). Forward-direction and short-window
  TNS paths are implemented from the spec but were not exercised
  by available encoder output.
- PNS: implemented as above but not fixture-validated (all
  fixtures were encoded `-aac_pns 0`; no PNS bands were obtained
  from sine inputs at these settings).

### Unsupported / error behaviour

- Non-ADTS input (LATM, raw blocks, ID3-tagged, garbage):
  `FC_ERR_INVALID_FORMAT` (no resync/search attempted).
- Main/SSR/LTP profiles, channel configurations other than 1/2,
  PCE/CCE/LFE elements, SBR fill payloads, prediction/LTP,
  gain-control data: `FC_ERR_UNSUPPORTED` (probe and decode).
- Reserved sampling indices 13-15, layer != 0, section cb 12,
  out-of-range scalefactors, Huffman desync, pulse/TNS range
  violations: `FC_ERR_INVALID_FORMAT`.
- Truncated header/frame (including mid-stream): `FC_ERR_TRUNCATED`,
  no partial buffer returned.
- Config (rate/channels/profile) changes mid-stream:
  `FC_ERR_UNSUPPORTED`.

### Remaining work (AAC half)

- PNS noise generation is energy-normalized but not bit-exact;
  a PNS-active fixture (noisy input, default `-aac_pns 1` at
  lower bitrates) should be captured to validate band-energy
  behaviour perceptually.
- Forward/short-window TNS filters and pulse-coded frames are
  implemented but not fixture-exercised (the native encoder did
  not emit them for the available inputs).
- Sample rates other than 44100/48000 Hz use the same spec
  tables but were not fixture-validated.
- ADTS CRC is skipped rather than verified when
  `protection_absent=0`.
- Performance is a scalar implementation (linear Huffman scan,
  `pow` per non-zero spectral line, 2*M-point FFT per window);
  no benchmarks were run for this milestone.
- `fc_aac.c` must be added to the library build sources
  (CMake integration is outside this change).

### Addendum: in-tree `fc_aac.c` (direct-IMDCT implementation)

Note: the AAC section above describes an earlier FFT-based
`fc_aac.c`. During parallel Phase 7 work that file was replaced
(the other implementation is preserved out-of-tree by its author);
the file now in `src/audio/fc_aac.c` is the direct-IMDCT
implementation measured below. Claims above that differ (FFT
IMDCT, inverse TNS, SBR detection, linear Huffman scan) do not
apply to the current file.

Scope (matches `include/framecore/fc_aac.h`): ADTS AAC LC,
channel configurations 1/2, S16 output. SCE and CPE (common and
non-common windows), all four window sequences with sine/KBD
shapes, window grouping (bit set = extend group), section data
(run-length escape accumulates until a non-escape increment),
scalefactors including the PNS 9-bit preamble
(`energy = global_gain - 90 + (pcm9 - 256)`, then DPCM), pulse
data applied to quantized values (long sequences), spectral
codebooks 1-11 (signed books 1/2/5/6 direct; unsigned books with
sign bits after the codeword; book 11 signs for both components
first, then unary escape extensions), MS stereo, intensity
stereo (cb 15 in-phase, cb 14 negated), PNS with energy-exact
filling from the documented polycounter generator. IMDCT is
computed directly (cosine table, spec normalization); overlap-add
uses a per-channel delay line.

Measured against ffmpeg reference decodes of the same streams
(full-rate, offset 0 unless noted):

- Mono 440 Hz sine (48 kbps, `-aac_tns 0 -aac_pns 0`):
  correlation 1.0000, RMS ratio 1.0000, max sample error 1 LSB.
- Stereo 440/880 Hz sines (64 kbps, MS+IS active): both channels
  correlation 1.0000, RMS ratios 1.0000; worst single-sample
  error 148 LSB on the right channel (RMS within tolerance).
- Click bursts (48 kbps): correlation 1.0000, max error 0 LSB;
  exercises LONG_START/EIGHT_SHORT/LONG_STOP transitions.
- White noise with default PNS (96 kbps): correlation 0.71 with
  RMS ratio 1.0000 — band energies exact; the noise realization
  differs from ffmpeg's generator by design (not bit-exact).
- TNS-active stream (`-aac_tns 1`, decaying noise bursts,
  short-window order-7 filter): decode returns
  `FC_ERR_UNSUPPORTED`, probe still succeeds (see below).
- Synthetic CRC-protected ADTS (`protection_absent=0`, dummy
  CRC inserted): decodes identically to the unprotected frame;
  the CRC is skipped, not verified.

Unsupported / errors: non-LC profiles, channel configurations
other than 1/2, PCE/CCE/LFE elements, section codebook 12,
predictor/LTP-present and gain-control-present ICS,
TNS-active ICS (syntax is parsed; any filter with order > 0 is
rejected) -> `FC_ERR_UNSUPPORTED`. Bad sync/layer,
`max_sfb > num_swb`, section overruns, escape-prefix overflow ->
`FC_ERR_INVALID_FORMAT`. Truncated header/frame ->
`FC_ERR_TRUNCATED` with no partial buffer.

Remaining limitations of the in-tree implementation:

- No inverse TNS filtering (active TNS -> unsupported, above);
  no fixture with forward-direction TNS was available to the
  MP3-half author either — backward/short TNS was exercised
  only for this rejection path.
- SBR extension payloads inside FIL elements are skipped, not
  detected: HE-AAC streams would decode as the LC core at the
  ADTS-signalled rate (incorrect). No HE-AAC fixture tested.
- Pulse application follows the spec pseudocode but no
  available encoder output emitted pulse data to validate it.
- All 13 sampling-rate table entries are present, but only
  44100 Hz was fixture-validated (48000 Hz shares its tables).
- Direct O(N^2) IMDCT and per-coefficient `pow`: adequate for
  the embedded-fixture tests; no benchmarks were run.
- `fc_aac.c` is picked up by the CMake `src/*.c` glob (no
  build edit needed); `tests/test_aac.c` (58 checks) passes
  under gcc/clang ASan+UBSan and the CMake `fc_aac` target.
