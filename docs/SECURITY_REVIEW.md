# Independent security review of SECURITY.md and the parsers

This is an outside read of `docs/SECURITY.md` against the current tree. I did
not write the parsers in earlier waves. I changed no code. The only file this
review writes is this one. Two builds or test runs happened, both under
`flock /tmp/framecore-wave4.lock`, both targeted.

Line numbers are the tree as read during this review. Two files moved while
the review ran. `src/audio/fc_mp3.c` grew from 2167 to 2293 lines and
`src/video/fc_h264.c` from 3650 to 3675 lines, so MP3 and H.264 citations are
the current ones, rechecked at the end. Other agents were editing in
parallel. Treat any line number in either file as stale within hours.

## Verdict in brief

The ceilings in SECURITY.md mostly check out. I checked 35 claims. 28 are
accurate, 5 are inaccurate, 2 I could not verify from this chair. The
inaccurate five are the H.264 section, the fuzz target list, the Matroska
depth wording, the Matroska sample growth sentence, and the transcode cap
read as a memory bound. Details sit in the appendix.

Three issues reproduced under sanitizers. One is a memory amplification in
Matroska lacing. One is quadratic work in MP4 chunk mapping. One is a signed
overflow in AVI timestamps. None needs a fix from me. Each needs an owner.

What looks solid deserves saying plainly. MP4 sample offset and size checks,
Matroska element bounds, AVI chunk bounds, PNG exact size rejection, FLAC
total matching, and the shared image and audio ceilings all match the code.

## Confirmed issues

PoC generators live in `/tmp/e10_gen.py`. Inputs are `/tmp/e10_overflow.avi`,
`/tmp/e10_lace.mkv`, `/tmp/e10_quad_small.mp4`, and `/tmp/e10_quad_big.mp4`.
Harness is `fuzz/fuzz_video.c` built standalone (`FC_FUZZ_STANDALONE`) against
a Debug clang library with address and undefined sanitizers, built in
`/tmp/fc-e10` under the lock. No test suite ran. No benchmark suite ran.

### 1. Matroska lacing allocates about 1280 bytes per input byte

Severity high for a service that probes untrusted containers. Medium for a
local CLI where the user picks the file.

A SimpleBlock with the parser's fixed lacing branch (`src/video/fc_mkv.c:534`
to `src/video/fc_mkv.c:543`) can carry a lace count byte of 255. That makes
256 frames from one block (`src/video/fc_mkv.c:512`). The block used here is
8 bytes on disk. Track vint 1 byte, timecode 2, flags 1, lace count 1,
first size vint 1, element header 2. First size is 0, so every laced frame
is size 0 and the tail frame is size 0. The sum check at
`src/video/fc_mkv.c:578` to `src/video/fc_mkv.c:584` accepts this. Each frame
then calls `fc_parsed_add_sample` at `src/video/fc_mkv.c:607`.

`fc_parsed_add_sample` doubles capacity with checked multiplies
(`src/video/fc_video.c:74` and `src/video/fc_video.c:81`). The checks stop
overflow. They do not stop growth. `fc_sample_entry_t` is 40 bytes
(`src/video/fc_container_internal.h:10` to `src/video/fc_container_internal.h:16`).
The arithmetic is 256 frames times 40 bytes per 8 input bytes, which is
1280 bytes of table per input byte, before doubling slack.

The PoC is 65,597 bytes and claims 8192 blocks times 256 frames, which is
2,097,152 samples. That table is 83,886,080 bytes at final capacity, 1279
times the input size. Transient realloc peaks near 1.5 times final size
during the last doubling. The harness exited 0 and `/usr/bin/time -v`
reported a maximum resident set of 380,160 KiB under ASan. ASan inflates
that number. The 80 MiB table size is plain arithmetic from the struct.

This corrects SECURITY.md. The Matroska section says the table grows
"roughly in proportion to its own size" (`docs/SECURITY.md:238` to
`docs/SECURITY.md:245`). Laced zero size frames break that sentence.

