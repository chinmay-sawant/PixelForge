# GPU verification policy and results

This document describes how the accelerated image ops are verified
against the CPU reference, and records what the verification test
actually observed on this host. The test is `tests/test_gpu_vulkan.c`
(target `fc_gpu_vulkan`).

## Verification rules

The accel entry points (`fc_accel_resize`, `fc_accel_box_blur`) report
through `backend_used` which backend produced the result. The test
applies a different rule depending on that value, not on the backend
that was requested:

- CPU fallback: the result must be bitwise identical to the plain API
  (`fc_image_resize` / `fc_image_box_blur`). The check is a `memcmp`
  over the image data plus dimensions and format. This rule is strict
  because the fallback path calls the plain API directly, so any
  difference is a dispatch bug.
- GPU backend: the result must match the plain CPU result within
  +-2 per channel. The test records the maximum per-channel
  difference and requires it to be at most 2. Dimensions and format
  must still match exactly.

The +-2 tolerance exists because a GPU kernel computes in floating
point with its own rounding, and a separable resize can accumulate
rounding in a different order than the CPU path, so results can
legitimately differ by a count or two in a channel. Format conversion
on the way into and out of the kernel can add another count. An error
larger than 2 points at a real defect instead: wrong filter weights,
swapped channels, an off-by-one in sampling positions, or bad edge
handling.

Requesting a backend never guarantees that backend ran. With
`FC_ENABLE_GPU=OFF`, without a Vulkan device, or for an input the
kernel does not accept, the accel call falls back to CPU and reports
`backend_used=cpu`. The test passes in all of those cases because the
assertions follow the reported backend. One consistency rule is
checked either way: if any call reports `backend_used=vulkan`, then
`fc_device_enumerate` must report the Vulkan entry as available.

## Coverage in the test

Ops:

- Bilinear resize (`FC_RESIZE_BILINEAR` only; the Vulkan kernel
  accepts bilinear and falls back for other filters).
- Box blur at radius 0, 1, and 3. Radius 0 has no kernel and must
  fall back to the plain-API clone result.

Source patterns:

- Gradient 31x17 RGBA32, a different colour at every pixel.
- Uniform 16x16 GRAY8, every byte 200.
- Impulse 9x9 RGB24, black except one coloured centre pixel.

Resize destinations for every pattern: 13x9, 64x48 (upscale), 1x1,
and the source size unchanged. Every case runs with both
`FC_DEVICE_CPU` and `FC_DEVICE_VULKAN` requested, against a fresh
plain-API reference computed in the test.

On the GPU path, non-RGBA32 sources are converted to RGBA32 with
`fc_image_convert` before dispatch and converted back to the source
format afterwards (see `src/gpu/fc_vulkan_compute.c`), so the GRAY8
and RGB24 patterns also exercise the conversion round trip. The CPU
fallback path preserves the source format directly.

Error cases, for both requested backends: NULL source on resize and
box blur, and zero destination width or height on resize. Each case
compares the accel status code with the plain API code for the same
arguments, and requires `*out == NULL` and an unchanged
`*backend_used` on error.

Enumeration sanity: total count 8 and a present CPU entry are
asserted. Vulkan availability and name are printed but not asserted,
because CI hosts differ. The backend_used consistency rule above is
asserted instead.

The test also compares `fc_mem` live counters against a baseline
taken at startup, after calling `fc_tpool_default_shutdown()` so that
shared thread pool storage is not counted as a leak.

Each case prints one summary line:

```
VULKAN resize backend_used=vulkan maxdiff=1 src=gradient dst=13x9
```

so CI logs show which backend actually ran and the measured drift.

## Lavapipe caveat

The Vulkan device on this host is llvmpipe, the Mesa software Vulkan
driver. A pass on llvmpipe proves the Vulkan plumbing works: loader
loading, instance and device creation, queue selection, shader module
and pipeline creation, descriptor setup, command submission, and
readback. It does not prove anything about real GPU hardware:
timings, driver quirks on hardware drivers, device limits, or
behaviour under a hardware scheduler are all absent under a software
ICD. Treat an llvmpipe pass as necessary, not sufficient.

## How to run

GPU build:

```
cmake -S . -B build -DFC_ENABLE_GPU=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2 --target fc_gpu_vulkan
ctest --test-dir build -R gpu_vulkan --output-on-failure
```

Without `-DFC_ENABLE_GPU=ON` the same test runs against the stub
backend and must pass with every case on the CPU fallback. Setting
`FC_VK_DEBUG=1` makes the Vulkan kernel print the `VkResult` of each
stage to stderr, which narrows down where a failure happens.

## Results on this host

Run date: 2026-12-28. Host Vulkan device: `llvmpipe (LLVM 15.0.7,
256 bits)`, reported available by enumerate. Note that enumerate
reported `supports_compute=0` for Vulkan on this run; dispatch still
tries an available compute backend and relies on `backend_used` to
say what ran.

GPU build off (`/tmp/fc-w4-g2-off` in the wave scratch area): all
checks pass. Every case, CPU- and Vulkan-requested, reports
`backend_used=cpu` with `maxdiff=0`, as expected when the Vulkan
probe is compiled out. The `fc_mem` leak check passes.

GPU build on (`/tmp/fc-w4-g2`): the CPU-requested cases pass bitwise
with `maxdiff=0`. The Vulkan path did not complete a single case.
The first Vulkan-requested resize (gradient to 13x9) segfaults inside
the llvmpipe driver (frames in `libvulkan_lvp.so` and libLLVM under
AddressSanitizer, on a driver worker thread), so no
`backend_used=vulkan` result and no Vulkan maxdiff were observed.
An earlier iteration of the kernel failed every Vulkan case cleanly
with `FC_ERR_INTERNAL` because `vkGetDeviceQueue` was called through
a typedef that declared a `VkResult` return; the Vulkan function
returns void. That was fixed during this wave, after which the
driver crash above is the remaining blocker. Box blur radius 0
still passes on Vulkan requests through the CPU fallback clone.

AddressSanitizer build (`FC_SANITIZERS=address`, GPU on): no
AddressSanitizer findings in FrameCore code on the paths exercised
before the driver crash. The crash itself is in the driver, not in
instrumented code.

Summary of observed backends on this host:

| Requested | Op | backend_used observed | Max diff |
|---|---|---|---|
| CPU | resize bilinear, all patterns and sizes | cpu | 0 (bitwise) |
| CPU | box blur r0/r1/r3, all patterns | cpu | 0 (bitwise) |
| Vulkan | resize bilinear | crash in driver on first case | not measured |
| Vulkan | box blur r1/r3 | crash in driver (same path) | not measured |
| Vulkan | box blur r0 | cpu (fallback clone) | 0 (bitwise) |

Rerun the GPU build after the kernel crash is fixed. The expected
outcome is `backend_used=vulkan` lines with `maxdiff` at most 2 for
the cases the kernel accepts, and `backend_used=cpu` lines with
`maxdiff=0` for the ones it declines.
