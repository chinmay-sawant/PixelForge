# Changelog

All notable changes to FrameCore will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html)
as adapted for 0.x in `docs/VERSIONING.md`.

<!--
At the first tag, split the Unreleased section below into per-version
sections. Follow docs/RELEASING.md. Do not invent a release date for a
version that has no tag.
-->

## [Unreleased]

This section describes everything in the tree today. There is no tagged
release and no commit yet, so this is not a released 0.1.0 section.

`CMakeLists.txt` reads version 0.1.0 today. That number is a planned
release number. The code in the tree already covers later milestones, so
the version in CMake does not describe how much code exists. See the
milestone table in `docs/RELEASING.md` for the mapping and tick counts.

Milestone summary for this Unreleased tree:

- v0.1.0, Phases 1 and 2, is code complete (16 of 16 tasks ticked).
- v0.2.0, Phase 3, is code complete (10 of 10 tasks ticked).
- v0.3.0, Phase 4, is code complete (12 of 12 tasks ticked).
- v0.4.0, Phases 5 and 6, is partial. Phase 5 is complete (11 of 11).
  Phase 6 has 7 of 9 tasks ticked. The ThreadSanitizer and helgrind run
  and the thread scaling benchmark are still open.
- v0.5.0, Phase 7, is code complete (11 of 11 tasks ticked).
- Later work is also in the tree. Phase 8 has 13 of 14 tasks ticked,
  Phase 9 has 3 of 12, Phase 10 has 11 of 11, and Phase 11 has 5 of 12.
  Phase 12, benchmarking and release, has 0 of 12.

Counts above were counted from checkbox lines in `plans/phase-*.md` on
2026-12-28. Recount them at release time. `docs/RELEASING.md` has the
command.

### Added

Library core and foundation, Phase 1, target v0.1.0.

- C17 static library built with CMake, with public headers in
  `include/framecore/` and sources grouped by subsystem under `src/`.
- Error codes and status handling in `fc_error.h`, and logging in
  `fc_log.h` (`src/core/`).
- Compiler warning settings, optional `-Werror` through `FC_WERROR`,
  optional clang-tidy through `FC_RUN_CLANG_TIDY`, and sanitizer options
  through `FC_SANITIZERS`.
- CTest registration for each `tests/test_<name>.c` file, and GitHub
  Actions workflows in `.github/workflows/` for Linux, macOS and Windows
  builds and for sanitizer builds.

Memory, Phase 2, target v0.1.0.

- Allocation abstraction and aligned allocation in `fc_alloc.h`.
- Checked integer arithmetic in `fc_checked.h`.
- Bounds-checked buffer type in `fc_buffer.h`.
- Arena allocator, reusable buffer pool, and allocation and memory
  usage tracking in `src/memory/`.

Image storage and image codecs, Phase 3, target v0.2.0.

- RGB, RGBA and grayscale pixel buffers and pixel conversion in
  `fc_image.h`.
- PPM, BMP, PNG and JPEG decoding and encoding in `fc_ppm.h`,
  `fc_bmp.h`, `fc_png.h` and `fc_jpeg.h`.
- DEFLATE and zlib decompression in `fc_deflate.h`. The decompressor
  accepts stored blocks, fixed Huffman blocks and dynamic Huffman blocks.
- CRC32 and Adler32 helpers in `fc_deflate.h`.
- Image metadata extraction, dimension checks, and allocation limits for
  untrusted input.

Known limits in this group:

- DEFLATE compression in `fc_deflate_compress` and `fc_zlib_compress`
  emits stored blocks only. The header in `fc_deflate.h` says this in
  plain terms. Output is valid deflate and zlib data, and PNG files use
  it through `fc_zlib_compress`, but files are larger than a real
  compressor would produce. No fixed Huffman compression was found in
  `src/codec/fc_deflate.c` at the time this file was written. The fixed
  Huffman code in that file is on the decompression side.
