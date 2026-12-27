# Metal backend (`src/gpu/fc_metal.c`)

## Status

**Not compiled against an Apple SDK, not run on Apple hardware, not
validated.** This file was authored on a Linux x86_64 host with no Apple
SDK. On that host the translation unit compiles to the stub branch
(see below) and that stub is the only part verified here. The Apple
implementation is a best-effort, code-reviewed implementation against
documented Objective-C runtime selectors; claiming it works requires a
macOS/iOS CI job and a hardware tolerance run (validation plan below).
Until then `fc_device_enumerate()` must keep reporting
`supports_compute == 0` for Metal: the probe in
`src/gpu/fc_platform_backends.c` reports Metal absent on every
platform, and this wave does not change that. (Note also that on
Linux `fc_metal.c` is compiled but its body is preprocessed out, so
nothing in this document is evidence about the Apple code path.)

## What the file provides

`fc_gpu_metal_resize()` and `fc_gpu_metal_box_blur()`, declared in
`src/gpu/fc_accel_internal.h`, always defined on every platform so the
dispatch layer in `fc_accel.c` never needs weak symbols. Two bodies,
selected at compile time:

- `#if defined(FC_GPU_ENABLED) && defined(__APPLE__)` — the real
  implementation described below.
- `#else` — stub bodies returning `FC_ERR_UNSUPPORTED` (and clearing
  `*out` when given). This covers Linux with or without
  `FC_GPU_ENABLED` (Metal does not exist there, so `UNSUPPORTED` is the
  correct answer), and Apple builds with GPU support disabled.

`FC_ERR_UNSUPPORTED` means "no kernel for this op/input on this
backend" and is the dispatch layer's cue to run the CPU path; it is
never an error surfaced to callers. Structurally invalid arguments
(NULL image/data, zero dimensions, bad stride, unknown filter enum,
radius > 1024 mirroring `fc_image_box_blur`) return
`FC_ERR_INVALID_ARG` on the Apple path, matching the plain CPU APIs.

Input restriction of the real body: **RGBA32 only** (`FC_PIXFMT_RGBA32`).
Any other format returns `FC_ERR_UNSUPPORTED` and falls back to CPU
rather than being converted implicitly — GRAY8/RGB24/etc. have
different packed-byte layouts, and one packed-`uint` layout keeps the
kernels simple. Resize filters: `FC_RESIZE_NEAREST` and
`FC_RESIZE_BILINEAR` are implemented; bicubic/lanczos return
`FC_ERR_UNSUPPORTED`. Two deliberate cost guards also return
`UNSUPPORTED` (-> CPU) instead of running an impractical direct
kernel: bilinear tap product `> 4096`
(`(2*support_x+1) * (2*support_y+1)`, i.e. extreme downscales) and box
blur radius `> 128` (direct `(2r+1)^2` per pixel vs. the CPU's O(1)
prefix sums). Box blur radius 0 clones, like the CPU API.

## Design: runtime dispatch, no link-time Metal dependency

The Apple body does not import `<Metal/Metal.h>` or any ObjC runtime
header. Instead it declares the three runtime entry points it needs
(`sel_registerName`, `objc_msgSend`, `objc_getClass`; the typed
per-selector wrappers route `objc_msgSend` through `memcpy` from a
`void*`, the same cast-free pattern the dlsym probes use, so the file
stays `-Werror` clean under both GCC and Clang) and resolves
`MTLCreateSystemDefaultDevice` at runtime via
`dlsym(RTLD_DEFAULT, "MTLCreateSystemDefaultDevice")`. The library is
never linked against the Metal framework, so a build with this file
still loads on hosts without Metal and simply falls back to CPU.
This mirrors the dlopen-only discipline of the Vulkan probe in
`fc_vulkan.c` / `src/gpu/fc_platform_backends.c`.

One run goes: create device -> `newCommandQueue` ->
`newLibraryWithSource:options:error:` (embedded MSL string) ->
`newFunctionWithName:` -> `newComputePipelineStateWithFunction:error:`
-> buffers (`newBufferWithBytes:length:options:` for input,
`newBufferWithLength:options:` for output) buffers bound at indices
0/1, params struct via `setBytes:length:atIndex:` at index 2 ->
`dispatchThreadgroups:threadsPerThreadgroup:` (8x8 threadgroups) ->
`endEncoding` -> `commit` -> `waitUntilCompleted` -> check the
command buffer's `error` -> copy rows out of `[buffer contents]` into
the destination image (respecting its stride; the host stages a packed
copy when the source stride has padding).

Memory discipline, leak-free by construction: everything obtained
through a `new*` selector or `MTLCreateSystemDefaultDevice` is a
retained (+1) object and is released via an `release` message on
*every* exit path before returning (single `done:` cleanup). The
autoreleased (+0) temporaries — the `NSString` source/function-name
objects, the command buffer, the compute encoder, `NSError` objects
from the out-params — are reclaimed by draining an
`NSAutoreleasePool` created at the start of the run (plain C here has
no ARC) as the last cleanup step. Releasing the +0 objects explicitly
would over-release them; releasing nothing would leak the +1 ones.
The destination image is created before the run and destroyed on any
failure, so `*out` is only ever set on `FC_OK`.

Any failure to obtain a device/queue/library/pipeline/buffer, an MSL
compile error, or a GPU-side command-buffer error maps to
`FC_ERR_UNSUPPORTED` (CPU fallback), not a hard error; the staging
allocation only failure maps to `FC_ERR_OOM`.

