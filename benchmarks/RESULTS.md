# FrameCore benchmark results — wave 2 (scalar vs AUTO, Go, Rust)

Measured 2026-12-27 on the host below. Numbers are what was measured on this
machine in these runs; nothing here is extrapolated to other hardware.

## Machine and compilers

- CPU: 13th Gen Intel(R) Core(TM) i7-13700HX (`/proc/cpuinfo` model name)
- Flags present (relevant subset of `/proc/cpuinfo`): avx, avx2, avx_vnni, fma,
  pclmulqdq, sse, sse2, sse4_1, sse4_2, ssse3. No AVX-512 flags.
- RAM: `MemTotal: 7985296 kB` (`/proc/meminfo` first line)
- C: `gcc (Ubuntu 11.4.0-1ubuntu1~22.04.2) 11.4.0` (`__VERSION__` prints as
  `11.4.0` in the bench header)
- Go: `go version go1.23.0 linux/amd64`
- Rust: `rustc 1.96.0 (ac68faa20 2026-05-25)`, built with `rustc -O`

`fc_cpu_features()` as printed by `bench_simd`:
`sse2=1 ssse3=1 sse41=1 avx=1 avx2=1 avx512f=0 avx512bw=0 neon=0`,
best backend = avx2. AVX-512 and NEON backends are unavailable on this host;
their numbers are absent from this file, not zero.

## Method

- `benchmarks/bench_simd.c` (public API only) on a deterministic 512x512
  RGB24 gradient image (pixel = `(x*255/511, y*255/511, (x+y)*255/1022)`),
  plus a 512x512 RGBA variant (alpha = red channel) used for
  `alpha_composite`. 1 warmup + 3 timed iterations per op per backend,
  `clock_gettime(CLOCK_MONOTONIC)`. Backends forced with
  `fc_simd_force_backend(FC_SIMD_SCALAR)` / `FC_SIMD_AUTO`; the effective
  backend in the AUTO phase was `avx2`.
- CMake did not wire `bench_simd.c` (only `bench.c` under
  `FC_BUILD_BENCHMARKS`), so it was built manually:
  `gcc -O2 -Iinclude benchmarks/bench_simd.c <build>/libframecore.a -lm`.
  Suggested follow-up wiring for the CMake owner (not applied here):
  add `benchmarks/bench_simd.c` next to the `fc_bench` target guarded by
  `EXISTS`, e.g. an `fc_bench_simd` executable linking `framecore`.
- Checksums: per-iteration output FNV-1a64 summed over iterations
  (offset 14695981039346656037, prime 1099511628211, wrapping u64); the three
  cross-language ops also print `fnv=` (single-output FNV-1a64). For
  `crc32_1mib` the per-iteration value is the `fc_crc32` result.
- In-place ops (`brightness_contrast`, `saturation`, `alpha_composite`) run
  on a fresh clone each iteration, so clone (memcpy + allocation) cost is
  included in those three rows.
- Repeat-run variance was large for ops that spawn thread pools per pass
  (see audit): e.g. across three post-kernel runs `box_blur_r2` scalar ranged
  27.7–38.2 ms/op and AUTO 39.8–64.9 ms/op, and `convert_rgb_to_rgba` AUTO
  ranged 3.0–5.8 ms/op. Ratios below 1.0x for pool-using ops in the table
  should be read as "no reliable gain measured in this run", not as a precise
  slowdown. The crc32/png/edge_detect AUTO slowdowns below reproduced in
  every run (see notes), so those are not explained by variance alone.

## C: scalar vs AUTO (us/op, 3 iterations, final run)

| op | scalar | auto | speedup (scalar/auto) | checksum |
| --- | ---: | ---: | ---: | --- |
| convert_rgb_to_rgba | 2918.3 | 5049.8 | 0.58x | same |
| convert_to_gray | 2124.6 | 3599.3 | 0.59x | same |
| grayscale | 2729.3 | 5007.3 | 0.55x | same |
| box_blur_r2 | 27703.2 | 64858.4 | 0.43x | same |
| box_blur_r8 | 28643.4 | 45207.4 | 0.63x | same |
| gaussian_sigma2 | 73001.1 | 53584.3 | 1.36x | same |
| sharpen | 46810.3 | 52631.1 | 0.89x | same |
| edge_detect | 8047.8 | 71456.9 | 0.11x | same |
| resize_bilinear_512to128 | 15850.4 | 18577.5 | 0.85x | same |
| resize_lanczos_512to128 | 61789.8 | 45106.6 | 1.37x | same |
| resize_nearest_512to1024 | 15507.2 | 9041.2 | 1.72x | same |
| brightness_contrast | 9788.1 | 7925.5 | 1.24x | same |
| saturation | 6392.7 | 5646.9 | 1.13x | same |
| alpha_composite | 10813.9 | 9827.3 | 1.10x | same |
| jpeg_encode_q90 | 25441.4 | 14591.4 | 1.74x | same |
| jpeg_decode | 43813.6 | 29886.4 | 1.47x | DIFFER |
| png_encode | 4161.1 | 31823.3 | 0.13x | same |
| png_decode | 8781.0 | 37240.1 | 0.24x | same |
| crc32_1mib | 889.3 | 52958.7 | 0.02x | same |
| zlib_compress_256kib | 919.0 | 347.2 | 2.65x | same |

