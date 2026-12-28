# D3D12 backend

## Status

`src/gpu/fc_d3d12.c` defines `fc_gpu_d3d12_resize` and
`fc_gpu_d3d12_box_blur` on every platform, per the contract in
`src/gpu/fc_accel_internal.h`. Both entries return
`FC_ERR_UNSUPPORTED` today, and set `*out` to NULL when `out` is
non-NULL. No D3D12 kernels exist yet. `fc_accel.c` treats
`FC_ERR_UNSUPPORTED` as "fall back to CPU", so callers see a correct
CPU result. Enumeration is unchanged: `fc_device_enumerate` still
reports the D3D12 backend as unavailable with
`supports_compute == 0`, because the platform probe in
`src/gpu/fc_platform_backends.c` is a separate stub and because
present-but-unimplemented must never advertise compute.

What does exist on Windows, when `FC_GPU_ENABLED` is defined, is a
real probe inside this file. The entries call it and discard the
result:

- Load `dxgi.dll`, resolve `CreateDXGIFactory1`, and create an
  `IDXGIFactory1`.
- Call `EnumAdapters1` for adapter 0 (vtable slot 12).
- Read the adapter description with `GetDesc1` into 8192 bytes of
  oversized storage and convert the wide name to plain bytes lossily,
  inside this file only. Nothing returns the name to a caller.
- Load `d3d12.dll`, resolve `D3D12CreateDevice`, and try to create
  an `ID3D12Device` at feature level 11_0 on that adapter.
- Release the device, adapter, and factory through vtable slot 2 on
  every path, then free both libraries.

The probe uses only `<windows.h>` plus local typedefs for the few
COM interfaces it touches. It does not include `<d3d12.h>` or
`<dxgi.h>`, so this translation unit syntax checks with a Windows C
compiler that has no SDK headers installed.

That last sentence has a limit. The local mingw-w64 headers on the
development host were used to check GUID values and vtable slot
order, and the file cross-compiles with mingw-w64. It has not run on
Windows, and it has not compiled under MSVC. Treat the Windows path
as written and cross-checked, not as proven.

## Why runtime HLSL instead of precompiled DXIL

The next step adds compute kernels. Two ways exist to get DXIL
bytecode into `CreateComputePipelineState`:

1. Compile HLSL offline with `fxc` or `dxc`, embed the bytecode
   blob in the binary, and pass it straight to pipeline creation.
2. Embed HLSL source and compile it at runtime with `D3DCompile`
   from `d3dcompiler_47.dll`, reached through `GetProcAddress` like
   the probe reaches `dxgi.dll` and `d3d12.dll`. Pass the resulting
   blob to pipeline creation.

This backend should use option 2 first. Precompiled DXIL needs a
shader compiler in the build, and the current build has none on any
host. It also pins the blob to the compiler version that produced
it. Runtime compilation needs no build-time tool, and
`d3dcompiler_47.dll` ships with Windows, so the existing
`LoadLibraryA` and `GetProcAddress` pattern covers it.

The cost is real. `D3DCompile` can fail at runtime on a machine
where the DLL is absent, and a shader bug then shows up for end
users instead of at build time. The kernel code must handle that
failure by returning `FC_ERR_UNSUPPORTED`, never by crashing.

Precompiled DXIL becomes the better choice once the build gains a
shader compiler step, for example with the Windows SDK on a CI
runner. At that point, move the same HLSL source through `dxc` at
build time and delete the runtime compile path. The kernel math
does not change either way.

## Next steps to add kernels

Do these in order. Steps 1 to 3 replace the probe call with a device
context. Steps 4 and 5 add the two kernels. Step 6 wires the result
into device enumeration.

1. Grow the local typedefs or include the SDK headers. The kernel
   path needs command queue, allocator, command list, descriptor
   heap, root signature, and pipeline state objects. Hand-writing
   those vtables correctly is a lot of unverifiable surface. If the
   build can include `<d3d12.h>` and `<dxgi1_6.h>` on Windows, do
   that and delete the local typedefs for everything except the
   dynamic loading helpers. See the risks section.
2. Add a small context struct holding the device, queue, factory
   pointer, and library handles, plus a create step and a destroy
   step. Create it once per call for now. Cache it later only with
   a thread-safety plan, since `fc_accel` entries can run on any
   thread.
3. Add the runtime shader compile helper. Load
   `d3dcompiler_47.dll`, resolve `D3DCompile`, and compile the
   embedded HLSL with a `cs_5_0` entry point named `main`. Model
   `ID3DBlob` with the three `IUnknown` slots plus `GetBufferPointer`
   and `GetBufferSize`. On failure, release the error blob and
   return `FC_ERR_UNSUPPORTED` so the CPU fallback runs.
