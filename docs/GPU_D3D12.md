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

## Wave 9 update: descriptor re-audit, process-lifetime cache

Wave 9 re-audited the descriptor and root signature wiring, added
the process-lifetime cache the wave 7 section deferred, and
re-checked both HLSL kernels against the CPU reference math.
Runtime status is unchanged. This code has still never run on
Windows. Verification here is the MinGW cross-compile against the
real `<d3d12.h>`, the Linux stub builds, and an ASan stub harness.
Nothing below is runtime proof.

Descriptors needed no fix. The heap holds exactly two descriptors,
not three (`src/gpu/fc_d3d12.c:933`): slot 0 is the SRV and slot 1
is the UAV. The third root parameter is not a heap descriptor at
all, it is five root constants. The increment is fetched once from
`GetDescriptorHandleIncrementSize` for the `CBV_SRV_UAV` heap type
(`src/gpu/fc_d3d12.c:961`), a zero increment aborts the call, the
CPU UAV handle is the heap start plus one increment
(`src/gpu/fc_d3d12.c:967`), and the GPU handle for root parameter 1
is the heap start plus the same increment
(`src/gpu/fc_d3d12.c:1028` to `src/gpu/fc_d3d12.c:1030`). One
increment serves both slots because both views live in the same
heap type. The root signature ranges bind `t0` (SRV) and `u0`
(UAV) at register space 0 with `OffsetInDescriptorsFromTableStart`
0, and the constants bind `b0` with a count of
`FC_D3D12_PARAM_COUNT`, which now has a single definition
(`src/gpu/fc_d3d12.c:119`) used by the root signature builder
(`src/gpu/fc_d3d12.c:358`), the constants upload, and the
`_Static_assert` on `fc_d3d12_params_t`. That matches both HLSL
`cbuffer Params` blocks and the `t0`/`u0` declarations. The SRV
and UAV view element counts are the source and destination pixel
counts with a 4 byte structure stride, matching
`StructuredBuffer<uint>` and `RWStructuredBuffer<uint>`.

The cache is the other change. Per call, the wave 6 path loaded
three DLLs, created a factory, device, queue, fence, root
signature, and pipeline, and ran `D3DCompile` twice over. Device
creation plus runtime shader compilation costs tens to hundreds
of milliseconds on Windows, so at that price the `fc_accel` path
was never usable in practice. The DLL handles, factory, adapter,
device, queue, fence, and root signature now build once behind an
SRW lock (`fc_d3d12_cache_fill_locked`,
`src/gpu/fc_d3d12.c:485`) and are never released. Process exit
reclaims them, which removes every release-ordering question for
objects that concurrent calls share. Each pipeline state builds
at most once per kernel per process under the same lock
(`fc_d3d12_cache_pipeline`, `src/gpu/fc_d3d12.c:576`), and a
pipeline build failure latches per kernel so one bad kernel never
blocks the other. A failed cache build also latches: a missing
DLL, adapter, or feature level does not heal mid-process, so one
failed attempt per process beats a device-create attempt on every
call. Whatever a failed build created stays in the cache struct
unused until process exit. The root signature and pipeline
creation moved into two small helpers
(`src/gpu/fc_d3d12.c:311` and `src/gpu/fc_d3d12.c:391`) so the
fill path and the lazy pipeline path share one implementation.

Thread safety rests on three facts. Device creation methods,
command queue `ExecuteCommandLists` and `Signal`, fence
accessors, and pipeline state use are thread-safe in D3D12.
Cache fields are immutable once the cache is ready, so a caller
copies a snapshot under the lock (`fc_d3d12_cache_get`,
`src/gpu/fc_d3d12.c:552`) and uses it after releasing the lock.
The borrowed pipeline pointer is safe on the same terms. What
cannot be shared stays per call: the command allocator and list
(a second submission cannot reset an allocator the GPU is still
reading), the event, the committed buffers, and the descriptor
heap. Submission takes a second SRW lock
(`fc_d3d12_submit_lock`) so the fence counter increment, the
execute, and the signal happen in one order on the shared queue:
two threads racing there could otherwise signal a lower fence
value after a higher one. The counter is a static
`volatile LONG64` bumped with `InterlockedIncrement64`
(`src/gpu/fc_d3d12.c:1063`), starting from the fence's initial
value of 0, so the first signalled value is 1 and values only
grow.

