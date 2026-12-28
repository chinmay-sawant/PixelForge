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

## Wave 7 (180 second runs, corpus growth)

Date: 2026-12-28. Compiler: clang 18.1.8. Same three targets as wave 6.

Result in one line. All three targets ran the full 180 seconds, exited 0,
and produced no crash, leak, OOM, or timeout artifact. No code fix items
came out of this campaign. A selection of 150 grown corpus units (50 per
target, 32,575 bytes total) was copied back into `fuzz/corpus/`.

### Build method delta

Same manual full-instrument method as wave 6, script at
`/tmp/fuzzcamp2/build.sh`. Every `src/**/*.c` file compiled with
`-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all`, with the
per-file SIMD flags from wave 6 (`_avx2.c` gets `-mavx2`, `_avx512.c`
gets `-mavx512f -mavx512bw`, `_ssse3.c` gets `-mssse3`). Three changes
from the wave 6 build.

1. The tree now has 101 sources under `src/`, up from 100 in wave 6. The
   build compiled all 101, so code added since wave 6, including the
   h264 changes reachable through the video target, is in these binaries.
2. Compilation ran with `xargs -P2` instead of `-P "$(nproc)"`. Locked
   build budget for this wave was `-j2` equivalent. Wall time was
   20.9 seconds.
3. Each run was timed with `/usr/bin/time -v` around a `timeout 200`
   wrapper, so peak resident set size is in the logs next to libFuzzer's
   own `stat::peak_rss_mb`.

Counter counts prove the library is instrumented and larger than in
wave 6: 20,439 inline counters for decoders, 20,440 for audio, and
20,454 for video (`/tmp/fuzzcamp2/decoders.log:3`, `audio.log:3`,
`video.log:3`), against 18,965, 18,966, and 18,980 in wave 6. The CI
instrumentation caveat from wave 6 still stands. The CMake fuzz build
still instruments only the harness file, and `.github/workflows/fuzz.yml`
still does not set `FC_SANITIZERS`, so nightly CI runs remain blind to
library coverage and library UBSan until that lands.

### Campaign method

Corpus copies, one per target, seeded from the checked-in seeds before
any wave 7 additions (37 entries each, README included):

```sh
cp -r fuzz/corpus/. /tmp/fuzzcamp2/<target>/corpus/
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  timeout 200 /tmp/fuzzcamp2/build/fc_fuzz_<target> /tmp/fuzzcamp2/<target>/corpus \
  -max_total_time=180 -print_final_stats=1 \
  -artifact_prefix=/tmp/fuzzcamp2/<target>-
```

Each target ran once, sequentially. Locked budget for this wave was
9 minutes of fuzzing (3 targets at 180 seconds each, 540 seconds), plus
the 21 second build, for about 564 seconds total locked time. Other
agents queue behind a locked campaign. That is expected. Logs are in
`/tmp/fuzzcamp2/decoders.log`, `audio.log`, and `video.log`.

### Results per target

| Target | Runs | Avg exec/s | libFuzzer new units added | Corpus files before -> after | Peak RSS | Crashes/leaks |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| decoders | 5,476,295 | 30,255 | 3,824 | 37 -> 645 (+608) | 373 MB | 0 |
| audio | 19,485 | 107 | 672 | 37 -> 480 (+443) | 388 MB | 0 |
| video | 133,275 | 736 | 1,202 | 37 -> 837 (+800) | 453 MB | 0 |

Exact stat lines are at `/tmp/fuzzcamp2/decoders.log:4021` to `:4026`,
`audio.log:756` to `:761`, and `video.log:1357` to `:1362`. Seed values
for reruns: decoders 719025490, audio 902654667, video 1086614687
(each log line 2). All three exit codes were 0.
`stat::slowest_unit_time_sec` printed 0 for every target.

The video target reaches the h264 decoder through container probing,
frame extraction, and thumbnail extraction (`fuzz/fuzz_video.c:28`,
`:61`, `:72`), so the h264 changes since wave 6 got coverage here. The
audio target is still the throughput limit at 107 exec/s. In 180 seconds
it managed 19,485 runs, against 5.48 million for decoders. A clean
180 second run is not a reason to cut the 600 second nightly budget in
`.github/workflows/fuzz.yml`. At this rate audio gets roughly 64,000
runs in 600 seconds, and new units were still being added at the cutoff
for all three targets (3,824, 672, and 1,202).

