# Release readiness, clean tree check

Date of this check is 2026-12-28. Verdict is not ready to tag.

A fresh clone of the committed tree does not build in full. The library
archive builds, but seven executables fail to link because two source
files in the main working tree were never committed. Tests and tools
that link in the main tree fail in the clone. Fix that first, commit
the fix, clone again, and rerun the full check in `docs/RELEASING.md`
step 4 before any tag.

## What was tested

Source is a clone, not the main working tree.

```sh
git clone file:///home/chinmay/ChinmayPersonalProjects/PixelForge /tmp/fc-relclone
git -C /tmp/fc-relclone rev-parse HEAD
# 5058e92a7b3667ad1e1b8a57ead1e9c5ecb6003e
# 5058e92 Wave 6: GPU backends, H.264 CABAC/deblocking, benchmarks, security hardening (110/130)
```

That is what a user cloning the remote today gets, apart from the
remote address itself. The clone origin is the local path used in the
command above. The main repository remote is
`https://github.com/chinmay-sawant/PixelForge.git`.

Uncommitted wave 7 changes in the main working tree are not in this
test. A clone only receives committed objects. Wave 7 work needs a
commit, then a new clone, then a rerun. Numbers below say nothing
about uncommitted files. Two wave 7 untracked files were present when
this check started, `benchmarks/bench_compare.c` and
`benchmarks/check_perf.py`, and other wave 7 edits landed in the main
tree while this check ran. None of them are in the clone.

The clone and all build output stay under `/tmp`. Nothing in the main
tree changed for this check except this file. Builds ran serialised
through `flock /tmp/framecore-wave4.lock` at `-j2`. No benchmark
executable was run. Benchmark targets were built only, and in the
clone they did not link.

Logs cited below. Paths are exact so each number can be checked.

- `/tmp/fc-relclone-clone.log`
- `/tmp/fc-relclone-configure-release.log`
- `/tmp/fc-relclone-build-release.log`
- `/tmp/fc-relclone-build-release-keepgoing.log`
- `/tmp/fc-relclone-ctest-N.log`
- `/tmp/fc-relclone-ctest-release.log`
- `/tmp/fc-relclone-configure-asan.log`
- `/tmp/fc-relclone-build-asan.log`
- `/tmp/fc-relclone-ctest-asan-subset.log`
- `/tmp/fc-relclone-install.log`
- `/tmp/fc-consumer.c`, `/tmp/fc-consumer.log`
- `/tmp/fc-consumer-status.c`, `/tmp/fc-consumer-status.log`
- `/tmp/fc-relclone-fcimg-help.log`, `/tmp/fc-relclone-fcimg-version.log`

Clone left in place at `/tmp/fc-relclone`. Install prefix is
`/tmp/fc-relclone-install`.

## Blocker, `src/core/` is ignored and uncommitted

This is the load bearing failure. Everything else sits behind it.

`.gitignore` line 29 is the bare word `core`:

```text
$ git check-ignore -v src/core/fc_error.c
.gitignore:29:core    src/core/fc_error.c
```

Git treats that pattern as a name at any depth. It matches the
directory `src/core/` as well as a core dump file at the root. So the
gitignore rule meant for crash dumps also hides real source.

Result in the main tree today:

- `src/core/fc_error.c` and `src/core/fc_log.c` exist on disk.
- `git ls-files src/core/` prints nothing. They are in no commit.
- `git status --short --ignored src/` reports `!! src/core/`.

Result in the clone:

- There is no `src/core/` directory at all.
- `nm /tmp/fc-relclone/build/libframecore.a | grep fc_status_str`
  prints nothing. The same check on the main tree library prints
  `T fc_status_str`.
- Five public symbols are missing from the cloned library.
  `fc_status_str`, `fc_log_set_level`, `fc_log_get_level`,
  `fc_log_set_file`, and `fc_log_write` are declared in the installed
  headers `fc_error.h` and `fc_log.h` and defined only in the two
  missing files.

