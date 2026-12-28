# Security policy and secure handling of untrusted media

FrameCore parses files other people made. BMP, PNG, JPEG, PPM, WAV,
FLAC, MP3, AAC and the MP4, Matroska and AVI containers all reach the
library as bytes somebody else chose. This page records what the
parsers check before they allocate, where the hard ceilings sit, how
to fuzz and sanitize, and what is still missing. Line numbers match
the tree at the time of writing.

## Reporting a vulnerability

Report privately. Open a private security advisory on the GitHub
repository for FrameCore. Do not post a working exploit, a crashing
input file, or details of the bug in a public issue, pull request, or
discussion before a fix exists.

Include what you ran, the exact input bytes or a way to reproduce
them, the build flags and sanitizer settings if any, and the output
or crash you saw. A libFuzzer crash artifact or a standalone-mode run
(see the fuzzing section below and `fuzz/corpus/README.md`) is ideal.

There is no email address for reports and no bug bounty at this stage.
That is a plain gap in the policy, not an oversight in this document.

## Supported versions

Only the current development tree is supported. There is no released
version line yet, so there is no backport promise and no list of fixed
versions to check against. If a fix lands, it lands on the development
tree first.

## How untrusted input is handled

The rule across the parsers is the same. Check the shape of the input
against the buffer length first. Check every size multiplication with
the checked arithmetic helpers before allocating. Reject over-limit
dimensions or frame counts with an error status instead of clamping
silently, except where a format section below says otherwise.

### Checked arithmetic

`fc_checked_*` in `include/framecore/fc_checked.h` provides
overflow-checked add, multiply, multiply-by-three, align-up and
power-of-two tests for `size_t` and `uint32_t`. Returns are
`FC_ERR_OVERFLOW` where the header says so. The allocator itself uses
them for its own header sizes (`src/memory/fc_alloc.c:173` and
`src/memory/fc_alloc.c:198`), and the parsers use them for row sizes,
raster sizes, coefficient counts and table sizes. A grep at the time
of writing found `fc_checked` calls in the image, audio, codec,
memory, filter and video sources. That grep is the evidence for the
policy. Where a parser grows a table without `fc_checked`, the known
gaps section says so.

`fc_reader_t` is the bounds-checked cursor the parsers share. Each
read checks the remaining length and returns `FC_ERR_TRUNCATED` past
the end (`src/memory/fc_buffer.c:182`). The growable `fc_buffer_t`
checks its own additions before reallocating
(`src/memory/fc_buffer.c:45`). It has no total size cap of its own.
Caps live in the callers that decompress, which the format sections
below cover.

### Image ceilings

Two constants bound every image, no matter the format.

- `FC_IMAGE_MAX_DIMENSION` is 16384 (`include/framecore/fc_image.h:9`).
- `FC_IMAGE_MAX_PIXELS` is 64 Mi pixels, written as
  `64u * 1024u * 1024u` (`include/framecore/fc_image.h:10`).

`fc_image_validate_dimensions` enforces both, with a checked 32-bit
multiply for the pixel count (`src/image/fc_image.c:66`), and
`fc_image_create` calls it before allocating
(`src/image/fc_image.c:260`). Encoders run the same check on their
source image, so a hand-built struct with absurd fields fails cleanly
instead of reading out of bounds.

### Audio ceilings

Three constants bound every audio buffer.

- `FC_AUDIO_MAX_CHANNELS` is 64 (`include/framecore/fc_audio.h:9`).
- `FC_AUDIO_MAX_SAMPLE_RATE` is 768000 (`include/framecore/fc_audio.h:10`).
- `FC_AUDIO_MAX_FRAMES` is 256 Mi frames per channel
  (`256ull * 1024ull * 1024ull`, `include/framecore/fc_audio.h:11`).

`fc_audio_create` checks all three, then computes the byte total with
`fc_checked_mul_size3` (`src/audio/fc_audio.c:105`). Decoders that
count frames before creating the output buffer check the total
against `FC_AUDIO_MAX_FRAMES` first. FLAC does it per frame as it
goes (`src/audio/fc_flac.c:1304`), WAV after its chunk walk
(`src/audio/fc_wav.c:351`), MP3 on the scanned total
(`src/audio/fc_mp3.c:2028`) and AAC-ADTS on the scanned total
(`src/audio/fc_aac.c:1952`).