### Triage

No artifacts to triage. No `crash-`, `leak-`, `oom-`, or `timeout-`
files exist under `/tmp/fuzzcamp2/`. A search of all three logs for
`ERROR`, `AddressSanitizer`, `LeakSanitizer`, `runtime error`, and
`SUMMARY` found no sanitizer reports. All three runs ended with exit
code 0 under `ASAN_OPTIONS=detect_leaks=1` and
`UBSAN_OPTIONS=halt_on_error=1`. No crash reproducer, no leak stack,
and no `file:line` entries for a fix list. This is evidence about this
build, these seeds, and 180 seconds per target. It is not a proof that
the parsers are safe.

### Corpus growth copied back

From each grown corpus in `/tmp/fuzzcamp2/<target>/corpus/`, the 50
smallest new units were copied into `fuzz/corpus/`, deduped by sha256
against the existing seeds and against each other across targets. No
candidate in the smallest-50 walk was a duplicate, so no replacements
were needed. Names keep the libFuzzer hash filename with a prefix by
target: `img_` for decoders, `aud_` for audio, `vid_` for video. For
example, `fuzz/corpus/img_ae4f281df5a5d0ff3cad6371f76d5c29b6d953ec`.

| Prefix | Target | Files added | Bytes added |
| --- | --- | ---: | ---: |
| `img_` | decoders | 50 | 215 |
| `aud_` | audio | 50 | 3,366 |
| `vid_` | video | 50 | 28,994 |
| total | | 150 | 32,575 |

Every added file is under 256 KB. The largest is 938 bytes. Total added
size is 32,575 bytes, well under the 2 MB cap for this wave. The full
grown corpora stay in `/tmp/fuzzcamp2/<target>/corpus/` (608, 443, and
800 new files, 125,904, 1,337,347, and 2,372,999 bytes of new units) for
anyone who wants a larger merge later. `fuzz/corpus/` now has 187
entries: the original 37 plus the 150 additions.

`fuzz/corpus/README.md` was not edited in this wave. Its seed list and
its size statement now describe only the original seeds, so the list is
partial. That is a follow-up for the integration pass that updates docs.

### Recommendation for CI corpus handling

`.github/workflows/fuzz.yml` still discards the grown corpus on success.
It copies the seeds into an ephemeral `fuzz-work/<target>/corpus/`
directory (lines 61 to 66) and uploads the corpus only on failure
(lines 80 to 127). Every nightly run starts from the same seeds. The
600 second per target budget in CI is fine and should stay. The missing
piece is corpus retention. Follow-up for the CI owner, not done here.

1. Upload the grown corpus as an artifact on success as well as on
   failure, so a grown corpus is available to merge.
2. Merge on a schedule, not every night by hand. Dedupe by sha256, cap
   file size (256 KB per file worked here, and libFuzzer's default
   `-max_len` kept every unit at or under 9,548 bytes), and cap total
   added size. The selection in this wave (smallest 50 per target,
   32,575 bytes) is a safe template.
3. Keep the library instrumentation fix from wave 6 at the top of the
   list. Corpus growth without library coverage feedback is much less
   valuable, and UBSan still does not run inside library code in CI.

### Verification

- Campaign actually ran. Final stats are quoted above from
  `/tmp/fuzzcamp2/decoders.log:4021`, `audio.log:756`, and
  `video.log:1357`, each ending in exit code 0 after 181 seconds of
  fuzzing (`-max_total_time=180` plus startup and stat printing).
- Artifacts listed. None exist. The `/tmp/fuzzcamp2/` listing contains
  the three logs, `build.log`, `build.sh`, `sources.txt`, the build
  directory, and the three grown corpus directories. No `crash-`,
  `leak-`, `oom-`, or `timeout-` files were present.
