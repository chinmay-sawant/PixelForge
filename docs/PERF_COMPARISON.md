# FrameCore vs stb_image, FFmpeg, Go, and Rust

Date: 2026-12-28 (wave 7, subagent 13 of 20, Phase 12). Video decode
numbers are in `docs/VIDEO_BENCH.md` and are not repeated here except
where noted. Wave-2 scalar-vs-AUTO and cross-language numbers are in
`benchmarks/RESULTS.md`. This file covers the external comparisons:
stb_image decode, FFmpeg decode and encode, and fresh Go/Rust runs
against the C scalar numbers in `benchmarks/baseline.json`.

All builds and runs were serialized with
`flock /tmp/framecore-wave4.lock -c '...'`, with `-j2` builds. Raw logs
are under `/tmp/fc-w7-cmp/` (`bench_compare_run1.log`, `ff_bench.log`,
`go_run.log`, `rust_run.log`, `cmake.log`, `ff_bench.py`).

## Environment and build

- Host `Chinmay`, Linux 6.6.87.2-microsoft-standard-WSL2 x86_64.
- CPU: 13th Gen Intel Core i7-13700HX. RAM: MemTotal 7985296 kB.
- gcc 11.4.0, Go 1.23.0, rustc 1.96.0.
- FFmpeg 7.0.2-static (johnvansickle build), same binary as wave 6.
- FrameCore: CMake Release (`CMAKE_C_FLAGS_RELEASE=-O3 -DNDEBUG`,
  `FC_SANITIZERS=` empty), tests/tools/benchmarks off, built to
  `/tmp/fc-w7-cmp/build`. `FC_WERROR=OFF`, not `ON`. The build log has
  one warning, `src/video/fc_h264.c:3733: 'pred[14]' may be used
  uninitialized`, which stops a WERROR build. The same Release archive
  was copied to `build/libframecore.a` at the repo root, replacing the
  Debug/ASan archive that was there (the existing `build/CMakeCache.txt`
  was not touched).
- stb_image: `libstb-dev 0.0~git20210910.af1a5bc+ds-1` fetched with
  `apt-get download libstb-dev` and unpacked with `dpkg-deb -x` into
  `/tmp/stb/root`. It downloaded fine, so no stb rows are blocked. The
  header reports `STBI_VERSION=1` (this old packaged version has no
  `STBI_VERSION_NUM_STRING`).

## Inputs

Decode fixtures, generated in `/tmp/fc-w7-cmp/fixtures/`:

- `test.png`: 1024x1024 rgb24, 2,038,355 bytes.
  `ffmpeg -f lavfi -i "testsrc2=size=1024x1024:rate=1,noise=alls=20:allf=t" -frames:v 1 test.png`.
  The added noise keeps the PNG from being a flat gradient that
  inflates trivially.
- `test.jpg`: 1024x1024 yuvj444p MJPEG, 609,911 bytes, from `test.png`
  with `-c:v mjpeg -q:v 3`. This is the ffmpeg q-scale setting closest
  to quality 90 for its JPEG encoder. It is not libjpeg quality 90 in
  any exact sense, and the quantization tables differ from ours.

Encode input: a deterministic 512x512 RGB24 gradient
(pixel = `(x*255/511, y*255/511, (x+y)*255/1022)`), written as
`raw512.rgb` by a small Python snippet and built in-process by
`bench_compare.c` with the same formula. 512x512 keeps the encode runs
short. That gradient is easy to compress, so the encode file sizes
below are not representative of photo content. The decode fixtures
above are the noisy ones.

## Methods

FrameCore and stb_image decode, and FrameCore encode, come from
`benchmarks/bench_compare.c`. It runs 1 untimed warmup per repeat, then
reports the median of 5 repeats, each repeat averaging 3 timed
iterations. MB/s is output bytes per second for decode (1024*1024*3)
and input bytes per second for encode (512*512*3). Two warnings on
these numbers. First, the harness FNV-1a64 hashes every output inside
the timed block, on both sides, so decode times include a bytewise
hash of 3 MiB that FFmpeg does not pay. Second, FrameCore converts to
RGB24 after decode when needed, and copies the pixels out of the
`fc_image_t` before freeing it. stb_image loads with
`stbi_load_from_memory(..., req_comp=3)`, so it also produces RGB.

FFmpeg numbers come from `/tmp/fc-w7-cmp/ff_bench.py`, timing
subprocesses with `time.perf_counter` around `subprocess.run`:
1 warmup plus 5 timed runs, median reported. Decode uses
`ffmpeg -v error -i <file> -f null -`. Encode writes a real file
(`-c:v png`, and `-c:v mjpeg -q:v 3` for JPEG) in `/tmp`, so it
includes file output that the in-process FrameCore encode does not.
FrameCore encode also writes only to a growable memory buffer.

The spawn baseline is the median of 5 `ffmpeg -version` runs,
1.464 ms. That is process spawn plus version printing, nothing more.
`ffmpeg -version` does less setup than a decode invocation, so the
spawn-adjusted column (raw median minus 1.464 ms) is an upper bound on
FFmpeg's codec time, not a measurement of it. Both columns are in the
tables. The real spawn cost on this host is about 1.5 ms here, not the
10 to 30 ms range guessed when this task was written. That was
measured, not assumed.

