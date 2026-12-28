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
- [x] Benchmark decode throughput against FFmpeg on identical inputs

Notes (wave 4 evidence):

- Containers: MP4/MOV (`src/video/fc_mp4.c`), Matroska/WebM (`src/video/fc_mkv.c`, EBML sniffed as mkv), AVI (`src/video/fc_avi.c`) parse headers/sample tables only; tests `fc_mp4`, `fc_mkv`, `fc_avi_mjpeg`, `fc_video_core` passed, and `fcimg info` probes ffmpeg-generated MP4/MKV/AVI correctly.
- H.264: intra-only subset. CAVLC I-slices (baseline/main, 4:2:0, frame pictures) decode; CABAC I-slices without deblocking and with 4x4 transform decode as of wave 5 (`cabac-nd` case in `tests/test_h264.c`, MAE-checked against an ffmpeg reference). Wave 6 added the intra deblocking filter (spec 8.7, `fc_h264_deblock_mb` in `src/video/fc_h264.c`): CAVLC and CABAC I-slices with deblocking enabled now decode and pass MAE checks against ffmpeg references (`cavlc-db` and `cabac-db` cases, MAE at most 6.0) in `tests/test_h264.c`, which passed in the wave-6 plain and ASan suites. 8x8 transform and P/B slices still return `FC_ERR_UNSUPPORTED`. Note the comment in `include/framecore/fc_h264.h` still describes the pre-wave-6 deblocking-disabled restriction and is stale against the code and tests.
- H.265/VP8/VP9/AV1 are evaluation-tier: header probes (`fc_h265_probe`, `fc_vp8_probe`, `fc_vp9_probe`, `fc_av1_probe`) with `*_decode_frame` returning `FC_ERR_UNSUPPORTED`; see `docs/eval_h265.md`, `docs/eval_vp8.md`, `docs/eval_vp9.md`, `docs/eval_av1.md`. Tests `fc_h265`, `fc_vp8`, `fc_vp9`, `fc_av1` passed on ffmpeg-generated fixtures.
- Extraction/thumbnail/seeking: `fc_container_extract_frame` picks the sample at or before the timestamp and decodes standalone (MJPEG, or H.264 keyframes only; no decode-forward through P-frames, see `src/video/fc_video_pipeline.c`). For H.264 keyframes the pipeline first tries the hardware decode entries (VA-API, VideoToolbox, MediaCodec, D3D11VA) opportunistically and falls through to the software decoder on any error; the software path is the authoritative fallback this wave. Transcoding (`fc_video_transcode_mjpeg`) writes MJPEG AVI via the AVI writer. Tests `fc_video_pipeline` passed, plus `fcimg frame`/`transcode` smoke on ffmpeg MJPEG AVI.
- Validation against FFmpeg: H.264 MAE vs ffmpeg reference (`tests/test_h264.c`); MJPEG AVI parsed and re-decoded by ffmpeg both ways (`tests/test_avi_mjpeg.c`); codec probe fixtures generated with ffmpeg libx265/libvpx/libaom (`tests/test_h265.c`, `test_vp8.c`, `test_vp9.c`, `test_av1.c`).
- Fuzzing: `fuzz/fuzz_video.c` drives `fc_video_probe`, container open/info, frame extraction and thumbnail over arbitrary input. The independent review (`docs/SECURITY_REVIEW.md`) ran it standalone under ASan/UBSan and found three issues (Matroska lacing memory amplification, MP4 quadratic chunk mapping, AVI int64 timestamp overflow); fixes are outstanding. No fuzz job runs in CI yet.
- Throughput (wave 6, `docs/VIDEO_BENCH.md`, `benchmarks/bench_video.c`): on identical 640x360 fixtures, MJPEG AVI decoded at 84.5 fps in FrameCore against 2177.8 fps for `ffmpeg -f null -`, and all-intra no-deblocking H.264 at 177.7 fps against 1785.4 fps. The FrameCore side pays per-frame extract calls, RGB materialization, and an FNV hash inside the timed pass, so the gaps are not pure codec-kernel gaps. The default-GOP H.264 fixture is not comparable (FrameCore decodes keyframes only). One finding from that run: the deblocking-enabled all-intra fixture segfaulted the decoder at bench time. The deblocking filter landed later in wave 6 and the rebuilt `fc_h264` test passes, so that crash needs a rerun of the fixture to confirm it is gone; it is not re-verified here.
- P-slice evaluation (wave 6, `docs/H264_INTER.md`, `src/video/fc_h264_p.c`, `tests/test_h264_p.c`): a standalone probe parses the first macroblock row of CAVLC P slices (types, reference indices, motion vectors) and matches ffmpeg `export_mvs` motion vectors for the first partition of each macroblock on one x264 fixture. It reconstructs no pixels and changes no decode API. Full P decoding still needs a decoded picture buffer, motion compensation, and inter residual work, estimated in that doc.
- `src/video/fc_mkv_write.c` adds MP4/AVI-to-Matroska remux; its test `fc_mkv_write` passed in the final wave-4 suite.
- Wave 7: `src/video/fc_h264_p.c` and `tests/test_h264_p.c` received further edits (still editing at integration poll start; an ASan build attempt against a mid-edit snapshot failed to compile in that file, the owner completed the edit, and the retry passed). Wave-7 integration verification: `fc_h264` and `fc_h264_p` passed in the plain `-DFC_WERROR=ON` full suite (51 of 51) and in the targeted ASan+UBSan run (17 of 17). No phase-8 checklist item changes state in wave 7; the deblocking-enabled fixture crash rerun noted in `docs/VIDEO_BENCH.md`/`docs/releases/v0.6.0.md` is still recorded as open.
