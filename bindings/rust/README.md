# FrameCore Rust bindings

Rust bindings for the FrameCore C multimedia library. The crate builds
entirely offline with **zero external crates**: `build.rs` compiles the
in-tree C sources with the system compiler instead of using the `cc` crate.

## Build requirements

- A Rust toolchain (`cargo`), edition 2021.
- A C compiler (`cc` by default; override with the `CC` environment
  variable), `ar`, and `ranlib` — all from a standard system toolchain.
- No network access is needed or used: `[dependencies]` is empty and the
  build works with `cargo test --offline`.

```sh
cd bindings/rust
CARGO_NET_OFFLINE=true cargo test --offline
```

## How `build.rs` discovers sources

`build.rs` locates the repo root as `CARGO_MANIFEST_DIR/../..`, recursively
collects every `src/**/*.c` file under it, and compiles each one
individually with `cc -std=c17 -O2 -I<root>/include` into an object file in
`OUT_DIR`, then archives them into `OUT_DIR/libframecore.a` (`ar rcs` +
`ranlib`) and links it statically (`rustc-link-lib=static=framecore`), plus
`pthread` and `m` on Unix.

Per-file flags follow the file name suffix (runtime CPU dispatch in the C
code picks the best available kernel at run time):

- `*_avx2.c` gets `-mavx2`; `*_avx512.c` gets `-mavx512f -mavx512bw`
  (x86_64 targets only).
- `*_sse2.c` gets no flag on x86_64 (SSE2 is baseline there).
- `*_neon.c` and `src/thread/fc_thread_win.c` are included on x86_64 even
  though they compile to empty translation units there (guarded by
  `__aarch64__` / `_WIN32`).

On non-x86_64 targets, files whose suffixes are meaningless there
(`_avx2`, `_avx512`, `_sse2`, and `_neon` off aarch64) are excluded so the
scalar fallbacks and dispatchers are used instead.

Rebuilds are triggered by changes anywhere under `../../src` or
`../../include` (`cargo:rerun-if-changed` on both directories).

## Linking notes

- The C library is linked statically into the final binary/test harness;
  there is nothing to install at run time beyond libc/libm/libpthread.
- Because the archive is produced in `OUT_DIR`, `cargo clean` is a
  sufficient way to force a full C rebuild (e.g. after switching compiler
  flags via `CC`).

## Scope and limits

This is a deliberately small subset of the C API, exposed through safe
wrappers (`Image`, `AudioBuffer`) that own the C allocation and destroy it
on `Drop`:

- Images: create/destroy, clone, convert, fill, get/set pixel,
  `num_channels`; PNG and JPEG encode/decode in memory.
- Audio: create/destroy, convert, `f32` sample get/set; WAV
  encode/decode in memory.

Not covered: video, GPU, file-based encode/decode helpers, filters,
resizing, resampling, and the remaining codecs (BMP/PPM/FLAC/MP3/AAC).
To extend coverage, add the matching `extern "C"` declaration plus a safe
wrapper method following the patterns in `src/lib.rs`.

`fc_pixel_format_t` / `fc_audio_format_t` are exposed as `i32` values with
`FC_PIXFMT_*` / `FC_AUDIO_FMT_*` constants mirroring the C enums. The
`#[repr(C)]` struct mirrors (`fc_image_t`, `fc_audio_buffer_t`,
`fc_buffer_t`, `fc_pixel_t`) match the C layouts field-for-field.
