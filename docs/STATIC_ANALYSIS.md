# Static analysis record

Consolidated evidence for the Phase 11 static analysis item ("run clang-tidy and cppcheck with a zero-warning policy"), recorded 2026-12-28. The short version lives in the appendix of `docs/SECURITY.md`. This file is the full record behind it, including the cppcheck suppression file at the repo root, `cppcheck_suppressions.txt`, and the exact commands to rerun both tools.

Tools used here: clang-tidy 18.1.8 and cppcheck 2.7 running from an extracted Ubuntu package, because this host has no system cppcheck install. The cppcheck sweep covered all 102 C files under `src/` (101) and `tools/` (1), with `--enable=all --inconclusive --std=c11`.

Bottom line first. No true positive was found in the final whole-tree cppcheck sweep. At error, warning, portability and performance severity the count in project code is zero, before and after suppressions. What remains is style and information output, classified in section 3 below. Every clang-tidy slice with a recorded run is at zero on its normal Linux configuration. The open ends are narrower than the headline suggests. Section 5 states exactly what is left and what it would take to close each item.

One caveat applies to everything below. Other wave 7 agents were still editing GPU and `fc_h264_p` files while the sweeps ran, so counts for those files describe the tree at sweep time (final cppcheck run finished 2026-12-28 03:06 IST) and line numbers there will drift as those edits settle. None of the 79 public API suppression entries sits in a file that moved during the sweeps.

## 1. clang-tidy status by slice

The repo config `.clang-tidy` enables `bugprone-*`, `clang-analyzer-*`, `misc-*` and `performance-*`, minus `bugprone-easily-swappable-parameters`, `misc-no-recursion` and `misc-use-anonymous-namespace`. `WarningsAsErrors` is empty, so a tidy run exits 0 even when it reports findings, and the CI clang-tidy job in `.github/workflows/ci.yml` is `continue-on-error`. Tidy reports today. It does not fail a build.

The wave 4 baseline for `src/core`, `src/memory` and `src/thread` was 62 warnings (2 core, 42 memory, 18 thread, run 2026-12-28 against a scratch build). The wave 5 and wave 6 sweeps then cleared each owned slice. The recorded state, from the wave 6 sweeps and the `docs/SECURITY.md` appendix updated after wave 6:

| Slice | Recorded result | Source |
| --- | --- | --- |
| `src/core`, `src/memory`, `src/thread` | 0 warnings | Wave 5 spot-check on `src/core/*.c` already read zero user-code warnings, down from the wave 4 baseline of 62 across the three directories |
| `src/image`, `src/codec`, `src/filter`, `src/simd` | 0 warnings | Wave 6 sweep, each directory owned and reported separately |
| `src/audio`, `src/video`, `src/gpu`, `tools` | 0 warnings in the owned wave 6 pass | Wave 6 sweep. One file, `src/gpu/fc_vulkan_compute.c`, went from 107 warnings to 0 in that pass (45 implicit pointer conversions, 36 insecure API notices, 18 include-cleaner, 7 garbage-value, 1 sizeof). See `docs/GPU_VULKAN_KERNELS.md`. |

Three qualifications sit on top of that table.

First, suppressions. The tree carries 220 `NOLINTNEXTLINE` lines in `src/` and `tools/`, all per-line and all covering three checks: 204 for `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling` (known-size `memset`, `memcpy` and `fprintf` calls), 13 for `misc-include-cleaner` (headers that arrive through another public header) and 3 for `bugprone-reserved-identifier` (feature test macros such as `_POSIX_C_SOURCE`). Recount any time with `grep -rn NOLINTNEXTLINE src tools | wc -l`.

Second, `src/gpu/fc_metal.c`. The Linux stub configuration reports 0 warnings. A forced-`__APPLE__` pass, which defines the Apple branch against Linux headers to type-check it, reports 17 `insecureAPI` notices on bounded copies and 2 `misc-include-cleaner` false positives (`pthread_once_t`, `pthread_mutex_t` from the wave 7 lock). The header is included directly in the same branch and the checker does not credit it under the forced define on a Linux header set. The wave 7 section of `docs/GPU_METAL.md` records this in detail and states that no real warning was suppressed. So zero for that file means zero on the Linux build, with notices only in a configuration this host cannot build for real.

Third, wave 7 GPU edits. The GPU files were still being edited during this sweep, so there is no recorded per-file tidy run for the newest state of `src/gpu/fc_d3d11va.c`, `fc_d3d12.c`, `fc_mediacodec.c`, `fc_metal.c`, `fc_vaapi.c`, `fc_videotoolbox.c` and `fc_vulkan_compute.c` in the tree yet. The tidy result for those edits is owed by the agent that owns them and lands with integration. Until it does, tidy-zero for the GPU slice means the wave 6 state, not the wave 7 edits. Everything outside `src/gpu/` and the private H.264 header was static during the sweep and the zero readings above apply as written.

## 2. cppcheck method and suppression file

The sweep ran cppcheck 2.7 over all 102 files in one whole-program invocation, with the GCC 11 include directory on the path. That `-I` flag matters. Without it, cppcheck cannot see the SIMD headers and those translation units get checked against incomplete declarations. With it, the SIMD headers themselves produce findings, which is one of the two reasons the suppression file exists.

