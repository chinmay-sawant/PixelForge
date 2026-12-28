# FrameCore

FrameCore is a C17 static library for image, audio and video work. The core
library has no required external multimedia dependencies. The image core is
done, with SIMD backends behind runtime dispatch and a portable thread layer
with parallel row processing. The audio engine (PCM buffers, WAV, FLAC
decoding, MP3/AAC clean-room decoding evaluation, resampling, mixing, FFT)
is also done. Video probing/decoding (MP4, Matroska/WebM, AVI; MJPEG and
intra H.264), a device-probe GPU interface with CPU fallback, and
C++/Rust/Go/Python bindings have landed in wave 4.

Public headers live in `include/framecore/`. They cover image storage
(`fc_image.h`), PNG, JPEG, BMP and PPM codecs plus DEFLATE, CRC32 and
Adler32 (`fc_png.h`, `fc_jpeg.h`, `fc_bmp.h`, `fc_ppm.h`, `fc_deflate.h`),
filters, transforms and color (`fc_filter.h`, `fc_transform.h`,
`fc_color.h`), allocation and buffers (`fc_alloc.h`, `fc_buffer.h`,
`fc_checked.h`), threads (`fc_thread.h`), CPU features and SIMD dispatch
(`fc_cpu.h`), and errors and logging (`fc_error.h`, `fc_log.h`).

## Status

Phases 1 to 5, 7 (audio), 8 (video) and 10 (API/CLI/bindings) are complete.
Phase 6 (multithreading) is complete — its last item, a clean helgrind
run on both thread-pool tests, finished in wave 11 on a focal-glibc
pairing (see `plans/phase-06-multithreading.md`) — and Phase 11
(security) is nearly done;
Phase 9 (GPU) has a Vulkan compute path verified on Lavapipe (software
Vulkan) with the other backends compile-checked only. Phase 12 has a
published benchmark baseline, executed comparisons against
FFmpeg/stb_image/Go/Rust, and CI perf thresholds; snapshot tags
v0.1.0-v0.6.0, v0.8.0 and v0.9.0 are cut and pushed (all at the
wave-8 commit, with honesty notes in docs/releases/; v0.7.0 and
v1.0.0 deliberately untagged): 121 of 130 checklist tasks are done.
`plans/README.md` is the source to check for the current phase and task
counts, and for the last verified build results.

Known limits in the current code:

- Progressive JPEG decoding is not supported. Arithmetic-coded JPEG is also
  unsupported. Both return `FC_ERR_UNSUPPORTED`.
- Adam7 interlaced PNG decoding is not supported. It returns
  `FC_ERR_UNSUPPORTED`.
- The PNG encoder and the DEFLATE compressor use stored blocks. The output
  is valid, but files are larger than a real compressor would produce.
- The AVX-512 and NEON backends compile but have not been run on hardware.
  The development host has no AVX-512 CPU and no ARM machine. Runtime
  dispatch falls back to a supported backend.
- Windows and macOS builds are covered by CI only. They were not tested
  locally.
- FLAC decodes and encodes; MP3 and AAC are decode-only, so `fcimg`
  audio output is WAV only. MP3 intensity/mixed paths are not
  fixture-validated. In-tree AAC is ADTS LC mono/stereo only: inverse
  TNS is applied (fixture-validated at 44100 Hz mono), SBR/HE-AAC is not
  detected, and PNS noise is not bit-exact. See
  `docs/MP3_AAC_EVALUATION.md`.
- Video is decode-limited: no H.264/H.265/VP8/VP9/AV1 encoders (transcode
  output is MJPEG AVI only). H.264 frame decode covers intra CAVLC and
  4x4 CABAC I-slices, including deblocking-enabled pictures; P/B slices
  and 8x8 transform return `FC_ERR_UNSUPPORTED`. H.265/VP8/VP9/AV1 are
  header probes, not decoders.
- GPU support sits behind `FC_ENABLE_GPU` (off by default) with entry
  implementations for every backend. The Vulkan compute path is verified
  on Lavapipe (software Vulkan) with `backend_used=vulkan` and maxdiff 0
  against CPU; enumeration still reports `supports_compute=0`, and the
  other backends (Metal, D3D12, VA-API, D3D11VA, VideoToolbox,
  MediaCodec) are compile-checked or probed only, so their requests fall
  back to CPU. See `docs/GPU_VULKAN_KERNELS.md`.