Consistent observations across repeated runs (3 runs after the SIMD kernels
landed; ranges are AUTO vs scalar):

- `crc32_1mib`: AUTO 45.9–65.2 ms/op vs scalar 0.77–0.89 ms/op in every run
  (~55–75x slower). `png_encode`/`png_decode` AUTO tracked this (both call
  `fc_crc32` per chunk: `src/codec/fc_png.c:479`, `src/codec/fc_png.c:127`);
  PNG checksums were nevertheless identical scalar vs AUTO.
- `edge_detect`: AUTO 49.6–71.5 ms/op vs scalar 8.0–12.0 ms/op in every run.
- `gaussian_sigma2`, `resize_lanczos_512to128`, `resize_nearest_512to1024`,
  `jpeg_encode_q90`, `jpeg_decode`, `zlib_compress_256kib`: AUTO faster in
  every run (final-run ratios in the table).
- `jpeg_decode` checksum differed scalar vs AUTO in every run
  (final run: scalar 15361166528811108159, auto 2226482283370017575). The
  FDCT/IDCT kernels are float (`src/simd/fc_k_dct.h:7-25`, no FMA), so
  different summation order between scalar and AVX2 kernels producing
  ±1-level pixel differences is a plausible cause; the pixel-level
  magnitude of the difference was not measured here. All other ops'
  checksums matched exactly between backends in every run.
- Several paths improved a lot over wave 1 independent of backend (new
  plane/kernel implementations in `src/filter/fc_filter.c`): e.g.
  `brightness_contrast` scalar 25499 us/op pre-kernel (wave-1 code, measured
  during this session before kernels landed) vs 9788 us/op in the final run.

## Go and Rust (3 common ops, us/op, 3 iterations)

| op | C scalar | C auto | Go | Rust |
| --- | ---: | ---: | ---: | ---: |
| grayscale | 2729.3 | 5007.3 | 722.3 | 627.6 |
| box_blur_r2 | 27703.2 | 64858.4 | 14589.4 | 6261.2 |
| resize_bilinear_512to128 | 15850.4 | 18577.5 | 441.4 | 600.8 |

Caveats, stated plainly:

- These are not identical kernels. Go/Rust here are single-threaded,
  allocation-light scalar loops (Go via `go run`, Rust via `rustc -O`, which
  may auto-vectorize). C "scalar" is the forced-scalar FrameCore path, but
  several C ops additionally do plane extract/write passes and spawn thread
  pools per pass (see audit), so the comparison mixes algorithm structure
  with language/runtime.
- Go/Rust bilinear is a direct 2-tap bilinear with centre mapping
  `(d+0.5)*scale-0.5`; C bilinear is a separable widened-support resample
  with a float intermediate. They are not the same filter.
- Go/Rust grayscale is integer BT.601 `(299,587,114)/1000` rounded; the
  C scalar kernel uses the identical integer formula
  (`src/simd/fc_k_convert_scalar.c:4-13`, `luma_c0c1c2`), which is why the
  grayscale FNVs match exactly.
- Consistency check that did pass: the single-output FNV-1a64 matched
  exactly across C scalar, C AUTO, Go, and Rust for all three ops
  (`grayscale` 4865026720757161067, `box_blur_r2` 17109187509397262274,
  `resize_bilinear_512to128` 886710543477589285). Note this gradient image
  is linear, so any normalized box/bilinear filter reproduces the same
  values; FNV equality here does not prove kernel equivalence on general
  images.

## Cache/allocation audit (observations only, no fixes applied)

Files are owned by other agents; these are hot spots seen in code plus the
timings above, for the owners to judge.