The fence wait keeps the wave 7 bound: 30 seconds in 100 ms
slices against the shared fence, waiting for this call's own
value (`completed < fence_value`,
`src/gpu/fc_d3d12.c:1085`). A completed value of `UINT64_MAX`
stays rejected as the device-removed sentinel, and
`GetDeviceRemovedReason` still gates the readback map. The
timeout leak rule widens with the cache. If a submission ran but
its wait never completed, the per-call allocator, list, buffers,
heap, and event are leaked on purpose because pending GPU work
may still reference them (`src/gpu/fc_d3d12.c:1143`). Cached
objects need no such rule because they are never released at
all. A removed device poisons the cache for the rest of the
process: later calls fail at resource creation or at the fence
and fall back to CPU with correct results, which is the accepted
behaviour for an opportunistic backend.

One build detail belongs with the cache. The SRW lock APIs need
`_WIN32_WINNT` at 0x0600 or above, and MinGW headers reached
through the framecore headers default it to 0x0502, which hides
the declarations. The file now defines `_WIN32_WINNT` to 0x0601
before its first include, guarded to Windows targets and to
callers that did not set it themselves
(`src/gpu/fc_d3d12.c:5`). Raising the floor only adds
declarations; the DWORD tick deadline from wave 7 is unchanged.

The HLSL spot-check against `src/simd/fc_k_resize.h` found no
drift. The bicubic branches are byte-for-byte the CPU formulas
with `a = -0.5` (`((a + 2) * ax - (a + 3)) * ax * ax + 1` below 1,
`a * (((ax - 5) * ax + 8) * ax - 4)` below 2), and bilinear is the
same `1 - ax` triangle. Centre, support widening
(`max(scale, 1)`), radius (`base * support`, base 1 or 2), tap
range (`ceil`/`floor` of centre plus or minus radius), weight
argument (`(s - centre) / support`), and edge clamping all match.
Renormalisation matches too, with one honest caveat. The CPU
renormalises per axis; the kernel renormalises the 2D product
`wx * wy` by its sum. The two are algebraically equal because
the double sum factorises, `(sum of wx) * (sum of wy)`, and both
sides count clamped duplicate taps per raw tap rather than
merging them first. The caveat is the near-zero fallback: the
CPU falls back per axis when one axis weight sum is ~0, the
kernel falls back to the nearest pixel only when the 2D sum is
~0. That case needs a weight sum of almost exactly zero, and
any difference lands inside the documented plus-or-minus 2
per-channel tolerance, as does float versus double. Nearest is
the same clamped `floor(centre + 0.5)`. Box blur stays the
direct `(2r + 1)^2` sum per pixel at radius capped at 128, with
8x8 thread groups and per-thread global loads. No shared-memory
tiling is a performance choice, not a correctness one. At radius
128 the channel sums peak at 255 * 66049, well inside `uint32`,
and the single final rounding can differ from the CPU separable
kernel by at most 1 LSB per channel.

Verification for wave 9 ran under the lock file used for all
wave builds, one translation unit at a time.

- MinGW-w64 with the real `<d3d12.h>`, `-std=c17 -Wall -Wextra
  -Wpedantic -Wshadow -Wformat=2 -Wconversion -Wsign-conversion
  -Werror -DFC_GPU_ENABLED`, compiles clean. This covers the
  `_WIN32` branch, cache included.
- Linux gcc and clang compile the stub branch clean with and
  without `-DFC_GPU_ENABLED`, under the same warning flags.
- An ASan and UBSan stub harness calling both entries on a zeroed
  image returns `FC_ERR_UNSUPPORTED` with `*out` nulled, exit
  code 0, no leaks reported.
- clang-tidy on the Linux stub configuration reports no warnings
  in this file. It parses the stub branch only, so the MinGW
  compile above remains the proof for the Windows branch.

Still unverified, and now with a cache to exercise: build under
MSVC with `/W4 /permissive-` and `/WX`; run both kernels on a
Windows machine so `D3DCompile`, pipeline creation, and dispatch
execute for real; hammer `fc_accel` from several threads at once
so concurrent calls race the cache lock, the pipeline build, and
the submission lock; validate a recorded command list under the
D3D12 debug layer; and inject a device removal plus a fence
timeout to confirm the fallback and the leak-on-timeout path
behave as written. Until those run green, the Windows path stays
compile-checked only.