## Layout

```text
include/framecore/   public headers
src/core/            errors, logging
src/memory/          allocator, arena, pool, buffer, checked arithmetic
src/image/           image storage and pixel conversion
src/codec/           PNG, JPEG, BMP, PPM, DEFLATE
src/filter/          color, resize, blur, sharpen, edge, transforms
src/simd/            scalar and SIMD kernels, runtime dispatch
src/thread/          threads, mutexes, pools, parallel loops
tools/               fcimg.c
examples/            example_pipeline.c
benchmarks/          fc_bench, bench_simd, Go and Rust comparisons, RESULTS.md
tests/               test_<name>.c files run by CTest
fuzz/                libFuzzer decoder targets
docs/                CLI.md, ARCHITECTURE.md
plans/                phase checklists (start at plans/README.md)
```

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

On Windows with a multi-config generator, pass the config to CTest too, for
example `ctest --test-dir build -C Debug --output-on-failure`. Each
`tests/test_<name>.c` is built as `fc_<name>` and registered with CTest when
`FC_BUILD_TESTS` is on, which is the default.

To install the library, headers and `fcimg`:

```sh
cmake --install build --prefix /path/to/prefix
```

## Options

| Option | Default | Effect |
| --- | --- | --- |
| `FC_WERROR` | `OFF` | Treat warnings as errors |
| `FC_BUILD_TESTS` | `ON` | Build the tests and register them with CTest |
| `FC_BUILD_TOOLS` | `ON` | Build `fcimg` when `tools/*.c` exists |
| `FC_BUILD_BENCHMARKS` | `OFF` | Build `fc_bench` when `benchmarks/bench.c` exists |
| `FC_BUILD_FUZZ` | `OFF` | Build fuzz targets from `fuzz/*.c` with libFuzzer and AddressSanitizer. Clang only |
| `FC_RUN_CLANG_TIDY` | `OFF` | Run clang-tidy during the build when it is installed |
| `FC_ENABLE_GPU` | `OFF` | Build GPU backend probes (no accelerated kernels yet) |
| `FC_SANITIZERS` | empty | Sanitizers to enable, see below |

## Sanitizers

`FC_SANITIZERS` takes a comma or semicolon separated list. Empty means no
sanitizer flags. Valid tokens are `address`, `undefined`, `thread`, `memory`
and `leak`.

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS=address,undefined -DFC_WERROR=ON
cmake --build build-asan --parallel
ctest --test-dir build-asan --output-on-failure
cmake -S . -B build-tsan -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS=thread -DFC_WERROR=ON
cmake -S . -B build-msan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_COMPILER=clang -DFC_SANITIZERS=memory -DFC_WERROR=ON
cmake -S . -B build-lsan -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS=leak -DFC_WERROR=ON
```

Rules CMake checks for you: an unknown token is an error. `thread` cannot
combine with `address` or `memory`. `memory` cannot combine with `address`
and requires Clang. `leak` is standalone, Linux only, needs GCC or Clang,
and cannot combine with `thread` or `memory`. On Linux, AddressSanitizer
already includes leak checking. `undefined` also adds
`-fno-sanitize-recover=all`, so a UBSan report fails the run.

## CLI

`fcimg` is built by default when `FC_BUILD_TOOLS` is on. It reads and writes
image files, and audio files (WAV/FLAC/MP3/AAC in, WAV out only). There is
no stdin or stdout image mode. The output format follows the output file
extension. Supported image extensions are `.png`, `.jpg`, `.jpeg`, `.bmp`,
`.ppm` and `.pgm`; audio output must be `.wav`. Full details, including
exit codes, are in `docs/CLI.md`.

```text
fcimg info <file>
fcimg convert <in> <out>
fcimg resize <in> <out> <w> <h> [nearest|bilinear|bicubic|lanczos]
fcimg flip-h <in> <out> | flip-v <in> <out>
fcimg rotate90 <in> <out> | rotate-90 <in> <out> | rotate180 <in> <out>
fcimg grayscale <in> <out> | edge <in> <out>
fcimg blur <in> <out> <radius>
fcimg gaussian <in> <out> <sigma>
fcimg resample <in> <out.wav> <rate> [linear|sinc]
fcimg gain <in> <out.wav> <gain>
fcimg frame <in> <out.png> <timestamp_us>
fcimg transcode <in> <out.avi>
fcimg --help | -h | help
fcimg version
```

```sh
./build/fcimg info in.ppm
./build/fcimg convert in.ppm out.png
./build/fcimg resize in.png small.png 128 128 bilinear
```

`--help`, `-h` and `help` print usage to stdout and exit 0. `version` prints
`fcimg 0.1.0` and exits 0. Bad arguments print usage to stderr and exit 2.
Runtime failures print a status message to stderr and exit 1.

## Benchmarks

Build `fc_bench` with benchmarks on, then run it:

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release -DFC_BUILD_BENCHMARKS=ON
cmake --build build-bench --parallel
./build-bench/fc_bench
```

