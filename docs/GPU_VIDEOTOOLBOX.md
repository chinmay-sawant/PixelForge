# VideoToolbox backend

## Status

`src/gpu/fc_videotoolbox.c` provides `fc_gpu_videotoolbox_decode_frame`,
the internal entry point declared in `src/gpu/fc_accel_internal.h`.
The symbol exists on every platform. Behaviour today:

- `out == NULL` or `data == NULL` returns `FC_ERR_INVALID_ARG`. On a
  non-null `out`, the function always stores `NULL` there before any
  other check, including on failure.
- On Apple with `FC_GPU_ENABLED`, the function runs a probe and then
  returns `FC_ERR_UNSUPPORTED` either way. Real decode does not happen
  yet. Callers treat `FC_ERR_UNSUPPORTED` as "fall back to the CPU
  decoder", the same contract `fc_accel.c` uses for its backends.
- Everywhere else, including Linux with `FC_GPU_ENABLED`, the function
  is a stub that returns `FC_ERR_UNSUPPORTED` after the argument
  checks. It never reads `data`, `codec_private`, or their lengths.

The probe does not change enumeration. `fc_device.c` still reports
`supports_video_decode == 0` for VideoToolbox, and the Apple branch of
`fc_platform_backends.c` still reports `present == 0`. Those files are
outside this change. Nothing advertises a capability that does not work.

## What the probe does

The Apple branch includes no SDK headers. It declares the handful of
types it needs locally, with opaque Apple reference types modelled as
`void *` aliases, and loads everything at run time:

- `dlopen` with `RTLD_NOW` on the VideoToolbox, CoreMedia, CoreVideo,
  and CoreFoundation frameworks under `/System/Library/Frameworks`,
  plus `/usr/lib/libobjc.A.dylib`.
- `dlsym` on each framework for the symbols a decode path needs.
  VideoToolbox: `VTDecompressionSessionCreate`,
  `VTDecompressionSessionDecodeFrame`,
  `VTDecompressionSessionInvalidate`,
  `VTDecompressionSessionWaitForAsynchronousFrames`, and
  `VTIsHardwareDecodeSupported`. CoreMedia:
  `CMFormatDescriptionCreateFromH264ParameterSets`,
  `CMBlockBufferCreateWithMemoryBlock`, `CMBlockBufferAppendMemoryBlocks`,
  and `CMSampleBufferCreate`. CoreVideo: `CVPixelBufferGetWidth`,
  `CVPixelBufferGetHeight`, `CVPixelBufferGetPixelFormatType`,
  `CVPixelBufferLockBaseAddress`, `CVPixelBufferUnlockBaseAddress`,
  `CVPixelBufferGetBaseAddressOfPlane`, and
  `CVPixelBufferGetBytesPerRowOfPlane`. CoreFoundation: `CFRelease`.
  ObjC runtime: `objc_getClass`.
- Every symbol must resolve. One missing symbol fails the probe.
- `objc_getClass("NSDictionary")` and `objc_getClass("NSNumber")` must
  return classes. A session attribute dictionary is an ObjC object, so
  the wiring step needs these. The probe sends no messages.
- `VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)` is the only
  decode-related call the probe makes. Its result currently goes
  nowhere. The entry point returns `FC_ERR_UNSUPPORTED` whether the
  query says hardware H.264 decode exists or not.

`dlsym` returns `void *`. The file copies each result into the typed
function pointer with `memcpy` instead of casting, the same trick
`fc_platform_backends.c` uses, because converting between object and
function pointers is not valid ISO C and the build uses `-Wpedantic`.

One conversion helper is already in the file, staged for the wiring
step. `fc_vtb_yuv420p_to_rgb24` converts a planar I420 frame to RGB24
using the BT.601 limited-range formula from `src/video/fc_h264.c`
(`yy = y - 16`, `cbc = cb - 128`, `crc = cr - 128`, then
`r = (298*yy + 409*crc + 128) >> 8`, `g = (298*yy - 100*cbc - 208*crc
+ 128) >> 8`, `b = (298*yy + 516*cbc + 128) >> 8`, clipped to 0-255,
nearest-neighbour chroma). Nothing calls it yet, because no decoded
pixel buffer exists until a session is submitted. It carries an
`unused` attribute for GNUC and Clang compilers so `-Werror` builds
stay green. Delete it or wire it up, whichever lands first.

## The block callback problem

`VTDecompressionSessionCreate` takes a struct holding a plain C
function pointer. That part is fine in C. Per-frame delivery is the
problem. `VTDecompressionSessionDecodeFrame` takes a
`VTDecompressionOutputCallbackBlock`, an Apple block type. A block
literal syntax (`^(...) { ... }`) only compiles with `-fblocks`, and
the block type cannot even be named without it. The probe typedef
therefore models that parameter as `void *` and never calls the
function.

The CMake build compiles every `src/*.c` file the same way, with no
per-file flags, so this file builds without `-fblocks` today. Wiring
real decode needs a build change first:

- Add `-fblocks` for this translation unit on Apple only, guarded on
  Clang, for example a `set_source_files_properties` call on
  `src/gpu/fc_videotoolbox.c` under `if(APPLE)` and a compiler-id
  check. Do not add it globally. Other files do not need block syntax
  and global flags invite surprises.
- Confirm block runtime linkage on the macOS runner. Apple ships the
  blocks runtime with the system libraries, but the runner is the
  place to prove the link and the first block call work. Do not assume
  it from a Linux build.
- The Linux CI build stays as it is. The Apple branch is not compiled
  there, and the stub and probe code must keep compiling clean with
  `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror` under both `FC_GPU_ENABLED` and without.

