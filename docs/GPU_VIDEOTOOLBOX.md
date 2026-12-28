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

## Wave 6: full decode path (implemented, unverified on macOS)

`fc_videotoolbox.c` now contains a real decode attempt on Apple. It
has never run on a Mac. The host here is Linux with no Apple SDK, so
everything in this section is unverified until a macOS runner executes
it. Treat the Apple branch as a compile-checked draft, not working
code. The Linux stub is unchanged and returns `FC_ERR_UNSUPPORTED`
after the argument checks, so Linux behaviour is identical to wave 5.

### Flow

1. Validate arguments. `out == NULL`, `data == NULL`, or `len == 0`
   give `FC_ERR_INVALID_ARG`, as does `cp_len > 0` with
   `codec_private == NULL`. On a non-null `out`, store `NULL` there
   first. Every later failure gives `FC_ERR_UNSUPPORTED`, so the
   pipeline falls back to the CPU decoder. `*out` stays `NULL` on
   every failure.
2. Find the first SPS and PPS. Sources in order: the avcC record in
   `codec_private` (lengthSizeMinusOne from byte 4, rejected when 2;
   SPS/PPS kept with their NAL header byte), an Annex B stream in
   `codec_private`, then in-band SPS/PPS in an Annex B access unit.
   No SPS or no PPS means `FC_ERR_UNSUPPORTED`.
3. Build the sample payload. Input may be AVCC (when avcC is present
   and the unit does not start with a start code) or Annex B. An AVCC
   unit that yields nothing is retried as Annex B. Output is always
   4-byte big-endian lengths plus NAL units, SPS and PPS excluded.
   Emulation prevention bytes stay as stored. That is the form
   AVFoundation feeds the decoder from MP4 samples, and stripping
   them is the RBSP parser's job inside VideoToolbox, not this
   layer's. This is the one place the wave-5 sketch in this document
   suggested the opposite (step 4 above). The macOS runner has to
   settle it with a real frame that contains `00 00 03` sequences.
4. `dlopen` VideoToolbox, CoreMedia, CoreVideo, and CoreFoundation,
   then `dlsym` every symbol the path calls. One missing symbol, or
   one failed `dlopen`, gives `FC_ERR_UNSUPPORTED`.
   `VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)` is called
   and its result ignored. A software session is a valid decode, so
   hardware support never gates the attempt.
5. `CMFormatDescriptionCreateFromH264ParameterSets` with the SPS and
   PPS views and NALUnitHeaderLength 4, matching the sample lengths
   from step 3.
6. `CMBlockBufferCreateWithMemoryBlock` with a NULL memory block, so
   the block buffer allocates and owns `au_len` bytes, then
   `CMBlockBufferReplaceDataBytes` copies the sample in. No caller
   buffer is aliased, so nothing outlives its owner.
7. `CMSampleBufferCreate` with one sample, one timing entry
   (presentation and decode timestamps zero with the valid flag set,
   duration invalid), and an explicit one-entry size array holding
   `au_len`.
8. `VTDecompressionSessionCreate` with NULL decoder specification,
   NULL image buffer attributes, and a NULL output callback record.
   The decoder picks the output pixel format.
9. `VTDecompressionSessionDecodeFrameWithOutputHandler` with a block
   literal (see below), then `VTDecompressionSessionWaitForAsynchronousFrames`.
10. Convert the delivered pixel buffer. Width, height, and format
    come from `CVPixelBufferGetWidth`, `CVPixelBufferGetHeight`, and
    `CVPixelBufferGetPixelFormatType`. Lock read-only, read planes
    with `CVPixelBufferGetBaseAddressOfPlane` and
    `CVPixelBufferGetBytesPerRowOfPlane`, convert to RGB24, unlock.
    `'420f'` planar goes through the wave-5 I420 helper. `'420v'`
    bi-planar (Y plane plus interleaved Cb/Cr pairs, Cb first) has
    its own loop in this file. Any other format gives
    `FC_ERR_UNSUPPORTED`. Both loops assume BT.601 limited range,
    same as the CPU decoder path, so expect differences against
    streams that carry BT.709 or full-range colour descriptions.
11. Release in order on every path: retained pixel buffer,
    `VTDecompressionSessionInvalidate` plus release of the session,
    sample buffer, block buffer, format description, the malloc'd
    sample bytes, then `dlclose` on the four handles.

### Where the blocks API actually lives

The wave-5 sketch in this document had the callback in the wrong
place. In the real headers, `VTDecompressionSessionCreate` takes a
struct holding a plain C function pointer plus a refcon, six
parameters total, with no block anywhere. Blocks enter through
`VTDecompressionSessionDecodeFrameWithOutputHandler(session,
sampleBuffer, decodeFlags, infoFlagsOut, handler)`, where the handler
block type is `(status, infoFlags, imageBuffer,
presentationTimeStamp, presentationDuration)`. There are no refcon
parameters on the block. It captures what it needs instead. This file
uses that form, with a NULL callback record at create time, which the
create API allows when the per-frame handler form is used.

Two smaller corrections from the sketch. `CMSampleTimingInfo` field
order is presentation, decode, duration. And the sample size array is
passed explicitly with one entry instead of NULL with zero entries.
Both choices remove a guess the sketch left open.

### Block design