A preliminary run with no suppressions came first. The suppression file was then generated from it, and a second run with `--suppressions-list=cppcheck_suppressions.txt` is the final sweep. Section 4 gives both commands verbatim.

### How the suppression file was generated

`cppcheck_suppressions.txt` holds 84 entries, in two blocks.

The first block has 79 `unusedFunction` entries pinned to file and line. The generator parsed the 33 public C headers in `include/framecore/` (excluding the private `fc_h264_p.h` and `framecore.hpp`) for `fc_*` function names, giving 206 names, then found their non-static definitions in `src/**/*.c`, giving 219 sites. The 13 extra sites are the Windows thread variants in `src/thread/fc_thread_win.c`, which define the same names as the POSIX file. A whole-program scan of a library with no `main` in `src/` flags every public function that nothing in `src/` or `tools/fcimg.c` calls, because the real callers are downstream users and the test suite. The preliminary run flagged 79 of the 219 sites. Those 79 are the entries in the file, each with the function name in a trailing comment.

The other 140 sites are called from other `src/` files or from `tools/fcimg.c`, so they need no entry. Shipping entries for them anyway would add 140 `unmatchedSuppression` lines to every run and buy nothing. This is a deliberate deviation from a naive "one entry per public function" file, and the arithmetic is recorded here so integration can check it: 206 names, 219 sites, 79 flagged, 140 already called. Regenerating means rerunning the preliminary scan and keeping the intersection, as the header comment in the suppression file describes. Entries are pinned to definition lines, so they go stale when code moves. That fails safe. The finding reappears and the stale entry shows up as unmatched.

Two properties of cppcheck 2.7 shaped the file, both verified on this host with a two-line test file. The symbol form does not work. `unusedFunction:fc_foo` left the finding in place, so file and line are the only option. Glob patterns in the file part do work, which the second block uses. The parser also aborts on blank lines and on bare `#` comment lines with "Failed to add suppression. No id.", so the file contains neither. Every line carries text.

There is no global `unusedFunction` suppression, on purpose. A blanket entry would hide genuinely dead static helpers, which is the one thing this check is good for in a library. The 10 non-public `unusedFunction` findings in the final sweep (listed in section 3) stay visible for exactly that reason.

The second block has 5 entries for GCC's own SIMD headers, each scoped to one header file by glob: `uninitvar` and `selfAssignment` for `xmmintrin.h` and `emmintrin.h`, and `invalidPointerCast` for `xmmintrin.h`. With the GCC include path, those headers produce 10 findings inside the headers themselves, from their `__Y = __Y` builtin idiom and incompatible pointer casts in inline wrappers. None of the 10 is in project code. The globs match only those two header paths, so the same ids in project files would still report.

## 3. cppcheck counts

Preliminary run (no suppressions) reported 396 findings, and the final run with the suppression file reported 285. The drop of 111 breaks down exactly. The 5 header globs removed the 10 system header findings (3 `uninitvar`, 3 `selfAssignment`, 4 `invalidPointerCast`). The 79 public API entries removed 79 `unusedFunction` findings. Owner edits that landed in the working tree between the two runs removed the other 22 findings (21 `unusedStructMember` in `src/gpu/fc_vaapi.c` and 1 `unusedFunction` in `src/gpu/fc_mediacodec.c`, neither of which the suppression file touches). 10 + 79 + 22 = 111, and the `unmatchedSuppression` count in the final run is 0, so every one of the 84 entries matched at least one finding.

Severity counts:

| Severity | Preliminary | Final |
| --- | ---: | ---: |
| error | 3 | 0 |
| warning | 3 | 0 |
| portability | 4 | 0 |
| performance | 0 | 0 |
| style | 268 | 167 |
| information | 118 | 118 |
| Total | 396 | 285 |

Final counts by check id: `toomanyconfigs` 99, `unusedStructMember` 94, `unreadVariable` 33, `variableScope` 29, `ConfigurationNotChecked` 18, `unusedFunction` 10, `knownConditionTrueFalse` 1, `missingIncludeSystem` 1.

The error, warning and portability findings in the preliminary run were all inside `/usr/lib/gcc/x86_64-linux-gnu/11/include/xmmintrin.h` and `emmintrin.h`. Project code scored zero at those severities before any suppression. That is the load-bearing fact in this table.

What remains, class by class:

`unusedStructMember` (94, style). 88 in `src/gpu/fc_vulkan_compute.c`, 3 in `src/gpu/fc_videotoolbox.c`, 3 in `src/gpu/fc_mediacodec.c`. These are fields of local mirror structs that have to match platform type layouts. The fields are not read on Linux, where the real backends are stubs or probes. Deleting fields to satisfy cppcheck would break the layout the mirror exists to preserve, so these stay until the GPU owners decide otherwise.

`unreadVariable` (33) and `variableScope` (29, both style). Assignments whose value is never read and variables declared wider than their use, mostly loop counters and index variables in codec and kernel code. Counts are identical in both runs, so nothing here is new. These are the kind of finding a cleanup pass clears file by file. They are not defects, and they were left visible rather than suppressed per line.

