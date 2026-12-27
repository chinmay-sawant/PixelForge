# FrameCore phase checklists

Status: Phases 1 to 5, 7 and 10 complete; Phase 6 nearly done (7 of 9: helgrind was run in wave 5 but aborted inside helgrind on this host with no error summary, and the thread-scaling benchmark is deferred); Phase 8 nearly done (13 of 14: H.264 intra decoding now includes no-deblocking CABAC I-slices; only the FFmpeg throughput benchmark is outstanding); Phase 9 partial (3 of 12: backend entry implementations exist for Vulkan/Metal/D3D12/VA-API/D3D11VA/VideoToolbox/MediaCodec but none is verified on target hardware — the Vulkan compute path segfaulted on first dispatch under `FC_ENABLE_GPU=ON` at wave-5 verification, so GPU implementation and verification items stay unticked); Phase 11 nearly done (10 of 12: fuzz-in-CI, overflow audit, allocation ceilings, dependency/CVE scans and per-test leak checks landed in wave 5; static-analysis zero-warning and the external pre-1.0 review remain); Phase 12 preparation started (1 of 12: benchmark harness hardened with deterministic inputs, `--json` output and environment capture, protocol in `docs/BENCHMARKING.md`; no benchmark run yet). Final wave-5 plain build (`-DFC_WERROR=ON -DFC_BUILD_BENCHMARKS=ON`, locked) was built keep-going and CTest ran 48 tests with 47 passing; the sole failure is `fc_error_log` (Not Run: `tests/test_error_log.c:125` fails `-Werror=shadow` on a local named `after`, outside the integration files and with its owner). The targeted ASan+UBSan run (`gpu|h264|aac_tns|flac_encode|mkv_write|alloc_ceilings|accel`, built without `-Werror` because the sanitizer flag set triggers sign-conversion errors in `src/audio/fc_flac_encode.c:280` and `src/video/fc_vp9.c:36`) passed all 9 tests. Progress: 105 of 130 tasks. AVX-512 and NEON backends compile but were not executed on the dev host (no AVX-512 CPU, no ARM machine); runtime dispatch falls back safely.

Known limits in the current code: PNG encoder and DEFLATE compressor use stored blocks (valid output, larger files than a real compressor). PNG Adam7 interlacing and JPEG progressive/arithmetic coding return FC_ERR_UNSUPPORTED. Windows and macOS builds are covered by CI only, not tested locally. Saturation on RGB24/RGBA32 now uses BT.601 luma-blend semantics (other formats keep the HSV path); brightness/contrast and alpha compositing use SIMD row kernels where available with scalar fallback for uncovered formats. Audio: FLAC decodes and encodes (`fc_flac_encode`, `tests/test_flac_encode.c` passed in wave 5); MP3 and AAC are decode-only, and `fcimg` audio output is WAV only. MP3 intensity/mixed-block paths and MPEG-2.5 12000 Hz are implemented but not fixture-validated, and there is no LAME delay trim. In-tree AAC is ADTS LC mono/stereo only: inverse TNS is applied (fixture-validated at 44100 Hz mono), SBR/HE-AAC payloads are skipped rather than detected, PNS noise is energy-exact but not bit-exact; see `docs/MP3_AAC_EVALUATION.md`. Video: there are no encoders for H.264/H.265/VP8/VP9/AV1 or MPEG-4 (transcode output is MJPEG AVI only); H.264 decoding is intra-only: CAVLC I-slices and no-deblocking 4x4 CABAC I-slices decode; CABAC with deblocking or 8x8 transform, P/B slices and other deblocking-enabled pictures return `FC_ERR_UNSUPPORTED`, and extraction never decodes forward through P-frames (hardware decode entries are tried opportunistically for keyframes, with software as the authoritative fallback). H.265/VP8/VP9/AV1 are probe-only with frame decode unsupported. GPU backends sit behind `FC_ENABLE_GPU` (default off) with entry implementations for every backend, but none is verified on target hardware: accelerated `supports_*` flags stay 0, the Vulkan compute path segfaulted on first dispatch under `FC_ENABLE_GPU=ON` on this host's Lavapipe at wave-5 verification, and all GPU-path requests fall back to CPU. The three `docs/SECURITY_REVIEW.md` parser issues are fixed (Matroska sample ceiling, linear MP4 chunk mapping, saturating AVI timestamps; see `docs/OVERFLOW_AUDIT.md`, which also reports four open H.264 overflow items H1-H4 for the `fc_h264.c` owner). Benchmarks (thread scaling, GPU vs CPU, decode throughput vs FFmpeg) are deferred to the final Phase 12 pass; the harness and protocol are ready (`docs/BENCHMARKING.md`).

| Phase | File | Tasks | Release |
| --- | --- | --- | --- |
| 1 | phase-01-foundation.md | 8 | v0.1.0 |
| 2 | phase-02-memory.md | 8 | v0.1.0 |
| 3 | phase-03-image-codecs.md | 10 | v0.2.0 |
| 4 | phase-04-image-processing.md | 12 | v0.3.0 |
| 5 | phase-05-simd.md | 11 | v0.4.0 |
| 6 | phase-06-multithreading.md | 9 | v0.4.0 |
| 7 | phase-07-audio.md | 11 | v0.5.0 |
| 8 | phase-08-video.md | 14 | v0.6.0 |
| 9 | phase-09-gpu-acceleration.md | 12 | v0.7.0 |
| 10 | phase-10-api-cli.md | 11 | v0.8.0 |
| 11 | phase-11-security-reliability.md | 12 | v0.9.0 |
| 12 | phase-12-benchmarking-release.md | 12 | v1.0.0 |

Total: 130 tasks.

Non-negotiable rules for every phase:

- No known memory leaks or sanitizer failures.
- Every optimized path validated against its reference implementation.
- Every media parser fuzz tested.
- No performance claim without a reproducible benchmark.
- No mandatory external multimedia dependency in the core engine.
- Security and correctness ahead of performance.
