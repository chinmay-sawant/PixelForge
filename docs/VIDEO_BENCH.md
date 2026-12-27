# Video decode throughput: FrameCore vs FFmpeg

Date: 2026-12-28 (wave 6, subagent 14). One machine, one library build
(the fixture-(b) crash needed two small follow-up locked runs: an ASan
trace and the no-deblock re-encode; all builds/runs serialized behind
`flock /tmp/framecore-wave4.lock`, `-j2`). Raw run logs kept outside
the repo at `/tmp/fc-w4-s14/run3.log` (main) and `run4.log` ((b′)).

This measures *decode throughput only* — how many frames per second each
decoder produces on identical fixture files. It is not a quality or
completeness comparison: the two sides are not decoding the same thing
on fixture (c), and they do not do the same work per frame in general
(see "Caveats").

## Harness: `benchmarks/bench_video.c`

The public API has no sample-list iterator and no streaming decoder —
only `fc_container_extract_frame(container, stream, timestamp_us,
&frame)`, which decodes the sample at or before a timestamp. The
harness therefore:

- opens the file with `fc_container_open_file`, takes the first video
  stream from `fc_container_info`, and steps timestamps by the frame
  duration (1/fps from the stream info; 25/1 fallback when the
  container reports no fps, mirroring `fc_video_transcode_mjpeg`);
- uses the *midpoint* of each step interval
  (`i * frame_duration + frame_duration/2`). Parsers truncate frame
  durations and sample timestamps to whole microseconds (33333 µs at
  30 fps), so a step-start timestamp can land 1 µs before the intended
  sample and re-decode the previous frame; the midpoint lands inside
  the intended frame's interval either way;
- bounds the step count as `round(duration_us / frame_duration_us)`
  from the stream/container duration. With no known duration the count
  cannot be bounded (extract_frame repeats the last sample for later
  timestamps), so the harness errors out rather than guessing;
- counts each step as **decoded** (`FC_OK`), **skipped**
  (`FC_ERR_UNSUPPORTED`, e.g. H.264 P/B frames — the pipeline decodes
  keyframes stand-alone and refuses non-keyframes), or **failed**
  (any other status). Stepping continues past skipped frames;
- runs 1 untimed warmup pass, then `iterations` timed passes
  (default 3, `bench_video <file> [iterations] [--json]`), and reports
  the **median pass time**;
- accumulates an FNV-1a64 checksum over each decoded frame's bytes
  (summed over frames and timed passes, like `bench.c`) so decoded
  frames cannot be optimized away; hashing is inside the timed passes,
  again like `bench.c`. `checksum_per_pass` is one timed pass's sum.

Reported rates: `fps` = decoded frames per pass / median pass seconds;
`attempted_steps_per_sec` = all steps per pass / median pass seconds.
The pass wall time includes every skipped frame's extract attempt, so
on a mostly-skipped file `fps` is a hybrid number (see caveats) —
read it together with the decoded/skipped/failed counts.

## Fixtures

All generated with the installed ffmpeg (version below) from
`testsrc2=size=640x360:rate=30`, in `/tmp/fc-w4-s14/fixtures/`:

| file | encoding command (video only) | content |
| --- | --- | --- |
| `bench_mjpeg.avi` | `-frames:v 150 -c:v mjpeg` (5 s of input) | MJPEG AVI, 640×360, 150 frames, every frame a keyframe |
| `bench_h264_intra.mp4` | `-frames:v 90 -c:v libx264 -profile:v baseline -coder 0 -g 1 -keyint_min 1 -sc_threshold 0 -bf 0 -pix_fmt yuv420p` (3 s) | H.264 baseline/CAVLC, all-intra MP4, 640×360, 90 frames, every frame a keyframe (deblocking at x264 default: on) |
| `bench_h264_intra.mp4` regenerated as (b′) | same + `-x264opts no-deblock` | baseline/CAVLC all-intra with deblocking disabled — the configuration `fc_h264.h` documents as supported (the original file was kept as `bench_h264_intra_deblock.mp4`) |
| `bench_h264_gop.mp4` | `-frames:v 90 -c:v libx264 -pix_fmt yuv420p` (3 s) | H.264 MP4 with default GOP/B-frames, 640×360, 90 frames, mostly P/B |

## FFmpeg reference

Per fixture: `ffmpeg -v error -i <fixture> -f null -` (decodes and
discards every frame, including P/B), timed from Python
(`time.perf_counter` around the subprocess): 1 warmup + 3 timed runs,
median reported. Frame counts come from `ffprobe` (`nb_frames`) and
match the generation commands above.

