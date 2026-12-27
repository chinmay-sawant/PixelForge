# Fuzz campaign, wave 6 (90 second full-instrument runs)

Date: 2026-12-28. Compiler: clang 18.1.8. Targets: `fc_fuzz_decoders`,
`fc_fuzz_audio`, `fc_fuzz_video` from `fuzz/fuzz_decoders.c`,
`fuzz/fuzz_audio.c`, and `fuzz/fuzz_video.c`.

Result in one line. All three targets ran the full 90 seconds, exited 0,
and produced no crash, leak, OOM, or timeout artifact. No code fix items
came out of this campaign.

## Build method

The CMake fuzz build does not instrument the library. In
`CMakeLists.txt:283` to `CMakeLists.txt:284` only the fuzz target gets
`-fsanitize=fuzzer,address`. The `framecore` library (`CMakeLists.txt:155`)
gets sanitizer flags only through `FC_SANITIZERS` (`CMakeLists.txt:159`),
and `.github/workflows/fuzz.yml:43` to `.github/workflows/fuzz.yml:49`
does not set that option. So in CI today, and in a plain
`-DFC_BUILD_FUZZ=ON` build, libFuzzer gets coverage counters and ASan
checks from the harness file only. Library edges give no coverage
feedback and UBSan does not run inside library code at all.

For this campaign I built every library source with the sanitizers
instead. Script used, at `/tmp/fuzzcamp/build.sh`:

```sh
find src -name '*.c' | sort > /tmp/fuzzcamp/sources.txt   # 100 files
# per file, in parallel with xargs -P "$(nproc)":
#   *_avx2.c    -> -mavx2
#   *_avx512.c  -> -mavx512f -mavx512bw
#   *_ssse3.c   -> -mssse3
#   *_sse2.c    -> no flag (baseline on x86_64, as in CMakeLists.txt:192)
#   everything else -> no extra flag (matches CMakeLists.txt:175)
clang -std=c17 -g -O1 -fno-omit-frame-pointer -Iinclude \
  -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
  $per_file_flags -c "$src" -o "$obj"

# then per target, harness object linked against all 100 library objects:
clang -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
  /tmp/fuzzcamp/fuzzobj/fuzz_${t}.o /tmp/fuzzcamp/obj/*.o \
  -lm -pthread -o /tmp/fuzzcamp/build/fc_fuzz_${t}   # t = decoders|audio|video
```

Facts about this build. It compiled 100 sources under `src/` into 100
objects, shared by all three binaries. The full build took 13.5 seconds
wall. No `FC_GPU_ENABLED` define, matching the default CMake build.
Platform files for other systems (`*_neon.c`, `fc_thread_win.c`, GPU
backends) compiled as they do under CMake, through their own guards.
The logs prove the library is instrumented this time. libFuzzer loaded
18,965 inline 8-bit counters for decoders, 18,966 for audio, and 18,980
for video (`/tmp/fuzzcamp/decoders.log:3`, `audio.log:3`, `video.log:3`).
The small differences between targets are the three different harness
files. A harness-only build has nowhere near that many counters.

The harnesses guard empty input before calling decoders.
`LLVMFuzzerTestOneInput` returns at once on size 0 in all three files
(`fuzz/fuzz_decoders.c:102`, `fuzz/fuzz_audio.c:134`,
`fuzz/fuzz_video.c:149`). Audio also rejects a NULL buffer with nonzero
length (`fuzz/fuzz_audio.c:21`), and video does the same
(`fuzz/fuzz_video.c:23`).

## Campaign method

Corpus copies, one per target, seeded from the checked-in seeds:

```sh
cp -r fuzz/corpus/. /tmp/fuzzcamp/<target>/corpus/   # 37 files each
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  timeout 110 /tmp/fuzzcamp/build/fc_fuzz_<target> /tmp/fuzzcamp/<target>/corpus \
  -max_total_time=90 -print_final_stats=1 \
  -artifact_prefix=/tmp/fuzzcamp/<target>-
```

