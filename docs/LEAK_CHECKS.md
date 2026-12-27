# Leak checks in the test suite

As of 2026-12-28 every test under `tests/test_*.c` (and
`tests/test_cpp_wrapper.cpp`) carries an in-process leak check. This
page lists, per test, which mechanism covers it, and how CI enforces
the second mechanism. It records an audit done for the Phase 11 item
"add a leak check to every test run" (`docs/SECURITY.md`,
Sanitizers section).

## The two mechanisms

1. **fc_mem baseline check (in-process, runs in every build).**
   The test snapshots the allocator counters with `fc_mem_get_stats`
   at the start of `main` (`include/framecore/fc_alloc.h:38`) and
   asserts at the end that `live_allocations` and `live_bytes` are
   back to the snapshot values. This catches a leak even when the
   leaked block is still reachable at process exit, which is the
   case for the shared default thread pool: the pool struct and its
   worker array are allocated with `fc_mem_calloc`
   (`src/thread/fc_tpool.c:170` and `:187`) and kept alive in a
   static pointer until `fc_tpool_default_shutdown`
   (`src/thread/fc_tpool.c:377`) or process exit. LeakSanitizer
   cannot report still-reachable allocations as leaks, so a test
   that created the default pool and never shut it down would pass
   under LSan while still holding fc_mem blocks. The baseline
   check sees those blocks in the live counters. Tests that may
   create the default pool therefore call
   `fc_tpool_default_shutdown()` immediately before the final
   `fc_mem_get_stats` (the wave-2 lesson; 5 tests were fixed then).
   Shutdown is safe to call repeatedly and when no pool exists.
2. **LeakSanitizer (process exit, ASan builds only).** Under
   `-fsanitize=address`, LSan runs at exit and reports unreachable
   allocations from any allocator, including allocations made with
   plain `malloc` inside library code that bypasses fc_mem. It
   needs no test code, so it also covers tests and code paths whose
   owners never added a baseline check. It does not run in plain,
   TSan or MSan builds.

A test with mechanism "baseline + LSan" therefore has both: the
baseline check runs everywhere (plain Debug, MSVC, macOS) and LSan
adds exit-time coverage in the ASan configuration.

### Which library paths create the default pool

`fc_parallel_for` with a null pool uses the shared default pool
(`src/thread/fc_tpool.c:464`). Internal callers that reach it:

- `fc_image_fill` / `fc_image_convert` for images at least 32 rows
  tall (`src/image/fc_image.c:362`).
- Filter row passes (`src/filter/fc_filter.c:107`) and resize row
  passes (`src/filter/fc_resize.c:80`) at 32 rows or more.
- JPEG decode at 4 or more MCU rows and JPEG encode at 4 or more
  block rows (`src/codec/fc_jpeg.c:925` and `:1511`).

Tests that exercise these APIs shut the pool down before the final
snapshot even when their current fixture sizes stay below the
parallel thresholds, so a later fixture change cannot silently
turn retained pool storage into a false leak (or hide a real one).

## Audit table

`†` marks files changed by this audit (baseline added, shutdown
added, or both). All other rows were already in the stated form.
Three test files (`test_alloc_ceilings.c`, `test_gpu_vaapi.c`,
`test_gpu_verify.c`) landed from other work streams while this
audit was running; they are included below.

| Test | Mechanism | Pool shutdown before final check | Notes |
| --- | --- | --- | --- |
| test_aac.c † | baseline + LSan | no | Baseline added. AAC decode allocates via fc_mem. |
| test_aac_tns.c † | baseline + LSan | no | Baseline added. |
| test_accel_fallback.c † | baseline + LSan | yes | Baseline and shutdown added. Resize/blur paths can parallelize. |
| test_alloc_ceilings.c † | baseline + LSan | no | Baseline added (file arrived mid-audit). |
| test_audio_core.c | baseline + LSan | no | |
| test_audio_golden.c | baseline + LSan | no | |
| test_audio_ops.c | baseline + LSan | no | |
| test_av1.c † | baseline + LSan | no | Baseline added. Probe/decode paths. |
| test_avi_mjpeg.c † | baseline + LSan | yes | Shutdown added. JPEG decode side. |
| test_cpp_wrapper.cpp † | baseline + LSan | yes | Shutdown added. Wrapper fill/convert/jpeg paths. |
| test_cpu.c † | baseline + LSan | no | Baseline added although pure computation (no fc_mem use expected); now also guards future allocations. Was LSan-only. |
| test_device.c † | baseline + LSan | no | Baseline added. Enumeration only; was LSan-only. |
| test_error_log.c † | baseline + LSan | no | Baseline added. String/log paths; was LSan-only. |
| test_fft.c | baseline + LSan | no | |
| test_filter_color.c † | baseline + LSan | yes | Shutdown added. Box/Gaussian blur paths. |
| test_flac.c | baseline + LSan | no | |
| test_flac_encode.c † | baseline + LSan | no | Baseline added. |
| test_gpu_vaapi.c | baseline (scoped) + LSan | no | Snapshot taken before the repeated-call loop, asserted at end. Arrived mid-audit. |
| test_gpu_verify.c | baseline + LSan | yes | Arrived mid-audit; already had baseline and shutdown. |
| test_gpu_vulkan.c | baseline + LSan | yes | |
| test_h264.c † | baseline + LSan | no | Baseline added. Decode allocates images via fc_mem. |
| test_h265.c † | baseline + LSan | no | Baseline added. Probe/decode paths. |
| test_image.c † | baseline + LSan | yes | Shutdown added. Fill/convert paths. |
| test_integration.c | baseline + LSan | yes | |
| test_jpeg.c † | baseline + LSan | yes | Shutdown added. JPEG encode/decode paths. |
| test_memory.c | baseline (per-case + final) + LSan | no | Each allocator case also checks live counters return to its own baseline. |
| test_mkv.c | baseline + LSan | no | |
| test_mkv_write.c † | baseline + LSan | yes | Shutdown added. Fill/MJPEG paths. See verification note below. |
| test_mp3.c | baseline + LSan | no | |
| test_mp3_gapless.c | baseline + LSan | no | |
| test_mp4.c † | baseline + LSan | no | Baseline added. Container parse allocates sample tables. |
| test_png_deflate.c | baseline + LSan | no | |
| test_ppm_bmp.c | baseline + LSan | no | |
| test_resample.c | baseline + LSan | no | |
| test_simd_adjust.c | baseline + LSan | no | Direct kernel calls only; no parallel dispatch. |
| test_simd_convert.c | baseline + LSan | yes | |
| test_simd_crc.c † | baseline + LSan | no | Baseline added although pure computation on static buffers; was LSan-only. |
| test_simd_dct.c | baseline + LSan | yes | |
| test_simd_filter.c | baseline (warm-up) + LSan | no, by design | Warms the pool with a 64x64 blur before taking the baseline, so retained pool storage is inside both snapshots. Adding a shutdown here would break the check. |
| test_simd_resize.c | baseline + LSan | yes | |
| test_thread_pool.c | baseline + LSan | yes | |
| test_thread_pool_pipeline.c | baseline + LSan | yes | |
| test_transform_resize.c | baseline + LSan | yes | |
| test_video_core.c | baseline (per-case) + LSan | no | `mem_balanced()` checks around each case. |
| test_video_pipeline.c † | baseline + LSan | yes | Shutdown added. MJPEG transcode reaches JPEG encode/decode. |
| test_vp8.c † | baseline + LSan | no | Baseline added. Probe paths. |
| test_vp9.c † | baseline + LSan | no | Baseline added. Probe paths. |
| test_wav.c | baseline (per-case + final) + LSan | no | Per-decode checks plus a main-level final check. |

