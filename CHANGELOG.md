# Changelog

All notable changes to FrameCore will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html)
as adapted for 0.x in `docs/VERSIONING.md`.

Consolidated on 2026-12-28 from the finalized notes in `docs/releases/`.
Verified with `git tag -l` on that date: tags `v0.1.0`, `v0.2.0`, `v0.3.0`,
`v0.4.0`, `v0.5.0`, `v0.6.0`, `v0.8.0` and `v0.9.0` exist. No `v0.7.0` tag
and no `v1.0.0` tag exist. The two draft sections below are marked as such
and are not releases. Release procedure and gates are in `docs/RELEASING.md`.

## [Unreleased]

Empty template for work after v0.9.0. Add entries here as work lands, per
`docs/RELEASING.md` step 8. Do not edit a released section to add later work.

### Added

None yet.

### Changed

None yet.

### Deprecated

None yet.

### Removed

None yet.

### Fixed

None yet.

### Security

None yet.

## [1.0.0] - UNRELEASED/DRAFT (not released)

No `v1.0.0` tag exists and this section is not a release. Tagging v1.0.0
would claim the production-ready stable release described in
`docs/releases/v1.0.0.md`, where the public C ABI becomes stable. The
evidence in that draft does not support that claim yet. Phase 12
(benchmarking and release) stands at 4 of 12 tasks ticked. See
`docs/releases/v1.0.0.md` for the full draft.

### Added

Draft only, not a v1.0.0 release claim.

- Reproducible benchmark harness material listed in the draft: deterministic
  closed-form inputs, JSON Lines output, environment capture, warmup plus
  repeats with median.
- Published wave 7 baseline record (`benchmarks/baseline.json` with 49
  results and `benchmarks/RESULTS.md`), external comparisons against FFmpeg,
  stb_image and Go/Rust scalar ports (`docs/PERF_COMPARISON.md`), and CI
  perf thresholds in `.github/workflows/perf.yml` with
  `benchmarks/check_perf.py`, at the caveats recorded in the draft.

### Limitations

Release blockers from `docs/releases/v1.0.0.md`, summarized. Do not tag
v1.0.0 until each item is closed with evidence in the repo or covered by an
owner-written exception recorded in a final v1.0.0 section.

- Six GPU platform backends have no runtime verification on target hardware.
  Vulkan is verified only on Lavapipe software Vulkan, and enumeration still
  reports `supports_compute=0`.
- The independent external security review has not been performed. The
  handoff package in `docs/EXTERNAL_REVIEW.md` is preparation, not a review.
  Package defects named there include the truncated
  `docs/SECURITY_REVIEW2.md` findings table and stale `docs/SECURITY.md`
  passages (register row R30).
- Helgrind has not completed on this host. DRD and ThreadSanitizer results
  are held as substitute race evidence, which the draft records as not a
  helgrind pass.
- AVX-512 and NEON backends compile but were not executed on the dev host.
  Runtime dispatch falls back to a supported backend.
- The Phase 11 static analysis item is still open. See the v0.9.0 section
  below and `docs/releases/v0.9.0.md` "Still open" item 1.
- Release mechanics for v1.0.0 are not done: no final v1.0.0 changelog
  section, no bump of the hand-synced version copies (all still read 0.1.0),
  and no full `docs/RELEASING.md` step 4 verification against a v1.0.0
  release candidate. The history is squashed wave snapshots, not
  per-milestone release commits.
- Known limits from the earlier milestones still apply to this draft,
  including probe-only H.265, VP8, VP9 and AV1, intra-only H.264 in the
  container pipeline, MJPEG AVI only transcode output, unsupported Adam7 PNG
  and progressive JPEG, ADTS LC mono and stereo AAC only, and CI-only
  Windows and macOS builds.

Source: `docs/releases/v1.0.0.md`. No performance number is claimed for
v1.0.0 in this section. The baseline record above is cited as a recorded
baseline in the draft, with its caveats there.

