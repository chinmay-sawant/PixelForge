# External review package

This file prepares an external security review. It does not perform one.

An external reviewer is someone outside this project who did not write
this code in earlier waves. Two internal reviews are done.
`docs/SECURITY_REVIEW.md` and `docs/SECURITY_REVIEW2.md` were written by
same-project agents who did not write the parsers they reviewed. The
Phase 11 plan (`plans/phase-11-security-reliability.md`) keeps the item
"Independent security review before the 1.0 release" unticked for that
reason. This package gives an outside reviewer a brief, a set of
commands that run on a fresh clone, a record of the commands run here,
and a register of what earlier reviews already found.

Prepared 2026-12-28 against tree commit `5058e92`. Line numbers below
come from the source documents named in each section. Files under
active edit in other waves will drift. A reviewer should record the
commit they actually reviewed.

## 1. Reviewer brief

### 1.1 Scope

FrameCore parses untrusted media bytes. The external review covers the
parsers in the table below, the code that sizes allocations from fields
in those files, and the `fcimg` command line tool that feeds files to
the same parsers. Encoders and writers are secondary scope. They take
buffers the host program built, so the main question there is whether
their size checks hold for hand-built buffers. Earlier reviews found
two such cases, and the register in section 4 lists them.

| Area | Files | Entry points a reviewer should exercise |
| --- | --- | --- |
| PNG and zlib inflate | `src/codec/fc_png.c`, `src/codec/fc_deflate.c` | PNG decode, `fc_deflate` decompress |
| JPEG | `src/codec/fc_jpeg.c` | JPEG decode and probe |
| BMP | `src/codec/fc_bmp.c` | BMP decode |
| PPM and PGM | `src/codec/fc_ppm.c` | PPM decode |
| WAV | `src/audio/fc_wav.c`, `src/audio/fc_audio.c` | WAV decode and file reader |
| FLAC | `src/audio/fc_flac.c`, encoder in `src/audio/fc_flac_encode.c` | FLAC decode, probe, encode size check |
| MP3 | `src/audio/fc_mp3.c` | MP3 scan, probe, decode, file reader |
| AAC in ADTS | `src/audio/fc_aac.c` | AAC scan, probe, decode |
| MP4 and MOV | `src/video/fc_mp4.c`, `src/video/fc_video.c` | container open, probe, sample extract |
| Matroska and WebM | `src/video/fc_mkv.c`, `src/video/fc_video.c` | container open, block parse incl. lacing, extract |
| AVI | `src/video/fc_avi.c`, `src/video/fc_video.c` | container open, `movi` scan, extract |
| Transcode pipeline | `src/video/fc_video_pipeline.c` | frame extract and transcode to AVI |
| H.264 frames | `src/video/fc_h264.c`, `src/video/fc_h264_p.c` | probe, frame decode, P-slice motion vector probe |
| H.265, VP8, VP9, AV1 | `src/video/fc_h265.c`, `src/video/fc_vp8.c`, `src/video/fc_vp9.c`, `src/video/fc_av1.c` | probes. Frame decode returns unsupported except where the pipeline lists MJPEG and H.264 |
| Matroska writer | `src/video/fc_mkv_write.c` | write path size helpers |
| Command line tool | `tools/fcimg.c` | every subcommand that takes an input file path and dimensions on the command line |

Code that supports the parsers and stays in scope: checked arithmetic
in `include/framecore/fc_checked.h` and `src/memory/fc_checked.c`, the
bounds checked reader and growable buffer in `src/memory/fc_buffer.c`,
the allocator, arena and pool in `src/memory/fc_alloc.c`,
`src/memory/fc_arena.c` and `src/memory/fc_pool.c`, and the dimension
ceilings in `src/image/fc_image.c` and `src/audio/fc_audio.c`. A bug in
those helpers turns into a parser bug.

Public API size, from `docs/API.md` (generated 2026-12-28 from the
headers): 206 declared functions in 33 public headers, 25 struct
typedefs (18 complete, 7 opaque), 10 enum typedefs, 3 function pointer
typedefs, 38 typedefs in total, and 11 `FC_*` macros. One header has
landed since that snapshot. `include/framecore/fc_h264_p.h` makes 34
`.h` files in the tree now, so the count in `docs/API.md` is a floor.
The document itself says the headers win on disagreement. A reviewer
should recount from `include/framecore/*.h` and record the count they
used, instead of trusting 206.

The core library has no third-party runtime dependencies
(`docs/DEPENDENCIES.md`). It links only libc, libm and pthreads, plus
libdl for GPU probes when `FC_ENABLE_GPU=ON`. There is no vendored
codec code to audit. Codebook and Huffman tables are spec constants
with original parsing logic. The reviewer does not need a supply chain
review of the C core. The binding manifests are empty of external
packages, and `.github/workflows/deps.yml` scans them with OSV-Scanner.

### 1.2 Threat model

The attacker controls the bytes of a media file. The victim program
passes those bytes to the library, or the victim runs `fcimg` on a
file the attacker supplied. Extensions mean nothing. The parsers sniff
content.

The attacker wins if a crafted file causes any of these in the victim
process:

- an out-of-bounds read or write, a use after free, or a double free
- an integer overflow or truncation that becomes an allocation size, a
  buffer offset, or a loop bound
- allocation far past what the input size justifies, which includes
  decompression bombs and sample table growth from tiny inputs
- CPU use far past linear in the input size, for example quadratic table
  scans that a small file can trigger
- a crash, a hang, or a leak on a path a long running program repeats

The host program is trusted to hold up its side of the API contract in
`docs/SECURITY.md`. It keeps the input buffer alive and unchanged while
a container handle that borrows it is open. It copies codec private
bytes out of the container info before closing the handle. It builds
images and audio buffers with the create functions. When the host
program breaks those rules, the resulting fault is host misuse. Section
1.3 covers that boundary.

The library has no network surface, no authentication, and no
multi-user data. Process isolation is the caller's job. The library's
job is to reject hostile bytes with an error status, not a crash.

### 1.3 Out of scope

GPU platform branches. The files in `src/gpu/` probe for VAAPI, Vulkan,
D3D11, D3D12, Metal, VideoToolbox and MediaCodec at runtime and fall
back to CPU paths. Default builds compile them as stubs that return
unsupported. This review host has no GPU hardware run behind it, and
the `fc_gpu_*` tests in section 3 exercised fallback paths only. A
reviewer may read the probe and fallback logic and the size math in
`docs/OVERFLOW_AUDIT.md`. Claims about hardware execution, driver
behaviour on a real GPU, and shader correctness need hardware this
package does not have.

Binding misuse by the host programmer. The Python, Rust, Go and C++
bindings in `bindings/` are in scope for memory errors reachable
through correct use of each binding, such as a wrapper that frees a
pointer twice on its own error path. They are out of scope for patterns
the binding contract forbids, such as a host program that copies a Go
value holding a raw C pointer and closes both copies. One earlier
finding sits on that boundary. Section 4 registers the Go double close
hole from `docs/SECURITY_REVIEW2.md` as open, and the external reviewer
should say whether the binding or the caller owns that fix.

Other bounds. Performance numbers, frame exact decoding correctness,
and pictures that come out wrong without reading out of bounds are out
of scope unless they cross into one of the attacker wins above. The
H.264 crop case in section 4 is the example. It produces a wrong
picture today and no out-of-bounds read. Report it as low severity or
skip it, but do not inflate it.

### 1.4 Rules of engagement

No code change is needed to report a finding. A report with a
reproducing input and a trace is enough.

Report vulnerabilities privately, through a private security advisory
on the GitHub repository, as `docs/SECURITY.md` states. Do not post a
working exploit, a crashing input, or details of a bug in a public
issue, pull request, or discussion before a fix exists. There is no
report email address and no bug bounty at this stage. That gap is in
the policy, not something a reviewer needs to work around.

Include the exact input bytes or a way to regenerate them, the build
flags and commit, the sanitizer settings if any, and the output or
crash seen. A libFuzzer crash artifact or a standalone mode run works.
State the severity and say whether untrusted media data reaches the
bug or a programmer has to misuse a wrapper first. Earlier reviews used
that split, and it changes the fix.

Run builds and fuzzing on a copy or in a scratch directory. libFuzzer
writes new corpus entries and crash artifacts into the corpus directory
it is given. Section 2 copies the seed corpus per target for that
reason. Do not fuzz the checked in `fuzz/corpus/` in place.

Benchmarks are not part of this review. The kit in section 2 builds
tests and fuzz targets only.

## 2. Reproducible verification kit

Commands below assume a fresh clone and a POSIX shell. Paths use a
`build` directory in the repo for the plain build. Scratch output
under `/tmp` keeps the tree clean for the fuzz and tidy steps.

### 2.1 Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

That builds `libframecore`, the test binaries and `fcimg`, then runs
the full suite. For a representative subset, the pattern used in
section 3:

```sh
ctest --test-dir build -R "video|audio|image|gpu" --output-on-failure
```

### 2.2 Sanitizers

The script builds plain, address plus undefined, thread, and memory
configurations in `build-san-*` directories and runs ctest in each. It
skips Clang configurations when Clang is absent.

```sh
scripts/run_sanitizers.sh
```

One configuration by hand, address plus undefined with Clang:

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DFC_SANITIZERS=address,undefined
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```

`FC_SANITIZERS` accepts `address`, `undefined`, `thread`, `memory` and
`leak`. CMake rejects incompatible pairs such as thread with address.
CI runs address plus undefined and thread as warning fatal, and memory
as a non-fatal run because MSan does not instrument the standard
library (`docs/SECURITY.md`, Sanitizers section). LeakSanitizer under
ASan is on by default on Linux. The fuzz workflow also sets
`ASAN_OPTIONS=detect_leaks=1`, so a leak fails the run.

### 2.3 Fuzz targets, short runs

Clang and libFuzzer are required. CMake warns and skips the targets
with any other compiler.

```sh
cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DFC_BUILD_FUZZ=ON -DFC_BUILD_TESTS=OFF
cmake --build build-fuzz -j \
  --target fc_fuzz_decoders fc_fuzz_audio fc_fuzz_video

mkdir -p /tmp/fc-review-fuzz/decoders/corpus \
         /tmp/fc-review-fuzz/audio/corpus \
         /tmp/fc-review-fuzz/video/corpus
cp -r fuzz/corpus/. /tmp/fc-review-fuzz/decoders/corpus/
cp -r fuzz/corpus/. /tmp/fc-review-fuzz/audio/corpus/
cp -r fuzz/corpus/. /tmp/fc-review-fuzz/video/corpus/

ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ./build-fuzz/fc_fuzz_decoders /tmp/fc-review-fuzz/decoders/corpus \
  -max_total_time=60 -print_final_stats=1 \
  -artifact_prefix=/tmp/fc-review-fuzz/decoders/
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ./build-fuzz/fc_fuzz_audio /tmp/fc-review-fuzz/audio/corpus \
  -max_total_time=60 -print_final_stats=1 \
  -artifact_prefix=/tmp/fc-review-fuzz/audio/
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  ./build-fuzz/fc_fuzz_video /tmp/fc-review-fuzz/video/corpus \
  -max_total_time=60 -print_final_stats=1 \
  -artifact_prefix=/tmp/fc-review-fuzz/video/
```

Sixty seconds per target is a smoke run. The nightly workflow
(`.github/workflows/fuzz.yml`) runs 600 seconds per target on a
schedule and on manual dispatch, and uploads crash artifacts on
failure.

One caveat from `docs/FUZZ_CAMPAIGN.md` matters. The CMake fuzz build
puts sanitizer flags on the harness file only. The library itself gets
coverage counters and UBSan only when the library sources are compiled
with the sanitizers. The campaign built all 100 library sources with
`-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all`,
per-file architecture flags for the SIMD units, then linked each
harness against those objects. It loaded about 18,965 inline counters
per target, against near zero library coverage in a harness only
build. A reviewer who wants coverage guided runs inside library code
should follow the build method in `docs/FUZZ_CAMPAIGN.md` rather than
the CMake targets alone. The campaign ran 90 seconds per target that
way and found no crash, leak, OOM, or timeout.

### 2.4 Fuzz targets, standalone seed replay

Each target has a standalone `main` under `FC_FUZZ_STANDALONE` that
reads one file and runs the same corpus function once. CMake does not
build that variant. Compile it by hand against a built library.

```sh
clang -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_decoders.c \
  -Lbuild -lframecore -lm -pthread -o /tmp/fc_fuzz_decoders_sa
clang -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_audio.c \
  -Lbuild -lframecore -lm -pthread -o /tmp/fc_fuzz_audio_sa
clang -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_video.c \
  -Lbuild -lframecore -lm -pthread -o /tmp/fc_fuzz_video_sa
