# MediaCodec backend

## Status

`src/gpu/fc_mediacodec.c` provides `fc_gpu_mediacodec_decode_frame()`
on every platform, as required by `src/gpu/fc_accel_internal.h`.

On Linux and every other non-Android build, and on builds without
`FC_GPU_ENABLED`, the function is a stub. It returns
`FC_ERR_INVALID_ARG` when `out` or `data` is NULL and
`FC_ERR_UNSUPPORTED` otherwise, and it sets `*out` to NULL when `out`
is supplied. The stub loads nothing.

On Android with `FC_GPU_ENABLED` defined, the function makes a real
attempt at single frame H.264 decode through MediaCodec. It creates a
`video/avc` decoder, configures it from the stream parameter sets,
queues one access unit, copies the decoded YUV 4:2:0 planes out of the
output buffer, converts them to RGB24 on the CPU, and releases every
handle it acquired. Any missing library, missing symbol, failed
configure, failed queue, timeout waiting for output, or output layout
this code does not handle returns `FC_ERR_UNSUPPORTED`, so the caller
keeps its CPU fallback. The one allocation failure path that is not
mapped to `FC_ERR_UNSUPPORTED` is `fc_image_create()`, whose status is
returned unchanged.

This Android code is unverified. The development host for this wave is
Linux x86_64 with glibc and no Android NDK, so nothing here has been
compiled with an Android toolchain or run against a real codec. The
Linux checks described at the end cover the stub and, by forcing the
`__ANDROID__` macro on this host, a syntax and warning check of the
Android branch. Neither is a substitute for compiling with the NDK
and running on a device or emulator.

The probe in `src/gpu/fc_platform_backends.c` still reports the
MediaCodec backend absent on Android, and `fc_device.c` keeps
`supports_video_decode` at 0 for it. Flipping either of those waits
for a device run that proves the decode path works. This file changes
neither.

## What the caller may pass

The function decodes one H.264 access unit. Both arguments that carry
bitstream data are read, never modified, and only for the duration of
the call.

- `data` is the sample. It may be Annex B, starting with a
  `00 00 00 01` or `00 00 01` start code, or AVCC style
  length-prefixed NAL units. The length size comes from an avcC
  `codec_private` when one is present and is 4 bytes otherwise.
- `codec_private` may hold an avcC record, Annex B parameter sets, or
  nothing. When it holds nothing, the SPS and PPS must be in band in an
  Annex B sample.

Missing parameter sets, an SPS this file cannot read dimensions from,
or a sample that is neither valid Annex B nor a valid length-prefixed
walk returns `FC_ERR_UNSUPPORTED` or `FC_ERR_INVALID_FORMAT` without
loading MediaCodec. A NULL `data` pointer returns
`FC_ERR_INVALID_ARG` on both the stub and Android paths, as does a
nonzero `cp_len` with a NULL `codec_private`.

## NDK calls used

No NDK header is included. The Android branch opens
`libmediandk.so` with `dlopen` and resolves each entry point with
`dlsym`. If the library or any one symbol is missing, the load fails
as a whole and the function returns `FC_ERR_UNSUPPORTED`. The calls
resolved are the following.

Codec calls: `AMediaCodec_createDecoderByType`,
`AMediaCodec_configure`, `AMediaCodec_start`, `AMediaCodec_stop`,
`AMediaCodec_delete`, `AMediaCodec_dequeueInputBuffer`,
`AMediaCodec_getInputBuffer`, `AMediaCodec_queueInputBuffer`,
`AMediaCodec_dequeueOutputBuffer`, `AMediaCodec_getOutputBuffer`,
`AMediaCodec_releaseOutputBuffer`, and `AMediaCodec_getOutputFormat`.

Format calls: `AMediaFormat_new`, `AMediaFormat_delete`,
`AMediaFormat_setString`, `AMediaFormat_setInt32`,
`AMediaFormat_setBuffer`, and `AMediaFormat_getInt32`.

Argument types are declared locally in the file. In particular the
queue offset uses `long` to match `off_t` on Android ABIs, and
`AMediaFormat_getInt32` is read through an `int` return because the
NDK `bool` result comes back in the low bits of the same return
register. `AMediaCodec_getOutputImage` and AImage are not used. The
output is read through `AMediaCodec_getOutputBuffer` instead, which
is the older byte buffer path and is what keeps the minimum API level
down near where `AMediaFormat_setBuffer` landed.

## Configuration requirements

Configure is called with a NULL surface and NULL crypto object and
flags 0, so the decoder runs in byte buffer mode. The format carries
`mime` set to `video/avc`, plus `width` and `height` taken from the
SPS.

Width and height come from a small SPS reader local to
`fc_mediacodec.c`. It strips emulation prevention bytes, walks the
Exp-Golomb fields up to the picture size fields, skips scaling lists
when a high profile SPS carries them, and applies the frame crop
rectangle with the 4:2:0 progressive crop units of 2 by 2. It rejects
the stream as `FC_ERR_UNSUPPORTED` when the SPS uses a chroma format
other than 4:2:0, a separate colour plane, a bit depth other than 8,
or when `frame_mbs_only_flag` is 0. Interlaced pictures need the
field crop arithmetic and plain frame output handling that this local
reader deliberately does not do.

`AMediaFormat_setBuffer` supplies the codec specific data.

- `csd-0` is the SPS NAL unit in Annex B form, start code included.
- `csd-1` is the PPS NAL unit in Annex B form, start code included.

Both buffers are built by this file from whichever source supplied
the parameter sets. An avcC record sometimes stores its SPS and PPS
without the NAL header byte. When the first stored byte is not a
header for the expected type, the builder prepends a synthetic
`0x67` for the SPS or `0x68` for the PPS, so `csd-0` and `csd-1`
always carry full NAL units. Both parameter sets must be found.
Without a PPS there is nothing valid to put in `csd-1`, and the
function returns `FC_ERR_UNSUPPORTED` rather than configuring a
decoder that would fail later with a less clear error.

## Decode flow

One call creates one decoder. There is no session state kept between
calls.

1. Parameter sets are located, in this order: an avcC
   `codec_private`, Annex B parameter sets in `codec_private`, Annex B
   parameter sets in band in the sample, then NAL units of type 7 and
   8 found by walking a length-prefixed sample.
2. Dimensions are read from the SPS. Failure here returns
   `FC_ERR_UNSUPPORTED`.
3. The sample is prepared for the input buffer. An Annex B sample is
   queued as-is. A length-prefixed sample is rewritten with start
   codes before each NAL unit, and any parameter set the sample does
   not already contain is prepended in Annex B form. A sample larger
   than the codec input buffer is rejected rather than split, because
   this entry point queues exactly one access unit.
4. The codec is created, configured, and started.
5. The access unit is queued at timestamp 0. A best effort empty end
   of stream buffer follows it, so a decoder that waits for a flush
   before emitting output still produces the frame. Failure to queue
   that empty buffer is ignored.
6. Input and output buffers are dequeued with a timeout of 0 in
   bounded loops, 100 tries for input and 1000 tries for output, with
   a scheduler yield between tries. Output format change results are
   skipped and the output format is read after a frame arrives.
7. Stride, slice height, and colour format are read from the output
   format with `AMediaFormat_getInt32`. Stride is required. Slice
   height falls back to the picture height and colour format falls
   back to planar when the keys are absent.
8. The Y plane, then the U and V planes at half stride and half slice
   height, are copied out of the output buffer at the offset reported
   in the buffer info. A semiplanar colour format, values 21 and
   `0x7F000002`, returns `FC_ERR_UNSUPPORTED` because the planar copy
   below would read interleaved chroma as if it were planar. A buffer
   too short for the reported layout returns `FC_ERR_INVALID_FORMAT`.
