# Phase 12: benchmarking and release (target v1.0.0)

- [x] Add reproducible benchmark harness (fixed inputs, fixed flags, recorded environment)
- [x] Publish baseline numbers for decode, encode, resize and filters
- [x] Compare against FFmpeg, stb_image and Go/Rust equivalents on identical inputs
- [x] Track performance regressions in CI with thresholds
- [x] Cut v0.1.0 (core infrastructure and memory management)
- [x] Cut v0.2.0 (image decoding and encoding)
- [x] Cut v0.3.0 (complete image-processing pipeline)
- [x] Cut v0.4.0 (SIMD and multithreading)
- [x] Cut v0.5.0 (audio processing engine)
- [x] Cut v0.6.0 (video processing engine)
- [ ] Cut v0.7.0 (GPU and hardware acceleration)
- [ ] Cut v0.8.0/v0.9.0/v1.0.0 (public API, hardening, production release)

Status notes (wave 5): the harness item is ticked on preparation evidence only — `benchmarks/bench.c` and `benchmarks/bench_simd.c` were hardened (deterministic closed-form inputs, `--json` JSON-Lines output, environment capture in the banner/meta line, warmup plus repeats with median) and `docs/BENCHMARKING.md` fixes the end-of-project run protocol (Release build, exact commands, recording rules). No benchmark has been run against the hardened harness; all baseline/comparison/regression items stay unticked and benchmarks remain deferred to the single final pass at project end. No v0.1.0-v1.0.0 cut is ticked: the tree has no git commits or tags yet (`CHANGELOG.md` is an Unreleased section).

Status notes (wave 6): three benchmark tasks ran and recorded numbers in component docs, not in a consolidated baseline. Thread scaling at 1, 2, 4, and 8 workers is in `docs/THREAD_SCALING.md`. Decode throughput against FFmpeg on identical fixtures is in `docs/VIDEO_BENCH.md` (MJPEG AVI and all-intra no-deblocking H.264), which also supplies the FFmpeg half of the comparison item; stb_image and Go/Rust comparisons were not rerun, so that item stays unticked. GPU resize and blur timings on lavapipe are in `docs/GPU_BENCH.md`; lavapipe is software Vulkan, so those numbers are plumbing overhead, not GPU performance. No agent appended a dated section to `benchmarks/RESULTS.md`, and no encode baseline was measured, so the publish-baseline item stays unticked until the component numbers are consolidated. No performance workflow or thresholds file exists under `.github/workflows/`, so the CI regression item stays unticked. Wave-6 integration verified `git tag -l` prints nothing; no release was cut and no tag was created.

Status notes (wave 7): the three benchmark items are ticked on executed evidence. Baseline: `benchmarks/baseline.json` (49 results: 40 `fc_bench_simd` rows and 9 `fc_bench` rows, dated 2026-12-28, git `5058e92`) was written from a Release run, and `benchmarks/RESULTS.md` gained a wave-7 section with the environment, commands, raw-output hashes, and decode/encode/resize/filter tables; the run's stated caveats (3x3 sample, `FC_WERROR=OFF` Release build stopping on an unrelated `fc_h264.c` warning, WSL2 host) are recorded there and qualify the numbers without unpublishing them. Comparison: `docs/PERF_COMPARISON.md` has executed rows on identical inputs — PNG/JPEG decode against stb_image and FFmpeg, PNG/JPEG encode against FFmpeg (spawn-adjusted column included), and Go/Rust scalar ports against the fresh C scalar baseline (FNV-matched), with per-row caveats. CI thresholds: `.github/workflows/perf.yml` (20% strict on schedule/manual, 35% advisory on PRs) plus `benchmarks/check_perf.py`; integration validated the checker synthetically (identical input exits 0, a +50% row reports REGRESSION and exits 1) and against `baseline.json` itself (49 entries, exit 0). The eight release-cut items stay unticked: wave-7 integration verified `git tag -l` prints nothing. Draft release notes for v0.1.0–v0.6.0 exist in `docs/releases/` (documents only, explicitly untagged), and `docs/RELEASE_READINESS.md` records a clean-clone blocker found in wave 7 — `.gitignore`'s bare `core` pattern hid `src/core/fc_error.c` and `fc_log.c` from git; the working tree now anchors it to `/core` with `src/core/` visible as untracked, but nothing is committed and no clone rerun has passed, so no tag is cut and the release decision stays with the user.

Wave 9 closing note (parent): annotated snapshot tags v0.1.0, v0.2.0,
v0.3.0, v0.4.0, v0.5.0 and v0.6.0 were cut and pushed, all pointing at
4ceb626 (wave-8 commit; history is squashed snapshots, so each tag
message and docs/releases/<version>.md states the snapshot scope
honestly). v0.7.0 was deliberately not tagged (six GPU backends have
no target-hardware runtime evidence; docs/releases/v0.7.0.md is a
draft). The combined v0.8.0/v0.9.0/v1.0.0 item stays unticked:
v0.8.0 and v0.9.0 tags were cut and pushed, v1.0.0 was withheld
because production-ready criteria are not met (see
docs/releases/v1.0.0.md blockers). Tree version strings still read
0.1.0 at the tagged commit.