## Per-format notes

### PNG and zlib

The PNG decoder validates IHDR dimensions against the image ceilings
before inflating anything (`src/codec/fc_png.c:151`). IDAT data then
goes through `fc_zlib_decompress` (`src/codec/fc_png.c:278`).

Inflate has a hard output cap. `FC_MAX_OUTPUT` is 512 MiB
(`src/codec/fc_deflate.c:10`), and every append path checks the cap
before writing (`src/codec/fc_deflate.c:94`). Past the cap the
decoder returns `FC_ERR_OVERFLOW`. The cap counts bytes already in
the output buffer, so a caller buffer with existing content counts
toward it.

After inflation the decoder computes the expected row bytes from the
validated dimensions with checked arithmetic and requires the
decompressed length to match exactly. Short is `FC_ERR_TRUNCATED`,
long is `FC_ERR_INVALID_FORMAT` (`src/codec/fc_png.c:311`).

Honest limit. The 512 MiB cap is a global inflate limit, not the
per-image expected size. A small IHDR attached to a large IDAT stream
can inflate up to 512 MiB before the exact-size check rejects it.
That bounds the damage, but a hostile PNG can still make the decoder
allocate hundreds of megabytes that get thrown away. Treat PNG input
size and memory limits at your own layer as well.

Zlib is also exposed directly through `fc_deflate.h`, and the same
512 MiB cap applies there. That is the decompression-bomb boundary
for both entry points.

### JPEG

Dimensions from the SOF marker go through
`fc_image_validate_dimensions` (`src/codec/fc_jpeg.c:705`). Coefficient block counts are computed with
checked multiplies before allocation (`src/codec/fc_jpeg.c:861`).
Progressive JPEG (SOF2) returns `FC_ERR_UNSUPPORTED`, as the header
states (`include/framecore/fc_jpeg.h:14`). Huffman decoding reads
through a bounds-checked bit reader and returns `FC_ERR_TRUNCATED`
past the input end.

### BMP

Dimensions are validated at `src/codec/fc_bmp.c:137`. The pixel data
end is computed with checked add and must fit inside the input buffer
(`src/codec/fc_bmp.c:166`). A `data_offset` that points outside the
buffer fails the same check.

### PPM and PGM

Dimensions are validated at `src/codec/fc_ppm.c:162`. ASCII sample
parsing guards against 32-bit overflow while accumulating digits
(`src/codec/fc_ppm.c:49`). The binary raster length is computed with
a checked multiply and must be present in full
(`src/codec/fc_ppm.c:217`).

### WAV

Channel count and sample rate are checked against the audio ceilings
during the format chunk walk (`src/audio/fc_wav.c:125`). Chunk
advances use checked adds, including the RIFF pad byte
(`src/audio/fc_wav.c:240` and `src/audio/fc_wav.c:322`). The frame
count derived from the data chunk must not exceed
`FC_AUDIO_MAX_FRAMES` (`src/audio/fc_wav.c:351`). WAV is stored audio,
so the output size tracks the input size. There is no expansion step
to abuse beyond the frame ceiling.

### FLAC

Each decoded frame adds its block size to a running total, and the
total must stay within `FC_AUDIO_MAX_FRAMES`
(`src/audio/fc_flac.c:1304`). Per-frame sample storage is sized with
checked multiplies (`src/audio/fc_flac.c:1105`). When STREAMINFO
declares a total sample count, the decoded count must match it
exactly (`src/audio/fc_flac.c:1320`). The effective sample rate is
checked against `FC_AUDIO_MAX_SAMPLE_RATE` before the output buffer
is created (`src/audio/fc_flac.c:1325`). Note the ordering. The rate
check sits in the final validation step, after frames are decoded
into an internal byte buffer. Frame counts, not the rate, bound the
memory used during decoding.

### MP3

The scan pass walks frames inside the input and records offsets and
lengths. The total frame count times samples per frame must stay
within `FC_AUDIO_MAX_FRAMES` before any output buffer exists
(`src/audio/fc_mp3.c:2028`). Free-format bitrate and Layer I and II
return `FC_ERR_UNSUPPORTED` (`include/framecore/fc_mp3.h:12`), so
those paths do not allocate decoder state from untrusted headers.