- Adam7 interlaced PNG decoding returns `FC_ERR_UNSUPPORTED`.
- Progressive JPEG and arithmetic-coded JPEG return
  `FC_ERR_UNSUPPORTED`.

Image processing, Phase 4, target v0.3.0.

- Cropping, flipping and rotation in `fc_transform.h`.
- Nearest neighbour, bilinear, bicubic and Lanczos resizing through
  `fc_image_resize` in `fc_transform.h`.
- Grayscale conversion, box blur, Gaussian blur, sharpening and edge
  detection in `fc_filter.h`.
- Brightness, contrast and saturation, and alpha blending and
  compositing.
- Conversion between RGB, HSV and YUV in `fc_color.h`.
- Golden image regression tests under `tests/`.

Saturation on RGB24 and RGBA32 uses BT.601 luma-blend semantics. Other
formats keep the HSV path. `plans/README.md` records this. There is no
earlier tagged release to migrate from, so this Unreleased section
records it as the current behaviour.

SIMD and CPU dispatch, Phase 5, target v0.4.0.

- CPU feature detection in `fc_cpu.h`.
- Scalar reference kernels with SSE2, AVX2, AVX-512 and ARM NEON backends
  under `src/simd/`, selected at runtime with scalar fallback.
- SIMD kernels for the operation groups named in `src/simd/`, including
  conversion, resizing, filtering, adjustment, alpha, CRC32, Adler32 and
  DCT helpers.
- Checks that SIMD output matches the scalar reference.

AVX-512 and NEON backends compile in this tree, but `plans/README.md`
records that they were not executed on the development host. That host
has no AVX-512 CPU and no ARM machine. Runtime dispatch falls back to a
supported backend.

Threads, Phase 6, target v0.4.0, partial.

- Portable thread abstraction over POSIX threads and Windows threads in
  `fc_thread.h`.
- Thread pool with a work queue and cancellation.
- Bounded queue producer-consumer pipeline.
- Parallel row processing for image filters and resizers, and for codec
  row decoding where the format allows it.
- Thread safety rules for callers in `docs/THREAD_SAFETY.md`.
- Tests that check parallel output against serial output.

Still open in Phase 6 are the ThreadSanitizer and helgrind clean run on
the test suite, and the thread scaling benchmark. Benchmarking is
scheduled at project end under Phase 12, so no scaling number is claimed
here.

Audio, Phase 7, target v0.5.0.

- PCM sample buffers for mono and stereo in U8, S16, S24, S32 and float
  formats in `fc_audio.h`.
- WAV decoding and encoding in `fc_wav.h`, including PCM formats and
  metadata probing.
- Linear and sinc resampling through `fc_audio_resample` in
  `fc_audio_ops.h`.
- Mixing, gain, volume, pan and fades in `fc_audio_ops.h`.
- FFT and spectrum analysis in `fc_fft.h`.
- FLAC decoding in `fc_flac.h`, covering STREAMINFO, VORBIS_COMMENT
  metadata, constant, verbatim, fixed and LPC subframes, Rice partitions
  and wasted bits. A FLAC encoding API is also declared in `fc_flac.h`
  as `fc_flac_encode` and `fc_flac_encode_file`.
- MP3 decoding in `fc_mp3.h`.
- AAC LC decoding from ADTS streams for mono and stereo in `fc_aac.h`.
  The header comment in `src/audio/fc_aac.c` lists the supported subset.
- Audio metadata extraction for WAV and FLAC, and an ID3v1 based probe
  for MP3 as recorded in `plans/phase-07-audio.md`.
- Golden audio regression tests and an audio fuzz harness in `fuzz/`.

Known limits in this group:

- MP3 and AAC are decode only. There is no MP3 or AAC encoder, and
  `fcimg` writes WAV for audio output. See `README.md` and
  `docs/CLI.md` for the CLI limits.
- AAC support is ADTS LC mono and stereo only, with S16 output. SBR and
  PS, LATM, LTP and prediction, SSR gain control, and PCE, CCE and LFE
  elements return `FC_ERR_UNSUPPORTED` per the header comment in
  `src/audio/fc_aac.c`.