- Per-pass thread-pool creation dominates several filter ops.
  `fc_filter_run_rows` calls `fc_parallel_for(NULL, ...)`
  (`src/filter/fc_filter.c:105-117`, threshold 32 rows at line 32), and a
  NULL pool makes `fc_parallel_for` create and destroy a fresh pool of
  hardware-concurrency workers on every call (`src/thread/fc_tpool.c:330-339`).
  Box blur does this 3 passes × per channel (`src/filter/fc_filter.c:449`,
  `:457`, `:466`), gaussian likewise (`:599`, `:606`, `:615`), and resize
  per pass (`src/filter/fc_resize.c:429`, `:454`, `:497`, `:512`). At
  512 rows this spawn/join churn is backend-independent overhead that
  masks kernel gains and makes ratios noisy run-to-run.
- Vertical passes are serial kernel calls while horizontal passes are
  parallel rows: box vertical `fc_k_box_v_plane` (`src/filter/fc_filter.c:459`),
  gaussian vertical (`:608`). The vertical box pass then also re-reads
  strided columns through the scratch array.
- Plane extract/write traffic: box blur allocates `plane_a`/`plane_b`
  (full-image uint8 planes), `scratch_h` (`row_slots × (width+1)` uint32)
  and `scratch_v` (`src/filter/fc_filter.c:423-438`) on every call and
  deinterleaves/reinterleaves RGB24 channel-by-channel (`:440-467`), i.e.
  stride-3 accesses over the source for each channel. Gaussian allocates
  three full float planes plus `scratch_row` every call
  (`src/filter/fc_filter.c:573-588`, 3 × 1 MB at 512×512) and first builds
  a double kernel (`:521`) only to convert it to float (`:562-568`).
- Resize allocations per call: float intermediate `tmp`
  (`src/filter/fc_resize.c:410`), a reused-per-channel float `plane`
  (`:440` horizontal-first, `:474` vertical-first), a scratch-pool block
  allocated and freed around the horizontal pass (`:425-430`, block at
  `:137`), and a `col_map` for nearest (`:321`). Axis weight tables are
  also built per call in the kernel layer. None of this is cached between
  calls with the same geometry.
- AVX2 CRC32 kernel is much slower than scalar as measured (see table).
  Per 16 bytes it builds 32 index vectors with `_mm256_set_epi8`
  (`src/simd/fc_k_crc_avx2.c:113-120`), executes 64 shuffles
  (`:121-136`), and stores/loads through a stack `tmp[4][32]` array
  (`:139-144`). Because PNG encode/decode CRC every chunk through
  `fc_crc32` → `fc_k_crc32` (`src/codec/fc_deflate.c:16-18`,
  `src/codec/fc_png.c:127`, `:479`), the CRC regression shows up directly
  in `png_encode`/`png_decode` AUTO timings above.
- Edge detect AUTO slowdown: Sobel runs through `fc_k_sobel_plane`
  (`src/filter/fc_filter.c:719`); the AVX2 implementation extracts lanes
  back to scalars per output pixel (`src/simd/fc_k_filter_avx2.c:361-411`,
  e.g. `:406`). Measured AUTO was consistently ~5–9x slower than scalar
  here, for the kernel owner to confirm why.
- Gaussian blur remains the slowest filter op in absolute terms
  (73.0 ms/op scalar, 53.6 ms/op AUTO at sigma=2 in the final run),
  consistent with the wave-1 observation; the float-plane implementation
  helps AUTO but the per-channel plane passes above still dominate.

## Raw final-run output

C (`benchmarks/bench_simd.c`, 3 iters):

```
# cpu_features sse2=1 ssse3=1 sse41=1 avx=1 avx2=1 avx512f=0 avx512bw=0 neon=0
# best_backend=avx2
convert_rgb_to_rgba scalar 3 2918.340 174631548632519238
convert_rgb_to_rgba auto 3 5049.832 174631548632519238
grayscale scalar 3 2729.257 14595080162271483201 fnv=4865026720757161067
grayscale auto 3 5007.260 14595080162271483201 fnv=4865026720757161067
box_blur_r2 scalar 3 27703.177 14434074380772683590 fnv=17109187509397262274
box_blur_r2 auto 3 64858.360 14434074380772683590 fnv=17109187509397262274
resize_bilinear_512to128 scalar 3 15850.368 2660131630432767855 fnv=886710543477589285
resize_bilinear_512to128 auto 3 18577.534 2660131630432767855 fnv=886710543477589285
jpeg_decode scalar 3 43813.584 15361166528811108159
jpeg_decode auto 3 29886.354 2226482283370017575
crc32_1mib scalar 3 889.343 3834874434
crc32_1mib auto 3 52958.690 3834874434
```