- Locked time. Build 20.9 seconds plus three campaigns at about 181
  seconds wall each, about 564 seconds total. Fuzzing budget was
  540 seconds (3 times 180), as specified. Builds used `-P2`.
- Checked in seeds unchanged. Campaigns ran against copies under
  `/tmp/fuzzcamp2/`. A sha256 taken of all 37 pre-existing entries in
  `fuzz/corpus/` before the campaigns matches the same 37 entries after
  the corpus copy-back, and `git status` on `fuzz/corpus/` shows only
  the 150 new `img_`, `aud_`, and `vid_` files as additions.
- Added corpus verified on disk. 150 files exist with the prefixes
  above, 32,575 bytes in total, largest file 938 bytes, none at or
  over 256 KB.

## Wave 8 (60 second regression runs on security-fix PoC inputs)

Date: 2026-12-28. Compiler: clang 18.1.8. Same three targets as waves 6
and 7. This wave reruns the targets with PoC inputs for the wave-8
security fixes (`docs/SECURITY_FIX_TODO.md` rows 1, 2, 4, 5, 9, 10, 12,
and 22) added as a second corpus directory.

Result in one line. All three targets ran the full 60 seconds, exited
0, and produced no crash, leak, OOM, or timeout artifact. No new fix
items came out of this wave. Two limits on that statement are in the
triage section below. The video harness is container-first, so the raw
Annex B h264 PoCs mostly stop at the container probe, and the
`fc_image_resize` malloc-failure PoC for row 3 is not a harness input
at all.

### Build method delta

Same manual full-instrument method as waves 6 and 7, script at
`/tmp/fc-w8-fuzz/build.sh`, runner at `/tmp/fc-w8-fuzz/run.sh`. Every
`src/**/*.c` file compiled with
`-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all` and
the per-file SIMD flags from wave 6, parallelised with `xargs -P2`.
The tree still has 101 sources under `src/`. Build wall time was
14 seconds for 101 objects, and all three libFuzzer binaries were
linked from the shared objects.

Counter counts are up from wave 7, which fits the fix-wave edits
landing since then: 24,681 inline counters for decoders, 24,682 for
audio, and 24,696 for video (`/tmp/fc-w8-fuzz/decoders.log:3`,
`audio.log:3`, `video.log:3`), against 20,439, 20,440, and 20,454 in
wave 7. The CI instrumentation caveat from waves 6 and 7 is unchanged
and was not rechecked this wave. Nothing in this wave touches CI.

### PoC inputs used

At the first poll, `/tmp` held no fix-agent PoC files for rows 1, 2,
4, 5, 9, or 10. It held agent 2's resize PoC under
`/tmp/fc-w8-2-poc/` (a standalone `fc_image_resize` test under
malloc-failure injection, not a file any fuzz target consumes, so it
was not collected). While this wave generated its own inputs, agent
1's h264 PoCs appeared at `/tmp/fc-w8-1-poc-*.h264` and were copied
in. Agents 3, 4, and 8 had produced no PoC files in `/tmp` by build
time, so the png, jpeg, and mp3 regression inputs here are this
wave's own. Generator script: `/tmp/fc-w8-gen-poc.py`. The ffmpeg
h264 streams were generated under a separate short `flock` call
before the python step.

The PoC directory `/tmp/fc-w8-poc/` holds 49 files, 238,074 bytes of
file content, passed to every target as a second corpus directory.
Group by group:

- Agent 1's h264 files, collected from `/tmp/fc-w8-1-poc-*.h264`.
  These include the crop-overflow input (`fc-w8-1-poc-crop.h264`,
  whose before-fix log at `/tmp/fc-w8-1-poc-crop-before.log` shows
  the signed overflow at `src/video/fc_h264_p.c:742`), a second-slice
  input (`fc-w8-1-poc-p-bad.h264`), and bit-depth and fps wrap inputs.
- h264 fixtures extracted from `tests/test_h264_p.c` (`kStateIau`,
  `kStateP1au`, `kStateP2au`, `kIpAu`, `kCabacP`), concatenated as
  Annex B streams, plus byte flips in the first P slice header (the
  slice NAL starts at offset 2667 in `h264_state_seq.h264`, header
  byte `0x41`; flips at header offsets 0, 1, 2, 4, 8, and 12), flips
  in the SPS region, and truncations inside P access units.