9. Pixels are converted from limited range YUV 4:2:0 to RGB24 with
   the same BT.601 integer expansion the software H.264 decoder uses.
   The SPS VUI colour description is not read, so a BT.709 or
   full range stream will be converted with the wrong coefficients
   until colour reporting is added. That is a correctness gap to
   close during device validation, not a reason to hide the path.
10. The output buffer is released without rendering, the codec is
    stopped and deleted, both formats are deleted, temporary buffers
    are freed, and the library handle is closed. On every failure
    after the image exists it is destroyed and `*out` stays NULL.

Creating and deleting a codec per frame is slow. It is the simplest
correct shape for a single frame entry point, and it keeps failure
handling to one straight line cleanup path. Reusing a configured
decoder across frames belongs to a session oriented API, which this
internal entry point is not.

## Validation plan

Android CI has to prove this file before any flag flips. The plan is
a NDK job on an `aarch64` or `x86_64` emulator image plus one real
device, since hardware codecs are where the layout assumptions will
either hold or break.

1. Build the library with the NDK toolchain for both ABIs and confirm
   the file compiles warning free at the project warning level. Record
   the lowest API level the job builds for. `AMediaFormat_setBuffer`
   and the format accessors used here have been in the NDK since API
   21, so 21 is the expected floor, but the job should confirm it
   rather than trust this paragraph.
2. Decode a known Annex B IDR access unit with in band SPS and PPS.
   Check the image dimensions against the SPS, then compare pixels
   against `fc_h264_decode_frame` on the same bytes. Hardware decode
   of the same stream should land on the same samples, so the
   comparison can be tight, apart from the BT.601 conversion both
   sides share. State the largest allowed per channel error in the
   test when it is written.
3. Decode an MP4 style sample where the sample is length-prefixed and
   the SPS and PPS live only in an avcC `codec_private`. This covers
   the conversion to Annex B bytes, the `csd-0` and `csd-1` buffers,
   and the header synthesis cases.
4. Decode a cropped stream, for example a 1280 by 720 picture coded
   larger and cropped, and an odd sized stream. The output image must
   carry the cropped size from the SPS, not the coded size.
5. Fallback behaviour, in the same spirit as the `fc_accel` dispatch
   tests. On an image with no `video/avc` decoder, and on a build
   where `libmediandk.so` cannot be loaded, the function must return
   `FC_ERR_UNSUPPORTED` with `*out` NULL and must not crash. A NULL
   `data` argument must return `FC_ERR_INVALID_ARG`. A stream with no
   PPS anywhere must return `FC_ERR_UNSUPPORTED`.
6. Watch the output layout keys on the device run. If a device
   reports a colour format this file rejects, or reports stride and
   slice height that do not bound the buffer it hands out, that is a
   finding against the byte buffer assumptions in step 8 above and
   feeds straight into the AImage work below.

## Remaining steps

- Zero copy output through AImage. `AMediaCodec_getOutputImage`
  needs API 28 and an image reader or a callback driven path, but it
  reports the stride of each plane separately and removes the
  planar layout guess in `fc_mc_copy_yuv`. It also lets semiplanar
  flexible output be handled by reading each plane with its own
  stride instead of rejecting it.
- Other codecs. HEVC needs the `video/hevc` mime type plus VPS, SPS,
  and PPS handling from an hvcc record and a much larger SPS reader.
  VP9 under `video/x-vnd.on2.vp9` carries no parameter sets in the
  same form and needs its own configuration path. Both are new work,
  not mime string changes.
- Secure decoder flags. Configure currently passes flags 0. Widevine
  backed playback would need the secure flag and a crypto path, which
  is out of scope for still frame decode today.
- Colour reporting. Read the VUI colour description in the SPS, or
  the `color-standard` and `color-range` keys in the output format,
  and pick BT.709 or full range expansion to match. Until then the
  BT.601 limited range conversion is a known approximation.
- Probe and capability flags. Once a device run passes, the Android
  probe in `fc_platform_backends.c` should report the backend present
  when `AMediaCodec_createDecoderByType` succeeds for `video/avc`,
  and `fc_device.c` should set `supports_video_decode` for the
  operations this entry point actually covers.
- Session reuse and streaming. One codec per frame will not hold up
  for playback. A later API should keep a configured decoder alive,
  queue many access units, and drain output in order, instead of the
  create, decode, delete cycle used here.

## Verification on this host

The checks available here are narrow and are stated narrowly.

- The stub compiles clean with `gcc -Werror` at the project warning
  level, with and without `FC_GPU_ENABLED`.
- The Android branch compiles clean the same way when `__ANDROID__`
  is forced on the command line on this Linux host. The branch only
  uses `dlfcn.h` and `sched.h` beyond the project headers, so glibc
  accepts it. This proves the code parses and is warning free. It
  does not prove the local declarations match the NDK, and it says
  nothing about runtime behaviour.
- A small harness linked against the stub object under AddressSanitizer
  and UBSan calls the entry point with a valid buffer and with a NULL
  buffer. The first call returns `FC_ERR_UNSUPPORTED` with the output
  pointer NULL, the second `FC_ERR_INVALID_ARG`.
- A throwaway harness that includes the Android branch directly
  checks the parts that run before any codec is opened. The SPS
  dimension reader returns 128 by 96 for both the baseline and the
  high profile SPS fixtures from `tests/test_h264.c`, parameter set
  lookup reads the avcC fixture from the same test file, and the
  AVCC to Annex B sample builder produces a 42 byte access unit with
  the SPS prepended. That first run caught a real bug, an extra flag
  bit read after `frame_mbs_only_flag`, which is fixed.
- A cross compile was attempted with
  `clang --target=aarch64-linux-android -fsyntax-only` and fails at
  once because this host has no Android sysroot headers. Nothing
  Android specific was compiled. That check belongs to the Android
  CI job in the validation plan.

## Wave 6 additions

Three gaps from the remaining-steps list above were worked on. All of
it is inside the same Android branch. The Linux stub behaviour is
unchanged, and nothing here has run on a device.

### AImage output path (preferred when it resolves)

After `AMediaCodec_dequeueOutputBuffer`, the code now tries
`AMediaCodec_getOutputImage` first. The four symbols it needs
(`AMediaCodec_getOutputImage`, `AImage_getFormat`, `AImage_getPlane`,
`AImage_delete`) are resolved best-effort at load time; if any is
missing (pre-API-28 devices, older `libmediandk.so`), the path is
disabled and the existing byte buffer path runs unchanged.
`AImage_getNumberOfPlanes` is resolved opportunistically and only
consulted when present.

Only planar output is accepted: the format from `AImage_getFormat`
must be `AHARDWAREBUFFER_FORMAT_YCBCR_420_P`, all three planes must
resolve, every pixel stride must be 1, and each row stride must cover
its plane width. The planes are then converted by the same planar
converter the byte buffer path uses, and the `AImage` is deleted
immediately after the copy (or after rejection), before the output
buffer is released in the common cleanup. Any failure or mismatch
falls back to `AMediaCodec_getOutputBuffer` for the same output index.

Provenance risk on the format value: this file includes no NDK
headers, so the constant used for `YCBCR_420_P` is the literal 35
(0x23) from the AHardwareBuffer format numbering recorded for this
wave, not a value read from a header on the development host. The
plane count, pixel stride, and row stride checks above are the guard
rails: if the real value differs, the AImage path simply never
triggers and the byte buffer fallback handles the frame; if some
other format happened to carry the value 35, it still has to present
as three pixel-stride-1 planes with sane row strides before any byte
is read through it. The Android CI job should confirm the constant
against `<media/NdkImageFormat.h>` on the target API level and adjust
the literal if needed.