Fix direction. Cap total samples per stream in `fc_mkv_parse_block` or in
`fc_parsed_add_sample`, and count laced frames against a budget tied to
input length the way MP4 does at `src/video/fc_mp4.c:959`. A cap in
`fc_parsed_add_sample` (`src/video/fc_video.c:52`) would bound AVI too,
at the cost of one shared policy for three parsers.

### 2. MP4 chunk mapping is quadratic in table sizes

Severity medium. A small file can hold a probe call for a long time.

`mp4_samples_per_chunk` scans every `stsc` entry on every call
(`src/video/fc_mp4.c:904` to `src/video/fc_mp4.c:925`). Sample generation
calls it once per chunk in preflight (`src/video/fc_mp4.c:968`) and again
per chunk in the main loop (`src/video/fc_mp4.c:1000`). Work is chunks
times stsc entries. Chunk count comes from `stco` at 4 bytes per entry in
the input. Stsc count comes at 12 bytes per entry. For an input of N bytes
the product grows near N squared over 48.

The PoC uses one `stsz` constant size sample, one track, stsc entries with
samples per chunk 0, and many zero chunk offsets. Preflight adds 0 each
time, never fails early, and finishes all chunks before the implied total
mismatch at `src/video/fc_mp4.c:977` rejects the file. Small PoC is 66,246
bytes with 3000 stsc entries and 7500 chunks. It finished in 0.92 s under
ASan Debug. Big PoC is 264,246 bytes with 12000 stsc entries and 30000
chunks, a 16 times larger product. The same harness was still running when
a 6 s timeout killed it, exit 124.

Fix direction. Walk stsc entries once with a cursor in chunk order, or
sort and index them at parse time in `mp4_parse_stsc`
(`src/video/fc_mp4.c:686`). Either change makes preflight and generation
linear.

### 3. AVI audio pts addition overflows int64

Severity low for memory safety. The value clamps after the fact. Severity
still hurts because signed overflow is undefined behavior and UBSan builds
in CI will flag this file if a regression input reaches it.

`handle_sample` computes a saturating base from dwStart, dwScale, and
dwRate with `units_to_us` (`src/video/fc_avi.c:124`). Saturation returns
INT64_MAX at `src/video/fc_avi.c:150`. It then adds at `src/video/fc_avi.c:527`
with no check. The negative clamp at `src/video/fc_avi.c:542` runs after
the overflow.

The PoC is 166 bytes. One audio stream has scale and start at 0xFFFFFFFF,
rate 1, and avg bytes per sec 1 (`src/audio/fc_wav.c` is not involved, this
is AVI strf at `src/video/fc_avi.c:347` to `src/video/fc_avi.c:355`). The
second `00wb` chunk triggers it. UBSan reported, with halt on error:

```text
src/video/fc_avi.c:527:25: runtime error: signed integer overflow:
4000000 + 9223372036854775807 cannot be represented in type 'int64_t'
  #0 handle_sample src/video/fc_avi.c:527
  #1 process_movi_range src/video/fc_avi.c:622
  #2 fc_avi_parse_container src/video/fc_avi.c:748
```

Two related spots by reading, not reproduced. Duration sums at
`src/video/fc_avi.c:788` and `src/video/fc_avi.c:793` add last_pts to a
duration with no saturation. `units_to_us` adds the quotient and remainder
terms at `src/video/fc_avi.c:149` after saturating the first term, so the
u64 addition can wrap before the INT64_MAX check at `src/video/fc_avi.c:150`.
`bytes_to_us` multiplies the remainder by 1e6 at `src/video/fc_avi.c:168`
with the same wrap shape when bytes per sec is very large. These give wrong
timestamps, not memory errors.

Fix direction. Add a saturating add helper beside `units_to_us` and use it
at `src/video/fc_avi.c:527`, `src/video/fc_avi.c:788`, and
`src/video/fc_avi.c:793`.

## Issues found by reading, not reproduced

### H.264 coded plane sizes skip checked arithmetic

