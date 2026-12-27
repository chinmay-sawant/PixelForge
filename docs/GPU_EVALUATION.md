# GPU evaluation

## Device interface and detection

FrameCore exposes one device interface, `include/framecore/fc_device.h`,
implemented in `src/gpu/fc_device.c`:

- `fc_device_enumerate(out, max, count)` always reports a total of 8
  backends (the values of `fc_device_backend_t`, in enum order, CPU
  first), writes `min(total, max)` entries, and always stores the total
  in `*count`. `count == NULL`, or `out == NULL` with `max > 0`, is
  `FC_ERR_INVALID_ARG`; `out == NULL` with `max == 0` is a valid
  count-only query.
- `fc_device_backend_name(backend)` returns short stable names:
  `cpu`, `vulkan`, `metal`, `d3d12`, `vaapi`, `d3d11va`, `videotoolbox`,
  `mediacodec`, and `unknown` for anything else.
- `fc_device_best_video_decode_backend()` returns the first available,
  implemented hardware decode backend in the preference order
  VideoToolbox, MediaCodec, D3D11VA, VA-API, falling back to
  `FC_DEVICE_CPU`.

`available` means a probe found the driver/device on this host.
`supports_compute`, `supports_video_decode`, and
`supports_video_encode` mean something stronger: FrameCore can do that
work through the backend today (probe-present **and** implemented in
FrameCore). The CPU entry is always available and claims all three,
because scalar/SIMD compute and the software codecs exist. Every
accelerated backend currently claims none of the three, even if its
probe finds hardware, because no accelerated kernels or hardware codec
paths are implemented yet. That is deliberate: enumeration must never
advertise a capability FrameCore cannot use. When an accelerated path
lands, its flags flip to `available && implemented` for the operations
it actually covers, and `fc_device_best_video_decode_backend()` picks
it up unchanged.

### Probe contract

`src/gpu/fc_device_internal.h` declares the probes that
`fc_device.c` calls; the Vulkan probe and the platform probes are
implemented separately (see the sections appended below):

```c
typedef struct { int present; char name[64]; } fc_gpu_probe_result_t;
void fc_gpu_probe_vulkan(fc_gpu_probe_result_t *out);
void fc_gpu_probe_platform(fc_device_backend_t backend, fc_gpu_probe_result_t *out);
```

Every probe always sets both fields, never crashes when a library or
device is missing, and reports `present = 0`, `name = "unavailable"` on
any failure. Probes must be cheap and safe to call repeatedly;
`fc_device.c` calls them on every enumeration and does no caching of
its own. `fc_device.c` normalises probe results defensively (bounded
name copy, `present` reduced to 0/1, backend default display name when
a probe is absent or nameless) so enumeration stays deterministic.

### Device matrix

Planned backends by platform (Phase 9 plan, `plans/phase-09-gpu-acceleration.md`):

| Backend       | Role              | Platforms                  |
|---------------|-------------------|----------------------------|
| CPU           | scalar/SIMD, software codecs (fallback for everything) | all |
| Vulkan        | compute           | Windows, Linux, Android    |
| Metal         | compute           | macOS, iOS                 |
| Direct3D 12   | compute           | Windows                    |
| VA-API        | video decode/encode | Linux                    |
| D3D11VA       | video decode/encode | Windows                  |
| VideoToolbox  | video decode/encode | macOS, iOS                 |
| MediaCodec    | video decode/encode | Android                    |

Not every backend is expected on every platform; enumeration still
lists all 8 everywhere, with `available = 0` for the ones a host cannot
provide, so callers have one stable table shape. On a platform where a
backend family does not exist (Metal on Linux, VA-API on macOS, ...),
its probe reports absent by construction.

### This host

The development host for this wave is Linux x86_64 with no GPU SDKs:

- No Vulkan headers and no VA-API headers are installed, and no vendor
  GPU SDKs (CUDA, Metal, Direct3D) exist on Linux at all, so nothing
  accelerated can be compiled here yet; the honest deliverable for this
  wave is the interface, detection, and fallback behaviour.
- Vulkan ICDs are present on the system (Intel, Radeon, virtio, and
  `lvp`, i.e. LLVMpipe/Lavapipe, a software Vulkan implementation), but
  without SDK headers there is no supported way to link a Vulkan loader
  path in this build, and Lavapipe present is not a reason to claim an
  accelerated path FrameCore has not implemented.
- Consequently enumeration on this host is expected to report the CPU
  entry available and every accelerated backend unavailable (or, where
  a probe can positively identify a driver, available with
  `supports_* = 0` until a kernel lands), and
  `fc_device_best_video_decode_backend()` returns `FC_DEVICE_CPU`.

### Implementation order recommendation

1. Stabilise this interface and the CPU fallback (done; this section).
2. Vulkan compute on Linux first: it is the only compute backend
   reachable from this host class, one API covers Windows/Linux/Android
   later, and its loader can be dlopen'd so the core library stays
   dependency-free. Validate against the CPU kernels within tolerance
   (below) before claiming `supports_compute`.