(Full 20-op output is reproduced by running the bench; the table above has
every op.) Go: `grayscale go 3 722.308 ... fnv=4865026720757161067`,
`box_blur_r2 go 3 14589.427 ... fnv=17109187509397262274`,
`resize_bilinear_512to128 go 3 441.375 ... fnv=886710543477589285`.
Rust: `grayscale rust 3 627.560`, `box_blur_r2 rust 3 6261.213`,
`resize_bilinear_512to128 rust 3 600.802` (same checksums/FNVs as Go).

## Blocked / not done

- AVX-512 and NEON: unavailable on this host (no flags); no numbers.
- `bench_simd.c` is not wired into CMake (follow-up suggested above);
  it was compiled manually for these runs. No CMake files were edited.
- Go/Rust programs exist and exit 0; `go vet` clean, `rustc -O` clean.

## Wave-2 follow-up fixes (2026-12-28)

Performance re-measurement deferred: benchmarks will be run once, at the
end, after all phases are complete (user direction). No benchmark
programs (`bench.c`, `bench_simd.c`, Go, Rust) were run for this
addendum. Wave-2 numbers below are quoted from the sections above,
attributed to that measurement, not re-measured here. The only new
timings are from a small ad-hoc Sobel-only harness in /tmp, used to pick
the Fix 4 remedy.

### Fix 1: allocator stats are atomic

`src/memory/fc_alloc.c` only. The six `g_stats` counters are now
`_Atomic size_t` (struct at `fc_alloc.c:65-83` area; helpers
`fc_stats_note_peak`, `fc_stats_sub_saturating`, `fc_stats_note_failed`
follow it). Add paths use relaxed `atomic_fetch_add_explicit`; peak uses
a compare-exchange loop so it stays exact pre-C23; frees and realloc
shrinks use a saturating CAS loop preserving the old clamp-at-zero
behavior; `fc_mem_get_stats` loads each field relaxed into the unchanged
plain `fc_mem_stats_t` snapshot; `fc_mem_reset_stats` stores 0 to
totals/peak/failed and leaves the live counters untouched. `g_stats` is
static and confined to this file (verified by grep; the header struct
is unchanged). TSan verdict: clean. The new concurrent-producer test
(4 threads x 2500 submits plus concurrent fc_mem alloc/free) runs under
TSan with zero race reports, and the full TSan ctest run also produced
zero `WARNING: ThreadSanitizer` lines.

### Fix 2: shared default thread pool

`fc_tpool_default()` and `fc_tpool_default_shutdown()` added to
`include/framecore/fc_thread.h` (after `fc_tpool_workers`) and
implemented in `src/thread/fc_tpool.c` with an atomic pointer and a
one-shot CAS store (losing racers destroy their pool and use the
winner). Workers default to hardware concurrency, min 1; creation
failure returns NULL. Shutdown swaps the pointer out and destroys, so
a later call recreates; it is safe when never created and safe to
repeat, and it is not registered with atexit (documented in the
header: the OS reclaims the pool at process exit). `fc_parallel_for`
with a NULL pool now uses the default pool when available, then falls
back to a temporary pool, then to serial execution, as before. This
removes the per-call create/destroy cost measured in wave 2 for short
`fc_parallel_for(NULL, ...)` calls. `fc_tpool_wait` semantics are
unchanged. Known interaction: the shared pool holds fc_mem allocations
for the life of the process (on this host 29 live allocations and 1176
live bytes: pool struct, workers array, mutex, two conds, and one
thread wrapper per hardware thread). Five pre-existing tests that
assert fc_mem live counters return to their in-process baseline now
fail that single check: `tests/test_integration.c:318`,
`tests/test_simd_convert.c:592`, `tests/test_simd_dct.c:417`,
`tests/test_simd_resize.c:434`, `tests/test_transform_resize.c:549`.
All other checks in those tests pass, and no sanitizer reported
anything there. Those test files are owned by other agents; the fix
for them is to call `fc_tpool_default_shutdown()` before the final
leak check (as `tests/test_thread_pool.c` now does). The pool structs
that persist are allocated by `src/thread/fc_thread_posix.c`, outside
this round's ownership, so the pool cannot be made invisible to the
counters from within the owned files.