Counts: 48 test files, all with a baseline check; none relies on
LSan alone any more. 17 shut the default pool down before the
final snapshot; `test_simd_filter.c` instead keeps the pool inside
both snapshots via its warm-up, and `test_gpu_vaapi.c` exercises no
parallel path. 15 files gained
a baseline in this audit and 7 gained only the pool shutdown. The
pure-computation tests (`test_cpu`, `test_device`, `test_error_log`,
`test_simd_crc`) did not need a baseline in principle, but adding
one is trivial and keeps the rule uniform: every test asserts live
counters return to baseline.

## How CI enforces the LSan half

Verified by reading `.github/workflows/ci.yml` on 2026-12-28:

- The `sanitize` job (lines 66-104) runs `address,undefined`,
  `thread` and `memory` configurations built with
  `-DFC_SANITIZERS=...` and runs the full ctest suite in each. The
  address configuration is therefore the CI leak gate, through
  both mechanisms (baseline checks run in the test bodies, LSan at
  every test process exit).
- **Gap:** `ci.yml` never sets `ASAN_OPTIONS`, so
  `detect_leaks=1` is not pinned there. Leak detection currently
  relies on the AddressSanitizer default on Linux
  (detect leaks on). The same applies to
  `scripts/run_sanitizers.sh`, which sets no `ASAN_OPTIONS`
  either. If a runner image ever defaults differently, the Asan
  job would silently stop reporting leaks while staying green.
  Pinning `ASAN_OPTIONS: detect_leaks=1` on the sanitize job (as
  `.github/workflows/fuzz.yml:37` already does for the fuzz job)
  closes this. That edit belongs to whoever owns `ci.yml`; it is
  noted here, not made.
- TSan and MSan configurations have no leak detection (LSan is
  incompatible with both; CMake rejects those combinations). The
  plain build jobs (gcc, clang, macOS, Windows) run no sanitizer
  at all, so there the fc_mem baseline check is the only leak
  signal, which is why mechanism 1 matters.
- `fuzz.yml` sets `ASAN_OPTIONS: detect_leaks=1` explicitly
  (line 37) and treats a leak in a fuzz target as a job failure.

Locally, the equivalent of the CI Asan job is:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DFC_SANITIZERS=address,undefined
cmake --build build-asan
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-asan --output-on-failure
```

## Verification of this audit

Built once, locked, under Clang ASan+UBSan with
`ASAN_OPTIONS=detect_leaks=1` (`/tmp/fc-w4-s7`,
`-DFC_SANITIZERS=address,undefined`) and ran only the 22 tests this
audit modified:

- 21 of 22 pass, including every new baseline assertion. No real
  leak was uncovered in the modules under test: every added
  baseline returned to its snapshot once the tests' own objects
  were destroyed (and the pool shut down where applicable).
- `fc_mkv_write` fails 3 pre-existing, non-leak checks —
  "mkv has 1 stream (audio skipped)" (`tests/test_mkv_write.c:1076`)
  and the two audio-only input checks (`:1250`, `:1251`). Its leak
  assertions pass. The only change this audit made to that file is
  the pool shutdown at the very end of `main`, after those checks
  run, so the failures are unrelated to this audit and point at
  Matroska audio-stream handling (`src/video/fc_mkv.c` and related
  remux paths) changing under other work. Recorded here rather
  than hidden; fixing it is outside this audit's scope.