### HEVC support

The entry point now also accepts HEVC (`video/hevc`):

- Parameter sets are located in this order: Annex B VPS/SPS/PPS in
  `codec_private`, an hvcC record in `codec_private`, the existing
  avcC record, Annex B parameter sets in `codec_private` (H.264),
  Annex B VPS/SPS/PPS in band, Annex B SPS/PPS in band (H.264), then
  a length-prefixed walk tried as H.264 and then as HEVC (4-byte
  lengths). The hvcC trial only commits when VPS, SPS, and PPS were
  all found with header bytes matching their array types, which is
  what keeps an avcC record (also version 1) from being misread as
  hvcC; the avcC path then handles it as before.
- `csd-0` is the VPS followed by the SPS in Annex B form and `csd-1`
  is the PPS, mirroring how MediaCodec expects HEVC codec specific
  data. Length-prefixed HEVC samples are rewritten with start codes,
  prepending any of VPS/SPS/PPS the sample does not already carry, in
  that order.
- A compact HEVC SPS reader extracts the picture size: it walks
  `sps_video_parameter_set_id`, `sps_max_sub_layers_minus1`,
  `sps_temporal_id_nesting_flag`, and the full `profile_tier_level`
  skip (general profile block of 2+1+5+32+48 bits, level byte,
  per-sub-layer profile/level present flags, the reserved two-bit
  fields, and any sub-layer profile/level blocks), then the SPS id,
  chroma format, picture width and height, and the conformance
  window (2 by 2 units for 4:2:0). Streams that are not 4:2:0 8-bit
  are rejected the same way the H.264 reader rejects them.

### Colour reporting

Both SPS readers now continue past the crop fields on a best-effort
basis and capture the VUI colour description (`colour_primaries`,
`transfer_characteristics`, `matrix_coeffs`, `video_full_range_flag`)
when the stream carries one. For H.264 this is the short VUI prefix
(aspect ratio, overscan, then `video_signal_type_present_flag`). For
HEVC the reader additionally walks the fields between the crop and
the VUI (ordering info, coding block sizes, scaling list presence,
PCM, short-term reference picture sets, long-term reference pictures,
temporal MVP and strong intra smoothing flags); an explicit scaling
list stops that walk. A failure in this second pass never loses the
dimensions already read: the colour fields simply stay unspecified.

Conversion selection, shared by the AImage and byte buffer paths
through one per-pixel helper: `matrix_coeffs` 1 selects BT.709
coefficients, 0 (and every other or unspecified value) selects
BT.601; `video_full_range_flag` 1 selects the full-range expansion,
anything else limited range. The four coefficient sets match
`fc_h264_yuv_to_rgb_channel` in `src/video/fc_h264.c`. Unknown colour
therefore still converts as BT.601 limited, as before, but a stream
that declares BT.709 or full range in its SPS is no longer guaranteed
to be converted with the wrong matrix.

### Wave 6 verification on this host

- Locked compiles: `src/gpu/fc_mediacodec.c` compiles warning-free
  (-Werror at the project warning level) as the Linux stub, with
  `FC_GPU_ENABLED`, and with `-D__ANDROID__` forced, which compiles
  the Android branch against glibc's `dlfcn.h`/`sched.h`. As before,
  the forced compile proves syntax and warnings only; it does not
  prove the local declarations match the NDK, and nothing ran
  against a real codec.
- `tests/test_gpu_mediacodec.c` (new) encodes the Linux stub
  contract: NULL `data`/`out` -> `FC_ERR_INVALID_ARG`, garbage and
  H.264/HEVC-shaped samples -> `FC_ERR_UNSUPPORTED`, `*out` NULL
  throughout, and unchanged live allocation counters across repeated
  calls. It passes under AddressSanitizer and UBSan.
- A throwaway harness in `/tmp` that includes the Android branch
  directly, fed with ffmpeg-generated 160 by 120 streams (libx264 and
  libx265, Annex B and MP4): both SPS readers report 160 by 120; the
  avcC and hvcC records extracted from the MP4 files route to the
  right codec (the hvcC trial rejects the avcC record and falls
  through); the HEVC `csd-0` begins with the VPS Annex B unit and
  `csd-1` with the PPS; length-prefixed samples convert back to
  Annex B with parameter sets prepended where missing. With
  BT.709/full-range metadata requested from the encoders, both
  readers capture primaries 1, transfer 1, matrix 1, full range 1;
  the default encodes capture unspecified, and the per-pixel helper
  reproduces the four `fc_h264.c` coefficient sets exactly on a
  checked sample.

## Wave 7 additions

Wave 7 audited the wave 6 Android branch against the AOSP headers and
the Android MediaCodec reference. The audit fetched those sources
over the network. This host still has no NDK and no device, so every
change below is compile-checked and stub-checked only. Several wave 6
details were wrong against the real headers. They are fixed here and
listed plainly, because they would have mattered on a first device
run.

### Format constant and AImage typedef audit

Verdict on the value. `AIMAGE_FORMAT_YUV_420_888` is 0x23 in
`NdkImage.h`. The current `android/hardware_buffer.h` calls the same
value `AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420`, and
`HAL_PIXEL_FORMAT_YCBCR_420_888` is also 35. Wave 6 used the older
name `YCBCR_420_P` for the literal 35. The number was right, the name
was stale, so the macro is now `FC_MC_FORMAT_YUV_420_888`.

Verdict on the typedef premise in the wave 7 brief. There is no
uint64 format type here. `AImage_getFormat` takes an `int32_t *` out
parameter in `NdkImage.h`, which is what wave 6 already had. The
uint64 field in `AHardwareBuffer_Desc` is `usage`. Its `format`
field is uint32_t. So the typedef stays `int32_t *` and only the
comment changed.

The acceptance logic stands, and the header text explains why it has
to. Format 35 is the flexible YUV 420 format. It can describe planar
or semiplanar buffers. `NdkImage.h` guarantees the Y pixel stride is
1 and the U/V strides match each other, but U/V may sit interleaved
in one buffer at pixel stride 2. The code accepts format 35 only
with three planes, pixel stride 1 on every plane, row strides
covering the picture, and plane data lengths covering every row the
converter reads. Semiplanar images fall through to the byte buffer
path and then to the CPU.

Two invented symbols surfaced while checking this. Wave 6 resolved a
combined `AImage_getPlane` call. No such symbol exists in
`NdkImage.h`. The real calls are `AImage_getPlaneData`,
`AImage_getPlaneRowStride`, and `AImage_getPlanePixelStride`. The
code now resolves and uses those three. Wave 6 also resolved
`AMediaCodec_getOutputImage`. The master `NdkMediaCodec.h` declares
no such function. `getOutputImage` is a Java MediaCodec method. The
probe stays in place and is harmless, since a missing symbol just
disables the path, but on a stock `libmediandk.so` this path will
never run. Real NDK image output needs an `AImageReader` surface
configured as the decoder output. That is a bigger restructure and
wave 7 does not do it. Until then the byte buffer path is the only
operative one, and the remaining steps below say so.

### Other ABI fixes found in the same audit

`AMediaCodecBufferInfo` in `NdkMediaCodec.h` is two int32 fields, an
int64, and a uint32. Wave 6 mirrored it as `long` plus `size_t`.
On LP64 Android that is a different layout, and the callee would
have written offset and size into the low half of the mirrored
`long offset` field. The mirror now matches the header field for
field. Only `offset` is read. The other three fields stay unread on
purpose so the layout matches. Tidy warnings about those unread
fields are expected.