- ffmpeg 64x48 libx264 streams, baseline CAVLC and high-profile
  CABAC, no B frames, as mp4 and raw h264, plus truncation and
  byte-flip variants of each.
- PNG: a 1x1 RGB image whose IDAT zlib stream expands to 5 MiB of
  zeros (5,173 bytes on disk), and a 16384x16384 IHDR with a tiny
  IDAT.
- JPEG: an ffmpeg 16x16 jpeg with SOF0 dimensions patched to
  16384x16384, 65535x65535, and 16384x8192. The unpatched base file
  is in the directory too.
- MP3: `fuzz/corpus/mp3_sine.mp3` concatenated 50 times (63,550
  bytes).
- MKV lace bomb, built to the `docs/SECURITY_REVIEW.md` recipe with
  element encoding copied from `tests/test_mkv.c`: 8192 fixed-laced
  SimpleBlocks, lace count 255, first size 0, so the file claims
  2,097,152 zero-size samples in 65,609 bytes. The generator from
  the original review (`/tmp/e10_gen.py`) no longer exists, hence
  the rebuild here.

Full listing with sizes, as found on disk after the runs:

```text
fc-w8-1-poc-bitdepth-huge.h264 21
fc-w8-1-poc-bitdepth-ok.h264 13
fc-w8-1-poc-bitdepth-overflow.h264 22
fc-w8-1-poc-crop.h264 31
fc-w8-1-poc-crop2.h264 22
fc-w8-1-poc-fps-ok.h264 23
fc-w8-1-poc-fps-wrap.h264 22
fc-w8-1-poc-i.h264 2667
fc-w8-1-poc-p-bad.h264 1389
fc-w8-1-poc-p-valid.h264 1381
fc-w8-1-poc-poison.h264 13
fc-w8-1-poc-second.h264 8
fc-w8-1-poc-sps-ok.h264 12
h264_cabacp.h264 1313
h264_ff_baseline_cavlc.h264 2322
h264_ff_baseline_cavlc.mp4 3179
h264_ff_baseline_cavlc_flips.bin 3179
h264_ff_baseline_cavlc_trunc50.bin 1589
h264_ff_baseline_cavlc_trunc90.bin 2861
h264_ff_cabac.h264 2166
h264_ff_cabac.mp4 3027
h264_ff_cabac_flips.bin 2166
h264_ff_cabac_mp4_flips.bin 3027
h264_ff_cabac_mp4_trunc50.bin 1513
h264_ff_cabac_mp4_trunc90.bin 2724
h264_ff_cabac_trunc50.bin 1083
h264_ff_cabac_trunc90.bin 1949
h264_ipau.h264 4046
h264_ipau_trunc_p.h264 2717
h264_state_p1flip0.h264 5025
h264_state_p1flip1.h264 5025
h264_state_p1flip2.h264 5025
h264_state_p1flip3.h264 5025
h264_state_p1flip4.h264 5025
h264_state_p1flip5.h264 5025
h264_state_seq.h264 5025
h264_state_seq_trunc60.h264 3015
h264_state_seq_trunc_p1.h264 2867
h264_state_spsflip0.h264 5025
h264_state_spsflip1.h264 5025
h264_state_spsflip2.h264 5025
jpeg_base16.jpg 764
jpeg_sof_16384x16384.jpg 764
jpeg_sof_16384x8192.jpg 764
jpeg_sof_65535x65535.jpg 764
mkv_lace_bomb_8192x255.mkv 65609
mp3_concat50.mp3 63550
png_bomb_1x1_5mb.png 5173
png_huge_dims_tiny_idat.png 69
```

### Campaign method

One locked sequence (`/tmp/fc-w8-fuzz/run.sh` under
`flock /tmp/framecore-wave4.lock`): build, corpus copies, then the
three runs back to back.