### Fix 3: CRC dispatcher uses scalar slicing-by-8

`fc_k_crc32` in `src/simd/fc_k_crc_dispatch.c` now always calls
`fc_k_crc32_scalar`, regardless of CPU backend. Wave 2 measured the
AVX2 path at about 53 ms per 1 MiB against about 0.9 ms scalar (55-75x
slower, reproduced in every wave-2 run; see the table above), which
also explains the wave-2 `png_encode`/`png_decode` AUTO slowdowns
since PNG CRCs every chunk through `fc_k_crc32`. The `_sse2` and
`_avx2` backend functions remain callable directly for tests and
benchmarks; no backend file was deleted or edited. Suspicion for the
AVX2 kernel owner, from reading `src/simd/fc_k_crc_avx2.c`: lines
113-120 build two fresh 256-bit index vectors per byte with
`_mm256_set_epi8` (32 such builds per 16-byte block). In an
unoptimized build that expands to a long sequence of scalar inserts
and stores, which plausibly dominates the measured cost; a broadcast
load of the nibble would be the obvious replacement. Minor related
note: the comment at lines 25-31 says the index is duplicated in both
128-bit lanes, but the code only sets lane 0 byte 0, which is harmless
because only lane 0 byte 0 of each accumulator is read (line 143). If
`fc_k_crc32_avx2` is called directly it is still the slow kernel
measured in wave 2; only the dispatcher avoids it.

### Fix 4: Sobel AVX2 kernel, one-line fix

Investigation with a 200x512 gray-plane, sobel-only ad-hoc harness in
/tmp (scalar vs sse2 vs avx2 functions called directly) found the AVX2
kernel itself is the fastest of the three at -O2, but at -O0 (the
plain CMake build type used for wave-2 benchmarks) it ran about 13x
slower than scalar (19.98 ms/op vs 1.50 ms/op in that harness run),
while SSE2 stayed near scalar at both optimization levels. Bisecting
the kernel showed the vector math is fast at -O0 (1.05 ms/op) and the
scalar tail is fast at -O0 (1.41 ms/op); combined they were slow. Cause:
the scalar magnitude loop calls libm `sqrt()` per pixel, and at -O0
GCC does not emit `vzeroupper` around that call, so every call pays an
AVX-to-legacy-SSE transition penalty with dirty YMM upper state. Fix in
`src/simd/fc_k_filter_avx2.c`: one `_mm256_zeroupper()` after storing
the gx/gy lanes and before the magnitude loop (with a comment
explaining why). The double sqrt and bitwise-identical output are kept
(harness diff vs scalar: 0 differing bytes, before and after). After
the fix, in the same harness, AVX2 was the fastest backend at both -O0
and -O2. The sobel dispatcher in `fc_k_filter_dispatch.c` is unchanged
because the AVX2 kernel no longer needs avoiding; per the deferred
benchmarking direction, project-level edge_detect numbers will be
re-measured in the final phase. The SSE2 sobel needed no change (128-bit
ops only, no upper-state issue, near scalar at -O0 and faster at -O2).

### Verification matrix (2026-12-28)

Builds in /tmp/fc-f3-plain, /tmp/fc-f3-asan, /tmp/fc-f3-tsan,
/tmp/fc-f3-msan, /tmp/fc-f3-leak. Plain: gcc, `-DFC_WERROR=ON`.
ASan+UBSan: clang, `ASAN_OPTIONS=detect_leaks=1`. TSan: clang, run via
`setarch -R ctest` (WSL2 container requirement). MSan: clang memory.
Leak: clang leak sanitizer. Every configuration: 12 of 17 tests pass.
The same five tests fail in every configuration, each on its single
fc_mem live-counter baseline check described under Fix 2; everything
else passes, including all 62 checks in `fc_thread_pool` (new
concurrent-producer and default-pool tests included). Sanitizer
verdicts: ASan/UBSan zero reports, TSan zero race reports (concurrent
test clean), MSan zero reports, LSan zero reports (the default pool is
reachable from a static pointer at exit, so LSan does not flag it; the
in-process fc_mem counter checks above are what remain). No benchmark
spot-checks were run, per the deferred benchmarking direction.

### Remaining known issues

- Five tests listed under Fix 2 fail their in-process fc_mem
  live-counter leak check while the shared default pool exists. Needs
  a `fc_tpool_default_shutdown()` call before the final check in each
  test (owners: those test files, not edited here).
- `fc_k_crc32_avx2` called directly remains slow (see Fix 3); only the
  dispatcher avoids it.