The SPS parser bounds macroblock counts (`src/video/fc_h264.c:833` to
`src/video/fc_h264.c:846`) and validates the cropped size against image
ceilings (`src/video/fc_h264.c:915`). It does not bound the coded size apart
from that. Coded width and height are macroblock counts times 16
(`src/video/fc_h264.c:901` and `src/video/fc_h264.c:902`). A stream can
claim near 262,144 by 262,144 coded pixels and crop down to a tiny picture
that passes validation.

Decode allocates planes with plain multiplies at
`src/video/fc_h264.c:3554` to `src/video/fc_h264.c:3571`. On 64 bit the
product stays under 2 to the 36, calloc fails, and the code returns
FC_ERR_OOM at `src/video/fc_h264.c:3572`. That path is clean. On 32 bit
size_t the multiply wraps in the caller before the allocator sees it. The
memset at `src/video/fc_h264.c:3584` uses the same wrapped expression, but
plane indexing uses coded strides and coded coordinates later, for example
`src/video/fc_h264.c:2948` and `src/video/fc_h264.c:3640`. An undersized
plane plus coded coordinate writes is a heap overflow shape.

I did not reproduce this. The host is 64 bit and no 32 bit harness ran.
The crop multiply `cl * 2u` at `src/video/fc_h264.c:894` wraps uint32 for
absurd ue values, but the wrapped value is stored and used consistently,
so that one is a wrong picture, not a memory bug. Exp-Golomb itself is
bounded. `fc_br_ue` rejects leading zeros over 31 at
`src/video/fc_h264.c:112` and reads at most 31 suffix bits at
`src/video/fc_h264.c:120`.

Fix direction. Compute plane sizes with `fc_checked_mul_size` at
`src/video/fc_h264.c:3554`, and reject coded dimensions unreasonably past
the cropped size near `src/video/fc_h264.c:901`.

### Transcode cap counts frames, not bytes

SECURITY.md presents the 100000 frame transcode cap as a bound
(`docs/SECURITY.md:223` to `docs/SECURITY.md:226`). The count check exists
at `src/video/fc_video_pipeline.c:296`. Two things sit around it. The frame
is decoded and resized before the check (`src/video/fc_video_pipeline.c:262`
to `src/video/fc_video_pipeline.c:294`), so one extra frame always decodes.
Every decoded frame is kept in an array until the AVI write at the end
(`src/video/fc_video_pipeline.c:320` and `src/video/fc_video_pipeline.c:333`).
100000 frames at 1080p RGB is tens of gigabytes of requests. Allocation
failure stops it long before the count does. The cap bounds count. It does
not bound memory. That distinction belongs in SECURITY.md.

### Whole file readers have no size ceiling anywhere

SECURITY.md names the container, WAV, and MP3 readers
(`docs/SECURITY.md:327` to `docs/SECURITY.md:330`). The pattern is wider.
Container at `src/video/fc_video.c:299`, WAV at `src/audio/fc_wav.c:357`,
MP3 at `src/audio/fc_mp3.c:2253`, PNG at `src/codec/fc_png.c:595`, FLAC at
`src/audio/fc_flac.c:1356`, BMP at `src/codec/fc_bmp.c:28`, PPM at
`src/codec/fc_ppm.c:77`. For a local CLI this is low severity. For a
library embedder the bytes arrive before any parser ceiling engages. A max
bytes parameter on the file helpers would close the class in one move.

### Plain doubling growth remains in four spots

MP3 scan growth is still plain at `src/audio/fc_mp3.c:924` to
`src/audio/fc_mp3.c:926`, moved from the cited old line 798. My recheck
softens the 32 bit worry. Each MP3 frame is at least about 24 input bytes,
so wrapping `cap * 2` needs 2 to the 31 frames, over 48 GiB of input in a
32 bit address space. The realloc byte multiply wraps near 2 to the 28
frames, still over 6 GiB. Unreachable in practice. Wrong in principle.

Same shape in the H.264 NAL list (`src/video/fc_h264.c:1269`), slice list
(`src/video/fc_h264.c:3514`), and transcode frame array
(`src/video/fc_video_pipeline.c:303`). All are policy violations. None is
a live overflow on 64 bit.

