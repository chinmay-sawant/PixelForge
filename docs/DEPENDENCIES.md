# Dependencies and vulnerability scanning

FrameCore's core library has no third-party runtime dependencies. This
page is the evidence for that claim, the inventory of everything the
build, the bindings and CI actually use, and the policy for keeping it
that way. Parser security itself is covered in `docs/SECURITY.md`.
Line numbers match the tree at the time of writing.

## Runtime dependencies of libframecore: none

`libframecore` links no third-party library. The only declarations in
`CMakeLists.txt` are:

- `find_package(Threads REQUIRED)` with `Threads::Threads` linked
  `PUBLIC` (`CMakeLists.txt:168-169`).
- `m` (libm) linked `PRIVATE` on Unix, via `fc_apply_common`
  (`CMakeLists.txt:137`).
- `${CMAKE_DL_LIBS}` linked `PRIVATE` only when `UNIX AND
  FC_ENABLE_GPU` (`CMakeLists.txt:164-166`). `FC_ENABLE_GPU` defaults
  `OFF` (`CMakeLists.txt:24`), so the default build does not link it.

A header audit of `src/` and `include/` agrees: every `#include` is
one of FrameCore's own headers, an ISO C header (`stddef.h`,
`stdint.h`, `stdio.h`, `stdlib.h`, `string.h`, `math.h`, `limits.h`,
`errno.h`, `stdarg.h`, `stdatomic.h`, `threads.h`), a system header
(`pthread.h` in `src/thread/fc_thread_posix.c`, `unistd.h`,
`fcntl.h`, `cpuid.h` and `sys/auxv.h` behind architecture guards in
`src/simd/fc_cpu.c`, `dlfcn.h` in GPU-gated files), a compiler
intrinsics header (`immintrin.h`, `emmintrin.h`, `arm_neon.h`,
MSVC's `intrin.h`), or `windows.h` in GPU-gated files. There are no
zlib, libpng, libjpeg, codec or container library headers anywhere.

The link-time requirements classify as platform C library pieces, not
third-party packages:

| Library | How it arrives | Notes |
| --- | --- | --- |
| libc | the platform C library | always present; nothing to pin |
| libm (`-lm`) | CMake `m`, Unix only, `PRIVATE` | math functions; part of libc on some platforms |
| libpthread | `Threads::Threads`, `PUBLIC` | consumers of the static archive link it too; `threads.h` (C11) is used alongside in `src/simd/fc_cpu.c` and the SIMD dispatch units |
| libdl (`${CMAKE_DL_LIBS}`) | only with `FC_ENABLE_GPU=ON`, `PRIVATE` | runtime-probe support only, see below; on modern glibc it is part of libc |

### GPU probes use dlopen, optionally, at runtime

Every `dlopen`/`dlsym` call lives in `src/gpu/` behind
`#if defined(FC_GPU_ENABLED) && <platform>`. In the default build
those translation units are stubs returning `FC_ERR_UNSUPPORTED`,
which the caller treats as "fall back to CPU" (see the header
comments in `src/gpu/fc_metal.c` and `src/gpu/fc_videotoolbox.c`).
Even with `FC_ENABLE_GPU=ON` nothing is linked at build time; the
probes load libraries at runtime and degrade cleanly when they are
absent:

- `fc_vaapi.c`: `libva.so.2`, `libva-drm.so.2`, optional `libdrm.so.2`;
  returns `FC_ERR_UNSUPPORTED` before any `dlopen` when there is no
  render node.
- `fc_vulkan.c`: `vulkan-1.dll` on Windows, the loader on POSIX.
- `fc_d3d11va.c`, `fc_d3d12.c`: `dxgi.dll`, `d3d11.dll`, `d3d12.dll`
  on Windows.
- `fc_metal.c`, `fc_videotoolbox.c`: Apple frameworks reached through
  `dlsym(RTLD_DEFAULT, ...)` and `dlopen`, with no SDK headers
  included.
- `fc_platform_backends.c`: a small `dlopen` helper, Linux only.

These are optional runtime probes, not dependencies: a host without
them runs the CPU paths.

## Build-time tools

| Tool | Needed for | Requirement |
| --- | --- | --- |
| CMake 3.16+ | configuring the build (`cmake_minimum_required`, `CMakeLists.txt:1`) | required |
| C17 compiler (gcc, clang or MSVC) | building `libframecore`, tests and `fcimg` | required |
| Clang + libFuzzer | fuzz targets with `FC_BUILD_FUZZ=ON` (default `OFF`) | optional; CMake warns and skips the targets when the compiler is not Clang (`CMakeLists.txt:271-274`) |
| clang-tidy | optional lint during the build (`FC_RUN_CLANG_TIDY`, default `OFF`) | optional; found with `find_program`, warned about and skipped when absent (`CMakeLists.txt:32-40`) |
| C++17 compiler | `tests/test_cpp_wrapper.cpp` header smoke test, when present | optional (`CMakeLists.txt:222-231`) |
| Go 1.21+ | `bindings/go` tests (cgo, `CGO_ENABLED=1`) | needed to test the Go binding only |
| Rust (`cargo`) + system `cc`/`ar`/`ranlib` | `bindings/rust` (`build.rs` invokes them directly) | needed to test the Rust binding only |
| Python 3, standard library | `bindings/python` | needed to test the Python binding only |
| ffmpeg | nothing at build time; see next section | not a build dependency |

`CMakeLists.txt` contains no `FetchContent`, `ExternalProject`,
`find_library` or pkg-config usage, and downloads nothing.
`GNUInstallDirs` is a CMake builtin module. The only `find_package`
call is `Threads`.

## ffmpeg and test fixtures

ffmpeg is **not** a build dependency: `CMakeLists.txt` never mentions
it, and nothing in `src/` links or invokes it (mentions there are
comments about encoder strings and decoder delay). Fixtures were
generated offline with ffmpeg, with the exact commands recorded in
the test file headers, and are embedded as byte arrays or generated
by the test itself — for example `tests/test_flac.c:22-28` (expected
PCM recomputed from an in-tree sine table),
`tests/test_h264.c:10-19` and `tests/test_mp3_gapless.c:13-21`.

One exception, found by grepping `tests/`, `tools/`, `examples/`,
`fuzz/` and `benchmarks/` for `system(`, `popen(` and `exec*(` calls:
`tests/test_avi_mjpeg.c:237-293` runs ffmpeg twice through `system()`
(a decode-our-AVI check, and a generate-an-MJPEG-AVI check) and
records a failure when the exit code is nonzero, with no
skip-if-absent guard. On a host without ffmpeg on `PATH`,
`fc_avi_mjpeg` fails two checks; every other test is self-contained.
The recorded commands in the other eleven ffmpeg-mentioning test
files are comments over embedded fixtures. `ci.yml` installs no
packages, so this test currently relies on the runner image providing
ffmpeg. Follow-up (outside this change): guard the two blocks with a
skip when ffmpeg is absent, or install ffmpeg explicitly in CI.

## Binding dependencies

| Binding | External dependencies | Evidence |
| --- | --- | --- |
| Rust | none — zero external crates | `bindings/rust/Cargo.toml:13-16`: `[dependencies]` intentionally empty so the crate builds offline; `Cargo.lock` lists only `framecore 0.1.0`; `build.rs` uses `std::process::Command` to call the system `cc`, `ar` and `ranlib` instead of the `cc` crate; `src/lib.rs` imports only `std` plus an `extern "C"` block, and links `pthread` and `m` on Unix (`build.rs:144-148`) |
| Go | standard library + cgo only | `bindings/go/go.mod` is three lines (`module`, `go 1.21`) with no `require` directives and no `go.sum` in the tree; `framecore.go` imports `runtime`/`unsafe`; the test imports `math`/`testing`; cgo links the in-tree static `libframecore.a` with `-lm -lpthread` |
| Python | standard library only | `bindings/python/framecore.py:10-12` imports `ctypes`, `os`, `pathlib`; the test imports `sys`, `pathlib` and the local module; there is no `requirements.txt`, `pyproject.toml` or `setup.py` anywhere in the tree |

The Python binding loads a locally built `libframecore.so` through
`ctypes` at runtime; importing the module does not fail when the
library is missing. Apart from `Cargo.toml`/`Cargo.lock` and
`go.mod`, the tree contains no package manifest of any kind (no
conan, vcpkg, npm or pip files).

## GitHub Actions inventory

| Workflow | Action | Ref | Pinning |
| --- | --- | --- | --- |
| `ci.yml` (3 jobs) | `actions/checkout` | `@v4` | mutable major tag |
| `fuzz.yml` | `actions/checkout`, `actions/upload-artifact` | `@v4` | mutable major tags |
| `deps.yml` (new) | `actions/checkout` | `@v4` | mutable major tag |

No `uses:` ref in the tree is pinned to a commit SHA. Recommended
follow-up, deliberately not done here (`ci.yml` and `fuzz.yml` are
outside this change's scope): pin every action to a full commit SHA
with the version recorded in a comment, or enable Dependabot for
`github-actions` so tag updates arrive as reviewable PRs. The scanner
tool in `deps.yml` has the same caveat; see the policy below.

## CVE scanning policy

- **What runs where.** `.github/workflows/deps.yml` (workflow name
  `dependencies`) runs OSV-Scanner recursively over the repo root:
  weekly on Mondays at 04:23 UTC, on manual `workflow_dispatch`, and
  on pull requests touching `CMakeLists.txt`, the binding manifests or
  workflow files. It covers the only two lockfiles in the tree,
  `bindings/rust/Cargo.lock` and `bindings/go/go.mod`. Both currently
  contain zero external packages, so a clean run is the expected pass.
  The C/C++ core has no lockfile and no third-party code, so scanner
  silence there is expected rather than a gap; the header and CMake
  audit above is the native-code equivalent.
- **Why OSV-Scanner.** One binary, OSV/GHSA vulnerability IDs, and
  native understanding of the Cargo and Go manifests this repo
  actually has. GitHub's built-in dependency graph and Dependabot
  alerts are configured in repo settings, not from YAML; enabling
  them there is a good complement, but they cannot be expressed in
  this workflow.
- **Failure semantics.** The scan step sets
  `continue-on-error: false`. A red job means a reported
  vulnerability or a tool/network failure; both need a human look,
  and a visible failure is better than a silently green scan.
- **Severity handling.** Any reported vulnerability blocks the
  weekly and PR runs until triaged. Preferred fix: update or remove
  the dependency. If a finding is genuinely not reachable, record an
  exception (below) instead of weakening the scan. There are no
  auto-merge bots in this repo.
- **Cadence.** The weekly schedule is the floor. The path-filtered PR
  trigger catches dependency changes at review time. This inventory
  should be re-verified in any PR that changes `CMakeLists.txt` or a
  binding manifest — the same PRs that trigger the scan.
- **Exceptions.** None exist today, because there is no third-party
  code to except. If one is ever needed, add it here with the
  CVE/GHSA ID, the affected component, why it is not reachable,
  the mitigation in place, and a review/expiry date, linked from the
  PR that introduces it. Do not silence the scanner globally.
- **Unverified pin (known caveat).** `deps.yml` fetches osv-scanner
  with `go run ...@latest`. The workflow was authored on a host
  without network access, so no specific release tag could be
  verified. TODO in the workflow: pin to a tested version after the
  first green run. The `@v4` checkout tags carry the same
  mutable-tag caveat as the rest of the tree.

## Vendored code: none

Audit of the tree (excluding `.git/`, `build/` and `target/`):

- No `LICENSE`, `COPYING`, `third_party` or `vendor` paths exist.
- Zero `Copyright`, `licence`/`license` or "all rights reserved"
  lines appear in any file under `src/` or `include/`.
- No third-party headers are present (no `va.h`, Vulkan, zlib, PNG
  or JPEG headers). The "vendored libva headers" mentions in
  `src/gpu/fc_vaapi.c` are TODO notes for future work, not files in
  the tree; if they ever land, record their license and provenance
  here and revisit the scanning policy.

The codec tables that look imported are spec constants reproduced as
data, with original parsing and decoding logic: MP3 Huffman and
scalefactor tables from ISO/IEC 11172-3 / 13818-3
(`src/audio/fc_mp3.c:1-3`, "clean-room, written from ISO/IEC
11172-3 and 13818-3 decoding structure") and AAC codebooks from
ISO/IEC 14496-3 (`src/audio/fc_aac.c:13-16`). Provenance and
confidence notes are recorded in `docs/MP3_AAC_EVALUATION.md` ("Spectral
codebooks ... reproduced as normative constant tables; all parsing
and decoding logic is original"). No minimp3, stb or other decoder
source was copied; grepping `src/` for those names finds nothing.