- Project benchmark numbers for crc32, png_encode, and edge_detect
  after these fixes are not yet measured. Performance re-measurement
  deferred: benchmarks will be run once, at the end, after all phases
  are complete (user direction).

## Wave 7 baseline (2026-12-28)

First measured run of the hardened benches, after the wave-2 follow-up
fixes above. The wave-2 table is a different build (plain CMake, no
`CMAKE_BUILD_TYPE`, so -O0 library code, with `bench_simd.c` compiled
by hand at -O2). Absolute deltas against wave 2 therefore mix the fix
effects with the optimization level change. Within-run scalar/auto
ratios are the cleaner comparison, and the delta notes below lean on
those where it matters.

Deviations from `docs/BENCHMARKING.md`, stated up front:

- The run used 3 iterations x 3 repeats in two invocations per binary
  (one human-mode, one `--json` mode) instead of three invocations at
  20x5 / 5x5. The task for this wave fixed `3 3`. Tables below come
  from the `--json` invocation, the same source as `baseline.json`.
  The human invocation ran immediately before it and is used only as
  a variance check (see notes).
- `FC_WERROR=ON` does not build at Release. It stops at
  `src/video/fc_h264.c:3733` with `-Werror=maybe-uninitialized` on
  `pred[14]`. The measured build used `FC_WERROR=OFF`. Optimization
  flags are otherwise the Release defaults. That warning is in code
  none of the bench ops touch.
- CMake does not define `FC_GIT_HASH`, so both benches printed
  `unknown (no -DFC_GIT_HASH)`. The git value recorded here is from
  `git rev-parse HEAD`, per the protocol fallback.
- Release in this CMake setup is `-O3 -DNDEBUG`, not -O2. The flags
  below are the actual `flags.make` values.

### Environment

| item | value |
| --- | --- |
| CPU | 13th Gen Intel(R) Core(TM) i7-13700HX, avx2 best backend, no AVX-512, no NEON (`sse2=1 ssse3=1 sse41=1 avx=1 avx2=1 avx512f=0 avx512bw=0 neon=0`) |
| Cores | 24 (`nproc`, hyperthreads included; 16 physical cores on this part) |
| RAM | `MemTotal: 7985296 kB` (`/proc/meminfo`) |
| Compiler | gcc 11.4.0 (`gcc (Ubuntu 11.4.0-1ubuntu1~22.04.2) 11.4.0`, `__VERSION__` = `11.4.0`) |
| Build | `/tmp/fc-w7-base`, `CMAKE_BUILD_TYPE=Release`, `FC_BUILD_BENCHMARKS=ON`, `FC_SANITIZERS=` (empty), `FC_WERROR=OFF`, C flags `-O3 -DNDEBUG -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion -Wsign-conversion -std=gnu17` |
| Git | `5058e92` short (`5058e92a7b3667ad1e1b8a57ead1e9c5ecb6003e`) |
| Host | `Chinmay`, Linux 6.6.87.2-microsoft-standard-WSL2 x86_64 |

### Commands

All builds and runs held `flock /tmp/framecore-wave4.lock` and ran
serialized (`-j2` for the build). Nothing else ran under the lock in
this wave-7 session besides the build, the four bench invocations,
and the small python step that wrote `baseline.json`.

```sh
flock /tmp/framecore-wave4.lock -c 'cmake -S . -B /tmp/fc-w7-base -DCMAKE_BUILD_TYPE=Release -DFC_BUILD_BENCHMARKS=ON -DFC_WERROR=OFF -DFC_SANITIZERS= && cmake --build /tmp/fc-w7-base --target fc_bench fc_bench_simd -j2'
flock /tmp/framecore-wave4.lock -c '/tmp/fc-w7-base/fc_bench_simd 3 3 > simd_human.txt; /tmp/fc-w7-base/fc_bench_simd --json 3 3 > simd.jsonl; /tmp/fc-w7-base/fc_bench 3 3 > bench_human.txt; /tmp/fc-w7-base/fc_bench --json 3 3 > bench.jsonl'
```

Raw outputs went to `/tmp/fc-w7-bench/` (prefixed paths shortened
above). SHA-256: `simd_human.txt`
`8e52e8b498772c0bacae3145f26a11b4f5609d2b62f6acaa1bb0eabd98808797`,
`simd.jsonl` `efba93fb24b2d0f636c8c21f446764fd7bf74908c47aa23ed41120e2f49f8dd4`,
`bench_human.txt`
`b954ba7abe4273962e8b13d797315e2b93d59c94e0c44c209422770c7aa7bbe3`,
`bench.jsonl` `417a6cace95c726ad41c290ca4e41c0ed2a5044195c18ff6bb11744c3e3a2f37`.
The four runs took 12 seconds total wall clock. All exited 0 with
empty stderr.