`AMediaFormat_setString`, `AMediaFormat_setInt32`, and
`AMediaFormat_setBuffer` return void in `NdkMediaFormat.h`. Wave 6
typed them as returning a status and tested the result, which read
a register the callee never sets. The typedefs and call sites now
match the void signatures. There is nothing to check per key, so a
bad format fails at `configure` instead.

### Output format keys and colour whitelist

The byte buffer path reads `stride`, `slice-height`, and
`color-format` from `AMediaCodec_getOutputFormat`. Wave 7 pre-loads
SPS fallbacks before each `AMediaFormat_getInt32` call. Absent
`stride` now falls back to the picture width instead of failing at
once, and absent `slice-height` falls back to the picture height as
before. The risk is real and worth stating. A device that pads its
rows but omits a key will be read at the wrong pitch. The output
will be wrong, not unsafe, since the needed-bytes check still bounds
reads to the output buffer. An absent `color-format` gets no such
fallback. It stays at the -1 sentinel and is rejected.

Colour acceptance is now a whitelist instead of a blocklist. Wave 6
rejected only values 21 and one vendor RGB value and treated every
other layout as planar. The copy accepts 19, which is
`COLOR_FormatYUV420Planar` in the Android MediaCodec constants, and
6, the OMX planar value some stacks surface. Value 6 also means
16-bit RGB565 in the Android namespace, so that acceptance carries
an ambiguity only a device run can settle. Flexible
`COLOR_FormatYUV420Flexible` (0x7F420888), semiplanar 21 and
packed-semiplanar 39, the QCOM and TI semiplanar vendor values,
packed-planar 20, and every 4:2:2 or 4:4:4 format are rejected on
the byte buffer path. A flexible buffer can be accepted only on the
AImage path, where per-plane pixel strides prove planarity. Most
modern devices report the flexible format, so expect this path to
return `FC_ERR_UNSUPPORTED` on many of them until the AImageReader
work happens. That is the safe failure.

### Dequeue loops

Both dequeue calls took timeout 0 and busy-yielded, 100 tries for
input and 1000 for output. They now pass a 10000 microsecond timeout
to the codec and let it block. Input gets at most 10 attempts, the
best-effort end-of-stream probe gets 1, and output gets at most 100
attempts, about one second in total. Output results -1, -2, and -3
(try again, format changed, buffers changed) retry within that
bound. Anything else stops at once. Exhaustion returns
`FC_ERR_UNSUPPORTED` as before, but now the bound is in wall-clock
terms a reader can reason about. The `sched.h` include went away
with the yields.

### HEVC codec specific data

The Android MediaCodec reference has a codec specific data table.
For H.265 HEVC it lists one buffer. Buffer 0 holds VPS plus SPS plus
PPS, each starting with a `00 00 00 01` start code. Buffers 1 and 2
are not used. Wave 6 put VPS plus SPS in `csd-0` and the PPS alone
in `csd-1`, copying the H.264 shape. The builder now concatenates all
three parameter sets into `csd-0` and the format carries no `csd-1`
for HEVC. H.264 `csd-0` and `csd-1` are unchanged.

The uncertainty left is narrow. The table is the documented
contract, and this code follows it. No device run has confirmed
that every vendor HEVC decoder accepts exactly this shape, and some
may tolerate the old split. If a device rejects HEVC configure
while H.264 works, this layout is the first thing to check there.

### VUI colour bounds

Both SPS readers capture colour through the same bounds-checked bit
reader used for dimensions. Every read checks the bit position
against the stripped RBSP length before touching a byte, and the
Exp-Golomb reader caps its leading-zero count, so the VUI walk
cannot read past the parameter set. A failed read stops the walk
and keeps the dimensions already read, with whatever colour fields
completed before the failure. Two details changed in wave 7. The
H.264 reader now resets the colour struct on entry, matching the
HEVC reader, so a truncated SPS cannot leak a stale result to a
direct caller. The HEVC walk still stops at an explicit scaling
list, as wave 6 documented. That leaves colour unspecified rather
than guessed.

### Wave 7 verification on this host

- Locked compiles, all through
  `flock /tmp/framecore-wave4.lock -c '...'`: gcc and clang at the
  project warning level with `-Werror`, as the stub, with
  `FC_GPU_ENABLED`, with `-D__ANDROID__` forced, and with both
  macros. All clean. The forced compiles use glibc headers, so they
  prove syntax and warnings for the Android branch. They do not
  prove the local declarations match a given NDK build.
- `fc_gpu_mediacodec` from a CMake build with
  `FC_SANITIZERS=address,undefined`: all stub checks pass.
- A throwaway harness in `/tmp` that includes the Android branch
  directly, run under AddressSanitizer and UBSan against the CMake
  library: the BufferInfo mirror is 24 bytes with fields at offsets
  0, 4, 8, and 16. The HEVC CSD builder emits VPS, SPS, and PPS start
  codes in order in one buffer, with the expected total length. The
  H.264 CSD builders still emit SPS in `csd-0` and PPS in `csd-1`.
  A truncated H.264 SPS resets the colour fields. The byte copy
  accepts colour formats 19 and 6 and rejects 21, the flexible
  value, packed-planar 20, and the absent-key sentinel -1.
- `clang-tidy` with bugprone, performance, and portability checks on
  the forced-Android config reported nothing. No cppcheck binary is
  installed on this host, so the wave 6 cppcheck pass was not rerun.
  The two unread-member groups, BufferInfo and the captured-but-
  unused colour primaries and transfer fields, carry comments
  explaining why they stay.

### Remaining Android verification steps

1. Build with a real NDK for arm64-v8a and x86_64. Confirm the local
   declarations in this file against that NDK's `NdkMediaCodec.h`,
   `NdkMediaFormat.h`, and `NdkImage.h`. The BufferInfo layout and
   the void setters are the corrections most worth re-checking,
   along with the absence of `AMediaCodec_getOutputImage`.
2. On one device, decode a known H.264 IDR and a known HEVC IDR.
   Log the output format keys the device actually reports. That log
   settles whether stride and slice-height arrive, which colour
   format byte buffers carry, and whether value 6 ever appears.
3. Compare decoded pixels against the software decoders on the same
   bytes. Include a BT.709 stream and a full-range stream so the VUI
   selection gets exercised, plus odd-sized and cropped streams.
4. Check HEVC configure with the single-buffer CSD. If a vendor
   decoder refuses it, record the device and the error before trying
   the wave 6 split layout again.
5. Decide the AImageReader surface path. It is the only route to
   zero-copy output and to flexible-format devices, which the byte
   path now rejects. It needs async surface handling in a session
   shaped API, so it belongs with the streaming work already listed
   above, not in this single-frame entry point.

## Wave 9 additions

Wave 9 is the completeness pass on the wave 7 state. Nothing here has
run on Android. The host checks are the forced `__ANDROID__` compiles,
the stub test under sanitizers, a throwaway harness in `/tmp` that
includes the Android branch directly, and a clang-tidy run. Sections
above that this one replaces say so where they conflict. In
particular the wave 7 closing item 5 above deferred the AImageReader
path to a later session API. Wave 9 implements a gated version inside
this single-frame entry point instead, and item 5 is superseded.

### Output format picks and copy bounds