## Wave 10 update: final completeness pass

Wave 10 is the last planned pass over `src/gpu/fc_d3d12.c` before
Windows runtime validation. It re-audited the descriptor heap, the
root signature, and the upload and copy stages, and made two code
changes: an optimisation level for `D3DCompile` and a
device-removed gate before the upload `Map`. Runtime status is
unchanged. This code has still never run on Windows. Verification
is compile-only, under the wave lock file, one translation unit at
a time. Nothing here is runtime proof.

Descriptor heap sizing checks out, no change beyond a comment.
The heap is created per call against the cached device
(`src/gpu/fc_d3d12.c:973`) with exactly two descriptors
(`NumDescriptors = 2`, `src/gpu/fc_d3d12.c:970`): slot 0 is the SRV
(root parameter 0) and slot 1 is the UAV (root parameter 1), one
descriptor each, matching the two root signature ranges
(`src/gpu/fc_d3d12.c:344` and `src/gpu/fc_d3d12.c:351`). Root
parameter 2 is five 32-bit constants, which travel in the command
stream and never occupy a heap slot, so the count is 2 and not 3.
The increment still comes from `GetDescriptorHandleIncrementSize`
with a zero increment rejected, and the same increment addresses
both slots on the CPU side when the views are created and on the
GPU side when the tables are bound. A comment at the heap
description now states this arithmetic where the literal `2u`
sits, so the next reader does not have to re-derive it.

Release ordering against the cached device also checks out. The
heap stays per call even though the device is cached, because two
concurrent calls each need their own shader-visible heap. It is
released in the `done:` cleanup only when `submitted` is clear
(`src/gpu/fc_d3d12.c:1186`), and `submitted` is set at execute
time (`src/gpu/fc_d3d12.c:1109`) and cleared only after the fence
wait completes and the device-removed checks pass
(`src/gpu/fc_d3d12.c:1160`). So on the success path the fence wait
finishes before any per-call object, heap included, is released.
On the timeout path the wait expires with `submitted` still set
and the cleanup deliberately leaks the per-call allocator, list,
buffers, heap, and event rather than freeing objects the pending
GPU work may still reference. That is the documented wave 9 rule
and it is unchanged. The same conservative leak covers a failed
`Signal` after execute, a failed `SetEventOnCompletion`, wait
errors, and the device-removed sentinel exit, all of which reach
`done:` with `submitted` still set. Failures before submission
(upload `Map`, list `Reset` or `Close`) reach `done:` with
`submitted` clear and release normally, which is safe because no
executed list references the heap yet.

Root signature ordering checks out, no change needed. The builder
fills `root_params[0]` as the SRV descriptor table
(`src/gpu/fc_d3d12.c:356`), `root_params[1]` as the UAV descriptor
table (`src/gpu/fc_d3d12.c:362`), and `root_params[2]` as the
32-bit constants (`src/gpu/fc_d3d12.c:368`), serializes that order
with `D3D12SerializeRootSignature` at version 1.0, and creates the
root signature from the blob on node 0. The ranges bind register 0
in space 0 for both tables and the constants bind register 0
(b0) with count `FC_D3D12_PARAM_COUNT`. The command list binds in
the same order: `SetComputeRootDescriptorTable(0, ...)` for the
SRV slot, `(1, ...)` for the UAV slot at heap start plus one
increment, and `SetComputeRoot32BitConstants(2, ...)`
(`src/gpu/fc_d3d12.c:1072` to `src/gpu/fc_d3d12.c:1076`). Both HLSL
sources declare `register(b0)`, `register(t0)`, and `register(u0)`
to match (resize at `src/gpu/fc_d3d12.c:654`,
`src/gpu/fc_d3d12.c:661`, and `src/gpu/fc_d3d12.c:662`; box blur at
`src/gpu/fc_d3d12.c:739`, `src/gpu/fc_d3d12.c:746`, and
`src/gpu/fc_d3d12.c:747`). Parameter order, register binding, and
bind order agree.

