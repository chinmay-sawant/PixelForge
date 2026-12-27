# GPU D3D11VA backend

Status of `src/gpu/fc_d3d11va.c`, implementing
`fc_gpu_d3d11va_decode_frame` (declared in `src/gpu/fc_accel_internal.h`).

## Status

| Build | Behaviour |
|---|---|
| `FC_GPU_ENABLED` + `_WIN32` | Probe-only (see below). Always returns `FC_ERR_UNSUPPORTED` for valid arguments; no frame is decoded. |
| anything else | Stub: `FC_ERR_UNSUPPORTED` for valid arguments. |
| `data == NULL` or `out == NULL` (all builds) | `FC_ERR_INVALID_ARG`, checked before any platform code; `*out` set to `NULL` on entry. |

Probe-only means, on Windows: `LoadLibraryA("dxgi.dll")` and
`LoadLibraryA("d3d11.dll")`, resolve `CreateDXGIFactory1` and
`D3D11CreateDevice`, create a factory, device and immediate context
(hardware driver type, default adapter), `QueryInterface` the device
for `ID3D11VideoDevice`, then `Release` every COM pointer (vtable
slot 2) and `FreeLibrary` both modules on all paths. The bitstream
(`data`/`len`, `codec_private`/`cp_len`) is not read.

## Why hand-rolled COM here is fragile

The Windows block includes only `<windows.h>` plus manual typedefs --
no `dxgi.h`/`d3d11.h` -- so every interface layout fact is asserted
by hand. Two failure classes showed up immediately when the constants
were checked against the mingw-w64 headers installed on the
development host:

- **GUIDs from memory are wrong.** The from-memory candidate for
  `IID_ID3D11VideoDevice` (`BC70BA83-9F8F-42E0-B6DC-0779A27A3669`)
  does not match any header. The transcribed-from-header value used
  in code is `10EC4D5B-975A-4689-B9E4-D0AAC30FE333` (mingw `d3d11.h`).
  Likewise `7B7166EC-21C7-44AE-B21A-C9AE321AE369` is
  `IID_IDXGIFactory`, not `IID_IDXGIFactory1`
  (`770AAE78-F26F-4DBA-A829-253C83D1B387`, mingw `dxgi.h`). Passing a
  wrong GUID to `QueryInterface`/`CreateDXGIFactory1` fails cleanly
  with `E_NOINTERFACE`, so this class is safe but silently useless.
- **Enum values from memory are wrong.** `D3D_DRIVER_TYPE_HARDWARE`
  is `1`, not `0` (`D3D_DRIVER_TYPE_UNKNOWN` is `0`; mingw
  `d3dcommon.h`).
- **Derived-interface vtable slots are not stable across header
  sets.** `IUnknown` slots 0/1/2 (`QueryInterface`/`AddRef`/`Release`)
  are fixed by COM convention and are the only slots this file calls.
  `IDXGIObject` adds slots 3-6. The `IDXGIFactory` base method count
  differs between mingw-w64 `dxgi.h` (5 methods:
  `EnumAdapters`, `MakeWindowAssociation`, `GetWindowAssociation`,
  `CreateSwapChain`, `CreateSoftwareAdapter`) and the Microsoft SDK
  (which adds occlusion/stereo registration methods; the later
  `CreateSwapChainFor*` methods belong to `IDXGIFactory2`). Counting
  from those bases puts `IDXGIFactory1::EnumAdapters1` at slot 12
  (mingw count) or roughly 19-22 (SDK counts) -- nobody should call
  it through a hand-built table. The probe therefore never calls
  `EnumAdapters1`; `D3D11CreateDevice` with a `NULL` adapter uses the
  default adapter instead.

Conclusion: GUIDs and enums transcribed from a real header are
acceptable for a probe whose failure mode is a clean `UNSUPPORTED`.
Anything beyond that (calling derived vtable slots) must be compiled
against the Microsoft SDK headers on Windows. The constants in code
were verified against mingw-w64 headers only; re-verifying them
against the Microsoft SDK `dxgi.h`/`d3d11.h` on Windows CI is a
required next step, not a formality.

## Remaining decode steps (in order)

1. Verify the two GUID constants and the `D3D11CreateDevice`
   parameter order against Microsoft SDK headers on a Windows runner;
   fix any transcription error before trusting the probe.
2. Keep the created `ID3D11VideoDevice` instead of releasing it, and
   select a decoder profile GUID for the input codec from the SDK
   headers (e.g. the DXVA H.264/HEVC `D3D11_VIDEO_DECODER_PROFILE_*`
   GUIDs in `d3d11.h`). Do not type these from memory.