The byte buffer path now picks stride and slice height in tiers, per
dimension. First choice is the explicit output-format key (`stride`,
`slice-height`). Second choice is the `width` or `height` key from the
same output format. Last choice is the SPS picture size. The picks
live in one helper, `fc_mc_pick_output_dims`, and presence is recorded
separately for each key. A reported value of zero or less falls
through to the next tier instead of poisoning the layout. The output
format is still read after a frame arrives, when the codec has updated
it since configure. The risk from wave 7 stays. A `width` key that
reports display width while rows are padded wider, on a device with no
`stride` key, reads rows at the wrong pitch. The pixels are wrong, the
reads stay in bounds.

Bounds changed in two ways. The read window is now
`AMediaCodecBufferInfo.size` bytes starting at `info.offset`, checked
against the whole allocation `AMediaCodec_getOutputBuffer` reports.
Wave 7 bounded reads by the allocation size. A codec that reports a
smaller valid size than its allocation now wins. Inside the copy,
each plane ends at `(rows-1)*row_stride + cols`, because the converter
reads `width` bytes on the last picture row, not a full stride of
padding. Wave 7 required the full padded plane extents. The U and V
plane base offsets still sit at the full `stride*slice_height` and
`uv_stride*uv_height` positions, and the copy checks the Y, U, and V
end offsets against the window before any pointer arithmetic runs on
them. All offset math is 64-bit until those checks pass. A buffer with
no tail padding after the last read byte now passes when the plane
offsets it implies still fit. A buffer that ends inside a plane the
converter reads still returns `FC_ERR_INVALID_FORMAT`.

### EOS after the first output timeout

Waves 6 and 7 queued an empty end-of-stream buffer right after the
access unit, in one 10 ms input probe, and ignored failure. Wave 9
moves that queue. The EOS buffer (size 0, flags
`AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM`, value 4) is queued only after
the first dequeue that returns -1 (`TRY_AGAIN_LATER`). A decoder that
emits output promptly never sees EOS. A decoder that waits for a flush
gets EOS after about 10 ms and then has the rest of the bounded output
attempts to produce the frame. Format-changed (-2) and
buffers-changed (-3) results do not trigger EOS, since they are not
timeouts. EOS gets one attempt. If no input buffer is free at that
moment, EOS is skipped and output attempts continue without a second
try. If the attempts run out with no output, the call returns
`FC_ERR_UNSUPPORTED` and the caller keeps its CPU path, as before.

### HEVC codec specific data, uncertainty kept open

The code keeps the wave 7 layout. Android's MediaCodec reference table
lists one HEVC buffer, `csd-0` holding VPS, SPS, and PPS in Annex B
form, with `csd-1` and `csd-2` unused. H.264 keeps `csd-0` as SPS and
`csd-1` as PPS.

A split layout also circulates in descriptions from memory, `csd-0`
holding VPS and SPS with `csd-1` holding the PPS, mirroring H.264.
That was the wave 6 layout, and some vendor notes describe HEVC that
way. Both shapes cannot be the one documented contract. The reference
table is the primary source, so the code follows it. No device run on
this host settles what each vendor decoder accepts. A split-layout
retry is not implemented. A failed configure leaves codec state that
this code does not trust, so a retry means creating a fresh codec and
configuring it with the other layout. That experiment belongs on a
device, and the existing code comment at the HEVC CSD builder records
it as the first thing to try if a device rejects HEVC configure while
H.264 works.

### AImageReader surface path

Wave 9 implements the surface path, gated on symbol resolution. Real
signatures from `NdkImageReader.h` in the AOSP tree differ from the
names in the wave 9 brief, and the code follows the header:

- `AImageReader_newWithUsage(width, height, format, usage, maxImages,
  AImageReader **reader)` returns a status and fills an out parameter.
  It does not return the reader. Available from API 26.
- `AImageReader_new(width, height, format, maxImages, AImageReader
  **reader)` is the older creator, from API 24. The code tries
  `newWithUsage` first and falls back to `new` when that call fails.
- `AImageReader_getWindow(reader, ANativeWindow **window)` is the NDK
  getter. There is no `AImageReader_getSurface` in the NDK. That name
  is the Java `ImageReader` method. The window belongs to the reader.
  The code never releases it directly. Deleting the reader releases it.
- `AImageReader_acquireLatestImage(reader, AImage **image)` returns
  `AMEDIA_IMAGEREADER_NO_BUFFER_AVAILABLE` while no frame is queued.
  The header states `maxImages` must be at least 2 for this call to
  drop older images as documented. The code passes 3.
- The five entry points live in `libandroid.so`. The `AImage_*` plane
  calls live in `libmediandk.so`, as before. Wave 9 resolves the plane
  calls independently of `AMediaCodec_getOutputImage`, since the
  surface path needs the plane calls and not that probe, which no
  stock `libmediandk.so` is expected to export.

Usage is `AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN` (value 3). The header
usage table allows CPU-read usage for non-private formats, which
includes YUV_420_888, and states that passing CPU_READ_OFTEN equals
calling `AImageReader_new` with the same arguments.

Flow, when every surface symbol resolved and the plane calls resolved:

1. Create the reader at the SPS picture size, format 35
   (`AIMAGE_FORMAT_YUV_420_888`), usage above, `maxImages` 3. Get its
   window. Any failure deletes a partial reader and configure runs
   with a NULL surface, in plain byte buffer mode as in waves 6 and 7.
2. Configure the codec with the window as its output surface, then
   start, queue the access unit, and dequeue output with the same
   bounded loop and the same EOS rule as the byte path.
3. Release the dequeued output with render=1. That hands the frame to
   the reader's window. Poll `acquireLatestImage` for at most 100
   tries, sleeping 10 ms between tries with `nanosleep`. A listener
   callback on a reader thread would be the session-API shape. This
   entry point has no session and no thread to hand the frame to, so
   bounded polling is the whole design. It has one second to work.
4. Copy the acquired image through `fc_mc_copy_aimage`, a helper the
   surface path and the `getOutputImage` probe now share. It accepts
   only format 35 with three planes at pixel stride 1, row strides
   covering each plane width, and plane data lengths covering the
   last-row byte ends. When `AImage_getWidth` or `AImage_getHeight`
   resolved, a reported size that differs from the SPS size is
   rejected. A producer can override the reader's requested size by
   queueing buffers of another size to its window, so plane row
   strides alone do not prove the image matches the picture.
5. Delete the `AImage` right after the copy or the rejection. Cleanup
   stops and deletes the codec before deleting the reader, because
   the reader owns the window the codec was configured with. A flag
   set before the render release stops the common cleanup from
   releasing the same output index twice. Both library handles close
   at the end.

Two limits are worth stating plainly. Once a surface is configured
there is no byte buffer fallback for that frame. The rendered output
landed in the reader, not in a buffer the codec can hand back. A
rejected layout or a poll that runs out returns
`FC_ERR_UNSUPPORTED` and the CPU path runs the frame instead. And the
surface path does not make semiplanar output readable. A flexible
format image with interleaved chroma at pixel stride 2 fails the same
plane check as before. What the surface path buys is the devices whose
byte buffers report only the flexible format, where the image still
presents as three planes.

### Tidy, forced Android

A clang-tidy run with the repo `.clang-tidy` config and `-D__ANDROID__`
forced reported 32 warnings after the wave 9 fixes. None of them fall
in code this wave wrote or moved, except the `fc_image_create` call
that moved into `fc_mc_copy_aimage`, which the include fix below
clears. The remaining 32 are pre-existing sites the wave 7 run did not
count because it used a narrower check set: 19
`bugprone-multi-level-implicit-pointer-conversion` notices in the
untouched required-resolve block and in `fc_mc_resolve` itself, and 13
`clang-analyzer-security.insecureAPI` notices on known-size `memcpy`
and `memset` calls elsewhere in the file. The tree carries per-line
suppress-code for the second class in other files. This file has none,
and wave 9 does not add any.