### AAC (ADTS)

The scan pass checks each ADTS `frame_len` against the remaining
input and returns `FC_ERR_TRUNCATED` in strict mode
(`src/audio/fc_aac.c:1944`). Cumulative frames must stay within
`FC_AUDIO_MAX_FRAMES` (`src/audio/fc_aac.c:1952`). Only AAC LC,
channel configurations 1 and 2, without SBR or PS, are decoded.
Other profiles and LATM return `FC_ERR_UNSUPPORTED`
(`include/framecore/fc_aac.h:10`). The ADTS CRC is skipped, not
verified (`src/audio/fc_aac.c:19`). That is an integrity gap to know
about, not a memory safety one. A corrupt frame fails later checks
or decodes to wrong samples.

### MP4 and MOV containers

Opening a container parses headers and sample tables only. No frames
decode at open (`include/framecore/fc_video.h:49`).

Box walking returns `FC_ERR_TRUNCATED` for a box that extends past
the buffer or past its parent (`src/video/fc_mp4.c:237` and
`src/video/fc_mp4.c:259`). Table entry counts are checked against the
box payload size before allocation. `mp4_check_entries` multiplies
count by entry size with `fc_checked_mul_size` and compares against
the remaining payload (`src/video/fc_mp4.c:525`). For `stsz` with
per-sample sizes, the count is checked the same way
(`src/video/fc_mp4.c:671`).

For `stsz` with a constant sample size there is no table to check
against, so a later guard does the bounding. A declared sample count
greater than the input length plus 1024 is rejected
(`src/video/fc_mp4.c:959`). The chunk map must then imply exactly
that many samples, no more and no fewer (`src/video/fc_mp4.c:969`).
Each sample offset and size must fit inside the input buffer
(`src/video/fc_mp4.c:1018`). Extraction repeats the offset check and
returns `FC_ERR_BOUNDS` (`src/video/fc_video_pipeline.c:84`), so a
table that passes open still cannot read outside the buffer at
extract time.

Transcoding collects decoded frames only up to
`FC_VIDEO_TRANSCODE_MAX_FRAMES`, 100000 frames
(`src/video/fc_video_pipeline.c:41`). Past that it returns
`FC_ERR_OVERFLOW` (`src/video/fc_video_pipeline.c:296`).

### Matroska and WebM containers

Element sizes are checked against the remaining buffer throughout
the walk, with `FC_ERR_TRUNCATED` on overrun (for example
`src/video/fc_mkv.c:121` and `src/video/fc_mkv.c:494`). Nesting depth
is capped at 32 (`FC_MKV_MAX_DEPTH`, `src/video/fc_mkv.c:19`), and
the track map holds at most 128 entries
(`src/video/fc_mkv.c:20`). Streams are capped at
`FC_VIDEO_MAX_STREAMS`, 8 (`include/framecore/fc_video.h:11`).

Gap. There is no explicit total sample-count ceiling in the Matroska
parser. Sample entries grow in `fc_parsed_add_sample` with checked
multiplies (`src/video/fc_video.c:74`), and each entry comes from
bytes consumed in the input, so the table size tracks the input
length. A crafted file with many tiny laced frames still grows the
table roughly in proportion to its own size. No constant like the
MP4 `len + 1024` guard exists here. Report that as a known gap, not
as a non-issue.

### AVI containers

The RIFF size must fit inside the buffer (`src/video/fc_avi.c:681`).
Chunk sizes must fit inside their enclosing range
(`src/video/fc_avi.c:609` and `src/video/fc_avi.c:702`). Samples come
from scanning the `movi` list, so every sample offset is a position
the scan itself produced inside the buffer.

The `idx1` index is not used. Its count and offsets are ignored when
they disagree with the `movi` scan (`src/video/fc_avi.c:28` and
`src/video/fc_avi.c:733`). That is a deliberate choice. It means
hostile `idx1` offsets never reach a pointer calculation, because
nothing trusts them. Do not describe `idx1` offsets as validated.
They are ignored, which is stronger for safety and weaker for
seeking on files whose `movi` scan order differs from index order.

### Standalone video frame decoders