`benchmarks/baseline.json` was built from the two `--json` files by a
python3 script kept at `/tmp/fc-w7-bench/make_baseline.py`. The
script reads both JSONL files, takes `cpu` and `compiler` from the
`fc_bench_simd` meta line, drops the meta lines, copies every result
object with a `program` field added (`fc_bench_simd` or `fc_bench`),
and writes `{"date": "2026-12-28", "host": {..., "git": "5058e92"},
"results": [...]}` with 49 results (40 simd rows, 9 fc_bench rows).
`us_per_op` is the median of 3 repeats the binaries report.
`python3 -m json.tool benchmarks/baseline.json` parses clean.

### fc_bench_simd: scalar vs AUTO (us/op, 3 iterations x 3 repeats, median)

AUTO effective backend is avx2 in every AUTO row.

| op | scalar | auto | speedup (scalar/auto) | checksum |
| --- | ---: | ---: | ---: | --- |
| convert_rgb_to_rgba | 1933.0 | 1938.6 | 1.00x | same |
| convert_to_gray | 1093.1 | 1176.7 | 0.93x | same |
| grayscale | 1916.1 | 2266.6 | 0.85x | same |
| box_blur_r2 | 19550.8 | 18543.0 | 1.05x | same |
| box_blur_r8 | 18466.1 | 17449.4 | 1.06x | same |
| gaussian_sigma2 | 27899.7 | 16846.1 | 1.66x | same |
| sharpen | 22902.0 | 21500.2 | 1.07x | same |
| edge_detect | 4218.2 | 3383.6 | 1.25x | same |
| resize_bilinear_512to128 | 3130.4 | 3391.7 | 0.92x | same |
| resize_lanczos_512to128 | 32237.5 | 18157.0 | 1.78x | same |
| resize_nearest_512to1024 | 7723.0 | 5738.5 | 1.35x | same |
| brightness_contrast | 3249.7 | 2634.6 | 1.23x | same |
| saturation | 2614.4 | 1952.8 | 1.34x | same |
| alpha_composite | 4013.5 | 3568.5 | 1.12x | same |
| jpeg_encode_q90 | 7829.9 | 6795.1 | 1.15x | same |
| jpeg_decode | 13067.3 | 12928.9 | 1.01x | DIFFER |
| png_encode | 14525.7 | 13574.6 | 1.07x | same |
| png_decode | 13764.9 | 12053.1 | 1.14x | same |
| crc32_1mib | 533.1 | 456.7 | 1.17x | same |
| zlib_compress_256kib | 4866.9 | 2990.1 | 1.63x | same |

Checksum verdict: scalar and AUTO `checksum` and `fnv` match on 19 of
20 ops in this `--json` run, and the human run right before it agreed
on the same classification. The one mismatch is the known wave-2 one.
`jpeg_decode` scalar is 15361166528811108159 and AUTO is
2226482283370017575, byte-for-byte the same pair of values wave 2
recorded. The float FDCT/IDCT summation order explanation from wave 2
still fits, and nothing in this run shows a new mismatch. Pixel-level
difference magnitude was not measured here.

Variance between the two invocations is real for a few ops and worth
knowing before quoting single numbers. `crc32_1mib` AUTO read
755.2 us/op in the human invocation and 456.7 here, while scalar was
stable (526.0 vs 533.1). `jpeg_encode_q90` flipped ratio between
invocations (human: scalar 6358.5, AUTO 7771.0, 0.82x; json: 7829.9 vs
6795.1, 1.15x), so no reliable AUTO gain or loss should be claimed
for that op from this data. `gaussian_sigma2` scalar moved about 12%
between invocations (24758.5 human, 27899.7 json). Ops not named here
agreed within a few percent.

### fc_bench: effective backend end to end (us/op, 3 x 3, median)

`fc_bench` never forces a backend. Effective backend is avx2 on every
row. Its `box_blur` uses radius 4, unlike the r2 and r8 rows above.

| op | avx2 (effective) |
| --- | ---: |
| png_encode | 18805.0 |
| png_decode | 16906.7 |
| jpeg_encode | 5908.0 |
| jpeg_decode | 13102.9 |
| resize_bilinear | 3288.3 |
| resize_lanczos | 16521.6 |
| gaussian_blur | 19281.9 |
| box_blur (r4) | 21693.3 |
| grayscale | 2417.5 |

