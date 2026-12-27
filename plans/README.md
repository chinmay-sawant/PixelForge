# FrameCore phase checklists

Status: Phases 1 to 5, 7, 8 and 10 complete; Phase 6 nearly done (8 of 9: thread scaling measured in wave 6, but helgrind still has no valid clean run on this host; the wave-6 static-binary retry completed with empty locksets and proves nothing); Phase 9 partial (6 of 12: the Vulkan compute path now runs on Lavapipe with `backend_used=vulkan` and maxdiff 0, so the Vulkan, GPU-verify, and GPU-benchmark items are ticked on lavapipe evidence, while Metal, D3D12, VA-API, D3D11VA, VideoToolbox, and MediaCodec implementations remain compile-checked or probed only with no runtime evidence on their target platforms); Phase 11 nearly done (10 of 12: a second same-project security review landed in wave 6, but the full-tree static-analysis zero-warning evidence and the external pre-1.0 review remain); Phase 12 preparation started (1 of 12: thread-scaling, FFmpeg decode-throughput, and lavapipe GPU numbers were measured into component docs in wave 6, but no baseline was consolidated into `benchmarks/RESULTS.md`, no encode baseline exists, and no release was cut). Final wave-6 plain build (`-DFC_WERROR=ON -DFC_BUILD_BENCHMARKS=ON`, locked) built clean and CTest passed 51 of 51 tests. The targeted ASan+UBSan run (`gpu|h264|aac|flac|mkv|alloc|pipeline|accel`) passed 17 of 17, built with `-Werror`. The GPU-ON run on lavapipe passed `fc_gpu_vulkan` and `fc_gpu_verify` (793 checks) with `backend_used=vulkan`; `fc_accel_fallback` failed 3 checks there because it still expects Vulkan requests to fall back to CPU, and the GPU-ON `-Werror` build stops on four `-Wpedantic` errors in `src/gpu/fc_vulkan.c` (both with their owners, outside the integration files). Progress: 110 of 130 tasks. AVX-512 and NEON backends compile but were not executed on the dev host (no AVX-512 CPU, no ARM machine); runtime dispatch falls back safely.

Known limits in the current code: PNG encoder and DEFLATE compressor use stored blocks (valid output, larger files than a real compressor). PNG Adam7 interlacing and JPEG progressive/arithmetic coding return FC_ERR_UNSUPPORTED. Windows and macOS builds are covered by CI only, not tested locally. Saturation on RGB24/RGBA32 now uses BT.601 luma-blend semantics (other formats keep the HSV path); brightness/contrast and alpha compositing use SIMD row kernels where available with scalar fallback for uncovered formats. Audio: FLAC decodes and encodes (`fc_flac_encode`, `tests/test_flac_encode.c` passed in wave 5); MP3 and AAC are decode-only, and `fcimg` audio output is WAV only. MP3 intensity/mixed-block paths and MPEG-2.5 12000 Hz are implemented but not fixture-validated, and there is no LAME delay trim. In-tree AAC is ADTS LC mono/stereo only: inverse TNS is applied (fixture-validated at 44100 Hz mono), SBR/HE-AAC payloads are skipped rather than detected, PNS noise is energy-exact but not bit-exact; see `docs/MP3_AAC_EVALUATION.md`. Video: there are no encoders for H.264/H.265/VP8/VP9/AV1 or MPEG-4 (transcode output is MJPEG AVI only); H.264 decoding is intra-only: CAVLC and 4x4 CABAC I-slices decode, including deblocking-enabled pictures since wave 6 (MAE-checked against ffmpeg references); 8x8 transform and P/B slices return `FC_ERR_UNSUPPORTED`, and extraction never decodes forward through P-frames (hardware decode entries are tried opportunistically for keyframes, with software as the authoritative fallback). A first-row CAVLC P-slice probe exists (`src/video/fc_h264_p.c`, `docs/H264_INTER.md`) but reconstructs no pixels. H.265/VP8/VP9/AV1 are probe-only with frame decode unsupported. GPU backends sit behind `FC_ENABLE_GPU` (default off) with entry implementations for every backend. The Vulkan compute path is verified on this host's Lavapipe (software Vulkan) under `FC_ENABLE_GPU=ON`, with `backend_used=vulkan` and maxdiff 0 against the CPU reference; enumeration still reports `supports_compute=0`, and no real GPU was measured. Metal, D3D12, VA-API, D3D11VA, VideoToolbox, and MediaCodec are not verified on any target hardware (compile-checked or probed only), so their requests fall back to CPU here. The three `docs/SECURITY_REVIEW.md` parser issues are fixed (Matroska sample ceiling, linear MP4 chunk mapping, saturating AVI timestamps; see `docs/OVERFLOW_AUDIT.md`; its wave-6 follow-up confirms the H.264 H1, H3, and H4 fixes and reports H2 partially closed (wrong picture possible, out-of-bounds read closed)). Benchmarks ran in wave 6 for thread scaling (`docs/THREAD_SCALING.md`), decode throughput against FFmpeg (`docs/VIDEO_BENCH.md`), and lavapipe GPU plumbing (`docs/GPU_BENCH.md`). No consolidated baseline exists yet in `benchmarks/RESULTS.md`, and no encode baseline was measured.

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