The handler is a block literal assigned to a local block-typed
variable. It captures two values by copy: a pointer to a stack result
struct (`image`, `status`, `done`) and the resolved `CFRetain`
function pointer. The image buffer handed to the callback is only
borrowed for the duration of the call, so the block calls `CFRetain`
on it and stores it in the struct. The main thread then calls
`VTDecompressionSessionWaitForAsynchronousFrames` before reading the
struct, so the stack storage outlives every callback. The `done` flag
is `volatile` because the callback can run on another thread. If the
wait returns with `done` unset, a nonzero status, or a NULL image,
the call gives `FC_ERR_UNSUPPORTED` and releases anything retained.

### Build requirement: -fblocks on macOS only

The block typedef and literal only compile with clang `-fblocks`.
Block syntax appears nowhere outside the
`FC_GPU_ENABLED && __APPLE__` branch, so the Linux stub stays plain
C. The CMake build needs one per-file flag for macOS. The integration
step owns this, in the per-file flags loop or its own `if(APPLE)`
block:

```cmake
if(APPLE AND CMAKE_C_COMPILER_ID MATCHES "Clang")
    set_source_files_properties(src/gpu/fc_videotoolbox.c PROPERTIES
        COMPILE_OPTIONS -fblocks)
endif()
```

No global flag. No other file needs block syntax. The blocks runtime
ships with the macOS system libraries, but the runner still has to
prove the link works. Do not assume it.

### Compile checks done on this Linux host

- `gcc -O2 -std=c17` with
  `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror`, plain and with `-DFC_GPU_ENABLED`.
  Both clean. The stub harness returns `FC_ERR_INVALID_ARG` for NULL
  `out` and NULL `data`, and `FC_ERR_UNSUPPORTED` with `*out == NULL`
  for valid dummy bytes.
- Forced Apple branch, syntax only:
  `clang -std=c17 -D__APPLE__ -DFC_GPU_ENABLED -fblocks
  -fsyntax-only` with the same warning set. Clean. All Apple types
  are declared locally in the file, so no SDK headers are needed to
  parse the branch, and Linux `dlfcn.h` supplies `dlopen` and
  `dlsym` declarations.
- The same command without `-fblocks` fails at exactly two places,
  the block typedef and the block literal. That confirms the Apple
  branch, block code included, is what got parsed.

That is all this host can prove. Syntax and types check out. Whether
the signatures match the real frameworks, whether the session accepts
a NULL callback record with this decode form, whether the sample form
is right, and whether the conversion matches are runtime questions
only a Mac can answer.

### macOS CI validation steps

1. Configure with `FC_ENABLE_GPU=ON` on a macOS runner with Xcode,
   with the `-fblocks` per-file property above in place. Record the
   macOS and Xcode versions where the result lands.
2. Build clean under the project warning set. The forced-define
   check on Linux passed with `-Wpedantic` included, so expect the
   same here. Watch for SDK header conflicts if the runner defines
   `__APPLE__` differently than `-D` does on Linux.
3. Run the stub harness on macOS. Argument checks and `*out == NULL`
   must hold. Garbage input must return an error, never crash. Run
   under ASan.
4. Decode a real intra H.264 frame with avcC through
   `fc_gpu_videotoolbox_decode_frame` and compare against
   `fc_h264_decode_frame` on the same bytes. Use tolerance, not
   bitwise equality, because VideoToolbox may apply the stream colour
   description while the conversion here assumes BT.601 limited.
   Include a frame whose slices contain `00 00 03` emulation bytes.
   That frame settles the step 3 choice.
5. Check which pixel format the session returns with NULL attributes
   on the runner hardware. If it is neither `'420f'` nor `'420v'`,
   the backend gives `FC_ERR_UNSUPPORTED` and the CPU path ships.
   Building an attribute dictionary to request a known format is
   future work, through the ObjC runtime.
6. Only after a real frame decodes on the runner, flip
   `supports_video_decode` in `fc_device.c` and the Apple probe in
   `fc_platform_backends.c`. Separate files, separate changes.

## Wave 7: deepening audit (implemented, unverified on macOS)

This wave audited the wave-6 path against VideoToolbox/CoreMedia
semantics and fixed what it found. It proves syntax only: this host
has no Apple SDK, the forced-define check below is
`clang -D__APPLE__ -fblocks -fsyntax-only`, and nothing in this
section is runtime-verified until a macOS runner executes it. The
Linux stub is unchanged. The CMake `-fblocks` per-file property for
this file on `APPLE` is present (checked in `CMakeLists.txt`).

### Audit findings, by item

1. `CMSampleBufferCreate` arguments — verified, no code change beyond
   the comment. Entry counts must be 0, 1, or `numSamples`; this call
   passes 1 sample, 1 timing entry, and 1 size entry, the matched
   form. The explicit one-entry size array (`au_len`) is kept over
   the NULL array with 0 entries: both describe the one
   whole-buffer sample, and the explicit form states it without
   relying on that reading. The timing and size arrays are copied by
   the create call, so the stack values here do not need to outlive
   it. Timing is zero presentation/decode with the valid flag and an
   all-zero (invalid) duration.
2. `CMBlockBufferCreateWithMemoryBlock` + `ReplaceDataBytes` —
   verified, no code change beyond the comment. A NULL memory block
   makes the block buffer allocate `blockLength` bytes (block
   allocator NULL = default allocator), and `ReplaceDataBytes`
   copies the access-unit bytes in and assures the block memory. The
   malloc'd `au` buffer is therefore copied, not referenced, and
   freeing it at teardown — after the asynchronous wait — is safe
   with margin to spare. (The referencing case would be a non-NULL
   memory block; this file never uses that form.)
