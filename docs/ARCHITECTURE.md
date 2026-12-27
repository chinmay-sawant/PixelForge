# FrameCore architecture

FrameCore is a C17 static library (`libframecore`). This note records
where things live, which way dependencies point, and where new code
belongs. It describes the tree as built today.

## Layout

```
include/framecore/   Public headers (the installed API surface, fc_*.h)
src/core/            Error codes and logging (fc_error, fc_log)
src/memory/          Allocator, arena, pool, checked arithmetic, buffer
src/image/           Image type and pixel-format conversion (fc_image)
src/codec/           File codecs: BMP, PNG/deflate, JPEG, PPM
src/filter/          Colour, filters/blur, resize, transforms
src/simd/            CPU detection plus internal kernels (fc_k_*)
src/thread/          Thread pool and platform thread back ends
tests/               One test_<module>.c per area (built as fc_<module>)
tools/               The fcimg command-line program
benchmarks/          bench.c, bench_simd.c, plus go/ and rust/ harnesses
fuzz/                libFuzzer targets
examples/            Small programs using only the public API
plans/               Phase plans (project record, not shipped docs)
scripts/             Sanitizer build/test helper
.github/workflows/   CI
docs/                This file
```

Root holds only build and tooling metadata: `CMakeLists.txt`,
`README.md`, `.clang-format`, `.clang-tidy`, `.editorconfig`,
`.gitignore`. Build directories (`build/`, `build-*/`) and object
files are ignored; build out of tree.

## Dependency direction

- Public headers in `include/framecore/` are self-contained and may
  include each other (`"fc_error.h"` style). They include nothing
  from `src/`.
- Library code in `src/` includes public headers as
  `"framecore/fc_*.h"`. The public API is the only interface between
  the library and its users (tests, tools, benchmarks, fuzz,
  examples all use it the same way).
- Internal headers stay beside their sources. The only headers
  under `src/` are the SIMD kernel headers `src/simd/fc_k_*.h`;
  they are not installed.
- No source file includes another subsystem's `.c` file. Cross-area
  reuse goes through headers: either a public `fc_*.h`, or, for
  kernels, the internal `fc_k_*.h` dispatch header (currently
  reached as `"../simd/fc_k_convert.h"` from `src/image` and
  `src/filter`, `"../simd/fc_k_crc.h"` from `src/codec`).
- SIMD kernels are internal. Each kernel family declares one
  unsuffixed dispatcher (`fc_k_crc32`, ...) plus per-backend
  implementations (`_scalar`, `_sse2`, `_avx2`, `_avx512`, `_neon`)
  in its `fc_k_<name>.h`. The `*_dispatch.c` file picks the backend
  at run time through `fc_simd_current_backend()` and
  `fc_simd_backend_is_supported()` from the public `fc_cpu.h`;
  callers outside `src/simd` use only the unsuffixed names.
- Threading lives in `src/thread/` behind the public `fc_thread.h`.
  Higher layers call `fc_parallel_for` and friends; they do not
  touch pthread or Win32 directly. Platform files are
  `fc_thread_posix.c` and `fc_thread_win.c`.

## Naming

- Public types, functions, and constants use the `fc_` prefix
  (`fc_image_t`, `fc_png_encode`, `FC_OK`).
- Internal SIMD helpers use `fc_k_<family>_<op>` plus a backend
  suffix. A new backend is a new `fc_k_<family>_<backend>.c` file;
  CMake applies the matching instruction-set flags by suffix.
- Subsystem sources are `fc_<thing>.c` under the matching `src/`
  directory and implement the public header of the same name where
  one exists (e.g. `src/codec/fc_png.c` implements
  `include/framecore/fc_png.h`; `src/memory/fc_arena.c` and
  `fc_pool.c` implement parts of `fc_alloc.h`).
- Tests are `tests/test_<module>.c` and build as `fc_<module>`;
  adding a test file needs no CMake edit.

## Entry points

The library has no `main`. The single program entry point is
`tools/fcimg.c`, built as the `fcimg` executable from
`tools/*.c`. Benchmarks build as `fc_bench` and `fc_bench_simd`
under `-DFC_BUILD_BENCHMARKS=ON`. Fuzz targets build under
`-DFC_BUILD_FUZZ=ON` with Clang.

## Where new code goes

- New public API: header in `include/framecore/`, implementation in
  the matching `src/<subsystem>/` directory, test in `tests/`.
- New kernel family: `src/simd/fc_k_<family>.h` plus scalar,
  backend, and dispatch `.c` files; consume it through the
  dispatcher only.
- New platform or threading code: `src/thread/`, behind
  `fc_thread.h`.
- New programs: `tools/` for shipped commands, `benchmarks/` for
  timing harnesses, `examples/` for sample code.

## Formatting

`.clang-format` (LLVM-based, 4-space indent, 100 columns, function
braces on their own line) is the project style; run
`clang-format -i` on changed files. A few regions are fenced with
`/* clang-format off/on */` on purpose: generated DCT tables
(`fc_k_dct_tables.h`), the JPEG handbook tables, the SSE2
permutation masks, and the CRC shuffle blocks, where reflowing
would split one-row-per-line data across lines. Leave the fences
in place when editing those regions.

## Deferred recommendations

- `plans/` is project record at the root; consider moving it under
  `docs/` when next touched. Nothing builds against it.
- `examples/` is not wired into CMake; add an opt-in target when
  examples grow.
- `CMakeLists.txt` adds a `cmake/` module directory that does not
  exist yet; harmless, create it when a module is needed.
- Consumers reach kernel dispatch headers as `"../simd/fc_k_*.h"`.
  A `src/`-private include path would read cleaner but touches
  every consumer; do it as one deliberate change.