## Remaining steps for real decode

In the order the code would run them:

1. Enable `-fblocks` for this file on Apple (see above) and replace
   the `void *` block parameter with a real block typedef.
2. Split `codec_private` (an avcC record) into SPS and PPS NAL units.
   Byte 4 low bits give `lengthSizeMinusOne`; byte 5 low bits give the
   SPS count, followed by 2-byte lengths and the SPS units, then a PPS
   count byte and the same again. The CPU decoder in
   `src/video/fc_h264.c` already parses avcC and SPS; reuse what can be
   shared instead of writing a second parser.
3. Build the format description with
   `CMFormatDescriptionCreateFromH264ParameterSets` from the SPS and
   PPS units. Its `NALUnitHeaderLength` argument is
   `lengthSizeMinusOne + 1`.
4. Turn the input access unit into AVCC form. If `data` arrives as
   Annex B, replace each `00 00 00 01` or `00 00 01` start code with a
   `lengthSizeMinusOne + 1` byte big-endian NAL length. If the caller
   already passed AVCC samples (the case when avcC is present and the
   pipeline stripped start codes), pass them through. Keep SPS and PPS
   out of the sample. They belong in the format description.
5. Wrap the AVCC bytes in a `CMBlockBuffer`, with
   `CMBlockBufferCreateWithMemoryBlock` over a copy the block buffer
   owns, or by appending with `CMBlockBufferAppendMemoryBlocks`, which
   copies into block buffer storage. Then build one sample with
   `CMSampleBufferCreate`: one sample, sample size array of one entry
   holding the AVCC byte count, no timing entries.
6. Create the session with `VTDecompressionSessionCreate`. Passing
   `NULL` for the image buffer attributes is allowed and avoids
   building an `NSDictionary` through the ObjC runtime, but the output
   pixel format is then the decoder's choice. If a known format
   matters, build the dictionary with `objc_getClass` plus message
   sends (which the probe deliberately does not do yet) and request a
   planar 4:2:0 format. Confirm on the runner whether the create call
   accepts a `NULL` output callback struct when the per-frame block is
   supplied to the decode call.
7. Submit with `VTDecompressionSessionDecodeFrame` and a block that
   captures a small result struct (output image pointer, status, done
   flag). The block runs inside or after the call depending on the
   session, so use `VTDecompressionSessionWaitForAsynchronousFrames`
   before reading the result. Then `VTDecompressionSessionInvalidate`
   the session and `CFRelease` the session, sample buffer, format
   description, and block buffer on every path.
8. Convert the delivered `CVPixelBuffer` to RGB24. Read width, height,
   and pixel format with `CVPixelBufferGetWidth`, `CVPixelBufferGetHeight`,
   and `CVPixelBufferGetPixelFormatType`, lock with
   `CVPixelBufferLockBaseAddress`, and read planes with
   `CVPixelBufferGetBaseAddressOfPlane` and
   `CVPixelBufferGetBytesPerRowOfPlane`. Handle the format the decoder
   returns. Planar I420 goes through the staged helper in this file.
   Bi-planar 4:2:0 (one luma plane, one plane with interleaved chroma)
   needs its own loop reading chroma pairs. Unlock before releasing
   the pixel buffer.
9. Map failures. A nonzero status from format description creation
   means the parameter sets are bad, so `FC_ERR_INVALID_FORMAT` fits.
   A nonzero decode status on otherwise valid input is an internal
   failure. Decide the exact mapping when wiring lands, and keep
   `*out == NULL` on every failure.
10. Only after the above works on a real Mac, flip the capability
    flags in `fc_device.c` and the Apple probe result in
    `fc_platform_backends.c`. Both are separate files and separate
    changes.

## Validation plan

Linux host (done for this change):

- Compile `src/gpu/fc_videotoolbox.c` with gcc at `-O2 -std=c17`,
  `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror`, once plain and once with
  `-DFC_GPU_ENABLED`. Both must be clean.
- A small harness linked against the object calls the entry point:
  `out == NULL` gives `FC_ERR_INVALID_ARG`; `data == NULL` gives
  `FC_ERR_INVALID_ARG` and stores `NULL` in `*out`; valid dummy bytes
  give `FC_ERR_UNSUPPORTED` and store `NULL`. Run the same harness
  under AddressSanitizer. No benchmarks.

Apple targets are not checked on this host. An attempted
`clang --target=arm64-apple-darwin -fsyntax-only` stops at the missing
macOS SDK headers (`dlfcn.h` and friends come from the SDK). That
failure proves nothing about the Apple branch either way, so this
document does not claim an Apple compile. The Apple branch needs the
macOS runner:

- Build the library with `FC_ENABLE_GPU=ON` on a macOS runner with
  Xcode. Record the macOS and Xcode versions in the change that first
  touches the wiring steps.
- Run the probe harness on that runner. Garbage input must return an
  error, never crash, under ASan. The probe currently returns
  `FC_ERR_UNSUPPORTED` for everything, so the meaningful assertions
  are the argument checks and `*out == NULL`.
- After the wiring steps land, decode a real intra H.264 frame with
  avcC and compare against `fc_h264_decode_frame` on the same bytes.
  Expect pixel differences where VideoToolbox applies the colour
  description in the stream (BT.709 or full range) and the staged
  helper assumes BT.601 limited, so compare with a tolerance and note
  the colour behaviour instead of demanding bitwise equality.
- Keep the fallback test pattern from `fc_accel.c`: the backend
  returns `FC_ERR_UNSUPPORTED` when it cannot run, the caller falls
  back to CPU, and the CPU result is what ships. A backend error other
  than unsupported must never leave a partial image in `*out`.