3. Hardware decoder specification — implemented, best-effort. When
   `VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)` returns
   true, the session is now created with a one-entry specification
   dictionary `{EnableHardwareAcceleratedVideoDecoder: true}`
   instead of NULL, and the dictionary is released immediately after
   the create call. The pieces are resolved optionally through
   `dlsym` and never gate the decode: `CFDictionaryCreateMutable`
   and `CFDictionarySetValue` from CoreFoundation, the callback
   structs at the addresses of `kCFTypeDictionaryKeyCallBacks` and
   `kCFTypeDictionaryValueCallBacks`, and two dereferenced data
   symbols — `kCFBooleanTrue` (CoreFoundation) and
   `kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder`
   (VideoToolbox). Data symbols need the care the code now documents:
   `dlsym` returns the address of the exported variable, the variable
   holds the CF reference for these constants, so the reference is
   copied out; the callback structs are the opposite case and their
   address is used directly. Any piece missing, or creation failing,
   falls back to a NULL specification (VideoToolbox chooses, the
   wave-6 behaviour). Whether the data-symbol names resolve on a
   given macOS version is a runner question; the fallback makes a
   wrong name harmless.
4. Output-handler synchronisation — fixed. Wave 6 used a `volatile`
   done flag: the wait call very likely provided the synchronisation
   in practice, but the flag itself carried no ordering guarantee for
   the status/image writes racing ahead of it. The block now
   `CFRetain`s the borrowed pixel buffer, stores status and image,
   and then release-stores `done` with `__atomic_store_n`; the caller
   acquire-loads `done` with `__atomic_load_n` after the wait, so the
   block's writes happen-before the reads. The wait also moved
   inside the block's scope and now runs even when the submit call
   returns an error (the headers say the handler is not called then,
   so draining is harmless, and it covers an implementation that
   queued the invocation anyway) — before the result struct is read
   or anything is torn down. The struct stays on the stack for the
   whole call either way.
5. Colour and pixel formats — one real defect fixed. Wave 6 labelled
   `'420f'` as the planar format; it is not. `'420f'` is bi-planar
   full range (`kCVPixelFormatType_420YpCbCr8BiPlanarFullRange`):
   two planes, chroma interleaved, full range. The planar
   video-range format is `'y420'`
   (`kCVPixelFormatType_420YpCbCr8Planar`). As written, a `'420f'`
   buffer would have been read as three planes and a `'y420'` buffer
   ignored; both would at best fall back to CPU. The planar branch
   now keys on `'y420'`. The `'420v'` bi-planar loop was audited and
   is correct as written: plane 1 is one interleaved Cb/Cr row per
   two luma rows (Cb first), its stride is bytes per Cb/Cr row
   (validated at >= 2*chroma_width), and the loop reads Cb at
   `(x/2)*2` and Cr at `(x/2)*2+1` on row `y/2`. Full-range formats
   (`'420f'` bi-planar, `'f420'` planar) are now documented in the
   code and deliberately unsupported: this file has no SPS RBSP
   parser, so the SPS VUI `video_full_range_flag`/colour description
   is never captured, and both converters assume BT.601 limited
   range (same assumption as the wave-6 code and the CPU path, so
   BT.709/full-range streams will differ until that changes).
6. Teardown — verified, comment added. Order on every path: the
   retained pixel buffer (released once, via `image_buffer` or
   `decode_ctx.image`), `VTDecompressionSessionInvalidate` then
   release of the session, sample buffer, block buffer, format
   description, the malloc'd access-unit copy last, then `dlclose`.
   All of it happens after the wait from item 4, and the decoder
   specification dictionary is released right after session
   creation, before decode even starts.

### Compile checks done on this Linux host

- `gcc` and `clang -O2 -std=c17` with
  `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror`, plain and with `-DFC_GPU_ENABLED`.
  All clean; the Linux stub is untouched by this wave.
- Forced Apple branch, syntax only:
  `clang -std=c17 -D__APPLE__ -DFC_GPU_ENABLED -fblocks
  -fsyntax-only` with the same warning set. Clean.
- `clang-tidy` with the forced-Apple defines. Two cleanups landed:
  the `FC_VTB_RESOLVE` macro now casts its `memcpy` arguments
  explicitly (silencing the multi-level pointer conversion
  warnings), and the new data-symbol helper dereferences directly
  instead of copying through `memcpy`. What remains is one
  category: 26 `insecureAPI` reports on exact-size `memcpy`/`memset`
  calls (the `dlsym` resolve pattern and the sample assembly), all
  with compile-time-known sizes. No other tidy category fires on
  this file.

### Remaining macOS-runner verification

1. Build with `FC_ENABLE_GPU=ON` under Xcode; confirm the `-fblocks`
   link and the first block invocation work. Record OS/Xcode
   versions.
2. Confirm the wave-7 data symbols resolve on the runner
   (`kCFBooleanTrue`, the VT hardware key, the two dictionary
   callback structs) and that the specification dictionary is
   accepted. The code falls back to NULL silently, so use a small
   standalone probe resolving the same names to observe this.
3. Decode a real intra frame (avcC) and compare against
   `fc_h264_decode_frame` with tolerance. Observe which pixel
   format the session returns with NULL attributes, confirm the
   `'420v'` Cb-first order and, if it ever appears, `'y420'`;
   confirm full-range input falls back to CPU rather than decoding
   with the wrong range. Include an emulation-prevention frame and
   an odd-sized/cropped frame: pixel-buffer dimensions versus the
   format description's clean aperture is still unchecked here.