A diff of source file lists between clone and main tree confirms the
scope. Aside from wave 7 files that are not committed yet, the only
committed-tree sources missing from the clone are those two files.

```text
> src/core/fc_error.c
> src/core/fc_log.c
```

Fix, for the maintainer to make in a release commit. This check made
no such fix, since its scope was one doc file.

1. Change `.gitignore` line 29 so it stops matching directories under
   `src/`. Anchoring it to the root, `/core`, keeps the crash dump
   meaning at the root only.
2. Add `src/core/fc_error.c` and `src/core/fc_log.c` to git and commit
   them with that gitignore change.
3. Clone the new HEAD into a fresh directory and rerun the whole
   release check. Do not reuse the build directories below.

## Results by configuration

| Configuration | Build result | Test result |
| --- | --- | --- |
| Release, GNU 11.4.0, benchmarks requested with `-DFC_BUILD_BENCHMARKS=ON` | Configure passed. Library built. Seven executables failed to link. First failure was at 61 percent in the plain build log. A keep-going build then mapped every failing target. | `ctest` ran once over the partial build. 47 passed, 4 not run, 0 failed, out of 51 registered. Exit code 8. |
| ASan plus UBSan, Clang 18.1.8, Debug, `-DFC_WERROR=ON` | Configure passed. Keep-going build. The same four test executables and `fcimg` failed to link. No warning-as-error failures appeared in the log. | Subset only, `-R 'gpu_vulkan\|h264\|mp3\|png'`. 6 passed, 0 failed. Exit code 0. |

## Release build detail

Commands, each run serialised with flock at `-j2`.

```sh
flock /tmp/framecore-wave4.lock -c 'cmake -S /tmp/fc-relclone -B /tmp/fc-relclone/build -DCMAKE_BUILD_TYPE=Release -DFC_BUILD_BENCHMARKS=ON'
flock /tmp/framecore-wave4.lock -c 'cmake --build /tmp/fc-relclone/build -j2'
flock /tmp/framecore-wave4.lock -c 'make -C /tmp/fc-relclone/build -j2 -k'
flock /tmp/framecore-wave4.lock -c 'ctest --test-dir /tmp/fc-relclone/build --output-on-failure'
```

The plain build stopped at `fc_error_log`. The linker reported
undefined references to `fc_status_str`, `fc_log_get_level`,
`fc_log_set_file`, `fc_log_set_level`, and `fc_log_write` from
`tests/test_error_log.c`. Log is
`/tmp/fc-relclone-build-release.log`.

The keep-going build in `/tmp/fc-relclone-build-release-keepgoing.log`
built everything else that can link and gives the full failing set.
Seven targets failed, all on `fc_status_str` except `fc_error_log`,
which also needs the four `fc_log_*` symbols.

- `fc_error_log` from `tests/test_error_log.c`
- `fc_gpu_verify` from `tests/test_gpu_verify.c`
- `fc_h265` from `tests/test_h265.c`
- `fc_thread_pool_pipeline` from `tests/test_thread_pool_pipeline.c`
- `fcimg` from `tools/fcimg.c`
- `fc_bench` from `benchmarks/bench.c`
- `fc_bench_simd` from `benchmarks/bench_simd.c`

47 test executables built. 51 tests are registered with CTest, 50 C
tests plus `fc_cpp_wrapper`. The listing is in
`/tmp/fc-relclone-ctest-N.log`, which also prints the four missing
executables before any test runs.

The single full `ctest` run is in `/tmp/fc-relclone-ctest-release.log`.

```text
92% tests passed, 4 tests failed out of 51
  12 - fc_error_log (Not Run)
  20 - fc_gpu_verify (Not Run)
  24 - fc_h265 (Not Run)
  44 - fc_thread_pool_pipeline (Not Run)
```

No test that built failed. That is a narrow statement. It covers 47 of
51 registered tests in a tree missing five public symbols. It does not
make the release build pass.

