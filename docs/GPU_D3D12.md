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
