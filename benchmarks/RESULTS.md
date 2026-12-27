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