## Results

Ours: median pass seconds over 3 timed passes (+1 warmup), FNV hashing
included. FFmpeg: median wall seconds over 3 timed subprocess runs
(+1 warmup), process spawn included. All fixtures 640×360.

| fixture | ours: decoded / skipped / failed (steps) | ours: median pass | ours: fps (decoded) | ours: µs/decoded frame | FFmpeg: frames | FFmpeg: median | FFmpeg: fps |
| --- | --- | --- |--- | --- | --- | --- | --- |
| (a) MJPEG AVI, 150 f | 150 / 0 / 0 (150) | 1.775401 s | 84.488 | 11836.0 | 150 | 0.068877 s | 2177.8 |
| (b) H.264 baseline all-intra MP4, 90 f | **segfault** (see finding below) | — | — | — | 90 | 0.054493 s | 1651.6 |
| (b′) same, `-x264opts no-deblock` | 90 / 0 / 0 (90) | 0.506374 s | 177.734 | 5626.4 | 90 | 0.050408 s | 1785.4 |
| (c) H.264 default-GOP MP4, 90 f | 0 / 91 / 0 (91) | 0.000029 s | 0 (exit 1) | — | 90 | 0.071643 s | 1256.2 |

FFmpeg per-run times (s): (a) 0.069850 / 0.068877 / 0.065722;
(b) 0.054493 / 0.053827 / 0.069373; (b′) 0.050408 / 0.049787 / 0.073930;
(c) 0.076205 / 0.064574 / 0.071643.

Checksums (ours): (a) `checksum_per_pass=17114572661647786349`,
`checksum` (3 passes) `=14450229837524255815` (= 3× per-pass mod 2⁶⁴,
as expected); (b′) `checksum_per_pass=18322229973289340070`,
`checksum=18073201772448916978` (also exactly 3× per-pass mod 2⁶⁴);
(c) 0 (nothing decoded).

Reading the table:

- (a) and (b′) are like-for-like rows: both sides decode every frame.
  FFmpeg's wall time is ~26× lower on (a) (2177.8 vs 84.5 fps) and
  ~10× lower on (b′) (1785.4 vs 177.7 fps). Our pass includes
  per-frame `extract_frame` sample-table scans, RGB materialization,
  and the FNV hash; FFmpeg's includes process spawn but no hashing
  and no RGB output. The gaps are real but not pure codec-kernel
  gaps (see caveats). Note (b) intra-only H.264 decode is also faster
  per frame than our MJPEG path (5626 vs 11836 µs/frame) on this
  content — testsrc2 MJPEG frames are large and detailed.
- (c): ours returned `FC_ERR_UNSUPPORTED` at *every* step, including
  the IDR keyframe — the fixture is High profile with CABAC and
  deblocking enabled, outside the intra decoder's documented subset
  (`fc_h264.h`: I-slices only with deblocking disabled). Nothing was
  decoded, so there is no ours-fps to compare; the 29 µs pass and
  3.1M attempted steps/s measure only the extract-attempt overhead.
  Note also steps=91 vs 90 real frames: the step count comes from the
  parser-reported duration (3033332 µs on this file), which overshoots
  the ffprobe duration by one frame interval — the public API exposes
  no sample count to do better.