4. Add resize first. Port the math from the Vulkan backend (G1):
   same input sampling, same filter weights for nearest, bilinear,
   bicubic, and Lanczos, same output bounds. Upload the source
   pixels into a GPU buffer (mind the row stride in `fc_image_t`),
   bind width, height, and filter as constants, dispatch over the
   destination size, copy the result back, and store it in a new
   `fc_image_t`. Validate arguments before touching D3D12 and
   return the same codes the CPU path returns.
5. Add box blur the same way, reusing the Vulkan blur math and
   dispatching over the source size with the radius as a constant.
6. Flip the capability flags only when the kernels pass the CI
   checks below. `fc_device_enumerate` reports
   `supports_compute == 1` for D3D12 when the probe finds hardware
   and the kernels exist. Update the Windows branch of
   `fc_gpu_probe_platform` in `fc_platform_backends.c` at the same
   time, so enumeration and dispatch agree.

Every COM object follows one rule from the probe code: release in
reverse creation order on every path, and free the DLL handles only
after the last release. A leak on an error path is a bug even when
the caller gets the right fallback result.

## CI validation plan

The Linux build proves the stubs. It cannot prove the Windows code.
Validation needs a Windows runner with a GPU or a software adapter
that D3D12 accepts, such as the Microsoft Basic Render Driver.

1. Build on the Windows runner with MSVC and `/W4 /permissive-`,
   plus `/WX` when `FC_WERROR` is on, matching the existing CMake
   warning setup. This is the check the mingw cross-compile cannot
   replace, because MSVC rejects some casts and declarations that
   GCC accepts.
2. Run the `fc_accel` tests on the Windows runner. The resize and
   box blur tests should assert the same pair of facts the Vulkan
   tests assert (G2): the result pixels match the CPU result, and
   `backend_used` equals `FC_DEVICE_D3D12` when the device probe
   succeeds. When the probe fails or the kernel returns
   `FC_ERR_UNSUPPORTED`, the tests should assert `backend_used`
   equals `FC_DEVICE_CPU` with identical pixels. Both branches need
   coverage, because silently always falling back looks exactly
   like a passing test if only pixels are checked.
3. Add one explicit probe test. Call
   `fc_gpu_d3d12_resize` on a host with no usable adapter and
   confirm it returns `FC_ERR_UNSUPPORTED` with `*out == NULL`,
   instead of crashing in a vtable call.
4. Run the Windows test binary under a leak check if the runner
   provides one. COM objects held by the dynamic loader do not show
   up as heap leaks, so also confirm with a debugger break or an
   intentional failure injection that releases run on the error
   paths. Failure injection matters because the success path is the
   easy one to get right.

Until step 2 runs green on a Windows runner, the Windows path in
`fc_d3d12.c` stays unverified. Say so in any status update.

## Risks

The main risk is the hand-written COM declarations. Vtable slot
order and GUID values came from the mingw-w64 headers, which match
the SDK layout, but nothing at build time checks this file against
the real headers. A wrong slot or a wrong GUID compiles fine and
fails or crashes at runtime on Windows. One wrong byte in a GUID
means `CreateDXGIFactory1` returns a factory for the wrong
interface, and the call at slot 12 then invokes whatever method
actually lives there.

The fix for that risk is to include the real headers when the SDK
is available. GitHub Windows runners install the Windows SDK, so
CI can compile a second variant of this file with `<d3d12.h>` and
`<dxgi1_6.h>` and let the compiler check every vtable call. If that
works, prefer it over the local typedefs and keep the typedefs only
for hosts with no SDK. Do not let the typedef version become the
only tested one.

Two smaller risks deserve a mention. First, the probe asks adapter
0 only. On a multi-GPU machine that adapter is usually the primary
hardware adapter, but nothing guarantees it, and a software adapter
at index 0 would make the probe pass for the wrong hardware. The
kernel context in step 2 of the next steps should enumerate until
`D3D12CreateDevice` succeeds instead of stopping at the first
adapter. Second, `D3D12CreateDevice` succeeding does not mean every
feature the kernels want exists. Feature level 11_0 is a floor,
not a promise about compute shader support on very old drivers.
Check `CheckFeatureSupport` for the exact levels the kernels need
before dispatching.

## Wave 6 update: real compute path, compile-checked only

