# Benchmarking protocol (end-of-project run)

This is the run book for the single final benchmark pass (Phase 12).
It exists so that pass needs no improvisation: build flags, commands,
output formats, and recording rules are all fixed here in advance.

Status of the harness (`benchmarks/bench.c`, `benchmarks/bench_simd.c`):
hardened in wave 5 (deterministic inputs documented in-file, `--json`
output, environment capture, warmup + repeats with per-op median).
The hardened binaries were compile-checked only; **no benchmark has
been run against them yet**, per the standing user rule that benchmarks
run once, at the very end. `benchmarks/RESULTS.md` therefore still
holds only the wave-2 numbers plus their audit addendum (2026-12-28):
those numbers predate the wave-4 follow-up fixes (shared default
thread pool replacing per-call pool creation, CRC dispatcher routed to
scalar slicing-by-8, Sobel AVX2 `vzeroupper` fix) and must not be
quoted as current performance.

## 1. Build prerequisites (Release, sanitizers OFF)

```sh
git rev-parse HEAD          # record this; see "Git hash" below
cmake -S . -B build-bench \
  -DCMAKE_BUILD_TYPE=Release \
  -DFC_BUILD_BENCHMARKS=ON \
  -DFC_WERROR=ON \
  -DFC_SANITIZERS=
cmake --build build-bench --target fc_bench fc_bench_simd -j"$(nproc)"
```

- Both CMake targets already exist (`CMakeLists.txt`, "Benchmarks"
  section: `fc_bench` from `benchmarks/bench.c`, `fc_bench_simd` from
  `benchmarks/bench_simd.c`, each guarded by `FC_BUILD_BENCHMARKS`).
- Sanitizers must be OFF for measured runs (`FC_SANITIZERS` empty, as
  above). Never mix sanitizer-build numbers into results.
- Record the effective configuration from the cache:

  ```sh
  grep -E 'CMAKE_BUILD_TYPE:|CMAKE_C_FLAGS|FC_SANITIZERS:|FC_BUILD_BENCHMARKS:' \
      build-bench/CMakeCache.txt
  ```

- Compile-only sanity check (does not run any benchmark):

  ```sh
  cmake --build build-bench --target fc_bench fc_bench_simd
  ```

### Git hash in the bench banner

Both C benches print a compile-time `FC_GIT_HASH` when defined, else
`unknown (no -DFC_GIT_HASH)`. CMake does not define it yet. Before the
final run, the CMake owner adds (next to each bench target):

```cmake
if(DEFINED FC_GIT_HASH)
    target_compile_definitions(fc_bench PRIVATE FC_GIT_HASH="${FC_GIT_HASH}")
    target_compile_definitions(fc_bench_simd PRIVATE FC_GIT_HASH="${FC_GIT_HASH}")
endif()
```

and configures with `-DFC_GIT_HASH=$(git rev-parse HEAD)`. If that
touch is not made, the recorded `git rev-parse HEAD` output in the
results section (below) is the source of truth instead.

## 2. Environment recording

Capture before running, and paste into the results section:

- Host: `hostname`, `uname -a`
- CPU model: first "model name" line of `/proc/cpuinfo` (the benches
  also print it), plus its flags line: `grep -m1 '^flags' /proc/cpuinfo`
- RAM: `grep MemTotal /proc/meminfo`
- Compilers: `gcc --version`, and for Go/Rust rows `go version`,
  `rustc --version` (the C benches print `__VERSION__` themselves)
- CMake cache excerpt (above) and the actual compile lines/flags:
  rebuild with `--verbose` into a log, or quote
  `build-bench/CMakeFiles/fc_bench.dir/flags.make` and
  `build-bench/CMakeFiles/fc_bench_simd.dir/flags.make`
- Conditions: machine idle, plugged into AC power, no other load;
  note anything unusual (thermal throttling, background jobs) instead
  of re-running selectively.

## 3. Exact run commands

C CLI (both benches): `bench [--json] [iterations] [repeats]` —
`--json` may appear anywhere; defaults are `fc_bench` 20x1 and
`fc_bench_simd` 5x1. Every op gets 1 untimed warmup per run; with
`repeats > 1` the whole op set runs that many times and the reported
`us_per_op` is the median across repeats. Human (default) output keeps
the historical line shapes, preceded by `#` environment headers.

Run each command **3 separate times** (3 process invocations), saving
raw stdout to files, e.g. under `/tmp/fc-bench-final/`:

```sh
./build-bench/fc_bench            20 5 > fc_bench_h1.txt   # human, invocation 1..3
./build-bench/fc_bench_simd       5 5  > fc_bench_simd_h1.txt
./build-bench/fc_bench --json     20 5 > fc_bench_1.jsonl
./build-bench/fc_bench_simd --json 5 5 > fc_bench_simd_1.jsonl
```