Fixes that landed in wave 9 edited regions: every resolve call wave 9
touched or added now passes `(void *)&field`, which clears the
multi-level notices on those lines, and the file now includes
`framecore/fc_error.h` and `framecore/fc_image.h` directly instead of
relying on `fc_accel_internal.h` to pull them in, which clears the 14
`misc-include-cleaner` notices the pre-wave-9 file produced. The two
unread `AMediaCodecBufferInfo` fields stay unread on purpose. They
keep the struct layout exact, the comment on the mirror says so, and
`size` is read as of this wave, which leaves two fields instead of
three. The captured colour primaries and transfer fields stay unread
for the reason their comment states. No cppcheck run was recorded for
this wave.

### Wave 9 verification on this host

- Locked compiles through `flock /tmp/framecore-wave4.lock -c '...'`,
  at `-std=c11` with `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2
  -Wconversion -Wsign-conversion -Werror`: gcc and clang, as the stub,
  with `FC_GPU_ENABLED`, with `-D__ANDROID__` forced, and with both
  macros. All clean. The forced compiles use glibc headers, so they
  prove syntax and warnings for the Android branch. They do not prove
  the local declarations match a given NDK build, and nothing ran
  against a codec, a reader, or a device.
- A CMake build in `/tmp` with `FC_SANITIZERS=address,undefined` and
  `FC_WERROR=ON`: the `fc_gpu_mediacodec` stub test passes, including
  the four wave 9 append checks (samples with a `codec_private`
  argument and a zero-length sample with one still follow the stub
  contract).
- A throwaway harness in `/tmp` that includes the Android branch
  directly, linked against the sanitizer build: 17 checks pass. The
  dimension picker takes explicit keys over `width`/`height` keys over
  SPS sizes, and a non-positive explicit value falls through a tier.
  The byte copy accepts a buffer that ends exactly at the computed V
  plane end (86 bytes in the fixture, where the wave 7 full-plane
  total was 96), rejects one byte less, and rejects a window covering
  only the Y plane. Colour formats 21 and -1 stay rejected. A fake
  API records the EOS queue as size 0 with flag 4, and records no
  queue when no input buffer is free. A fake planar AImage copies,
  and the same image at pixel stride 2 is rejected. The HEVC builder
  still emits VPS, SPS, and PPS start codes in order in one buffer.
- clang-tidy as described above: 32 warnings, all on pre-existing
  lines outside wave 9 edits.

### Remaining device verification steps

1. Build with a real NDK for arm64-v8a and x86_64 at the lowest
   supported API level. Check the local declarations against that
   NDK's `NdkMediaCodec.h`, `NdkMediaFormat.h`, `NdkImage.h`, and
   `NdkImageReader.h`. The out-parameter creators, `getWindow`, and
   the API 26 gate on `newWithUsage` are the items most worth
   rechecking. Record whether the API floor moves.
2. On one device, decode a known H.264 IDR and a known HEVC IDR on
   the byte path. Log which output-format keys arrive, which tier the
   picker used, the reported `info.size` against the allocation size,
   and the colour format. That log settles whether the width and
   height tier ever fires in practice.
3. Find or make a stream and device where the decoder emits nothing
   until EOS. Confirm the frame arrives inside the remaining attempts
   after the EOS queue, and that a decoder which emits promptly is
   unaffected by the moved EOS.
4. Exercise the surface path on the same device. Confirm reader
   creation with CPU_READ_OFTEN usage at format 35, measure the delay
   from render release to `acquireLatestImage` success against the
   one-second poll bound, and log plane pixel strides and reported
   image sizes. A device whose surface images come back semiplanar
   should return `FC_ERR_UNSUPPORTED` with no crash and no double
   release.
5. Check HEVC configure with the all-in-one CSD. If a vendor decoder
   refuses it while H.264 works, record the device and error, then try
   the split layout on a fresh codec as a device-only experiment
   before changing the committed layout.
6. Compare decoded pixels against the software decoders on the same
   bytes across both paths. Include BT.709 and full-range streams,
   cropped streams, and odd sizes. State the allowed per-channel
   error in the test when it is written.
7. Keep the probe and capability flags off until steps 1 to 6 pass on
   at least one device. Nothing in wave 9 changes
   `fc_platform_backends.c` or `fc_device.c`.

## Wave 10 additions (final audit pass)

Wave 10 is an audit pass over the wave 9 state plus one implemented
fallback. Only `src/gpu/fc_mediacodec.c` changed in code. Nothing
here has run on Android: verification was locked compile-only checks
on this host (see the end of this section), per the pass rules. Test
files were not touched and no tests were executed.

### AImageReader lifecycle audit

Verdict: creation arguments and teardown order were already correct;
one partial-creation hardening was added.

- Format argument. Both creators receive the literal format value 35
  (`FC_MC_FORMAT_YUV_420_888`, the `AIMAGE_FORMAT_YUV_420_888` /
  `AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420` numbering wave 7 checked
  against the AOSP headers; it is not a separate planar-only format,
  which is why the plane checks in `fc_mc_copy_aimage` exist).
  `AImageReader_newWithUsage` is called as `(width, height, format,
  usage, maxImages, &reader)` with usage
  `AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN` (3) and `maxImages` 3, and
  the fallback `AImageReader_new` as `(width, height, format,
  maxImages, &reader)`, matching the `NdkImageReader.h` signatures
  recorded in the wave 9 typedef comments. `maxImages` 3 satisfies
  the header requirement of at least 2 for `acquireLatestImage`.
- Window ownership. `AImageReader_getWindow` returns the reader's
  `ANativeWindow` borrowed by the caller. The code never resolves or
  calls `ANativeWindow_acquire` or `ANativeWindow_release` anywhere,
  so the pairing is balanced at zero on both sides: the reader owns
  the window and `AImageReader_delete` is what releases it. There is
  no leak to fix and no reference-count imbalance to unwind.
- Surface lifetime and teardown order. A codec configured with a
  surface must not outlive that surface, and this code satisfies the
  stronger ordering: in the shared `done` cleanup the codec is
  stopped and deleted before the reader is deleted, on success and
  on every failure path. The wave 10 HEVC retry below preserves the
  same order (failed codec deleted before the fresh codec is
  configured with the same window; final cleanup still deletes the
  codec before the reader).
- Partial creation. One real gap was found and fixed: if
  `newWithUsage` failed after producing a partial reader, the
  fallback `AImageReader_new` call would overwrite the out pointer
  and leak it. A non-NULL reader left by a failed first creator is
  now deleted before the fallback runs. The existing branch that
  deletes a reader when `getWindow` fails (or yields NULL) is
  unchanged.

### acquireLatestImage poll audit

Verdict: correct, unchanged.

`AImageReader_acquireLatestImage` has no blocking variant, so the
surface path polls it: at most 100 tries with a 10 ms `nanosleep`
between tries (about one second), in `fc_mc_sleep_10ms`. `nanosleep`
is declared through `<time.h>` under the file's
`_POSIX_C_SOURCE 200809L` feature macro, which bionic provides; the
NDK build in the remaining steps should still confirm the
declaration on the lowest supported API level. An interrupted sleep
simply polls again; the bound is on tries, so the wall-clock total
can only shrink under signals, never grow past the try count.
Stale-frame handling is the API's own: `acquireLatestImage` discards
older queued images internally and hands back only the latest one.
The returned image is deleted immediately after its planes are
copied or rejected, with the `done` cleanup as a backstop, so no
acquired image is retained or leaked on any path out of the poll.