## [0.9.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 11 (security and reliability) stands at 10 of 12 tasks ticked in the
release notes. The two open items are recorded under Limitations below as
exceptions to a complete v0.9.0.

### Added

- Fuzz targets and nightly CI, sanitizer CI configurations, seed and
  regression corpus, and a leak-check harness.
- Overflow audit material, secure-handling rules and disclosure policy
  (`docs/SECURITY.md`), the static analysis consolidated record
  (`docs/STATIC_ANALYSIS.md` with `cppcheck_suppressions.txt`), and the
  external-review handoff package (`docs/EXTERNAL_REVIEW.md`).
- Wave-8 fixes for the 22 findings of the external static review, tracked
  in `docs/SECURITY_FIX_TODO.md` with PoC results in
  `docs/SECURITY_POC_RESULTS.md`.

### Changed

None recorded against a tagged release. This tag sits on the same snapshot
commit as v0.8.0, so there is no earlier tagged release in this sequence to
change from.

### Fixed

- Wave-5 and wave-6 fixes recorded in `docs/OVERFLOW_AUDIT.md` and the
  `docs/EXTERNAL_REVIEW.md` register. Rows marked fixed there are R1 to R6,
  R9 to R11, R20 and R21. Other rows stay open or partly addressed as
  registered, and this section does not upgrade them.
- Wave-8 closure of the 22 external static-review findings
  (`docs/SECURITY_FIX_TODO.md`: 17 VERIFIED, 5 FIXED, 0 OPEN).

### Security

This is the hardening milestone. The release notes record checked
arithmetic, a bounds-checked reader and growable buffer, and allocation
ceilings enforced from untrusted dimensions across the parsers. Ceilings
named there include image 16384 / 64 Mi pixels, audio 64 channels /
768000 Hz / 256 Mi frames, a 512 MiB inflate cap, a 1,000,000 MKV
total-sample ceiling, a 100,000-frame transcode ceiling, and a 1 GiB
growable-buffer ceiling. Sanitizer CI runs ASan+UBSan and TSan as
warning-fatal and MSan as non-fatal. Fuzzing runs in CI with three
libFuzzer targets, and three instrumented campaigns are recorded in
`docs/FUZZ_CAMPAIGN.md`. Dependency scanning runs through
`.github/workflows/deps.yml`, and the core library has no third-party
runtime dependencies per `docs/DEPENDENCIES.md`.

### Limitations

- Static analysis zero-warning item is unticked. The release notes record
  cppcheck zero at error, warning, portability and performance severity in
  project code, and zero on each recorded clang-tidy slice, with style and
  information findings remaining. The item stays open because no recorded
  clang-tidy run covers the wave-7 and wave-8 GPU edits tree-wide, the
  forced-`__APPLE__` Metal configuration still reports notices, the style
  remainder is cleanup work, and the CI clang-tidy job is still
  `continue-on-error`.
- Independent external security review is not performed and unticked. Two
  same-project reviews exist. `docs/EXTERNAL_REVIEW.md` section 5 records
  the verdict as "Not tickable" until an outside reviewer's report and the
  other acceptance artifacts exist in the repo. The wave-8 PoC pass was
  same-project work and does not count toward this item.
- Residuals recorded in `docs/SECURITY.md` "Known gaps" and in the
  `docs/EXTERNAL_REVIEW.md` register include the global-vs-per-image PNG
  inflate cap, whole-file readers with no size ceiling, a transcode cap
  that counts frames not bytes, and H.264 H2 partially closed (wrong
  picture possible, out-of-bounds read closed).
- The disclosure policy names private GitHub advisory reporting. It records
  no report email and no bug bounty at this stage.
- Version strings at the tagged commit still read 0.1.0. See the snapshot
  note at the top of this section.

Source: `docs/releases/v0.9.0.md`. No performance numbers are claimed in
this section. The release notes record tag-time evidence only, with no
fresh sanitizer suite, fuzz campaign or benchmark run claimed for this tag.

## [0.8.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 10 (public API and CLI), 11 of 11 tasks ticked.

### Added