4. Stress the callback path (repeated single-frame calls, ASan,
   garbage input must error, never crash) now that synchronisation
   is atomic release/acquire plus the wait.
5. Only after a real frame decodes on the runner, flip the
   capability flags in `fc_device.c`/`fc_platform_backends.c`.

## Wave 9: completeness audit (syntax-proven, unverified on macOS)

This wave re-audited the wave-6/7 path item by item against the Apple
API signatures and ownership rules. It proves syntax only: this host
has no Apple SDK or hardware, the Apple-branch check is the
forced-define `clang -D__APPLE__ -fblocks -fsyntax-only`, and every
runtime statement below is a documented-semantics reading the macOS
runner still has to confirm. The CMake per-file `-fblocks` property
for this file under `if(APPLE)` was re-verified present in
`CMakeLists.txt`. Only `src/gpu/fc_videotoolbox.c` and this document
changed.

### Audit verdicts, by item

1. `CMSampleBufferCreate` — verified, no discrepancy found. The
   local typedef matches the real signature argument for argument
   (`allocator`, `dataBuffer`, `makeDataReady`,
   `makeDataReadyCallback`, `makeDataReadyRefcon`,
   `formatDescription`, `numSamples`, `numSampleTimingEntries`,
   `sampleTimingInfoArray`, `numSampleSizeEntries`,
   `sampleSizeArray`, `sampleBufferOut`), with `Boolean` modelled as
   `unsigned char`. The call passes `NULL`, the block buffer,
   ready=1, `NULL`/`NULL`, the format description, then
   `numSamples=1`, one timing entry (`&timing`), one size entry
   (`&sample_size`, value `au_len`). Entry counts 1/1/1 are the
   matched form (each must be 0, 1, or `numSamples`). The stack
   timing/size arrays are safe: the create call copies both arrays,
   so they only need to live for the call, which they do. The
   explicit one-entry size array is kept over the `NULL`/0 form:
   both describe the one whole-buffer sample, and the explicit form
   states that without relying on the `NULL` reading.
2. `CMBlockBufferCreateWithMemoryBlock` lifetime — verified, no
   ordering fix needed. With a `NULL` memory block the block buffer
   allocates `blockLength` bytes itself (through the block
   allocator, `NULL` = default) and owns them, and
   `CMBlockBufferReplaceDataBytes` then copies the `au` bytes in
   synchronously and assures the memory for writing. So `au` is
   copied, never aliased (aliasing would need a non-NULL memory
   block, a form this file never uses). Traced lifetime: `au`
   allocated in `fc_vtb_build_sample` -> block buffer created over
   its own storage -> replace copies `au` in and returns -> sample
   buffer created (retains the block buffer) -> decode submitted ->
   `VTDecompressionSessionWaitForAsynchronousFrames` runs inside the
   block's scope on every path, including a submit error -> pixel
   conversion -> teardown in the order image, invalidate+release
   session, sample buffer, block buffer, format description, and
   only then `free(au)`, then `dlclose`. No path frees `au` while a
   queued decode could still reference the sample; the copy
   semantics alone would already make a post-replace free safe, and
   the code keeps the conservative last-free ordering.
3. Hardware spec dictionary — verified, no code change. One premise
   correction: the file does not use `CFStringCreateWithCString`
   at all. The key is the exported constant
   `kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder`
   from VideoToolbox and the value is `kCFBooleanTrue` from
   CoreFoundation. Both are exported *variables holding* a CF
   reference, so `dlsym` returns the variable's address and
   `fc_vtb_resolve_data_ref` correctly dereferences it
   (`*(CFTypeRef *)address`) to copy the reference out. The two
   dictionary callback structs are the opposite case — the variable
   *is* the struct — and the code correctly keeps the `dlsym`
   address itself for `kCFTypeDictionaryKeyCallBacks` /
   `kCFTypeDictionaryValueCallBacks` and passes those addresses to
   `CFDictionaryCreateMutable(NULL, 1, ...)`. `CFDictionarySetValue`
   retains key and value under those callbacks; the dictionary is
   released right after session creation (the session
   retains/copies what it needs). Every piece stays optional: any
   missing piece falls back to a `NULL` specification.
4. Pixel-buffer lock/unlock — fixed (explicit plane guard). The
   lock return was already checked: a failed lock goes to teardown
   *without* an unlock (nothing was locked), and a comment now says
   so. The unlock runs unconditionally after every successful lock,
   on supported, unsupported, and (now) NULL-plane paths alike,
   before the pixel buffer is released; its return is ignored,
   which is acceptable for a read-only unlock with no recovery
   action. Plane bases were previously caught only inside the
   converters (NULL check -> `FC_ERR_INVALID_ARG` -> caller leaves
   `FC_ERR_UNSUPPORTED`, unlock still ran: safe but indirect). The
   call site now guards explicitly — planar: any of Y/U/V NULL;
   bi-planar: Y or CbCr NULL — and leaves the result unsupported,
   falling through to the unlock. The converters keep their own
   NULL and stride checks as a second guard (a bad plane index also
   yields a zero stride from the stride getter).