### Video stream dimensions in info are not ceiling checked

MP4 takes width and height from 16 bit sample entry fields at
`src/video/fc_mp4.c:473` to `src/video/fc_mp4.c:476`. MKV checks only that
pixel dimensions fit uint32 at `src/video/fc_mkv.c:809` to
`src/video/fc_mkv.c:816`. AVI takes strf and avih dimensions raw at
`src/video/fc_avi.c:357` and `src/video/fc_avi.c:303`. None of the three
open paths allocates from these fields. `fc_image_create` validates before
allocating at the image layer. Risk sits with callers who trust info fields
and divide or allocate by them. Low severity. Worth a sentence in
SECURITY.md handling rules.

### Recursion in containers is fixed depth, not data driven

MP4 is a fixed call chain from top level (`src/video/fc_mp4.c:1197`)
through moov, trak, mdia, minf, and stbl (`src/video/fc_mp4.c:754`) to
stsd. Unknown boxes skip whole by size. MKV depth parameters never grow
past about 3 in the real call graph (`src/video/fc_mkv.c:1027`,
`src/video/fc_mkv.c:650`). AVI recurses into `rec ` lists only under a
depth under 4 check (`src/video/fc_avi.c:615`).

SECURITY.md says Matroska nesting is capped at 32. The constant and checks
exist. Data cannot reach them. The fixed call graph does the real work.

## What SECURITY.md got right, in one pass

PNG IHDR validation, the 512 MiB inflate cap counting existing output, and
exact size rejection all check out. So do MP4 table payload checks, the
input plus 1024 constant size cap, exact chunk map implication, per sample
offset checks repeated at extraction, MKV element bounds and checked
timestamp math, AVI ignoring idx1, FLAC STREAMINFO matching, and JPEG
dimension validation with checked coefficient sizes. The stated gaps are
also real. PNG allocates to the global cap before rejection. MP3 probe has
no frame ceiling and decode checks only after the scan table exists. VP9
probe has no dimension ceiling of its own.

## Phase 11 checklist mapping

The list is `plans/phase-11-security-reliability.md:3` to
`plans/phase-11-security-reliability.md:14`. This review touches six items.

| Item | State after this review |
| --- | --- |
| Fuzz every parser in CI (`plans/phase-11-security-reliability.md:3`) | Not satisfied. Targets exist, including video. Nothing here schedules or runs them in CI. |
| Sanitizer builds in CI (`plans/phase-11-security-reliability.md:4`) | Partially evidenced. CI config has the jobs (`.github/workflows/ci.yml:66` onward). This review ran one ASan and UBSan harness build, not the suite. |
| Audit integer overflow in size calculations (`plans/phase-11-security-reliability.md:5`) | Partially satisfied. Targeted audit of video, PNG, MP3, WAV, and FLAC paths. Found the AVI overflow and the H.264 32 bit shape. Not an exhaustive audit of every multiply in the tree. |
| Allocation ceilings on external dimensions (`plans/phase-11-security-reliability.md:6`) | Partially satisfied. Verified existing ceilings. MKV sample count and whole file readers remain open. |
| Zero warning static analysis (`plans/phase-11-security-reliability.md:7`) | Not satisfied. Appendix counts in SECURITY.md unverified here. |
| Dependency and CVE scans (`plans/phase-11-security-reliability.md:8`) | Not touched. |
| Regression corpus of malformed inputs (`plans/phase-11-security-reliability.md:9`) | Not satisfied by this doc. PoCs sit in /tmp. Follow-up should copy them into `fuzz/corpus/` with a README note. |
| Secure handling documentation (`plans/phase-11-security-reliability.md:10`) | Satisfied by SECURITY.md modulo the five corrections in the appendix. |
| Decompression bomb review (`plans/phase-11-security-reliability.md:11`) | Partially satisfied. PNG verified. MKV lacing is a sample count bomb of the same family and now confirmed. |
| Leak checks in every test run (`plans/phase-11-security-reliability.md:12`) | Not satisfied. The three PoC runs exited clean under ASan, which is not a suite wide leak check. |
| Disclosure policy (`plans/phase-11-security-reliability.md:13`) | Satisfied. Reporting section at `docs/SECURITY.md:10` to `docs/SECURITY.md:23`. |
| Independent security review (`plans/phase-11-security-reliability.md:14`) | This document is that pass, with a residual. The reviewer is a same project agent who did not write this code. That is independent of the authors. It is not an external auditor. Tick the box only with that note attached. |