- Frozen public C ABI contract and struct-layout tables in `docs/ABI.md`.
  The freeze inventory covers the public headers under
  `include/framecore/`. Internal `fc_k_*` kernel symbols and internal
  helpers are explicitly outside the freeze.
- The `fcimg` command line tool (`tools/fcimg.c`, `docs/CLI.md`, man page
  `docs/fcimg.1`) with `info`, `version`, `convert`, `resize`,
  `flip-h`/`flip-v`, `rotate90`/`rotate-90`/`rotate180`, `grayscale`,
  `blur`, `gaussian`, `edge`, audio `resample`/`gain`, and video
  `info`/`frame`/`transcode`. Exit status is 0 on success, 1 on runtime
  failure, and 2 on usage error.
- Shell completions for bash and zsh in `completions/`.
- Header-only C++ wrapper `include/framecore/framecore.hpp`.
- Rust, Go and Python bindings under `bindings/rust/`, `bindings/go/` and
  `bindings/python/`, each with a README.
- API and CLI documentation, and the versioning and deprecation policy in
  `docs/VERSIONING.md`. In-tree C example in `examples/example_pipeline.c`.

### Changed

None recorded against a tagged release. All snapshot tags in this sequence
point at the same commit, which contains all milestones at once.

### Limitations

- Version strings at the tagged commit still read 0.1.0 in `CMakeLists.txt`
  and in `FCIMG_VERSION` in `tools/fcimg.c`, so `fcimg version` prints
  `fcimg 0.1.0` at this tag. There is no generated version header and no
  `fc_version()` function. `docs/VERSIONING.md` records the hand-sync
  procedure.
- The build is a static library. There is no shared-library build, symbol
  visibility preset, version script or export macro yet. `docs/ABI.md`
  records that as future shared-build work, not as done.
- Bindings are not wired into CMake. They build through their own toolchains
  (cargo, go/cgo, Python against a shared library). The tag-time pass for
  this release reran the C++ wrapper target only. Binding pass counts quoted
  in the release notes are earlier wave-4-era records from
  `plans/phase-10-api-cli.md`, not a tag-time rerun.
- Later-milestone work present in the same tree stays partial elsewhere
  (Phase 9 GPU at 6 of 12, Phase 11 at 10 of 12, Phase 6 helgrind at 8 of
  9). This section does not claim those complete.

Source: `docs/releases/v0.8.0.md`. No performance numbers are claimed in
this section. The release notes record that no benchmark was run for this tag.

## [0.7.0] - UNRELEASED/DRAFT (not released)

No `v0.7.0` tag exists and this section is not a release. Phase 9 (GPU
acceleration) stands at 6 of 12 tasks ticked. The six unticked tasks are
the Metal, Direct3D 12, VA-API, D3D11VA, VideoToolbox and MediaCodec
implementation items. See `docs/releases/v0.7.0.md` for the full draft and
its do-not-tag decision.

### Added

Draft contents only, at the verification levels recorded in the draft.

- Device enumeration and backend names in `fc_device.h` / `fc_device.c`
  for eight backends in enum order: CPU, Vulkan, Metal, Direct3D 12,
  VA-API, D3D11VA, VideoToolbox and MediaCodec.
- Accelerated resize and box blur dispatch with CPU fallback in
  `fc_accel.h` / `fc_accel.c`. A backend returning
  `FC_ERR_UNSUPPORTED` falls back to CPU. Other backend errors propagate.
- Vulkan probe and compute kernels in `fc_vulkan.c` and
  `fc_vulkan_compute.c` for bilinear and bicubic resize and separable box
  blur, within the caps listed under Limitations.
- Entry points and probes for Metal, Direct3D 12, VA-API, D3D11VA,
  VideoToolbox and MediaCodec, at probe, compile-check or cross-compile
  level as recorded per backend in the draft.
- GPU tests present in the tree: `test_device.c`, `test_accel_fallback.c`,
  `test_gpu_vulkan.c`, `test_gpu_verify.c`, `test_gpu_vaapi.c`,
  `test_gpu_mediacodec.c` and `test_gpu_d3d11va.c`.