5. EOS handling — verified, nothing needed and nothing present. No
   flush/finish/end-of-stream symbol is resolved or called anywhere
   in the file. For this single-frame entry point the session is
   created, fed one sample, and discarded: the decode submit plus
   the always-executed `VTDecompressionSessionWaitForAsynchronousFrames`
   drains the queued frame and its handler before the result is
   read or anything is torn down, and the session is then
   invalidated and released. No EOS flush is required on top of
   that.
6. clang-tidy (forced Apple) — fixed. Baseline was exactly 26
   reports, all
   `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
   and no other category: 20 from the `FC_VTB_RESOLVE` macro
   expansion, 5 exact-size `memset`s, 1 sample-assembly `memcpy`.
   Verified-bounded sites: the macro copies `sizeof(out_var)` (one
   function-pointer object) from the `void *` temporary; each
   `memset` clears exactly `sizeof` of the `api` struct or a local
   view/context/timing struct; the sample `memcpy` is bounded by
   the overflow-checked measured total (pass 1 sums checked, and
   `written == total` is verified after pass 2). Added 7
   `NOLINTNEXTLINE` lines with a reason comment each, per repo
   convention: 1 inside the macro (a block comment on its own
   continuation line before the `memcpy`, which suppresses all 20
   expansion sites; confirmed with a synthetic tidy test before
   relying on it) and 6 at the direct calls. After: tidy reports
   the 26 figure as suppressed via NOLINT and zero warnings in
   this file (474 suppressed warnings are in non-user headers).

### Compile checks done on this Linux host

All under `flock /tmp/framecore-wave4.lock` as required.

- `gcc` and `clang -O2 -std=c17` with
  `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror`, plain and with `-DFC_GPU_ENABLED`.
  All clean; the Linux stub is untouched by this wave's logic
  changes (the tidied calls are all in the Apple branch).
- Forced Apple branch, syntax only: `clang -std=c17
  -D__APPLE__ -DFC_GPU_ENABLED -fblocks -fsyntax-only` with the
  same warning set. Clean (mandatory check for this wave).
- ASan stub harness (plain and `-DFC_GPU_ENABLED`, `-Werror`):
  NULL `out`, NULL `data`, zero length, and `cp_len > 0` with a
  NULL `codec_private` all give `FC_ERR_INVALID_ARG`; dummy bytes
  give `FC_ERR_UNSUPPORTED`; `*out` is NULL after every call.
  All pass under AddressSanitizer. No benchmarks were run.
- A forced-Apple ASan *run* was attempted and cannot link on this
  host (no BlocksRuntime library); per the wave constraints the
  Apple branch is syntax-proven only here. The runner must do the
  first real link and run.

### Remaining macOS-runner verification checklist

1. Build with `FC_ENABLE_GPU=ON` under Xcode; confirm the
   `-fblocks` per-file property links (block runtime) and the
   first block invocation works. Record OS/Xcode versions.
2. Probe the data symbols with a small standalone program:
   `kCFBooleanTrue`, `kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder`,
   `kCFTypeDictionaryKeyCallBacks`, `kCFTypeDictionaryValueCallBacks`
   all resolve; the one-entry hardware specification dictionary is
   accepted. (The code falls back to NULL silently, so observation
   needs the probe.)
3. Decode a real intra H.264 frame (avcC) and compare against
   `fc_h264_decode_frame` with tolerance. Observe which pixel
   format the session returns with NULL attributes; confirm
   `'420v'` Cb-first order and, if it ever appears, `'y420'`;
   confirm full-range `'420f'`/`'f420'` falls back to CPU rather
   than decoding with the wrong (BT.601 limited) range. Include an
   emulation-prevention frame (`00 00 03` in slices, settles the
   sample-form choice) and an odd-sized/cropped frame (pixel-buffer
   dimensions versus the format description's clean aperture is
   still unchecked here).
4. Stress the callback path: repeated single-frame calls under
   ASan; garbage input must return an error, never crash; confirm
   the atomic release/acquire handler synchronisation plus the
   always-wait drain hold up under repetition.
5. Confirm empirically at runtime the documented semantics this
   file relies on: `CMSampleBufferCreate` copies the timing/size
   arrays (stack arrays are fine), `CMBlockBufferCreateWithMemoryBlock`
   with NULL allocator/memory owns its storage and
   `ReplaceDataBytes` copies, the session retains what it needs
   from the released spec dictionary, and passing
   `kCVPixelBufferLock_ReadOnly` to *unlock* (matching the lock) is
   accepted on the runner OS.
6. Only after a real frame decodes on the runner, flip the
   capability flags in `fc_device.c`/`fc_platform_backends.c`
   (separate files, separate change).

## Wave 10: final pass audit (syntax-proven, unverified on macOS)

This wave re-checked the five items below against the Apple header
layouts and ownership rules. It proves syntax only: this host has no
Apple SDK or hardware, the Apple-branch check is the forced-define
`clang -D__APPLE__ -fblocks -fsyntax-only` under the lock, and every
runtime statement is a documented-semantics reading the macOS runner
still has to confirm. The CMake per-file `-fblocks` property for this
file under `if(APPLE)` was re-verified present in `CMakeLists.txt`
(lines 253-258). Only `src/gpu/fc_videotoolbox.c` and this document
changed.

### Audit verdicts, by item

1. Session creation attributes / hardware spec dictionary —
   verified, documented, no logic change. The specification is built
   with `CFDictionaryCreateMutable(NULL, 1, &kCFTypeDictionaryKeyCallBacks,
   &kCFTypeDictionaryValueCallBacks)` (callback structs passed by
   address, as they are the struct case, not the data-ref case) and
   one entry is set with `CFDictionarySetValue`. Key/value type
   consistency: the key
   `kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder`
   is a CFStringRef global and the value `kCFBooleanTrue` is a
   CFBooleanRef global; both are dereferenced data symbols modelled
   here as the `void *` type `fc_vtb_cf_type_ref_t`, and the real
   `CFDictionarySetValue` takes `(const void *key, const void *value)`,
   so the modelled types line up with the real ones. The type
   callbacks retain the key and value on set; this file takes no
   separate retain on them, and releasing the dictionary balances
   those retains (both constants are immortal singletons regardless).
   Release timing: `decoder_spec` is released exactly once,
   immediately after `VTDecompressionSessionCreate` returns and
   before the status check branches to teardown, so both paths are
   covered — on success the session is assumed to have copied/
   retained the specification it needs during the create call (the
   CF create-rule assumption this file has always made, now stated
   at both the helper and the call site), and on failure this
   function still owns the dictionary and the same release frees it.
   `decoder_spec` is not referenced again after that release. The
   runner must confirm the copy/retain assumption empirically (a
   use-after-release would show up as a crash or a wrong decoder
   choice under ASan on the first hardware-spec decode).
2. `CMTime` / `CMSampleTimingInfo` layout — one type fixed.
   Real `CMTime` is `{CMTimeValue value (int64_t), CMTimeScale
   timescale (uint32_t), CMTimeFlags flags (uint32_t), CMTimeEpoch
   epoch (int64_t)}`: field order value, timescale, flags, epoch,
   with epoch last (not swapped with flags). The local struct had
   the right order but declared `timescale` as `int32_t`; the size
   and offsets were already identical, only the signedness was
   wrong, and it is now `uint32_t` to match `CMTimeScale` exactly
   (the two assignments changed to `1u` to match). `CMSampleTimingInfo`
   order presentation, decode, duration was already correct and is
   unchanged. Timing values audited at the call site: the exact-size
   `memset` zeroes every field including both epochs and the whole
   duration `CMTime` (flags 0 there, i.e. invalid duration, as
   intended); presentation and decode then get value 0, timescale 1,
   flags 1 (`kCMTimeFlags_Valid`). Compile-time asserts now pin the
   layout on LP64 targets (all current Apple platforms):
   `sizeof(CMTime) == 24`, offsets timescale 8 / flags 12 / epoch 16,
   `sizeof(CMSampleTimingInfo) == 72`. A non-LP64 target would skip
   the asserts rather than fail on `int64_t` alignment differences.
3. Format description creation — verified, documented, no logic
   change. `CMFormatDescriptionCreateFromH264ParameterSets` copies
   the SPS/PPS bytes into the format description it creates, so the
   `sps`/`pps` views (pointing into caller-owned `data` /
   `codec_private`) and the stack `param_ptrs`/`param_sizes` arrays
   only need to live for that call; the views outlive the call
   anyway because the caller buffers do. Failure modes, both
   branches: a nonzero status or a NULL `format_desc` goes to
   teardown with the result still `FC_ERR_UNSUPPORTED` (CPU
   fallback, which surfaces genuinely invalid parameter sets itself)
   and `format_desc` stays NULL so nothing is released; a
   successful create owns its copy of the parameter sets from that
   point on. This is now commented at the call site.
4. Pixel-buffer format acceptance / fourcc packing — verified
   correct, pinned with asserts, no constant changed. OSType-style
   fourccs are packed big-endian (first character most significant):
   `'420v'` is `('4'<<24)|('2'<<16)|('0'<<8)|'v'` = `0x34323076`,
   not the little-endian byte reversal `0x76323034`. Checked values:
   `'h264'` = `0x68323634`, `'y420'` = (`'y'<<24)|('4'<<16)|('2'<<8)|'0'`
   = `0x79343230`, `'420v'` = `0x34323076`, `'420f'` = `0x34323066`,
   `'f420'` = `0x66343230`. Every define already matched that
   packing (the suspected little-endian bug was not present), and
   `_Static_assert`s in the form `CONST == (('a'<<24)|...)` now pin
   all five so a future edit cannot silently reverse one. Acceptance
   is unchanged: only `'y420'` (planar) and `'420v'` (bi-planar)
   have conversion branches; `'420f'`/`'f420'` full-range, 10-bit,
   and every other format stay `FC_ERR_UNSUPPORTED` for CPU fallback.
5. clang-tidy (forced Apple) — re-measured, no new suppressions
   needed. Baseline before this wave's edits and the result after
   are identical: 0 unsuppressed warnings in this file, 26
   `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
   reports suppressed via the 7 wave-9 `NOLINTNEXTLINE` lines (1 in
   the `FC_VTB_RESOLVE` macro covering its 20 expansions, 6 at direct
   exact-size calls), and 474 suppressed warnings in non-user
   headers. The new `_Static_assert`s and the `uint32_t` timescale
   change add no findings, so no further exact-size-copy suppressions
   were added.