- (b) as originally generated (task-spec encoding, deblocking left at
  the x264 default) **segfaults our decoder on the first pass**
  (exit 139, reproducible). Per `fc_h264.h` this stream should be
  refused cleanly with `FC_ERR_UNSUPPORTED` (deblocking enabled), not
  crash — the header even promises garbage/truncated input yields
  clean errors, "never UB". Fixture (b′) re-encodes with
  `-x264opts no-deblock` (the documented supported configuration, as
  in the project's own test fixture) to measure the decoder on
  streams it claims to handle; that variant decodes all 90 frames.

### Finding: H.264 intra segfault on deblock-enabled baseline stream

Reproducible on the first warmup pass of `bench_video` (exit 139).
An ASan build of the harness (`gcc -g -O1 -fsanitize=address`, same
uninstrumented library) localizes it inside the library, not the
harness — frame #3 is the `fc_container_extract_frame` call in
`decode_pass`:

```
ERROR: AddressSanitizer: attempting free on address which was not malloc()-ed
    #0 __interceptor_free
    #1 fc_mem_free (libframecore.a)
    #2 fc_h264_decode_frame (libframecore.a)
    #3 decode_pass benchmarks/bench_video.c:209
    #4 main benchmarks/bench_video.c:381
0x...400 is located 6624 bytes to the right of 58912-byte region
previously allocated by fc_mem_calloc
```

So `fc_h264_decode_frame`'s cleanup frees a pointer that is not the
base of a `fc_mem_calloc` allocation (the bad address sits exactly
65536 bytes past that region's start). The same build decodes the
no-deblock variant, MJPEG, and rejects the High-profile GOP file
cleanly, so the bad free is specific to this stream's decode/cleanup
path (`src/video/fc_h264.c` was changing during this wave — a
`fc_h264_p.c` and a deblocking implementation appeared mid-run — so
line references are from the snapshot built here). This is filed as a
finding for the H.264 owner; it is not worked around in the harness.

## Caveats (read before quoting any number)

- **Fixture (c) is not an equivalence.** FFmpeg decodes all 90 frames
  (I+P+B, with decode-forward and frame reordering); FrameCore
  decodes only keyframes and counts the rest as skipped (on this
  particular file it decoded none — see Results). Its
  `fps` there divides keyframes-only by a pass that still pays an
  extract attempt per skipped frame — compare `attempted_steps_per_sec`
  for the stepping overhead, and do not rank the two `fps` values.
- **Extract-per-frame API overhead.** Our side calls
  `fc_container_extract_frame` once per frame: each call re-scans the
  stream's sample table to find the sample at-or-before the timestamp
  and allocates/destroys an `fc_image_t` per frame. A streaming decoder
  (FFmpeg) has neither cost. These numbers measure the current public
  API path, not a hypothetical streaming decoder on the same kernels.
- **Timestamp stepping, not sample iteration.** Steps are uniformly
  spaced by 1/fps; variable-frame-rate files would be stepped
  unevenly (duplicate/missed samples). All fixtures here are CFR 30 fps.
- **FNV checksum inside the timed passes** (both the harness's own
  design, consistent with `bench.c`): a bytewise hash over every
  decoded frame's pixels is part of our per-pass time and has no
  counterpart on the FFmpeg side.
- **Threads.** FFmpeg's default decoder threading was left as-is (the
  exact command above, per the task spec); the FrameCore extract loop
  is single-threaded. This is a configuration difference, not noise.
- **Output formats differ.** FFmpeg decodes to its internal frames and
  discards them via the null muxer; FrameCore materializes an RGB
  `fc_image_t` per frame (colour conversion included in our time).
- **lavapipe/GPU: n/a.** No hardware decode path is exercised; the
  software MJPEG/H.264 paths are what ran.
- Small files (≤150 frames): process startup and container probing are
  a visible share of the FFmpeg wall time (subprocess spawn included);
  our harness excludes open/probe from the timed passes.
- Variance: single locked invocation, median of 3 passes/runs, machine
  otherwise idle as far as known; no min–max spread is reported for
  our side beyond the raw log. Treat ratios as indicative.

## Environment and build

- Host: `Chinmay`, `Linux 6.6.87.2-microsoft-standard-WSL2 x86_64`
  (WSL2 on Windows), CPU `13th Gen Intel(R) Core(TM) i7-13700HX`,
  MemTotal 7985296 kB.
- Compiler: `gcc (Ubuntu 11.4.0-1ubuntu1~22.04.2) 11.4.0`.
- FFmpeg: `ffmpeg version 7.0.2-static https://johnvansickle.com/ffmpeg/  Copyright (c) 2000-2024 the FFmpeg developers`
  (ffprobe same version, Python 3.13.10 timing wrapper).
- Library: CMake Release (`CMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG`,
  `FC_SANITIZERS=` empty), tests/tools/benchmarks off, built `-j2` to
  `/tmp/fc-w4-s14/build`.
  **Deviation, recorded honestly:** `FC_WERROR=OFF` instead of the
  protocol's `ON` — at the time of this run a stock
  Release+`FC_WERROR=ON` build stops in `src/video/fc_h264.c`
  (`pred[p]` may-be-used-uninitialized in `fc_h264_decode_mb`, and an
  implicit declaration of `abs` in the deblocking code, which never
  includes `<stdlib.h>`). Those files are outside this task's scope;
  the warnings were left visible in the raw log, not suppressed.
  Numbers above are therefore from a default-warnings Release build.
- Harness: manual link, per the task spec (no CMake target exists for
  it yet):
  `gcc -O2 -std=c17 -Wall -Wextra -Iinclude benchmarks/bench_video.c /tmp/fc-w4-s14/build/libframecore.a -lm -pthread -o /tmp/fc-w4-s14/bench_video`
  (compiled warning-free; the library object code is the `-O3` build).