```sh
cp -r fuzz/corpus/. /tmp/fc-w8-fuzz/<target>/corpus/   # 187 files each
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  timeout 200 /tmp/fc-w8-fuzz/build/fc_fuzz_<target> \
  /tmp/fc-w8-fuzz/<target>/corpus /tmp/fc-w8-poc \
  -max_total_time=60 -timeout=10 -print_final_stats=1 \
  -artifact_prefix=/tmp/fc-w8-fuzz/<target>-
```

Each log shows the merged seed corpus as 236 files (187 checked-in
plus 49 PoC), min 1 byte, max 65,609 bytes, 304,773 bytes total, and
libFuzzer took `-max_len` from the largest PoC file. Runs were timed
with `/usr/bin/time -v`. New units land in the first corpus
directory, so `/tmp/fc-w8-poc/` still holds exactly the 49 input
files after all three runs.

### Results per target

| Target | Runs | Avg exec/s | libFuzzer new units added | Corpus files before -> after | Peak RSS | Crashes/leaks |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| decoders | 1,124,856 | 18,440 | 2,568 | 187 -> 645 (+458) | 219 MB | 0 |
| audio | 3,390 | 55 | 234 | 187 -> 398 (+211) | 336 MB | 0 |
| video | 9,991 | 163 | 220 | 187 -> 375 (+188) | 386 MB | 0 |

Exact stat lines are at `/tmp/fc-w8-fuzz/decoders.log:2734` to
`:2739`, `audio.log:286` to `:291`, and `video.log:264` to `:269`.
Seed values for reruns: decoders 2553484594, audio 2614534932, video
2676164035 (each log line 2). All three exit codes were 0.
`stat::slowest_unit_time_sec` printed 0 for every target, and the
`-timeout=10` per-input limit never fired. Peak RSS from
`/usr/bin/time -v` agrees with the libFuzzer stats: 224,904 kB
(decoders), 346,752 kB (audio), 395,892 kB (video).

Exec rates are lower than wave 7 (30,255, 107, and 736 per second).
Part of that is in the seeds, not the code. This corpus gives the
mutator 65 KB inputs that decode for real: the mp3 stream is 50
concatenated copies, the lace file parses thousands of blocks, and
the png bomb inflates 5 MiB per surviving execution. Audio managed
3,390 runs in 60 seconds. That is a thin run by wave 7 standards,
and it is the cost of putting regression inputs this large in the
seed corpus.

Two observations from the first corpus pass matter more than the
rates. In the video log, RSS at `#238 INITED` is already 226 MB
against 33 MB for the seed corpus line. That is the lace bomb
hitting the sample cap during initial corpus execution. It stays
bounded and the run finishes, which is the regression behaving as
fixed on the memory side, with the residual from `docs/SECURITY_REVIEW2.md`
(cap is absolute, not input-proportional) still visible. In the
decoders log, RSS at `#237 INITED` is 42 MB. The png bomb and the
three max-dimension jpeg seeds ran in that pass and left no large
transient behind.

### Triage

No artifacts to triage. No `crash-`, `leak-`, `oom-`, or `timeout-`
files exist under `/tmp/fc-w8-fuzz/`. A search of all three logs for
`ERROR`, `AddressSanitizer`, `LeakSanitizer`, `runtime error`, and
`SUMMARY` found no sanitizer reports. All three runs ended with exit
code 0 under `ASAN_OPTIONS=detect_leaks=1` and
`UBSAN_OPTIONS=halt_on_error=1`, so these builds report no crash and
no leak on these seeds.

Verdicts by target:

- Decoders (rows 4, 5, 11). Clean. The 5 MiB inflate seed and the
  patched SOF dimension seeds execute without a large allocation or
  a sanitizer report. The tree at build time already had the
  expected-size check at `src/codec/fc_png.c:313` and the jpeg
  peak-memory ceiling at `src/codec/fc_jpeg.c:915`, so this run
  confirms the fixed code against the inputs. It does not by itself
  verify the rows. That is the integration pass, per
  `docs/SECURITY_FIX_TODO.md`.
- Audio (rows 9, 10). Clean, on a thin run. The 50-copy mp3 seed
  exercises the reservoir append path repeatedly per execution
  (`src/audio/fc_mp3.c:2258`), and the harness calls `fc_mp3_probe`
  on every input (`fuzz/fuzz_audio.c:54`), but at 55 exec/s in 60
  seconds this target saw far fewer inputs than waves 6 and 7.