Wave 6 replaced the probe in `src/gpu/fc_d3d12.c` with a real
D3D12 compute path on the `_WIN32` plus `FC_GPU_ENABLED` branch. The
earlier sections above describe the probe era. Where they say the
entries only probe and return `FC_ERR_UNSUPPORTED`, the wave 6 path
below now runs kernels. The stub branch (every non-Windows host, and
Windows without `FC_GPU_ENABLED`) is unchanged and still returns
`FC_ERR_UNSUPPORTED` with `*out` nulled.

Runtime status has not changed in one respect: this code has still
never run on Windows. What wave 6 adds is a compile check. The file
now includes the real SDK headers under `_WIN32` (`<windows.h>`,
`<dxgi1_6.h>`, `<d3d12.h>`, `<d3dcompiler.h>`, with `COBJMACROS` so
the C method macros exist) and cross-compiles clean with MinGW-w64
on the Linux host under `-std=c17 -Wall -Wextra -Wconversion`.
Every COM call goes through the header vtables, so slot order and
signatures are compiler-checked. Two spots skip the macros on
purpose: the `ID3DBlob` method macros do not exist in the MinGW C
headers, and the descriptor-heap handle getters return aggregates
that both header sets model with a hidden out-parameter slot, so
small helpers call those vtbl slots directly. The MSVC and Windows-runner steps
in the CI plan above still remain, and until they pass the Windows
path stays unverified at runtime.

Per call, the path builds everything from scratch: it loads
`dxgi.dll`, `d3d12.dll`, and `d3dcompiler_47.dll`, creates the
factory, picks the first non-software adapter that yields an 11_0
device, then creates a compute queue, allocator, command list, and
fence. It compiles the embedded HLSL with `D3DCompile` for `cs_5_0`,
serializes a root signature with three parameters (SRV descriptor
table for the source buffer, UAV descriptor table for the
destination buffer, and five 32-bit root constants), and creates the
compute pipeline state. The source pixels are staged row by row
into an UPLOAD-heap buffer, copied to a DEFAULT-heap buffer, and
dispatched with 8x8 thread groups over the destination size. The
result transitions to COPY_SOURCE, copies into a READBACK-heap
buffer, and the CPU waits on the fence before copying rows back
into a new `fc_image_t`. Every COM object is released in reverse
creation order on every path, and the DLL handles are freed after
the last release. One narrow exception: if a submission has been
executed but its fence wait did not complete, the library handles
stay loaded on purpose, because pending GPU work still holds COM
references into those DLLs.

Nothing at link time changes. The static `framecore` library does
not link `dxgi.lib`, `d3d12.lib`, or `d3dcompiler.lib`, so
`CreateDXGIFactory1`, `D3D12CreateDevice`,
`D3D12SerializeRootSignature`, and `D3DCompile` are all resolved
with `LoadLibraryW` and `GetProcAddress` at runtime. The function
pointers use header types: `PFN_D3D12_CREATE_DEVICE` and
`pD3DCompile` come from the headers, and the other two typedefs
spell the header prototypes with header types. The file defines
`INITGUID` before the SDK headers so this translation unit defines
the `IID_*` constants from the headers instead of leaving them as
externs for a GUID import library, and instead of hand-copying GUID
values. The per-call setup cost is real, since shader compilation
runs on every call. Caching the device, root signature, or pipeline
is future work and needs a thread-safety plan first.

Kernel coverage mirrors the Metal backend, with bicubic added:

- Resize, nearest: a clamped centre gather, matching the CPU
  nearest index.
- Resize, bilinear: the CPU triangle kernel with support widening
  on downscale, edge clamping, and weight renormalisation, written
  as the separable 2D product the Metal kernel uses. The GPU works
  in float where the CPU works in double, so results should sit
  inside the documented plus-or-minus 2 per-channel tolerance.
- Resize, bicubic: the same structure with the CPU Catmull-Rom
  weights (`a = -0.5`, base radius 2, support widening on
  downscale). Lanczos has no kernel and returns
  `FC_ERR_UNSUPPORTED`. Extreme downscales whose direct tap product
  exceeds 4096 also fall back, as they do in the Metal backend.
- Box blur: a direct `(2r+1)^2` neighbourhood sum per pixel with
  clamped edges and single final rounding, capped at radius 128 on
  the host side. Larger radii fall back to the CPU separable kernel.

Two input rules carry over from the Metal backend. The entry only
accepts RGBA32 input, because `fc_accel.c` passes the caller's image
through without converting, so any other format returns
`FC_ERR_UNSUPPORTED` and the CPU path handles it. And every D3D12,
DXGI, shader-compile, resource, fence, or mapping failure also
returns `FC_ERR_UNSUPPORTED` instead of `FC_ERR_INTERNAL`. That is
deliberate. `fc_accel.c` treats any non-UNSUPPORTED backend status
as a hard error with no CPU fallback, so a driver quirk or a kernel
bug would fail the whole operation. This backend is opportunistic
acceleration, so failures fall back. Argument validation that
matches the plain CPU APIs (NULL image, zero size, wrong stride,
unknown filter, radius over 1024) still returns
`FC_ERR_INVALID_ARG` before any D3D12 object exists.

