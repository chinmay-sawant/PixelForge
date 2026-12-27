# Thread scaling (`fc_parallel_for` pools + `fc_image_box_blur`)

Measured 2026-12-28 with `benchmarks/bench_threads.c` (Release build,
`-O2`, median of 3 timed runs after 1 warmup per mode). Primary numbers
are the human-mode invocation; a second `--json` invocation in the same
locked session is reported alongside because run-to-run variance was
large (see Caveats). Raw outputs: `/tmp/fc-w4-s13/human.txt`,
`/tmp/fc-w4-s13/out.jsonl`.

## What was measured, and why two workloads

Public image ops take no pool parameter: they call
`fc_parallel_for(NULL, ...)` internally (shared default pool,
hardware-concurrency workers) and only parallelise when
`height >= 32` (`FC_FILTER_PARALLEL_MIN_ROWS` in
`src/filter/fc_filter.c`). Worker count therefore cannot be swept
through the public API, so the scaling curve comes from a synthetic
workload driven through `fc_parallel_for` with explicit pools, and the
public op is measured only as an end-to-end sanity check.

- **A (primary scaling curve)** — `synthetic_blur_*`: 7-tap blur-lite
  over a 1024x1024 float buffer (horizontal 7-tap on the row blended
  with a vertical 3-tap; reads src rows `y-1/y/y+1`, writes dst row
  `y`; src is never written, so every output row depends only on src).
  Run via `fc_parallel_for(pool, 1024, grain=8)` with pools from
  `fc_tpool_create(N)`, N in {1,2,4,8}, created once and reused across
  warmup + timed runs (pool creation excluded), plus a direct serial
  loop and one `fc_parallel_for(NULL, ...)` shared-default-pool mode.
- **B (sanity only)** — `fc_image_box_blur(radius=4)` on a 1024x1024
  RGB24 image via the default pool, vs the same op on a 4096x24 image
  (height 24 < 32, so its row passes are serial), the latter scaled by
  the pixel ratio (1024*1024)/(4096*24) = 10.6667 to a whole-image
  serial estimate.

Timing follows `docs/BENCHMARKING.md`: 1 untimed warmup per mode, then
3 timed runs, median us/op reported. Timed regions cover the
kernel/op call only; FNV checksum and (for B) output destroy are
outside. Correctness: the synthetic FNV-1a64 over dst was
`5847357830159240092` in **every** A mode in both invocations
(serial/1/2/4/8/default, `synthetic_checksum_equal=1`) — disjoint
ranges with fixed per-pixel arithmetic order, as expected.

## Results — A: synthetic blur-lite (primary curve)

Human invocation (primary):

| workers | us/op | speedup vs serial | efficiency (speedup/workers) |
| --- | ---: | ---: | ---: |
| 0 (serial) | 3710.923 | 1.000 | — |
| 1 | 4283.748 | 0.866 | 86.6% |
| 2 | 1601.298 | 2.317 | 115.9% |
| 4 | 831.800 | 4.461 | 111.5% |
| 8 | 824.574 | 4.500 | 56.3% |
| 24 (default pool) | 2916.642 | 1.272 | 5.3% |

JSON invocation (validation run, same session):

| workers | us/op | speedup vs serial | efficiency |
| --- | ---: | ---: | ---: |
| 0 (serial) | 3878.724 | 1.000 | — |
| 1 | 4515.593 | 0.859 | 85.9% |
| 2 | 1789.550 | 2.167 | 108.4% |
| 4 | 1136.658 | 3.412 | 85.3% |
| 8 | 658.736 | 5.888 | 73.6% |
| 24 (default pool) | 1248.481 | 3.107 | 12.9% |

Reading:

- **2 workers: ~2.2–2.3x; 4 workers: ~3.4–4.5x; 8 workers: ~4.5–5.9x.**
  Efficiency is consistent at 1 worker (0.86x: pure dispatch overhead,
  no parallelism) and degrades by 8 workers (56–74%).
- Efficiency above 100% at 2 workers (both runs) is not free lunch:
  the likely contributors are aggregate-cache effects (splitting the
  8 MiB src+dst across cores) and, on this hybrid CPU under WSL2,
  which physical core type the serial baseline happened to land on vs
  the pool workers. Treat >100% as "baseline placement/cache artefact",
  not superlinear compute.
- The **24-worker default pool is the worst mode in both runs**
  (1.27x / 3.11x, 5–13% efficiency): 128 grain-8 chunks over 24
  workers means wake/dispatch/sync overhead per `fc_parallel_for`
  call is comparable to the work itself, and most workers here are
  efficiency cores. It is still faster than serial, and (importantly)
  the pool itself is created once and reused — see Caveats.
- The 4→8 step is noisy (flat in run 1, +73% in run 2). Do not quote a
  precise 8-worker speedup from this data; quote the 4.5–5.9x range.