## Recommended fixes in priority order

1. Cap Matroska samples. Add a per stream sample ceiling or a budget tied
to input length in `fc_mkv_parse_block` (`src/video/fc_mkv.c:463`) or in
`fc_parsed_add_sample` (`src/video/fc_video.c:52`). Count laced frames
against it. This closes the 1280 times amplification.
2. Make MP4 chunk lookup linear. Replace repeated scans in
`mp4_samples_per_chunk` (`src/video/fc_mp4.c:904`) with a cursor walk at
the call sites `src/video/fc_mp4.c:968` and `src/video/fc_mp4.c:1000`.
3. Saturate AVI timestamp adds. New helper near `units_to_us`
(`src/video/fc_avi.c:124`), used at `src/video/fc_avi.c:527`,
`src/video/fc_avi.c:788`, and `src/video/fc_avi.c:793`. Review the u64
addition at `src/video/fc_avi.c:149` while there.
4. Cap PNG inflate by expected size. Compute the expected raster length
from IHDR before `fc_zlib_decompress` at `src/codec/fc_png.c:278` and pass
a per image cap. The exact check at `src/codec/fc_png.c:311` stays.
5. Checked sizes for H.264 planes. Replace plain multiplies at
`src/video/fc_h264.c:3554` to `src/video/fc_h264.c:3571` with
`fc_checked_mul_size`. Bound coded size near `src/video/fc_h264.c:901`.
6. Size caps on whole file readers. One max bytes argument threaded
through `src/video/fc_video.c:299`, `src/audio/fc_wav.c:357`,
`src/codec/fc_png.c:595`, and siblings.
7. Checked doubling everywhere. `src/audio/fc_mp3.c:924`,
`src/video/fc_h264.c:1269`, `src/video/fc_h264.c:3514`,
`src/video/fc_video_pipeline.c:303`. Low urgency, ends the recurring
argument.
8. Update SECURITY.md. Fix the five inaccurate claims below, state the
transcode count versus bytes distinction, and add the fixed depth
recursion note.
9. Land the PoCs as regression corpus. Copy the three inputs and the
generator logic (`/tmp/e10_gen.py`) into `fuzz/corpus/` so the AVI
overflow and MKV growth stay caught. That step belongs to the fuzz owner.

## Appendix: claim by claim verdicts

Accurate means the code does what SECURITY.md says, at the cited place or
close enough that the drift is one function. Inaccurate means the claim is
wrong, stale, or misleading as written. Unverifiable means this review did
not rerun the evidence.