Enumeration is unchanged by wave 6. `fc_device_enumerate` still
reports D3D12 as unavailable with `supports_compute == 0`, because
the platform probe lives in `fc_platform_backends.c` and flipping
it is a separate step. `fc_accel.c` already tries a present compute
backend even while that flag lags, and falls back on
`FC_ERR_UNSUPPORTED`, so the new kernels can be exercised by tests
that request `FC_DEVICE_D3D12` once a Windows runner exists.

## Wave 7 update: audit pass, three fixes

Wave 7 audited the wave 6 path for D3D12 correctness bugs. The
Windows runtime status is unchanged. This code has still never run
on Windows. Verification here is MinGW cross-compilation against
the real `<d3d12.h>`, plus the Linux stub build. Nothing in this
section should be read as runtime proof.

Three bugs were fixed in `src/gpu/fc_d3d12.c`.

1. Buffer layout was wrong. `fc_d3d12_create_buffer` set
   `Layout` to `D3D12_TEXTURE_LAYOUT_UNKNOWN`. The
   `D3D12_RESOURCE_DESC` documentation requires
   `D3D12_TEXTURE_LAYOUT_ROW_MAJOR` for buffers, and strict
   validation layers reject `UNKNOWN` for a buffer with
   `E_INVALIDARG`. That would have failed every
   `CreateCommittedResource` call on such a runtime and sent every
   operation to the CPU fallback. The field is now
   `D3D12_TEXTURE_LAYOUT_ROW_MAJOR`
   (`src/gpu/fc_d3d12.c:198`).
2. The fence wait could hang forever, and could mistake device
   removal for success. The old loop waited with `INFINITE`, and
   its exit test was `GetCompletedValue() < 1`.
   `GetCompletedValue` returns `UINT64_MAX` when the device has
   been removed, so that test exited the loop on a removed device
   and the code then mapped the readback buffer as if the copy had
   run. The wait is now bounded. The fence registers the event
   once, then waits in 100 ms slices against a 30 second deadline,
   re-reading `GetCompletedValue` after each slice
   (`src/gpu/fc_d3d12.c:855` to `src/gpu/fc_d3d12.c:897`, bounds at
   `src/gpu/fc_d3d12.c:456`). Expiry goes to the cleanup path with
   the status still `FC_ERR_UNSUPPORTED`, so the CPU fallback runs
   the operation. Two checks guard the success path. A completed
   value of `UINT64_MAX` is rejected as the device-removed
   sentinel, and `GetDeviceRemovedReason` must return `S_OK`
   before the readback buffer is mapped
   (`src/gpu/fc_d3d12.c:895`). The fence itself was fine. It is
   created per call at value 0 and signalled once with value 1,
   which matches the per-call lifetime.
   `GetTickCount64` is not declared at the MinGW default target
   version, so the deadline uses DWORD tick subtraction, which
   stays correct across the 49 day wrap for a 30 second interval.
3. The dispatch group count could overflow. The old form
   `(dim + 7) / 8` wraps for a dimension near `UINT32_MAX` and
   would dispatch too few groups, leaving output pixels unwritten
   while still returning `FC_OK`. Public images cannot hit this,
   since `fc_image_create` caps dimensions at 16384, but the form
   was wrong on its own terms. It is now `(dim - 1) / 8 + 1`,
   which cannot overflow for a nonzero dimension
   (`src/gpu/fc_d3d12.c:825`).

The rest of the audit found the wave 6 code already correct. No
change was needed in these areas.

Descriptors. The heap is a single `CBV_SRV_UAV` heap with two
descriptors. Slot 0 holds the SRV and slot 1 holds the UAV. The
increment is not assumed anywhere. It comes from
`GetDescriptorHandleIncrementSize` for
`D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV` at
`src/gpu/fc_d3d12.c:753`, a zero increment is rejected, the CPU
UAV handle is the heap start plus one increment at
`src/gpu/fc_d3d12.c:759`, and the GPU table handle for root
parameter 1 is the heap start plus the same increment at
`src/gpu/fc_d3d12.c:820`. One increment serves both slots because
both views live in the same heap type, and both root tables point
at their own slot with `OffsetInDescriptorsFromTableStart` 0.