H.265, VP8, VP9 and AV1 headers expose probe functions, and their
frame decode functions currently return `FC_ERR_UNSUPPORTED`
(`src/video/fc_av1.c:375`, `src/video/fc_h265.c:842`,
`src/video/fc_vp8.c:286` and `src/video/fc_vp9.c:266`). Container
extract uses MJPEG and H.264 intra frames only
(`src/video/fc_video_pipeline.c:90`).

Probes still read untrusted header fields. AV1 rejects dimensions
past the image ceilings (`src/video/fc_av1.c:229`). H.265 rejects
zero or over-limit picture sizes (`src/video/fc_h265.c:306`). VP8
runs its dimensions through `fc_image_validate_dimensions`
(`src/video/fc_vp8.c:262`). The VP9 probe reads 16-bit frame size
fields with no ceiling check of its own (`src/video/fc_vp9.c:91`).
Since the values are bounded by the field width at 65536 and the VP9
probe allocates no image, the practical risk today is a caller
trusting nonsense dimensions from probe output. Any future VP9
decode must validate before `fc_image_create`, which itself enforces
the ceilings.

H.264 decoding is landed in `src/video/fc_h264.c`: intra CAVLC and
CABAC I-slices with the deblocking filter, validated against
ffmpeg references (see `tests/test_h264.c`). A separate CAVLC
P-slice decoder with reference-picture state lives in
`src/video/fc_h264_p.c`. CABAC inter, weighted prediction, and
deblocking-enabled inter pictures remain unsupported and return
clean errors. Treat H.264 bitstreams as untrusted input exactly
like every other parser above; the dimension ceilings in
`fc_image_validate_dimensions` and the coded-plane guards in the
decoder bound allocations from crafted SPS values.

## Handling rules for callers

- Treat every decode, probe and open call on outside bytes as parsing
  untrusted input, even when the file extension looks right. The
  decoders sniff content, not names.
- Put your own limits on input file size and on process memory.
  Several parsers allocate in proportion to input size before their
  ceilings engage, and the file-reading helpers below have no size
  cap at all.
- Keep the input buffer alive and unchanged while a container opened
  with `fc_container_open` is in use. The handle borrows the bytes
  (`src/video/fc_video.c:17`). `fc_container_open_file` copies them.
- Copy codec-private bytes out of `fc_container_info` before closing
  the container. Those pointers die with the handle.
- Run decoders on inputs from strangers in a process you can afford
  to lose, or behind the sanitizers below. Memory corruption in a
  parser is still a bug to report, not a design feature.
- Do not feed attacker-controlled dimensions to the encoders through
  hand-built `fc_image_t` or `fc_audio_buffer_t` structs without the
  create functions. Encoders do validate, but your own code reading
  struct fields may not.

## Known gaps

Stated plainly, so nobody has to guess whether a check exists.

- AAC inverse TNS filtering is unsupported. Active TNS returns
  `FC_ERR_UNSUPPORTED` (`src/audio/fc_aac.c:1257`). This is a format
  coverage gap, not a security hole.
- The ADTS CRC is skipped, not verified, in AAC decode
  (`src/audio/fc_aac.c:19`).
- `fc_buffer_t` growth has overflow checks but no total byte cap.
  Callers that decompress into a buffer must set their own limit or
  rely on a callee cap such as the deflate 512 MiB limit.
- The PNG inflate cap is the global 512 MiB, not the expected raster
  size for the declared dimensions. See the PNG section.
- `fc_container_open_file` and the WAV and MP3 file readers slurp the
  whole file into memory with no size ceiling
  (`src/video/fc_video.c:299`). Input size limits have to come from
  the caller or the filesystem layer.
- The Matroska parser has no explicit sample-count ceiling. See the
  Matroska section.
- The MP3 scan grows its frame table by plain doubling
  (`cap * 2u` at `src/audio/fc_mp3.c:798`) instead of
  `fc_checked_mul_size`. On a 64-bit `size_t` the product cannot wrap
  for any input that fits in memory, and the output frame total is
  capped later. On a 32-bit `size_t` this deserves a second look by
  the MP3 owner.
- The VP9 probe performs no dimension ceiling check. See the
  standalone decoders section.