3. VA-API video decode on Linux next, same dlopen discipline, for the
   same reason; it is Linux's hardware decode path.
4. Metal/VideoToolbox (Apple), D3D12/D3D11VA (Windows), and MediaCodec
   (Android) follow on their native hosts, reusing the same probe
   contract, flags semantics, and equivalence tests, so no interface
   change is needed when they land.

Rationale: order by where FrameCore can actually be built and verified
first, not by market share. Each step keeps the previous fallback
working, so a broken or absent accelerated path degrades to CPU rather
than failing.

### Fallback policy

- Every accelerated operation must have a CPU path, and every caller
  must be able to run correctly when no accelerated backend is
  available. Acceleration is an optimisation of an operation that
  already exists in software, never the only implementation.
- Equivalence verification: each accelerated kernel/codec path is
  checked against its CPU reference on the same inputs before its
  `supports_*` flag may be set. Exact integer ops (colour conversion,
  resize geometry, CRC-family work) must match bit-for-bit. Lossy or
  floating-point ops (filters, DCT-based codecs, hardware decode) are
  compared with an explicit per-operation tolerance — maximum absolute
  error for 8-bit/sample-domain work, relative tolerance for float
  pipelines — recorded in the test that claims the flag, not buried in
  the kernel. A path that cannot meet its tolerance ships with its
  flag still 0.
- If a backend is present but a specific operation is unimplemented on
  it, that operation uses the CPU path; `supports_*` describes the
  backend-level capability FrameCore will actually route to it, and
  per-operation routing stays inside the dispatch layer.
- No GPU benchmark result may be claimed from a host where the path was
  not actually run; enumeration on a headerless host like this one
  proves detection and fallback only.

### Build gating

All GPU code sits behind the explicit `FC_ENABLE_GPU` build option
(wired up in CMake alongside the probe sources). The core library
builds and links with no GPU dependency when the option is off, and
the probes in that configuration report `present = 0`,
`name = "unavailable"` — enumeration then shows the CPU entry plus
seven unavailable backends, and behaviour is identical to today. When
the option is on, backends are still reached only through dlopen-style
probing at run time, never as hard link dependencies, so a binary built
with GPU support keeps running on hosts without the relevant drivers.
`FC_ENABLE_GPU=OFF` must always produce a working `libframecore`; it is
the shipping default until an accelerated path has landed and earned
its flag.

## Vulkan

Status in this wave: probe only, no compute kernels. `src/gpu/fc_vulkan.c`
implements `fc_gpu_probe_vulkan()`. The probe body sits behind
`FC_GPU_ENABLED`, which CMake defines when `FC_ENABLE_GPU=ON`. With the
option off the probe sets `present=0` and `name="vulkan"` and loads nothing.
On Linux and Android it loads `libvulkan.so.1` (Android: `libvulkan.so`)
with `dlopen`, on Windows it loads `vulkan-1.dll` with `LoadLibraryA`.
Both paths resolve `vkCreateInstance`, `vkEnumeratePhysicalDevices`,
`vkGetPhysicalDeviceProperties`, and `vkDestroyInstance` at runtime,
enumerate the physical devices, and copy the first device name into the
probe result truncated to 63 characters. Any failure (loader missing,
symbol missing, instance creation fails, no devices) returns `present=0`.
The probe never links against Vulkan at build time and needs no
`vulkan.h`. It declares the few entry points and structs it uses locally
and reads only the prefix of `VkPhysicalDeviceProperties` up to
`deviceName`, backed by oversized zeroed storage because the driver
writes the full struct through that pointer. macOS skips the probe.
Metal is the Apple path, so the probe reports `present=0` there.

No compute kernels landed this wave for three reasons. The dev host has
Vulkan ICD manifests and `libvulkan.so.1` but no `vulkan.h`, so kernel
work would start from hand-written declarations for the whole compute
API. The ICD that answers on this host is lavapipe (`llvmpipe`), a
CPU-backed software Vulkan implementation. Timing kernels against it
would measure a CPU fallback path, not a GPU, and the numbers would say
nothing about real hardware. Kernel work belongs in the final
benchmarking phase, against a real GPU target where a speedup claim can
be tested.

Plan for that phase, mirroring the existing SIMD kernels:

- Add compute kernels for resize, blur, and pixel format conversion.
  Each kernel mirrors its SIMD counterpart (`fc_k_resize`, `fc_k_filter`,
  `fc_k_convert` and their dispatchers) so the CPU stays the reference
  implementation and the GPU path is selected through the device layer
  only when it reports compute support.
- Validate each GPU kernel against the CPU result. Integer conversion
  kernels should match exactly. Resize and blur kernels need a stated
  per-pixel tolerance for rounding differences, checked in the test
  suite before the GPU path becomes a default.
