# GPU tolerance policy and verification harness

`tests/test_gpu_verify.c` (CMake target `fc_gpu_verify`) systematically
compares `fc_accel_resize` and `fc_accel_box_blur` against the plain CPU
APIs (`fc_image_resize`, `fc_image_box_blur`) across backends, filters,
pixel formats and sizes, and prints a per-op x per-backend matrix to
stdout for CI log evidence.

## Tolerance policy

The rule depends on which backend actually ran, as reported through
`*backend_used`:

| `backend_used` | Assertion |
| --- | --- |
| `FC_DEVICE_CPU` | **Bitwise identical** to the plain API (`memcmp` over the whole image, plus identical dimensions/format/stride). |
| requested non-CPU backend | max per-byte abs diff **<= 2** **and** mean abs diff **<= 0.5** (both printed per GPU case and aggregated in the matrix). |
| anything else | failure. |

Why +-2 for a real GPU kernel: the CPU kernels use integer/fixed-point
arithmetic with a defined rounding at each step, while GPU shaders
compute in float32 (resampling taps, blur sums and the final division)
and round once at the end. Accumulated over the taps of a widened
downscale support or a blur window, that alone explains +-1.
Non-RGBA32 sources add a second rounding: the Vulkan kernel converts
to RGBA32, runs, and converts back. +-2 is headroom for those effects,
not for different sampling positions — a kernel that sampled at
different coordinates would blow past +-2 on the high-frequency corpus
images (checkerboard, LCG noise). The mean <= 0.5 bound is the bias
guard: a systematic off-by-one (e.g. truncation instead of rounding)
stays within max 2 but pushes the mean toward 1.

The CPU path has no such allowance: `fc_accel_*` delegates to the plain
APIs, so any difference on the CPU path is a dispatch bug, full stop.

## Dispatch rules asserted

Confirmed against `src/gpu/fc_accel.c`:

- `FC_DEVICE_CPU` requested -> CPU path, bitwise.
- `FC_DEVICE_VAAPI` requested -> CPU path, bitwise. VA-API has no
  accel *compute* entry (it is a video-decode backend), and the
  dispatch has no VAAPI image kernel.
- Invalid backend `(fc_device_backend_t)99` -> CPU path, bitwise.
  `fc_accel_backend_has_compute()` finds no matching
  `fc_device_enumerate()` entry for an unknown value and returns 0, so
  the dispatch falls through to CPU. It does **not** error. The harness
  asserts exactly that.
- `FC_DEVICE_VULKAN` / `FC_DEVICE_METAL` / `FC_DEVICE_D3D12` requested
  -> either the requested backend (tolerance above) or CPU (bitwise),
  decided per call by `backend_used`. A backend returns
  `FC_ERR_UNSUPPORTED` internally when it has no kernel for the
  op/filter/format (e.g. the Vulkan resize kernel is bilinear-only),
  and `fc_accel_*` then falls back to CPU.
- A hard backend error (any status other than `FC_ERR_UNSUPPORTED`)
  currently propagates to the caller with `*out == NULL` — see the
  "blocking finding" below. The harness treats that as a failure for
  valid inputs and reports the status.

## Coverage matrix

Ops and parameters:

- `fc_accel_resize`: all 4 filters (nearest, bilinear, bicubic,
  lanczos) — the GPU path may only implement bilinear; the other
  filters must fall back bitwise.
- `fc_accel_box_blur`: radius 1 and 4.
- Requested backends: CPU, Vulkan, Metal, D3D12, VAAPI, invalid-99.

In-test image corpus:

| Image | Format | Size | Content |
| --- | --- | --- | --- |
| gradient | RGBA32 | 63x41 | ramp in every channel, varying alpha |
| checkerboard | RGB24 | 64x64 | 8px cells, saturated colors |
| uniform | GRAY8 | 17x17 | constant 177 |
| LCG random | RGBA32 | 128x96 | bytes from LCG seeded `0x12345678` |
| photo-like | RGB24 | 160x120 | sum of sines per channel |