HLSL compile flags changed. `fc_d3d12_compile_shader` passed
flags `0` before, which is the compiler default optimisation
level 1. It now passes `FC_D3D12_COMPILE_FLAGS`
(`src/gpu/fc_d3d12.c:307`), defined as
`D3DCOMPILE_OPTIMIZATION_LEVEL3` when the header provides it
(`src/gpu/fc_d3d12.c:130`, 0x8000 in both the SDK and MinGW
headers) and as `0` otherwise (`src/gpu/fc_d3d12.c:132`), so a
header without the macro still builds. Level 3 costs more at
compile time and less at dispatch time. This backend compiles
each kernel at most once per process because the pipeline states
are cached, so that cost is paid once and the faster shader is
reused on every later call. No debug flag is set. This path only
ships optimised pipelines for opportunistic CPU fallback, and
debug info would need a symbol path to be useful. The effect
flags argument stays `0`.

Device removal during upload and copy now has an explicit gate.
Before wave 10 the only `GetDeviceRemovedReason` check sat after
the fence wait. The upload path relied on the `Map` HRESULT alone:
correct, because a removed device fails `Map` and the code checks
it, but a cached device that died between buffer creation and the
`Map` would still be caught only there. A small helper,
`fc_d3d12_device_removed` (`src/gpu/fc_d3d12.c:837`), wraps the
check, and it now runs at two points: before the upload `Map`,
where nothing is submitted yet so the cleanup path releases
per-call objects safely (`src/gpu/fc_d3d12.c:1018`), and after
the bounded fence wait before the readback `Map`
(`src/gpu/fc_d3d12.c:1156`), replacing the inline call. The audit
behind it, stage by stage:

- Every creation call is checked and a failure returns
  `FC_ERR_UNSUPPORTED` through the unchanged status initialiser:
  factory and adapter and device in the cache build, queue, fence,
  root signature, both pipelines, per-call allocator and list,
  all four buffers, the descriptor heap, and the descriptor
  increment (zero rejected).
- Both `Map` calls are checked, upload (`src/gpu/fc_d3d12.c:1021`)
  and readback (`src/gpu/fc_d3d12.c:1165`), and a NULL mapping is
  rejected alongside a failed HRESULT. A device removed between
  the post-fence check and the readback `Map` still fails here.
- `Reset`, `Close`, `Signal`, `SetEventOnCompletion`, and every
  `WaitForSingleObject` result are checked. `Signal` runs after
  execute, so its failure deliberately takes the leak path.
- The recording calls have no HRESULT to check: `CopyBufferRegion`
  (upload copy and readback copy), the resource barriers, the root
  binds, `SetDescriptorHeaps`, `SetPipelineState`, and `Dispatch`
  all return `void`. Removal during recorded work surfaces at
  `Signal` or at the bounded fence wait, where a completed value
  of `UINT64_MAX` is rejected as the device-removed sentinel on
  top of the helper check. The view creation calls are also void;
  they run on buffers that were just created successfully and
  before the new pre-`Map` gate, so a removal landing there is
  caught at the gate or at the `Map` HRESULT instead of reaching
  submission on a dead device.

Error mapping is unchanged. Every failure above returns
`FC_ERR_UNSUPPORTED` so `fc_accel` falls back to the CPU path,
and argument validation still returns `FC_ERR_INVALID_ARG` before
any D3D12 object exists. A device removed mid-process poisons the
latched cache: later calls now fail fast at the pre-`Map` gate (or
earlier, at buffer creation) and fall back with correct results.
That is the accepted behaviour for an opportunistic backend.

Verification for wave 10 ran under the lock file used for all
wave builds, compile-only, no execution.

- MinGW-w64 gcc with the real `<d3d12.h>`, `-std=c17 -Wall -Wextra
  -Wpedantic -Wshadow -Wformat=2 -Wconversion -Wsign-conversion
  -Werror -DFC_GPU_ENABLED`, compiles clean. This covers the
  `_WIN32` branch, new gate and compile flags included.
- Linux gcc and clang compile the stub branch clean with and
  without `-DFC_GPU_ENABLED`, under the same warning flags.
- clang-tidy on the Linux stub configuration exits 0 with no
  warnings in this file (all generated warnings are in system
  headers and suppressed). It parses the stub branch only, so the
  MinGW compile above remains the proof for the Windows branch;
  no tidy configuration for the MinGW target exists on this host.