### Changed

None recorded against a tagged v0.7.0 release.

### Fixed

None recorded against a tagged v0.7.0 release.

### Limitations

- No backend has runtime evidence on target hardware. Vulkan has run only
  on lavapipe, which is software Vulkan on a CPU. Metal has not run against
  an Apple SDK or Apple hardware. Direct3D 12 has never run on Windows.
  VideoToolbox has never run on macOS. MediaCodec has never run on Android.
  VA-API on the prep host is contract level only because there is no
  `/dev/dri` node. D3D11VA is probe only and decodes no frame.
- `supports_compute`, `supports_video_decode` and
  `supports_video_encode` are 0 for every non-CPU backend in
  `src/gpu/fc_device.c`. The CPU backend sets all three flags to 1.
  `fc_device_best_video_decode_backend()` returns CPU today.
- Vulkan limits stay in place. Nearest and Lanczos resize use CPU. Bicubic
  resize falls back above support 16, bilinear above support 32, and box
  blur above radius 8. Pixel count caps also fall back to CPU. The Vulkan
  kernels create an instance, device, buffers and pipelines per call, with
  no caching across calls in the current design.
- All GPU code sits behind `FC_ENABLE_GPU`, which defaults to OFF. Probes
  load vendor libraries at run time, so the core build has no GPU library
  link dependency.
- Head status sections in `docs/GPU_D3D12.md`, `docs/GPU_VIDEOTOOLBOX.md`
  and `docs/GPU_MEDIACODEC.md` describe an earlier probe or stub state.
  Later sections in those files supersede the heads. Reconcile the heads
  before publishing final v0.7.0 notes.

Source: `docs/releases/v0.7.0.md`. No performance numbers are claimed in
this section. Lavapipe timing in `docs/GPU_BENCH.md` is plumbing evidence
on software Vulkan per the draft, and is not quoted here as GPU speed.

## [0.6.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 8 (video), 14 of 14 tasks ticked.

### Added

- Container probing and opening for MP4 and MOV, Matroska and WebM, and AVI
  in `fc_video.h` / `fc_avi.h`. Parsers handle headers and sample tables.
- Frame timestamp and stream model.
- MJPEG decoding using the Phase 3 JPEG decoder.
- Frame extraction, thumbnail generation, and a transcode pipeline.
  Transcode output is MJPEG AVI through `fc_video_transcode_mjpeg`.
- Audio and video synchronisation model, and seeking by timestamp and
  keyframe index.
- H.264 intra decoding in `fc_h264_decode_frame`. CAVLC and 4x4 CABAC
  I-slices decode, including pictures with the deblocking filter enabled.
- A first-row CAVLC P-slice probe (`fc_h264_p_probe_first_row`) and a
  separate stateful CAVLC P-slice decoder
  (`fc_h264_decode_frame_with_ref` in `fc_h264_p.h`) that keeps reference
  pictures between calls. The container pipeline does not use the stateful
  decoder yet. See Limitations.
- Evaluation headers and parsers for H.265, VP8, VP9 and AV1. Probe
  functions parse headers. Decode functions return
  `FC_ERR_UNSUPPORTED`. Evaluation notes are in `docs/eval_h265.md`,
  `docs/eval_vp8.md`, `docs/eval_vp9.md` and `docs/eval_av1.md`.
- Matroska remux writing through `fc_video_remux_mkv` in `fc_mkv_write.h`.
- Video fuzz target in `fuzz/fuzz_video.c`.

### Changed

None recorded against a tagged release.

### Fixed

None recorded against a tagged release. Intra deblocking support is
Phase 8 scope completed in wave 6, not a fix against an earlier tag.

### Limitations

- There are no encoders for H.264, H.265, VP8, VP9, AV1 or MPEG-4.
  Transcode output is MJPEG AVI only.
- The stateless H.264 decoder `fc_h264_decode_frame` decodes intra pictures
  only. The 8x8 transform returns `FC_ERR_UNSUPPORTED` in that path, and it
  returns `FC_ERR_UNSUPPORTED` for P and B slices.