- Video (rows 1, 2, 12, 22, lace residual). Clean, with a reach
  caveat. `fuzz_video` opens a container first
  (`fuzz/fuzz_video.c:30`), so the raw Annex B PoCs, including
  agent 1's crop and second-slice files, mostly die at the probe.
  The P-decoder reach in this run comes from the ffmpeg mp4 streams
  and their mutations, plus whatever the mutator crosses over into
  container form. The stateful decode path the test fixtures use
  (`fc_h264_decode_frame_with_ref`) has no fuzz target, and this
  wave does not add one.

No crash reproducer, no leak stack, and no `file:line` entries for
a fix list. As in waves 6 and 7, a clean run is evidence about this
build, these seeds, and 60 seconds per target. It is not a proof
that the parsers are safe.

### Recommendation

1. No new fix items. Integration can use the binaries and seeds
   here for its verification reruns before flipping rows in
   `docs/SECURITY_FIX_TODO.md`. The command form is one file per
   invocation, for example
   `/tmp/fc-w8-fuzz/build/fc_fuzz_video /tmp/fc-w8-poc/mkv_lace_bomb_8192x255.mkv`
   under the same `ASAN_OPTIONS` and `UBSAN_OPTIONS` settings.
2. Copy the small targeted PoCs into `fuzz/corpus/` during the
   integration pass. They live only in `/tmp/fc-w8-poc/` right now
   and `/tmp` does not survive. The cheap candidates are agent 1's
   thirteen h264 files, the two png files, and the three patched
   jpegs. Leave the three large seeds (lace bomb, mp3 concat, png
   bomb) out of the checked-in corpus. They cost exec rate on every
   run, and the generator at `/tmp/fc-w8-gen-poc.py` can rebuild
   them. That last point also argues for keeping the generator
   somewhere durable. It is in `/tmp` only.
3. The raw h264 reach gap is worth a follow-up, not a fix. If the
   stateful P-decoder path wants regression coverage, wrap the
   Annex B fixtures in mp4, the way the ffmpeg streams here do, or
   add a dedicated target. Neither was in scope for this wave.
4. The wave 7 CI recommendations stand as written. Library
   instrumentation first, 600 seconds per target kept, grown
   corpus retained instead of discarded. This wave changes nothing
   there.

### Verification

- Campaign actually ran. Final stats are quoted above from
  `/tmp/fc-w8-fuzz/decoders.log:2734`, `audio.log:286`, and
  `video.log:264`, each ending in exit code 0 after 61 seconds of
  wall time (60 seconds of fuzzing plus startup and stat printing).
- Artifacts listed. None exist. `/tmp/fc-w8-fuzz/` holds the three
  logs, `build.log`, `build.sh`, `compile_one.sh`, `run.sh`,
  `sources.txt`, the build directory, and the three grown corpus
  directories. No `crash-`, `leak-`, `oom-`, or `timeout-` files
  were present. A sanitizer-pattern search of all three logs
  returned zero matches per target.
- Locked time. The locked sequence ran 09:21:40 to 09:24:58, 198
  seconds total: 14 seconds of build plus three runs at 61, 62, and
  61 seconds. That is inside the roughly 4 minute budget (build
  about 1 minute, runs 3 times 60 seconds). The ffmpeg PoC
  generation used a separate short locked call before the python
  step. One earlier locked attempt lasted under a second and built
  nothing. The build script called `export -f`, which dash rejects,
  so the first attempt exited 2 before compiling. The dead function
  was removed and the sequence above is the rerun.
- PoC directory untouched by the runs. `/tmp/fc-w8-poc/` still
  holds the same 49 files after all three targets, because
  libFuzzer writes new units to the first corpus directory.
- Checked in seeds unchanged. Campaigns ran against copies under
  `/tmp/fc-w8-fuzz/<target>/corpus/`. `fuzz/corpus/` still has 187
  entries. No corpus copy-back was done in this wave, and no seed
  file there was modified.