- Keep the loader-first design. Resolve Vulkan entry points at runtime
  and cache the function pointers, so an install without a Vulkan driver
  still runs the CPU path and the library gains no link-time Vulkan
  dependency.
- macOS stays out of the Vulkan plan for now. MoltenVK could translate
  Vulkan compute calls to Metal and would make the same kernels portable
  to Apple hardware, but it adds a translation layer to validate and
  another matrix of drivers. Revisit only if cross-platform Vulkan
  kernels become a goal the project wants to pay for.

## Platform backends

`src/gpu/fc_platform_backends.c` implements `fc_gpu_probe_platform()` for
the six non-Vulkan accelerated backends. The probe is gated by the
`FC_ENABLE_GPU` CMake option (default off), which defines `FC_GPU_ENABLED`
for the `framecore` target only and links `dl` on Unix. With the option
off, or on a platform with no probe, every backend reports `present = 0`
and its backend name string (`vaapi`, `metal`, `d3d12`, `d3d11va`,
`videotoolbox`, `mediacodec`). An unknown backend value reports
`present = 0` and name `unknown`. A null output pointer returns without
doing anything. `fc_device.c` replaces the name of an absent backend with
its display name, so enumeration output does not change when a probe is
stubbed.

| Backend | Probe this wave | Headers or SDK a real probe needs | Hardware needed | Kernel plan | CI note |
|---|---|---|---|---|---|
| VAAPI (`FC_DEVICE_VAAPI`) | Implemented on Linux | None at compile time. The probe loads `libva.so.2` and `libva-drm.so.2` with `dlopen` at runtime | A DRM render node, `/dev/dri/renderD128` | Hardware decode and encode through VA-API surfaces, after the software codec path. No compute kernels are planned for VA-API | Linux CI without a GPU or device node will report VAAPI absent, which is the correct answer there |
| Metal (`FC_DEVICE_METAL`) | Stub, always absent | Metal framework, for `MTLCreateSystemDefaultDevice` | Apple silicon or a supported Intel Mac GPU | Compute kernels for resize, blur, and conversion, mirroring the Vulkan plan above | A macOS CI job could link the Metal framework and probe for real. Nothing links it yet, so the stub is compile-only there too |
| D3D12 (`FC_DEVICE_D3D12`) | Stub, always absent | `dxgi.h` and `d3d12.h` from the Windows SDK, for DXGI adapter enumeration | A Direct3D 12 capable adapter | Compute kernels for resize, blur, and conversion, mirroring the Vulkan plan | A Windows CI job with the SDK installed could add a DXGI probe later. This host has no Windows SDK, so the stub stays compile-only |
| D3D11VA (`FC_DEVICE_D3D11VA`) | Stub, always absent | `dxgi.h` from the Windows SDK, for DXGI adapter enumeration | A Direct3D 11 capable adapter with hardware video support | Hardware decode, and encode where the adapter supports it | Same Windows CI note as D3D12 |
| VideoToolbox (`FC_DEVICE_VIDEOTOOLBOX`) | Stub, always absent | VideoToolbox and CoreMedia frameworks | Apple hardware with hardware codec blocks | Hardware decode and encode | Same macOS CI note as Metal |
| MediaCodec (`FC_DEVICE_MEDIACODEC`) | Stub, always absent | NDK headers, for `AMediaCodec` | An Android device with hardware codecs | Hardware decode and encode | An Android NDK CI job could probe `AMediaCodec` later. No NDK is present here, so the stub stays compile-only |

### The VAAPI probe

The Linux probe does three checks and reports VAAPI present only if all
three pass. It loads `libva.so.2` and checks that `vaInitialize` exists.
It loads `libva-drm.so.2` and checks that `vaGetDisplayDRM` exists. Note
that `vaGetDisplayDRM` lives in `libva-drm`, not in `libva`, so checking
only `libva.so.2` for that symbol would fail on every machine, GPU or
not. Last, it opens `/dev/dri/renderD128` read-write and closes it at
once. The probe never calls `vaInitialize`, because that needs a
`VADisplay` built from a DRM file descriptor, and opening a card device
and setting up a display is real work that belongs with the decode path,
not with a presence check. A machine can have the libraries installed and
still have no render node, for example a container. That machine reports
VAAPI absent. That is the intended answer, since VA-API would have no
device to talk to.

### Why the other probes are stubs

Metal, VideoToolbox, D3D12, D3D11VA, and MediaCodec each need a platform
SDK this wave does not compile against. Linking Metal or VideoToolbox
means linking Apple frameworks and adding macOS build rules. A DXGI probe
means COM boilerplate against `dxgi.h`. A MediaCodec probe means the
Android NDK. None of that belongs in a wave whose job is to prove the
device layer, the gating option, and the Linux probe. Each stub returns
absent with the backend name, so `fc_device_enumerate()` stays correct on
every platform today, and a later wave can replace one stub with a real
probe on the CI runner that has the SDK and the hardware to test it.
