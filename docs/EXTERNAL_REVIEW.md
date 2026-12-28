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

The corpus holds 36 seed files, valid files plus `*_trunc` and
`*_trunc20` cuts of each, made with ffmpeg 7.0.2 on 2026-12-28.
`fuzz/corpus/README.md` lists how each seed was made. For a sanitizer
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

`cppcheck` with the suppression file at the repo root. The file is
prepared by a parallel wave 7 agent. It was still absent when this
package was written, after polling during the self-check in section 3.
Treat the run below as pending until `cppcheck_suppressions.txt`
exists in the clone.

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
| `cppcheck` | Not installed on this host, and `cppcheck_suppressions.txt` was absent at the root after polling through this session. The kit command in section 2.5 waits on the suppression file from the parallel agent. |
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
| R7 | H.264 coded size unbounded against cropped size. A stream can claim close to 262144 by 262144 coded pixels and crop to a tiny picture, so decode requests about 2^36 bytes through `calloc` and then `memset` forces the pages in. `SECURITY_REVIEW2` H1 caveat, medium for a service, low for a local CLI. | Open | The checked multiply computes the byte count and nothing compares it against a cap. Fix direction in both sources is to cap the coded pixel product before allocating. `OVERFLOW_AUDIT` wave 6 closes H1 on the wrap and does not record a coded-size cap. |
| R8 | H.264 crop offsets wrap in uint32 and the wrapped sum defeats the crop check, which turns a wrong picture into an out-of-bounds read shape. `OVERFLOW_AUDIT` H2, strengthening the `SECURITY_REVIEW` reading note. | Partially fixed | Crop sums now accumulate in uint64 and the check rejects sums at or past the coded size (`SECURITY_REVIEW2`, `OVERFLOW_AUDIT` wave 6). What remains is the `cl * 2u` store itself. An operand at or past 2^31 wraps to a small crop and yields a wrong picture, not an out-of-bounds read. Cosmetic residual. Clean fix named in the sources is to reject operands above half the coded dimension or widen the multiply to 64 bits. |
| R9 | H.264 4x4 inverse transform overflow. Clamped dequant values near 2e9 sum past `INT32_MAX` in int32 in the horizontal pass. Signed overflow, visible under UBSan. `OVERFLOW_AUDIT` H3. | Fixed | Working array and intermediates widened to int64, `fc_h264_idct_add4` at `src/video/fc_h264.c:1673` in `SECURITY_REVIEW2` numbering. DC Hadamard paths stay int32 on inputs bounded at 16384, which the audit argues cannot overflow. |
| R10 | Plain doubling growth without `fc_checked_mul_size`. Sites in `SECURITY_REVIEW`: MP3 scan table, H.264 NAL list, H.264 slice list, transcode frame array. `OVERFLOW_AUDIT` H4 covers the H.264 pair. | Fixed, except transcode which is safe by argument | MP3 scan growth uses checked multiplies with a 4,000,000 frame ceiling, `src/audio/fc_mp3.c:515`, `:938`, `:943` to `:969`, and the reservoir append uses checked add and doubling at `:2013` (verified in `OVERFLOW_AUDIT`, fixed in tree during that audit). H.264 NAL and slice lists use checked doubling (`SECURITY_REVIEW2` H4, `OVERFLOW_AUDIT` wave 6). Transcode frame array capacity is clamped to the 100,000 frame ceiling, so `OVERFLOW_AUDIT` marks it safe by argument. |
| R11 | H.264 deblocking step argument swapped between vertical and horizontal edges, plus a missing `<stdlib.h>` include for `abs`. The `fc_h264` test aborted under ASan against that snapshot. `SECURITY_REVIEW2` verdict and finding 1. | Fixed during the review | The owner fixed the swap and the include before the review finished, and the rebuilt test passes. `SECURITY_REVIEW2` records both states because the fix landed mid-review. |
| R12 | Go binding double close. Copying an `Image` or `AudioBuffer` value copies the C pointer, so two copies can each call `Close` on the same allocation. `SECURITY_REVIEW2` verdict. | Open | No fix is recorded in the four source documents. `plans/phase-11-security-reliability.md` repeats it as a finding of the second review. Section 1.3 asks the external reviewer to rule on whether the binding or the caller owns it. |
| R13 | PNG inflate runs to the global 512 MiB cap before the exact raster size check rejects the file. A small IHDR with a large IDAT allocates hundreds of megabytes that get thrown away. `SECURITY_REVIEW` reading issue and recommendation 4. | Open | Bounded by the 512 MiB global cap in `src/codec/fc_deflate.c:10`, with the exact check after inflation at `src/codec/fc_png.c:311`. No per-image expected-size cap before inflate is recorded in these sources. `OVERFLOW_AUDIT` verifies the expected size arithmetic and the exact match. It does not record a pre-inflate cap. |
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
| R24 | `src/video/fc_h264_p.c` motion vector index math had no audit verdict. The file was absent when `OVERFLOW_AUDIT` wave 6 ran, so its authors wrote that it needs a short pass when it lands. | Open | The file is in the tree now, with header `include/framecore/fc_h264_p.h`. No source document in the register set reviews its index math. The external reviewer picks it up fresh. |
| R25 | 32-bit residuals. H.264 and VP9 bit reader length tests multiply the buffer length by 8 in `size_t`, which wraps past a 512 MiB payload on 32-bit. `OVERFLOW_AUDIT` residual list item 2, beside H1. | Open for 32-bit builds | No guard recorded in these sources. The 64-bit builds the project ships are unaffected. A reviewer on a 32-bit target should either confirm a widened multiply or record it as a known 32-bit limit. |
| R26 | Theoretical wraps the audit argues away. Pool chunk counters increment unchecked (`src/memory/fc_pool.c:67`, `:152`), walker loop headers test `pos + 8u <= end`, resize adds 7 to a row count from a uint32 height in a hand-built image, thread pool cancel generation wraps only after `SIZE_MAX` cancels. `OVERFLOW_AUDIT` residual list and wave 6 table. | Accepted risk | Each row names the guard or the absurd input size that stops it first. Allocation failure stops the pool before its counters wrap. Hand-built images are outside the image contract. The audit lists the uint64-to-`size_t` casts in MKV and MP4 as safe only while the range test before each cast stays in place. A reviewer should flag any edit that removes one of those tests. |
| R27 | Fuzz instrumentation gap. The CMake fuzz build instruments the harness file only, so libFuzzer gets no coverage from library edges and UBSan never runs inside library code. Nightly 600 second runs are mostly blind until the library builds with the sanitizers. `FUZZ_CAMPAIGN` recommendation 1. | Open | Process item, not a code bug. `FUZZ_CAMPAIGN` proves the fully instrumented build method in its build section. Nothing in these sources records the CMake change landing. Section 2.3 carries the caveat so a reviewer does not mistake a CMake fuzz run for a coverage guided one. |
| R28 | Fuzz corpus churn and coverage. CI copies the 37 checked-in seeds into a fresh directory each run and uploads the grown corpus only on failure, so every night restarts from the same seeds. Audio and video were still adding new units at the 90 second cutoff. `FUZZ_CAMPAIGN` recommendations 3 and 4. | Open | Process item. The campaign suggests merging a minimised grown corpus back periodically. The grown corpora from that campaign sit under `/tmp/fuzzcamp/` and were not merged by any source in this set. |
| R29 | Fuzz campaign result itself. Three targets, 90 seconds each, fully instrumented library, `ASAN_OPTIONS=detect_leaks=1`, `UBSAN_OPTIONS=halt_on_error=1`. Decoders 2,056,433 runs, audio 11,128 runs, video 56,985 runs. No crash, leak, OOM, or timeout artifact. `FUZZ_CAMPAIGN`. | Closed, no finding | Clean result for that build, those seeds, and that duration. The document states plainly that it is not a proof the parsers are safe. Register it as evidence, not as a closure of parser risk. |
| R30 | Documentation corrections from the `SECURITY_REVIEW` appendix. Five claims in `docs/SECURITY.md` were inaccurate: transcode cap read as a memory bound (claim 18, row R15), Matroska depth cap wording (claim 20, row R17), Matroska sample table growing in proportion to input (claim 22), H.264 frame decode had no implementation (claim 27), and no container fuzz target with two targets total (claim 32). | Code superseded, documentation open | The code moved after the review. The MKV sample cap landed (R1). An H.264 implementation landed and is the subject of R6 to R11. A video fuzz target exists, and the workflow runs three targets. The `docs/SECURITY.md` passages still read stale on the file as reviewed for this package. The MKV section still says the table grows roughly in proportion with no `len + 1024` style guard, the H.264 section still says frame extraction is not landed, and the fuzzing section still describes two targets. An owner should update those passages. No code row hides behind this one. |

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