- The stateful CAVLC P decoder handles CAVLC P slices without deblocking.
  CABAC P slices, weighted prediction, deblocking enabled P pictures,
  custom scaling lists, the 8x8 transform, reference list reordering, B
  slices and field pictures return `FC_ERR_UNSUPPORTED`.
- The container pipeline does not use the stateful P decoder. Frame
  extraction returns `FC_ERR_UNSUPPORTED` for non-keyframe samples and
  never decodes forward through P frames.
- H.265, VP8, VP9 and AV1 are probe and evaluation level only. Frame
  decoding for them is unsupported.
- Windows and macOS builds are covered by CI only and were not tested
  locally.

Performance numbers quoted in the release notes, with caveats that travel
with them. They are pipeline path measurements on identical 640 by 360
fixtures, not pure codec kernel gaps and not a final baseline. No encode
baseline exists.

- MJPEG AVI (150 frames, every frame decoded on both sides): FrameCore
  84.5 fps against 2177.8 fps for `ffmpeg -f null -`.
- H.264 baseline all-intra MP4 with deblocking disabled (90 frames, every
  frame decoded on both sides): FrameCore 177.7 fps against 1785.4 fps for
  `ffmpeg -f null -`.
- The default GOP H.264 fixture is not comparable. FrameCore decodes
  keyframes only through the pipeline, and no FrameCore fps is recorded
  for it.

The FrameCore side pays per-frame extract calls with sample table scans,
RGB materialisation and an FNV hash inside the timed pass, plus single
threaded execution. FFmpeg used default decoder threading, discarded
frames through the null muxer, and included process spawn in wall time.
Treat the ratios as indicative.

Source: `docs/releases/v0.6.0.md`. Performance numbers above are quoted
solely from `docs/VIDEO_BENCH.md` through that file, measured 2026-12-28
on one WSL2 host. No benchmarks were rerun for the release notes.

## [0.5.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 7 (audio), 11 of 11 tasks ticked.

### Added

- PCM sample buffers for mono and stereo in U8, S16, S24, S32 and float
  formats in `fc_audio.h`.
- WAV decoding and encoding in `fc_wav.h`, including PCM formats,
  WAVE_FORMAT_EXTENSIBLE support, and LIST INFO metadata probing.
- Linear and windowed sinc resampling through `fc_audio_resample` in
  `fc_audio_ops.h`.
- Mixing, gain, volume, pan and fades in `fc_audio_ops.h`.
- FFT and spectrum analysis in `fc_fft.h`.
- FLAC decoding covering STREAMINFO, VORBIS_COMMENT metadata, constant,
  verbatim, fixed and LPC subframes, Rice partitions and wasted bits.
  FLAC encoding (`fc_flac_encode`, `fc_flac_encode_file`) with fixed
  predictors 0 to 4, LPC predictors at orders 1 to 8 and 12, per-frame
  stereo decorrelation, and Rice coding. U8, S16, S24 and S32 input
  converts to the stream depth. F32 input quantizes to S32.
- MP3 Layer III decoding for MPEG 1, 2 and 2.5, mono, stereo and joint
  stereo, with LAME and Xing gapless trimming when a Xing/Info frame
  carries a LAME-extension tag with encoder string LAME, Lavc or Lavf.
  Streams without that tag decode untrimmed.
- AAC LC decoding from ADTS streams for channel configurations 1 and 2,
  S16 output, including inverse TNS filtering.
- Audio metadata extraction for WAV and FLAC, and an MP3 probe that fills
  metadata from an ID3v1 trailer only. ADTS AAC carries no metadata.
- Golden audio regression tests and an audio fuzz harness.

### Changed

None recorded against a tagged release.

### Fixed

None recorded against a tagged release.

### Limitations

- MP3 and AAC are decode only. There is no MP3 or AAC encoder, and
  `fcimg` writes WAV for audio output.
