# VA-API backend

## Status

`src/gpu/fc_vaapi.c` provides `fc_gpu_vaapi_decode_frame()` on Linux
when `FC_GPU_ENABLED` is defined, and a stub that returns
`FC_ERR_UNSUPPORTED` otherwise. No va.h is needed at build time. The
file declares the VA-API types and structs it needs locally and
resolves libva symbols with `dlopen("libva.so.2")` and
`dlopen("libva-drm.so.2")` at runtime.

The decode scope is narrow. One call decodes one progressive,
non-separate-plane, 8-bit 4:2:0 H.264 IDR picture made of I slices.
P and B slices, interlaced pictures, signalled scaling lists,
weighted prediction, FMO, and reference list modifications all return
`FC_ERR_UNSUPPORTED`. The entry point has no DPB, so every reference
frame sent to the driver is marked invalid.

This backend has never run on real hardware. The development host has
no `/dev/dri` node at all, so every call that parses successfully
stops at the device gate with `FC_ERR_UNSUPPORTED`. The enumeration
entry in `fc_platform_backends.c` reports VA-API absent without a
render node, and `supports_video_decode` stays 0. Flipping either one
waits for a hardware run.

## What the code does

1. Collect NAL units from an AVCC sample plus an avcC
   `codec_private`, or from an Annex B sample.
2. Parse the SPS, the PPS it references, and every slice header.
   Parse failures return `FC_ERR_UNSUPPORTED`.
3. Open `/dev/dri/renderD128`. Absence returns
   `FC_ERR_UNSUPPORTED` before any library is loaded.
4. Load libva and libva-drm, resolve symbols, call
   `vaGetDisplayDRM` and `vaInitialize`.
5. Pick a profile. The SPS `profile_idc` sets a preference order,
   then `vaQueryConfigProfiles` filters it to profiles the driver
   offers, `vaQueryConfigEntrypoints` (when resolved) requires
   `VAEntrypointVLD`, and `vaGetConfigAttributes` must report
   `VA_RT_FORMAT_YUV420` for the RTFormat attribute. An attribute the
   driver does not support comes back as `VA_ATTRIB_NOT_SUPPORTED`
   and never qualifies. If no profile qualifies, the call returns
   `FC_ERR_UNSUPPORTED` instead of creating a config in the wrong
   format.
6. Create one config, one YUV420 surface, and one context. Build the
   picture, IQ matrix (flat 16 lists, which is the spec inference
   when no scaling lists are signalled), slice parameter, and slice
   data buffers. Slice data keeps emulation prevention bytes
   verbatim, with start codes or length prefixes stripped, and
   `slice_data_bit_offset` counts bits from the NAL header byte
   through the slice header in the stripped stream.
7. Submit with `vaBeginPicture`, `vaRenderPicture`, `vaEndPicture`,
   and `vaSyncSurface`. That last call has no timeout. It blocks
   until the driver finishes the picture or returns an error, so a
   hung GPU or driver hangs the caller indefinitely. This is an
   accepted risk, shared with other VA-API decoders that call
   `vaSyncSurface`. The libva 2.14 headers also declare
   `vaSyncSurface2` with a nanosecond timeout and a
   `VA_STATUS_ERROR_TIMEDOUT` result. It is optional in older libva
   builds, and this code has no hardware to validate a timeout
   budget against, so adopting it waits for the hardware wave below.
8. Export the surface. `vaDeriveImage` is tried first. If it fails,
   the fallback picks an NV12, I420, or YV12 format via
   `vaQueryImageFormats`, then uses `vaCreateImage` and `vaGetImage`.
   Planes are read through `VAImage.pitches` and `VAImage.offsets`,
   then converted to RGB24 on the CPU (BT.601 limited range by
   default, BT.709 when the SPS VUI says `matrix_coeffs` is 1, full
   range when `video_full_range_flag` is 1).

## Wave 6 and 7 history

Wave 6 landed the full picture submission path described above. It
fixed the profile and entrypoint enum values, which wave 5 had off by
one, and replaced the stub SPS reader with real SPS, PPS, and slice
header parsers.