`libframecore.a` is present in the clone build at
`/tmp/fc-relclone/build/libframecore.a`, 951858 bytes, sha256
`d62d16c066445990c600eb3107f99f4ab3309938ed864a7f6212850931b85597`.
Presence of the archive is not proof the library is complete. The
`nm` check above shows it is not.

## Sanitiser spot check detail

Commands.

```sh
flock /tmp/framecore-wave4.lock -c 'CC=clang CXX=clang++ cmake -S /tmp/fc-relclone -B /tmp/fc-relclone/build-asan-ubsan -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS=address,undefined -DFC_WERROR=ON'
flock /tmp/framecore-wave4.lock -c 'make -C /tmp/fc-relclone/build-asan-ubsan -j2 -k'
flock /tmp/framecore-wave4.lock -c 'ctest --test-dir /tmp/fc-relclone/build-asan-ubsan -R "gpu_vulkan|h264|mp3|png" --output-on-failure'
```

Build log is `/tmp/fc-relclone-build-asan.log`. The failing targets
match the Release build minus the benchmark targets, since benchmarks
were off here. They are `fc_error_log`, `fc_gpu_verify`, `fc_h265`,
`fc_thread_pool_pipeline`, and `fcimg`. 37 undefined reference lines,
all from the same missing `src/core/` symbols.

Test log is `/tmp/fc-relclone-ctest-asan-subset.log`.

```text
fc_gpu_vulkan       Passed
fc_h264             Passed
fc_h264_p           Passed
fc_mp3              Passed    8.99 sec
fc_mp3_gapless      Passed
fc_png_deflate      Passed
100% tests passed, 0 tests failed out of 6
```

This spot check proves those six tests run clean under ASan and UBSan
in the clone, including `fc_mp3` at 8.99 seconds under sanitizers. It
does not prove the full sanitiser suite. `scripts/run_sanitizers.sh`
also runs a plain build, TSan, and MSan, and `docs/RELEASING.md` step 4
adds a standalone LSan build. None of those ran in this scoped check.
Record them as not run here, not as passed and not as skipped by a
missing Clang. Clang 18.1.8 is present.

## Install and consumer proof

Commands.

```sh
flock /tmp/framecore-wave4.lock -c 'cmake --install /tmp/fc-relclone/build --prefix /tmp/fc-relclone-install'
flock /tmp/framecore-wave4.lock -c '/tmp/fc-relclone/build/fcimg --help'
flock /tmp/framecore-wave4.lock -c '/tmp/fc-relclone/build/fcimg version'
cc -O2 -I/tmp/fc-relclone-install/include /tmp/fc-consumer.c \
  /tmp/fc-relclone-install/lib/libframecore.a -lm -pthread -o /tmp/fc-consumer
/tmp/fc-consumer
```

Install log is `/tmp/fc-relclone-install.log`, exit code 1.

```text
-- Installing: /tmp/fc-relclone-install/lib/libframecore.a
-- Installing: /tmp/fc-relclone-install/include/framecore/fc_jpeg.h
...
-- Installing: /tmp/fc-relclone-install/include/framecore/fc_accel.h
CMake Error at /tmp/fc-relclone/build/cmake_install.cmake:60 (file):
  file INSTALL cannot find "/tmp/fc-relclone/build/fcimg":
  No such file or directory.
```

What installed before the failure:

- `/tmp/fc-relclone-install/lib/libframecore.a`, same 951858 bytes
  and same sha256 as the build tree archive.
- 34 headers under `/tmp/fc-relclone-install/include/framecore/`,
  matching the 34 `.h` files in the clone source tree. The C++ wrapper
  header `framecore.hpp` is not matched by the install pattern `*.h`
  and did not install. Whether that is intended is a maintainer call.
  It is a fact of this install.

What did not install: `fcimg`, because it never linked.

`fcimg --help` and `fcimg version` both exit 127 with no such file.
Logs are `/tmp/fc-relclone-fcimg-help.log` and
`/tmp/fc-relclone-fcimg-version.log`. So the version output gate in
`docs/RELEASING.md` step 3 cannot be checked from a clean build today.