- PNS noise in AAC is energy matched. `docs/MP3_AAC_EVALUATION.md`
  records that it is not bit exact against the reference decoder.
- Inverse TNS code is present in `src/audio/fc_aac.c`, and
  `tests/test_aac_tns.c` contains a TNS fixture test. Older text in
  `docs/MP3_AAC_EVALUATION.md` and `plans/README.md` still describes
  TNS-active streams as unsupported. Reconcile those documents before
  the first tag. This changelog does not claim more than AAC LC decoding
  from ADTS.
- MP3 intensity and mixed block paths, and MPEG-2.5 at 12000 Hz, are
  recorded in `plans/README.md` as implemented but not fixture validated.
  No LAME delay trim is present.

Video containers, codecs and pipeline, Phase 8, target v0.6.0.

- Container probing and opening for MP4 and MOV, Matroska and WebM, and
  AVI in `fc_video.h` and `fc_avi.h`.
- Frame timestamp and stream model.
- MJPEG decoding using the JPEG decoder from Phase 3.
- Frame extraction, thumbnail generation, and a transcode pipeline in
  `fc_video.h`.
- Audio and video synchronisation model, and seeking by timestamp and
  keyframe index.
- H.264 baseline parsing and intra decoding in `fc_h264.h`.
- Evaluation and probe headers and parsers for H.265, VP8, VP9 and AV1
  in `fc_h265.h`, `fc_vp8.h`, `fc_vp9.h` and `fc_av1.h`, with evaluation
  notes in `docs/eval_h265.md`, `docs/eval_vp8.md`, `docs/eval_vp9.md`
  and `docs/eval_av1.md`.
- Matroska remux writing through `fc_video_remux_mkv` in
  `fc_mkv_write.h`.
- A video fuzz target in `fuzz/fuzz_video.c`.

Known limits in this group:

- There are no encoders for H.264, H.265, VP8, VP9, AV1 or MPEG-4.
  Transcode output is MJPEG AVI, as recorded in `plans/README.md`.
- H.264 frame decoding covers intra CAVLC I-slices only. CABAC, P and B
  slices, and deblocking enabled pictures return
  `FC_ERR_UNSUPPORTED`. Frame extraction does not decode forward through
  P-frames.
- H.265, VP8, VP9 and AV1 are probe and evaluation level in this tree.
  Frame decoding for them is unsupported.
- The FFmpeg decode throughput benchmark in Phase 8 is still open.
  No throughput number is claimed here.

GPU device interface and probes, Phase 9, target v0.7.0, partial.

- Device capability detection and backend enumeration in `fc_device.h`,
  covering CPU and named accelerator backends.
- Accelerated resize and box blur entry points in `fc_accel.h`. When a
  backend is unavailable or has no kernel for an operation, the CPU path
  runs and the backend used is reported as CPU.
- GPU code gated behind `FC_ENABLE_GPU`, which defaults to off.
- Backend probe and entry point files under `src/gpu/` for Vulkan,
  Metal, Direct3D 12, VA-API, D3D11VA and VideoToolbox, plus device
  backend plumbing.

Phase 9 has 3 of 12 tasks ticked in `plans/phase-09-gpu-acceleration.md`
at the count date above. Those ticks cover the device interface,
software fallback, and build gating. This changelog does not claim a
working accelerated kernel on real hardware. `plans/README.md` records
that accelerated support flags stay at 0 and GPU path requests fall back
to CPU. Every accelerated path needs verification on real hardware and
against the CPU reference before a release note can claim it.

Public API, CLI and bindings, Phase 10, target v0.8.0.

- Stable C ABI rules and symbol visibility rules in `docs/ABI.md`.
- The `fcimg` command line tool from `tools/fcimg.c`, with commands for
  image and audio info, conversion, resizing, flipping, rotation,
  grayscale, edge detection, blur, audio resampling and gain, video
  frame extraction and transcoding, help and version. Full usage is in
  `docs/CLI.md`.
