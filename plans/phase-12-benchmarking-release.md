# Phase 12: benchmarking and release (target v1.0.0)

- [x] Add reproducible benchmark harness (fixed inputs, fixed flags, recorded environment)
- [ ] Publish baseline numbers for decode, encode, resize and filters
- [ ] Compare against FFmpeg, stb_image and Go/Rust equivalents on identical inputs
- [ ] Track performance regressions in CI with thresholds
- [ ] Cut v0.1.0 (core infrastructure and memory management)
- [ ] Cut v0.2.0 (image decoding and encoding)
- [ ] Cut v0.3.0 (complete image-processing pipeline)
- [ ] Cut v0.4.0 (SIMD and multithreading)
- [ ] Cut v0.5.0 (audio processing engine)
- [ ] Cut v0.6.0 (video processing engine)
- [ ] Cut v0.7.0 (GPU and hardware acceleration)
- [ ] Cut v0.8.0/v0.9.0/v1.0.0 (public API, hardening, production release)

Status notes (wave 5): the harness item is ticked on preparation evidence only — `benchmarks/bench.c` and `benchmarks/bench_simd.c` were hardened (deterministic closed-form inputs, `--json` JSON-Lines output, environment capture in the banner/meta line, warmup plus repeats with median) and `docs/BENCHMARKING.md` fixes the end-of-project run protocol (Release build, exact commands, recording rules). No benchmark has been run against the hardened harness; all baseline/comparison/regression items stay unticked and benchmarks remain deferred to the single final pass at project end. No v0.1.0-v1.0.0 cut is ticked: the tree has no git commits or tags yet (`CHANGELOG.md` is an Unreleased section).

Status notes (wave 6): three benchmark tasks ran and recorded numbers in component docs, not in a consolidated baseline. Thread scaling at 1, 2, 4, and 8 workers is in `docs/THREAD_SCALING.md`. Decode throughput against FFmpeg on identical fixtures is in `docs/VIDEO_BENCH.md` (MJPEG AVI and all-intra no-deblocking H.264), which also supplies the FFmpeg half of the comparison item; stb_image and Go/Rust comparisons were not rerun, so that item stays unticked. GPU resize and blur timings on lavapipe are in `docs/GPU_BENCH.md`; lavapipe is software Vulkan, so those numbers are plumbing overhead, not GPU performance. No agent appended a dated section to `benchmarks/RESULTS.md`, and no encode baseline was measured, so the publish-baseline item stays unticked until the component numbers are consolidated. No performance workflow or thresholds file exists under `.github/workflows/`, so the CI regression item stays unticked. Wave-6 integration verified `git tag -l` prints nothing; no release was cut and no tag was created.
