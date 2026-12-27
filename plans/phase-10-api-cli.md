# Phase 10: public API and CLI (target v0.8.0)

- [x] Freeze the stable C ABI and symbol visibility rules
- [x] Implement the `framecore` CLI (info, convert, resize, filter, extracting frames)
- [x] Implement shell completion scripts
- [x] Add C++ wrapper header
- [x] Add Rust bindings crate
- [x] Add Go bindings package
- [x] Add Python bindings
- [x] Write API documentation and examples
- [x] Add man pages for the CLI
- [x] Test the CLI end to end on sample media
- [x] Publish versioning and deprecation policy

Status notes (wave 4):

- ABI: `docs/ABI.md` freezes the header contract and public struct layouts as of the wave-4 audit (static-library build: no visibility preset or version script yet; that shared-build work is recorded there as future work).
- CLI: `fcimg` (`tools/fcimg.c`) covers info/convert/resize/filter commands, audio resample/gain, and video `info`/`frame`/`transcode`; see `docs/CLI.md`. End-to-end smoke this wave: ffmpeg-generated MJPEG AVI, baseline H.264 MP4 and MKV probed, a frame extracted from AVI to PNG and re-probed, AVI transcoded to AVI, and a garbage frame timestamp rejected with exit 2.
- Completions: `completions/fcimg.bash` and `completions/fcimg.zsh`. Man page: `docs/fcimg.1`. Both match the current `--help` command set including `frame`/`transcode`.
- Bindings (not wired into CMake): C++ header-only `include/framecore/framecore.hpp`, tested by `fc_cpp_wrapper` in CTest (passed). Rust `bindings/rust/` (`cargo test --offline`: 6 passed). Go `bindings/go/` (cgo `go test`: ok). Python `bindings/python/` (`test_framecore.py` against a hand-built shared library: 8 passed). Binding test runs were executed by the integrator under the wave-4 lock.
- API documentation: `docs/` now holds ARCHITECTURE, CLI, ABI, VERSIONING, THREAD_SAFETY, SECURITY, GPU_EVALUATION and codec evaluation documents; `examples/example_pipeline.c` is the in-tree C example, and each binding directory carries a README with usage snippets.
- Versioning/deprecation policy: `docs/VERSIONING.md`.