Complete for the body text of all four sources, with one hole and two
caveats.

The hole is `docs/SECURITY_REVIEW2.md`. The file on disk ends inside
its ranked findings table, at row 1, mid-word, followed by a literal
truncation marker. The version in git history has the same 178 lines
because the truncation was committed. Rows R11 and R12 and every H
row above come from the review verdict and body text before the table,
which survived. Anything that appeared only in table rows 2 and later
is gone from the repo. The review title promises CABAC, bindings and
Vulkan coverage, and the phase 11 status note says the second review
covered bindings, CABAC and the Vulkan path. Detailed findings on
those three areas, if the table held them, are not recoverable from
this source. Before the external review starts, the owner who holds
the original text should restore the table or confirm in writing that
the body text carries every finding. Until then, treat CABAC and the
binding detail beyond R12 as fresh scope for the external reviewer,
not as covered by an earlier pass.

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
in the package itself should be fixed before the handoff, and none of
them substitutes for the external report. Restore the truncated
ranked findings table in `docs/SECURITY_REVIEW2.md` or record that the
body carries every finding (section 4). Land
`cppcheck_suppressions.txt` at the repo root so section 2.5 runs as
written. Fix the stale `docs/SECURITY.md` passages listed in row R30,
so the reviewer audits the code against current statements instead of
chasing doc drift.