- clang-format reports only pre-existing violations on lines this
  pass did not touch. Nothing was reformatted.

Remaining Windows runtime steps, in order. Nothing below has run
yet, and the backend stays compile-checked only until they pass:

1. Build under MSVC with `/W4 /permissive-` and `/WX` when
   `FC_WERROR` is on. MinGW acceptance does not prove MSVC
   acceptance.
2. Run both kernels on real Windows hardware (or a D3D12-capable
   software adapter) so `D3DCompile` at optimisation level 3,
   pipeline creation, dispatch, and readback execute for real.
   Assert pixels match the CPU result within the documented
   plus-or-minus 2 tolerance and that `backend_used` reports
   `FC_DEVICE_D3D12` when the device probe succeeds, so a silent
   permanent fallback cannot masquerade as a pass.
3. Validate a recorded command list under the D3D12 debug layer
   with GPU validation on. This is the check that would catch a
   wrong barrier state, a bad descriptor table bind, or a root
   signature mismatch that a successful dispatch hides.
4. Hammer `fc_accel` resize and box blur from several threads at
   once, so concurrent calls race the cache lock, the one-time
   pipeline builds, the submission lock, and the shared fence
   counter, and confirm results stay correct with no device
   removal or leaked per-call object on the success path.
5. Inject a device removal (forced adapter reset) and a fence
   timeout, and confirm the fallback returns correct CPU results,
   the pre-`Map` gate and sentinel checks fire, and the
   leak-on-timeout path behaves as written without crashing on
   the next call.

## Wave 11 update: Wine runtime attempt, Map/Unmap ranges

Wave 11 tried to run the kernels under Wine on this Linux host and
audited four areas of `src/gpu/fc_d3d12.c`. One code change came out
of the audit: the two `Unmap` calls now pass explicit
`D3D12_RANGE` values instead of `NULL`. The Wine attempt got the
code as far as shader compilation and stopped there, for a reason
inside Wine 6.0.3 rather than in this file. Runtime status is
therefore still compile-checked only, with one new caveat. The
fallback path did run under Wine and returned
`FC_ERR_UNSUPPORTED` cleanly on both entries, with no crash.

### Wine attempt, step by step

No Wine was installed (`which wine wine64` found nothing).
`apt-cache policy wine64` offered `6.0.3~repack-1` from Ubuntu
jammy universe. Three packages downloaded cleanly into `/tmp`
(84.2 MB fetched in 11 seconds): `wine64`, `libwine`, and
`libvkd3d1`. The fourth package this wave tried first,
`libvkd3d-shader1`, has no candidate in jammy (`apt-get download`
reported `Can't select candidate version from package
libvkd3d-shader1 as it has no candidate`). The jammy `libvkd3d1`
package (1.1-5) ships only `libvkd3d.so.1`, with no separate shader
library. All three debs extracted with `dpkg-deb -x` into
`/tmp/wine-root`. No package was installed on the system. The
`wine64` loader itself needs only libc (`ldd` shows nothing else),
and it found its libraries through `LD_LIBRARY_PATH` and
`WINEDLLPATH` pointed at the extracted tree.

Two packaging problems needed workarounds in the extracted copy.
The Debian `wineserver` shell script hardcodes
`/usr/lib/wine/wineserver64`, which does not exist here, and
`sudo` needs a password on this host. The extracted copy of that
script in `/tmp/wine-root` now execs the extracted
`wineserver64` instead. Wine also refused a prefix directly under
`/tmp` (`wine: '/tmp' is not owned by you, refusing to create a
configuration directory there`), so the prefix lives at
`/tmp/opencode/wineprefix`. With those two fixes,
`wineboot --init` succeeded headless (`WINEDEBUG=-all`, no
`DISPLAY`). The new prefix has `d3d12.dll`, `dxgi.dll`,
`d3dcompiler_47.dll`, `vulkan-1.dll`, and `winevulkan.dll` in
`drive_c/windows/system32`. A lavapipe Vulkan ICD is present on
this host (`/usr/share/vulkan/icd.d/lvp_icd.x86_64.json`), so the
Vulkan side had a device to offer in principle.