`unusedFunction` (10, style). None is a public API function. Four are the private H.264 test API in `src/video/fc_h264_p.c` (`fc_h264_p_probe_first_row`, `fc_h264_decoder_create`, `fc_h264_decoder_destroy`, `fc_h264_decode_frame_with_ref`), declared in `include/framecore/fc_h264_p.h` and called only from `tests/test_h264_p.c`. Five are SIMD kernel entry points (`fc_k_crc32_avx2`, `fc_k_crc32_avx512`, `fc_k_crc32_neon`, `fc_k_crc32_sse2` in their `fc_k_crc_*.c` files, and `fc_k_resize_v_f32` in `src/simd/fc_k_resize_dispatch.c`), declared in the internal `src/simd/` headers and called from `tests/test_simd_crc.c` and `tests/test_simd_resize.c`. The tenth, `fc_k_resize_v_f32_scalar` in `src/simd/fc_k_resize_scalar.c`, is a dispatch fallback that `fc_k_resize_sse2.c`, `fc_k_resize_avx2.c` and `fc_k_resize_avx512.c` call from architecture configurations cppcheck did not select (it checks 12 configurations per file by default). Every one of the 10 has a caller in the tests or in an unselected configuration. None is dead code, but none belongs in this suppression file either, because the fix is an owner decision about scan scope (include `tests/`, or mark test-only entries), not a suppression. Owners are the H.264 private header and SIMD areas.

`knownConditionTrueFalse` (1, style). `src/video/fc_h264.c:1372`, where `next > 0u` is redundant next to `pos = next` and `pos > header_pos`. Harmless, and arguably defensive. Style only.

Information findings (118) are not suppressed and do not count as warnings. `toomanyconfigs` (99) records that cppcheck checked 12 of the 68 or so configurations per file. Passing `--force` would check all of them at roughly eight times the runtime, mostly exercising system header combinations. `ConfigurationNotChecked` (18) is the same story inside system headers. `missingIncludeSystem` (1) is a single meta line reporting that cppcheck could not find every system include file on this host. The GCC include path covers what the project needs.

True positive verdict: none. The movers between the two runs were suppressions and other agents' edits, and every remaining finding is accounted for above with a mechanism, not a shrug. If a future sweep produces an error or warning finding in a project file, that is new and should be treated as a defect until proven otherwise.

## 4. Rerunning both tools

### cppcheck, as run here

This host has no system cppcheck, so 2.7 was fetched as packages and unpacked to `/tmp/cppcheck-root`. The extracted binary alone does not run. It was compiled looking for its config files under `/usr/lib/x86_64-linux-gnu/cppcheck`, and a plain run fails with `failedToLoadCfg`. The wave 6 runs solved this with a small wrapper that bind-mounts the extracted config directory into place inside a user namespace. Recreate both pieces with:

```sh
mkdir -p /tmp/cppcheck-root
cd /tmp/cppcheck-root
apt-get download cppcheck libtinyxml2-9 libz3-4
for d in ./*.deb; do dpkg-deb -x "$d" .; done
```

```sh
#!/bin/bash
# /tmp/run-cppcheck-final.sh
mkdir -p /tmp/ov-upper /tmp/ov-work
exec unshare -rm bash -c '
mount -t overlay overlay -o lowerdir=/usr/lib/x86_64-linux-gnu,upperdir=/tmp/ov-upper,workdir=/tmp/ov-work /usr/lib/x86_64-linux-gnu || exit 99
mkdir -p /usr/lib/x86_64-linux-gnu/cppcheck
mount --bind /tmp/cppcheck-root/usr/lib/x86_64-linux-gnu/cppcheck /usr/lib/x86_64-linux-gnu/cppcheck || exit 99
export LD_LIBRARY_PATH=/tmp/cppcheck-root/usr/lib/x86_64-linux-gnu
exec /tmp/cppcheck-root/usr/bin/cppcheck "$@"
' _ "$@"
```

On a host with cppcheck installed from the distro, skip the wrapper and call `cppcheck` directly with the same arguments. The sweep itself:

```sh
find src tools -name '*.c' | sort > /tmp/fc-c-files.txt
GCCINC=$(gcc -print-file-name=include)
bash /tmp/run-cppcheck-final.sh --enable=all --inconclusive --std=c11 \
  --template='{file}:{line}:{column}: {severity}: {message} [{id}]' \
  --suppressions-list=cppcheck_suppressions.txt \
  -Iinclude -I"$GCCINC" $(cat /tmp/fc-c-files.txt) 2> cppcheck-final.txt
```

Findings go to stderr and progress chatter to stdout, hence the redirect. cppcheck exits 0 with style findings present, so judge the run by the counts:

```sh
for s in error warning portability performance style information; do
  printf '%s %s\n' "$s" "$(grep -c ": $s: " cppcheck-final.txt)"
done
grep -c unmatchedSuppression cppcheck-final.txt
```

Expect 0 unmatched on an unchanged tree, 0 at error and warning severity, and about 285 lines total (167 style, 118 information) as of 2026-12-28. Runtime was 5 to 7 minutes single-threaded on this host. To regenerate the suppression file, rerun the same command without `--suppressions-list` into a preliminary file, then keep only the `unusedFunction` sites whose names are declared in the public headers. The generation steps are spelled out in the header comment of `cppcheck_suppressions.txt`. Two warnings on the invocation. Per-slice scans over a subset of files will flag more public functions and report entries outside the slice as unmatched, so the whole-tree command above is the reference. And keep blank lines and bare `#` lines out of the suppression file, since cppcheck 2.7 aborts on them.