Each target ran once, sequentially. Wall time per run was 91.1 seconds
(90 seconds of fuzzing plus startup and stat printing). The `timeout 110`
wrapper never fired. Total locked time for build plus campaigns was
about 287 seconds, under the 12 minute limit. Logs are in
`/tmp/fuzzcamp/decoders.log`, `audio.log`, and `video.log`. The checked
in seeds in `fuzz/corpus/` were not modified.

## Results per target

Stats below are the libFuzzer final stats printed with
`-print_final_stats=1`. "Corpus files" is the count I measured on disk
before and after each run. libFuzzer's `new_units_added` stat and the
on-disk file delta are different counters, so both are listed.

| Target | Runs | Wall | Avg exec/s | libFuzzer new units added | Corpus files before -> after | Peak RSS | Crashes/leaks |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| decoders | 2,056,433 | 91 s | 22,598 | 2,874 | 37 -> 516 (+479) | 207 MB | 0 |
| audio | 11,128 | 91 s | 122 | 501 | 37 -> 414 (+377) | 385 MB | 0 |
| video | 56,985 | 91 s | 626 | 996 | 37 -> 726 (+689) | 439 MB | 0 |

Exact stat lines:

```text
decoders: Done 2056433 runs in 91 second(s)
  stat::number_of_executed_units: 2056433
  stat::average_exec_per_sec:     22598
  stat::new_units_added:          2874
  stat::slowest_unit_time_sec:    0
  stat::peak_rss_mb:              207
audio:    Done 11128 runs in 91 second(s)
  stat::number_of_executed_units: 11128
  stat::average_exec_per_sec:     122
  stat::new_units_added:          501
  stat::slowest_unit_time_sec:    0
  stat::peak_rss_mb:              385
video:    Done 56985 runs in 91 second(s)
  stat::number_of_executed_units: 56985
  stat::average_exec_per_sec:     626
  stat::new_units_added:          996
  stat::slowest_unit_time_sec:    0
  stat::peak_rss_mb:              439
```

Seed values from the logs, for reruns: decoders 3053035733, audio
3144127145, video 3235267124. All three exit codes were 0.
`stat::slowest_unit_time_sec` printed 0 for every target, so no single
input approached a per-input timeout.

The exec rates differ by target because the harnesses do different
amounts of work per input. `fuzz_decoders` calls four image decoders and
most mutated inputs die at a magic check (`fuzz/fuzz_decoders.c:16`).
`fuzz_audio` calls four decoders plus eight probes per input
(`fuzz/fuzz_audio.c:25` to `fuzz/fuzz_audio.c:61`), and inputs that pass
a magic check decode for real. `fuzz_video` probes the container, then
attempts frame extraction and a thumbnail on the first video stream
(`fuzz/fuzz_video.c:28` to `fuzz/fuzz_video.c:74`). At 122 exec/s the
audio target is the throughput limit in this set.

## Triage

No artifacts to triage. I checked `/tmp/fuzzcamp/` for crash, leak, OOM,
and timeout artifact files (`<target>-crash-*`, `<target>-leak-*`,
`<target>-oom-*`, `<target>-timeout-*`) and found none. A search of all
three logs for `ERROR`, `AddressSanitizer`, `LeakSanitizer`,
`runtime error`, and `SUMMARY` found no sanitizer reports. All three
runs ended with exit code 0 under `ASAN_OPTIONS=detect_leaks=1` and
`UBSAN_OPTIONS=halt_on_error=1`, as specified for this campaign. CI adds
`print_stacktrace=1` on top of the same setting
(`.github/workflows/fuzz.yml:38`). With leak detection on, exit 0 also
means libFuzzer's own exit reported no leaks.