Resize target sizes per corpus image: same-size, downscale 1/2,
downscale 1/4, upscale 2x, extreme aspect 8x128. Plus a dedicated
extreme-aspect case: a 128x8 RGBA gradient resized to 8x128 (all
filters, all backends), and box blur on it.

Totals: 104 resize cases and 12 box-blur cases per requested backend
(696 accel calls), each compared against a freshly computed plain-API
reference. The test ends with `fc_tpool_default_shutdown()` before the
`fc_mem` leak-baseline check (live allocations/bytes must return to
baseline), per the wave-2 lesson about the lazily created default pool.

## How to run

Both configurations must pass:

```sh
# GPU build (real dispatch, e.g. lavapipe/llvmpipe Vulkan on Linux)
cmake -S . -B /tmp/fc-w4-g9 -DFC_ENABLE_GPU=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/fc-w4-g9 --target fc_gpu_verify -j2
/tmp/fc-w4-g9/fc_gpu_verify

# GPU code compiled out (stubs return FC_ERR_UNSUPPORTED -> CPU fallback)
cmake -S . -B /tmp/fc-w4-g9-off -DFC_ENABLE_GPU=OFF -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/fc-w4-g9-off --target fc_gpu_verify -j2
/tmp/fc-w4-g9-off/fc_gpu_verify

# ASan variant of the ON build
cmake -S . -B /tmp/fc-w4-g9-asan -DFC_ENABLE_GPU=ON -DFC_SANITIZERS=address -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/fc-w4-g9-asan --target fc_gpu_verify -j2
/tmp/fc-w4-g9-asan/fc_gpu_verify
```

(In the wave-5 environment builds/tests were serialized with
`flock /tmp/framecore-wave4.lock`.)

Output: a `DEVICE` line per enumerated backend, one `GPU-CASE` line per
case that ran on a non-CPU backend (`maxdiff=`, `mean=`), `FAIL:` lines
for violations, then the `GPU_VERIFY_MATRIX` summary
(op x requested backend -> used set, case/cpu/gpu/other/error counts,
global maxdiff, aggregate and worst-case mean abs diff) and a final
`SUMMARY`/`PASS`/`FAIL` line.

## Results on this host (2026-12-28)

Host Vulkan device: `llvmpipe (LLVM 15.0.7, 256 bits)`, available=1,
supports_compute=0 (`fc_device.c` still reports no implemented compute
backend; `fc_accel.c` tries the compute backends when `available`, so
the Vulkan kernel is exercised regardless).

### `FC_ENABLE_GPU=ON` — FAIL (blocking finding below)

| op | requested | used | cases | cpu | gpu | errors | maxdiff | mean_abs |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| resize | CPU | CPU | 104 | 104 | 0 | 0 | 0 | 0 |
| resize | VULKAN | CPU | 104 | 78 | 0 | 26 | 0 | 0 |
| resize | METAL | CPU | 104 | 104 | 0 | 0 | 0 | 0 |
| resize | D3D12 | CPU | 104 | 104 | 0 | 0 | 0 | 0 |
| resize | VAAPI | CPU | 104 | 104 | 0 | 0 | 0 | 0 |
| resize | invalid-99 | CPU | 104 | 104 | 0 | 0 | 0 | 0 |
| box_blur | CPU | CPU | 12 | 12 | 0 | 0 | 0 | 0 |
| box_blur | VULKAN | - | 12 | 0 | 0 | 12 | - | - |
| box_blur | METAL | CPU | 12 | 12 | 0 | 0 | 0 | 0 |
| box_blur | D3D12 | CPU | 12 | 12 | 0 | 0 | 0 | 0 |
| box_blur | VAAPI | CPU | 12 | 12 | 0 | 0 | 0 | 0 |
| box_blur | invalid-99 | CPU | 12 | 12 | 0 | 0 | 0 | 0 |

The 78 Vulkan resize CPU cases are exactly the nearest/bicubic/lanczos
filters (26 each): the kernel returns `FC_ERR_UNSUPPORTED` for
non-bilinear filters and the fallback is bitwise, as designed. The 26
bilinear resize cases and all 12 box-blur cases fail with status
`-10` (`FC_ERR_INTERNAL`) and no image — see below. No case ran on the
GPU, so **no GPU tolerance measurement exists yet**; the +-2/mean
assertions are in place and will bind as soon as the kernel runs.