The test program was a standalone mingw harness in `/tmp`, not
part of the repo. It links `src/gpu/fc_d3d12.c` with local stubs
for `fc_image_create`, `fc_image_destroy`, `fc_image_clone`, and
`fc_image_validate_dimensions`, builds a 31x17 RGBA32 pattern,
calls `fc_gpu_d3d12_resize` to 13x9 bilinear and
`fc_gpu_d3d12_box_blur` at radius 2, and compares both against
scalar CPU references written in the harness. It was built static
with mingw-gcc so the Wine prefix needs no mingw runtime DLLs.

The first run, headless, failed before any kernel work. DXGI
factory creation failed inside Wine:

```
err:d3d:wined3d_adapter_init Failed to initialise output, hr 0x80070057.
warn:dxgi:dxgi_factory_create Failed to initialize factory, hr 0x887a0004.
HARNESS resize 31x17->13x9 bilinear status=-6 out=0000000000000000
```

Wine 6.0.3 wants a display device for its adapter/output init
even when nothing draws. Retrying under Xvfb (`xvfb-run`, screen
1280x1024x24) got further. Factory, adapter, D3D12 device, queue,
fence, and root signature creation all succeeded far enough that
execution reached shader compilation, which is where it stopped:

```
fixme:vkd3d_serialize_root_signature: Ignoring error blob 0x31f7c0.
fixme:d3dcompiler:compile_shader Compilation target "cs_5_0" not yet supported
HARNESS resize 31x17->13x9 bilinear status=-6 out=0000000000000000
fixme:d3dcompiler:compile_shader Compilation target "cs_5_0" not yet supported
HARNESS box_blur r=2 status=-6 out=0000000000000000
HARNESS done rc=3 resize_maxdiff=-1 blur_maxdiff=-1
```

That line is the blocker. Wine 6.0.3's bundled
`d3dcompiler_47.dll` does not support compute shader compilation
at all. A harness-only probe confirmed the scope: a copy of
`fc_d3d12.c` in `/tmp` with the compile target changed to
`cs_4_0` (the shipped file was not changed) failed the same way,
with `Compilation target "cs_4_0" not yet supported`. Since
`cs_5_0` is the correct target for real D3D12, and `cs_4_0` in
the shipped code would be a downgrade for Windows, the target in
`fc_d3d12_compile_shader` stays as it is
(`src/gpu/fc_d3d12.c:310`). No pixel comparison was possible, so
the success criterion for this attempt (a GPU result within the
plus-or-minus 2 tolerance of the CPU reference) is not met. The
result is a clean `FC_ERR_UNSUPPORTED` fallback on both entries,
which is the designed behaviour when shader compilation fails.

One secondary Wine problem sits behind the first. The debug log
also carries `fixme:d3d12:d3d12_get_vk_physical_device Could not
find Vulkan physical device for DXGI adapter.` Device creation
through root signature creation still returned success enough to
reach the compile step, but pipeline creation was never reached,
so whether vkd3d 1.1 would then find lavapipe through that
adapter is unproven. A Wine build whose DXGI adapter maps to a
Vulkan physical device, plus a `d3dcompiler` with `cs_5_0`
support, is what a retest needs. Both are present in current Wine
releases in some form, but jammy only offers 6.0.3, and fetching
a newer WineHQ build was out of scope for the timebox here.

### Audit results for the four areas

Descriptor heap lifetime checks out, no behaviour change. The
heap is created per call against the cached device with exactly
two descriptors (`src/gpu/fc_d3d12.c:984`), and it is released in
the `done:` cleanup only when `submitted` is clear. On the
success path `submitted` clears at `src/gpu/fc_d3d12.c:1182`,
after the fence wait, so the heap outlives the GPU work that
references it. On the timeout path it leaks deliberately, as
documented since wave 9. Caching one heap for the process does
not work for concurrent calls, since each call needs its own
shader-visible heap and its own SRV/UAV views at its own sizes. A
shared heap would need a lock held from view creation until the
fence wait, which would serialise the whole submission. A comment
at the heap description now states this reasoning where the
literal `2u` and the per-call creation sit.