- H.264 decode is implemented (intra CAVLC/CABAC plus deblocking,
  and CAVLC P-slices in `fc_h264_p.c`); inter CABAC/weighted
  prediction remain unsupported. See the standalone decoders
  section.
- `fc_video_probe` clears codec-private pointers in its output
  because no handle owns them (`src/video/fc_video.c:22`). Callers
  must not expect those bytes from a probe.
- Static analysis is not a hard gate yet. The swept slices are clean at
  warning level (see the appendix), but the clang-tidy CI job is
  continue-on-error and the zero-warning policy tick in Phase 11 is still
  open.
- Helgrind was not run. See the appendix.

## Fuzzing

Two libFuzzer targets live in `fuzz/`. `fuzz_decoders` runs the PNG,
JPEG, BMP and PPM decoders on every input. `fuzz_audio` runs the WAV,
FLAC, MP3 and AAC decoders and probes. Both destroy whatever the
decoder produced, so a leak shows up under the address sanitizer that
the fuzz build already enables. Seed inputs live in `fuzz/corpus/`.
`fuzz/corpus/README.md` lists how each seed was made and which target
consumes it.

Build and run them with Clang. The CMake option refuses other
compilers with a warning and skips the targets.

```sh
cmake -S . -B build-fuzz -DCMAKE_C_COMPILER=clang -DFC_BUILD_FUZZ=ON
cmake --build build-fuzz --target fc_fuzz_decoders fc_fuzz_audio
./build-fuzz/fc_fuzz_decoders fuzz/corpus -max_total_time=60
./build-fuzz/fc_fuzz_audio fuzz/corpus -max_total_time=60
```

Point libFuzzer at a copy of the corpus if you want the checked-in
seeds untouched, because it writes new entries and crash artifacts
into the corpus directory.

Probe-only paths are the cheapest fuzz surface to keep warm. The
audio target already calls every probe twice, once with a NULL
metadata pointer and once with a real struct. Container probes have
no fuzz target yet. That is a gap worth closing before the video
parsers settle.

Standalone mode is useful for replaying one crashing file without
libFuzzer machinery. Both targets carry an `#ifdef
FC_FUZZ_STANDALONE` main that reads one file or stdin. CMake does not
build that variant. Compile it by hand as shown in
`fuzz/corpus/README.md`.

## Sanitizers

CI runs three configurations (`.github/workflows/ci.yml`, sanitize
job). Address plus undefined is warning-fatal. Thread is
warning-fatal. Memory runs but is not warning-fatal, because MSan
does not instrument the standard library and reports noise. Locally,
`scripts/run_sanitizers.sh` builds plain, address+undefined, thread
and memory configurations in `build-san-*` directories and runs ctest
in each. It skips Clang configurations when Clang is absent.

```sh
scripts/run_sanitizers.sh
```