- AAC support is ADTS LC mono and stereo only, with S16 output. SBR and PS
  decoding are unsupported. FIL payloads are skipped without SBR
  detection, so a HE-AAC stream would decode as its LC core rather than as
  HE-AAC. PNS noise is energy exact but not bit exact against the reference
  decoder. LATM, LTP and prediction, SSR gain control, and PCE, CCE and
  LFE elements are outside the supported subset.
- MP3 intensity stereo and mixed block paths, and MPEG 2.5 at 12000 Hz,
  are implemented but not fixture validated. Gapless trimming applies only
  with the LAME-extension condition above. Layer I and Layer II return
  `FC_ERR_UNSUPPORTED`. Free format is unsupported. ID3v2 is skipped by
  the decoder.
- Windows and macOS builds are covered by CI only and were not tested
  locally.

Source: `docs/releases/v0.5.0.md`. No performance numbers are claimed in
this section.

## [0.4.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 5 (SIMD), 11 of 11 tasks ticked. Phase 6 (multithreading), 8 of 9
tasks ticked. The open Phase 6 tick is recorded under Limitations.

### Added

- CPU feature detection in `fc_cpu.h`.
- Scalar reference kernels with SSE2, AVX2, AVX-512 and ARM NEON backends
  under `src/simd/`, grouped by operation (convert, resize, filter, adjust,
  alpha, CRC32, Adler32, DCT), selected at runtime with scalar fallback.
- Checks that SIMD output matches the scalar reference.
- Portable thread abstraction over POSIX threads and Windows threads in
  `fc_thread.h`.
- Thread pool with a work queue and cancellation in `src/thread/fc_tpool.c`.
  `fc_tpool_cancel_pending` drops queued tasks and wakes submitters blocked
  on a full bounded pool with `FC_ERR_CANCELED`. Running tasks are
  unaffected and must poll their own flag.
- Bounded queue producer-consumer pipeline, and parallel row processing for
  image filters and resizers through `fc_parallel_for`, and for codec row
  decoding where the format allows it.
- Thread safety rules for callers in `docs/THREAD_SAFETY.md`.

### Changed

- Breaking: saturation semantics for RGB24 and RGBA32. Function names in
  `fc_filter.h` did not change. Output did. Saturation on RGB24 and RGBA32
  now uses BT.601 luma blend semantics. Other formats keep the HSV path.
  Callers that compare output pixels against HSV saturation on RGB24 or
  RGBA32 are affected. Under `docs/VERSIONING.md` a semantics change of
  this kind takes a MINOR bump in 0.x, which this version is.

### Fixed

None recorded against a tagged release.

### Limitations

- Phase 6 is 8 of 9 and the ThreadSanitizer and helgrind clean run tick
  stays open. Per `docs/HELGRIND.md`, helgrind aborted inside the tool at
  the first `pthread_join` on this host, including for a mini reproducer
  with no FrameCore code. Musl static completions produced empty locksets
  and prove nothing. No helgrind clean run with lock tracking exists for
  either thread-pool test binary on this host. ThreadSanitizer (wave 2)
  and DRD (wave 7) completed clean over the full test binaries and stand
  as substitute race evidence. That is not a helgrind pass and is not
  ticked as one.
- AVX-512 and NEON backends compile but were never executed on the dev
  host, which has no AVX-512 CPU and no ARM machine. Runtime dispatch
  falls back to a supported backend. Forcing an unsupported backend falls
  back to the best supported one and is not an error.
- Thread scaling is only partially encouraging. The 24-worker default pool
  was the worst mode at the measured size, and `fc_image_box_blur` showed
  no gain over its scaled serial reference. Public image ops take no pool
  parameter and only parallelise at height 32 or above.
- Windows and macOS builds are covered by CI only and were not tested
  locally.

Performance numbers quoted in the release notes, with caveats. Synthetic
7-tap blur lite through `fc_parallel_for` with explicit pools scaled about
2.2 to 2.3x at 2 workers, 3.4 to 4.5x at 4 workers, and 4.5 to 5.9x at 8
workers against the serial loop in the same harness. Run-to-run variance
was high, and a precise 8-worker speedup should not be quoted from this
data. Sanity check only: `fc_image_box_blur` on a 1024 by 1024 RGB24 image
through the default pool did not beat its scaled serial reference (0.84x
in both invocations reported).

