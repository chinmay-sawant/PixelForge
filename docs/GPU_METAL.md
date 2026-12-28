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

## Wave 6 (completeness pass on the Apple branch)

This section supersedes the parts of the sections above that it
contradicts (bicubic support, the tap guards, caching, the
"remaining work" items they covered). Status is unchanged: **not
compiled against an Apple SDK, not run on Apple hardware, not
validated** — authored on Linux, where only the stub branch is
verified. No benchmarks were run.

### Bicubic resize (mode 2)

`FC_RESIZE_BICUBIC` is now implemented in the same
`fc_resize_bilinear` MSL kernel (mode 2); nearest (0) and bilinear
(1) paths are unchanged, and lanczos still returns
`FC_ERR_UNSUPPORTED`. The weight function mirrors the CPU reference
exactly (`fc_k_resize_kernel_eval` in `src/simd/fc_k_resize.h`):
Catmull-Rom with `a = -0.5`, i.e.
`((a+2)*ax - (a+3))*ax^2 + 1` for `ax < 1` and
`a*(((ax-5)*ax+8)*ax - 4)` for `ax < 2`, evaluated on
`(tap - centre) / support` with the CPU's support widening
(`support = max(scale, 1)`, `radius = 2 * support`). Tap range,
edge clamping (replication, duplicates accumulated separately) and
renormalisation mirror the CPU; zero weights are skipped but
negative bicubic weights are accumulated (unlike bilinear, which
skips `<= 0`), the `|weight_sum| < 1e-12` case falls back to
nearest per pixel (the CPU's per-axis condition, applied to the 2D
product sum, which factorises into the per-axis sums), and the
existing pack step clamps to `[0, 255]` with `+0.5` rounding, as
the CPU's round-to-byte does. Expected agreement with CPU is float
rounding only; the `+-2` per-channel tolerance in `fc_accel.h`
still covers it, but this has not been measured on hardware.

Guard: the host refuses tap products above `FC_METAL_MAX_BICUBIC_TAPS`
(**16384**, per-axis taps approximated as `4*support + 1`, matching
the bilinear `(2*support + 1)` approximation). Because bicubic's
radius is twice bilinear's, 16384 admits about the same downscale
range as bilinear's 4096 ceiling (`(4s+1)^2 <= 16384` and
`(2s+1)^2 <= 4096` both give `s ~= 31.8` per axis); beyond it the
direct 2D loop falls back to the CPU's separable pass via
`FC_ERR_UNSUPPORTED`, consistent with how `fc_accel` treats every
unsupported backend result. The CPU path itself has no tap guard.

### Pipeline caching

The system-default device, the compiled library, the
`MTLFunction` and the `MTLComputePipelineState` are now created
**once per process per kernel** (two slots: resize, box blur) and
held in static variables behind `pthread_once` (the portable
`dispatch_once` equivalent available here, and the only
thread-safety claim made: creation is serialised, results are
visible to all later callers). Cache creation runs in its own
autorelease pool; on success the single +1 references move into
the cache, on any failure the partially created +1 objects are
released before the pool drains.

The cached objects are **intentionally retained for the process
lifetime and never released**: this layer has no shutdown API to
release them from, and Metal pipelines are normally kept for an
app's whole life. Runs borrow the cached pipeline/device and do
not release them; per-run objects (command queue, buffers,
command buffer, encoder) are still created, released and
pool-drained per call exactly as before. A failed one-time
creation is cached as a NULL slot — `pthread_once` does not
retry — so a host without a usable Metal device keeps returning
`FC_ERR_UNSUPPORTED` instead of recompiling a failing library on
every call. The kernel name is the cache key; each kernel lives
in exactly one embedded source, so the canonical source is
selected by slot.

### Error mapping and the last-error note

A library compile failure (`newLibraryWithSource:options:error:`
returning nil with an `NSError`), a pipeline-creation failure, a
function lookup failure and a missing device all still map to
`FC_ERR_UNSUPPORTED` — deliberately **not** `FC_ERR_INTERNAL`:
in `fc_accel` only `UNSUPPORTED` triggers the CPU fallback,
while any other status propagates as a hard error. Before the
creation pool drains, the failure is copied into a static
`fc_metal_last_error[256]` buffer as
`"<context>: <localizedDescription>"`. The buffer is **internal
only** — no new public or internal-header API exposes it; it is
written only inside the `pthread_once` creations (hence
serialised) and rewritten by each new note. The object-release
audit was extended to the new paths: cache-init failure releases
its partial +1 objects and drains its pool; the run path releases
only its per-run +1 objects (queue, buffers) and drains its pool,
with the cached retains the single documented exception.

### Separable blur: deliberately not added