### Compile checks done on this Linux host

All under `flock /tmp/framecore-wave4.lock`, compile-only, no tests
run and no benchmarks:

- `gcc` and `clang -O2 -std=c17` with
  `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror`, plain and with `-DFC_GPU_ENABLED`.
  All clean; the Linux stub is untouched by this wave's logic
  changes (the fixed typedef and asserts are inside the Apple
  branch, which the stub compile does not parse).
- Forced Apple branch, syntax only: `clang -std=c17
  -D__APPLE__ -DFC_GPU_ENABLED -fblocks -fsyntax-only` with the
  same warning set. Clean (mandatory check for this wave). This is
  also the check that proves the new fourcc and `CMTime` layout
  `_Static_assert`s hold.
- `clang-tidy` (repo `.clang-tidy`, 18.1.8) with the forced-Apple
  defines, before and after the edits: 0 unsuppressed warnings in
  this file both times; 26 NOLINT-suppressed insecureAPI reports
  and 474 non-user-header warnings suppressed.

### Remaining macOS-runner verification checklist

1. Build with `FC_ENABLE_GPU=ON` under Xcode; confirm the `-fblocks`
   per-file property links (block runtime) and the first block
   invocation works. Record OS/Xcode versions. This also
   type-checks the `uint32_t` timescale and the asserts against the
   real SDK headers instead of the local model.