Wave 10 note: two release items stay unticked and no tag moved.
Wave-10 integration verified `git tag -l` locally and
`git ls-remote --tags origin` remotely on 2026-12-28: both list
exactly v0.1.0, v0.2.0, v0.3.0, v0.4.0, v0.5.0, v0.6.0, v0.8.0, and
v0.9.0, with no v0.7.0 tag and no v1.0.0 tag anywhere, so the
v0.7.0 item and the combined v0.8.0/v0.9.0/v1.0.0 item stay
unticked as written. (The combined item was already satisfied in
part by the wave-9 v0.8.0 and v0.9.0 snapshot tags; it stays
unticked because v1.0.0 is withheld.) `docs/releases/v0.7.0.md`
reconfirmed the do-not-tag decision in wave 10: six GPU backends
still have no target-hardware runtime evidence. Agent 24
consolidated `CHANGELOG.md` from `docs/releases/` in wave 10, with
v0.7.0 and v1.0.0 recorded as unreleased drafts and the eight
existing tags named. No benchmark ran this wave and the published
baseline is unchanged: agents 16 to 22 recorded wave-10 perf edits
in `docs/PERF_IMPROVEMENTS.md` (threading and allocator, FLAC, MP3
and AAC, CRC and DCT and convert, JPEG, PNG and DEFLATE, blur
kernels, PNG encode filters, BMP and PPM, WAV and FLAC encode),
each section marked unmeasured and compile-only, with the
byte-identity claims in those sections argued in the text and
still pending a verification wave. Wave-10 integration compile
verification (locked, `-j2`, compile only, no binary run): the
plain `-DFC_WERROR=ON` build does not complete. A keep-going build
shows exactly one error tree-wide, `src/audio/fc_mp3.c:2372:84`
(pointers to arrays with different qualifiers, `-Werror=pedantic`)
in the wave-10 MP3 Huffman lookup-table edit, which sits outside
integration ownership and was not fixed here. The GPU-ON
`fc_gpu_vulkan` and `fc_accel_fallback` targets are blocked by
that same translation unit before linking; all GPU translation
units compiled clean, and both targets appear in the generated
target list, so no CMake wire-up was needed for the wave-10
`tests/test_gpu_vulkan.c` expansion. The MinGW regression check
passes: `src/gpu/fc_d3d12.c` and `src/gpu/fc_vulkan_compute.c`
both compile clean with `x86_64-w64-mingw32-gcc` at `-Werror`.

Wave 11 note: two release items stay unticked and no tag moved.
Wave-11 integration verified `git tag -l` locally and
`git ls-remote --tags origin` remotely on 2026-12-28: both list
exactly v0.1.0, v0.2.0, v0.3.0, v0.4.0, v0.5.0, v0.6.0, v0.8.0, and
v0.9.0, with no v0.7.0 tag and no v1.0.0 tag anywhere, so the
v0.7.0 item and the combined v0.8.0/v0.9.0/v1.0.0 item stay
unticked as written. Agent 11 reconfirmed the v0.7.0 do-not-tag
decision in `docs/releases/v0.7.0.md` (wave-11 Wine attempts for
D3D12 and D3D11VA stopped before any dispatch or decode and do
not count as runtime success; the other wave-11 backend passes
were compile only), and agent 12 re-evaluated `docs/releases/v1.0.0.md`
(blockers stand: six GPU backends without target-hardware runtime
evidence, external review not performed, version strings still
0.1.0). The published baseline is unchanged and no benchmark ran
this wave: agents 14 to 19 recorded further wave-11 perf edits in
`docs/PERF_IMPROVEMENTS.md` (JPEG, PNG/DEFLATE, resize/blur,
MP3/AAC, FLAC, convert/CRC/DCT/threading), each marked unmeasured
and compile-only. Agent 13 executed the wave-10 equivalence
claims (`docs/PERF_VERIFICATION.md`, locked ASan+UBSan runs over a
frozen snapshot of HEAD plus the wave-11 edits): 22 of 23 targets
pass with no sanitizer report, but `fc_png_deflate` FAILS one
check — a pre-wave-10 assertion at `tests/test_png_deflate.c`
requiring filter byte 0 and verbatim rows on a padded-stride
encode, where the wave-10 MSAD filter selection now writes Sub
(row 0) and Up (row 1) by wide margins. The decoded pixels are
identical (the preceding check passes), so this is a stale test
assertion from an intentional valid-output change, not a pixel
bug; the fix is a follow-up test edit (reconstruct rows from the
chosen filter, or assert the deterministic Sub/Up winners), not
an integration fix here, and until it lands `fc_png_deflate`
stays red under ASan/UBSan. That test fix in fact landed after
agent 13's snapshot and after the first wave-11 integration build
below: at 19:08:55 agent 15 replaced the assertion with a
filter-aware reconstruction of both rows
(`tests/test_png_deflate.c`, `test_png_encode_padded_stride`), and
wave-11 integration compile-verified the edited target clean
under `-Werror` (locked, compile+link only, not run). No
execution of the fixed test exists yet, so `fc_png_deflate`
returning to green under ASan/UBSan is still owed to the next
execution pass; agent 13's FAIL verdict above stands for the
snapshot it captured. The same record lists proof gaps
worth follow-up tests regardless: PNG Average decode has no
direct assertion, CRC32 slicing-by-16 residues 10 to 13 mod 16
never occur in the tested lengths, and JPEG restart-marker
handling is unexercised. Wave-11 integration compile verification
(locked, `-j2`, compile only, no binary run): the plain
`-DFC_WERROR=ON` build with benchmarks on completes clean
tree-wide (the wave-10 `src/audio/fc_mp3.c:2372` blocker is gone),
the GPU-ON `fc_gpu_vulkan` and `fc_accel_fallback` targets build
clean under `-Werror`, and the MinGW regression check passes for
both `src/gpu/fc_d3d12.c` and `src/gpu/fc_vulkan_compute.c`. No
CMake wire-up was needed: no wave-11 agent added a `tests/test_*.c`
file, and the test glob uses `CONFIGURE_DEPENDS` in any case.