The direct box-blur kernel and its radius-128 guard are
unchanged. A separable GPU blur would need an intermediate
buffer, a second dispatch and a between-passes byte round to
reproduce the CPU's separable rounding, in exchange for lifting
a cap that is already safe: at radius <= 128 the direct tap count
is bounded (<= 257^2 taps/pixel, single pass, single rounding,
within 1 LSB of CPU), and anything larger falls back to the
CPU's O(1)-per-pixel prefix sums rather than to a second GPU
pass. The direct form stays the simpler auditable kernel at this
guard range.

### clang-tidy (this file only)

Baseline before this wave, run locked on Linux: stub
configuration reported 4 `misc-include-cleaner` warnings;
forced-Apple (`-D__APPLE__`, the wave-5 trick to surface the
Apple branch) reported 24
`bugprone-multi-level-implicit-pointer-conversion` and 17
`misc-include-cleaner` in this file, plus
`clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
notices on every `memcpy`. Fixed in this wave: the three
`framecore/*.h` headers are now included directly, and the
ObjC-runtime `memcpy` routing casts are explicit
`(void *)`/`(const void *)` (new code included). After the fix,
forced-Apple tidy reports **0** multilevel-conversion and **0**
include-cleaner warnings for the real symbols, with one
remaining include-cleaner false positive (`pthread_once_t` —
`<pthread.h>` is included at the top of the same branch; the
checker does not credit it under the forced define), and the
Linux stub tidy is clean. The `memcpy` analyzer notices (15 in
the Apple branch) are **not** fixed and are not real bugs by
inspection: every flagged copy is bounded by construction
(`sizeof` a pointer, or a length derived from validated image
dimensions), and the suggested `memcpy_s` is not available
portably (no Annex K on glibc). Forced-`__APPLE__` tidy may
surface further false positives from Linux system headers
standing in for Apple ones; counts are for this file under the
repo `.clang-tidy` config.

### Verification on this host (locked, no benchmarks)

- Linux `gcc`/`clang`, with and without `FC_GPU_ENABLED`, project
  warning set plus `-Werror`: clean.
- Forced `__APPLE__` branch compile (`-D__APPLE__` with
  `FC_GPU_ENABLED`, both compilers, `-Werror`): clean — and it
  earned its keep: it caught the enlarged resize MSL literal
  exceeding the 4095-char ISO string limit
  (`-Woverlength-strings`, which would also fail an Apple build);
  the new bicubic lines are flush-left inside the string to stay
  under it (see the comment there). The Apple code type-checks
  against Linux headers only. This proves nothing
  about Apple SDK headers, selector signatures, the arm64
  `MTLSize`-by-value ABI, or runtime behaviour — a macOS CI job
  and a hardware tolerance run (validation plan above, now
  including bicubic sizes and the cache's leak behaviour over
  repeated calls) are still required before claiming support.
- ASan stub harness: the stub entries return
  `FC_ERR_UNSUPPORTED` (and clear `*out`) for every filter,
  bicubic included; the Apple branch was not executed.

## Wave 7 (Metal deepening audit)

Status is unchanged: **not compiled against an Apple SDK, not run
on Apple hardware, not validated.** This wave re-read the Apple
branch against Metal API semantics and fixed what was wrong. No
benchmarks were run. `docs/SECURITY_REVIEW2.md` was checked for
Metal findings first; it has none (its GPU coverage is the Vulkan
compute file). The findings below are the audit results, fixed
ones first.

### Fixed

1. Medium. Device lookup could never succeed in a process that had
   not already loaded Metal. `MTLCreateSystemDefaultDevice` was
   resolved only through `dlsym(RTLD_DEFAULT, ...)`, which finds
   the symbol only when the host image already carries Metal (true
   for AppKit/UIKit apps and explicit links, false for a plain C
   tool that linked only libobjc). The miss is then cached by
   `pthread_once`, so the backend would fall back to CPU forever
   on such hosts despite a usable device existing. Fallback was
   safe, so this was an availability bug, not a crash.
   `fc_metal_create_system_device()` now falls back to `dlopen` of
   `/System/Library/Frameworks/Metal.framework/Metal` and looks the
   symbol up in that handle. The handle is never `dlclose`d: the
   cached device lives in that image for the process lifetime.
   Unexecuted on Apple hardware; the macOS CI job still needs to
   confirm the path loads in a bare command line tool (see risks).
2. Low. `fc_metal_last_error` had a data race. The wave 6 note
   said writes were serialised by `pthread_once`, but resize and
   blur have separate once objects, so two threads failing cache
   creation at the same time could write the 256 byte buffer
   concurrently. The buffer has no reader, so the worst case was a
   garbled diagnostic, but a C data race is undefined behaviour
   regardless. `fc_metal_note_error()` now composes the text in a
   stack buffer and publishes it under a
   `PTHREAD_MUTEX_INITIALIZER` lock, held only for the copy and
   never across Objective-C messaging. A spinlock would also have
   worked; the mutex was already paid for by the `pthread_once`
   use in this branch.
3. Low. `fc_metal_pool_begin()` leaked the `alloc` result if the
   `init` message returned nil: the +1 pool object had no owner
   left on that path. It now releases the allocation when init
   fails (and when init returns something other than self, which
   the convention says it will not).
4. Low, latent. Buffer options were the literal `(size_t)0` with a
   comment naming only the CPU cache mode. The value was correct,
   but the audit brief's own guess (shared = 1) shows how easy the
   wrong fix would be. The bare enum is `MTLStorageModeShared = 0`,
   `Managed = 1`, `Private = 2`, `Memoryless = 3`, and resource
   options pack the storage mode at bit 4, so
   `MTLResourceStorageModeShared = 0 << 4 = 0`, Managed would be
   `1 << 4 = 16`, Private `2 << 4 = 32`. Options 0 therefore means
   shared storage plus the default CPU cache mode, which is what
   both buffers need (CPU copy in through `newBufferWithBytes`,
   CPU readback through `contents` after completion, no explicit
   synchronise step; Managed has no effect on Apple Silicon). The
   value is now the named `FC_METAL_RESOURCE_OPTIONS_SHARED` with
   static asserts on all three packed values, and the misleading
   comment is gone.
5. Info. Layouts were correct and are now pinned. `MTLSize` is
   three `NSUInteger` fields (24 bytes, offsets 0/8/16 on LP64)
   and the local struct already used `size_t` fields in order;
   static asserts now fix the size and each offset, plus the 8
   byte field size under `__LP64__`. The kernel parameter structs
   also already matched the MSL field for field (resize:
   `src_w, src_h, dst_w, dst_h, mode`; blur: `width, height,
   radius`, all `uint`), and asserts now pin both sizes and the
   last-field offsets. Buffer indices were already 0 = input,
   1 = output, 2 = params in both kernels and at the three
   `setBuffer`/`setBytes` call sites; a comment at the encode site
   now states that contract where a future edit would break it.

### Audited, no change needed

Selectors and ownership were checked one by one and all match the
Metal API: `newLibraryWithSource:options:error:`,
`newFunctionWithName:`, `newComputePipelineStateWithFunction:error:`
(on the device, not a pipeline-state factory on the library),
`setComputePipelineState:`, `setBuffer:offset:atIndex:`,
`setBytes:length:atIndex:`, `dispatchThreadgroups:threadsPerThreadgroup:`
(the argument is `threadsPerThreadgroup`, not `threadsPerGroup`),
`endEncoding`, `commit`, `waitUntilCompleted`, `error`,
`newCommandQueue`, `commandBuffer`, `computeCommandEncoder`,
`contents`, both `newBufferWith...:options:` forms,
`stringWithUTF8String:`, `localizedDescription`, `UTF8String`, and
`alloc`/`init`/`drain`/`release`. Return ownership also matches
the existing discipline: `MTLCreateSystemDefaultDevice` is
`NS_RETURNS_RETAINED` (+1, so the cache keeping it without a
second retain is right), every `new*` result is +1 and released or
cache-retained, and the +0 temporaries (strings, command buffer,
encoder, `NSError` out-params) are left for the pool drain. The
`pthread_once` failure caching is as intended: a failed device or
per-kernel creation is consumed once and the NULL slot then falls
back forever, with no retry storm. Cache creation pools are
correctly nested (device pool inside before the per-kernel pool,
error text copied out before either drains), and reads of the
cached slots after `pthread_once` returns are synchronised by the
once call itself.

Guard consistency against `fc_accel.c` was checked against the
CPU contract. Nothing the entries return contradicts it: NULL,
zero-dimension, or bad-stride sources and unknown filter enums
return `FC_ERR_INVALID_ARG` (hard error, same as the CPU APIs),
while non-RGBA32 input, lanczos, bilinear tap products over 4096,
bicubic tap products over 16384, blur radius over 128, and every
device/library/pipeline/buffer/command failure return
`FC_ERR_UNSUPPORTED` so the dispatcher runs the CPU path. Radius
over 1024 returns `FC_ERR_INVALID_ARG`, matching
`fc_image_box_blur`. Radius 0 still clones and returns `FC_OK`,
which mirrors the D3D12 entry and the CPU API; the only cost is
that `fc_accel` credits the Metal backend in `backend_used` for
that CPU-side clone (Vulkan returns `UNSUPPORTED` there instead).
The image is identical either way, so this stays as is. The one
hard error inside a run, staging allocation failure returning
`FC_ERR_OOM`, propagates through `fc_accel` rather than falling
back; the CPU path would be out of memory on the same input, so
that is consistent too.

### clang-tidy (this file only)

Baseline before this wave, run locked: Linux stub reported 0
warnings. Forced Apple reported 17
`clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
notices (the bounded `memcpy`/`memset` class documented in wave 6)
and 1 `misc-include-cleaner` false positive (`pthread_once_t`).
After this wave the stub is still 0, forced Apple still reports
17 analyzer notices (the new error-publish copy is a plain byte
loop, so it added none), and include-cleaner reports 2: the same
`pthread_once_t` false positive plus `pthread_mutex_t` for the
new lock, from the same cause. `<pthread.h>` is included directly
at `src/gpu/fc_metal.c:71`, at the top of the same branch; the
checker does not credit it under the forced define on a Linux
header set. No other check fired in either configuration, and no
real tidy warning was suppressed.

### Verification on this host (locked, no benchmarks)

- Linux `gcc`/`clang`, with and without `FC_GPU_ENABLED`, project
  warning set plus `-Werror`: clean.
- Forced `__APPLE__` branch compile (`-D__APPLE__` with
  `FC_GPU_ENABLED`, both compilers, `-Werror`, `-fsyntax-only`):
  clean, including the new static asserts. This type-checks the
  Apple branch against Linux headers only. It proves nothing
  about Apple SDK headers, the arm64 `MTLSize`-by-value dispatch
  through `objc_msgSend`, the `dlopen` fallback, or any runtime
  behaviour.
- ASan+UBSan stub harness (own file outside the repo tree): both
  stub entries return `FC_ERR_UNSUPPORTED` and clear `*out` for
  nearest, bilinear, bicubic, lanczos, an invalid filter value,
  and blur radii 0/1/128/1024/1025, including NULL `out` and NULL
  source calls. The Apple branch was not executed.

### Remaining unverified risks

- Everything in the wave 6 validation plan still stands: compile
  on a macOS CI runner with the SDK (confirming the forced branch
  is the one built), run the size/filter/radius tolerance matrix
  against CPU, and run the leak loop. The wave 7 additions to
  confirm there are the `dlopen` of Metal.framework in a bare
  tool, the `NSAutoreleasePool` alloc/init/drain dance on current
  OS versions, and the last-error mutex under concurrent first
  failures.
- Apple docs note the system default device on macOS may need
  Core Graphics linked in the app for automatic graphics
  switching. Whether `dlopen` of Metal alone is enough in a bare
  command line tool was not testable here; if the macOS job shows
  a nil device there, the fix belongs in the probe step
  (link or load Core Graphics), not in fallback handling, which
  already degrades safely.
- The consuming Apple link still needs libobjc (`-lobjc`) for
  `objc_msgSend`/`sel_registerName`/`objc_getClass`; no CMake
  target wires that yet (pre-existing follow-up, unchanged).
- The fixed 8x8 threadgroup assumes `maxTotalThreadsPerThreadgroup`
  of at least 64, which holds on all shipping Apple GPUs but is
  never queried from the pipeline state. Low risk, noted for the
  hardware pass.
- `fc_device_enumerate()` still reports Metal absent, so
  `fc_accel` will not dispatch here until the hardware validation
  above passes and the probe in `fc_platform_backends.c` changes.

## Wave 9 (completeness pass)

Status is unchanged. **Not compiled against an Apple SDK, not
run on Apple hardware, not validated.** This wave re-read the
"remaining work" list, closed the two gaps in it that this file
can close on its own (the precompiled library path and the fixed
threadgroup), and audited the argument binding and every
Objective-C return value. No benchmarks were run.
`docs/SECURITY_REVIEW2.md` was checked again for Metal items. It
has none, same as wave 7 recorded.

### Remaining work list, re-audited

- Pipeline caching. Done in wave 6 and still in place: device,
  library, function and pipeline are created once per process
  per kernel behind `pthread_once`. The command queue is still
  created per run and released per run. That is deliberate. Queue
  creation is cheap next to a dispatch plus
  `waitUntilCompleted`, and a per-run queue keeps the existing
  release discipline intact. Caching the queue would add a
  shared-object surface for no measured gain, and this host
  cannot measure one.
- Precompiled libraries. Closed in this wave at the code level,
  see below. Producing a `.metallib` at build time is still
  outside this file, since no CMake target here builds one.
- Separable blur and resize, MPSImage kernels. Unchanged. The
  wave 6 reasoning stands: the direct kernels sit behind guards
  (blur radius 128, the tap ceilings) past which the CPU path
  runs, so a second pass would buy range the fallback already
  covers.
- Argument buffers and async completion. Unchanged. The audit
  below confirms the current `setBuffer`/`setBytes` binding
  matches both kernels, so argument buffers would only matter
  if the buffer count grows. Dispatch stays synchronous because
  the entry points have no completion callback to report to.
- Resource options. Unchanged since wave 7. Options 0 is
  `MTLResourceStorageModeShared` with the default CPU cache
  mode, named and pinned by static asserts.
- The Metal probe and the libobjc link. Unchanged and outside
  this file. `fc_device_enumerate()` still reports Metal
  absent.

### Library fallback chain

Cache creation (in `fc_metal_init_pipeline_cache()`) now tries
the precompiled path first. It asks the cached device for
`newDefaultLibrary` through `fc_metal_new_default_library()`.
A default library counts only when `newFunctionWithName:`
finds the kernel in it. In that case the runtime MSL compile
is skipped entirely. In every other case (no default library,
or a default library without this kernel, which is the common
case for an unrelated app metallib) the default library is
released and creation falls through to compiling the embedded
source with `newLibraryWithSource:options:error:`, exactly as
before.

One more step covers pipeline creation. If a function from the
default library yields no pipeline on this device (for example
a metallib built for another GPU family), that pair is released
and creation retries once from the embedded source before
giving up. Locals are nulled as they are released, so the
shared cleanup path cannot double-release on the retry.

Error capture was already in place from wave 6 and this wave
kept it intact. A source compile failure records
`metal library compile failed: <localizedDescription>` in
`fc_metal_last_error` before the creation pool drains, on both
the direct source path and the pipeline retry path. A function
lookup failure on the source path and a final pipeline failure
record their own context strings the same way. A function miss
in the default library records nothing, because a miss there
is the expected case and the source result that follows is the
one worth keeping. The two `error:` wrappers
(`fc_metal_new_library()`, `fc_metal_new_pipeline()`) now null
`*error_out` on entry, so an early return can never leave a
stale error pointer from an earlier call in the same creation.

Ownership follows the existing rule. `newDefaultLibrary` is a
`new*` selector, so its result is +1: released on the miss
paths, cache-retained for the process lifetime on the hit
path, same as the source-compiled library.

### Threadgroup size from the pipeline

The dispatch no longer assumes 8x8 fits. Each run reads the
cached pipeline's `maxTotalThreadsPerThreadgroup`
(`fc_metal_pipeline_max_threads()`, an NSUInteger return read
through the plain variadic `objc_msgSend` via `uintptr_t`,
which needs no typed function pointer or extra `memcpy`).
`fc_metal_threadgroup_side()` then keeps the preferred 8 per
axis when the reported maximum is at least 64, and otherwise
takes the largest square side whose square fits the maximum
(63 allows 7x7, 10 allows 3x3, 1 allows 1x1). The grid in
`fc_metal_run_rgba()` is rounded up with that same side, so
the threads dispatched always match the threadgroup the
kernels early-out against.

Two edge cases fall back instead of dispatching. A nil
pipeline never reaches the query, because the cached pipeline
is checked first. A reported maximum of 0 (no usable value)
returns side 0, which the run maps to `FC_ERR_UNSUPPORTED`
before any buffer or encoder exists. Resolving the side
before encoder creation matters: it keeps the failure exit on
the normal cleanup path instead of draining the autorelease
pool under an open encoding session.

### Argument binding audit

No change needed. Both MSL signatures match the host binding
at all three indices. Resize declares `device const uint *`
at `[[buffer(0)]]` for input, `device uint *` at
`[[buffer(1)]]` for output, and `constant ResizeParams &` at
`[[buffer(2)]]`. Blur declares the same shape with
`BlurParams`. The host binds the input buffer at 0 and the
output buffer at 1 with `setBuffer:offset:atIndex:`, and sends
the params struct at 2 with `setBytes:length:atIndex:`. The
host structs still match the MSL structs field for field,
pinned by the wave 7 static asserts. The comment at the encode
site now spells out both signatures next to the binding calls,
so a future edit that moves an index breaks against a comment
that says so.

### Error path audit

Every Objective-C return was re-checked against its callers.
The device, queue, library, function, pipeline, both buffers,
command buffer, encoder and output `contents` are each
nil-checked before use, and every failure among them leaves
the run status at `FC_ERR_UNSUPPORTED`, which is the CPU
fallback signal. Nil messaging covers the rest: the typed
encoder setters return quietly on a nil encoder or buffer,
and `fc_metal_send_id0()` returns nil on a nil receiver, which
is how the command buffer `error` check and the
`localizedDescription` read stay safe on failed creations.
The one case that had to be verified directly also holds:
`setComputePipelineState:` is only reached with the cached
pipeline that `fc_metal_cached_pipeline_for()` returned
non-nil, and `fc_metal_encoder_set_pipeline()` re-checks both
arguments before sending. The wave 9 additions follow the same
pattern. The default library and its function are released or
cache-retained on every path, the threadgroup query returns 0
on a nil pipeline, and no new exit path skips the pool drain.

### clang-tidy (this file only)

Baseline before this wave, run locked: Linux stub 0 warnings,
forced Apple 17
`clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
notices (the bounded `memcpy` and `memset` class documented in
wave 6) and 2 `misc-include-cleaner` false positives
(`pthread_once_t`, `pthread_mutex_t` from `<pthread.h>` at the
top of the same branch, not credited under the forced define
on Linux headers). After this wave the counts are identical:
stub 0, forced Apple 17 and 2. The new code added no `memcpy`
(the threadgroup query uses the direct variadic call) and no
real warning, so nothing was suppressed for this wave.

### Verification on this host (locked, no benchmarks)

- Linux `gcc` and `clang`, with and without `FC_GPU_ENABLED`,
  project warning set (`-Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion`) plus `-Werror`:
  clean.
- Forced `__APPLE__` branch compile (`-D__APPLE__` with
  `FC_GPU_ENABLED`, both compilers, `-Werror`, `-fsyntax-only`):
  clean, including the new wrappers. Same limit as before.
  This type-checks the Apple branch against Linux headers
  only. It proves nothing about Apple SDK headers, selector
  signatures on a real device, the NSUInteger return ABI, or
  runtime behaviour.
- ASan+UBSan stub harness (own file outside the repo tree,
  clang with `-fno-sanitize-recover=all`): both stub entries
  return `FC_ERR_UNSUPPORTED` and clear `*out` for nearest,
  bilinear, bicubic (mode 2), lanczos and an invalid filter
  value, and blur radii 0, 1, 128, 1024 and 1025, including
  NULL `out` and NULL source calls. The Apple branch was not
  executed.

### Remaining macOS-only verification

Everything in the wave 6 validation plan still stands. This
wave adds these items to it, in the order a macOS job would
merge them:

1. Compile `fc_metal.c` on a macOS CI runner with the SDK and
   the project `-Werror` set, and confirm the Apple branch is
   the one built. Fix selector or signature mismatches there
   without weakening warnings.
2. Confirm `newDefaultLibrary` still returns the bundle
   default library on current OS versions. It is deprecated
   in favour of `newDefaultLibraryWithBundle:error:` on newer
   releases, and a future removal would not break the fallback
   (the embedded source compile still runs), but the precompiled
   path would silently never trigger. Test all three shapes:
   no default library, a default library without these
   kernels, and one built from the embedded sources, plus the
   pipeline retry when a precompiled function yields no
   pipeline on the test device.
3. Read `maxTotalThreadsPerThreadgroup` back from a real
   pipeline on each test GPU and confirm the value is sane
   (at least 64 on all shipping Apple GPUs, so 8x8 should be
   selected unchanged). A device reporting under 64 cannot be
   simulated on real hardware, so the clamp itself needs a
   unit-level check or a logged value from the hardware run.
4. Run the tolerance matrix against CPU for nearest, bilinear
   and bicubic resize and for blur radii 0, 1, 2, 7 and 128,
   asserting max per-channel error within the `fc_accel.h`
   contract, and confirm the negative cases still fall back
   (non-RGBA32, lanczos, radius 129, tap ceilings).
5. Run the leak loop over repeated calls, including the
   default-library miss path (release) and hit path (cache
   retain), and the concurrent first-call case for the
   last-error mutex.
6. Wire `-lobjc` into the consuming Apple link and confirm a
   bare command line tool finds a device through the wave 7
   `dlopen` fallback. Only after steps 1 to 5 pass does the
   probe in `fc_platform_backends.c` change, and not before.

## Wave 10 (final pass)

Status is unchanged. **Not compiled against an Apple SDK, not
run on Apple hardware, not validated.** This wave made the two
code-level changes its brief asked for (the bundle-library
refinement and an MPS probe), re-audited the wave 9 items it
named, and re-ran the locked compile/tidy checks. No benchmarks
and no harness executions this wave, per the brief. This file
only: `src/gpu/fc_metal.c` and this section changed.

On the brief's first check: the CMake Apple `-fblocks` lines are
present (`CMakeLists.txt`, `if(APPLE)` block setting
`COMPILE_OPTIONS -fblocks`), but they are scoped to
`src/gpu/fc_videotoolbox.c` only, whose VideoToolbox
declarations use block callback types. `fc_metal.c` forms no
blocks, so it needs no such property; if a future completion
handler ever lands here, give this file the same per-file
property in the same block.

### Bundle-library refinement (newDefaultLibrary deprecation)

Wave 9 item 2 above flagged that `newDefaultLibrary` is
deprecated in favour of `newDefaultLibraryWithBundle:error:`.
The chain in `fc_metal_init_pipeline_cache()` is now, in order:

1. `newDefaultLibrary` (wave 9), with the kernel confirmed by
   `newFunctionWithName:` before it counts as a hit.
2. **New:** only when step 1 returned nil (not on a function
   miss in a non-nil library -- the main-bundle library is the
   same metallib that miss just searched, so retrying it through
   the bundle would miss again), `fc_metal_new_bundle_default_library()`:
   `[NSBundle mainBundle]`, then
   `newDefaultLibraryWithBundle:error:` on the device
   (the documented macOS 10.13+ replacement), then -- probed
   second, because the brief named it -- a guarded
   `[bundle defaultLibrary]` getter. The library counts only
   when the kernel is found in it, exactly like step 1.
3. The embedded-source compile (wave 9 fallback, unchanged).

Every selector in steps 1-2 that is version-gated is now sent
only after a `respondsToSelector:` check
(`fc_metal_responds()`), because sending an unimplemented
selector raises rather than returning nil: if a future OS
removes `newDefaultLibrary`, step 1 now misses cleanly into
step 2 instead of aborting (the wave 9 text predicted removal
would be harmless; unguarded, it would not have been). The
bundle attempt is nil-checked at every step (missing NSBundle
class, no `mainBundle`, nil bundle, nil library) and collapses
to the source compile on any miss.

Ownership follows the existing rule per step. `newDefaultLibrary`
and `newDefaultLibraryWithBundle:error:` are `new*` selectors
(+1: released on a miss, cache-retained on a hit, and covered by
the wave 9 pipeline-failure retry -- a bundle-hit function that
yields no pipeline is discarded and creation retries once from
source, with locals nulled against double-release).
`mainBundle` and a `defaultLibrary` getter are +0: the bundle
itself is the pool-drained singleton, and a getter hit is
normalised to +1 with an explicit `retain`
(`fc_metal_retain()`) before it joins the same discipline. The
bundle attempt's `NSError` out-param is discarded (pool-drained,
never noted): a bundle miss is silent, like the wave 9
default-library miss, and the source path remains the recorded
error. Cache creation stays inside its one autorelease pool;
the bundle block adds no early return or `goto`, and every
failure still exits through the shared cleanup that releases
partial +1s and drains last (re-audited below).

### MPS: probe skeleton shipped, encode deliberately not wired

Implemented: `fc_metal_mps_probe()`. It `dlopen`s
`MetalPerformanceShaders.framework` (handle never `dlclose`d,
mirroring wave 7's Metal-framework handle), resolves
`MPSImageLanczosScale` and `MPSImageGaussianBlur` with
`objc_getClass`, and requires each class's instances to answer
its creation selector (`initWithDevice:` /
`initWithDevice:sigma:`) and
`encodeToCommandBuffer:sourceTexture:destinationTexture:` via
`instancesRespondToSelector:` -- the exact selectors an encode
path would send. It creates no retained objects. It is called
from `fc_metal_run_rgba()` only when the cached pipeline is nil
on a device-present host (the brief's pipeline-failure trigger);
a successful probe records an internal last-error note
(`metal MPS available; encode path not wired (wave 10)`) and
the run still returns `FC_ERR_UNSUPPORTED` into the CPU
fallback. A failed probe records nothing, leaving the
cache-creation note untouched. Until encode wiring caches it,
the probe runs per failed call; re-`dlopen` of a loaded image
is a dyld cache hit.

**Skipped, with reasons: the actual MPS encode path** (textures,
descriptor, `newTextureWithDescriptor:offset:bytesPerRow:`
readback, commit/wait). The brief allowed this if the design
exploded, and judged against uncompiled Apple code it does:

- Correctness over coverage. The texture half needs values this
  host cannot verify against an SDK: the `MTLPixelFormat` enum
  integer for RGBA8Unorm, the `MTLTextureDescriptor` property
  setters (`storageMode`, `usage`, `cpuCacheMode`) as typed
  sends, and the `MTLRegion`-by-value `getBytes:` readback ABI
  (a 48-byte struct through `objc_msgSend`, unlike the pinned
  `MTLSize` dispatch). A wrong-but-live MPS path produces wrong
  pixels or crashes on hardware where the CPU fallback is
  correct today; an absent path cannot. Forced-`__APPLE__`
  compiles on Linux prove syntax only (see verification).
- Semantics. `MPSImageGaussianBlur` is Gaussian, not the box
  blur `fc_gpu_metal_box_blur` contracts: substituting it would
  silently change results beyond the `+-2` tolerance. Only
  Lanczos is an exact-match MPS candidate, and the resize entry
  still returns `FC_ERR_UNSUPPORTED` for lanczos before
  `fc_metal_run_rgba()` is reached, so the probe's pipeline-
  failure trigger cannot serve it yet either.

The future encode design, for the macOS job to implement
against the SDK rather than from memory here: extend the probe
result into the run (both resize-lanczos and the
pipeline-failure point); build source/destination textures
from the existing shared `MTLBuffer`s with
`[buffer newTextureWithDescriptor:offset:bytesPerRow:]` over a
`texture2DDescriptorWithPixelFormat:width:height:mipped:`
descriptor set to the confirmed RGBA8Unorm enum and shared
storage; alloc/init the kernel (`initWithDevice:` for both
classes, `initWithDevice:sigma:` for blur if a Gaussian entry
point is ever wanted -- it is not box blur); encode into the
per-run command buffer alongside the existing queue/commit/
wait/error-check sequence; read the destination texture back
(`getBytes:bytesPerRow:fromRegion:mipLevel:` with
`MTLRegion{{0,0,0},{w,h,1}}`, or copy texture-to-buffer first);
release kernel/textures as +1s and drain, unchanged. Every
failure stays `FC_ERR_UNSUPPORTED`.

### Wave 9 items re-audited

**Cache latching vs. a later-appearing library: accepted, now
documented.** `pthread_once` freezes whichever path won the
first creation. If that creation failed outright, the slot
stays NULL even if a default/bundle metallib only became
available later in the process (a `dlopen`ed plugin, say); if it
succeeded from source, a later metallib is never consulted. No
retry mechanism is added, deliberately: a bundle's metallib set
is fixed at launch in every real host, a latched miss is a
correct CPU fallback rather than a wrong result, and the wave 6
reason for latching -- never recompiling a failing library per
call -- still stands. The cache comment now states this
interaction where the next reader will look.

**Autorelease-pool drain on the new paths: re-audited, no leak
and no skipped drain.** In cache creation the pool still begins
after the device check (the device-absent early return owns no
pool in that function; the device init drained its own), the
bundle block contains no exit, and all failures still join the
one cleanup that releases partial +1s then drains. The bundle
helper's +0s (`mainBundle`, any `defaultLibrary` getter result
before its `retain`, the discarded `NSError`) are all reclaimed
by that drain; its +1s follow release-or-cache-retain. The MPS
probe runs inside the run path's pool, creates no pool objects
and `note_error` with a NULL error composes only a stack buffer
under the existing mutex (now documented as the second writer
the wave 9 comment previously denied). A NULL pool from
`fc_metal_pool_begin()` failure still degrades to the host
pool, as before.

### clang-tidy (this file only)

Re-run locked, single file. Linux stub: 0 warnings. Forced
Apple (`-D__APPLE__` with `FC_GPU_ENABLED`, `-fblocks`): the
same 17
`clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
bounded-copy notices and the same 2 `misc-include-cleaner`
false positives (`pthread_once_t`, `pthread_mutex_t`) as wave
9, and no other warning. No new warning was suppressed: the
wave 10 wrappers deliberately use the direct variadic
`objc_msgSend` (pointer argument, low-byte BOOL result) instead
of new `memcpy`-routed typed sends, so the bounded-copy count
did not grow.

### Verification on this host (locked, no execution)

- Linux `gcc` and `clang`, `-c` single TU with and without
  `FC_GPU_ENABLED`, project warning set (`-Wall -Wextra
  -Wpedantic -Wshadow -Wformat=2 -Wconversion -Wsign-conversion`)
  plus `-Werror`: clean.
- Forced `__APPLE__` syntax compile, both compilers, `-Werror`:
  clang with `-fblocks` clean; gcc clean without `-fblocks`
  (gcc does not accept the clang-only flag). Syntax/type level
  only, against Linux headers -- proves nothing about the
  bundle selectors, `newDefaultLibraryWithBundle:error:`
  availability, BOOL-return extraction, MPS class registration,
  or any runtime behaviour.
- No harness or binary was executed this wave, per the brief;
  the stub-behaviour items from earlier waves are unchanged
  (no stub code was touched).

### Remaining macOS-only verification (additions)

On top of the wave 9 list (SDK compile, tolerance matrix, leak
loop, `-lobjc` wiring, probe flip gate):

1. Confirm the bundle chain's three shapes on current OS
   versions: no library anywhere (source compile, as today);
   `newDefaultLibrary` nil but a main-bundle metallib built
   from the embedded sources (bundle hit, kernel found, source
   compile skipped); metallib present but without these kernels
   (silent miss into source). Record which of
   `newDefaultLibraryWithBundle:error:` / the probed
   `defaultLibrary` getter actually answered, and that the
   responds-guarded `newDefaultLibrary` send survives on an OS
   where the selector is absent or refuses.
2. Confirm the MPS probe on a device-present host whose MSL
   compile is made to fail: framework path and binary name
   (`MetalPerformanceShaders.framework/MetalPerformanceShaders`)
   load, both classes register, and the four probed instance
   selectors answer. Only then is the encode design above worth
   implementing, against the SDK's confirmed pixel-format enum
   and `MTLRegion` ABI.
3. Confirm the latching behaviour is the accepted one in
   practice: first creation with no metallib latches the source
   compile for the process, and a failed first creation never
   retries -- both observed via the internal note, both falling
   back correctly.