Wave 7 corrected the `VAImage` mirror (the real struct has no data
pointer; planes are reached by mapping `VAImage.buf`), fixed the
deblocking alpha and beta offset handling so the signalled div2
values reach the slice parameters verbatim, and merged a duplicated
condition in the slice header parser that cppcheck flagged. The
wave 7 tests cover reference list modification rejection, a B slice
override past 31, and the alpha/beta values.

## Wave 9 audit

Wave 9 was a completeness pass, not new decode scope. Findings and
fixes, all in `src/gpu/fc_vaapi.c`:

- Struct mirrors. A throwaway program in `/tmp` included the real
  libva 2.14 `va.h` (extracted from `libva-dev_2.14.0-1_amd64.deb`
  under `/tmp/va-headers3`) and `fc_vaapi.c` in one translation unit,
  then compared every mirrored struct field by field:
  `VAConfigAttrib`, `VAImageFormat`, `VAImage`, `VAPictureH264`,
  `VAPictureParameterBufferH264`, `VAIQMatrixBufferH264`,
  `VASliceParameterBufferBase`, and `VASliceParameterBufferH264`.
  It used `_Static_assert` on each offset and size and printed both
  sides at runtime. All 96 checks matched, including the bitfield
  order in `seq_fields` and `pic_fields` (verified by setting every
  named bitfield to all ones on the real struct and comparing
  against the mirror's shift-built value) and the enum values for
  profiles, `VAEntrypointVLD`, buffer types, and the NV12, I420, and
  YV12 fourccs. No layout fix was needed. One signature nit was
  fixed anyway: `vaInitialize` takes `int *` version outputs in
  va.h, and the local typedef now says so.
- Profile selection. The old code queried profiles into a fixed
  64 entry stack array. va.h requires room for at least
  `vaMaxNumProfiles()` entries, so the array is now heap allocated
  with a capacity from that call when it resolves, clamped between
  64 and 1024 entries. Selection also resolves
  `vaQueryConfigEntrypoints` when present and requires
  `VAEntrypointVLD`, instead of relying on the attribute query
  alone to filter out encode-only profiles. The RTFormat check now
  also rejects `VA_ATTRIB_NOT_SUPPORTED` explicitly.
- Surface export. The fallback format query had the same fixed
  capacity problem: it could pass a 64 entry array to a driver
  reporting more formats. Capacity now honours
  `vaMaxNumImageFormats` up to the same clamp. Plane validation now
  requires `num_planes` to be at most 3 (the va.h cap), requires
  each chroma pitch to cover the bytes one chroma row touches (two
  bytes per sample for NV12, one for I420 and YV12, rounded up for
  odd widths), and sizes the NV12 chroma plane with that rounded
  row width instead of the raw picture width. The Y plane pitch and
  the `data_size` bounds check were already there.
- Error paths. Reading every failure path against its matching
  destroy turned up one leak: if `vaInitialize` failed, the
  `initialized` flag was still 0, so teardown skipped `vaTerminate`
  and dlclosed the handles while libva still owned the display that
  `vaGetDisplayDRM` allocated. The flag is now set before the
  `vaInitialize` call, so teardown always terminates a display it
  obtained. Everything else already matched up: config, surface,
  and context are destroyed in teardown only when their create call
  succeeded, buffers are destroyed in reverse order on every path
  past creation, the exported image is destroyed on every path past
  `vaDeriveImage` or `vaCreateImage` success, and host allocations
  (NAL views, RBSP copies, packed slice data, slice parameters,
  format list) are freed on the paths that own them.
- Static analysis. cppcheck 2.7 (extracted under `/tmp`, run through
  the user namespace wrapper documented in `docs/STATIC_ANALYSIS.md`)
  found no error, warning, portability, or performance findings in
  either config (`FC_GPU_ENABLED` defined or not). The one style
  finding is `unusedFunction` for `fc_gpu_vaapi_decode_frame` in a
  single file scan. That is a false positive at this scope: the
  function is declared in `fc_accel_internal.h` and called from
  other translation units. clang-tidy 18.1.8 reported zero warnings
  in both configs. The file has 43 NOLINT lines (42
  `insecureAPI` suppressions on known-size `memcpy` and `memset`
  calls, plus one reserved identifier suppression for
  `_POSIX_C_SOURCE`), up from 41 before wave 9 because the two new
  optional symbol resolutions follow the same pattern.

## Tests

`tests/test_gpu_vaapi.c` covers argument validation, garbage and
truncated input, avcC handling, the enumeration entry, and the
x264 IDR fixture stopping at the device gate. Wave 9 appended five
parser cases built from hand-made slice headers and verified
against the parser in a `/tmp` harness first: deblocking
`disable_deblocking_filter_idc` of 3, `slice_qp_delta` of 26, two
slices with different `frame_num` values, `first_mb_in_slice` past
the end of a 128 by 96 picture, and a slice header truncated after
one byte. All five return `FC_ERR_UNSUPPORTED` with `*out` NULL on
any host. A repeated-call block checks the tracked allocator's live
counters do not grow. The struct sizes themselves are guarded at
compile time by the `_Static_assert` block in `fc_vaapi.c`, so a
successful build of the test binary is the runtime evidence for
them.

Run through the locked build (`flock /tmp/framecore-wave4.lock`):
`fc_gpu_vaapi` passes under AddressSanitizer and UBSan (the `build`
tree is configured with `FC_SANITIZERS=address,undefined`). There is
still no `/dev/dri` on this host, so the decode branch past the
device gate did not run. Creating a fake render node was not
attempted as a substitute. A container device node without a driver
behind it fails the same way an absent node does, at `open` or
`vaGetDisplayDRM`, and would prove nothing about the GPU path.

## Remaining steps for real hardware

1. Run the x264 fixture branch of `test_gpu_vaapi.c` on a host with
   `/dev/dri/renderD128` and a working i965, iris, or radeonsi
   driver. Expected result is `FC_OK`, a 128 by 96 RGB24 image, and
   red-dominant pixels. This validates config creation, buffer
   submission, `vaSyncSurface`, and both export paths in one pass.
   Force the fallback export path on at least one driver to cover
   `vaCreateImage` plus `vaGetImage`, since `vaDeriveImage` support
   varies by driver.
2. Decode the same stream through `fc_h264_decode_frame` and compare
   pixels. The two paths should land on the same samples apart from
   colour conversion choices, so any large per channel difference
   points at slice data packing or the `slice_data_bit_offset`
   convention first.
3. Try one cropped stream and one odd sized stream. The export loop
   reads cropped dimensions from the SPS while the surface carries
   coded dimensions, and odd widths exercise the NV12 chroma row
   rounding fixed in wave 9.
4. Confirm the enum and profile preference table against the driver
   in use, especially constrained baseline (`profile_idc` 66),
   which prefers `VAProfileH264ConstrainedBaseline` before baseline
   and main.
5. Decide on `vaSyncSurface2`. If the hardware wave shows sync can
   block for a long time under load, resolve the timed variant when
   present, call it with a budget sized for the frame, retry on
   `VA_STATUS_ERROR_TIMEDOUT` a bounded number of times, and fall
   back to `vaSyncSurface` when the symbol or the driver support is
   missing.
6. Failure injection on hardware. The teardown paths (failed
   `vaInitialize`, failed buffer creation part way through, failed
   export) were audited by reading only. A driver or a fault
   injection shim that fails one call at a time would confirm no
   handle leaks. Valgrind on the test binary is the cheap version
   of this check once a render node exists.
7. Only after the above passes, set `supports_video_decode` for
   VA-API in `fc_device.c` and report the backend available in the
   platform probe on hosts with a render node.

## Wave 10 final pass

Wave 10 settled the deferred `vaSyncSurface2` decision and rechecked
the wave 9 edits against the real headers. The only code change is in
`src/gpu/fc_vaapi.c`. Nothing ran on hardware in this wave and no test
binary executed. Verification was compile only, under
`flock /tmp/framecore-wave4.lock`: gcc and clang with the project
warning set plus `-Werror` compile `fc_vaapi.c` with and without
`FC_GPU_ENABLED`, `tests/test_gpu_vaapi.c` compiles with both
compilers, and clang-tidy 18.1.8 reports zero warnings in both
configs. The file has 44 NOLINT lines now (43 `insecureAPI`
suppressions plus the reserved identifier one), up from 43 in wave 9
for the one new optional symbol resolution.

- Header cross-check, rerun. The wave 9 TU at `/tmp/va_cross9.c`
  (real libva 2.14 `va.h` from `/tmp/va-headers3/extracted` plus
  `fc_vaapi.c` in one translation unit) recompiled with `-c` only.
  It has a `main` that prints at runtime, so it was not executed.
  Its checks are `_Static_assert` on size and offset, so compiling
  it is the check, and it passes against the wave 10 file. A new
  `/tmp/va_cross10.c` with no `main` adds static asserts for the
  wave 10 constants (`VA_PROGRESSIVE`, `VA_RT_FORMAT_YUV420`,
  `VA_STATUS_ERROR_TIMEDOUT`, `VA_STATUS_ERROR_UNIMPLEMENTED`, the
  H.264 profiles, `VAEntrypointVLD`, buffer types, and the NV12,
  I420, and YV12 fourccs) and compile-time signature checks that
  `typeof(&vaSyncSurface2)`, `typeof(&vaSyncSurface)`, and
  `typeof(&vaCreateContext)` match the local function pointer
  typedefs. It compiles with gcc and clang. Both cross-checks used
  `-Wno-deprecated-declarations` because va.h deprecates
  `VAProfileH264Baseline` and the picture parameter FMO words that
  the mirror still has to lay out correctly.
- Timed sync adopted. `vaSyncSurface2` is resolved optionally in
  `fc_vaapi_resolve_all`, after the required `vaSyncSurface`
  resolution. A new helper, `fc_vaapi_sync_surface`, is the only sync
  call site. When the symbol resolved, it calls
  `vaSyncSurface2(display, surface, 2000000000)` for a 2 second
  budget, matching the va.h signature (`uint64_t timeout_ns`) that
  the cross-check asserts. `VA_STATUS_ERROR_TIMEDOUT` (0x26) returns
  `FC_ERR_UNSUPPORTED` with no retry and no fallback, because
  falling back to `vaSyncSurface` after already waiting out the
  budget would restore the unbounded wait. `VA_STATUS_ERROR_UNIMPLEMENTED`
  (0x14), which va.h lists for drivers that do not offer the timed
  entry point, falls back to `vaSyncSurface`. An absent symbol also
  uses `vaSyncSurface`. The unbounded wait therefore remains only on
  libva builds or drivers without the timed call. The 2 second budget
  has no hardware evidence behind it yet. One IDR picture should
  finish well inside it, and the hardware steps below include
  confirming that under load.
- Context flag audit. va.h defines `VA_PROGRESSIVE` as 0x1 and the
  mirror passes 1. va.h has no interlaced counterpart for
  `vaCreateContext`. The `VA_ENC_INTERLACED_*` flags are for encode
  configs and the `VA_TOP_FIELD*` flags are for `vaPutSurface`. The
  SPS parser rejects `frame_mbs_only_flag` of 0, and
  `mb_adaptive_frame_field_flag` only appears in the SPS when
  `frame_mbs_only_flag` is 0, so every accepted stream is a
  progressive frame picture and the picture parameter builder always
  sends that bit as 0. Passing `VA_PROGRESSIVE` unconditionally is
  correct for the scope this backend accepts. Verdict: value matches,
  no code change beyond the comment at the define.
- Surface format audit. The backend creates exactly one surface with
  `vaCreateSurfaces(display, FC_VAAPI_RT_FORMAT_YUV420, width, height,
  &surface_id, 1, NULL, 0)`. The mirror value 0x00000001 matches va.h.
  One surface is enough for this call shape. It is a stateless
  one-shot IDR decode with no DPB, every reference frame is invalid,
  and the single surface is both the render target and the export
  source. Teardown destroys that one surface. Verdict: value and
  count match, no code change.
- Profile array error paths, refreshed. In
  `fc_vaapi_select_profile` the capacity defaults to 256, takes the
  `vaMaxNumProfiles` result when that symbol resolved and reported a
  positive count, and clamps it to 64 through 1024 entries. A failed
  `fc_mem_calloc` returns `VAProfileNone` before anything is
  allocated, and the caller then runs normal session teardown. A
  failed `vaQueryConfigProfiles` or a returned count of 0 or less
  frees the array and returns `VAProfileNone`. A returned count
  above capacity is clamped before the loop reads it. The preference
  loop only continues or breaks, never returns, so every path past
  the allocation reaches the final `fc_mem_free`. No leak found. One
  assumption stays. va.h asks for room for at least
  `vaMaxNumProfiles()` entries, so the 1024 entry upper clamp rests
  on libva drivers treating the input count as the array capacity,
  which they do, and on reported counts staying far below 1024,
  which holds while the profile enum space stays small. The image
  format array in the export fallback follows the same shape and was
  rechecked with it. Its allocation failure returns
  `FC_ERR_OOM` before any image exists, and the query path frees the
  array before the no-format-chosen return.

## Remaining steps after wave 10

The list above still stands except item 5, which wave 10 settled in
code. What hardware still has to prove is narrower now:

1. Run the x264 fixture on a host with `/dev/dri/renderD128`. Confirm
   the decode takes the `vaSyncSurface2` path on that libva and
   driver, and that the 2 second budget is never hit for a normal
   IDR picture, including under load.
2. Force a timeout once, with a temporary tiny budget in a scratch
   build, and confirm the call returns `FC_ERR_UNSUPPORTED`, leaves
   `*out` NULL, and tears the session down without leaks. Then put
   the 2 second budget back.
3. On a driver that returns `VA_STATUS_ERROR_UNIMPLEMENTED` for
   `vaSyncSurface2`, confirm the `vaSyncSurface` fallback decodes
   the same fixture. The absent symbol case needs an old libva or a
   `dlsym` interposition shim to exercise.
4. Keep the cropped and odd sized stream checks from the earlier
   list. They are still the first place a coded versus cropped
   dimension mismatch between the surface, the context, and the
   picture parameters would show up.

## Wave 11 audit: coded dimensions and export paths

Wave 11 rechecked the remaining runtime risks against the real
libva 2.14.0 headers (`/tmp/va-headers3` was gone, so `libva-dev`
was re-downloaded and extracted under `/tmp/va-headers11`). It
found one real bug, now fixed in `src/gpu/fc_vaapi.c`, and added
the hardware test script described below. Nothing executed this
wave: verification was compile only, under
`flock /tmp/framecore-wave4.lock`.

- Surface and context dimensions were wrong for cropped streams.
  The surface and context were created at the cropped display
  size (`sps.width` by `sps.height`) while the picture parameters
  carry coded macroblock counts. va.h documents
  `vaCreateContext`'s size arguments as the coded picture width
  and height, so whenever SPS cropping removed padding the driver
  was asked to decode macroblocks into a surface smaller than the
  coded picture. The earlier docs assumed the surface already
  carried coded dimensions; it did not. The SPS parser now also
  stores `coded_width`/`coded_height` (macroblock dimensions) and
  the crop offsets in luma samples (`crop_left`/`crop_top` syntax
  values times their crop units, 2 on both axes for 4:2:0
  progressive frames). Surface and context creation use the coded
  dimensions.
- Export now crops on copy. Both export paths produce a
  coded-surface `VAImage`: `vaDeriveImage` describes the surface,
  and the fallback now creates and fills its image at coded size
  (`vaCreateImage` plus `vaGetImage` over the whole surface)
  instead of the old display-sized sub-rectangle at offset (0, 0).
  Validation (image dimensions, pitches, plane byte extents
  against `data_size`) runs against the coded dimensions, and the
  YUV-to-RGB loop reads luma at `(crop_left + x, crop_top + y)`
  and chroma at those source coordinates divided by two, writing
  into the display-sized output image. va.h notes `vaCreateImage`
  may enlarge the returned dimensions for YUV formats; the checks
  accept images at least coded size. The old `(uint16_t)` casts in
  the dimension comparison are gone so an oversized coded
  dimension fails the comparison instead of wrapping.
- `vaDeriveImage` needs no surface-attrib flags. The va.h
  signature is three arguments (display, surface, image out); there
  is no flags parameter to pass 0 to. `VA_SURFACE_ATTRIB_*` belongs
  to `vaCreateSurfaces`/`vaQuerySurfaceAttributes`, and va.h
  documents the `vaCreateSurfaces` attrib list as optional (`NULL`
  with zero count is the documented form this code passes). A
  driver that cannot derive a mappable image returns
  `VA_STATUS_ERROR_OPERATION_FAILED`, which the existing
  `vaCreateImage` fallback already covers.
- Query-count semantics confirmed, one clamp fixed. va.h says the
  caller must provide arrays holding at least
  `vaMaxNumProfiles()` / `vaMaxNumImageFormats()` entries (both
  are functions returning the maximum count). The NULL-array
  count probe is documented in va.h only for
  `vaQuerySurfaceAttributes`, not for these queries, so the code
  correctly sizes from the max functions and passes the capacity
  as the input count. The old upper clamp of 1024 could fall below
  a larger reported count; capacity now follows the reported count
  up to a 16384 sanity bound and refuses implausible counts
  instead of clamping below them. One sibling risk stays open:
  the entrypoint query in profile selection still uses a fixed
  64-entry stack array, where va.h asks for room for
  `vaMaxNumEntrypoints()` entries. No driver reports anywhere near
  64 entrypoints per profile in practice, and the input count is
  set to the array size, but sizing it from
  `vaMaxNumEntrypoints` is the same one-step fix when a hardware
  host confirms it is needed.
- `scripts/run_vaapi_test.sh` is the turnkey hardware test. It
  exits 2 with setup instructions when `/dev/dri/renderD128` is
  absent, builds Release with `FC_ENABLE_GPU=ON` into
  `${VAAPI_BUILD:-build-vaapi}` unless `--skip-build` is given,
  runs the `fc_gpu_vaapi` test binary (whose x264 fixture takes
  the real decode branch on a host with a render node), prints
  `backend_used=vaapi` evidence only when the fixture `FC_OK` line
  appears in the output, and when ffmpeg is present generates a
  128 by 96 baseline x264 fixture via lavfi and smoke-tests
  `fcimg frame` extraction. It was not executed in this wave;
  only `bash -n` syntax checking ran.
- Verification (compile only, no test binaries executed):
  gcc and clang with the project warning set plus `-Werror`
  compile `src/gpu/fc_vaapi.c` with and without `FC_GPU_ENABLED`;
  `tests/test_gpu_vaapi.c` compiles with both compilers; a
  cross-check translation unit including the extracted real
  `<va/va.h>` before `fc_vaapi.c` compiles with both compilers
  (`-c` only, `-isystem` for the extracted headers, feature macros
  defined before `va.h` so `O_CLOEXEC` stays visible under
  `-std=c17`), reasserting the `VAImage` and picture-parameter
  layouts, profile/entrypoint/fourcc values, and sync status
  codes against the mirror. clang-tidy reports 0 warnings on
  `fc_vaapi.c` in both GPU configurations. cppcheck was skipped:
  `/tmp/cppcheck-root` is absent on this host in this wave.

## Remaining steps after wave 11

1. Run `scripts/run_vaapi_test.sh` on a host with
   `/dev/dri/renderD128`. It now also covers the coded-size
   surface and context paths on a plain 128 by 96 fixture, where
   coded and display dimensions happen to be equal.
2. Decode one cropped stream (coded size above display size, for
   example a 176 by 144 coded picture cropped to a smaller display
   rect) and compare against the software decode. This is the
   case the wave 11 fix changes: surface at coded size, crop
   applied when copying out, chroma sampled at halved source
   coordinates.
3. Force the fallback export path on at least one driver to cover
   `vaCreateImage` plus `vaGetImage` at coded size, since
   `vaDeriveImage` support varies by driver.
4. Confirm on the target driver that the reported profile and
   image-format counts stay far below the sanity bound, and
   decide whether to size the entrypoint array from
   `vaMaxNumEntrypoints` while there.
5. The wave 10 list otherwise stands: sync timeout behaviour
   under load, fault injection on teardown paths, and flipping
   `supports_video_decode` only after a hardware pass.