Source: `docs/releases/v0.4.0.md`. Performance numbers above are quoted
solely from `docs/THREAD_SCALING.md` through that file, measured
2026-12-28 (wave 6) on one WSL2 host, Release build, median of 3 timed
runs after 1 warmup per mode. No benchmark was rerun for this tag.

## [0.3.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 4 (image processing), 12 of 12 tasks ticked.

### Added

- Cropping, flipping (horizontal and vertical, out of place and inplace),
  and rotation in `fc_transform.h`.
- Nearest neighbour, bilinear, bicubic and Lanczos resizing through
  `fc_image_resize` in `fc_transform.h`.
- Grayscale conversion, box blur, Gaussian blur, sharpening and edge
  detection in `fc_filter.h`.
- Brightness, contrast and saturation adjustment, and alpha blending and
  compositing in `fc_filter.h`.
- Conversion between RGB, HSV and YUV in `fc_color.h`.
- Golden image regression tests (`test_transform_resize.c`,
  `test_filter_color.c`).

### Changed

- Saturation routing present in the tagged tree. `fc_image_adjust_saturation`
  routes RGB24 and RGBA32 images to BT.601 luma blend kernels (alpha
  untouched on RGBA32). Other formats keep the HSV path. No function
  signature changed for saturation. The release notes record this as
  arriving with the wave-2 SIMD wiring after the Phase 4 tick.
- Gaussian blur intermediate precision in the tagged tree. The horizontal
  pass stays in float instead of rounding to uint8 in an intermediate
  image, so Gaussian results can differ by +-1 from the earlier uint8
  intermediate output on some pixels. Uniform and impulse properties are
  unchanged. The release notes flag this as a code comment claim in
  `src/filter/fc_filter.c`, not a plan claim.

### Fixed

None recorded against a tagged release.

### Limitations

- Gaussian blur output can differ by +-1 per pixel from the uint8
  intermediate path. See Changed above.
- Windows and macOS builds are covered by CI only and were not tested
  locally.
- Limits recorded for image storage and codecs in the v0.2.0 notes still
  apply to files decoded through those paths.

Source: `docs/releases/v0.3.0.md`. No performance numbers are claimed in
this section.

## [0.2.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 3 (image codecs), 10 of 10 tasks ticked.

### Added

- Pixel buffers in `fc_image.h` for GRAY8, GRAY_ALPHA8, RGB24, BGR24,
  RGBA32 and BGRA32, with an explicit `stride` field and
  `fc_image_stride_for_width`. Pixel access, fill, clone and format
  conversion are in scope.
- PPM, BMP, PNG and JPEG decoding and encoding. PPM covers binary P6 and
  P5 plus ASCII P3 and P2. BMP decoding covers 24 and 32 bpp uncompressed
  and 8 bpp palette. PNG decoding covers color types 0, 2, 3, 4 and 6 at
  bit depths 1, 2, 4, 8 and 16, with interlace type 0 only. JPEG is
  baseline only. See Limitations.
- DEFLATE and zlib decompression accepting stored, fixed Huffman and
  dynamic Huffman blocks, plus CRC32 and Adler32 helpers in `fc_deflate.h`.
- DEFLATE compression using LZ77 tokenization and fixed Huffman coding,
  with a stored block fallback per block when data is incompressible.
  PNG encoding goes through `fc_zlib_compress`, so PNG output uses the
  same compression path.
- Image metadata extraction through `fc_image_get_info`, dimension checks
  through `fc_image_validate_dimensions`, and allocation limits for
  untrusted input in `fc_image.h`.

### Changed

None recorded against a tagged release. The `stride` field and
`fc_image_stride_for_width` are additions in this milestone. No breaking
layout change is claimed in the release notes.

### Fixed

None recorded against a tagged release.