Classification, then, is clean across the board. No crash reproducer to
minimize, no leak stack to chase, and no `file:line` entries for the
fix list. An empty result after 90 seconds is evidence about this
build and these seeds only. It is not a proof that the parsers are
safe, and the coverage counters above are the reason to keep the
targets in CI rather than retire them.

## Comparison with earlier short runs

Earlier runs this project used were short smoke runs, 10 to 31 seconds
per target, and they used the CMake build. Two things differ here, and
the second matters more than the first.

First, duration. 90 seconds per target is roughly 3 to 9 times those
smoke runs, and 273 seconds of total fuzzing against their combined
tens of seconds. Audio still only reached 11,128 executions in that
time, which says more about per-input cost than about run length.

Second, instrumentation. The smoke runs fuzzed with a library that had
no coverage counters and no UBSan. Mutations were guided by harness
edges only, and undefined behavior inside library code could not be
reported. Exec rates from those runs are not comparable to the rates
above, because the guided search walks different inputs. This campaign
is a coverage-guided pass over library code for these three targets,
which the CMake build cannot do. It found nothing in 90 seconds per
target.

New corpus units were still being added at the 90 second cutoff for
audio (501) and video (996). I did not record final coverage numbers in
this doc, only the initial counter counts, so I cannot claim coverage
had plateaued. It probably had not, especially for audio.

## Recommended CI duration changes

`.github/workflows/fuzz.yml` currently gives each target 600 seconds
(`-max_total_time=600`, lines 72 to 127), inside a 90 minute job with a
15 minute timeout per step. Recommendations, in order.

1. Fix the instrumentation first, then worry about duration. Apply
   `-fsanitize=fuzzer,address,undefined` to the `framecore` target when
   `FC_BUILD_FUZZ` is on, or build the library objects with those flags
   in the fuzz job. Until that lands, the nightly 600 second runs are
   mostly blind. This is the change that makes CI match this campaign.

2. Keep 600 seconds per target. A clean 90 second run is 1/6.7 of the
   nightly budget, and audio reaches only about 11,000 executions in
   90 seconds at 122 exec/s. In 600 seconds it gets roughly 73,000.
   Cutting each nightly run from 600 to 120 seconds would save about
   24 minutes a night and give up most of that exploration. There is
   no evidence in this campaign that 600 seconds is wasted time.

3. Stop throwing the grown corpus away. CI copies the 37 seed files
   into a fresh directory each run (`.github/workflows/fuzz.yml:61`)
   and uploads the corpus only on failure. Every night starts over from
   the same 37 seeds. Periodically merge a grown corpus back into
   `fuzz/corpus/` after a size check. The three corpora from this
   campaign are candidates: 516 files (decoders), 414 (audio), and 726
   (video) under `/tmp/fuzzcamp/<target>/corpus/`. They are noisy fuzz
   output, not curated seeds, so merge and minimize before committing.

4. Optional. If a longer run is wanted, spend it on audio and video,
   the slow targets, as a weekly manual run of 1,800 seconds. Keep the
   nightly job at 600 seconds per target. Decoders at 22,598 exec/s do
   not need the extra time.

## Verification

- Campaign actually ran. Final stats are quoted above from
  `/tmp/fuzzcamp/decoders.log:3018`, `audio.log:577`, and
  `video.log:1143`, each ending in exit code 0 after 91 seconds.
- Artifacts listed. None exist. The `/tmp/fuzzcamp/` listing after the
  runs contains the three logs, `summary.txt`, the build directory,
  and the three grown corpus directories. No `crash-`, `leak-`, `oom-`,
  or `timeout-` files were present.
- Locked time. Build 13.5 seconds plus campaign 273.4 seconds, about
  287 seconds total, under the 12 minute limit. Each fuzz run stayed
  within its 90 second budget plus startup.
- Checked in seeds unchanged. Campaigns ran against copies under
  `/tmp/fuzzcamp/`, not against `fuzz/corpus/`.