### Delta vs wave 2 (notable ops)

Ratios move the way the fixes predict, and absolute times drop for
most filter ops, partly because this library build is -O3 where wave
2 ran -O0. Where an absolute number went the wrong way anyway, it is
called out.

- `crc32_1mib`: AUTO went from 52958.7 us/op (0.02x) to 456.7 here
  (1.17x, human invocation 755.2, still 0.70x). Scalar slicing-by-8
  dispatch in `fc_k_crc32` removed the regression, as expected. The
  remaining scalar/AUTO gap in either invocation is odd since AUTO
  now runs the same scalar kernel through the dispatcher, so it is
  most likely short-op measurement noise. That is a reading, not a
  measurement.
- `png_encode` / `png_decode`: ratios fixed (0.13x to 1.07x and 0.24x
  to 1.14x), which follows from the CRC fix since PNG CRCs every
  chunk. Absolute times split. AUTO improved (31823.3 to 13574.6 and
  37240.1 to 12053.1), but scalar got slower than wave 2 despite the
  -O3 build (4161.1 to 14525.7 and 8781.0 to 13764.9). PNG scalar
  should not lose 3.5x going from -O0 to -O3 on optimization alone,
  so something in the intervening codec or deflate changes likely
  costs real time on this path. Not investigated here. Worth a look
  by the codec owner before these numbers become anyone's baseline
  for PNG throughput.
- `zlib_compress_256kib` shows the same pattern more strongly.
  Scalar 919.0 to 4866.9 (5.3x slower absolute), AUTO 347.2 to
  2990.1 (8.6x slower absolute), ratio 2.65x to 1.63x. Same flag as
  PNG: the deflate path is slower in absolute terms than wave 2 by
  a lot, on a faster-optimized build. Recorded as measured.
- `edge_detect`: AUTO 71456.9 to 3383.6 (21x faster absolute), ratio
  0.11x to 1.25x. Scalar also improved (8047.8 to 4218.2). The Sobel
  AVX2 `_mm256_zeroupper()` fix plus the -O3 build explain the AUTO
  side. The regression is gone at both optimization levels now.
- `gaussian_sigma2`: scalar 73001.1 to 27899.7, AUTO 53584.3 to
  16846.1, ratio 1.36x to 1.66x. Still the slowest filter op in
  absolute terms, but roughly 3x faster than wave 2 on both sides.
  The shared default thread pool (`fc_tpool_default`) removes the
  per-pass pool create/destroy churn that wave 2 blamed for the
  noise. The -O3 build accounts for part of the absolute drop, and
  the two cannot be separated from this data alone.
- Pool-using filters generally: `box_blur_r2` ratio 0.43x to 1.05x
  (AUTO absolute 64858.4 to 18543.0), `box_blur_r8` 0.63x to 1.06x,
  `convert_rgb_to_rgba` 0.58x to 1.00x, `convert_to_gray` 0.59x to
  0.93x, `grayscale` 0.55x to 0.85x, `sharpen` 0.89x to 1.07x. Same
  default-pool story. Small convert ops still do not beat scalar
  reliably, which fits thread overhead on sub-millisecond work
  rather than a kernel problem.
- `resize_lanczos_512to128` improved on both axes (ratio 1.37x to
  1.78x, AUTO 45106.6 to 18157.0). `jpeg_decode` ratio fell to 1.01x
  from 1.47x while both sides got about 3x faster absolute
  (43813.6 to 13067.3 scalar, 29886.4 to 12928.9 AUTO). That reads
  as the -O3 build helping scalar more, not as an AUTO regression.
- `jpeg_encode_q90` has no stable ratio across the two invocations
  (see variance note). Wave 2 claimed 1.74x from a single build
  configuration. Do not carry that claim forward on this data.

### What this baseline is and is not

`benchmarks/baseline.json` at git `5058e92` is the machine-readable
record of the `--json` invocation above. It is a starting point for
future regression checks on this host, not a portable performance
claim. Two invocations at 3x3 on a WSL2 host with one background-free
window of about 12 seconds is a thin sample for the noisier ops.
Anyone gating changes on these numbers should re-run locked at the
same settings first and compare medians, especially for
`jpeg_encode_q90`, `crc32_1mib` AUTO, and the PNG/zlib rows flagged
above.