### clang-tidy

No extraction trick is needed here, since clang-tidy 18.1.8 is installed on this host. The build must export a compile database, and any cmake configure on this host goes through the shared build lock:

```sh
flock /tmp/fc-build.lock cmake -S . -B build-tidy -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=clang -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
clang-tidy -p build-tidy $(find src tools -name '*.c' | sort) 2> tidy-final.txt
grep -c ': warning:' tidy-final.txt
```

The repo `.clang-tidy` restricts reporting to user code (`HeaderFilterRegex` on `include/framecore/`, `SystemHeaders: false`), and the "Suppressed ... warnings" summary line accounts for the rest. A zero user-code warning count is `grep -c ': warning:'` reading 0. The CI equivalent configures with `-DFC_RUN_CLANG_TIDY=ON` instead, which runs tidy during the build. It is `continue-on-error` in `.github/workflows/ci.yml`, so it reports without failing.

## 5. Zero-warning assessment

The Phase 11 item asks for static analysis "with a zero-warning policy". That phrase admits two readings, and they give different answers, so both are stated here and the tick decision is left to integration.

Under the reading where warnings mean cppcheck error and warning severity (with portability and performance alongside them), the policy is met for cppcheck. Project code scored zero at those severities in the preliminary run, before any suppression file existed. The suppression file only removes public API false positives at style severity and findings inside GCC's own headers. It hides no error or warning finding in project code, and it cannot, since none of its entries names those ids for project paths.

Under the reading where every severity counts, the policy is not met, and this file exists partly to say so plainly. The final sweep leaves 167 style and 118 information findings. Each class has a stated reason in section 3 and a named owner area. Clearing them is ordinary cleanup work for those owners (unread variables, variable scopes, mirror struct fields, the 10 test-only or configuration-gated functions), not a suppression exercise. Suppressing them wholesale to reach a textual zero would destroy the signal the next sweep needs.

For clang-tidy the position is slice by slice. Every directory with a recorded wave 5 or 6 run is at zero on its normal Linux configuration, with 220 per-line `NOLINTNEXTLINE` suppressions covering known-size memory calls, transitive includes and feature test macros. Two items remain open. The `fc_metal.c` forced-Apple configuration reports 17 bounded-copy notices and 2 checker false positives, in a configuration that only exists to type-check the Apple branch on Linux. And the newest wave 7 edits under `src/gpu/` have no recorded tidy run yet. Their owner's per-file results need to land before the GPU slice can be called zero. CI also still does not fail on tidy findings, so the policy is currently a recorded standard rather than an enforced gate.

Suggested disposition for integration: tick the item under the first reading once the GPU owner's tidy report for the wave 7 edits is in, with the style and information remainder, the metal forced-configuration notices and the non-failing CI job recorded here as known, owned follow-ups. Under the second reading the item stays open until the section 3 classes are cleared by their owners. Either way, nothing in this record was fixed by hiding it.

## 6. Wave 9 final sweep

Recorded 2026-12-28. Times below are IST on this host. This section replaces a narrowed wave 9 note that was drafted while the full sweeps were still running. The full sweeps finished, and their results are the record here.

Setup. Two compile databases were configured under the shared build lock, both with clang and exported compile commands. `/tmp/fc-w9-static-off` has `FC_ENABLE_GPU=OFF` (the default) and `/tmp/fc-w9-static-on` has `FC_ENABLE_GPU=ON`. Both tidy sweeps covered the same 102 C files under `src/` (101) and `tools/` (1). GPU backend files owned by other wave 9 agents were read only in this pass. Their counts below are observations at sweep time, and the final tidy runs at 10:14 (OFF) and 10:18 (ON) describe the tree at those times. GPU agents were still landing edits early in the sweep window, so a rerun after integration settles is still worth doing.

### clang-tidy counts

The first wave 9 runs, before any fixes in this pass, reported 264 user-code warnings with GPU OFF and 276 with GPU ON. The only config difference was `src/gpu/fc_vulkan.c` in the ON build (8 `bugprone-multi-level-implicit-pointer-conversion` and 4 `insecureAPI` notices). GPU OFF counts by check were `misc-include-cleaner` 120, `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling` 87, `bugprone-implicit-widening-of-multiplication-result` 40, `bugprone-branch-clone` 7, `bugprone-not-null-terminated-result` 4, five analyzer singletons, and one `bugprone-suspicious-include`. By file, the OFF warnings sat in `src/video/fc_h264.c` (91), `src/audio/fc_flac_encode.c` (47), `src/video/fc_mp4.c` (34), `src/video/fc_h264_p.c` (31), `src/video/fc_mkv_write.c` (30), `src/codec/fc_deflate.c` (24), `src/gpu/fc_mediacodec.c` (4), `src/codec/fc_jpeg.c` (1), `src/core/fc_log.c` (1) and `src/memory/fc_pool.c` (1). The 4 `fc_mediacodec.c` include-cleaner notices were resolved by that file's owner during the sweep, with direct `fc_error.h` and `fc_image.h` includes. Every other GPU backend file read zero at both the first runs and the final runs, subject to the platform-guard limit in the assessment below.

Fixes in editable files:

