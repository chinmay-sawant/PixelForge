# Phase 8: video engine (target v0.6.0)

- [x] Implement container probing (MP4/MOV box parsing, Matroska, WebM)
- [x] Implement frame timestamp and stream model
- [x] Implement H.264 baseline bitstream parsing and decoding
- [x] Implement H.265 evaluation
- [x] Implement VP8/VP9 evaluation
- [x] Implement AV1 evaluation
- [x] Implement MJPEG video decoding using the Phase 3 JPEG decoder
- [x] Implement frame extraction and thumbnail generation
- [x] Implement video transcoding pipeline (decode, process, encode)
- [x] Implement audio/video synchronisation model
- [x] Implement seeking by timestamp and keyframe index
- [x] Validate streams against reference decoders (FFmpeg test vectors)
- [x] Fuzz all container and video parsers
- [ ] Benchmark decode throughput against FFmpeg on identical inputs

Notes (wave 4 evidence):

- Containers: MP4/MOV (`src/video/fc_mp4.c`), Matroska/WebM (`src/video/fc_mkv.c`, EBML sniffed as mkv), AVI (`src/video/fc_avi.c`) parse headers/sample tables only; tests `fc_mp4`, `fc_mkv`, `fc_avi_mjpeg`, `fc_video_core` passed, and `fcimg info` probes ffmpeg-generated MP4/MKV/AVI correctly.
- H.264: intra-only subset. CAVLC I-slices (baseline/main, 4:2:0, frame pictures) decode; CABAC I-slices without deblocking and with 4x4 transform decode as of wave 5 (`cabac-nd` case in `tests/test_h264.c`, MAE-checked against an ffmpeg reference), while CABAC with deblocking enabled or 8x8 transform, P/B slices and other CAVLC deblocking-enabled pictures return `FC_ERR_UNSUPPORTED` (see `include/framecore/fc_h264.h`). `tests/test_h264.c` passed in the wave-5 final suite.
- H.265/VP8/VP9/AV1 are evaluation-tier: header probes (`fc_h265_probe`, `fc_vp8_probe`, `fc_vp9_probe`, `fc_av1_probe`) with `*_decode_frame` returning `FC_ERR_UNSUPPORTED`; see `docs/eval_h265.md`, `docs/eval_vp8.md`, `docs/eval_vp9.md`, `docs/eval_av1.md`. Tests `fc_h265`, `fc_vp8`, `fc_vp9`, `fc_av1` passed on ffmpeg-generated fixtures.
- Extraction/thumbnail/seeking: `fc_container_extract_frame` picks the sample at or before the timestamp and decodes standalone (MJPEG, or H.264 keyframes only; no decode-forward through P-frames, see `src/video/fc_video_pipeline.c`). For H.264 keyframes the pipeline first tries the hardware decode entries (VA-API, VideoToolbox, MediaCodec, D3D11VA) opportunistically and falls through to the software decoder on any error; the software path is the authoritative fallback this wave. Transcoding (`fc_video_transcode_mjpeg`) writes MJPEG AVI via the AVI writer. Tests `fc_video_pipeline` passed, plus `fcimg frame`/`transcode` smoke on ffmpeg MJPEG AVI.
- Validation against FFmpeg: H.264 MAE vs ffmpeg reference (`tests/test_h264.c`); MJPEG AVI parsed and re-decoded by ffmpeg both ways (`tests/test_avi_mjpeg.c`); codec probe fixtures generated with ffmpeg libx265/libvpx/libaom (`tests/test_h265.c`, `test_vp8.c`, `test_vp9.c`, `test_av1.c`).
- Fuzzing: `fuzz/fuzz_video.c` drives `fc_video_probe`, container open/info, frame extraction and thumbnail over arbitrary input. The independent review (`docs/SECURITY_REVIEW.md`) ran it standalone under ASan/UBSan and found three issues (Matroska lacing memory amplification, MP4 quadratic chunk mapping, AVI int64 timestamp overflow); fixes are outstanding. No fuzz job runs in CI yet.
- Throughput benchmarks against FFmpeg are deferred (no benchmarks run this wave).
- `src/video/fc_mkv_write.c` adds MP4/AVI-to-Matroska remux; its test `fc_mkv_write` passed in the final wave-4 suite.
