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