- Direct includes for `misc-include-cleaner` (116 notices): `<stddef.h>`, `<stdint.h>`, `fc_audio.h` and `fc_error.h` in `fc_flac_encode.c`; `<stddef.h>`, `<stdint.h>`, `fc_buffer.h` and `fc_error.h` in `fc_deflate.c`; `<stddef.h>`, `<stdint.h>`, `fc_error.h`, `fc_image.h` and `fc_video.h` in `fc_h264.c`; `fc_image.h` in `fc_h264_p.c`; `<stdint.h>`, `fc_error.h` and `fc_video.h` in `fc_mkv_write.c`; `fc_error.h` and `fc_video.h` in `fc_mp4.c`.
- Per-line `NOLINTNEXTLINE` for `insecureAPI` at 91 known-size `memset` and `memcpy` sites, in the bare per-line form the tree already uses: 22 in `fc_flac_encode.c`, 5 in `fc_deflate.c`, 1 in `fc_pool.c`, 25 in `fc_h264.c`, 19 in `fc_h264_p.c`, 3 in `fc_mkv_write.c`, 12 in `fc_mp4.c` and 4 in `fc_vulkan.c` (GPU ON only). One further cast and suppression pair was applied to the Windows branch of `fc_vulkan.c`, which this Linux host does not compile.
- Implicit widening (40): `(size_t)` casts on the flagged index multiplications in `fc_flac_encode.c` (8 expressions) and on the `ctx->mb_w` grid multiplications and PCM bitpos advance in `fc_h264.c` (15), `(ptrdiff_t)` casts on the 21 deblocking `pix[... * xs]` offsets in `fc_h264.c`, and `(size_t)` casts on the two PCM advances in `fc_h264_p.c`.
- Branch clones (7): the Annex B start-code tests in `fc_h264.c` and `fc_h264_p.c` merged into one condition each (short-circuit order preserved, so the 4-byte check still runs before any `data[3]` read), the identical left and top neighbour reads in the CABAC luma and chroma CBF helpers merged into single conditions, and the two CABAC termination branches in `fc_h264.c` merged into one exclusive-or condition.
- `fc_mp4.c` (4): the `bugprone-not-null-terminated-result` notices on the four `memcpy(expected, "avcC", 4u)` style writes carry a combined per-line suppression next to the `insecureAPI` one. The destination is a 4-byte box type, not a C string, so there is nothing to terminate.
- `fc_jpeg.c` (1): removed a dead store (`status = FC_OK` after the serial IDCT fallback, overwritten unconditionally before any read).
- `fc_log.c` (1): `clang-analyzer-valist.Uninitialized` on the POSIX `vfprintf` is a false positive, reproduced and documented here because the per-line suppression is new. `va_start` initializes the list before either branch. Moving `va_start` into each branch, moving it next to the `vfprintf` calls, and renaming the variable all still warned in a multi-file run, while a single-file run stayed clean. Any preceding translation unit except `fc_error.c` triggered it, which points at checker state leaking across files in one clang-tidy process. Both `vfprintf` lines now carry a per-line suppression with a comment.
- `fc_h264_p.c` (1): `bugprone-suspicious-include` on the documented `#include "fc_h264.c"` trick carries a per-line suppression. The comment above the include already explains why the copy exists.
- `fc_h264_p.c` (3 analyzer notices): the two motion-compensation `tmp` arrays are now zero-initialized. The analyzer explored a path where the fill loops never run and then read the arrays. With the arrays defined, the garbage-value notices are gone. The fill loops write every row the readers use when the block size is positive.
- `fc_vulkan.c` (8, GPU ON): explicit `(void *)` and `(const void *)` casts on the four `memcpy` calls that copy `dlsym` results into function pointer variables.

Final tidy result: 0 user-code warnings across all 102 files with GPU OFF (finished 10:14) and 0 with GPU ON (finished 10:18, on a completed rerun after one attempt was killed at file 63 of 102). Per-file reruns of `fc_h264.c`, `fc_h264_p.c`, `fc_h265.c` and `fc_vulkan.c` in both configurations also read 0 after the cppcheck fixes below.

Suppression recount for the tree (`grep -rn NOLINTNEXTLINE src tools | wc -l`): 367 lines, up from the 220 counted in wave 7. By check: 342 pure `insecureAPI`, 4 combined `insecureAPI` and `bugprone-not-null-terminated-result`, 13 `misc-include-cleaner`, 5 `bugprone-reserved-identifier`, 2 `clang-analyzer-valist.Uninitialized` and 1 `bugprone-suspicious-include`. Wave 9 added the last three groups and the combined mp4 lines. The rest of the growth since wave 7 came with the wave 8 and wave 9 code landed in between.

### cppcheck counts

cppcheck 2.7 was present again only as an extracted package. It was recreated with the `apt-get download` and `dpkg-deb -x` steps in section 4, plus the same user-namespace wrapper script. A first preliminary run with `-j2` produced no `unusedFunction` findings at all, which does not match the reference invocation. The counts below come from single-threaded runs with the section 4 arguments, which is the invocation the suppression file was built for.

Preliminary run, no suppressions, after the tidy fixes above: 383 findings. Error 3, warning 3 and portability 4, all inside GCC's `xmmintrin.h` and `emmintrin.h`. Performance 0. Style 255, information 118. Project code scored zero at error, warning, portability and performance severity before any suppression, same as wave 7.