### Output format re-query after FORMAT_CHANGED

Verdict: pass, no stale-cache bug; no code change beyond an audit
comment at the fetch site.

The dequeue loop fetches and caches nothing. A `-2`
(`AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED`) or `-3` result only
retries within the bound. The single `AMediaCodec_getOutputFormat`
fetch in the byte buffer path happens after a successful dequeue,
which is necessarily after any format-change notification the loop
consumed, and the dimension picker reads that fresh format. If the
loop exhausts after a `-2`, the byte path is never entered and no
pre-change dimensions are used. The surface and probe paths do not
read byte-buffer dimensions at all.

### EOS flag value

Verdict: keep 4. The `AMediaCodecBufferInfo` flag constants in
`NdkMediaCodec.h` are `AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG` = 1,
`AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM` = 4, and
`AMEDIACODEC_BUFFER_FLAG_PARTIAL_FRAME` = 8. The code's
`FC_MC_BUFFER_FLAG_END_OF_STREAM` (4u) matches, and only the EOS
flag is used. A comment at the define now records all three values
so the 4 is traceable instead of looking guessed; confirming the
literals against a real NDK header is still on the device list.

### HEVC split-csd fallback (implemented)

Wave 9 documented the vendor-variance risk and deliberately did
not implement a retry. Wave 10 implements it, bounded to exactly
one retry:

- Trigger: HEVC only, and only when the first `configure` (with the
  documented all-in-one `csd-0` = VPS+SPS+PPS) returns failure.
  H.264 configure failure still returns `FC_ERR_UNSUPPORTED` at
  once, as before.
- Split buffers: a new builder, `fc_mc_build_csd_hevc_vps_sps`,
  concatenates VPS then SPS in Annex B form into the retry
  `csd-0`; the PPS alone goes into `csd-1` through the existing
  `fc_mc_build_csd`, with the same synthetic-header handling as
  H.264. The all-in-one builder is unchanged and remains the first
  choice, per the Android MediaCodec reference table.
- Fresh instance: the failed codec and its format are deleted, a
  new decoder is created for the same mime type, a new format is
  built (`mime`, `width`, `height`, split `csd-0`/`csd-1`), and
  `configure` runs once more with the same surface-or-NULL and
  flags 0. The reader and its borrowed window stay alive across
  the retry; the failed codec never started, so no frame is queued
  to the window before the fresh configure. The library handles
  stay open throughout (they close only in `done`), so the fresh
  codec uses the same resolved entry points.
- Failure handling: a split-buffer allocation failure returns that
  build status through the common cleanup; failure to create the
  fresh codec or format, or a second configure failure, returns
  `FC_ERR_UNSUPPORTED` and the caller keeps its CPU path. There is
  no loop and no third attempt. A retry also happens when configure
  failed for a non-csd reason (for example a bad surface); it costs
  one extra create/configure pair and then gives up the same way.
- Success flows into the common start/dequeue/copy path exactly
  once. Split buffers are freed in `done` alongside `csd0`/`csd1`,
  and the second format replaces the first as the cleanup's format
  handle, so nothing is double-deleted or leaked by the retry.

### Tidy, forced Android

The `(void *)` cast pattern wave 9 applied to its new resolves is
now extended to the untouched required-resolve block in
`fc_mc_load` and to the `memcpy` source in `fc_mc_resolve` itself.
Those 19 `bugprone-multi-level-implicit-pointer-conversion`
warnings are gone. The remaining tidy output on the forced-Android
config is the same 13 `clang-analyzer-security.insecureAPI`
notices on `memcpy`/`memset` calls whose sizes are known at the
call site (`sizeof` destinations, or `input_len` already checked
against the codec input capacity), documented in wave 9 and left
as-is; `memset_s`/`memcpy_s` are not available across the supported
Android API floor. No new warnings appeared in the wave 10 code:
a post-change clang-tidy run reports 13 warnings, all in that
class, none on a line this wave wrote.

### Wave 10 verification on this host

- Locked compiles through `flock /tmp/framecore-wave4.lock -c '...'`,
  at `-std=c11` with `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2
  -Wconversion -Wsign-conversion -Werror`: gcc and clang, as the
  stub, with `FC_GPU_ENABLED`, with `-D__ANDROID__` forced, and with
  both macros. All clean. These are compile-only checks against
  host headers; they prove the Android branch parses warning-free
  and say nothing about NDK signature agreement or runtime
  behaviour. No tests were run and no benchmarks were executed in
  this pass, per its rules.
- clang-tidy with the repo `.clang-tidy` config and `-D__ANDROID__`
  forced, also under the lock, before and after: 32 warnings before
  (19 multi-level, 13 insecureAPI), 13 after (all insecureAPI, as
  described above).

### Remaining device verification steps (wave 10 list)

1. Build with a real NDK at the lowest supported API level. Confirm
   the local declarations against that NDK's headers, now including
   the `NdkImageReader.h` creator argument order and API 26 gate,
   the `AMediaCodecBufferInfo` flag literals (1/4/8), and
   `nanosleep` availability under bionic at the API floor.
2. Exercise the surface path on a device: reader creation at format
   35 with CPU_READ_OFTEN usage and `maxImages` 3, the borrowed
   window model (no window release by this code, no crash on
   codec-then-reader teardown), and the `AImageReader_new` fallback
   when `newWithUsage` is unavailable.
3. Measure render-release to `acquireLatestImage` success against
   the roughly one-second poll bound, and confirm stale frames are
   discarded by the API with the returned image deleted by this
   code (no growing queue, no leak across repeated frames).
4. On a stream/device that emits `INFO_OUTPUT_FORMAT_CHANGED`,
   log the output format keys before and after and confirm the
   byte path's post-output fetch sees the new dimensions.
5. HEVC vendor matrix: for each device, record whether the
   all-in-one `csd-0` configures, or configure fails and the split
   retry on the fresh codec succeeds, or both fail and the call
   returns `FC_ERR_UNSUPPORTED`. The fallback should make the
   middle case work without any layout change here; a device in
   the last case is a finding, not a crash.
6. Confirm the EOS-after-first-timeout behaviour on a decoder that
   waits for a flush, compare decoded pixels against the software
   decoders on both paths (including BT.709, full-range, cropped,
   and odd-sized streams), and only then consider flipping the
   probe and capability flags in `fc_platform_backends.c` /
   `fc_device.c`, which this pass does not touch.

## Wave 11 additions (MediaCodec deepening)

Wave 11 audited five points on the wave 10 state: the surface
configure call, the reader queue with EOS, the `ANativeWindow`
lifetime, the `AMediaCodecBufferInfo.offset` use, and the forced
Android tidy output. All five verdicts below are pass. No behaviour
changed. The only code edits are four audit comments in
`src/gpu/fc_mediacodec.c`, one at each site a reviewer would check.
Nothing here has run on Android. Verification was locked
compile-only checks on this host, described at the end of this
section. No tests were executed and no benchmarks were run.

### Surface configure and codec specific data

Verdict: correct ordering, no change beyond a comment at the
configure site.

The reader is created and its window fetched before the format is
filled in and before `AMediaCodec_configure` runs. The format then
carries `mime`, `width`, and `height`, plus `csd-0` and, for H.264,
`csd-1`. The configure call passes that format with the window as
the surface argument, or NULL when the reader attempt failed:

```
api.configure(codec, format, use_surface ? surface : NULL, NULL, 0u)
```