Consumer proof splits in two, and the split is the point.

`/tmp/fc-consumer.c` uses only symbols that exist in the cloned
library. It creates a 2 by 2 RGB24 image with `fc_image_create`, sets
and gets a pixel, destroys the image, and prints `PASS`. Compiled
against the installed headers and library only, it builds and runs.
Log `/tmp/fc-consumer.log` reads `compile_exit:0`, `run_exit:0`, `PASS`.

```text
PASS
```

`/tmp/fc-consumer-status.c` uses `fc_status_str`, declared at line 22
of the installed `fc_error.h`. It fails to link against the installed
library.

```text
/usr/bin/ld: /tmp/fc-consumer-status.c: undefined reference to `fc_status_str'
collect2: error: ld returned 1 exit status
```

Log is `/tmp/fc-consumer-status.log`, exit code 1.

Read together, the two consumers show that the install rules for the
library and headers work for the parts of the library that made it
into the commit, and that the installed package is still incomplete.
An installer who follows the installed `fc_error.h` gets a link
error. That is a broken v0.1.0 package even though one consumer
prints PASS.

## Gaps and limits of this check

- Wave 7 is excluded. The clone holds HEAD `5058e92` only. Wave 7
  fixes, new benchmarks, new docs, and any GPU or H.264 edits in the
  main working tree need their own commit and a fresh clone before
  they count for a release.
- The `src/core/` blocker needs a main tree fix and commit. After
  that commit the numbers above are stale and must be regenerated.
  Do not patch them by hand.
- GPU hardware was not verified here. `FC_ENABLE_GPU` is off by
  default in the clone CMake, and this check did not turn it on. The
  `fc_gpu_vulkan` test passed in both configurations above. Its pass
  in a default build, with the other backends behind the GPU option,
  is not evidence for working accelerated kernels on hardware. The
  tree documentation states the Vulkan compute path was verified on
  Lavapipe software Vulkan and the other backends, Metal, D3D12,
  VA-API, D3D11VA, VideoToolbox, and MediaCodec, are compile-checked
  or probed only with CPU fallback. The `fc_gpu_verify` test did not
  link in the clone, so this check adds no new GPU verification.
- AVX-512 and NEON claims stay as written in the tree docs. This host
  is x86_64 with GNU 11.4.0 and Clang 18.1.8. Nothing here ran an
  AVX-512 or ARM backend on hardware.
- Sanitiser coverage here is one spot check. The six ASan and UBSan
  tests above passed. The full `scripts/run_sanitizers.sh` set and the
  standalone LSan build from `docs/RELEASING.md` step 4 did not run.
  MSan also needs an instrumented libc to mean much, as the script
  and README note.
- Benchmarks were compile-only by instruction, and in practice they
  did not compile-link at all in the clone, since `fc_bench` and
  `fc_bench_simd` need `fc_status_str`. No benchmark ran, and no
  performance number in this file comes from a run.
- This check ran Release plus one sanitiser Debug subset. It did not
  run the plain Debug build with `FC_WERROR=ON` from `RELEASING.md`
  step 4, Windows, or macOS builds. Tree docs already say Windows and
  macOS are covered by CI only.

## Verdict against `docs/RELEASING.md`

The document was written against an older snapshot with no commits.
HEAD now exists, so some gates changed. The verdicts below use the
step numbers and gates from the cloned copy of that file.

| Step | Verdict today | Evidence |
| --- | --- | --- |
| 1. Confirm ticks for the target milestone | Partial | Counted in the clone with the step 1 grep loop. Total is 110 of 130. Phases 1 and 2 for a v0.1.0 target are 16 of 16, and Phases 3, 4, 5, 7, 8, and 10 are complete. Open items remain in Phase 6 at 8 of 9, Phase 9 at 6 of 12, Phase 11 at 10 of 12, and Phase 12 at 1 of 12. A v0.1.0 tag still needs the owner decision RELEASING.md describes, since the tree contains code for later milestones under a 0.1.0 version string. |
| 2. Update the changelog | Fail | `/tmp/fc-relclone/CHANGELOG.md` has only `## [Unreleased]` at line 15. There is no dated `[0.1.0]` section. The Unreleased text also still says there is no commit yet, which HEAD contradicts. |
| 3. Bump version in every hand synced copy | Partial | Every copy in the clone reads 0.1.0. CMake line 4, `tools/fcimg.c` line 28, `README.md` line 169, `docs/CLI.md` line 159, both hits in `docs/fcimg.1`, `docs/ABI.md` line 19, and `docs/VERSIONING.md` line 14 agree. If the target stays 0.1.0, sync passes. The gate that `fcimg version` prints the string from a fresh build fails because `fcimg` does not link in a clean tree. |
| 4. Run the full verification | Fail | Release build fails to link seven targets. Full `ctest` is 47 passed and 4 not run out of 51. Only a sanitiser subset ran here, 6 of 6. The plain Debug Werror build, full sanitiser script, and LSan build from step 4 did not run in this check. |
| 5. Commit the release | Not done | No release commit exists for this purpose. The `.gitignore` fix, the two `src/core/` files, a changelog split, and a version decision all still need to land in one reviewed change set first. The main tree also holds uncommitted wave 7 work, so it is not a clean release tree. |
| 6. Tag the release | Fail | `git tag -l` in the clone prints nothing. Tagging HEAD `5058e92` today would tag a tree that cannot build `fcimg` or four of its tests from a fresh clone. |
| 7. Publish the release notes | Not done | There is no [X.Y.Z] changelog section to copy, and no tag to publish notes for. |
| 8. Start the next Unreleased section | Not done | This follows a tag. It has not happened. The fresh Unreleased section step 2 requires does not exist as a post-release section yet. |