Final run, with the regenerated `cppcheck_suppressions.txt`: 286 findings. Style 168, information 118, and 0 at every other severity. The `unmatchedSuppression` count is 0. The drop from preliminary is 97, which breaks down as 87 `unusedFunction` entries matched plus the 10 system-header findings removed by the 5 glob entries. 383 - 97 = 286, and style drops 255 - 87 = 168. Nothing else moved.

Suppression file regeneration. The wave 7 file held 79 entries pinned to wave 7 definition lines. Wave 8 and wave 9 edits moved 30 of those definitions, so the old pins had gone stale and would have reported as unmatched. All 79 pins were refreshed to the lines flagged in the wave 9 preliminary run. Six public names were added because wave 8 added their declarations and downstream callers only: `fc_aac_decode_file`, `fc_deflate_decompress`, `fc_zlib_decompress`, `fc_flac_decode_file`, `fc_mp3_decode_file` and `fc_wav_decode_file`. Two test-only decoder entry points were added per the wave 9 brief, with the test-only caller noted in the file: `fc_h264_decoder_create` and `fc_h264_decoder_destroy` in `src/video/fc_h264_p.c`, called only from `tests/test_h264_p.c`. Total entries: 87, plus the unchanged 5 system-header globs.

The `fc_gpu_*` entry points in `fc_mediacodec.c` and `fc_videotoolbox.c` did not flag `unusedFunction` in the whole-tree run. Their callers in `fc_accel.c` and `src/video/fc_video_pipeline.c` are in the same scan, so no entries were added for them. That was verified, not assumed.

Two new cppcheck style findings in editable code were fixed in code rather than suppressed. In `fc_h265.c`, the `log2_max_pic_order_cnt_lsb > 16` check after `i + 4` was dead because the `i > 12u` check above it already bounds the sum and prevents wraparound, so the dead check was removed. In `fc_h264_p.c`, cppcheck flagged the first-slice bound check against `total_mb64` as an unsigned-less-than-zero condition. The check was redundant: the same condition already requires `first_mb` to be 0 and `total_mb64` to be nonzero and within 32 bits. The redundant clause was removed and the loop checks for later slices kept. A third new item, `duplicateCondition` at `src/filter/fc_resize.c:436`, was left visible. The wave 8 comment above it explains the guard: the first `status == FC_OK` block does not assign `status`, so the second identical test is what keeps an uninitialized scratch plane out of the vertical pass when pool init failed. It is intentional, not a defect.

Final cppcheck counts by check id: `unusedStructMember` 93, `unreadVariable` 34, `variableScope` 31, `unusedFunction` 8, `duplicateCondition` 1, `knownConditionTrueFalse` 1 (style, 168 total); `toomanyconfigs` 99, `ConfigurationNotChecked` 18, `missingIncludeSystem` 1 (information, 118 total).

What remains, class by class. `unusedStructMember` (93) sits in GPU-owned mirror structs: 88 in `src/gpu/fc_vulkan_compute.c`, 3 in `src/gpu/fc_videotoolbox.c` and 2 in `src/gpu/fc_mediacodec.c`. These fields match platform layouts and are unread on Linux. They stay with the GPU owners, as in wave 7. `unreadVariable` (34) and `variableScope` (31) are the same cleanup classes as wave 7, still left visible rather than suppressed. `unusedFunction` (8) is the deliberate remainder: `fc_h264_p_probe_first_row` and `fc_h264_decode_frame_with_ref` in `src/video/fc_h264_p.c` (test-only callers in `tests/test_h264_p.c`), and the six simd kernel and dispatch entry points `fc_k_crc32_avx2`, `fc_k_crc32_avx512`, `fc_k_crc32_neon`, `fc_k_crc32_sse2`, `fc_k_resize_v_f32` and `fc_k_resize_v_f32_scalar`, called from tests or from architecture configurations this scan does not select. `knownConditionTrueFalse` (1) is the wave 7 leftover at `src/video/fc_h264.c:1403` (`next > 0u` next to `pos = next`), harmless and still visible. Information findings are the `toomanyconfigs` and system-header configuration notes from section 3, unchanged in kind.

### Verification for the touched files

Locked builds (`flock /tmp/framecore-wave4.lock`, `-j2`) and test runs for the files changed in this pass, all passing with exit 0: `fc_flac_encode` (67 checks), `fc_flac` (92), `fc_png_deflate`, `fc_jpeg`, `fc_error_log`, `fc_memory` (166 checks), `fc_h264`, `fc_h264_p`, `fc_mkv_write` (115 checks), `fc_mp4`, and `fc_h265` (33 checks) from the GPU OFF build; `fc_gpu_vulkan` (full pass, including the wave 7 deep validation block) from the GPU ON build. No benchmarks were run.

### Wave 9 assessment

For clang-tidy, the wave 7 open item is closed on this host. The wave 7 edits under `src/gpu/` and the private H.264 copy now sit inside whole-tree runs that read zero in both GPU configurations, and the 12 wave 9 warnings in the GPU ON build (`fc_vulkan.c`) are fixed. Three limits remain on that zero. The Metal, D3D11VA, D3D12, VideoToolbox and MediaCodec bodies sit behind Apple, Windows or Android guards, so a Linux host tidies their stub paths in both configurations. The forced-Apple `fc_metal.c` pass from section 1 was not rerun here and still stands as recorded there (17 bounded-copy notices and 2 checker false positives in a configuration built only to type-check the Apple branch on Linux). And the Windows branch casts in `fc_vulkan.c` were applied by inspection, not compiled. CI also still runs tidy as `continue-on-error` with an empty `WarningsAsErrors`, so the zero is a recorded standard, not an enforced gate. That wiring is unchanged in this pass.