Go and Rust benches are human-only (no `--json`, no repeats; built-in
warmup 1). Build once, run the binary 3 times:

```sh
go build -o /tmp/fc_bench_go benchmarks/go/main.go
/tmp/fc_bench_go 5

rustc -O benchmarks/rust/bench.rs -o /tmp/fc_bench_rs
/tmp/fc_bench_rs 5
```

## 4. JSON schema (C benches, `--json`)

JSON Lines: one object per line, no enclosing array.

Line 1 (meta):

```json
{"type":"meta","program":"fc_bench_simd","compiler":"11.4.0","cpu":"...","git":"...","best_backend":"avx2","iterations":5,"repeats":5,"warmup":1}
```

One object per op (per phase for `fc_bench_simd`):

```json
{"op":"grayscale","backend":"scalar","iterations":5,"us_per_op":2729.257,"checksum":14595080162271483201,"fnv":4865026720757161067,"note":"effective=scalar"}
```

| field | meaning |
| --- | --- |
| `op` | operation name (same names as human lines) |
| `backend` | `fc_bench`: effective SIMD backend name (never forced). `fc_bench_simd`: forced label, `scalar` or `auto` |
| `iterations` | timed iterations per run |
| `us_per_op` | median us/op across repeats (the single run when repeats=1) |
| `checksum` | sum over one run's iterations of the per-iteration output FNV-1a64 (`crc32_1mib`: the `fc_crc32` value). Comparable across backend and repeats at equal iterations |
| `fnv` | FNV-1a64 of one output (last timed iteration). Always present in JSON; human mode prints it only for the three cross-language ops |
| `note` | effective backend, plus `median of N repeats` when repeats > 1 |

Example values above are illustrative (from the wave-2 output shape),
not measurements of the current code.

Determinism: all inputs are closed-form (512x512 gradient
`(x*255/511, y*255/511, (x+y)*255/1022)`, RGBA alpha = red channel,
CRC buffer `(i*31+(i>>8))&0xFF`, encodings of the gradient made once at
setup). No `rand()`, no time-based data, no pointer-derived checksums.
Checksums cover `data_size` including stride padding, which is zero
(`fc_image_create` callocs).

## 5. Recording results

Append a dated section to `benchmarks/RESULTS.md` — never overwrite
or edit earlier sections (wave-2 numbers/audit stay as history).
The new section contains:

1. Environment block (section 2) and the cache/flags excerpts.
2. The exact commands run, verbatim, and the raw-output filenames
   (include a `sha256sum` of each raw file if files are kept).
3. Per-op table: median `us_per_op` across the 3 invocations, with
   min-max range as the variance indicator (compute from the JSONL
   files at recording time; do not report a single invocation).
4. Checksum verdicts: scalar vs auto `checksum`/`fnv` equality per op
   in `fc_bench_simd`. Any mismatch is flagged as a finding, not
   silently dropped. (Wave 2 found `jpeg_decode` differed between
   backends, plausibly float FDCT summation order; if it still
   differs, say so and, if measured, give the pixel-difference
   magnitude.)
5. Cross-language rows (Go/Rust share `fnv` for `grayscale`,
   `box_blur_r2`, `resize_bilinear_512to128` only) with the wave-2
   caveats: different kernels/algorithm structure, not a pure
   language comparison.

## 6. Comparison methodology

- Scalar-vs-AUTO comparisons come from one `fc_bench_simd` binary in
  one invocation (both forced phases), never from separate builds.
- `fc_bench` never forces a backend; it measures the effective
  (best-detected) path end-to-end. Do not present it as scalar data.
- Ratios are scalar/auto per op from medians; ops whose ranges
  overlap heavily are reported as "no reliable gain measured", not as
  precise slowdowns.
- Wave-2 numbers are a different (pre-fix, mixed -O0/manual) build:
  comparisons against them are labelled historical, and the audit
  findings (per-call thread pools, CRC dispatch, Sobel zeroupper)
  frame what should have changed.

FFmpeg comparisons are a **future, separate step** (not part of the
C/Go/Rust pass): once the C decode numbers exist, compare PNG/JPEG
decode against the installed `ffmpeg` on identical input files, e.g.
using its benchmark mode (`ffmpeg -bench`, verify the flag on the
installed version with `ffmpeg -h full`) with a null muxer, in its
own dated RESULTS.md section with the same append-only rules.

## 7. Rules

- No cherry-picked runs: decide iterations/repeats/invocations in
  advance (section 3), keep every invocation's raw output, report
  medians with variance (min-max), and note any discarded run and why.
- Same machine, same binary, same build flags for every number in a
  section. A rebuild invalidates earlier invocations in that section.
- Release build, sanitizers off, machine idle and on AC power.
- Record environment and exact commands with the numbers; a table
  without them is not a result.
- Append-only: new dated sections in `benchmarks/RESULTS.md`; never
  rewrite history there.