`benchmarks/bench_simd.c` is not wired into CMake yet. Build it by hand
against a library built in `build/`:

```sh
cc -O2 -Iinclude benchmarks/bench_simd.c build/libframecore.a -lm -pthread -o /tmp/bench_simd
/tmp/bench_simd
```

Recorded runs, the machine they ran on, and the caveats that come with the
numbers are in `benchmarks/RESULTS.md`. Read that file before quoting any
performance figure. No figures are repeated here.

## Examples

`examples/example_pipeline.c` loads a PPM file, or makes a 16x16 gradient
when given no input, converts it to grayscale, resizes it to 8x8, and writes
a PNG. Build it against a library built in `build/` and run it:

```sh
cc -O2 -Iinclude examples/example_pipeline.c build/libframecore.a -lm -pthread -o /tmp/example_pipeline
/tmp/example_pipeline
/tmp/example_pipeline in.ppm out.png
```

With no arguments it writes `out.png` in the current directory.

## Roadmap

The checklists live in `plans/`.

- Phase 7, audio engine (done). PCM buffers, WAV, resampling, mixing, FFT, FLAC decoding, MP3/AAC decoding evaluation.
- Phase 8, video engine (done). Containers, frame model, codec evaluation, extraction.
- Phase 9, GPU acceleration (partial). Backend interface, fallback and entry implementations landed; Vulkan verified on Lavapipe, other backends compile-checked only.
- Phase 10, public API and CLI (done). C ABI frozen in `docs/ABI.md`, CLI finished, bindings, man page, completions.
- Phase 11, security and reliability (nearly done). Fuzz in CI, sanitizer CI, overflow audit, allocation ceilings, leak checks, corpus and disclosure docs; static analysis ticked in wave 9 on the record in `docs/STATIC_ANALYSIS.md` (cppcheck zero at error/warning severity, clang-tidy zero in both GPU configurations) and rechecked clean on the wave-10 and wave-11 GPU files; external review packaged in `docs/EXTERNAL_REVIEW.md` with an owner triage template, not yet performed.
- Phase 12, benchmarking and release (benchmarking done, releases partial). Baseline numbers published in `benchmarks/baseline.json` and `benchmarks/RESULTS.md`; comparisons in `docs/PERF_COMPARISON.md`; regression thresholds in `.github/workflows/perf.yml` with `benchmarks/check_perf.py`; snapshot tags v0.1.0-v0.6.0, v0.8.0 and v0.9.0 cut and pushed, v0.7.0 and v1.0.0 still untagged drafts in `docs/releases/`. Wave-10 and wave-11 perf edits are recorded unmeasured in `docs/PERF_IMPROVEMENTS.md`; wave-11 verification (`docs/PERF_VERIFICATION.md`) ran 22 of 23 ASan/UBSan targets clean, with `fc_png_deflate` red on one stale filter assertion (decoded pixels identical; the assertion was since replaced filter-aware and compile-verified, execution still owed).

The rules in `plans/README.md` apply to every phase. No known leaks, no
sanitizer failures, no performance claim without a reproducible benchmark,
and no mandatory external multimedia dependency in the core engine.