For cppcheck, under the first reading in section 5 (warnings mean error and warning severity, with portability and performance alongside), the policy is met. Project code scored zero at those severities in the preliminary run, before suppressions, and zero in the final run. The suppression file removes only public and test-only API false positives at style severity plus findings inside GCC's own headers. Under the second reading (every severity counts), the policy is not met: 168 style and 118 information findings remain, each classified above with an owner. The style remainder is 168 against 167 in wave 7. The mix moved a little: `duplicateCondition` is new, the two new condition findings in `fc_h265.c` and `fc_h264_p.c` were fixed in code, and the visible `unusedFunction` remainder fell from 10 to 8 after the two decoder entries were suppressed. Clearing the remainder is owner cleanup work, not a suppression exercise.

Suggested disposition for integration: tick the Phase 11 static analysis item under the first reading, with the tidy-zero evidence above for both GPU configurations, and record as known follow-ups the non-failing CI tidy job, the forced-Apple metal notices, the platform-guarded GPU bodies that Linux cannot tidy for real, and the cppcheck style and information remainder. Rerun both tidy sweeps once after the GPU owners' final edits land, since those files were moving during the early part of this sweep. Under the second reading the item stays open until the classified remainder is cleared by its owners.

## 7. Wave 10 narrowed recheck

Recorded 2026-12-28, 10:22 to 10:27 IST. Scope was narrowed per user direction after the wave 9 time complaints. No full-tree sweep ran in this pass, and cppcheck did not rerun. The wave 9 cppcheck evidence in section 6 stands as the cppcheck record: 0 findings at error and warning severity in the final run, with the suppression file at `cppcheck_suppressions.txt` (87 `unusedFunction` entries plus 5 system-header globs).

Scope and method. A process check at 10:22 found no clang-tidy or cppcheck process running, so no stray wave 9 sweep was still going. The working tree was clean at that moment. Wave 10 edits to the GPU files landed during this pass, between 10:23:29 and 10:24:33, so the changed-file list comes from `git status --porcelain` snapshots at 10:22, 10:24 and 10:26. Intersected with this pass's file list (`src/gpu/fc_metal.c`, `fc_d3d12.c`, `fc_vaapi.c`, `fc_d3d11va.c`, `fc_videotoolbox.c`, `fc_mediacodec.c`, `fc_vulkan_compute.c`, `fc_accel.c` and `src/video/fc_h264_p.c`), the wave 10 changes were six files: `fc_metal.c`, `fc_d3d12.c`, `fc_vaapi.c`, `fc_d3d11va.c`, `fc_videotoolbox.c` and `fc_mediacodec.c` (652 insertions and 87 deletions across the six at the 10:26 snapshot). `fc_vulkan_compute.c`, `fc_accel.c` and `fc_h264_p.c` had no wave 10 change in the working tree, so this pass did not recheck them. Their wave 9 full-sweep results in section 6 stand.

Tidy runs used the wave 9 GPU OFF compile database at `/tmp/fc-w9-static-off`, under the shared lock (`flock /tmp/framecore-wave4.lock`), and covered only the six changed files. A first pass at 10:24:44 read the files while their last edits were 11 to 75 seconds old, so it counts as a count-only reading. A final pass at 10:26:45 reran the same six files after every mtime was at least 129 seconds old and unchanged through the run. No warning appeared in either pass, so this pass made no code fixes and no NOLINT additions.

| File | Warnings, first pass 10:24 | Warnings, final pass 10:26 | Fixes in this pass |
| --- | ---: | ---: | --- |
| `src/gpu/fc_metal.c` | 0 | 0 | none needed |
| `src/gpu/fc_d3d12.c` | 0 | 0 | none needed |
| `src/gpu/fc_vaapi.c` | 0 | 0 | none needed |
| `src/gpu/fc_d3d11va.c` | 0 | 0 | none needed |
| `src/gpu/fc_videotoolbox.c` | 0 | 0 | none needed |
| `src/gpu/fc_mediacodec.c` | 0 | 0 | none needed |

Compile verification. This pass edited no translation unit, only this file. As a check on the six checked files, each one was compiled syntax-only with `gcc -Werror -fsyntax-only` from the wave 9 compile commands, under the shared lock, in both configurations (`/tmp/fc-w9-static-off` and `/tmp/fc-w9-static-on`). All 12 checks exited 0 at 10:26:52, with every source mtime unchanged through the run. Compile only. No test or benchmark ran.

Assessment, updated. The tree-wide tidy position is now the wave 9 full sweep (0 warnings across 102 files with GPU OFF and GPU ON, section 6) plus this narrowed recheck of the files wave 10 changed, which read 0 in the final stable pass. Every slice with a recorded run remains at zero on its normal Linux configuration. The limits from section 6 still apply and this pass does not close any of them. The Metal, D3D11VA, D3D12, VideoToolbox and MediaCodec bodies sit behind Apple, Windows or Android guards, so the Linux tidy runs above checked their stub paths. The forced-Apple `fc_metal.c` pass was not rerun. CI still runs tidy as `continue-on-error`, so the zero stays a recorded standard rather than an enforced gate. Counts describe the tree at the snapshot times above. If the GPU files move again after 10:26, their tidy state needs one more narrowed pass, not a full-tree sweep.