Or by hand for one configuration:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DFC_SANITIZERS=address,undefined
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure
```

`FC_SANITIZERS` accepts `address`, `undefined`, `thread`, `memory`
and `leak`, with the incompatibilities CMake enforces for you, such
as thread with address. LeakSanitizer under ASan is on by default on
Linux. Every test executable also asserts an `fc_mem` live-counter
baseline (see `docs/LEAK_CHECKS.md`), and CI's ASan job runs the
suite with leak detection on.

For thread rules, run the dedicated doc cases under TSan rather than
the whole suite blind. The allocator counters and the thread pool
concurrent-producer test already ran clean under TSan in wave 2 (see
`benchmarks/RESULTS.md`, wave-2 follow-up fix 1 and fix 2).

## Appendix: static analysis, updated after wave 6

This appendix supersedes the wave-4 scoped run it replaces. That run
(2026-12-28, build in `/tmp/fc-w4-19`) covered `src/core`, `src/memory`
and `src/thread` only and reported 62 clang-tidy warnings (2 in core,
42 in memory, 18 in thread), with cppcheck absent on the host. The
tidy fixes from waves 5 and 6 cleared those slices, and this appendix
records the later state. Suppression counts below were counted by grep
on 2026-12-28 (`grep -r 'NOLINT' src tools`), so anyone can recount
them. The consolidated record for the wave-7 static-analysis sweep is
`docs/STATIC_ANALYSIS.md`. It had not landed when this appendix was
updated, so the counts below stand as the summary until it does.

### clang-tidy

The config is the repo `.clang-tidy`: `bugprone-*`, `clang-analyzer-*`,
`misc-*` and `performance-*`, minus
`bugprone-easily-swappable-parameters`, `misc-no-recursion` and
`misc-use-anonymous-namespace`. `WarningsAsErrors` is empty, so a tidy
run exits 0 even when it reports findings. The CI clang-tidy job
(`.github/workflows/ci.yml`) is `continue-on-error` for the same
reason. It reports findings. It does not fail the build.

As of the wave 6 tidy sweeps, each owned slice reported zero warnings
under that config:

- `src/core`, `src/memory` and `src/thread`. The wave 5 spot-check on
  `src/core/*.c` already read zero user-code warnings, down from 2 in
  the wave-4 run (`plans/phase-11-security-reliability.md`).
- `src/image`, `src/codec`, `src/filter` and `src/simd`.
- `src/audio`, `src/video`, `src/gpu` and `tools`.

One recorded per-file run shows the size of the wave 6 cleanup.
`clang-tidy -p <GPU-ON build> src/gpu/fc_vulkan_compute.c` went from
107 warnings to 0 (`docs/GPU_VULKAN_KERNELS.md`). The fixes were direct
includes, explicit `(void *)` casts and a `sizeof` correction, with
per-line suppressions only for the known-size `memset`, `memcpy` and
`fprintf` calls.

One qualification on the gpu slice. `docs/GPU_METAL.md` records a
forced-`__APPLE__` tidy pass over `fc_metal.c` that still reports 15
`clang-analyzer-security` memcpy notices and one
`misc-include-cleaner` false positive (`pthread_once_t`). The Linux
stub build is clean. The notices stay because every flagged copy is
bounded by construction and `memcpy_s` is not available portably. So
zero for that file means zero on the Linux build and zero real-symbol
warnings under the forced define, not zero in every configuration.

Suppressions in the tree today are all per-line `NOLINTNEXTLINE`, 220
lines in `src/` and `tools/` combined.

| Directory | `NOLINTNEXTLINE` lines |
| --- | ---: |
| `src/core` | 1 |
| `src/memory` | 4 |
| `src/thread` | 4 |
| `src/image` | 2 |
| `src/codec` | 11 |
| `src/filter` | 6 |
| `src/simd` | 52 |
| `src/audio` | 47 |
| `src/video` | 35 |
| `src/gpu` | 50 |
| `tools` | 8 |
| Total | 220 |

By check, the 220 lines cover three checks and no others.
`clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
accounts for 204. `misc-include-cleaner` accounts for 13, and
`bugprone-reserved-identifier` for 3. The insecureAPI lines sit on
`memset`, `memcpy` and `fprintf` calls whose lengths the caller
checked first. The include-cleaner lines are headers that arrive
through another public header. The reserved-identifier lines are
feature test macros such as `_POSIX_C_SOURCE`. A future sweep that
adds a suppression for a new check is the line to question in review.

Phase 11 lists a zero-warning policy as a goal, and that tick is still
open (`plans/phase-11-security-reliability.md` and `plans/README.md`).
The slices above are clean at warning level, but CI still does not
fail on tidy findings. This document does not claim the policy is met
until the consolidated record lands and the tick closes on it.

### cppcheck

The wave-4 run had no cppcheck on this host. The wave-6 sweep ran
cppcheck 2.7 from an extracted package, since the host has no system
install, across the same slices. It reported zero findings at error
severity and zero at warning severity. What remains is style-severity
output, and most of that is `unusedFunction` on public API entry
points. A static library's public functions look unused to a
whole-tree scan because their callers live outside the tree. Those
reports are false positives at this severity, and the functions stay.

### Helgrind

Valgrind is not installed on this host, so Helgrind was not run. There
is still no valid clean Helgrind run here. The wave-6 static-binary
retry completed with empty locksets, which proves nothing
(`plans/README.md`). The same ground is covered in CI by the Thread
Sanitizer configuration, which is the better tool for C11 atomics
anyway. Run TSan locally with `FC_SANITIZERS=thread` when you touch
`src/memory/fc_alloc.c`, `src/thread/` or any global in
`src/core/fc_log.c`.