3. Call `ID3D11VideoDevice::CreateVideoDecoder` (slot 7:
   IUnknown 0-2, `ID3D11DeviceChild` 3-6, then `CreateVideoDecoder`,
   `CreateVideoProcessor`, `CreateAuthenticatedChannel`,
   `CreateCryptoSession`, ... ) with a `D3D11_VIDEO_DECODER_DESC`
   (profile GUID, sample width/height, output format such as
   `DXGI_FORMAT_NV12`) and an `ID3D11VideoDecoderConfig` picked via
   `GetVideoDecoderConfigCount`/`GetVideoDecoderConfig`.
4. Parse the container/codec bitstream (this is the bulk of the work
   and the reason the entry point takes raw `data`/`len` plus
   `codec_private`): split into frames/slices and build
   `D3D11_VIDEO_DECODER_BUFFER_DESC` arrays -- `BufferType`
   (`PICTURE_PARAMETERS`, `MACROBLOCK_CONTROL`, `RESIDUAL_DIFFERENCE`,
   `DEBLOCKING_CONTROL`, `INVERSE_QUANTIZATION_MATRIX`,
   `SLICE_CONTROL`, `BITSTREAM`, `MOTION_VECTOR`, `FILM_GRAIN`),
   `DataOffset`/`DataSize`, `FirstMBaddress`/`NumMBsInBuffer`,
   width/height/stride. This is codec-specific (H.264 slice headers,
   HEVC tiles, ...) and cannot be done from the D3D11VA API alone.
5. Drive the decoder through `ID3D11VideoContext`
   (`IID_ID3D11VideoContext`, `61F21C45-3C0E-4A74-9CEA-67100D9AD5E4`
   per mingw `d3d11.h`; still re-verify in the SDK header):
   `GetDecoderBuffer` to obtain each
   buffer, copy slice data in, `ReleaseDecoderBuffer`,
   `DecoderBeginFrame` with an `ID3D11VideoDecoderOutputView`,
   `SubmitDecoderBuffers`, `DecoderEndFrame`. Slot order after
   `ID3D11DeviceChild`: `GetDecoderBuffer` 7, `ReleaseDecoderBuffer`
   8, `DecoderBeginFrame` 9, `DecoderEndFrame` 10,
   `SubmitDecoderBuffers` 11.
6. Convert the decoded NV12 (or P010) surface to RGBA `fc_image_t`:
   either `ID3D11VideoProcessorBlt` into a staging texture followed
   by `Map`/`Unmap` on the immediate context, or a pixel-shader
   blit. Only this step produces the `*out` image.
7. Threading/lifetime: `ID3D11VideoContext` decode calls are not
   free-threaded with the immediate context; serialize or use a
   dedicated device/context pair per decode session.

## Validation plan (Windows runner)

- Compile the `_WIN32` block under MSVC with the Microsoft SDK
  headers available (still not including them from this file unless
  step 1 decides to vendor the typedefs): assert no warnings, and
  `static_assert` the two GUID constants against `IID_...` from
  `dxgi.h`/`d3d11.h` in a throwaway check.
- Runtime test mirroring the `fc_accel` fallback contract:
  `fc_gpu_d3d11va_decode_frame(valid_frame, ...)` returns `FC_OK`
  with a non-NULL image on a machine with a D3D11VA-capable GPU;
  on any machine where the probe fails it returns
  `FC_ERR_UNSUPPORTED` and leaves `*out == NULL`, so callers fall
  back to CPU decode. `NULL` data returns `FC_ERR_INVALID_ARG`
  everywhere, including headless/CI machines without a GPU.
- Until step 6 lands, the Windows test asserts exactly the current
  contract: valid input -> `FC_ERR_UNSUPPORTED`, `*out == NULL`;
  `NULL` data -> `FC_ERR_INVALID_ARG`.

## Verification done on the development host (Linux)

- Linux compile with and without `FC_GPU_ENABLED`, `-Werror` clean
  (Windows block preprocessed out).
- MinGW-w64 cross-compile of the `_WIN32` block attempted with the
  installed `x86_64-w64-mingw32-gcc`; outcome recorded in the change
  report. A MinGW compile proves the hand typedefs are accepted by a
  real `windows.h`; it does **not** validate COM calls at runtime,
  the GUID values against Microsoft's headers, or MSVC compatibility.
- Harness on Linux: entry point returns `FC_ERR_UNSUPPORTED` for
  valid input and `FC_ERR_INVALID_ARG` for `NULL` data/`out`, under
  ASan.