2. Probe the data symbols with a small standalone program:
   `kCFBooleanTrue`, `kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder`,
   `kCFTypeDictionaryKeyCallBacks`, `kCFTypeDictionaryValueCallBacks`
   all resolve; the one-entry hardware specification dictionary is
   accepted. (The code falls back to NULL silently, so observation
   needs the probe.)
3. Confirm the wave-10 item-1 assumption empirically: after
   `VTDecompressionSessionCreate` returns and the caller releases
   the specification dictionary, the session still decodes
   correctly (ideally under ASan, repeated calls). If the session
   were borrowing the dictionary instead of copying/retaining it,
   this is where it would crash.
4. Decode a real intra H.264 frame (avcC) and compare against
   `fc_h264_decode_frame` with tolerance. Observe which pixel
   format the session returns with NULL attributes; confirm
   `'420v'` Cb-first order and, if it ever appears, `'y420'`;
   confirm full-range `'420f'`/`'f420'` falls back to CPU rather
   than decoding with the wrong (BT.601 limited) range. Include an
   emulation-prevention frame (`00 00 03` in slices, settles the
   sample-form choice) and an odd-sized/cropped frame (pixel-buffer
   dimensions versus the format description's clean aperture is
   still unchecked here).
5. Stress the callback path: repeated single-frame calls under
   ASan; garbage input must return an error, never crash; confirm
   the atomic release/acquire handler synchronisation plus the
   always-wait drain hold up under repetition, including
   `CMFormatDescriptionCreateFromH264ParameterSets` failure on
   garbage SPS/PPS (must fall back, never dereference a NULL
   format description).
6. Only after a real frame decodes on the runner, flip the
   capability flags in `fc_device.c`/`fc_platform_backends.c`
   (separate files, separate change).

## Wave 11: VideoToolbox deepening audit (syntax-proven, unverified on macOS)

This wave re-audited the five items below. It proves syntax only:
this host has no Apple SDK or hardware, the Apple-branch check is
the forced-define `clang -D__APPLE__ -fblocks -fsyntax-only`, and
every runtime statement is a documented-semantics reading the
macOS runner still has to confirm. The CMake per-file `-fblocks`
property for this file under `if(APPLE)` was re-verified present
in `CMakeLists.txt` (lines 253-258). Only
`src/gpu/fc_videotoolbox.c` and this document changed in this
wave. The runner checklist below is coordinated with, but does
not edit, the separate runner-checklist document.

### Audit verdicts, by item

1. `CVPixelBuffer` plane access / stride handling — verified, no
   logic change. For `'420v'` (bi-planar), plane 1 from
   `CVPixelBufferGetBaseAddressOfPlane(1)` is the interleaved CbCr
   plane (Cb first) and `CVPixelBufferGetBytesPerRowOfPlane(1)`
   can exceed the packed chroma row width `ceil(width/2)*2` when
   the row is padded to an alignment boundary. The converter
   requires `cbcr_stride >= 2*ceil(width/2)`, advances chroma rows
   by `cbcr_stride` (not by the packed width), and reads Cb/Cr at
   `(x/2)*2` / `(x/2)*2+1` on row `y/2`; the largest intra-row
   offset `((width-1)/2)*2+1` is `< 2*chroma_width` for both even
   and odd widths, so row padding is never read. The luma stride
   follows the same shape (`>= width`, advance by stride), as do
   the planar `'y420'` U/V strides (`>= ceil(width/2)`). The audit
   is now written at both converters and at the bi-planar call
   site where the strides are fetched. Still unchecked here, as
   in earlier waves: pixel-buffer dimensions versus the format
   description's clean aperture on cropped/odd-sized frames.
2. Format description from parameter sets — verified, one type
   tightened. The pointer array is now declared with exactly the
   real parameter type, `const uint8_t *const param_ptrs[2] =
   {sps.ptr, pps.ptr}` (decaying to `const uint8_t *const *`), with
   `const size_t param_sizes[2] = {sps.len, pps.len}` alongside:
   `parameterSetCount` 2, SPS first and PPS second, each size
   matching its pointer, each view keeping its NAL header byte
   (both the avcC parser and the Annex B iterator start at the
   header), and `NALUnitHeaderLength` 4 matching the 4-byte
   lengths `fc_vtb_build_sample` emits. Lifetime is as documented
   in wave 10: the create call copies the SPS/PPS bytes into the
   format description, so the stack arrays need to live only for
   the call and the caller-owned views outlive it anyway. A
   nonzero status or NULL result still goes to teardown with
   `FC_ERR_UNSUPPORTED` (CPU fallback) and nothing released.