Root signature serialisation checks out, no behaviour change.
`D3D12SerializeRootSignature` runs at version 1.0
(`src/gpu/fc_d3d12.c:390`), its HRESULT is checked, the error
blob is released on every path (`src/gpu/fc_d3d12.c:392`), and
the root blob is released both on the failure path
(`src/gpu/fc_d3d12.c:396`) and after `CreateRootSignature`
(`src/gpu/fc_d3d12.c:403`). The ranges use
`D3D12_DESCRIPTOR_RANGE`, the version 1.0 struct. That struct has
no `Flags` member in either the mingw-w64 header or the SDK
header checked here. `Flags` exists only on
`D3D12_DESCRIPTOR_RANGE1`, which belongs to the 1.1 form. The
builders already `memset` each range to zero and then set every
field, so nothing is left to chance. A comment now says why the
v1 struct is the right one, since the missing `Flags` field
looks like an omission until you check which struct version
1.0 takes. The Wine run also exercised this code for real:
`vkd3d_serialize_root_signature` logged only a `fixme` about
ignoring the error blob, and execution continued to the compile
step, so serialisation and creation succeeded under Wine.

The compile entry point and target check out, no behaviour
change. `fc_d3d12_compile_shader` compiles with entry `main` and
target `cs_5_0` (`src/gpu/fc_d3d12.c:310`). Both HLSL sources
declare exactly one compute entry, `void main(...)`, and both
use SM5 constructs (`StructuredBuffer`, `RWStructuredBuffer`,
`[numthreads(8, 8, 1)]`), so `cs_5_0` is the lowest target both
accept and `main` matches both. The helper comment now states
that, since the string literals in the call are the only place
tying the HLSL to the compile request.

The Map/Unmap ranges were the one real fix. Both `Map` calls pass
a `NULL` read range, which means the whole resource. That stays:
it matches the samples, and for the upload heap the read range
does not narrow what the CPU can see. The `Unmap` calls passed
`NULL` too, which claims the whole resource in both cases. For
the upload buffer that claim happens to be true, since the packed
rows cover all of `[0, src_bytes)`. For the readback buffer it is
false, since the CPU only reads from that mapping. The upload
`Unmap` now passes an explicit range `[0, src_bytes)`
(`src/gpu/fc_d3d12.c:1049`), and the readback `Unmap` passes the
empty range `[0, 0)` (`src/gpu/fc_d3d12.c:1200`). Both forms are
valid `D3D12_RANGE` values, and each states exactly what the CPU
did. Nothing else about the staging changed.

Verification for wave 11 ran under the lock file used for all
wave builds, one compile at a time, plus the Wine runs above.

- MinGW-w64 gcc with the real `<d3d12.h>`, `-std=c17 -Wall -Wextra
  -Wpedantic -Wshadow -Wformat=2 -Wconversion -Wsign-conversion
  -Werror -DFC_GPU_ENABLED`, compiles clean. This covers the
  `_WIN32` branch with the new ranges.
- Linux gcc compiles the stub branch clean with and without
  `-DFC_GPU_ENABLED`, and Linux clang compiles it clean with
  `-DFC_GPU_ENABLED`, under the same warning flags.
- The mingw harness linked `fc_d3d12.c` with its local stubs and
  ran under the extracted Wine 6.0.3, both headless and under
  Xvfb. Both entries returned `FC_ERR_UNSUPPORTED` and nulled
  `*out`, exit code 3 from the harness, no crash. No GPU pixels
  were produced, so no tolerance comparison was possible.

Remaining Windows steps, in order. The wave 10 list still stands.
This wave adds one cheaper precursor worth trying first on a
Linux host with a newer Wine:

1. Retest under a current Wine build (one whose `d3dcompiler_47`
   accepts `cs_5_0` and whose DXGI adapter maps to a Vulkan
   physical device), under Xvfb or a real display. Confirm the
   harness reaches dispatch and that resize and box blur pixels
   match the CPU references within the plus-or-minus 2 tolerance.
   If it still stops at shader compilation, precompiling the
   HLSL to DXIL with `dxc` and loading the blob is the fallback
   route, for Wine and possibly for Windows too.
2. Then the wave 10 steps on real Windows: MSVC `/W4 /permissive-`
   with `/WX`, both kernels on hardware or a D3D12-capable
   software adapter with a `backend_used` assertion so a silent
   fallback cannot pass as success, debug-layer validation,
   the multithreaded hammer test, and device-removal plus
   fence-timeout injection.