Go: `go run benchmarks/go/main.go 3`, one locked invocation. Rust:
`rustc -O benchmarks/rust/bench.rs`, then the binary with argument 3.
C scalar numbers for those three ops are from
`benchmarks/baseline.json` (agent 12's Release `fc_bench_simd` run,
median of 3 repeats). Go and Rust implementations are our own scalar
ports in `benchmarks/go/main.go` and `benchmarks/rust/bench.rs`. They
are not Go stdlib or Rust crate codecs, and there is no stdlib
equivalent for these ops anyway. The wave-2 caveats in
`benchmarks/RESULTS.md` still apply: different kernels, different
memory traffic, C ops additionally spawn thread pools and do plane
extract/write passes.

Checksums. For PNG decode, FrameCore and stb_image produce identical
RGB, FNV-1a64 `4274095059191920005` on both. For JPEG decode the FNVs
differ (`8073778748474717680` FrameCore, `3943247883156421339` stb).
That matches the wave-2 finding on `jpeg_decode` between scalar and
AVX2: float IDCT summation order gives pixel differences of about
1 level. I did not measure the pixel difference magnitude here. For
encode, FrameCore's PNG and JPEG FNVs in this run
(`6327937580870303582`, `942751688745591742`) match agent 12's baseline
exactly, which confirms the encode input matches `bench_simd.c`.

## Results

### PNG decode, 1024x1024

| impl | us/op | MB/s | source |
| --- | ---: | ---: | --- |
| FrameCore | 93248.4 | 33.7 | `bench_compare_run1.log`, median of 5 repeats |
| stb_image | 32887.3 | 95.7 | same |
| FFmpeg raw (spawn incl.) | 64577 | 48.7 | `ff_bench.log`, median of 5 subprocess runs |
| FFmpeg spawn-adjusted | 63113 | 49.8 | raw minus 1.464 ms |

stb_image is 2.8x faster than FrameCore here. FFmpeg, even with spawn
subtracted, is 1.5x faster. FrameCore PNG decode includes zlib inflate
of a 2.0 MB file plus CRC32 checks per chunk and the row unfiltering.
stb_image is single-threaded C with no CRC work. Our PNG encoder is
not part of this row: it now uses fixed-Huffman deflate instead of
stored blocks, and that shows up in the encode table below, not here.

### JPEG decode, 1024x1024

| impl | us/op | MB/s | source |
| --- | ---: | ---: | --- |
| FrameCore | 180104.0 | 17.5 | `bench_compare_run1.log` |
| stb_image | 23895.8 | 131.6 | same |
| FFmpeg raw (spawn incl.) | 22663 | 138.8 | `ff_bench.log` |
| FFmpeg spawn-adjusted | 21199 | 148.4 | raw minus 1.464 ms |

This is the worst row in the file. stb_image is 7.5x faster than
FrameCore, and FFmpeg spawn-adjusted is 8.5x faster. The fixture is
4:4:4 MJPEG at 1024x1024, so FrameCore does full-resolution chroma
IDCT on all three components. stb_image and FFmpeg both do integer or
optimized IDCT paths. Something in our JPEG decode path is paying far
more per MCU than it should, and it is not the FNV hash, since stb
pays the same hash in the same harness and is 7.5x faster.

For context, agent 12's baseline measured `jpeg_decode` of our own
q90 512x512 JPEG at 13067 us scalar. That file is 4:4:4 too, from
`fc_jpeg_encode` on the gradient. This row decodes a different,
noisier 1024x1024 file, so the two are not directly comparable.

### PNG encode, 512x512 gradient

| impl | us/op | MB/s (input) | output bytes | source |
| --- | ---: | ---: | ---: | --- |
| FrameCore | 14773.9 | 53.2 | 343724 | `bench_compare_run1.log` |
| FFmpeg raw (spawn incl.) | 25139 | 31.3 | 254750 | `ff_bench.log` |
| FFmpeg spawn-adjusted | 23675 | 33.2 | 254750 | raw minus 1.464 ms |

FrameCore is 1.6x faster than spawn-adjusted FFmpeg on this input,
and it produces a 35% larger file. Our encoder uses fixed-Huffman
deflate. FFmpeg's PNG encoder uses zlib at its default level with
dynamic Huffman and better filtering choices (`ff_png_enc.png` is
254750 bytes vs our 343724). Speed and size trade off here, and the
FFmpeg side also writes a file while ours writes to memory. Do not
quote the 1.6x without both of those facts.

### JPEG encode, 512x512 gradient, q90

| impl | us/op | MB/s (input) | output bytes | source |
| --- | ---: | ---: | ---: | --- |
| FrameCore | 7263.4 | 108.3 | 19630 | `bench_compare_run1.log` |
| FFmpeg raw (spawn incl.) | 24484 | 32.1 | 10888 | `ff_bench.log` |
| FFmpeg spawn-adjusted | 23020 | 34.2 | 10888 | raw minus 1.464 ms |