## 8. Wave 11 narrowed recheck

Recorded 2026-12-28, from 18:59 to 19:04 IST. Scope was narrowed per user direction. No full-tree sweep ran in this pass. cppcheck did not rerun, per that direction, so the wave 9 cppcheck evidence in section 6 stands as the cppcheck record. No test or benchmark ran.

Scope and method. A process check at the start found no clang-tidy or cppcheck process running. The working tree was clean at that moment and all eight files below were hours past their last edit by mtime. Two first passes ran then, GPU OFF and GPU ON, and both read 0 on all eight files. While this pass was still running, edits from other wave 11 agents landed in six of the files between 18:59:49 and 19:00:54 (`fc_metal.c`, `fc_d3d12.c`, `fc_vaapi.c`, `fc_d3d11va.c`, `fc_videotoolbox.c` and `fc_mediacodec.c`). `fc_vulkan_compute.c` and `fc_accel.c` did not move. That made the first passes count as readings of the earlier tree, so this pass waited and reran everything. The final runs at 19:03 came after the newest mtime was 152 seconds old and unchanged through the runs, and the counts below are from those final runs. The wave 9 compile databases at `/tmp/fc-w9-static-off` and `/tmp/fc-w9-static-on` no longer existed, so this pass configured fresh ones under the shared lock (`flock /tmp/framecore-wave4.lock`), both with clang and exported compile commands: `/tmp/fc-w11-static-off` with `FC_ENABLE_GPU=OFF` and `/tmp/fc-w11-static-on` with `FC_ENABLE_GPU=ON`. Tidy ran sequentially, one file per invocation, under the same lock.

### clang-tidy counts

GPU OFF and GPU ON each read 0 on all eight files in the final runs, before any fix. No warning appeared in either configuration, so this pass made no code fixes and no NOLINT additions. Counts before and after are therefore the same numbers.

| File | GPU OFF warnings | GPU ON warnings | Fixes in this pass |
| --- | ---: | ---: | --- |
| `src/gpu/fc_metal.c` | 0 | 0 | none needed |
| `src/gpu/fc_d3d12.c` | 0 | 0 | none needed |
| `src/gpu/fc_vaapi.c` | 0 | 0 | none needed |
| `src/gpu/fc_d3d11va.c` | 0 | 0 | none needed |
| `src/gpu/fc_videotoolbox.c` | 0 | 0 | none needed |
| `src/gpu/fc_mediacodec.c` | 0 | 0 | none needed |
| `src/gpu/fc_vulkan_compute.c` | 0 | 0 | none needed |
| `src/gpu/fc_accel.c` | 0 | 0 | none needed |

Forced-Apple recheck, `fc_metal.c` only. With time left after both Linux configurations, this pass reran the forced pass on that one file, using the GPU ON compile database with `--extra-arg=-D__APPLE__` and `--extra-arg=-fblocks` (`FC_GPU_ENABLED` is already in that database). The final run at 19:03, on the current file, reported 21 warnings and no other check fired: 19 `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling` notices and the same 2 `misc-include-cleaner` false positives as before (`pthread_once_t` and `pthread_mutex_t` near the top of the Apple branch, not credited under the forced define on Linux headers). The bounded-copy count has moved from the 17 recorded in wave 10 to 19. The sites checked in this pass are the same class as before, copies bounded by `sizeof` a pointer, `memset(&params, 0, sizeof(params))`, or a packed row length into a staging allocation sized for the source. Following the earlier waves, this pass added no suppression for them. A first forced attempt that passed defines after `--` dropped the include path and errored out, so it does not count as a result. The 19 plus 2 above comes from the `--extra-arg` runs, which exited 0.

Compile verification. This pass edited no translation unit, only this file. As a check on the eight checked files, each one was compiled syntax-only with `-Werror -fsyntax-only` from the compile commands, under the shared lock, in both configurations. The final run at 19:03, on the current files, exited 0 on all 16 checks. Compile only. Nothing ran.

Assessment, updated. This pass is a regression check, not a new tick. The static analysis item was already ticked by the parent session on the wave 9 evidence. What this pass adds is narrow. The wave 10 and wave 11 edits to these eight GPU files did not break the tidy zero on Linux, in either GPU configuration, and the `-Werror` compiles agree. Config coverage for this pass is exactly that: tidy on eight files with GPU OFF and with GPU ON, syntax-only `-Werror` compiles of the same eight in both configurations, and one forced-Apple tidy run on `fc_metal.c`. Nothing else was swept. The limits from sections 6 and 7 still apply. The Metal, D3D11VA, D3D12, VideoToolbox and MediaCodec bodies sit behind Apple, Windows or Android guards, so both Linux tidy runs checked their stub paths. The forced-Apple residual for `fc_metal.c` now stands at 19 bounded-copy notices and 2 include-cleaner false positives, in a configuration that exists only to type-check the Apple branch on Linux. CI still runs tidy as `continue-on-error`, so the zero stays a recorded standard rather than an enforced gate. If these GPU files move again, they need one more narrowed pass of this kind, not a full-tree sweep.