```

Feed each seed to the harness that owns its format. A decoder error on
a truncated seed is expected. The standalone binary still exits 0. A
crash, a sanitizer report, or a hang is the failure.

| Seeds | Harness |
| --- | --- |
| `fuzz/corpus/png*.png`, `jpeg*.jpg`, `bmp*.bmp`, `ppm*.ppm` | `fuzz_decoders_sa` |
| `fuzz/corpus/wav*.wav`, `flac*.flac`, `mp3*.mp3`, `aac*.aac` | `fuzz_audio_sa` |
| `fuzz/corpus/mp4*.mp4` | `fuzz_video_sa` |

```sh
for f in fuzz/corpus/png* fuzz/corpus/jpeg* fuzz/corpus/bmp* fuzz/corpus/ppm*; do
  /tmp/fc_fuzz_decoders_sa "$f" || echo "failed: $f"
done
for f in fuzz/corpus/wav* fuzz/corpus/flac* fuzz/corpus/mp3* fuzz/corpus/aac*; do
  /tmp/fc_fuzz_audio_sa "$f" || echo "failed: $f"
done
for f in fuzz/corpus/mp4*; do
  /tmp/fc_fuzz_video_sa "$f" || echo "failed: $f"
done
```

The corpus holds 186 seed files. The first 36 are the original named
seeds, valid files plus `*_trunc` and `*_trunc20` cuts of each, made
with ffmpeg 7.0.2 on 2026-12-28. The other 150 are grown corpus units
merged back in wave 7, 50 each with `aud_`, `img_`, and `vid_`
prefixes. `fuzz/corpus/README.md` lists how the original seeds were
made. Its list does not cover the grown units. The loops above match
the original named seeds by format prefix. Replay the grown units
too, through the harness that owns their prefix (`aud_` to audio,
`img_` to decoders, `vid_` to video), or through all three harnesses
as section 6.2 did. For a sanitizer
replay, link the standalone harness against a sanitizer library build
from section 2.2 and compile the harness with the same sanitizers.

### 2.5 Static analysis

`clang-tidy` with the project `.clang-tidy` config, through a build
that exports compile commands. Configuring only is enough to generate
`compile_commands.json`. No library build is needed for the tidy run
itself.

```sh
cmake -S . -B /tmp/fc-review-tidy -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
clang-tidy -p /tmp/fc-review-tidy src/core/*.c src/memory/*.c src/thread/*.c
```

Record the warning count per directory and per check. The
`docs/SECURITY.md` appendix counted 62 warnings over those three
directories in the wave 4 run, with `WarningsAsErrors` empty in
`.clang-tidy`. CI mirrors that posture. The clang-tidy job in
`.github/workflows/ci.yml` sets `FC_RUN_CLANG_TIDY=ON`, builds, and
runs with `continue-on-error: true`, so it reports findings without
failing the build. A reviewer should say whether they expanded the
scope past core, memory and thread, and report counts for the scope
they ran. Section 3 records a `src/core` spot check only.

`cppcheck` with the suppression file at the repo root. The file was
absent when this package was first written in wave 7. It has since
landed and was regenerated in wave 9. `cppcheck_suppressions.txt`
now sits at the repo root with 92 entries, 87 `unusedFunction` entries
and 5 glob entries for GCC SIMD headers, in a 192 line file.
`docs/STATIC_ANALYSIS.md` section 2 records how the file was first
generated, its wave 9 section records the regeneration, and section 4
gives the exact sweep command used here. Section 7 is the wave 10
update to these counts. A reviewer still needs a
`cppcheck` binary on the review host to run the command below.

```sh
cppcheck --enable=warning,style,performance,portability --std=c17 \
  -Iinclude --suppressions-list=cppcheck_suppressions.txt \
  --inline-suppr src/ tools/ fuzz/
```

If the suppression file is still missing on the review host, run the
same command without `--suppressions-list` and report the raw count
plus the missing file as a package defect. Do not silently drop the
suppressions and compare counts against a run that used them.

### 2.6 Valgrind and helgrind

Commands from `docs/HELGRIND.md`, for a machine where valgrind works.
The build must be plain Debug with no sanitizers, because helgrind
needs an uninstrumented binary.

The script `scripts/run_helgrind.sh` wraps these commands. It runs a
small pthread program with no project code under helgrind first. If
that mini gate does not finish with `ERROR SUMMARY: 0 errors from 0
contexts`, the script exits 2 and never runs the real test binaries.
Run it first on the review host. A mini gate failure means the host
valgrind and glibc pairing is broken, and no helgrind result from that
host counts.

```sh
sudo apt-get install -y valgrind libc6-dbg
scripts/run_helgrind.sh
```

The manual form, which is what the script runs after the gate:

```sh
sudo apt-get install -y valgrind libc6-dbg
cmake -S . -B /tmp/fc-helgrind -DCMAKE_BUILD_TYPE=Debug \
  -DFC_SANITIZERS= -DFC_BUILD_TESTS=ON
cmake --build /tmp/fc-helgrind -j2 \
  --target fc_thread_pool fc_thread_pool_pipeline
valgrind --tool=helgrind --error-exitcode=99 \
  --log-file=/tmp/helgrind-pool.log /tmp/fc-helgrind/fc_thread_pool
valgrind --tool=helgrind --error-exitcode=99 \
  --log-file=/tmp/helgrind-pipeline.log /tmp/fc-helgrind/fc_thread_pool_pipeline
```

A passing run prints every PASS line from the test binary, ends the
log with `ERROR SUMMARY: 0 errors from 0 contexts`, and exits 0. The
run recorded in `docs/HELGRIND.md` never got there. On that host, both
dynamic binaries aborted inside helgrind at the first `pthread_join`
(`hg_main.c` assertion), and statically linked binaries completed but
registered no locks at all, so their error counts meant nothing. Do
not retry the static route. It removes the pthread entry points
helgrind intercepts. If a log shows the `hg_main.c` assertion at the
first join, the host valgrind and glibc pairing is broken. Fix the
environment first. A working run may still flag the C11 atomic counters
in `src/memory/fc_alloc.c` and the test files, because helgrind does
not model atomics as synchronization. Judge those reports by access
location before changing code. ThreadSanitizer from section 2.2 is the
race evidence the project actually holds today.

### 2.7 Dependency scan

Optional, and cheap. The workflow in `.github/workflows/deps.yml` runs
OSV-Scanner over the two binding lockfiles.

```sh
go run github.com/google/osv-scanner/cmd/osv-scanner@latest --recursive .
```

The scanner is fetched unpinned in that workflow, which
`docs/DEPENDENCIES.md` records as a known caveat. A clean run is the
expected pass, because both manifests contain zero external packages.

### 2.8 What to record in the report

Tool versions, the commit reviewed, every command from section 2 with
pass or fail, test counts and timings, warning counts with the scope
and suppression file used, fuzz durations per target with final stats,
and any artifact files a crash produced. A count without its scope
means little. The tidy count in `docs/SECURITY.md` is scoped to core,
memory and thread units, and section 3 says so where it uses it.

## 3. Self-check execution

This section is the kit run from inside the project. It proves the
commands work. It is not external evidence, and section 5 does not
count it toward the external review item.

Method. Every run below sat under
`flock /tmp/framecore-wave4.lock -c '...'` and stayed targeted. No
benchmark ran. The ctest subset and the fuzz seed replay used the
existing build at `/tmp/fc-w6-final`, a plain Debug build with
`/usr/bin/cc`, `libframecore.a` present, and 51 tests registered. No
new library build was made. The tidy spot check configured a fresh
directory at `/tmp/fc-w7-e10-tidy` with Clang and
`CMAKE_EXPORT_COMPILE_COMMANDS=ON` to generate `compile_commands.json`
only, configured in 0.75 s under the lock. No targets were built in
that directory. Standalone fuzz harnesses were compiled in
`/tmp/fc-w7-e10` against the existing library.

### 3.1 ctest subset

```sh
flock /tmp/framecore-wave4.lock -c \
  'ctest --test-dir /tmp/fc-w6-final -R "video|audio|image|gpu" --output-on-failure'
```

Result. 11 of 11 tests passed, 0 failed, total test time 2.09 s.

| Test | Result | Time |
| --- | --- | --- |
| `fc_audio_core` | passed | 0.00 s |
| `fc_audio_golden` | passed | 0.03 s |
| `fc_audio_ops` | passed | 0.00 s |
| `fc_gpu_d3d11va` | passed | 0.00 s |
| `fc_gpu_mediacodec` | passed | 0.00 s |
| `fc_gpu_vaapi` | passed | 0.00 s |
| `fc_gpu_verify` | passed | 1.98 s |
| `fc_gpu_vulkan` | passed | 0.03 s |
| `fc_image` | passed | 0.00 s |
| `fc_video_core` | passed | 0.00 s |
| `fc_video_pipeline` | passed | 0.01 s |

The full 51 test suite did not rerun in this self-check. Integration
ran it for this wave. The subset above is the kit proof, not a
replacement for the full run in section 2.1. The `fc_gpu_*` passes are
fallback and stub paths on this host. They are not GPU hardware
evidence, per section 1.3.

### 3.2 Fuzz standalone seed replay

Built three standalone harnesses against `/tmp/fc-w6-final`:

```sh
cc -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_decoders.c \
  -L/tmp/fc-w6-final -lframecore -lm -pthread -o /tmp/fc-w7-e10/fuzz_decoders_sa
cc -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_audio.c \
  -L/tmp/fc-w6-final -lframecore -lm -pthread -o /tmp/fc-w7-e10/fuzz_audio_sa
cc -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_video.c \
  -L/tmp/fc-w6-final -lframecore -lm -pthread -o /tmp/fc-w7-e10/fuzz_video_sa
```

Result with the format mapping in section 2.4. 36 seed runs, 36 exit 0,
0 failures. The loop wall time measured under the lock was under a
second on these small seeds. As a cross-check, every seed also ran
through every harness. That batch was 108 runs (36 seeds times 3
harnesses), 108 exit 0, 0 failures. The library linked here is the
plain build, so this replay proves the standalone kit mechanics and
seed handling. It is not a sanitizer run. A sanitizer replay needs a
sanitizer library per section 2.4, and the libFuzzer campaign in
`docs/FUZZ_CAMPAIGN.md` already holds the sanitizer fuzz evidence.

No libFuzzer timed run happened in this self-check. Section 2.3 gives
the commands, and the nightly workflow owns the long runs.

### 3.3 clang-tidy spot check

```sh
flock /tmp/framecore-wave4.lock -c \
  'clang-tidy -p /tmp/fc-w7-e10-tidy src/core/*.c'
```

Result. Exit 0. Zero `warning:` lines in user code for the two files
in `src/core` (`fc_error.c`, `fc_log.c`), counted with
`grep -c "warning:"`. The tidy log records 273 warnings generated for
the first file and 745 for the second, then states 746 warnings
suppressed, 745 in non-user code and 1 by a NOLINT comment. The user
code count for this scope is 0. That matches the wave 6 spot check
noted in `plans/phase-11-security-reliability.md`, which recorded zero
user-code warnings on `src/core`, down from 2 in the older appendix.
This run does not cover memory, thread, or any other directory, and
it does not satisfy the zero-warning Phase 11 item by itself.

### 3.4 Not run in this self-check

| Kit step | Why not |
| --- | --- |
| `cppcheck` | Not installed on this host, and `cppcheck_suppressions.txt` was absent at the root after polling through this session. The kit command in section 2.5 waited on the suppression file from the parallel agent. Wave 9 update. The file now exists at the repo root. See section 6.2. |
| valgrind and helgrind | Valgrind is not installed on this host. `docs/HELGRIND.md` records the broken dynamic pairing and the blind static route on this machine. |
| Full ctest suite | Integration ran it for this wave. Section 3.1 ran the subset only. |
| Sanitizer suite | Targeted runs only, per the wave rules. Section 2.2 gives the full script for the reviewer. |
| libFuzzer timed runs | The 90 second fully instrumented campaign in `docs/FUZZ_CAMPAIGN.md` is the current evidence. Section 2.3 gives short run commands for the reviewer. |

## 4. Prior-findings register

Compiled from the four source documents below. Nothing here was
re-derived from the code for this package.

- `docs/SECURITY_REVIEW.md`, the first internal review. Three issues
  reproduced under sanitizers, six more found by reading, and a claim
  by claim appendix over 35 claims in `docs/SECURITY.md` (28 accurate,
  5 inaccurate, 2 unverifiable).
- `docs/SECURITY_REVIEW2.md`, the second internal review. It
  re-verified the three wave 5 fixes and the H.264 H1 to H4 audit items
  by rerunning the PoC inputs. Its ranked findings table is truncated
  on disk. See the completeness note after the table.
- `docs/OVERFLOW_AUDIT.md`, the integer overflow audit. Wave 5 read 52
  sites in depth. The wave 6 follow-up read 38 more sites. Most rows
  came back safe or safe by argument. The register lists every row
  that was a finding, a fix, or an open item, and summarises the safe
  rows in one line.
- `docs/FUZZ_CAMPAIGN.md`, the 90 second fully instrumented fuzz runs.
  No crashes. Two process recommendations came out of it.

Status words. Fixed means a source document records a code change and
names where. Open means no fix is recorded in these sources. Treat an
open row as open until its owner confirms a fix elsewhere. Accepted
risk means a source document argues the site cannot overflow in
practice, usually because a cap or an allocation failure stops it
first. Line numbers are the ones the source document printed. They
drift between documents where a file changed mid-wave, and the table
keeps each source its own numbers.

| ID | Finding (source, severity where stated) | Status | Evidence and where |
| --- | --- | --- | --- |
| R1 | MKV lacing amplification. A fixed lacing SimpleBlock with lace count 255 makes 256 zero-size samples from 8 input bytes, about 1280 bytes of table per input byte. `SECURITY_REVIEW` confirmed issue 1, high for a service, medium for a local CLI. | Fixed, with a low residual | Total sample ceiling of 1,000,000 across all streams in `fc_parsed_add_sample`, `src/video/fc_video.c:72` (both reviews). Rerun of the lace PoC under ASan exits 0 with far lower resident set (`SECURITY_REVIEW2`). Residual. The cap is absolute, not tied to input length, so a tiny file can still buy about 40 MB of table. Low severity, input-proportional budget not recorded as landed. |
| R2 | MP4 chunk mapping quadratic in `stsc` entries times chunks. `SECURITY_REVIEW` confirmed issue 2, medium. | Fixed | Linear cursor walk with precomputed per-chunk counts and a sorted copy of `stsc` entries when unsorted, `src/video/fc_mp4.c:1127` and `:1162` to `:1181` (both reviews). Big PoC went from a 6 s timeout kill to 0.01 s (`SECURITY_REVIEW2`). |
| R3 | AVI audio pts addition overflows int64. Saturation returns `INT64_MAX`, then a plain add runs past it. Undefined behaviour, reproducible under UBSan. `SECURITY_REVIEW` confirmed issue 3, low for memory safety. | Fixed | Saturating helpers in `src/video/fc_avi.c:109` onward, saturating base add at the PoC site (`:554` to `:556` across documents), and `add_sat_i64_u64` for the duration sums. Overflow PoC exits 0 under UBSan with no sanitizer output (`SECURITY_REVIEW2`). |
| R4 | AVI neighbour timestamp wraps found by reading in `SECURITY_REVIEW` (duration sums, `units_to_us` u64 addition, `bytes_to_us` remainder multiply), plus the `avih_micro` product cast in `OVERFLOW_AUDIT`. Wrong timestamps, one signed overflow shape. | Fixed | `OVERFLOW_AUDIT` rewrote `units_to_us` (`src/video/fc_avi.c:147`), routed `bytes_to_us` through `add_sat_u64` (`:117`, sum at `:191`), saturated both duration sums (`:815`, `:820`) and the `avih_micro` product (`:589`) through `mul_sat_u64`. Three regression cases in `test_avi_timestamp_saturation`, `tests/test_avi_mjpeg.c`. |
| R5 | MKV Info duration double-to-int64 cast. The test `us <= (double)INT64_MAX` passes `us == 2^63`, because that double is exact, and the cast overflows. `OVERFLOW_AUDIT`, wave 5 fix. | Fixed | Strict `us < 9223372036854775808.0` test, `src/video/fc_mkv.c:1158`. PoC probed `INT64_MIN` before and the unset sentinel after. Regression test `test_duration_double_edge` in `tests/test_mkv.c`. |
| R6 | H.264 coded plane and grid sizes use plain multiplies. On 32-bit `size_t` the count wraps before `calloc` sees it, which gives an undersized plane that later writes index with coded strides. `SECURITY_REVIEW` by reading, `OVERFLOW_AUDIT` H1. | Fixed for memory safety | Plane and grid counts go through `fc_checked_mul_size` before allocation, `src/video/fc_h264.c:4233` to `:4240` in `OVERFLOW_AUDIT` numbering, `:4568` to `:4576` in `SECURITY_REVIEW2`. Overflow returns `FC_ERR_OVERFLOW` before any allocation. |
| R7 | H.264 coded size unbounded against cropped size. A stream can claim close to 262144 by 262144 coded pixels and crop to a tiny picture, so decode requests about 2^36 bytes through `calloc` and then `memset` forces the pages in. `SECURITY_REVIEW2` H1 caveat, medium for a service, low for a local CLI. | Fixed | The checked multiply computes the byte count and nothing compared it against a cap in the wave 6 sources. Fix direction in both sources was to cap the coded pixel product before allocating. Wave 9 update. `src/video/fc_h264.c:4599` now rejects coded pixels past four times the cropped size plus 4,194,304 slack. The recovery note in `docs/SECURITY_REVIEW2.md` records finding 2 closed by that coded versus cropped cap. |
| R8 | H.264 crop offsets wrap in uint32 and the wrapped sum defeats the crop check, which turns a wrong picture into an out-of-bounds read shape. `OVERFLOW_AUDIT` H2, strengthening the `SECURITY_REVIEW` reading note. | Partially fixed | Crop sums now accumulate in uint64 and the check rejects sums at or past the coded size (`SECURITY_REVIEW2`, `OVERFLOW_AUDIT` wave 6). What remains is the `cl * 2u` store itself. An operand at or past 2^31 wraps to a small crop and yields a wrong picture, not an out-of-bounds read. Cosmetic residual. Clean fix named in the sources is to reject operands above half the coded dimension or widen the multiply to 64 bits. Wave 9 update. The P-decoder leg is bounded now. Wave 8 finding 2 bounds crop operands by `mb_width*8` and `mb_height_map*8` before scaling at `src/video/fc_h264_p.c:747`, sums them in uint64 at `:763`, and runs `fc_image_validate_dimensions` at `:774`. Status VERIFIED for the signed overflow leg in `docs/SECURITY_FIX_TODO.md`. The main decoder store at `src/video/fc_h264.c:919` is still `cl * 2u`, so the cosmetic residual there is unchanged. |
| R9 | H.264 4x4 inverse transform overflow. Clamped dequant values near 2e9 sum past `INT32_MAX` in int32 in the horizontal pass. Signed overflow, visible under UBSan. `OVERFLOW_AUDIT` H3. | Fixed | Working array and intermediates widened to int64, `fc_h264_idct_add4` at `src/video/fc_h264.c:1673` in `SECURITY_REVIEW2` numbering. DC Hadamard paths stay int32 on inputs bounded at 16384, which the audit argues cannot overflow. |
| R10 | Plain doubling growth without `fc_checked_mul_size`. Sites in `SECURITY_REVIEW`: MP3 scan table, H.264 NAL list, H.264 slice list, transcode frame array. `OVERFLOW_AUDIT` H4 covers the H.264 pair. | Fixed, except transcode which is safe by argument | MP3 scan growth uses checked multiplies with a 4,000,000 frame ceiling, `src/audio/fc_mp3.c:515`, `:938`, `:943` to `:969`, and the reservoir append uses checked add and doubling at `:2013` (verified in `OVERFLOW_AUDIT`, fixed in tree during that audit). H.264 NAL and slice lists use checked doubling (`SECURITY_REVIEW2` H4, `OVERFLOW_AUDIT` wave 6). Transcode frame array capacity is clamped to the 100,000 frame ceiling, so `OVERFLOW_AUDIT` marks it safe by argument. |
| R11 | H.264 deblocking step argument swapped between vertical and horizontal edges, plus a missing `<stdlib.h>` include for `abs`. The `fc_h264` test aborted under ASan against that snapshot. `SECURITY_REVIEW2` verdict and finding 1. | Fixed during the review | The owner fixed the swap and the include before the review finished, and the rebuilt test passes. `SECURITY_REVIEW2` records both states because the fix landed mid-review. |
| R12 | Go binding double close. Copying an `Image` or `AudioBuffer` value copies the C pointer, so two copies can each call `Close` on the same allocation. `SECURITY_REVIEW2` verdict. | Open | No fix is recorded in the four source documents. `plans/phase-11-security-reliability.md` repeats it as a finding of the second review. Section 1.3 asks the external reviewer to rule on whether the binding or the caller owns it. Wave 9 update. The recovery note in `docs/SECURITY_REVIEW2.md` lists this as finding 3 and says it remains a documented misuse only hazard. No fix is recorded in wave 8 either. |
| R13 | PNG inflate runs to the global 512 MiB cap before the exact raster size check rejects the file. A small IHDR with a large IDAT allocates hundreds of megabytes that get thrown away. `SECURITY_REVIEW` reading issue and recommendation 4. | Fixed | Bounded by the 512 MiB global cap in `src/codec/fc_deflate.c:10`, with the exact check after inflation at `src/codec/fc_png.c:311` in the wave 6 sources. Wave 8 finding 4 adds a pre-inflate bound. `src/codec/fc_png.c:308` computes the expected raw size from the IHDR with checked maths and `:313` calls `fc_zlib_decompress_bounded` with that size. Entry point at `src/codec/fc_deflate.c:632`. PoC peak live bytes fell from 8,396,800 and 33,587,200 to 8,256 and 32,832. Status VERIFIED in `docs/SECURITY_FIX_TODO.md`, PoC verdict in `docs/SECURITY_POC_RESULTS.md` finding 4. |
| R14 | Whole file readers have no size ceiling. Container, WAV, MP3, PNG, FLAC, BMP and PPM file helpers slurp the whole file before any parser ceiling engages. `SECURITY_REVIEW` by reading, low for a local CLI. | Open | `OVERFLOW_AUDIT` wave 6 verifies the 1 GiB cap on growable buffer growth in `src/memory/fc_buffer.c:49` to `:74`. Neither source records a max-bytes parameter on the file readers. Treat R14 as open until an owner confirms the readers route through the capped buffer. |
| R15 | Transcode cap counts frames, not bytes. The 100,000 frame check runs after the extra frame decodes, and every decoded frame stays in memory until the AVI write. The count bounds work per frame count and does not bound memory. `SECURITY_REVIEW` by reading, and appendix claim 18. | Open | Count check at `src/video/fc_video_pipeline.c:296` in `SECURITY_REVIEW` numbering. `OVERFLOW_AUDIT` clears the frame array doubling by the capacity clamp (R10). No source records a byte bound or a check before decode for this path. |
| R16 | Video stream dimensions in container info are not ceiling checked. MP4 takes 16-bit sample entry fields raw, MKV checks only that dimensions fit uint32, AVI takes strf and avih raw. No open path allocates from them. `SECURITY_REVIEW` by reading, low. | Open | Risk sits with callers who trust info fields and allocate or divide by them. `SECURITY_REVIEW` asks for one sentence in the `docs/SECURITY.md` handling rules. No fix recorded in these sources. |
| R17 | Container recursion is fixed depth, not data driven. `docs/SECURITY.md` says Matroska nesting is capped at 32. The constant and checks exist, but the call graph never recurses on data, so the wording oversells the cap. `SECURITY_REVIEW` by reading, appendix claim 20. | Open, documentation only | The fixed call graph does the real bounding in MP4, MKV and AVI, per `SECURITY_REVIEW`. No code change is needed. The `docs/SECURITY.md` wording still needs the correction the review asked for. |
| R18 | VP9 probe reads 16-bit frame size fields with no dimension ceiling of its own. `SECURITY_REVIEW` stated gaps, appendix claim 26. | Open | Values are bounded by the field width and the probe allocates no image, per `SECURITY_REVIEW`. Risk is a caller trusting probe output dimensions. Any future VP9 decode must validate before `fc_image_create`. |
| R19 | MP3 probe has no frame ceiling of its own, and decode checks the total only after the scan table exists. `SECURITY_REVIEW` stated gaps. | Partly addressed | The scan table growth and its 4,000,000 frame ceiling are fixed (R10). No source records a separate probe-specific ceiling. Treat the probe path as open and low until the MP3 owner confirms it reuses the capped scan. |
| R20 | MKV writer signed element lower bound. `-(int64_t)(1ULL << 63)` converts 2^63 to int64 out of range and negates it. Both steps are undefined or implementation defined. `OVERFLOW_AUDIT` wave 6 fix. | Fixed | Bound named directly with `INT64_MIN` for the 8-byte width, `src/video/fc_mkv_write.c:176`. Unreachable through the sole caller today, which passes timestamps near 9.2e15 in magnitude, so no public-API regression test can reach the path. That reachability argument carries the fix. |
| R21 | FLAC encoder frame count cast. On a 32-bit `size_t` build, a hand-built buffer with frames between 2^32 and 2^36 truncates in the `(size_t)buf->frames` cast, the expected size wraps small, and a matching `data_size` passes validation before the MD5 pass reads past the data. `OVERFLOW_AUDIT` wave 6 fix. | Fixed | Guard rejects `frames > (size_t)-1` before the cast, `src/audio/fc_flac_encode.c:1306` to `:1308`. Regression case with `frames = 4294967296` in `test_errors`, `tests/test_flac_encode.c`. |
| R22 | Vulkan driver-supplied count multiplied in plain `size_t` for queue family and physical device arrays. A hostile or broken driver controls the count in principle. Wraps on 32-bit past roughly a hundred million families. `OVERFLOW_AUDIT` wave 6 report-only item for G1. | Open | Reported only in the audit. The audit suggests a checked multiply. No fix recorded in these sources. GPU hardware paths are out of scope per section 1.3, so this row needs a code reading verdict, not a hardware run. |
| R23 | Vulkan source validation checks dimensions are nonzero but does not run `fc_image_validate_dimensions`. A hand-built image with a dimension past `INT32_MAX` reaches narrowing casts in push structs, saved only because a pixel cap later in the shared body rejects the image first. `OVERFLOW_AUDIT` wave 6 report-only item for G1. | Open | Hardening item. The casts are implementation defined narrowing, not undefined behaviour, and nothing reaches dispatch through images built by `fc_image_create`. Validating in the source check would remove the reliance on ordering. |
| R24 | `src/video/fc_h264_p.c` motion vector index math had no audit verdict. The file was absent when `OVERFLOW_AUDIT` wave 6 ran, so its authors wrote that it needs a short pass when it lands. | Partly addressed | The file is in the tree now, with header `include/framecore/fc_h264_p.h`. Wave 8 findings 1, 2, 12, and 22 fix the slice boundary, SPS crop, grid multiply, and bit depth legs in this file. Statuses in `docs/SECURITY_FIX_TODO.md` are VERIFIED for findings 1, 2, and 12 and FIXED for finding 22. No source document reviews the motion vector index math itself. The external reviewer picks that part up fresh. |
| R25 | 32-bit residuals. H.264 and VP9 bit reader length tests multiply the buffer length by 8 in `size_t`, which wraps past a 512 MiB payload on 32-bit. `OVERFLOW_AUDIT` residual list item 2, beside H1. | Open for 32-bit builds | No guard recorded in these sources. The 64-bit builds the project ships are unaffected. A reviewer on a 32-bit target should either confirm a widened multiply or record it as a known 32-bit limit. Wave 9 update. `docs/BUILD32.md` records six 32-bit targets passing in wave 8 and names the bit reader `len * 8u` wrap past a 512 MiB payload as its one new residual. The h265 `i + 4` note there reads as superseded by the guard at `src/video/fc_h265.c:334` in wave 8 finding 22. |
| R26 | Theoretical wraps the audit argues away. Pool chunk counters increment unchecked (`src/memory/fc_pool.c:67`, `:152`), walker loop headers test `pos + 8u <= end`, resize adds 7 to a row count from a uint32 height in a hand-built image, thread pool cancel generation wraps only after `SIZE_MAX` cancels. `OVERFLOW_AUDIT` residual list and wave 6 table. | Accepted risk | Each row names the guard or the absurd input size that stops it first. Allocation failure stops the pool before its counters wrap. Hand-built images are outside the image contract. The audit lists the uint64-to-`size_t` casts in MKV and MP4 as safe only while the range test before each cast stays in place. A reviewer should flag any edit that removes one of those tests. |
| R27 | Fuzz instrumentation gap. The CMake fuzz build instruments the harness file only, so libFuzzer gets no coverage from library edges and UBSan never runs inside library code. Nightly 600 second runs are mostly blind until the library builds with the sanitizers. `FUZZ_CAMPAIGN` recommendation 1. | Open | Process item, not a code bug. `FUZZ_CAMPAIGN` proves the fully instrumented build method in its build section. Nothing in these sources records the CMake change landing. Section 2.3 carries the caveat so a reviewer does not mistake a CMake fuzz run for a coverage guided one. Wave 9 update. The wave 8 campaign in `docs/FUZZ_CAMPAIGN.md` used the manual full instrument build again, 60 seconds per target with no crash, leak, OOM, or timeout artifact, and states at its build section that the CMake caveat is unchanged and CI was not touched. This row stays open as a process item. |
| R28 | Fuzz corpus churn and coverage. CI copies the 37 checked-in seeds into a fresh directory each run and uploads the grown corpus only on failure, so every night restarts from the same seeds. Audio and video were still adding new units at the 90 second cutoff. `FUZZ_CAMPAIGN` recommendations 3 and 4. | Partly closed | Process item. The campaign suggests merging a minimised grown corpus back periodically. The grown corpora from that campaign sat under `/tmp/fuzzcamp/` and were not merged by any source in the wave 7 set. Wave 9 update. The tree now holds 186 seed files in `fuzz/corpus`, the original 36 plus 150 grown hash named files, 50 each with `aud_`, `img_`, and `vid_` prefixes. That merge landed. The CI process did not change. `.github/workflows/fuzz.yml` still uploads the grown corpus only on failure, and the wave 8 section of `docs/FUZZ_CAMPAIGN.md` says grown corpus retained instead of discarded is still a recommendation, not a landed change. |
| R29 | Fuzz campaign result itself. Three targets, 90 seconds each, fully instrumented library, `ASAN_OPTIONS=detect_leaks=1`, `UBSAN_OPTIONS=halt_on_error=1`. Decoders 2,056,433 runs, audio 11,128 runs, video 56,985 runs. No crash, leak, OOM, or timeout artifact. `FUZZ_CAMPAIGN`. | Closed, no finding | Clean result for that build, those seeds, and that duration. The document states plainly that it is not a proof the parsers are safe. Register it as evidence, not as a closure of parser risk. |
| R30 | Documentation corrections from the `SECURITY_REVIEW` appendix. Five claims in `docs/SECURITY.md` were inaccurate: transcode cap read as a memory bound (claim 18, row R15), Matroska depth cap wording (claim 20, row R17), Matroska sample table growing in proportion to input (claim 22), H.264 frame decode had no implementation (claim 27), and no container fuzz target with two targets total (claim 32). | Code superseded, documentation open | The code moved after the review. The MKV sample cap landed (R1). An H.264 implementation landed and is the subject of R6 to R11. A video fuzz target exists, and the workflow runs three targets. The `docs/SECURITY.md` passages still read stale on the file as reviewed for this package. The MKV section still says the table grows roughly in proportion with no `len + 1024` style guard, the H.264 section still says frame extraction is not landed, and the fuzzing section still describes two targets. An owner should update those passages. No code row hides behind this one. Wave 9 re-check. `docs/SECURITY.md:360` still says two libFuzzer targets live in `fuzz/`, so the documentation part of this row stays open. |

Wave 8 rows. Source is `docs/SECURITY_FIX_TODO.md`, the wave 8 fix list
for a teammate static review of 22 findings (1 Critical, 5 High, 8
Medium, 8 Low), plus its integration section by agent 20. Final counts
there are 17 VERIFIED and 5 FIXED, 0 OPEN. VERIFIED means integration
reran the affected tests or PoCs. FIXED means the fix code is in the
tree and the full suite passes, with no assert that pins the row. The
PoC verdicts for findings 1 to 6 are in `docs/SECURITY_POC_RESULTS.md`.
That document covers findings 1 to 6 only, so rows 7 to 22 rest on the
dedicated tests named in the integration section or on code reading,
as each row below states. At this wave 9 re-check, HEAD is commit
`4ceb626` ("Wave 8: security fixes for 22 external-review findings"),
and `git show` for that commit lists the fix files under `src/`,
`tests/`, and `tools/`. The wave 8 fixes are in that commit, not
pending in a dirty tree.

| ID | Finding (severity, location) | Status | Evidence and where |
| --- | --- | --- | --- |
| W8-1 | P-frame slice boundary. `peeks[si+1].first_mb` unchecked against `mb_w*mb_h`, heap overflow in MB decode. Critical, `src/video/fc_h264_p.c`. | VERIFIED | Later peeks must strictly increase and stay below `total_mb64` at `src/video/fc_h264_p.c:4301`, first peek checked at `:4292`, `end_mb` uses validated peeks at `:4396`. PoC CONFIRMED-FIXED, `docs/SECURITY_POC_RESULTS.md` finding 1. |
| W8-2 | P-frame SPS crop signed overflow plus OOB read in RGB conversion. High, `src/video/fc_h264_p.c` `p_parse_sps`. | VERIFIED | Crop operands bounded before scaling at `src/video/fc_h264_p.c:747`, sums in uint64 at `:763`, `fc_image_validate_dimensions` at `:774`. PoC confirms the signed overflow leg. The RGB OOB read leg is code verified only. See also R8. |
| W8-3 | Uninitialized heap read and OOM suppression in `fc_image_resize` horizontal-first path. High, `src/filter/fc_resize.c`. | VERIFIED | Vertical pass runs only under `if (status == FC_OK)` at `src/filter/fc_resize.c:436`. PoC CONFIRMED-FIXED, finding 3 in `docs/SECURITY_POC_RESULTS.md`. |
| W8-4 | PNG decompression bomb. Inflate up to 512 MiB before the expected-size reject. High, `src/codec/fc_png.c` and `src/codec/fc_deflate.c`. | VERIFIED | Bounded decompress at `src/codec/fc_png.c:313`, entry point at `src/codec/fc_deflate.c:632`. PoC CONFIRMED-FIXED, finding 4. Closes R13. |
| W8-5 | JPEG pre-scan allocation of about 960 MiB from a tiny header. High, `src/codec/fc_jpeg.c`. | VERIFIED | 768 MiB ceiling at `src/codec/fc_jpeg.c:37`, checked peak sum at `:867`, reject past the ceiling at `:915`. PoC CONFIRMED-FIXED for the 960 MiB claim, finding 5. Residual. Component planes are still allocated full-frame before the entropy scan is validated, 195 MiB peak at legal maximum dimensions on the new tree. The code comment at `src/codec/fc_jpeg.c:921` states row band streaming is deferred. |
| W8-6 | Windows DLL search-order hijacking from unqualified `LoadLibrary`. High, `src/gpu/fc_vulkan.c`, `fc_vulkan_compute.c`, `fc_d3d12.c`, `fc_d3d11va.c`. | VERIFIED | `LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_SYSTEM32` at `src/gpu/fc_vulkan.c:58`, `src/gpu/fc_vulkan_compute.c:12729`, and `src/gpu/fc_d3d12.c:558` to `:561`. No bare `LoadLibrary` call remains under `src/gpu/`. `fc_d3d11va.c` has no `LoadLibrary` site, so that part is a scope correction. Evidence is source grep plus MinGW compiles, no runtime test on this host. PoC file finding 6. |
| W8-7 | Thread-pool deadlock. `done_cond` signal instead of broadcast with multiple waiters. Medium, `src/thread/fc_tpool.c`. | VERIFIED | Broadcast on pending zero at `src/thread/fc_tpool.c:163`, in cancel at `:343`, and at stop at `:105`. No signal on `done_cond` remains. Dedicated concurrent waiters test in `tests/test_thread_pool_pipeline.c` passed in the wave 8 reruns. No PoC verdict, the PoC document covers findings 1 to 6 only. |
| W8-8 | Use after free on bounded pool destroy against blocked submitters. Medium, `src/thread/fc_tpool.c`. | VERIFIED | Blocked submitter and waiter counts at `src/thread/fc_tpool.c:259`, `:265`, and `:359`. Destroy waits while either count is above 0 at `:394`. Dedicated destroy test in `tests/test_thread_pool_pipeline.c` passed. No PoC verdict. |
| W8-9 | MP3 bit-reservoir unbounded growth. Medium, `src/audio/fc_mp3.c`. | FIXED | `fc_mp3_reservoir_compact` keeps the last 511 bytes at `src/audio/fc_mp3.c:2070`, called between frames at `:2312` and `:2344`. Append rejects past the 64 KiB live ceiling at `:2018` and `:2034`. No assert pins the bound. The 100x concat test checks decode correctness only. |
| W8-10 | NULL deref in `fc_mp3_probe`. `fill_id3v1` runs before the NULL check. Medium, `src/audio/fc_mp3.c`. | VERIFIED | NULL check at `src/audio/fc_mp3.c:2215` now sits before `fc_mp3_fill_id3v1` at `:2219`. NULL probe test in `tests/test_mp3.c` passed. No PoC verdict. |
| W8-11 | PPM allocates the full image before validating raster length. Medium, `src/codec/fc_ppm.c`. | VERIFIED | Binary raster length checked at `src/codec/fc_ppm.c:218` before `fc_image_create` at `:227`. ASCII path rejects at `:221`. Prealloc peak test in `tests/test_ppm_bmp.c` passed. No PoC verdict. |
| W8-12 | P-decoder SPS poisoning with no dimension validation, plus unchecked grid multiplies. Medium, `src/video/fc_h264_p.c`. | VERIFIED | `fc_image_validate_dimensions` at `src/video/fc_h264_p.c:774` and `:4287`. Grid counts use `fc_checked_mul_size` at `:4311`. Poisoned SPS test in `tests/test_h264_p.c` passed. No PoC verdict. See also R24. |
| W8-13 | Unsynchronized logger globals for level and `FILE*`. Medium, `src/core/fc_log.c`. | VERIFIED | Both globals are `_Atomic` at `src/core/fc_log.c:27` and `:28`, relaxed stores and loads at `:52`, `:62`, `:74`, and `:83`. Concurrent log stress test in `tests/test_error_log.c` passed, including the TSan run under `setarch x86_64 -R` with no race report. No PoC verdict. The wave 8 integration note that `src/core/` was untracked is closed at HEAD, since commit `4ceb626` includes `src/core/fc_log.c`. |
| W8-14 | Missing compiler and linker hardening flags. Medium, `CMakeLists.txt`. | FIXED | Stack protector and stack clash probes at `CMakeLists.txt:119`, pie, relro, now, and noexecstack probes at `:129` to `:132`, applied through `fc_apply_hardening` at `:171` and `:193`. Integration confirmed the flags in the plain build tree. No assert pins the row. |
| W8-15 | `image_valid` size multiplication unchecked on 32-bit. Low, `src/filter/fc_filter.c:44`. | VERIFIED | Stride from `fc_image_stride_for_width` at `src/filter/fc_filter.c:45`, checked multiply and add at `:52`. Overflow test in `tests/test_filter_color.c` passed. No PoC verdict. |
| W8-16 | Encoder row-padding leak in PNG, plus missing `data_size` row validation in BMP, PPM, and JPEG. Low, `src/codec/fc_png.c`, `fc_bmp.c`, `fc_ppm.c`, `fc_jpeg.c`. | VERIFIED | Packed row bytes per row at `src/codec/fc_png.c:645`. Row checks at `src/codec/fc_png.c:567` and `:633`, `src/codec/fc_bmp.c:280`, `src/codec/fc_ppm.c:322`, and `src/codec/fc_jpeg.c:1423`. Encoder `data_size` tests in `tests/test_ppm_bmp.c`, `tests/test_png_deflate.c`, and `tests/test_jpeg.c` passed. Residual. The BMP and PPM check skips when height is 0. Both encoders validate dimensions later, so integration reads it as harmless. No PoC verdict. |
| W8-17 | CLI TOCTOU double-open, plus `parse_u32` accepts negatives. Low, `tools/fcimg.c`. | FIXED | Decode from the already-read buffer at `tools/fcimg.c:220`, memory variants for audio at `:348`, `parse_u32` rejects a non-digit first character at `:705`. Integration ran the negative argument leg live against the plain build `fcimg`, usage exit 2. The TOCTOU leg rests on code reading. |
| W8-18 | `fc_pool` alignment below `alignof(void*)`, plus double-release cycles the free-list. Low, `src/memory/fc_pool.c`. | VERIFIED | Effective alignment raised at `src/memory/fc_pool.c:169`. Bitmap test in release at `:260` ignores a block that is not in use. Tests in `tests/test_memory.c` passed. No PoC verdict. |
| W8-19 | Leak on OOM in `fc_container_wrap` when `data_owned` is set. Low, `src/video/fc_video.c`. | VERIFIED | Calloc failure path frees owned data at `src/video/fc_video.c:287`, parse failure path at `:300`. Owned-buffer leak balance test in `tests/test_video_core.c` passed. The calloc leg is code verified only, per integration. No PoC verdict. |
| W8-20 | Remux deletes a pre-existing output file on unsupported input. Low, `src/video/fc_mkv_write.c`. | VERIFIED | `output_opened` flag at `src/video/fc_mkv_write.c:365`, set after successful `fopen` at `:657`, remove only when set at `:673`. Pre-existing output preservation test in `tests/test_mkv_write.c` passed. No PoC verdict. |
| W8-21 | `open("/dev/dri/renderD128")` without `O_CLOEXEC`. Low, `src/gpu/fc_platform_backends.c` and `fc_vaapi.c`. | FIXED | `O_CLOEXEC` at `src/gpu/fc_platform_backends.c:99` and `src/gpu/fc_vaapi.c:2275`. No `renderD128` open without the flag remains under `src/gpu/`. Code and grep evidence only. |
| W8-22 | Minor wraparounds. h265 `i+4`, h264 bit depth signed overflow, `2u*num_units` wrap, avi truncation past 4 GiB, and `getenv("PDBG")` debug prints. Low, `src/video/fc_h265.c`, `fc_h264.c`, `fc_avi.c`. | FIXED | `i` above 12 rejected before `i+4` at `src/video/fc_h265.c:334`, subtraction form scans at `:674` and `:683`. Depth above 56 rejected at `src/video/fc_h264.c:734` and `:743`, `2*num_units` in uint64 at `:1054`. Sizes past `UINT32_MAX` fail at `src/video/fc_avi.c:1112` and following. No `PDBG` or `getenv` hit under `src/video/`, `src/core/`, `tools/`, or `include/`. The h265 and h264 legs have tests that passed. The AVI writer and `PDBG` legs rest on code reading and grep. |

Recovered `SECURITY_REVIEW2` rows. The reconstructed ranked table in
that file lists nine findings. Rows 1 to 3 are already in the register
as R11, R7, and R12. The rest had no register row in the wave 7
package, because the table was truncated then. They are listed here so
the register covers the recovered table. Statuses for findings 7 and 9
come from the recovery note in `docs/SECURITY_REVIEW2.md`, which says
both were fixed by the wave 7 bindings hardening pass. No wave 8 row
covers findings 4 to 6 or 8, so they stay open at the severities the
reconstructed table states.

| ID | Finding (reconstructed table, severity, reachable by) | Status | Evidence and where |
| --- | --- | --- | --- |
| S2-4 | Go concurrent `Close` race, documented in the wrapper. Low, programmer misuse. | Open | Reconstructed row 4 in `docs/SECURITY_REVIEW2.md`. Related to R12, but a race on one value rather than a copy double close. |
| S2-5 | Go `C.int(buf.len)` truncation for buffers over 2 GiB. Low, programmer misuse or huge inputs. | Open | Reconstructed row 5 in `docs/SECURITY_REVIEW2.md`. |
| S2-6 | Python wrapper exposes the raw `_ptr` constructor and searches the current directory when loading the library. Low, local misuse or library planting. | Open | Reconstructed row 6 in `docs/SECURITY_REVIEW2.md`. |
| S2-7 | Rust `build.rs` treated all of `$CC` as the program name. It failed closed on `CC="cc -O0"`, with no shell injection. Low, build environment only. | Fixed in wave 7 | Recovery note in `docs/SECURITY_REVIEW2.md`. |
| S2-8 | Vulkan host-code edges. Source validation, driver-supplied queue and device counts multiplied in plain `size_t`, and context-destroy ordering. Low, hostile or broken driver stack. | Open | Reconstructed row 8 in `docs/SECURITY_REVIEW2.md`. Overlaps R22 and R23, which stay open. Wave 8 finding 6 fixed the DLL loading leg in the same files, not these counts or the ordering. |
| S2-9 | All three bindings omitted `FC_ERR_CANCELED` (-11). Cosmetic, reachable by none. | Fixed in wave 7 | Recovery note in `docs/SECURITY_REVIEW2.md`. |

One summary row covers the rest of the overflow audit. Every other
site in the wave 5 table (52 sites read in depth) and the wave 6 table
(38 sites) came back safe, safe by argument, or verified with no open
item. That includes the MP4 timestamp helpers, the MKV tick conversion
through its checked multiply, AAC and MP3 decode offsets bounded by
the 256M frame cap, PNG row offsets bounded by the checked expected
size, resize and filter products through checked helpers, SIMD kernel
indexes clamped to checked plane counts, and the thread pool and
buffer arithmetic in wave 6. `OVERFLOW_AUDIT` also records no open
overflow in MP4 or deflate by reading. The register does not repeat
those rows because they are not findings. A reviewer who doubts a safe
by argument verdict can find the guard named in the audit table row.

### Completeness of this register

Complete for the body text of all four sources, with one narrowed hole
and two caveats. Wave 9 adds a fifth source, `docs/SECURITY_FIX_TODO.md`
with its wave 8 integration section, and the recovered rows in
`docs/SECURITY_REVIEW2.md`. Those rows follow the register table.

The hole was `docs/SECURITY_REVIEW2.md`. The file as the wave 7 package
read it ended inside its ranked findings table, at row 1, mid-word,
followed by a literal truncation marker. A recovery note appended by
the parent session after wave 6 now sits at the end of that file. It
reconstructs the findings table rows 1 to 9 from the reviewing agent's
final report, quoted in substance, and records that the deblocking
overflow was fixed in-tree during the review, finding 2 was later
closed by a coded versus cropped pixel cap, and findings 7 and 9 were
fixed by the wave 7 bindings pass. Finding 3, the Go double close in
row R12, remains a documented misuse only hazard. The original
per-finding detail beyond that agent report is not recoverable from
the repository. One line under the reconstructed table states that the
CABAC engine and the MKV write pts merge were reviewed and came out
clean. Detailed findings on CABAC, bindings, and Vulkan, if the
original table held them, are still not in this source beyond the
one-line rows. Treat CABAC and the binding detail beyond R12 as fresh
scope for the external reviewer, not as covered by an earlier pass. The
recovered rows are listed after the wave 8 rows below.

Caveat one. Status Open means no fix appears in these four documents.
A fix could exist in the tree from a later wave with no document
behind it. The external reviewer should check `git log` on the file
named in each open row before reporting it as still live.

Caveat two. Two claims in the `SECURITY_REVIEW` appendix were left
unverifiable in that review, clang-tidy counts and whether helgrind
ran elsewhere. Section 3.3 reruns tidy on `src/core` only. Neither
claim becomes a register finding. Both stay open questions for whoever
runs the full static analysis kit in section 2.5.

## 5. Acceptance criteria for the external review item

The Phase 11 checklist item reads: "Independent security review before
the 1.0 release" (`plans/phase-11-security-reliability.md`). It ticks
when all of the following artifacts exist in the repo. A summary of
this package does not count. A report by another project agent does not
count.

1. An external report file, added by the project after the reviewer
   delivers it. The file names the reviewer and their organisation,
   states that the reviewer is outside the project and did not write
   the code under review, and gives the date and the commit reviewed.
   A sensible path is `docs/EXTERNAL_REVIEW_REPORT.md`, next to this
   package. The exact path matters less than the file being in the
   repo where a release auditor can find it.
2. A scope statement in that report that matches section 1.1, or names
   every difference. GPU hardware branches and binding misuse may stay
   out of scope, but the report has to say so. Silence on an area reads
   as uncovered, not as passed.
3. Findings with evidence. Each finding carries a reproducing input or
   a code reference, a severity, and the reachability split from
   section 1.4, whether untrusted media reaches it or a programmer must
   misuse a wrapper. Areas with no finding say so explicitly, parser
   by parser. A global "looked fine" does not tick the item.
4. A kit execution record from the reviewer, following section 2.8.
   Build and ctest results, sanitizer configuration used, fuzz
   durations and final stats per target, tidy and cppcheck counts with
   scope and suppression file named, and the helgrind outcome or the
   reason it produced no evidence. Deviations from the kit are fine
   when the report names them.
5. An owner triage record tied to the report. Every external finding
   gets one of three dispositions, recorded in the repo: fixed, with
   the fixing commit or file and line; accepted risk, with the reason
   and the input conditions that keep it safe; or open, tracked with an
   owner. Findings that duplicate register rows in section 4 point at
   the row ID instead of opening a second entry. New findings get new
   IDs.
6. Disclosure closed. Any vulnerability the reviewer found went through
   the private advisory channel in `docs/SECURITY.md`, and the report
   states that no public exploit material shipped with it.

Current status. Not done. The two internal reviews are done, and both
say what they are. `SECURITY_REVIEW` maps the checklist item to itself
with the note that the reviewer is a same-project agent and that the
box ticks only with that note attached. The phase 11 status note says
an external pre-1.0 review is still outstanding and keeps the item
unticked. This package and the self-check in section 3 are preparation
by the project. They make the external review possible. They are not
evidence that it happened.

Verdict. Not tickable. The artifact that changes the verdict is the
external report file in item 1, with items 2 to 6 satisfied. Nothing
shorter does. In particular, a clean rerun of section 2 by a project
agent, a second internal review, or adoption of the register in
section 4 as closed does not tick the item.

Readiness notes for whoever hands this package out. Three known defects
in the package itself were listed here in wave 7, and none of them
substitutes for the external report. Wave 9 update on each. The
truncated ranked findings table in `docs/SECURITY_REVIEW2.md` has been
reconstructed from the reviewing agent's final report in a recovery
note appended to that file. The original per-finding detail beyond
that report is not recoverable, so section 4 still treats CABAC and
binding detail beyond row R12 as fresh scope. `cppcheck_suppressions.txt`
has landed at the repo root, so section 2.5 runs as written on a host
with a `cppcheck` binary. The stale `docs/SECURITY.md` passages listed
in row R30 are still open. `docs/SECURITY.md:360` still says two
libFuzzer targets live in `fuzz/`. Fix them so the reviewer audits the
code against current statements instead of chasing doc drift. Section 6
is the wave 9 readiness re-check and supersedes the wave 7 status
statements in sections 2.5, 3.4, and 5 where they differ.

## 6. Wave 9 readiness re-check

This section was added after wave 8. It reruns the cheap parts of the
kit from section 2, updates the register in section 4 with the wave 8
findings, and states what is still missing. It follows the rule in
section 3. This is an internal self-check against HEAD commit
`4ceb626`. It is not external evidence.

Method. The re-check ran on 2026-12-28 under
`flock /tmp/framecore-wave4.lock`, targeted, with no benchmarks. The
ctest runs used the existing plain Debug build at `/tmp/fc-w8-final`,
which holds `libframecore.a` and 51 registered tests. No new library
build was made for the test and fuzz steps. The tidy step configured a
fresh directory at `/tmp/fc-w9-ext/tidy-build` with Clang and
`CMAKE_EXPORT_COMPILE_COMMANDS=ON` to generate `compile_commands.json`
only. No targets were built in that directory. Standalone fuzz
harnesses were compiled in `/tmp/fc-w9-ext` against the existing
library.

One correction to the wave 9 tasking belongs here, because a reviewer
will check it. The tasking for this re-check described the wave 8
fixes as uncommitted in the working tree at HEAD `4ceb626`, with a
commit pending. That does not match the tree. `git log` shows HEAD as
`4ceb626` "Wave 8: security fixes for 22 external-review findings", and
`git show --stat HEAD` lists the fix files under `src/`, `tests/`, and
`tools/` in that commit. The register rows W8-1 to W8-22 below cite
that commit. Nothing in wave 9 was committed by this re-check.

### 6.1 What changed since the wave 7 package

Three of the defects named at the end of section 5 have moved.

First, `docs/SECURITY_REVIEW2.md` gained a recovery note. Its ranked
findings table rows 1 to 9 were reconstructed from the reviewing
agent's final report. The register gained rows S2-4 to S2-9 for the
recovered findings that had no row before, and rows R7, R8, and R12
were updated from the recovery note. The original detail beyond the
agent report is still not in the repo.

Second, `cppcheck_suppressions.txt` landed at the repo root, and
`docs/STATIC_ANALYSIS.md` records the full static analysis sweeps.
Section 2.5 was updated to match. The kit command there no longer
waits on a missing file.

Third, wave 8 fixed 22 findings from a teammate static review. The
register gained rows W8-1 to W8-22 with the final statuses from
`docs/SECURITY_FIX_TODO.md`, 17 VERIFIED and 5 FIXED. Eight older
register rows had their status or evidence updated where wave 8 or the
recovery note changed them. Those rows are R7, R8, R12, R13, R24, R25,
R27, and R28. Row R30 gained a note that the stale fuzzing passage in
`docs/SECURITY.md` is still there. The completeness note under the
register was rewritten for the recovery note. One stale statement
remains open by design. `docs/SECURITY.md:360` still says two
libFuzzer targets live in `fuzz/`, where three exist.

### 6.2 Kit self-check results, wave 9

#### ctest subset

```sh
flock /tmp/framecore-wave4.lock -c \
  'ctest --test-dir /tmp/fc-w8-final -R "video|audio|image|gpu" --output-on-failure'
```

Result. 11 of 11 tests passed, 0 failed, total test time 1.34 s. The
test names match the subset in section 3.1. The `fc_gpu_*` passes are
fallback and stub paths on this host. They are not GPU hardware
evidence, per section 1.3. The full 51 test suite did not rerun in
this re-check. The wave 8 integration run recorded 51 of 51 in the
plain build, 16 of 16 plus 3 of 3 targeted in ASan plus UBSan, 3 of 3
in TSan under `setarch x86_64 -R`, and 2 of 2 in the GPU-ON build. See
the integration section of `docs/SECURITY_FIX_TODO.md`.

#### Fuzz standalone seed replay

The corpus grew since section 3.2. `fuzz/corpus` now holds 186 seed
files plus `README.md`. The 36 original named seeds are still there.
Wave 7 and wave 8 campaigns merged back 150 grown hash named files,
50 with an `aud_` prefix, 50 with `img_`, and 50 with `vid_`.

Built three standalone harnesses in `/tmp/fc-w9-ext` against
`/tmp/fc-w8-final/libframecore.a`:

```sh
gcc -DFC_FUZZ_STANDALONE -fsanitize=address,undefined \
  -fno-sanitize-recover=all -g -Iinclude fuzz/fuzz_decoders.c \
  /tmp/fc-w8-final/libframecore.a -lm -pthread \
  -o /tmp/fc-w9-ext/fuzz_decoders_sa
gcc -DFC_FUZZ_STANDALONE -fsanitize=address,undefined \
  -fno-sanitize-recover=all -g -Iinclude fuzz/fuzz_audio.c \
  /tmp/fc-w8-final/libframecore.a -lm -pthread \
  -o /tmp/fc-w9-ext/fuzz_audio_sa
gcc -DFC_FUZZ_STANDALONE -fsanitize=address,undefined \
  -fno-sanitize-recover=all -g -Iinclude fuzz/fuzz_video.c \
  /tmp/fc-w8-final/libframecore.a -lm -pthread \
  -o /tmp/fc-w9-ext/fuzz_video_sa
```

Ran every seed file through every harness, under
`ASAN_OPTIONS=detect_leaks=1` and
`UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`, with a 20 second
timeout per run. The `README.md` file in the corpus directory was
skipped. Result. 186 seeds per harness, 558 runs in total, 558 exit 0,
0 failures. The all through all shape covers the format mapping in
section 2.4. Each of the 36 original seeds ran through the harness
that owns its format, along with the other two.

One limit must stay attached to this result. The library in
`/tmp/fc-w8-final` is a plain build. The sanitizer flags instrument
the harness translation unit only, not the library objects. This
replay proves the standalone kit mechanics and that all 186 seeds exit
clean through all three mains. It is not a sanitizer run inside
library code. The sanitizer fuzz evidence the project holds is the
manual full instrument campaign method in `docs/FUZZ_CAMPAIGN.md`,
most recently the wave 8 runs at 60 seconds per target with no crash,
leak, OOM, or timeout artifact. No libFuzzer timed run happened in
this re-check.

#### clang-tidy spot check on src/core

```sh
flock /tmp/framecore-wave4.lock -c \
  'cmake -S . -B /tmp/fc-w9-ext/tidy-build -DCMAKE_BUILD_TYPE=Debug \
     -DCMAKE_C_COMPILER=clang -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
   && clang-tidy -p /tmp/fc-w9-ext/tidy-build src/core/*.c'
```

Result. Exit 0. Zero `warning:` lines in user code for the two files
in `src/core` (`fc_error.c` and `fc_log.c`). The tidy log records 273
warnings generated for the first file and 759 for the second, then
states 760 warnings suppressed, 759 in non-user code and 1 by a NOLINT
comment. The count went up from the wave 7 spot check in section 3.3,
745 generated and 746 suppressed for the second file. `fc_log.c`
grew in wave 8 with the atomic logger globals in finding W8-13. The
user code count for this scope stays 0. This run covers `src/core`
only. It does not cover memory, thread, or any other directory.

#### cppcheck presence check

`cppcheck_suppressions.txt` exists at the repo root. It holds 165
lines. 84 of those lines are suppression entries, 79 `unusedFunction`
entries for public API functions and 5 glob entries for GCC SIMD
headers, as `docs/STATIC_ANALYSIS.md` section 2 records. The rest is
the header comment that describes the format. The recorded final
sweep in that document found no true positive in project code at
error, warning, portability, or performance severity, before or after
suppressions. It left 167 style findings and 118 information findings,
each classed in section 3 of that document.

No `cppcheck` run happened in this re-check. There is no `cppcheck`
binary on the PATH of this host, and the extracted copy under
`/tmp/cppcheck-root` that the wave 7 sweep used is gone. A reviewer
needs to install `cppcheck` or use the method in section 4 of
`docs/STATIC_ANALYSIS.md`. Section 2.5 gives the command to run once a
binary exists.

### 6.3 Package completeness checklist

Every path named in this section was checked with `ls` during the
wave 9 re-check. All of them exist except the external report, which
is supposed to be absent until a reviewer writes it.

| Package part | Where | Present |
| --- | --- | --- |
| Reviewer brief and scope | section 1.1 of this file | Yes |
| Threat model | section 1.2 of this file | Yes |
| Out of scope and rules of engagement | sections 1.3 and 1.4 of this file | Yes |
| Disclosure channel | section 1.4 here, plus `docs/SECURITY.md` private advisory route | Yes. No report email and no bounty. That gap is stated in both places. |
| Build and test kit | section 2.1 here | Yes |
| Sanitizer kit | section 2.2 here, `scripts/run_sanitizers.sh` | Yes, script present |
| Fuzz kit, timed runs | section 2.3 here, caveat in `docs/FUZZ_CAMPAIGN.md` | Yes |
| Fuzz kit, standalone replay | section 2.4 here, sources in `fuzz/fuzz_decoders.c`, `fuzz/fuzz_audio.c`, `fuzz/fuzz_video.c` | Yes |
| Seed corpus | `fuzz/corpus/`, 186 seeds, `fuzz/corpus/README.md` | Yes |
| Static analysis kit | section 2.5 here, `cppcheck_suppressions.txt`, `.clang-tidy`, record in `docs/STATIC_ANALYSIS.md` | Yes. The record file landed after wave 7. |
| Valgrind and helgrind kit | section 2.6 here, `docs/HELGRIND.md` | Yes, with the broken host pairing stated |
| Dependency scan kit | section 2.7 here, `.github/workflows/deps.yml`, `docs/DEPENDENCIES.md` | Yes |
| Prior-findings register | section 4 of this file, updated in wave 9 | Yes. 30 rows R1 to R30, 22 wave 8 rows W8-1 to W8-22, and 6 recovered rows S2-4 to S2-9. |
| Internal review sources | `docs/SECURITY_REVIEW.md`, `docs/SECURITY_REVIEW2.md` with recovery note, `docs/OVERFLOW_AUDIT.md`, `docs/FUZZ_CAMPAIGN.md`, `docs/SECURITY_FIX_TODO.md`, `docs/SECURITY_POC_RESULTS.md` | Yes, all present |
| Acceptance criteria | section 5 of this file | Yes |
| Wave 9 self-check record | section 6.2 of this file | Yes, internal only |
| External report | `docs/EXTERNAL_REVIEW_REPORT.md` | No. Absent, as expected. This is the artifact that ticks the item. |

### 6.4 Remaining external steps

The package is ready to hand out. These steps are the work that
remains, in order.

1. Assign an external reviewer. The reviewer must be outside this
   project and must not have written the code under review here. Give
   the reviewer a clone at a recorded commit, this package for the
   brief in section 1, the kit in section 2, and the register in
   section 4, plus `docs/SECURITY.md` for the policy and the handling
   rules.
2. The reviewer runs the full kit on their own machine. That means
   section 2.1 with the full ctest suite, not the subset from
   section 6.2. Section 2.2 through `scripts/run_sanitizers.sh`, or
   the configurations in that script by hand. Section 2.3 with timed
   libFuzzer runs per target, 60 seconds each as a smoke run and
   longer if they can, with the harness only instrumentation caveat
   in mind. Section 2.4 standalone replay over the 186 seeds. Section
   2.5 with `clang-tidy` over a scope they name, and `cppcheck` with
   `cppcheck_suppressions.txt`. Section 2.6 only on a host where the
   valgrind and glibc pairing works, with the reason stated if it
   produces no evidence. Section 2.7 is optional and cheap.
3. The reviewer files the report in the repo at
   `docs/EXTERNAL_REVIEW_REPORT.md`, or hands it to the project owner
   for that path. The report follows sections 2.8 and 5. It names the
   reviewer and their organisation, states that they are outside the
   project, and gives the date and the commit reviewed. It states a
   scope against section 1.1 and names every difference. Each finding
   carries a reproducing input or a code reference, a severity, and
   the reachability split from section 1.4. Areas with no finding say
   so parser by parser. The kit execution record lists tool versions,
   build flags, test counts, sanitizer settings, fuzz durations and
   final stats per target, and tidy and cppcheck counts with scope
   and suppression file named. Any vulnerability goes through the
   private advisory channel in `docs/SECURITY.md` first. No public
   exploit material ships with the report.
4. The project owner writes a triage record in the repo against that
   report. Each external finding gets fixed with a commit reference,
   accepted as risk with the reason and the input conditions that keep
   it safe, or left open with an owner. Findings that duplicate a
   register row point at the row ID in section 4 of this file, which
   now includes the W8 and S2 rows.
5. Only then does the Phase 11 item tick.

### 6.5 Readiness verdict

Ready to hand out. Not tickable.

The Phase 11 checklist item "Independent security review before the
1.0 release" ticks only when an external report file lands in the repo
and satisfies the criteria in section 5, items 1 to 6, with the owner
triage record that section 5, item 5 requires. This package alone does not
tick it. The wave 9 self-check in section 6.2 is a clean rerun of the
cheap kit steps by a project agent. Section 5 already states that a
clean rerun, a second internal review, or adoption of the register as
closed does not tick the item. That still holds. The external report
file at `docs/EXTERNAL_REVIEW_REPORT.md` does not exist today, and no
external reviewer has been assigned through this package.

## 7. Wave 10 readiness update

This section was added after the wave 9 re-check in section 6. It adds
wave 9 and wave 10 status rows to the register, records a fresh-clone
kit sanity check, and restates the readiness verdict. It is an
internal update by a project agent. It is not external evidence, and
section 5 does not count it toward the external review item.

Method. Reads, `ls`, and `grep` only, plus one syntax check,
`bash -n scripts/run_helgrind.sh`. No build, test, benchmark, or fuzz
run happened in this update. Two polled inputs had not landed at the
last poll on 2026-12-28 at 10:23 IST. `docs/STATIC_ANALYSIS.md` had no
wave 10 section, and `docs/FUZZ_CAMPAIGN.md` had no wave 9 section.
The rows below mark both as pending instead of guessing at results.
`scripts/run_helgrind.sh` landed during wave 10 and was present at
that poll. The syntax check passes. The script was not executed, per
the wave 10 rules.

### 7.1 Register rows added and updated

| ID | Finding or evidence item | Status | Evidence and where |
| --- | --- | --- | --- |
| W10-1 | Static analysis final evidence, wave 9. Whole-tree clang-tidy and cppcheck sweeps in `docs/STATIC_ANALYSIS.md` section 6. | Evidence recorded, with limits | Tidy reads 0 user-code warnings across all 102 C files under `src/` and `tools/` with GPU OFF and with GPU ON. The first wave 9 runs read 264 warnings OFF and 276 ON. Fixes in that pass brought both to 0. cppcheck final run reads 286 findings, 168 style and 118 information, and 0 at error, warning, portability, and performance severity. The preliminary run with no suppressions read 383, with every error, warning, and portability finding inside GCC's own SIMD headers and none in project code. Suppressions were regenerated to 87 `unusedFunction` entries plus 5 GCC header globs, with 0 unmatched. The `NOLINTNEXTLINE` recount in that section is 367 lines. A wave 10 recount with `grep -rn NOLINTNEXTLINE src tools` matched 367 at check time, then read 368 minutes later as other wave 10 agents edited the tree. Treat the live count as drifting and recount it on the reviewed commit. Limits that stay attached to the zero. Platform-guarded GPU bodies tidy as stubs on Linux in both configurations. The forced-Apple pass on `src/gpu/fc_metal.c` was not rerun, so its 17 bounded-copy notices and 2 include-cleaner false positives from section 1 of that document still stand. The Windows branch casts in `src/gpu/fc_vulkan.c` were applied by inspection and not compiled on this host. CI still runs tidy as `continue-on-error` with an empty `WarningsAsErrors`, so the zero is a recorded standard and not an enforced gate. `docs/STATIC_ANALYSIS.md` suggests ticking the Phase 11 static analysis item under its first reading, where warnings mean error and warning severity. That disposition belongs to integration. Under its second reading, where every severity counts, the item stays open until the classified style and information remainder is cleared by its owners. |
| W10-2 | Wave 10 narrowed static recheck, promised after the wave 9 GPU edits settled. | Pending | No wave 10 section exists in `docs/STATIC_ANALYSIS.md` at the last poll for this update. The file ends at its wave 9 assessment, which says to rerun both tidy sweeps once after the GPU owners' final edits land, since those files were moving during the early sweep. Until that recheck lands, cite W10-1 as the static evidence and name the rerun as still owed. Do not cite a wave 10 recheck as done. |
| W10-3 | Fuzz campaign results since wave 8. A wave 9 campaign section in `docs/FUZZ_CAMPAIGN.md` was expected from the wave 9 fuzz agent. | Pending for wave 9. Wave 8 evidence recorded | No wave 9 section exists in `docs/FUZZ_CAMPAIGN.md` at the last poll for this update. The latest recorded campaign there is wave 8, 60 seconds per target with the full instrument build and PoC inputs added as a second corpus. It found no crash, leak, OOM, or timeout artifact. Runs were 1,124,856 for decoders, 3,390 for audio, and 9,991 for video. Row R29 stays as the wave 6 record, and the wave 8 section extends the same clean pattern. Neither closes parser risk. The wave 9 campaign results are pending. A reviewer should use the section 2.3 commands and the full instrument build method in `docs/FUZZ_CAMPAIGN.md` on their own host, and record durations and final stats per section 2.8. |
| W10-4 | 32-bit build validation, wave 8 agent 17, in `docs/BUILD32.md`. Whether the wave 8 overflow fixes hold when `size_t` is 32 bits. | Recorded for six targets. One residual stays open | A real 32-bit build ran from an extracted sysroot, because the host has no multilib. All six requested targets built with zero warnings as ELF32 Intel 80386 binaries and exited 0. The targets are `fc_h264`, `fc_h264_p`, `fc_mp4`, `fc_mkv`, `fc_memory`, and `fc_png_deflate`. The wave 8 probes for findings 1, 2, and 12 passed at 32 bits. The one new residual is row R25, the bit reader `len * 8u` length test wrapping past a 512 MiB payload on 32-bit. `docs/BUILD32.md` ranks six further items below it, from caller-trusted P-decoder helpers to Windows 32-bit paths that stayed untested on this Linux host. The test binaries carry the extracted sysroot loader path, so they only run on the rig that built them. That is a test rig limit, not a code finding. R25 stays open for 32-bit builds. The 64-bit builds the project ships are unaffected. |
| W10-5 | Helgrind final verdict, waves 5 to 9, in `docs/HELGRIND.md`, plus the wave 10 runner script. | Closed as a host diagnosis. Open as helgrind evidence | No route produced a completed helgrind run with lock tracking on this host. Dynamic binaries abort at the first `pthread_join` under valgrind 3.18.1, 3.24.0, 3.26.0, and 3.28.1, with matched and mismatched debuginfo, and nested under qemu. A 29 line mini reproducer with no project code aborts the same way, which settles the cause on the host and glibc pairing. Static routes complete only by removing the pthread entry points helgrind intercepts. The wave 9 musl static runs ended with `ERROR SUMMARY` lines and exit 99, with every lockset empty. They prove nothing and the static route should not be retried. The race evidence the project holds is from other tools. DRD ran both thread pool binaries to completion in wave 7 with `ERROR SUMMARY: 0 errors from 0 contexts`. ThreadSanitizer ran clean in wave 2 and again in the wave 8 integration reruns, 3 of 3 targets under `setarch x86_64 -R`. `scripts/run_helgrind.sh` now wraps the rerun for a healthy host. It runs the mini gate first and exits 2 if the gate fails, without running the real binaries. It then builds `fc_thread_pool` and `fc_thread_pool_pipeline` in plain Debug and requires a clean summary and exit 0 from each. The script passed `bash -n` in this update. It was not executed. The external reviewer reruns it on a healthy host, mini gate first, per section 2.6 and the closing commands in `docs/HELGRIND.md`. |
| W10-6 | Kit staleness found and fixed in this file during wave 10. | Fixed in sections 2.4, 2.5, and 2.6 | Three stale items. Section 2.4 still said the corpus holds 36 seed files. It now states 186 seeds, the 36 originals plus 150 grown units, and tells the reviewer to replay the grown units as well as the named ones. Section 2.5 still said `cppcheck_suppressions.txt` holds 84 entries. It now states 92 entries, 87 `unusedFunction` plus 5 header globs, in a 192 line file. Section 2.6 gave manual helgrind commands only. It now names `scripts/run_helgrind.sh` and its mini gate as the first step, with the manual form kept below it. Section 6.2 keeps its wave 9 cppcheck presence counts as a dated record from before the regeneration in W10-1. The numbers in W10-1 and section 2.5 govern. Sections 3 and 6 are dated self-check records. They were not rewritten. |

Corrections to older rows from the wave 10 checks. Row R25 keeps
its wave 9 status. W10-4 adds the six passing 32-bit targets behind
it and leaves the `len * 8u` wrap open for 32-bit builds. Row R27
stays open as a process item. The wave 10 read of `CMakeLists.txt`
shows the fuzz targets still get `-fsanitize=fuzzer,address` on the
target only, at `CMakeLists.txt:376` to `:377`, and the fuzz workflow
configure step at `.github/workflows/fuzz.yml:43` to `:49` still does
not set `FC_SANITIZERS`. Row R28 stays partly closed. The corpus
merge is verified in W10-6 and section 7.2. The CI retention process
did not change. The upload steps in `.github/workflows/fuzz.yml`
still run only on failure. Row R30 keeps its documentation status.
`docs/SECURITY.md:360` still says two libFuzzer targets live in
`fuzz/` at this wave 10 check. Three targets exist. That passage
sits in `docs/SECURITY.md`, outside this file, so this update records
it and does not fix it.

### 7.2 Fresh-clone kit sanity check

Every input path and command target named in section 2 was checked
with `ls` or `grep` in this update. No build ran. The results:

| Kit item | Check | Result |
| --- | --- | --- |
| Sanitizer script | `ls scripts/run_sanitizers.sh` | Present and executable. |
| Helgrind script | `ls scripts/run_helgrind.sh`, then `bash -n scripts/run_helgrind.sh` | Present and executable. Syntax check passes with exit 0. Not executed. |
| Fuzz sources | `fuzz/fuzz_decoders.c`, `fuzz/fuzz_audio.c`, `fuzz/fuzz_video.c` | All present. |
| Fuzz target names | `CMakeLists.txt:365` to `:369` builds `fc_${_fuzz_name}` per source file. `.github/workflows/fuzz.yml:54` names the same three targets. | `fc_fuzz_decoders`, `fc_fuzz_audio`, and `fc_fuzz_video` match in both places. |
| Seed corpus | Count files under `fuzz/corpus/` | 187 files in total. 186 seeds plus `README.md`. 50 seeds carry an `aud_` prefix, 50 an `img_` prefix, and 50 a `vid_` prefix. |
| Workflows | `.github/workflows/fuzz.yml`, `deps.yml`, `perf.yml`, `ci.yml` | All present. The fuzz workflow runs 600 seconds per target and uploads artifacts only on failure. The deps workflow runs the OSV-Scanner command from section 2.7. The perf workflow exists, and benchmarks stay outside this kit per section 1.4. |
| Static analysis inputs | `.clang-tidy`, `cppcheck_suppressions.txt` | Both present at the repo root. The suppression file has 192 lines. Grep counts 87 `unusedFunction` entries and 5 header glob entries. |
| Scope files in section 1.1 | `ls` on each named source and header | All present, including `include/framecore/fc_h264_p.h` and the files under `src/gpu/`. |
| Tree counts used in this section | `ls include/framecore/*.h`, `find src -name '*.c'`, `find src tools -name '*.c'`, `grep -rn NOLINTNEXTLINE src tools` | 34 public headers, plus `framecore.hpp`. 101 C files under `src/`. 102 under `src/` and `tools/`. The wave 9 recount in W10-1 is 367 `NOLINTNEXTLINE` lines. The live count drifted to 368 during this update as other agents edited, so recount it on the reviewed commit. |
| Binding manifests for section 2.7 | `bindings/rust/Cargo.lock`, `bindings/go/go.mod` | Both present. No `go.sum` sits in the tree. The deps workflow lists it only as a watched path. |
| Helgrind test targets | `tests/test_thread_pool.c`, `tests/test_thread_pool_pipeline.c` | Both present. The script in section 2.6 builds the matching test binaries. |

One change landed during this check. `scripts/run_helgrind.sh` was
absent at the first poll in this update and present by the last one.
The counts above are from the last poll. If a reviewer clones a tree
without that script, section 2.6 still gives the manual commands from
`docs/HELGRIND.md`, and the mini gate rule in section 7.3 still
applies.

### 7.3 Readiness checklist and remaining external steps

Artifacts an external reviewer needs, checked in this update:

| Artifact | Where | Present |
| --- | --- | --- |
| Reviewer brief, threat model, and scope | Section 1 of this file | Yes |
| Verification kit, build through dependency scan | Section 2 of this file | Yes, with the wave 10 fixes in W10-6 |
| Prior-findings register | Section 4 of this file, plus W10-1 to W10-6 above | Yes |
| Policy and handling rules | `docs/SECURITY.md` | Yes, with the stale fuzzing passage in row R30 still open |
| Internal review sources | `docs/SECURITY_REVIEW.md`, `docs/SECURITY_REVIEW2.md`, `docs/OVERFLOW_AUDIT.md`, `docs/SECURITY_FIX_TODO.md`, `docs/SECURITY_POC_RESULTS.md` | Yes |
| Static analysis record | `docs/STATIC_ANALYSIS.md` | Yes. The wave 10 recheck row W10-2 is pending. |
| Fuzz campaign record | `docs/FUZZ_CAMPAIGN.md` | Yes through wave 8. The wave 9 section row W10-3 is pending. |
| 32-bit validation record | `docs/BUILD32.md` | Yes |
| Helgrind record and runner | `docs/HELGRIND.md`, `scripts/run_helgrind.sh` | Yes |
| Seed corpus and suppression file | `fuzz/corpus/`, `cppcheck_suppressions.txt` | Yes |
| External report | `docs/EXTERNAL_REVIEW_REPORT.md` | No. Absent, as expected. This is the artifact that ticks the item. |

Remaining steps are external. In order:

1. Assign a reviewer from outside the project who did not write the
   code under review. Hand over a clone at a recorded commit, this
   package, `docs/SECURITY.md`, and the records named in the table
   above.
2. Run the helgrind mini gate first on the review host, through
   `scripts/run_helgrind.sh` or the mini reproducer shape in
   `docs/HELGRIND.md`. If the mini aborts at the first join, that host
   produces no helgrind evidence. Record the reason and stop that leg.
   Only a host where the mini finishes clean runs the real binaries.
3. Run the full kit in section 2 on the review machine. Section 2.1
   with the full ctest suite. Section 2.2 through
   `scripts/run_sanitizers.sh`. Section 2.3 with timed libFuzzer runs
   per target, using the full instrument build method in
   `docs/FUZZ_CAMPAIGN.md` where coverage inside the library matters,
   and longer runs than the 60 second smoke form where time allows.
   Section 2.4 over all 186 seeds, grown units included. Section 2.5
   with tidy and cppcheck counts stated with their scope and the
   suppression file named. Section 2.6 only after step 2 passes.
   Section 2.7 is optional.
4. File the report at `docs/EXTERNAL_REVIEW_REPORT.md` following
   sections 2.8 and 5. It names the reviewer and their organisation,
   states that they are outside the project, and gives the date and
   the commit reviewed. Each finding carries a reproducing input or a
   code reference, a severity, and the reachability split from
   section 1.4. Areas with no finding say so parser by parser.
   Vulnerabilities go through the private advisory channel in
   `docs/SECURITY.md` first, and no public exploit material ships
   with the report.
5. Record owner triage in the repo against that report, one
   disposition per finding, pointing at existing register row IDs
   where a finding duplicates a row in section 4 or section 7.1.
6. Only then does the Phase 11 item tick.

The tickability statement from section 5 is unchanged. The item is
not tickable until an external report file exists at
`docs/EXTERNAL_REVIEW_REPORT.md` and satisfies section 5, items 1 to
6, with the owner triage record in item 5. This wave 10 update, the
wave 9 re-check, and any clean rerun by a project agent do not tick
it.

## 8. Wave 11 final package audit

This section was added after the wave 10 update in section 7. It is
the final path and count audit of the kit in section 2, it records
one locked self-check on an existing build, and it adds the triage
template at `docs/EXTERNAL_REVIEW_TRIAGE.md`. It is an internal
update by a project agent. It is not external evidence, and section 5
does not count it toward the external review item.

Method. Reads, `ls`, `grep`, and file counts only on 2026-12-28,
plus the one locked ctest run in section 8.2. HEAD at the audit poll
was `ab3b1af`, the wave 10 commit. The working tree carried
unrelated in-progress edits from other wave 11 agents at that poll,
outside the two files this section may change. A reviewer should
clone or check out a recorded commit and name that commit in the
report. No benchmark ran. No new library build was made in this
update.

### 8.1 Final audit of paths and counts

Every path named in the kit was checked with `ls` or a count in this
audit. Results:

| Kit item | Check | Result |
| --- | --- | --- |
| Sanitizer script | `ls scripts/run_sanitizers.sh` | Present and executable. |
| Helgrind script | `ls scripts/run_helgrind.sh` | Present and executable. Not executed in this update. The `bash -n` pass recorded in section 7 stands. |
| Seed corpus | Count files under `fuzz/corpus/` | 187 entries in total. 186 seed files plus `README.md`. The 36 original named seeds are 12 base files in three cuts each. The other 150 are grown units, 50 with an `aud_` prefix, 50 with `img_`, and 50 with `vid_`. |
| Fuzz sources | `fuzz/fuzz_decoders.c`, `fuzz/fuzz_audio.c`, `fuzz/fuzz_video.c` | All present. |
| Workflows | `.github/workflows/ci.yml`, `fuzz.yml`, `deps.yml`, `perf.yml` | All present. The fuzz workflow runs 600 seconds per target and uploads artifacts only on failure. The deps workflow runs OSV-Scanner with the unpinned fetch recorded in section 2.7. The perf workflow exists, and benchmarks stay outside this kit per section 1.4. |
| Suppression file | Line count and entry count on `cppcheck_suppressions.txt` | 192 lines. 92 non-comment entries, 87 `unusedFunction` entries and 5 glob entries for GCC SIMD headers. |
| Static analysis record | `ls docs/STATIC_ANALYSIS.md`, then read its last section | Present. Section 7 there is the wave 10 narrowed recheck. It has landed since section 7 of this file was written, so row W10-2 in section 7.1 is superseded as pending. The recheck covered the six GPU files wave 10 changed, read 0 warnings in its final stable pass, and made no code fixes. It did not rerun cppcheck, so the wave 9 cppcheck record in W10-1 stands. The limits in section 7 of that document still apply. GPU bodies tidy as stubs on Linux, the forced-Apple pass was not rerun, and CI tidy stays `continue-on-error`. |
| Fuzz campaign record | `ls docs/FUZZ_CAMPAIGN.md`, then list its section headings | Present, and still ends at the wave 8 section. No wave 9 section has landed. Row W10-3 in section 7.1 stays pending, unchanged by this audit. |
| 32-bit record | `ls docs/BUILD32.md` | Present. Row W10-4 in section 7.1 stands as written. |
| Fix and PoC sources | `ls docs/SECURITY_FIX_TODO.md`, `docs/SECURITY_POC_RESULTS.md` | Present. Final wave 8 statuses there are 17 VERIFIED, 5 FIXED, and 0 OPEN. |
| Other kit inputs | `ls` on each named file | Present. This includes `.clang-tidy`, `docs/SECURITY.md`, `docs/DEPENDENCIES.md`, `docs/HELGRIND.md`, `docs/API.md`, both binding manifests in section 2.7, both helgrind test sources, and `include/framecore/fc_h264_p.h`. |
| External report | `ls docs/EXTERNAL_REVIEW_REPORT.md` | Absent, as expected. This is the artifact that ticks the item. |

No governing count in section 2 needed a fix in this audit. Section
2.4 still states 186 seeds, section 2.5 still states 92 suppression
entries in a 192 line file, and section 2.6 still names
`scripts/run_helgrind.sh` with its mini gate first. All three match
the counts above. Sections 3, 6, and 7 are dated records and were not
rewritten. Where a dated record differs from this section, this
section and section 2 govern. One stale passage outside this file is
unchanged. `docs/SECURITY.md:360` still says two libFuzzer targets
live in `fuzz/`, where three exist. That sits in row R30 and still
needs its owner. The reviewer should trust the three fuzz sources
and section 2.3 over that passage.

### 8.2 Self-check, locked, existing binaries only

The named builds from earlier waves were absent at every poll in
this update. `/tmp/fc-w8-final` and `/tmp/fc-w10-final` did not
exist, and `/tmp/fuzzcamp2` did not exist. No new build was made to
replace them.

One existing build did exist in `/tmp`. Its cache names this repo as
the source directory, with a Debug build and `FC_WERROR=ON`, built
earlier on 2026-12-28. The locked subset ran against that build:

```sh
flock /tmp/framecore-wave4.lock -c \
  'ctest --test-dir /tmp/fc-w10-close -R "video|audio|image|gpu" --output-on-failure'
```

Result. 11 of 11 tests passed, 0 failed, total test time 1.61 s.
The test names match the subset in section 3.1. The full suite did
not rerun in this update, and the `fc_gpu_*` passes are fallback and
stub paths on this host, not GPU hardware evidence. This run proves
the section 2.1 subset command works on an existing build. It is not
a substitute for the full ctest run a reviewer owes under section
2.1 on the commit they record.

Fuzz standalone seed batch. Skipped. No `/tmp/fuzzcamp2` binaries
exist on this host, so no 20 seed batch ran through the video
harness in this update. No standalone harness was compiled to take
its place, per the wave 11 rules. Section 2.4 gives the compile and
replay commands for the reviewer, and `docs/FUZZ_CAMPAIGN.md` holds
the fully instrumented campaign method and its wave 8 results. No
libFuzzer timed run happened in this update either.

### 8.3 Triage template added

`docs/EXTERNAL_REVIEW_TRIAGE.md` did not exist at any poll in this
update, wave 10 agent 15 included. This wave creates it.

The template holds a report mapping block, a finding intake table
with ID, finding title, severity, location, status, fix commit, and
verification columns, and the status words a completed record should
use. It includes proposed response targets of 7 days for Critical,
30 days for High, and 90 days for Medium, with Low at best effort.
Those targets are labelled in the template as proposed policy for
maintainers to adopt. They are not in effect, and no other document
in the repo states them as current policy. The template also holds a
disclosure timeline with report received, acknowledged within a
proposed 72 hours, reproduced or ruled out, fix landed, fix verified,
and coordinated disclosure as separate dated steps. A worked example
row maps wave 8 finding 1, the Critical H.264 P-frame slice boundary
overflow in `src/video/fc_h264_p.c`, from the teammate static review
through the fix and the PoC verdict CONFIRMED-FIXED to commit
`4ceb626`, with the pre-fix base at `5058e92` plus the wave 8 start
working tree version of that file, as `docs/SECURITY_POC_RESULTS.md`
records.

### 8.4 Readiness verdict

Ready to hand out. Yes.

| Package part | State at this audit |
| --- | --- |
| Reviewer brief, threat model, and scope rules | Present, section 1 |
| Verification kit, build through dependency scan | Present, section 2, counts rechecked in section 8.1 |
| Prior-findings register | Present, section 4 plus wave 8, recovered, and wave 10 rows |
| Policy and handling rules | Present in `docs/SECURITY.md`, with the stale fuzzing passage in row R30 still open |
| Scripts named in the kit | `scripts/run_sanitizers.sh` and `scripts/run_helgrind.sh` both present and executable |
| Workflows named in the kit | `ci.yml`, `fuzz.yml`, `deps.yml`, and `perf.yml` all present |
| Seed corpus and suppression file | 186 seeds in `fuzz/corpus/`, 92 entries in `cppcheck_suppressions.txt` |
| Static, fuzz, helgrind, and 32-bit records | Present. Row W10-2 is closed by the wave 10 recheck in `docs/STATIC_ANALYSIS.md` section 7. Row W10-3 stays pending, as no wave 9 fuzz section has landed. |
| Triage template for the owner record | Present, `docs/EXTERNAL_REVIEW_TRIAGE.md`, created in this wave |
| External report | Absent, as expected |

Tickable. No. Unchanged from sections 5, 6.5, and 7.3.

The Phase 11 item "Independent security review before the 1.0
release" ticks only when an actual external report exists in the
repo at `docs/EXTERNAL_REVIEW_REPORT.md`, written by a reviewer
outside the project who did not write the code under review, and
satisfies section 5, items 1 to 6. That includes the completed owner
triage record in item 5, which the new template now gives maintainers
a shape to fill. This package, the triage template, and the internal
self-checks in sections 3, 6, 7, and 8.2 are preparation. None of
them is the external report, and none of them ticks the item.