3. `VTDecompressionSessionDecodeFrameWithOutputHandler` flags —
   documented, value unchanged. Bit 0 (`1u << 0`) is
   `kVTDecodeFrame_EnableAsynchronousDecompression`; the call now
   passes the named constant `FC_VTB_DECODE_FLAGS_NONE` (`0u`)
   instead of a magic `0u`, i.e. it deliberately does not request
   asynchronous decompression. On the header reading, flags 0
   requests synchronous decode with respect to handler delivery
   (the handler runs before the submit returns). The code does
   not rely on that timing either way: the
   `VTDecompressionSessionWaitForAsynchronousFrames` call runs
   inside the handler block's scope, before the result struct is
   read and before any teardown, and the acquire-load of
   `done` fails closed if the handler never ran (for example on
   a submit error). So a handler-form implementation that queues
   delivery despite flags 0 is still drained correctly, and a
   synchronous one needs no drain. Which timing/thread the
   runner OS actually uses for flags 0 is a runner confirmation
   item below.
4. Session invalidation on error paths — verified, comment
   expanded, no logic change. `fc_vtb_decode_done` is the single
   exit after `fc_vtb_api_load`: every failure `goto` (api load,
   format description, block buffer create/replace, sample buffer
   create, session create, decode submit, the done/status/image
   check, the dimension check, and the pixel lock) lands there,
   the success path falls through there, and there is no `return`
   between `VTDecompressionSessionCreate` and that label. The
   session is invalidated immediately before its `CFRelease`,
   exactly once and only when non-NULL, on every post-create exit;
   pre-create exits have `session == NULL` and skip both calls.
   A failed `api_load` also lands there with all handles already
   NULL (its failure path dlclosed them), so the unload guard
   does not double-close.
5. clang-tidy (forced Apple) — re-measured, no new suppressions
   needed. Before this wave's edits and after them the counts are
   identical: 0 unsuppressed warnings in this file, 26
   `clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`
   reports suppressed via the 7 wave-9 `NOLINTNEXTLINE` lines
   (1 in the `FC_VTB_RESOLVE` macro covering its 20 expansions,
   6 at direct exact-size calls), and 474 suppressed warnings in
   non-user headers. This wave's edits add no `memcpy`/`memset`,
   so no further exact-size-copy suppressions were added.

### Compile checks done on this Linux host

All under `flock /tmp/framecore-wave4.lock`, compile-only, no
tests run and no benchmarks:

- `gcc` and `clang -O2 -std=c17` with
  `-Isrc -Iinclude -Wall -Wextra -Wpedantic -Wshadow -Wformat=2
  -Wconversion -Wsign-conversion -Werror`, plain and with
  `-DFC_GPU_ENABLED`. All clean; the Linux stub is untouched by
  this wave's changes (the edited code is inside the Apple
  branch, which the stub compile does not parse).
- Forced Apple branch, syntax only: `clang -std=c17
  -Isrc -Iinclude -D__APPLE__ -DFC_GPU_ENABLED -fblocks
  -fsyntax-only` with the same warning set. Clean (mandatory
  check for this wave).
- `clang-tidy` (repo `.clang-tidy`) with the forced-Apple
  defines, before and after the edits: 0 unsuppressed warnings
  in this file both times; 26 NOLINT-suppressed insecureAPI
  reports and 474 non-user-header warnings suppressed.

### Remaining macOS-runner verification checklist

Coordinated with the separate runner-checklist document (not
edited here); wave-11-specific confirmations are items 2-5:

1. Build with `FC_ENABLE_GPU=ON` under Xcode; confirm the
   `-fblocks` per-file property links (block runtime) and the
   first block invocation works. Record OS/Xcode versions. This
   also type-checks the tightened `const uint8_t *const *`
   parameter-set arrays against the real SDK signature.
2. Confirm the decodeFlags==0 delivery semantics empirically:
   log the calling thread versus the handler thread and whether
   the handler has run by the time the submit call returns, on
   the runner OS. Either outcome is handled by the unconditional
   wait plus the `done` guard; this step records which one holds.
3. Decode an odd-sized frame whose plane rows are padded
   (`CVPixelBufferGetBytesPerRowOfPlane` greater than the packed
   row width, for both luma and the `'420v'` CbCr plane) and
   compare against `fc_h264_decode_frame` with tolerance, to
   confirm the stride-based row advance and the ceil(width/2)
   chroma bounds, including any clean-aperture/crop difference
   between pixel-buffer and coded dimensions.
4. Confirm the format-description copy assumption at runtime:
   create a format description from SPS/PPS, then overwrite the
   caller buffers the views pointed into, and confirm decode
   still works (a standalone probe mirroring the call is enough);
   garbage SPS/PPS must fall back to CPU by the error path,
   never dereference a NULL format description.
5. Exercise the error exits under ASan with repeated calls
   (garbage SPS/PPS, truncated sample, submit failure) and
   confirm the session is invalidated then released exactly
   once on each path with no crash or leak, and that the
   wave-10 specification-dictionary copy assumption still holds.
6. Carry over the earlier waves' items: probe the optional data
   symbols, decode a real intra frame (avcC) with tolerance
   including an emulation-prevention frame, observe the returned
   pixel format, confirm full-range formats fall back to CPU,
   stress the callback path under ASan, and only then flip the
   capability flags in `fc_device.c`/`fc_platform_backends.c`
   (separate files, separate change).