- Shell completion scripts in `completions/` for bash and zsh.
- A man page for `fcimg` in `docs/fcimg.1`.
- A C++ wrapper header in `include/framecore/framecore.hpp`.
- Rust bindings in `bindings/rust/`, Go bindings in `bindings/go/`, and
  Python bindings in `bindings/python/`.
- An example program in `examples/example_pipeline.c`.
- Architecture and related documentation in `docs/ARCHITECTURE.md`,
  `docs/CLI.md` and `docs/VERSIONING.md`.

Security and reliability work, Phase 11, target v0.9.0, partial.

- Sanitizer builds in CI for AddressSanitizer with UndefinedBehaviorSanitizer,
  ThreadSanitizer and MemorySanitizer where supported.
- Fuzz targets for decoders, audio and video in `fuzz/`, built with
  libFuzzer and AddressSanitizer when `FC_BUILD_FUZZ` is on and Clang is
  in use.
- A regression corpus of malformed and truncated inputs in
  `fuzz/corpus/`.
- Secure handling rules for untrusted media in `docs/SECURITY.md`, a
  parser review in `docs/SECURITY_REVIEW.md`, and thread safety rules in
  `docs/THREAD_SAFETY.md`.
- A responsible disclosure policy in `docs/SECURITY.md`.

Phase 11 has 5 of 12 tasks ticked at the count date above. Known unfixed
parser issues recorded in `plans/README.md` and `docs/SECURITY_REVIEW.md`
are a Matroska zero-size lacing case that can amplify table memory, an
MP4 chunk mapping case that is quadratic in table sizes, and an AVI
timestamp addition that can overflow a 64-bit integer. Do not present
those as fixed until code and tests say so.

Benchmark programs, Phase 12 preparation only.

- Benchmark programs in `benchmarks/`, including `bench.c` wired to
  `FC_BUILD_BENCHMARKS` and `bench_simd.c` built by hand as described in
  `README.md`.
- Recorded runs and caveats in `benchmarks/RESULTS.md`.

Phase 12 has 0 of 12 tasks ticked. Its benchmark harness, baseline
numbers, comparisons, and regression tracking in CI are not done. No
performance number is claimed in this section.

### Changed

None recorded against a tagged release, because no tag exists yet.

Saturation semantics for RGB24 and RGBA32 are noted under Added above.
Treat that behaviour as the starting point for the first tagged release,
not as a migration from a released version.

### Deprecated

None yet. Add deprecations here with the replacement API and the version
that deprecated it, per `docs/VERSIONING.md`.

### Removed

None yet.

### Fixed

None recorded against a tagged release, because no tag exists yet.

`plans/README.md` records the last wave 4 plain build result it
describes, with one failing `fc_mp3` test after a gapless change. That
record is a status note in the plans file, not a Fixed entry here. Rerun
the full suite at release time and clear any failure before tagging. See
`docs/RELEASING.md`.

### Security

Security related additions are listed under Added above, covering fuzz
targets, sanitizer builds, the regression corpus, secure handling
documentation, and the disclosure policy.

No security fix is claimed against an earlier release, because no
earlier release has been tagged. Known unfixed parser issues are listed
under Added above so they are not lost.

<!--
Link references. Replace the placeholder host and repository path at the
first tag. There is no git remote configured in this tree today, and no
URL is invented here.

Template for the first release:

[Unreleased]: https://REPOSITORY_HOST/REPOSITORY_PATH/compare/v0.1.0...HEAD
[0.1.0]: https://REPOSITORY_HOST/REPOSITORY_PATH/compare/ROOT...v0.1.0

After a second release exists, point the older version link at the
previous tag:

[X.Y.Z]: https://REPOSITORY_HOST/REPOSITORY_PATH/compare/vPREV...vX.Y.Z
-->

[Unreleased]: https://REPOSITORY_HOST/REPOSITORY_PATH/compare/v0.1.0...HEAD