| # | Claim in SECURITY.md | Verdict | Evidence |
| --- | --- | --- | --- |
| 1 | Checked helpers exist, allocator uses them, reader bounds reads, buffer has no total cap | Accurate | `src/memory/fc_alloc.c:173`, `src/memory/fc_alloc.c:198`, `src/memory/fc_buffer.c:45`, `src/memory/fc_buffer.c:182` |
| 2 | Image ceilings 16384 and 64 M pixels, validated in create | Accurate | `include/framecore/fc_image.h:9`, `include/framecore/fc_image.h:10`, `src/image/fc_image.c:66`, `src/image/fc_image.c:260` |
| 3 | Audio ceilings 64 channels, 768000 rate, 256 M frames, checked total in create | Accurate | `include/framecore/fc_audio.h:9` to `include/framecore/fc_audio.h:11`, `src/audio/fc_audio.c:105`, `src/audio/fc_audio.c:122` (mul line drifted from the cited 105) |
| 4 | PNG validates IHDR first, inflate caps at 512 MiB counting existing output, exact size required after | Accurate | `src/codec/fc_png.c:151`, `src/codec/fc_png.c:278`, `src/codec/fc_deflate.c:10`, `src/codec/fc_deflate.c:94`, `src/codec/fc_png.c:311` |
| 5 | Small IHDR with large IDAT can allocate up to 512 MiB before rejection | Accurate | Inflate at `src/codec/fc_png.c:278` runs before the exact check at `src/codec/fc_png.c:311` |
| 6 | JPEG SOF dimensions validated, coefficient sizes checked, progressive unsupported | Accurate | `src/codec/fc_jpeg.c:705`, `src/codec/fc_jpeg.c:861`, `src/codec/fc_jpeg.c:557`, `include/framecore/fc_jpeg.h:14` |
| 7 | BMP dimensions validated, pixel end checked inside buffer | Accurate | `src/codec/fc_bmp.c:137`, `src/codec/fc_bmp.c:166` to `src/codec/fc_bmp.c:172` |
| 8 | PPM dimensions validated, digit overflow guard, raster length checked and required in full | Accurate | `src/codec/fc_ppm.c:162`, `src/codec/fc_ppm.c:49`, `src/codec/fc_ppm.c:217` to `src/codec/fc_ppm.c:225` |
| 9 | WAV channel and rate checked in fmt walk, checked chunk advances, frame cap applied | Accurate | `src/audio/fc_wav.c:125`, `src/audio/fc_wav.c:322`, `src/audio/fc_wav.c:351` |
| 10 | FLAC per frame cap, checked sample storage, STREAMINFO total must match, rate check after decode | Accurate | `src/audio/fc_flac.c:1304`, `src/audio/fc_flac.c:1105`, `src/audio/fc_flac.c:1320`, `src/audio/fc_flac.c:1325` |
| 11 | MP3 decoded total checked against frame cap before output buffer | Accurate | Cap at `src/audio/fc_mp3.c:2160`. Note probe has no cap at `src/audio/fc_mp3.c:2122` and the scan table is built before the decode cap. |
| 12 | MP3 free format and Layer I/II unsupported | Accurate | `include/framecore/fc_mp3.h:12`, `src/audio/fc_mp3.c:648`, `src/audio/fc_mp3.c:653` |
| 13 | AAC frame length checked against remaining input, cumulative cap, CRC skipped, TNS unsupported | Accurate | `src/audio/fc_aac.c:1944`, `src/audio/fc_aac.c:1952`, `src/audio/fc_aac.c:19`, `src/audio/fc_aac.c:1257` |
| 14 | MP4 box walk truncated past buffer or parent | Accurate | `src/video/fc_mp4.c:237`, `src/video/fc_mp4.c:259` |
| 15 | MP4 table counts checked against payload with checked multiply, stsz included | Accurate | `src/video/fc_mp4.c:525`, `src/video/fc_mp4.c:671` |
| 16 | MP4 constant size count capped at input plus 1024, chunk map must match exactly, sample offset plus size must fit | Accurate | `src/video/fc_mp4.c:959`, `src/video/fc_mp4.c:965` to `src/video/fc_mp4.c:979`, `src/video/fc_mp4.c:1018` |
| 17 | MP4 extraction repeats the offset check and returns bounds error | Accurate | `src/video/fc_video_pipeline.c:84` |
| 18 | Transcode cap of 100000 frames bounds the work | Inaccurate | Count cap at `src/video/fc_video_pipeline.c:296` is real. Memory is unbounded by it. Frames held at `src/video/fc_video_pipeline.c:320`, decode happens before the check at `src/video/fc_video_pipeline.c:262`. |
| 19 | MKV element sizes checked against remaining buffer | Accurate | `src/video/fc_mkv.c:225`, `src/video/fc_mkv.c:493` (SECURITY.md cited nearby examples) |
| 20 | MKV nesting depth capped at 32 | Inaccurate | Constant at `src/video/fc_mkv.c:19` and checks exist, for example `src/video/fc_mkv.c:629`. The call graph is fixed depth. Data driven nesting never recurses, so the cap wording oversells what it does. |
| 21 | MKV track map at most 128, streams at most 8 | Accurate | `src/video/fc_mkv.c:20`, `src/video/fc_mkv.c:409`, `include/framecore/fc_video.h:11` |
| 22 | MKV has no sample ceiling, growth checked, table tracks input size | Inaccurate | No ceiling and checked growth are right (`src/video/fc_video.c:74`). Proportion claim is wrong. Fixed lacing gives 256 samples per 8 input bytes. See confirmed issue 1. |
| 23 | AVI RIFF size must fit, chunk sizes must fit enclosing range | Accurate | `src/video/fc_avi.c:681`, `src/video/fc_avi.c:609`, `src/video/fc_avi.c:702` |
| 24 | AVI idx1 ignored by design | Accurate | `src/video/fc_avi.c:28`, `src/video/fc_avi.c:733` |
| 25 | AV1, H.265, VP8, VP9 frame decode returns unsupported | Accurate | `src/video/fc_av1.c:375`, `src/video/fc_h265.c:842`, `src/video/fc_vp8.c:286`, `src/video/fc_vp9.c:266` |
| 26 | AV1, H.265, VP8 probes check dimensions, VP9 probe does not | Accurate | `src/video/fc_av1.c:229`, `src/video/fc_h265.c:306`, `src/video/fc_vp8.c:262`, `src/video/fc_vp9.c:91` to `src/video/fc_vp9.c:108` |
| 27 | H.264 frame decode had no implementation | Inaccurate | Stale. Implementation at `src/video/fc_h264.c:3459`, probe at `src/video/fc_h264.c:3370`, declared at `include/framecore/fc_h264.h:54`. |
| 28 | Container extraction uses MJPEG and H.264 only | Accurate | `src/video/fc_video_pipeline.c:90` to `src/video/fc_video_pipeline.c:103` |
| 29 | Container, WAV, and MP3 file readers slurp whole files with no ceiling | Accurate | `src/video/fc_video.c:299`, `src/audio/fc_wav.c:357`, `src/audio/fc_mp3.c:2253`. List is incomplete. PNG, FLAC, BMP, PPM readers do the same. |
| 30 | MP3 scan grows by plain doubling without checked multiply | Accurate | Still true at `src/audio/fc_mp3.c:924` to `src/audio/fc_mp3.c:926`. Line moved from the cited 798. 32 bit wrap needs an input too large for a 32 bit address space. |
| 31 | Video probe clears codec private pointers | Accurate | Comment at `src/video/fc_video.c:22`, code at `src/video/fc_video.c:228` |
| 32 | No container fuzz target yet, two fuzz targets total | Inaccurate | Stale. `fuzz/fuzz_video.c:13` exists and CMake globs all fuzz sources at `CMakeLists.txt:267` to `CMakeLists.txt:288`, which builds a video target. |
| 33 | CI runs address plus undefined, thread, and memory sanitizer jobs | Accurate | `.github/workflows/ci.yml:66` to `.github/workflows/ci.yml:104` |
| 34 | Clang-tidy appendix counts and tool versions from 2026-12-28 | Unverifiable | Not rerun in this review. Host has clang-tidy. Counts scoped to core, memory, and thread units only. |
| 35 | Helgrind was not run | Unverifiable | Valgrind is absent on this host, consistent with the claim. Whether it ran elsewhere is outside this review. |

Tally. 35 claims checked. 28 accurate. 5 inaccurate. 2 unverifiable.

## Runs performed

One locked build. Clang Debug, address plus undefined sanitizers, library
only, plus the standalone video fuzz harness. Output in `/tmp/fc-e10`.

One locked run batch. AVI PoC under UBSan halt on error, exit 1 with the
trace in confirmed issue 3. MKV PoC exit 0, ASan RSS 380,160 KiB. MP4 small
PoC exit 0 in 0.92 s. MP4 big PoC killed by 6 s timeout, exit 124.

Nothing else ran. No ctest. No benchmarks. No code edits.