An ASan build of the same ON configuration shows the identical
38 failures and no AddressSanitizer reports (the failures are clean
error returns, no memory errors in the attempted dispatch).

### `FC_ENABLE_GPU=OFF` — PASS

All 696 cases used the CPU backend bitwise (maxdiff 0, mean 0),
including Vulkan/Metal/D3D12/VAAPI/invalid-99 requests (stub entries
return `FC_ERR_UNSUPPORTED`), leak baseline clean. Exit 0.

### Blocking finding: Vulkan kernel never dispatches on lavapipe

`FC_VK_DEBUG=1` shows every Vulkan attempt dying at context creation:

```
[fc_vulkan_compute] vkCreateInstance: VkResult=0
[fc_vulkan_compute] vkCreateDevice: VkResult=0
[fc_vulkan_compute] vkGetDeviceQueue: VkResult=930297536   (varies per call)
```

`vkGetDeviceQueue` returns `void` in the Vulkan spec, but
`src/gpu/fc_vulkan_compute.c` declares it as

```c
typedef fc_vkc_result_t (*fc_vkc_get_device_queue_fn)(...);
```

and checks the "result" against `VK_SUCCESS`. The value read back is
register garbage (pointer-shaped, different every call), so
`fc_vkc_map_result()` returns `FC_ERR_INTERNAL` for every call, and
`fc_accel_*` propagates hard errors instead of falling back.
CPU-requested and unavailable-backend cases are unaffected.

Fix (owner: the Vulkan kernel file, not this harness): declare the
typedef `void`, call it, and check only `ctx->queue != NULL`. After
that fix this harness will report real GPU-CASE diffs; the kernel's
own alpha/bilinear math still has to land within +-2 on the
checkerboard/LCG cases.

Note the tension this exposes: `include/framecore/fc_accel.h`
documents that on error the returned status is the plain API's status
for the same arguments (i.e. `FC_OK` for valid inputs, via fallback),
while the current `fc_accel.c` propagates hard backend errors. This
harness asserts the public-header contract (valid inputs succeed,
either bitwise on CPU or within tolerance on GPU); whichever way the
propagate-vs-fallback decision lands, the harness binds it.

## Remaining verification gaps

- **Metal**: unverified anywhere. On this Linux host the backend is
  unavailable and requests fall back to CPU; the Apple implementation
  block has never been compiled or run. Needs a macOS CI job.
- **Direct3D 12**: unverified. On this host it is unavailable; the
  entry is probe-only (returns `FC_ERR_UNSUPPORTED` even on Windows),
  so the Linux result only proves the CPU fallback.
- **Video decode accel** (VAAPI, D3D11VA, VideoToolbox, MediaCodec):
  not covered by this harness. Those entries return
  `FC_ERR_UNSUPPORTED`; the pipeline fallback is the CPU decoders and
  `fc_device_best_video_decode_backend()` returns CPU. Decode
  equivalence needs a bitstream-level harness, not an image-op one.
- **Formats not in the corpus**: BGR24, BGRA32, GRAY_ALPHA8 are not
  exercised (the Vulkan RGBA32 round-trip should cover them, but only
  RGB24/RGBA32/GRAY8 are measured here).
- **Other Vulkan devices/drivers**: only llvmpipe was available. Real
  GPUs, other queue families and non-host-coherent memory selection
  are unmeasured.
- **GPU tolerance itself**: no successful GPU run exists yet (finding
  above), so maxdiff<=2 / mean<=0.5 are asserted but unmeasured.
  Unsupported-filter fallback (nearest/bicubic/lanczos on Vulkan) *is*
  measured bitwise.
- **Limits**: kernel tap/pixel budgets (blur radius >32 taps/axis,
  resize support >32, >2^26 pixels) return `FC_ERR_UNSUPPORTED` by
  design; only the in-budget range is tolerance-checked here.