That is the right shape. Codec specific data belongs in the format
in both output modes. A non-NULL surface switches only the output
side to surface rendering. The input side stays in byte buffer
mode, with `dequeueInputBuffer`, `getInputBuffer`, and
`queueInputBuffer`, whether or not a surface is configured. There
is no separate buffer-mode configure call to drift out of sync
with the surface one. The HEVC split retry builds the same format
shape on a fresh codec and format, and passes the same
surface-or-NULL argument, so the audit covers both configure
sites with one comment.

### Reader queue, EOS flush, and acquireLatestImage

Verdict: correct for a single frame, no change beyond a comment on
the EOS helper.

Both reader creators receive `maxImages` 3. The header rule behind
that value is that `acquireLatestImage` needs at least 2 to drop
older images as documented. One rendered frame fits in a queue of
3 with room to spare. The queue depth does not limit codec input
buffers. Those are codec-owned byte buffers on a separate count,
so `maxImages` says nothing about how many access units the codec
accepts.

Some hardware decoders hold output frames for reorder before
emitting any of them. A single access unit into such a decoder
can sit until a later unit arrives or the stream ends. This entry
point queues one access unit, so the end-of-stream buffer is what
flushes it. The EOS queue sits on the dequeue loop shared by both
output modes. It fires after the first output timeout (-1), one
attempt, size 0, flags `AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM`
(4). The input side is byte buffers in both modes, so feeding an
empty EOS input buffer works the same way when output goes to the
surface. Only after output arrives does the surface branch release
the buffer with render=1 and poll `acquireLatestImage`, at most
100 tries with a 10 ms sleep between tries.

Two limits stay as they were. EOS gets one attempt with one input
try. If no input buffer is free at that moment, EOS is skipped,
output attempts continue, and exhaustion returns
`FC_ERR_UNSUPPORTED` for the CPU fallback. And the reader poll
gets about one second in total. Whether that is enough on a slow
device is a measurement for the device runs below, not something
this host can settle.

### ANativeWindow lifetime

Verdict: balanced at 0/0, no change beyond a comment at the
getWindow site.

`AImageReader_getWindow(reader, ANativeWindow **window)` hands
back the reader's own window. The caller borrows it. This file
mirrors `ANativeWindow` as `void *`, stores the borrowed pointer
in its `surface` local, and passes it to configure. It never
resolves `ANativeWindow_acquire` or `ANativeWindow_release`, and
a grep of the file finds the word release only in comments that
say not to call it. The pairing is therefore 0 acquires against
0 releases, which is balanced. The reference the reader holds is
dropped by `AImageReader_delete`.

The reader pointer stays in `image_reader` until the shared
cleanup, which deletes the codec before it deletes the reader.
That order holds on success and on failure. It also holds across
the HEVC split retry. The failed codec is deleted, the fresh
codec is configured with the same borrowed window, and the reader
is still alive at that point because nothing deleted it in
between. The early failure branches behave too. When window
fetch fails, the reader is deleted at once and both `surface` and
`use_surface` are cleared, so configure runs in byte buffer mode.
The `libandroid.so` handle closes in cleanup after the reader
delete, not before it.

### BufferInfo offset

Verdict: already handled since wave 9, no code change beyond
extending the comment at the validation site.

The mirrored `AMediaCodecBufferInfo` keeps the NDK field order and
types, and both `offset` and `size` are read. On the byte buffer
path the code rejects a negative offset or size, an offset past
the allocation `AMediaCodec_getOutputBuffer` reports, and a size
that runs past the end of that allocation. All of that arithmetic
is 64-bit. The copy then starts at `output_buffer + output_offset`,
where `output_offset` is `info.offset`, and passes `info.size` as
the available window. So a codec reporting `offset > 0`, for
alignment padding or a header before the picture, is read from
the right byte, and reads stop at `info.offset + info.size` even
when the allocation is larger. Inside `fc_mc_copy_yuv`, each plane
end is checked against that window before the converter reads any
row out of it.

The surface and probe paths do not read this window. The surface
path renders the output buffer into the reader, and the probe
path reads AImage planes directly. Offset and size have no
meaning once the frame leaves byte buffer mode, so ignoring them
there is correct. The info struct is zeroed on each dequeue
iteration, so the values used after a successful dequeue are the
ones that call wrote.

### Tidy, forced Android

Verdict: the multi-level notices the brief expected are already
gone. No casts were needed in this pass.

Wave 10 extended the `(void *)` cast pattern to the required
resolve block and to the `memcpy` source in `fc_mc_resolve`
itself. A pre-change tidy run on this pass, with the repo
`.clang-tidy` config and `-D__ANDROID__` forced, reported no
`bugprone-multi-level-implicit-pointer-conversion` warnings at
all. Every resolve call site in the file already passes
`(void *)&field`. The post-change run reported the same 13
warnings as wave 10, all of them
`clang-analyzer-security.insecureAPI` notices on `memcpy` and
`memset` calls with known sizes. The added comments moved some
of those lines. No warning landed on a line this pass wrote, and
no warning changed class. The 13 stay as documented in wave 9
and wave 10. Their sizes are known at each call site, through
`sizeof` on the destination or through the input capacity check
that runs before the input copy, and `memcpy_s` is not available
across the supported Android API floor.

### Wave 11 verification on this host

- Locked compiles through `flock /tmp/framecore-wave4.lock -c '...'`,
  at `-std=c11` with `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2
  -Wconversion -Wsign-conversion -Werror`: gcc and clang, as the
  stub, with `FC_GPU_ENABLED`, with `-D__ANDROID__` forced, and
  with both macros. All eight combinations clean before the edits
  and again after them. These checks use host headers. They prove
  the Android branch parses warning free. They do not prove the
  local declarations match a given NDK build, and nothing ran
  against a codec, a reader, or a device.
- clang-tidy with the repo `.clang-tidy` config and `-D__ANDROID__`
  forced, also under the lock, before and after: 13 warnings both
  times, all `insecureAPI`, none multi-level. Only line numbers
  moved, because the new comments sit above the flagged calls.
- No tests were run and no benchmarks were executed in this pass,
  per its rules. Only `src/gpu/fc_mediacodec.c` and this file
  changed.

### Remaining device verification steps (wave 11 list)

1. Build with a real NDK at the lowest supported API level.
   Confirm the local declarations against that NDK's headers,
   including the `AMediaCodec_configure` surface contract and the
   borrowed-window text for `AImageReader_getWindow` in
   `NdkImageReader.h`. Record whether the API floor moves.
2. On one device, run both output modes. For the surface mode,
   confirm that configure with a surface and codec specific data
   in the format is accepted, for H.264 and for HEVC in both the
   all-in-one and split layouts. Log which layout each device
   takes.
3. Find a decoder that holds frames for reorder and confirm the
   EOS-after-first-timeout flush produces the frame on the surface
   path as well as the byte path. Measure the time from the
   render release to `acquireLatestImage` success against the
   roughly one-second poll bound. A timeout there returns
   `FC_ERR_UNSUPPORTED` with no crash. Record it as a finding if
   it happens on a normal device.
4. Soak the surface path over repeated frames. Watch for window
   or reader leaks and for crashes at teardown. The order to
   confirm is codec deleted before reader, with no window release
   from this code in between.
5. On the byte path, log `info.offset`, `info.size`, and the
   allocation size for each frame. If a device reports
   `offset > 0`, compare pixels against the software decoder to
   confirm the offset handling. If every device reports 0, record
   that plainly. The offset code path then stays unexercised on
   hardware, with the host checks as its only evidence.
6. Compare decoded pixels against the software decoders on both
   paths, including BT.709, full-range, cropped, and odd-sized
   streams. Keep the probe and capability flags off until those
   runs pass on at least one device, as in earlier waves.