Build-system follow-up outside this file: the consuming Apple
app/framework link must pull in the Objective-C runtime (`-lobjc`) for
`sel_registerName`/`objc_msgSend`/`objc_getClass`; the file itself
needs no SDK headers, but no current CMake target links libobjc.

## Kernels and CPU mirroring

Both kernels take packed `uint` pixels (`r` bits 0-7, `g` 8-15,
`b` 16-23, `a` 24-31 — the little-endian byte order of `fc_pixel_t`,
valid on all Apple GPU targets) and a small params struct at buffer
index 2 whose C and MSL layouts are kept identical by hand.

- `fc_resize_bilinear` (mode 0 = nearest, 1 = bilinear).
  Per output pixel `(dx, dy)` the centre mapping is the CPU's:
  `centre = (d + 0.5) * (src_len / dst_len) - 0.5` per axis
  (`fc_k_resize_center` in `src/simd/fc_k_resize.h`). Nearest is
  `clamp(floor(centre + 0.5))`, the CPU's `fc_k_resize_nearest_index`.
  Bilinear is the CPU's support-widened triangle, not a plain 2-tap
  lerp: `support = max(scale, 1)`, taps over
  `[ceil(centre - support), floor(centre + support)]` per axis with
  weight `1 - |tap - centre| / support`, tap indices clamped to the
  image edge (replication, duplicates accumulate separately as on
  CPU), weights renormalised by their sum. The CPU does this separably
  in double; the kernel evaluates the equivalent separable 2D product
  `wx*wy` in float — same result up to float rounding, then
  `clamp(v + 0.5, 0, 255)` truncation per channel, matching the CPU's
  round-to-byte.
- `fc_box_blur`. Direct `(2r+1)^2` neighbourhood sum per output pixel
  with edge-clamped sampling on all four channels (alpha included,
  like the CPU), one final `(sum + count/2) / count` rounding — the
  CPU scalar kernel's `box_round()` rule. The CPU blurs separably
  (horizontal pass rounded to bytes, then vertical), so this direct
  single-rounding form can differ by 1 LSB per channel; that is inside
  the `+-2` per-channel tolerance `fc_accel.h` already contracts for
  accelerated box blur. Accumulators are `uint`: at the CPU's maximum
  radius 1024 the worst per-channel sum is `255 * 2049^2 < 2^32`, so
  no overflow is possible inside the supported range (the host
  additionally refuses radius > 128, see above).

Threadgroups are a fixed 8x8; the grid is rounded up and each kernel
early-outs outside the destination bounds.

## Validation plan on Apple hardware (required before claiming support)

1. Compile `fc_metal.c` on a macOS CI runner with the project's
   `-Werror` warning set, `FC_GPU_ENABLED` defined, and confirm the
   Apple branch (not a stub) is what got built. Expect to fix
   selector/signature mismatches the Linux host cannot reveal; do not
   paper over them by weakening warnings.
2. Reuse the GPU-vs-CPU equivalence pattern planned for Vulkan
   (`docs/GPU_EVALUATION.md`): for a matrix of RGBA32 images (1x1,
   odd sizes, upscale, downscale incl. non-integer ratios, radii
   0/1/2/7/128), compare `fc_gpu_metal_*` output against
   `fc_image_resize` / `fc_image_box_blur` and assert max per-channel
   error `<= 2` (the `fc_accel.h` contract). Resize with the widened
   triangle should come in well under that; box blur within 1. Record
   the observed maxima in the test.
3. Negative cases: non-RGBA32 input -> `UNSUPPORTED`; bicubic ->
   `UNSUPPORTED`; radius 129 and extreme-downscale taps -> fallback;
   radius 0 -> clone; NULL/zero-dimension -> `FC_ERR_INVALID_ARG`.
   Also a strided-source image (stride > width*4) to exercise the
   staging copy.
4. Leak check: run the entries in a loop under Instruments/Leaks (or
   `mount`/`leaks` on macOS) and confirm no growth — this exercises
   the release/pool-drain discipline in a way a Linux stub cannot.
5. Only after 1-4 pass on hardware: flip the Metal probe in
   `fc_platform_backends.c` to report a real device and
   `supports_compute` for these ops in `fc_device.c`, per the flag
   semantics in `docs/GPU_EVALUATION.md`. No benchmark claims from
   this host or from a stub build.

## Remaining work

- Cache device/queue/pipelines across calls (currently everything is
  recreated, and the MSL source is recompiled via
  `newLibraryWithSource:` on every call — correct but slow).
- Precompiled binary Metal libraries (`newLibraryWithURL:` /
  `newBinaryLibraryWithData:`) or a build-time shader compile step.
- Separable two-pass box blur (and a separable resize) to lift the
  radius-128 and tap-count guards and match the CPU kernels' cost
  model; MPSImage kernels (`MPSImageResize`/`MPSImageBoxBlur`) as an
  alternative once the hand-written kernels are validated.
- Argument buffers if the params/buffer count grows; async completion
  (completion handler instead of `waitUntilCompleted`) once callers
  can overlap work; `MTLResourceCPUCacheModeShared` /
  hazard-tracking flags to replace the conservative options.
- Real Metal probe in `fc_platform_backends.c` (currently a stub
  reporting absent on Apple too) and the libobjc link wiring noted
  above; non-RGBA32 formats (at minimum GRAY8) if callers need them
  without a CPU conversion round-trip.
- `fc_accel.c` wiring is owned elsewhere (wave 5 G1); this file only
  provides the two entry points. Device enumeration keeps
  `supports_compute == 0` for Metal until the validation above passes.