### Limitations

- Adam7 interlaced PNG decoding returns `FC_ERR_UNSUPPORTED`.
- JPEG decoding accepts baseline SOF0 frames only. Other SOF markers,
  including progressive SOF2, return `FC_ERR_UNSUPPORTED`. Arithmetic
  coded JPEG also returns `FC_ERR_UNSUPPORTED`. The encoder writes
  baseline 4:4:4 JPEG at quality 1 to 100 and drops alpha.
- Earlier stored-only wording for DEFLATE compression in the old
  Unreleased changelog lagged the code. This section follows
  `docs/releases/v0.2.0.md`: LZ77 with fixed Huffman coding and a stored
  block fallback per block.
- Windows and macOS builds are covered by CI only and were not tested
  locally.

Source: `docs/releases/v0.2.0.md`. No performance numbers are claimed in
this section.

## [0.1.0] - 2026-12-28

Snapshot tag at 4ceb626 (wave-8 commit); history is squashed snapshots, tree also contains later milestones. Version strings in tree read 0.1.0.

Phase 1 (foundation), 8 of 8 tasks ticked, and Phase 2 (memory), 8 of 8
tasks ticked. First release in this sequence.

### Added

Library core and foundation, Phase 1.

- C17 static library built with CMake, with public headers in
  `include/framecore/` and sources grouped by subsystem under `src/`.
- Error codes in `fc_error.h` and logging in `fc_log.h` (`src/core/`).
- Compiler warning settings, optional `-Werror` through `FC_WERROR`,
  optional clang-tidy through `FC_RUN_CLANG_TIDY`, and sanitizer options
  through `FC_SANITIZERS`.
- CTest registration for tests under `tests/`, plus GitHub Actions
  workflows under `.github/workflows/`.

Memory, Phase 2.

- Allocation abstraction and aligned allocation in `fc_alloc.h`.
- Checked integer arithmetic in `fc_checked.h`.
- Bounds-checked buffer type in `fc_buffer.h`.
- Arena allocator, reusable buffer pool, and allocation and memory usage
  tracking in `src/memory/`.

### Changed

None. There is no earlier tagged release to change from.

### Fixed

None against an earlier tagged release. There is no earlier tagged release.

### Limitations

- Windows and macOS builds are covered by CI only and were not tested
  locally.
- There is no runtime version API. No `fc_version()` function and no
  generated version header exist. The version in `CMakeLists.txt` reads
  0.1.0 by hand sync, which matches this tag.
- The version number in `CMakeLists.txt` does not describe how much code
  exists in the current tree, which already holds later milestones. See
  the snapshot note at the top of this section.

Source: `docs/releases/v0.1.0.md`. No performance numbers are claimed in
this section. No benchmark was run for this release per the release notes.

<!--
TODO (parent/integrator): verify the remote before publishing these links.
The pattern below uses https://github.com/chinmay-sawant/PixelForge as
given for this consolidation. Confirm that repository path is the real
remote, then replace or confirm every compare range.
Notes for the verifier:
- All snapshot tags above point at the same commit, 4ceb626, per
  docs/releases/*.md. Successive compare ranges (for example v0.2.0...v0.3.0)
  may therefore show an empty diff on the host. Decide whether to keep the
  range links as tag-to-tag records or replace them with commit links.
- [0.1.0] uses ROOT as a placeholder for the range start. Replace ROOT with
  the real first-commit range form the host accepts, after checking it.
- No compare links are given for the [0.7.0] and [1.0.0] draft sections,
  because no v0.7.0 or v1.0.0 tag exists. Add them only when those tags are
  actually cut.
- No link is invented for a future release beyond [Unreleased]...HEAD.
-->

[Unreleased]: https://github.com/chinmay-sawant/PixelForge/compare/v0.9.0...HEAD
[0.9.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.8.0...v0.9.0
[0.8.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.6.0...v0.8.0
[0.6.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/chinmay-sawant/PixelForge/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/chinmay-sawant/PixelForge/compare/ROOT...v0.1.0