Barriers. Every transition in the command list matches the state
the resource is actually in. The upload buffer stays in
`GENERIC_READ`, which is the only legal state for an upload heap
resource and includes `COPY_SOURCE`. The source buffer is created
in `COPY_DEST`, receives the upload copy, then transitions to
`NON_PIXEL_SHADER_RESOURCE` before dispatch reads it as an SRV
(`src/gpu/fc_d3d12.c:799`). The destination buffer is created in
`COMMON` with `ALLOW_UNORDERED_ACCESS`, transitions to
`UNORDERED_ACCESS` before dispatch writes it
(`src/gpu/fc_d3d12.c:807`), and transitions from
`UNORDERED_ACCESS` to `COPY_SOURCE` after dispatch and before the
readback copy (`src/gpu/fc_d3d12.c:838`). That last transition out
of the UAV state carries the sync the copy needs. A separate
`D3D12_RESOURCE_BARRIER_TYPE_UAV` barrier would only be needed to
order two accesses that both stay in the UAV state, which this
path never does. The readback buffer is created in `COPY_DEST`,
the only legal initial state for a readback heap resource, and
the CPU maps it only after the fence completes.

Root constants. The C struct and both HLSL `cbuffer Params`
blocks carry the same five `uint32` fields in the same order
(`src_w`, `src_h`, `dst_w`, `dst_h`, `mode`), at byte offsets 0,
4, 8, 12, and 16, with no padding. The root signature asks for
five 32-bit values at `src/gpu/fc_d3d12.c:649` and the call passes
the struct pointer with count 5 and offset 0 at
`src/gpu/fc_d3d12.c:823`. A `_Static_assert` now locks the C side
to 20 bytes at build time (`src/gpu/fc_d3d12.c:461`), so a future
field edit that breaks the packing fails compilation instead of
silently corrupting parameters on the GPU.

HLSL. Both kernels use `[numthreads(8, 8, 1)]` and guard on the
thread ID before touching memory. Resize guards against
`dst_w` and `dst_h`, which is the right bound because it writes
the destination and reads the source through clamped indices.
Box blur guards against `src_w` and `src_h`, and its destination
has the same size as its source, so the bound is right there too.
Pixels travel as `StructuredBuffer<uint>` at `t0` and
`RWStructuredBuffer<uint>` at `u0`, and the SRV and UAV buffer
views use a 4 byte structure stride to match. No texture view is
involved, so there is no format packing question. The root
signature ranges bind `t0` and `u0` at register space 0, which
matches the HLSL declarations. The `uint2` dispatch thread ID
covers x and y, and the dispatch z count is 1, so nothing is lost
by leaving z out of the declaration.

Error mapping is unchanged. Every D3D12, DXGI, `D3DCompile`,
resource, barrier, fence, timeout, device-removed, and mapping
failure returns `FC_ERR_UNSUPPORTED`, and argument validation
that matches the plain CPU APIs still returns
`FC_ERR_INVALID_ARG` before any D3D12 object exists. The new
fence timeout and device-removed checks follow the same rule.
That keeps this backend opportunistic. `fc_accel.c` falls back to
the CPU path on `FC_ERR_UNSUPPORTED` and treats any other backend
status as a hard error, so mapping a driver failure to
`FC_ERR_INTERNAL` would turn a recoverable fallback into a failed
operation.

Verification for wave 7 ran under the lock file used for all
wave builds, with a single translation unit at a time.

- MinGW-w64 with the real `<d3d12.h>`, `-std=c17 -Wall -Wextra
  -Wconversion -Werror -DFC_GPU_ENABLED`, compiles clean. This is
  the check that covers the `_WIN32` branch on this host.
- Linux gcc compiles the stub branch clean both with and without
  `-DFC_GPU_ENABLED`, under the same warning flags.
- clang-tidy on the Linux host configuration exits clean with no
  warnings in this file. That run parses the stub branch only,
  because `_WIN32` is undefined here. Tidy coverage of the Windows
  branch is not available on this host, so the MinGW compile above
  is the proof for that branch, and it covers the new code.

Remaining unverified risks. Runtime behavior on Windows is still
unproven. The HLSL has never been compiled by `D3DCompile` on a
Windows machine, so a shader error would only appear there as an
`FC_ERR_UNSUPPORTED` fallback. The D3D12 debug layer has never
validated a command list from this file. MSVC has never compiled
it. The 30 second fence bound is a judgement call. A legitimate
job that runs past it now falls back to the CPU path, and its
submission follows the existing rule for incomplete fence waits,
where the DLL handles stay loaded because pending GPU work may
hold references into them. Per-call setup cost is unchanged.
Caching the device, queue, root signature, and pipeline still
needs a thread-safety plan before anyone does it.