## Results — B: `fc_image_box_blur` sanity check

| mode | us/op | speedup vs scaled serial |
| --- | ---: | ---: |
| 1024x1024 default pool (human / json) | 27753.202 / 26492.541 | 0.835 / 0.842 |
| 4096x24 serial, scaled x10.6667 (human / json) | 23166.272 / 22295.680 | 1.000 (reference) |

(raw wide-image medians: 2171.8 us human, 2090.2 us json.)

Honest verdict: **the default-pool square blur did not beat the
scaled serial estimate (0.84x) in either run.** That is consistent
with the code structure rather than a pool bug: per channel, only the
extract / horizontal / write-back row passes parallelise; the
vertical box pass is a single whole-plane kernel call, and each pass
is a separate `fc_parallel_for(NULL, ...)` dispatch to the 24-worker
default pool (the same oversubscription seen in A). Plus the caveat
below: the scaled serial reference is itself approximate. B therefore
says "check the op's parallel structure (serial vertical pass +
24-way dispatch on 1024 rows) before expecting gains", not "threads
make box blur slower" in general.

## Caveats

- **Variance is high on this host.** The two invocations differ by up
  to ~30% on explicit-pool modes and ~2.3x on the default-pool mode.
  Medians of 3 within one process do not tame host-level scheduling
  noise here (WSL2 VM, hybrid P/E cores presented as 24 vCPUs,
  possible co-tenant load from parallel build agents — bench runs
  were flock-serialised against other *builds*, not against all CPU
  activity). Report ranges, not single numbers, from this data.
- The synthetic kernel at 1024x1024 floats is 4 MiB per buffer
  (8 MiB src+dst): cache-resident-ish, so this measures
  pool/dispatch scaling and compute throughput more than DRAM
  bandwidth; a larger, memory-bound workload would scale worse.
- Pool creation is excluded for the explicit-pool modes (pools created
  once, reused). That matches the production path:
  `fc_parallel_for(NULL, ...)` uses the shared default pool, created
  lazily once — not recreated per call (the wave-2 per-call creation
  overhead). The default-pool rows above reflect that shared pool,
  including its 24-worker oversubscription cost at this size.
- B's serial reference scales a 4096x24 image by pixel count. Equal
  pixel count is not equal cost: row width (4096 vs 1024) changes
  cache/scratch behaviour, plane scratch depends on width, and the
  vertical pass is serial whole-plane in both shapes. Treat B as a
  sanity check only.
- One host class, one session, median-of-3 per mode. Absolute numbers
  are host/flag-specific; the portable findings are the shape
  (1-worker overhead, good scaling to ~4, plateau/oversubscription
  beyond, default-pool-at-hardware-count is too wide for 1024 rows).

## Host

- `Chinmay`, Linux 6.6.87.2-microsoft-standard-WSL2 (x86_64) — WSL2 VM
- CPU: 13th Gen Intel Core i7-13700HX (hybrid; `nproc` = 24,
  `fc_thread_hardware_concurrency()` = 24). Only up to 8 explicit
  workers were tested (task scope); the default pool uses all 24.
- RAM: MemTotal 7985296 kB (as reported inside the VM)
- Compiler: gcc (Ubuntu 11.4.0-1ubuntu1~22.04.2) 11.4.0, `__VERSION__` = 11.4.0
- Build: CMake Release, sanitizers OFF, tests/tools/benchmarks targets
  OFF (only the `framecore` library target, `-j2`), bench binary
  compiled manually as `gcc -O2 -std=c11` (see Rerun). The library
  build initially raced a concurrent edit to `src/memory/fc_arena.c`
  by another agent and was rebuilt incrementally; numbers above are
  from the successful build.
- Git: n/a (workspace is not a git checkout; bench prints
  `unknown (no -DFC_GIT_HASH)`).

## Rerun

```sh
flock /tmp/framecore-wave4.lock -c '
  cmake -S . -B /tmp/fc-w4-s13 -DCMAKE_BUILD_TYPE=Release \
    -DFC_BUILD_TESTS=OFF -DFC_BUILD_TOOLS=OFF -DFC_BUILD_BENCHMARKS=OFF \
    -DFC_SANITIZERS= -DFC_WERROR=OFF
  cmake --build /tmp/fc-w4-s13 --target framecore -j2
  gcc -O2 -std=c11 -Wall -Wextra -Iinclude benchmarks/bench_threads.c \
    /tmp/fc-w4-s13/libframecore.a -o /tmp/fc-w4-s13/bench_threads \
    -lm -lpthread -ldl
  /tmp/fc-w4-s13/bench_threads 3
  /tmp/fc-w4-s13/bench_threads --json 3
'
```

(The `flock` wrapper is the wave-wide serialisation rule for builds
and bench runs; drop it or adjust `-j` for a standalone rerun.)