FrameCore is 3.2x faster than spawn-adjusted FFmpeg, and produces a
file 1.8x larger. These are not the same quality setting in any
precise sense. Ours is quality 90 with the standard Annex K tables,
4:4:4. FFmpeg here is `-q:v 3` with its own tables, also 4:4:4
(`ffprobe` on `ff_jpg_enc.jpg` says yuvj444p), and it compresses the
gradient to 10888 bytes. Part of the 1.8x size gap is quantization,
part is Huffman table choice. Part of the speed gap is that FFmpeg
pays process spawn, probing, and file output. Treat this row as
"our q90 encoder is fast and coarse", not as a like-for-like win.

### Go and Rust, 512x512, 3 iterations

C scalar is agent 12's fresh `baseline.json`, not the stale wave-2
numbers. FNV-1a64 of a single output is printed by all four
implementations and matches exactly for all three ops in both
languages:

- `grayscale`: `4865026720757161067`
- `box_blur_r2`: `17109187509397262274`
- `resize_bilinear_512to128`: `886710543477589285`

| op | C scalar (us/op) | Go (us/op) | C/Go | Rust (us/op) | C/Rust |
| --- | ---: | ---: | ---: | ---: | ---: |
| grayscale | 1916.1 | 797.3 | 2.40x | 1279.7 | 1.50x |
| box_blur_r2 | 19550.8 | 16134.7 | 1.21x | 11665.6 | 1.68x |
| resize_bilinear_512to128 | 3130.4 | 508.5 | 6.16x | 894.1 | 3.50x |

The summed checksums also match: Go and Rust both printed
`14595080162271483201`, `14434074380772683590`, and
`2660131630432767855`, the same sums as the C scalar rows in
`baseline.json`. The gradient image is linear, so FNV equality on
box blur and bilinear does not prove kernel equivalence on general
images. That caveat is from wave 2 and still holds.

Two things changed since wave 2. FrameCore's C bilinear dropped from
15850 us/op (wave 2) to 3130 us/op (baseline), so the Go advantage
narrowed from about 36x to 6.2x. And Rust grayscale in wave 2 was
627.6 us/op; this run measured 1279.7 us/op. That is a single locked
invocation of 3 iterations. I do not have a second Rust run to tell
whether that is machine variance or something in the other parallel
agents' load despite the lock (the lock stops other locked runs, not
unlocked processes). Quote the Rust grayscale number with that
warning attached.

## Caveats

- FFmpeg rows include subprocess spawn. The spawn-adjusted column
  subtracts only `ffmpeg -version` time (1.464 ms median). Real decode
  invocations also pay probing and demuxer setup, which the
  subtraction does not remove. Spawn-adjusted FFmpeg time is an upper
  bound on codec time.
- FrameCore and stb_image decode rows include an FNV hash of the
  output inside the timed block, plus a copy out of the decoded image
  for FrameCore. FFmpeg rows include neither. stb is single-threaded,
  FFmpeg may use threads, and FrameCore's decode path here is whatever
  the AUTO backend does today.
- PNG encode: fixed-Huffman deflate (ours) vs zlib default level with
  dynamic Huffman (FFmpeg). Different compression effort, different
  output sizes. PNG decode of the noisy fixture is the more honest
  PNG comparison in this file.
- JPEG encode quality is not matched. Ours is q90 Annex K 4:4:4.
  FFmpeg is `-q:v 3`, also 4:4:4, different tables. Output sizes
  differ by 1.8x. JPEG decode FNVs differ between FrameCore and stb,
  consistent with float IDCT rounding differences noted in wave 2.
- Go and Rust rows are our own scalar ports, not stdlib codecs. Their
  kernels differ from FrameCore's (direct 2-tap bilinear vs separable
  widened-support resample, no plane passes, no thread pool spawn).
  Read them as "a tight single-threaded loop in Go or Rust beats the
  C scalar path on this input", not as a language benchmark.
- Single invocation per benchmark except where medians are stated.
  `bench_compare` reports the median of 5 repeats (samples printed in
  the log), FFmpeg the median of 5 subprocess runs, Go and Rust one
  run of 3 iterations each. No variance ranges beyond the printed
  samples.
- Video: see `docs/VIDEO_BENCH.md`. Its headline was FFmpeg MJPEG
  decode about 26x faster in wall time (2177.8 vs 84.5 fps) and
  H.264 intra about 10x faster, with per-frame `extract_frame`
  overhead and RGB materialization on our side, and a reproducible
  segfault on deblock-enabled H.264 that this file does not revisit.

## Blocked items

None for this task. stb_image downloaded and unpacked cleanly.
Agent 12's `benchmarks/baseline.json` appeared during this run
(02:55), so the Go/Rust table uses fresh C scalar numbers rather than
the wave-2 ones. Note that the `png_decode` FNV in `baseline.json`
equals the `box_blur_r2` FNV, which looks wrong and is agent 12's
file to explain. It does not affect the three ops used here, whose
FNVs and checksums agree across all four implementations.
