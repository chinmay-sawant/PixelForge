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

## Wave 9 completeness audit (DXVA field-by-field)

Audit of `fc_d3d_fill_pic_params`, the submit descriptors and the
readback path in `src/gpu/fc_d3d11va.c` against mingw-w64
`<dxva.h>` (`DXVA_PicParams_H264`, lines 134-195),
`<d3d11.h>` (`D3D11_VIDEO_DECODER_BUFFER_*`, lines 830-840 and
2286-2301) and `<dxva2api.h>` (lines 105-106), cross-checked
against FFmpeg master `libavcodec/dxva2_h264.c`. Verdicts:

1. **`DXVA_PicParams_H264` -- correct, no field unaccounted.**
   `fc_d3d_fill_pic_params` memsets the whole struct, then sets or
   deliberately zeroes every field:
   - `wFrameWidthInMbsMinus1`/`wFrameHeightInMbsMinus1` =
     coded MB dims minus 1 (`mb_width-1`, `mb_height_map-1`; the
     parser enforces `frame_mbs_only=1`, so map height is frame
     height). Correct.
   - `CurrPic.bPicEntry = 0` (index 7 bits 0, `AssociatedFlag` 0).
     Consistent across both sites read together: the decoder
     texture is an NV12 array whose output view uses
     `ArraySlice = 0`, and `DecoderBeginFrame` submits that view,
     so surface index 0 is exactly array slice 0.
   - `num_ref_frames` = SPS `max_num_ref_frames`. Correct.
   - `wBitFields` manual shifts match the header union order bit
     for bit (and FFmpeg's packing expression): 0
     `field_pic_flag`, 1 `MbaffFrameFlag`, 2
     `residual_colour_transform_flag`, 3 `sp_for_switch_flag`,
     4-5 `chroma_format_idc`, 6 `RefPicFlag`, 7
     `constrained_intra_pred_flag`, 8 `weighted_pred_flag`,
     9-10 `weighted_bipred_idc`, 11 `MbsConsecutiveFlag`, 12
     `frame_mbs_only_flag`, 13 `transform_8x8_mode_flag`, 14
     `MinLumaBipredSize8x8Flag`, 15 `IntraPicFlag`. Bits 0/1/3
     stay 0 by construction (frame pictures only, interlace/MBAFF
     rejected in the SPS parser, I slices only).
   - Bit 2 is the SPS `qpprime_y_zero_transform_bypass_flag`
     (the flag FFmpeg passes as `residual_color_transform_flag`).
   - `weighted_bipred_idc` (bits 9-10) is a direct passthrough of
     the 2-bit PPS value (0 = default, 1 = explicitly signalled,
     2 = implicit; 3 is reserved in H.264 and the parser passes
     it through masked, as FFmpeg does). Irrelevant for I slices
     but correctly supplied.
   - `transform_8x8_mode_flag` (bit 13) is a passthrough of PPS
     `transform_8x8_mode`. **1 is a supported path, not an
     unsupported one:** the PPS parser accepts it and the QMatrix
     buffer always carries the default 8x8 intra/inter lists, so
     a High-profile 8x8-DCT I slice decodes through the same code.
     Baseline PPSs have no trailing field and parse as 0.
   - `MinLumaBipredSize8x8Flag` (bit 14) = `level_idc >= 31`,
     identical to FFmpeg's expression.
   - `bit_depth_*_minus8` from the SPS (parser admits only 0);
     `Reserved16Bits = 3` (the DXVA-recommended zig-zag mode,
     paired with the QMatrix permutation; FFmpeg's driver
     workarounds -- 0 for old zig-zag drivers, `0x34c` for Intel
     ClearVideo -- are not detected, a runtime caveat only);
     `StatusReportFeedbackNumber = 1` (single stateless AU).
   - `RefFrameList[16]` all `0xFF` (unused sentinel), with
     `FieldOrderCntList[16][2]`, `FrameNumList[16]`,
     `UsedForReferenceFlags` and `NonExistingFrameFlags` all 0 --
     the same zeroing FFmpeg applies to unused slots. Consistent
     with the slice structs, whose `RefPicList[2][32]` are also
     all `0xFF`: no reference surface index is ever named.
   - `CurrFieldOrderCnt[2]`: POC type 0 = `poc_lsb` /
     `+delta_poc_bottom`; type 1 = `delta_poc0` / `+delta_poc1`
     (zero when `delta_always_zero`); type 2 = `2*frame_num`
     for both. FFmpeg leaves frame-picture POCs at 0; ours
     supplies the top/bottom field POCs. With no reference
     list this is informational for intra decode either way.
   - `pic_init_qs_minus26`, `chroma_qp_index_offset`,
     `second_chroma_qp_index_offset`, `ContinuationFlag = 1`,
     `pic_init_qp_minus26`, `num_ref_idx_l0/l1_active_minus1`
     (PPS defaults) -- all from the PPS. `Reserved8BitsA/B = 0`.
   - `frame_num`, `log2_max_frame_num_minus4`,
     `pic_order_cnt_type`, `log2_max_pic_order_cnt_lsb_minus4`
     (only for POC type 0, else 0), `delta_pic_order_always_zero_flag`
     (only type 1, else 0), `direct_8x8_inference_flag`,
     `entropy_coding_mode_flag`, `pic_order_present_flag`
     (= PPS bottom-field POC present), `num_slice_groups_minus1`
     (parser enforces 0), `slice_group_map_type = 0`,
     `deblocking_filter_control_present_flag`,
     `redundant_pic_cnt_present_flag`,
     `slice_group_change_rate_minus1 = 0`, `SliceGroupMap[810]`
     zero -- every remaining field is set or accounted zero.
2. **Submit descriptors and `BitOffsetToSliceData` -- correct to
   the evidence available; one precisely-stated uncertainty.**
   - `BufferType` values are the named `d3d11.h` enum members
     everywhere (no numeric literals):
     `PICTURE_PARAMETERS` 0, `INVERSE_QUANTIZATION_MATRIX` 4,
     `SLICE_CONTROL` 5, `BITSTREAM` 6. Descriptors are memset to
     0, then `BufferType`/`DataSize`/`NumMBsInBuffer` (= coded MB
     count) are set; `BufferIndex`, `DataOffset`, `Width`,
     `Height`, `Stride` and the encryption fields stay 0.
   - The GPU bitstream buffer holds, per slice,
     `00 00 01` + NAL header byte + raw payload (emulation
     prevention bytes retained), and `BitOffsetToSliceData` is
     the RBSP-relative bit count from the first `slice_header`
     bit (i.e. after the header byte) to the first `slice_data`
     bit, with EP bytes before `slice_data` excluded. CABAC
     rounds up past `cabac_alignment_one_bit` (offset % 8 == 0);
     CAVLC keeps the exact bit count. This equals FFmpeg's
     `get_bits_count(&sl->gb) - 8` in `fill_slice_long` (its
     reader counts the 8-bit NAL header; ours starts after it).
   - **Uncertainty:** mingw `<dxva.h>` declares the field with
     no comment (line 210 is the bare member), so the in-tree
     header cannot confirm the semantics. The choice rests on
     the DXVA-spec byte-location formula (driver adds the
     4 start-code/header bytes plus the EP count K to
     `offset >> 3`) and FFmpeg behaviour. If a driver instead
     expected the offset to include the NAL header byte (+8) or
     to count EP bytes as bits, the CAVLC tiny-IDR decode would
     mislocate `slice_data` by a byte -- the Windows runtime
     test below discriminates exactly this.
3. **Fence query -- correct, kept.** Bounded poll of 200 attempts
   with `Sleep(2)` (~400 ms worst case): `S_OK` = signalled,
   `S_FALSE` = still pending (loop), any other HRESULT,
   query-creation failure or exhausting the cap returns failure
   and the caller maps to `FC_ERR_UNSUPPORTED` rather than
   submitting possibly stale buffers ("GetData status handling"
   is the `S_OK`/`S_FALSE` distinction above; `GetData` with a
   NULL buffer/0 size is the correct EVENT-query poll). One
   harmless wart: a sleep also runs after the final failed poll.
4. **VP blit and readback -- correct.** The source rect is set
   only when cropping is present; units are luma samples of the
   coded surface, `left`/`top` are the stored crops (already
   multiplied by the 2-sample crop unit in the SPS parser),
   `right = left + display_width`, `bottom = top +
   display_height` (equivalently coded minus opposite crop); the
   even-origin guard at decode entry documents the NV12
   alignment. The staging pitch guard is present:
   `RowPitch < display_width*4` is rejected before copying, rows
   are copied individually through `RowPitch` (never a flat
   `width*height*4` memcpy), and the `goto done` path unmaps via
   the `mapped` flag.
5. **Profile GUID -- fixed this wave.** The hand-transcribed
   `fc_d3d_guid_h264_vld` constant is gone. The file now includes
   `<d3d9.h>` (required first: `<dxva2api.h>` names `D3DFORMAT`/
   `D3DPOOL`; mingw rejects the header without it, verified)
   then `<dxva2api.h>`, and uses the header macro
   `DXVA2_ModeH264_VLD_NoFGT` (alias of `DXVA2_ModeH264_E`,
   `1b81be68-a0c7-11d3-b984-00c04f2e73c5`) at all three sites:
   the `GetVideoDecoderProfile` enumeration compare (memcmp),
   `decoder_desc.Guid`, and the output view's `DecodeProfile`.
   The old transcription was byte-identical to the header value,
   so behaviour is unchanged; the transcription risk is removed.
   Note the same `<d3d9.h>`-first include order will be needed
   with the MS SDK header.

Wave-9 tests/verification: minGW-w64 `-Wall -Wextra -Werror`
compile of the `_WIN32` block and of
`tests/test_gpu_d3d11va.c` clean (with `FC_GPU_ENABLED` and the
new `<dxva2api.h>` include); Linux stub test passes in the normal
build and in an ASan build, including two appended entry-contract
checks (NULL `data` with nonzero length, and zero length with a
non-NULL `codec_private`, both `FC_ERR_INVALID_ARG` with
`*out == NULL` on every build); `clang-format` clean on both
files.

Remaining Windows-runtime steps (no Windows runner here):

- Decode the tiny baseline CAVLC IDR to `FC_OK` with a red centre
  pixel -- discriminates the `BitOffsetToSliceData` reading in
  item 2, plus the +4 start-code/header accounting.
- Decode a CABAC I-slice stream (exercises the byte-aligned
  offset) and a High-profile `transform_8x8_mode=1` stream
  (exercises bit 13 plus the 8x8 QMatrix lists).
- Decode a cropped stream and check the VP source rect lands on
  the displayed area; check a staging `RowPitch > width*4`
  (driver-aligned rows) copies correctly.
- Re-verify `<dxva2api.h>`/`<d3d9.h>` include order and the
  `DXVA2_ModeH264_VLD_NoFGT` spelling under MSVC + MS SDK
  headers; consider detecting the `Reserved16Bits` driver
  workarounds (0 / `0x34c`) if a runtime driver misbehaves.

## Wave 10 final pass

Audit of `src/gpu/fc_d3d11va.c` against mingw-w64 `<d3d11.h>` and
`<dxva.h>` on the development host. Two items needed fixes. One
fix differs from the form the task described, for a reason stated
in item 3 below.

1. **Buffer descriptors. Correct, no change.** The
   `D3D11_VIDEO_DECODER_BUFFER_TYPE` enum at `d3d11.h` lines
   830-840 is `PICTURE_PARAMETERS` 0, `MACROBLOCK_CONTROL` 1,
   `RESIDUAL_DIFFERENCE` 2, `DEBLOCKING_CONTROL` 3,
   `INVERSE_QUANTIZATION_MATRIX` 4, `SLICE_CONTROL` 5, `BITSTREAM`
   6, `MOTION_VECTOR` 7 and `FILM_GRAIN` 8. The code uses the named
   enum members at every `GetDecoderBuffer` site and in all four
   `D3D11_VIDEO_DECODER_BUFFER_DESC` entries. A grep for a numeric
   `BufferType` assignment or a cast to
   `D3D11_VIDEO_DECODER_BUFFER_TYPE` finds nothing. The descriptor
   struct at lines 2286-2301 also has `BufferIndex`, `DataOffset`,
   `FirstMBaddress`, `Width`, `Height`, `Stride`, `ReservedBits`,
   `pIV`, `IVSize`, `PartialEncryption` and `EncryptedBlockInfo`.
   The descriptors are memset to zero, then `BufferType`,
   `DataSize` and `NumMBsInBuffer` are set, so every other field
   stays zero as the wave 9 audit recorded.
2. **`BitOffsetToSliceData`. Correct, no code change.** Grep of
   `<dxva.h>` for `BitOffset` finds only the bare `USHORT
   BitOffsetToSliceData` member at line 210, with no defining
   comment, so this still rests on the DXVA spec formula and
   FFmpeg behaviour, as wave 9 recorded. The code path is the
   slice header parser in `fc_d3d_parse_slice`. After the
   deblocking fields it stores `br.bitpos`, the RBSP-relative bit
   count from the first slice header bit to the first slice data
   bit, with emulation prevention bytes before slice data excluded
   because the reader runs on the stripped copy. For CABAC it
   first applies `(bitpos + 7) & ~7`. The H.264 `slice_data()`
   syntax repeats `cabac_alignment_one_bit` while not byte
   aligned, so the count of alignment bits is the padding to the
   next byte boundary, and zero when the header already ends on a
   boundary. Rounding up gives exactly that count in both cases.
   Rounding down, or always adding a full byte, would be wrong.
   CAVLC keeps the exact bit count. The comment at that site now
   states the repeated-bit rule explicitly. The remaining
   uncertainty is unchanged from wave 9. It needs a Windows run to
   settle.
3. **Decoder output array size. Fixed, in texture form.** The
   task described a `D3D11_VIDEO_DECODER_DESC.OutputArraySize`
   field. That field does not exist in the header on this host.
   The struct at `d3d11.h` lines 2136-2141 has only `Guid`,
   `SampleWidth`, `SampleHeight` and `OutputFormat`, and a grep
   for `OutputArraySize` across the whole mingw include tree finds
   no matches. Writing `decoder_desc.OutputArraySize` would fail
   the compile. The surface count in D3D11VA lives in the decoder
   texture `ArraySize` instead. The old code set that to the
   larger of `ConfigMinRenderTargetBuffCount` and
   `max_num_ref_frames + 1`, with a fallback of 1, so an SPS with
   `max_num_ref_frames` equal to 0 and a config minimum of 0 got a
   single surface. Drivers often reject that even for intra-only
   decode. The array is now sized
   `clamp(max_num_ref_frames + 1, 2, 16)`, raised to
   `ConfigMinRenderTargetBuffCount` when the driver minimum is
   larger, since a stated driver minimum overrides the cap of 16.
   The output view still uses array slice 0, and `CurrPic` is
   still surface index 0, so the two agree. The extra slices are
   never named in `RefFrameList`, which stays all `0xFF`.
4. **Video processor content desc. Rates fixed, other fields
   correct.** The struct at `d3d11.h` lines 2171-2180 is
   `InputFrameFormat`, `InputFrameRate`, `InputWidth`,
   `InputHeight`, `OutputFrameRate`, `OutputWidth`,
   `OutputHeight` and `Usage`. The code already set coded input
   dimensions, display cropped output dimensions, progressive
   format and `PLAYBACK_NORMAL`, and those values stand. The old
   rates were hardcoded 1/1 for both input and output. That is
   nonzero, so it would not fail on the zero rate case, but it is
   a nonsense rate and the SPS parser discarded the VUI timing
   fields entirely. The parser now stores `num_units_in_tick`,
   `time_scale` and `fixed_frame_rate_flag`. The content desc
   uses `time_scale / (2 * num_units_in_tick)` for both rates when
   the fixed flag is set, both values are nonzero, the
   denominator fits in a `UINT`, and the result is between 1 and
   240 fps. Otherwise both rates fall back to 60/1. The rates are
   therefore never zero, and equal input and output rates mean
   the single frame blit asks for no rate conversion.
5. **Fence query. Correct, kept.** The bounded poll is unchanged
   at 200 attempts with `Sleep(2)` between them, about 400 ms
   worst case. `S_OK` means signalled, `S_FALSE` means still
   pending, and any other result fails the decode into
   `FC_ERR_UNSUPPORTED`.

Wave 10 verification was compile only, under
`flock /tmp/framecore-wave4.lock`. MinGW-w64 gcc with
`-std=gnu17 -O1 -Iinclude -DFC_GPU_ENABLED -Wall -Wextra -Werror`
compiles the `_WIN32` block clean. The same file also compiles
clean under the project warning set (`-Wpedantic -Wshadow
-Wformat=2 -Wconversion -Wsign-conversion`) on MinGW, and on
Linux with gcc and with clang, in the stub configuration.
`clang-format --dry-run --Werror` is clean on
`src/gpu/fc_d3d11va.c`. No tests were run and no test files were
changed in this wave.

Remaining Windows steps, in addition to the wave 9 list:

- Decode an IDR whose SPS signals `max_num_ref_frames` equal to 0.
  The decoder array now has 2 surfaces. Check that
  `CreateVideoDecoder` and `DecoderBeginFrame` accept it.
- Decode a stream whose SPS signals more than 15 reference frames.
  The array caps at 16 surfaces, or the driver minimum when that
  is larger, while `DXVA_PicParams_H264.num_ref_frames` still
  carries the SPS value. This path is intra only and names no
  references, but check the driver accepts the combination.
- Decode a CABAC stream whose slice header ends exactly on a byte
  boundary before the alignment bits, and one that does not. The
  first case has zero alignment bits and is the case most likely
  to expose an off-by-one error in the offset.
- Decode a stream with fixed VUI timing at a fractional rate, such
  as 60000/2002, and check that `CreateVideoProcessorEnumerator`
  accepts the unreduced rational. Decode a stream with no VUI
  timing and check the 60/1 fallback path the same way.
- Compile under MSVC with the Microsoft SDK headers and confirm
  the same four field `D3D11_VIDEO_DECODER_DESC` there.

## Wave 11 Wine attempt and audit

Wine attempt (reused, not downloaded by this wave). `wine` and
`wine64` are not installed on this host (`which` finds neither) and
`/dev/dri` is absent. Agent 4 (D3D12, running in parallel) had
already downloaded `wine64` and `libwine` 6.0.3~repack-1 plus
`libvkd3d1` into `/tmp/wine-dl` and extracted them into
`/tmp/wine-root`, so this wave reused that tree at
`/tmp/wine-root/usr/lib/wine/wine64` and downloaded nothing.
The harness was a throwaway MinGW exe in `/tmp`
(`/tmp/w11-harness.c`), calling `fc_gpu_d3d11va_decode_frame` once
on the same 69 byte baseline IDR fixture as
`tests/test_gpu_d3d11va.c` and printing the status and output
pointer. It links `src/gpu/fc_d3d11va.c` with `-ld3d11 -ldxgi
-luuid`, plus `fc_alloc.c`/`fc_checked.c`/`fc_error.c` and a minimal
local `fc_image` shim. The shim exists because linking the real
`fc_image.c` pulls in `fc_cpu.c`, which needs `<threads.h>`, and
this MinGW install has no `threads.h`. The shim is only reached on
a successful decode, so it cannot affect the failure point below.

Run, under `flock /tmp/framecore-wave4.lock`:

    mkdir -p /tmp/wineprefix-11
    WINEPREFIX=/tmp/wineprefix-11 WINEDEBUG=-all \
    WINEDLLOVERRIDES="mscoree,mshtml=" \
    /tmp/wine-root/usr/lib/wine/wine64 /tmp/w11-harness.exe

The `mkdir` matters. Without a pre-created user-owned prefix
directory, Wine refuses with "'/tmp' is not owned by you, refusing
to create a configuration directory there" and exits 1 before
running anything. With it, Wine created the prefix and ran the
harness to completion, exit 0:

    harness: fixture_len=69
    harness: status=-6 out=0000000000000000

Status -6 is `FC_ERR_UNSUPPORTED` and `*out` stayed NULL, so the
fallback contract held under Wine.

Where it stopped. A second run of the same harness with
`WINEDEBUG=+dxgi,+d3d,+wined3d` shows that `D3D11CreateDevice`
succeeded under Wine 6.0. Wine built a wined3d device on a Mesa
OpenGL 4.1 core context (the log records a failed 4.4 context
attempt, then a fallback; `GL_RENDERER` reads "D3D12 (Intel(R)
UHD Graphics)" and `GL_VENDOR` "Microsoft Corporation"). The
next calls in `fc_d3d11va_windows_decode` are the two
`QueryInterface` calls. The trace shows one for
`IID_ID3D11VideoDevice` (`10ec4d5b-975a-4689-b9e4-d0aac30fe333`,
mingw `d3d11.h` line 8893) forwarded to the child layer, with no
`AddRef` for a video device after it, followed immediately by the
device and factory releases from the `done:` path. The
`IID_ID3D11VideoContext` GUID (`61f21c45-...`, line 9207) is never
queried. In this code that sequence is the first `QueryInterface`
failing and taking `goto done`, which maps to
`FC_ERR_UNSUPPORTED`. So Wine 6.0 here does not expose an
`ID3D11VideoDevice` on its D3D11 device, and decoding stops before
profile enumeration, buffer submission and the video processor.
The missing `/dev/dri` is not the blocker at this point, because
device creation already succeeded through the GL path. Getting
further under Wine needs a newer Wine whose D3D11 video device is
implemented, plus a VA-API/GStreamer decode backend and a `/dev/dri`
device for it to talk to. None of that is present on this host.

Audit fixes in `src/gpu/fc_d3d11va.c`:

1. **DecoderBeginFrame/EndFrame pairing. Already correct, now
   documented, no behaviour change.** There is one Begin site.
   If `DecoderBeginFrame` fails, no frame was opened and the
   `goto done` correctly skips `DecoderEndFrame`. If it succeeds,
   `SubmitDecoderBuffers` runs and `DecoderEndFrame` runs
   unconditionally right after it, with no return or `goto`
   between the two calls, so a submit failure still ends the
   frame. Both HRESULTs are then checked together. A comment at
   the site now states this contract.
2. **Fence query. Correct type, one wart fixed.** The query is
   created with `ID3D11Device_CreateQuery` and
   `D3D11_QUERY_EVENT` (`d3d11.h` line 1342, desc struct at line
   1384), `Begin`/`End` are called on it, and the poll is
   `GetData` with a NULL buffer, zero size and zero flags, which
   is the EVENT query form. Zero flags means no
   `D3D11_ASYNC_GETDATA_DONOTFLUSH`, so the poll flushes. `S_OK`
   is signalled, `S_FALSE` keeps polling, anything else fails.
   The fix: the loop no longer sleeps after the 200th and final
   poll, which was a wasted 2 ms on the exhaust path.
3. **VP source rect and the even crop guard. Correct, comment
   expanded.** The guard at decode entry tests the stored crops,
   and the SPS parser stores each raw crop value already
   multiplied by 2 (`crop_left = cl * 2u` and so on). For the
   4:2:0 progressive frames this backend accepts (`frame_mbs_only`
   is enforced), the crop unit is 2 luma samples on each axis, so
   every stored crop is even by construction and the guard never
   rejects a valid stream. Display dimensions stay even as well
   (coded dimensions are multiples of 16). The blit then uses
   `left`/`top` as the stored crops and `right`/`bottom` as
   stored crop plus display size. The guard documents the NV12
   alignment the rect relies on if the parser ever changes.
4. **Profile enumeration. Bounds correct, enumerated GUID now
   used.** The loop runs `pi < profile_count` from
   `GetVideoDecoderProfileCount`, skips a failed
   `GetVideoDecoderProfile` call, and compares each GUID against
   `DXVA2_ModeH264_VLD_NoFGT` with `memcmp`. No downstream call
   takes a profile index. `CreateVideoDecoder`,
   `CheckVideoDecoderFormat` and the decoder output view all take
   the GUID, so the fix keeps the GUID the device enumerated at
   the matched index and uses that value for `decoder_desc.Guid`
   and the output view `DecodeProfile`, instead of re-stating the
   macro at those sites. The values are equal by the memcmp, so
   behaviour is unchanged, and index 0 is not assumed anywhere.
   (Decoder config selection still uses index 0, guarded by the
   preceding count check that fails the decode when the count is
   zero.)

Wave 11 verification, all under
`flock /tmp/framecore-wave4.lock`. MinGW-w64 gcc with
`-std=gnu17 -O1 -Iinclude -DFC_GPU_ENABLED -Wall -Wextra -Werror`
compiles the `_WIN32` block clean, and stays clean under the
extended project warning set (`-Wpedantic -Wshadow -Wformat=2
-Wconversion -Wsign-conversion`). Linux gcc compiles the stub
configuration clean, and `tests/test_gpu_d3d11va.c` compiles
clean on both Linux and MinGW with `-Werror` (compile only on
Linux). `clang-format --dry-run --Werror` is clean on
`src/gpu/fc_d3d11va.c`. The only test execution this wave was the
Wine harness run above.

Remaining Windows steps. The wave 9 and wave 10 lists stand, in
full. Two of them are now sharper. First, the Wine run shows the
code fails cleanly with `FC_ERR_UNSUPPORTED` and `*out == NULL`
when the video device interface is unavailable, but it says
nothing about any call after that point, so
`BitOffsetToSliceData`, buffer submission, the fence poll on a
real driver and the VP blit still need a real Windows D3D11VA
GPU. Second, if Wine is tried again, use a current Wine with a
VA-API video backend and a present `/dev/dri`, and expect the
first useful signal to be `GetVideoDecoderProfileCount` returning
a nonzero count rather than the `QueryInterface` failing.
