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

## 6. Wave 9 narrowed finish

Recorded 2026-12-28 at about 10:15 IST. The user directed a scope cut to finish the static analysis work fast. The full-tree cppcheck rerun was dropped. The cppcheck evidence for this record stays the wave 7 whole-tree sweep in section 3 and the suppression file `cppcheck_suppressions.txt`. No cppcheck run was made in wave 9.

A full-tree clang-tidy sweep on the GPU-OFF compile database (`/tmp/fc-w9-static-off`, PID 132678, started 10:12) was still running when this pass began, so no second full sweep was started. This pass ran clang-tidy sequentially, one translation unit at a time and under `flock /tmp/framecore-wave4.lock`, on the seven files that still lacked a recorded tidy run after the wave 7 edits. The compile databases were `/tmp/fc-w9-static-off` (`FC_ENABLE_GPU=OFF`) and `/tmp/fc-w9-static-on` (`FC_ENABLE_GPU=ON`). All seven source files had stable mtimes, over 700 seconds old at the first check, so the counts below describe settled files.

| File | GPU-OFF warnings | GPU-ON warnings |
| --- | ---: | ---: |
| `src/gpu/fc_vaapi.c` | 0 | 0 |
| `src/gpu/fc_metal.c` | 0 | 0 |
| `src/gpu/fc_d3d12.c` | 0 | 0 |
| `src/gpu/fc_d3d11va.c` | 0 | 0 |
| `src/gpu/fc_videotoolbox.c` | 0 | 0 |
| `src/gpu/fc_mediacodec.c` | 0 | 0 |
| `src/video/fc_h264_p.c` | 0 | 0 |

Counts are user-code warnings (`grep -c ': warning:'`), the same measure section 4 defines. No source edits were needed in this pass. The existing per-line `NOLINTNEXTLINE` suppressions already in these files covered every finding the checks raised, and tidy reported the rest as non-user code. All seven translation units also compiled clean with `-Werror` under both configurations, using the flags from the compile databases. The GPU tests were not rerun because neither GPU test subject needed an edit in this pass.

Two limits still apply. The Metal, D3D11VA, D3D12, VideoToolbox and MediaCodec bodies sit behind Apple, Windows or Android guards, so a Linux host tidies their stub paths in both configurations. The counts above are identical across OFF and ON for those files for that reason. The remaining items stay with their owners. The forced-Apple `fc_metal.c` pass still reports the 17 bounded-copy notices and 2 include-cleaner false positives recorded in section 1. The cppcheck style and information classes in section 3 are unchanged because the rerun was dropped. The CI clang-tidy job still does not fail on findings.