Gate summary from the Gates section of `RELEASING.md`:

- No tag before the first commit exists. That gate now passes in the
  narrow sense. HEAD `5058e92` exists. It does not rescue the tag,
  because the next gate fails.
- No tag from a dirty tree. Fails for any release cut from the main
  tree today. Uncommitted wave 7 changes are present, and `src/core/`
  is ignored rather than committed.
- No tag with a failing required test. Fails. Four tests cannot run
  in a clean build, and the Release build itself fails.
- No version mismatch. Passes on string inspection at 0.1.0. Fails on
  the required fresh build output check for `fcimg version`.
- No changelog, no tag. Fails. No dated release section exists.
- No performance claim without benchmark numbers. Holds here. This
  file claims no speed figure. Benchmark targets did not link in the
  clone and none ran.
- No new mandatory external multimedia dependency. No evidence of a
  breach in this check. The core build linked with only the system
  math and thread libraries the tree already uses. GPU code stayed
  behind `FC_ENABLE_GPU`, off in these builds.

## What unblocks a release

Order matters. Recheck in this order after each step.

1. Fix `.gitignore` line 29 and commit `src/core/fc_error.c` and
   `src/core/fc_log.c`.
2. Decide the target version with the owner. A tree at 110 of 130
   tasks with code through Phase 11 in part does not map cleanly onto
   a first v0.1.0 tag without a written exception or a different
   number.
3. Split `CHANGELOG.md` per step 2, sync any version copies that the
   decision changes per step 3, and fix the stale no-commit wording.
4. Commit wave 7 work that belongs in the release, or leave it out
   explicitly. The release tree must be clean apart from ignored
   build output.
5. Fresh clone of the new HEAD. Rerun Release build and full `ctest`,
   the full sanitiser set plus LSan per step 4, `fcimg --help` and
   `fcimg version`, install to a fresh prefix, and both consumer
   programs above. The `fc_status_str` consumer must link and run.
6. Only then tag, per steps 5 to 8.

Until step 5 passes on a clean clone, the honest readiness verdict
stays not ready. The 47 passing tests and the 6 passing sanitiser
tests show most of the tree works when the two missing files are
present on disk. They do not show that the committed tree works,
because the committed tree is what a release ships.
