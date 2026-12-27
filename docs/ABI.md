# FrameCore C ABI and symbol stability

This note freezes the public C ABI as of the wave 4 audit on
2026-12-28. It records what the public headers promise, which symbols
the static library actually defines, and the rules future changes must
follow. The inventory is a snapshot. Wave 4 agents were still landing
files during the audit, so re-run the verification commands at the end
of this file once the wave settles, and expect the two FLAC encode
names below to move from pending to defined.

Snapshot facts:

- Library audited: `/tmp/fc-w4-e8/libframecore.a`, built 2026-12-28
  01:07 IST with one locked CMake build of the `framecore` target only
  (tests and tools off). Earlier builds under `/tmp/fc-w4-final` and
  `/tmp/fc-w4-14` were stale by the time the audit started and were not
  used for the counts below.
- Public headers: 33 files under `include/framecore/`.
- Project version in `CMakeLists.txt`: 0.1.0.
- Platform measured: Linux x86_64, LP64 (`size_t` and pointers are
  8 bytes), GCC, C17.

## What a static library ABI is

FrameCore builds one static library. `CMakeLists.txt` line 155 reads
`add_library(framecore STATIC ${FC_SOURCES})`. There is no shared
library build, no symbol visibility preset, no version script, and no
export macro in the headers or the build file. A grep for
`visibility`, `FC_API`, `__declspec`, and `VERSION_SCRIPT` across
`CMakeLists.txt` and `include/` returns nothing.

That has a plain consequence. In a static archive every global symbol
is available at link time, including the internal kernel symbols
`fc_k_*`. Nothing at the linker level hides them. So for now the ABI
freeze means two things and only two things:

1. The header contract. The declarations in `include/framecore/*.h`
   are the API. A consumer compiles against the headers and links the
   matching archive.
2. The struct layouts. Complete structs in the headers have their
   field order, types, offsets, and sizes frozen as tabled below.

Symbols marked internal in this note are not API even though a linker
will resolve them. Callers who link `fc_k_*` names or the nine extra
symbols listed under "Defined but not declared" are outside the freeze
and can break without notice. When a shared build exists, hidden
visibility plus a version script should make this true at the linker
level too. That work is recommended below and is not implemented.

## Symbol inventory

Method: declared names come from parsing the 33 headers with comments
stripped and matching `fc_name(` call sites in declarations. Defined
names come from `nm -g --defined-only` on the snapshot archive,
filtered to `T fc_*`. The two sets were compared both ways.

| Set | Count |
| --- | --- |
| Public headers | 33 |
| Declared public functions | 206 |
| Defined `fc_*` text symbols in the archive | 398 |
| Defined non-kernel `fc_*` symbols | 213 |
| Defined kernel `fc_k_*` symbols (internal) | 185 |
| Declared and defined | 204 |
| Declared, not defined in snapshot | 2 |
| Defined, not declared in any public header | 9 |

All 398 defined `fc_*` symbols are `T` (text). The archive exports no
`fc_*` data symbols and no non-`fc_*` global symbols at all. There is
no exported global variable to freeze.

### Declared functions, by header

`include/framecore/fc_aac.h` (3): fc_aac_decode, fc_aac_decode_file,
fc_aac_probe

`include/framecore/fc_accel.h` (2): fc_accel_box_blur, fc_accel_resize

`include/framecore/fc_alloc.h` (24): fc_allocator_default,
fc_allocator_validate, fc_arena_alloc, fc_arena_alloc_aligned,
fc_arena_bytes_capacity, fc_arena_bytes_used, fc_arena_calloc,
fc_arena_create, fc_arena_destroy, fc_arena_reset, fc_mem_alloc,
fc_mem_aligned_alloc, fc_mem_aligned_free, fc_mem_calloc, fc_mem_free,
fc_mem_get_stats, fc_mem_realloc, fc_mem_reset_stats, fc_pool_acquire,
fc_pool_capacity, fc_pool_create, fc_pool_destroy, fc_pool_in_use,
fc_pool_release

`include/framecore/fc_audio.h` (10): fc_audio_bits_per_sample,
fc_audio_bytes_per_sample, fc_audio_clone, fc_audio_convert,
fc_audio_create, fc_audio_destroy, fc_audio_get_info,
fc_audio_get_sample_f32, fc_audio_metadata_init,
fc_audio_set_sample_f32

`include/framecore/fc_audio_ops.h` (6): fc_audio_apply_fades,
fc_audio_apply_gain, fc_audio_mix_into, fc_audio_pan_stereo,
fc_audio_resample, fc_audio_set_channel_volume

`include/framecore/fc_av1.h` (2): fc_av1_decode_frame, fc_av1_probe

`include/framecore/fc_avi.h` (1): fc_avi_write_mjpeg_file

`include/framecore/fc_bmp.h` (4): fc_bmp_decode, fc_bmp_decode_file,
fc_bmp_encode, fc_bmp_encode_file

`include/framecore/fc_buffer.h` (22): fc_buffer_append,
fc_buffer_append_fill, fc_buffer_append_u16be, fc_buffer_append_u16le,
fc_buffer_append_u32be, fc_buffer_append_u32le, fc_buffer_append_u8,
fc_buffer_free, fc_buffer_init, fc_buffer_reserve, fc_buffer_reset,
fc_reader_eof, fc_reader_init, fc_reader_peek_u8, fc_reader_read_bytes,
fc_reader_read_u16be, fc_reader_read_u16le, fc_reader_read_u32be,
fc_reader_read_u32le, fc_reader_read_u8, fc_reader_remaining,
fc_reader_skip

`include/framecore/fc_checked.h` (7): fc_checked_add_size,
fc_checked_add_u32, fc_checked_align_up, fc_checked_mul_size,
fc_checked_mul_size3, fc_checked_mul_u32, fc_is_power_of_two_size

`include/framecore/fc_color.h` (4): fc_hsv_to_rgb, fc_rgb_to_hsv,
fc_rgb_to_yuv, fc_yuv_to_rgb

`include/framecore/fc_cpu.h` (6): fc_cpu_features,
fc_simd_backend_is_supported, fc_simd_backend_name,
fc_simd_best_backend, fc_simd_current_backend, fc_simd_force_backend

`include/framecore/fc_deflate.h` (6): fc_adler32, fc_crc32,
fc_deflate_compress, fc_deflate_decompress, fc_zlib_compress,
fc_zlib_decompress

`include/framecore/fc_device.h` (3): fc_device_backend_name,
fc_device_best_video_decode_backend, fc_device_enumerate

`include/framecore/fc_error.h` (1): fc_status_str

`include/framecore/fc_fft.h` (2): fc_audio_spectrum_db, fc_fft

`include/framecore/fc_filter.h` (11): fc_alpha_blend_pixel,
fc_image_adjust_brightness_contrast,
fc_image_adjust_brightness_contrast_copy, fc_image_adjust_saturation,
fc_image_adjust_saturation_copy, fc_image_alpha_composite,
fc_image_box_blur, fc_image_edge_detect, fc_image_gaussian_blur,
fc_image_sharpen, fc_image_to_grayscale

`include/framecore/fc_flac.h` (5): fc_flac_decode, fc_flac_decode_file,
fc_flac_encode, fc_flac_encode_file, fc_flac_probe

`include/framecore/fc_h264.h` (2): fc_h264_decode_frame, fc_h264_probe

`include/framecore/fc_h265.h` (2): fc_h265_decode_frame, fc_h265_probe

`include/framecore/fc_image.h` (12): fc_image_bits_per_pixel,
fc_image_clone, fc_image_convert, fc_image_create, fc_image_destroy,
fc_image_fill, fc_image_get_info, fc_image_get_pixel,
fc_image_num_channels, fc_image_set_pixel,
fc_image_stride_for_width, fc_image_validate_dimensions

`include/framecore/fc_jpeg.h` (4): fc_jpeg_decode, fc_jpeg_decode_file,
fc_jpeg_encode, fc_jpeg_encode_file

`include/framecore/fc_log.h` (4): fc_log_get_level, fc_log_set_file,
fc_log_set_level, fc_log_write

`include/framecore/fc_mkv_write.h` (1): fc_video_remux_mkv

`include/framecore/fc_mp3.h` (3): fc_mp3_decode, fc_mp3_decode_file,
fc_mp3_probe

`include/framecore/fc_png.h` (4): fc_png_decode, fc_png_decode_file,
fc_png_encode, fc_png_encode_file

`include/framecore/fc_ppm.h` (4): fc_ppm_decode, fc_ppm_decode_file,
fc_ppm_encode, fc_ppm_encode_file

`include/framecore/fc_thread.h` (24): fc_cond_broadcast, fc_cond_create,
fc_cond_destroy, fc_cond_signal, fc_cond_wait, fc_mutex_create,
fc_mutex_destroy, fc_mutex_lock, fc_mutex_unlock, fc_parallel_for,
fc_thread_create, fc_thread_destroy, fc_thread_hardware_concurrency,
fc_thread_join, fc_tpool_cancel_pending, fc_tpool_create,
fc_tpool_create_bounded, fc_tpool_default, fc_tpool_default_shutdown,
fc_tpool_destroy, fc_tpool_submit, fc_tpool_try_submit, fc_tpool_wait,
fc_tpool_workers

`include/framecore/fc_transform.h` (7): fc_image_crop,
fc_image_flip_horizontal, fc_image_flip_horizontal_inplace,
fc_image_flip_vertical, fc_image_flip_vertical_inplace,
fc_image_resize, fc_image_rotate

`include/framecore/fc_video.h` (11): fc_av_sync_audio_time,
fc_av_sync_init, fc_av_sync_video_time, fc_container_close,
fc_container_extract_frame, fc_container_info, fc_container_open,
fc_container_open_file, fc_video_extract_thumbnail, fc_video_probe,
fc_video_transcode_mjpeg

`include/framecore/fc_vp8.h` (2): fc_vp8_decode_frame, fc_vp8_probe

`include/framecore/fc_vp9.h` (2): fc_vp9_decode_frame, fc_vp9_probe

`include/framecore/fc_wav.h` (5): fc_wav_decode, fc_wav_decode_file,
fc_wav_encode, fc_wav_encode_file, fc_wav_probe

One extraction detail worth recording. The function pointer typedefs
`fc_thread_fn`, `fc_task_fn`, and `fc_range_fn` in `fc_thread.h` are
types, not functions, and they correctly produce no symbols.

### Declared but not defined (2)

- `fc_flac_encode` (`include/framecore/fc_flac.h` line 25)
- `fc_flac_encode_file` (`include/framecore/fc_flac.h` line 26)

The `fc_flac.h` declarations landed at 01:07:12 IST, about two seconds
after the snapshot archive finished building at 01:07:10. No
implementation existed in `src/` at that point. Shortly afterwards
`src/audio/fc_flac_encode.c` landed defining both names, but it is not
in the snapshot archive. These two are pending, not frozen. Linking
either name against the snapshot archive fails. The next build after
the wave settles should define them, and the counts above will move
from 204 declared-and-defined to 206.

Every other declared function, including the wave 4 additions
`fc_container_extract_frame`, `fc_video_extract_thumbnail`,
`fc_video_transcode_mjpeg`, `fc_h264_decode_frame`, `fc_h264_probe`,
`fc_accel_resize`, `fc_accel_box_blur`, and `fc_video_remux_mkv`, has a
matching `T` symbol in the snapshot archive.

### Defined but not declared in a public header (9)

These are internal helpers. They are declared only in headers under
`src/`, which are not installed.

Declared in `src/video/fc_container_internal.h` (7):
`fc_parsed_container_init`, `fc_parsed_container_free`,
`fc_parsed_add_sample`, `fc_parsed_set_codec_private`,
`fc_mp4_parse_container`, `fc_mkv_parse_container`,
`fc_avi_parse_container`.

Declared in `src/gpu/fc_device_internal.h` (2): `fc_gpu_probe_vulkan`,
`fc_gpu_probe_platform`.

### Kernel symbols (185, internal)

The `fc_k_*` symbols belong to the SIMD kernel families under
`src/simd/`. They are dispatched through each family's unsuffixed
name and are covered in `docs/ARCHITECTURE.md`. Counts by suffix in
the snapshot archive: 34 scalar, 33 SSE2, 33 AVX2, 33 AVX512, 18 NEON,
and 34 unsuffixed dispatchers or range variants. No SSSE3 kernel
symbols are defined. None of the 185 names is public API.

## Struct layouts

Sizes and offsets below come from a small C program run against the
headers (sizeof, _Alignof, offsetof), compiled as C17 on LP64 Linux.
Field types are copied from the headers. "pad" marks bytes the
compiler inserts for alignment. Padding bytes have no defined value
and are never fields.

### fc_pixel_t (`fc_image.h`), size 4, alignment 1

| Field | Type | Offset |
| --- | --- | --- |
| r | uint8_t | 0 |
| g | uint8_t | 1 |
| b | uint8_t | 2 |
| a | uint8_t | 3 |

### fc_image_t (`fc_image.h`), size 40, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| width | uint32_t | 0 |
| height | uint32_t | 4 |
| format | fc_pixel_format_t | 8 |
| pad | 4 bytes | 12 |
| data | uint8_t * | 16 |
| stride | size_t | 24 |
| data_size | size_t | 32 |

### fc_image_info_t (`fc_image.h`), size 40, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| width | uint32_t | 0 |
| height | uint32_t | 4 |
| format | fc_pixel_format_t | 8 |
| channels | int | 12 |
| bits_per_pixel | int | 16 |
| pad | 4 bytes | 20 |
| stride | size_t | 24 |
| data_size | size_t | 32 |

### fc_audio_buffer_t (`fc_audio.h`), size 40, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| sample_rate | uint32_t | 0 |
| channels | uint32_t | 4 |
| frames | uint64_t | 8 |
| format | fc_audio_format_t | 16 |
| pad | 4 bytes | 20 |
| data | uint8_t * | 24 |
| data_size | size_t | 32 |

### fc_audio_info_t (`fc_audio.h`), size 32, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| sample_rate | uint32_t | 0 |
| channels | uint32_t | 4 |
| frames | uint64_t | 8 |
| format | fc_audio_format_t | 16 |
| bits_per_sample | int | 20 |
| duration_seconds | double | 24 |

### fc_audio_metadata_t (`fc_audio.h`), size 644, alignment 4

| Field | Type | Offset |
| --- | --- | --- |
| title | char[128] | 0 |
| artist | char[128] | 128 |
| album | char[128] | 256 |
| comment | char[256] | 384 |
| year | uint32_t | 640 |

### fc_buffer_t (`fc_buffer.h`), size 24, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| data | uint8_t * | 0 |
| len | size_t | 8 |
| cap | size_t | 16 |

### fc_reader_t (`fc_buffer.h`), size 24, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| data | const uint8_t * | 0 |
| len | size_t | 8 |
| pos | size_t | 16 |

### fc_allocator_t (`fc_alloc.h`), size 40, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| malloc_fn | void *(*)(void *, size_t) | 0 |
| calloc_fn | void *(*)(void *, size_t, size_t) | 8 |
| realloc_fn | void *(*)(void *, void *, size_t) | 16 |
| free_fn | void (*)(void *, void *) | 24 |
| ctx | void * | 32 |

### fc_mem_stats_t (`fc_alloc.h`), size 48, alignment 8

Six `size_t` fields at offsets 0, 8, 16, 24, 32, 40:
`live_allocations`, `live_bytes`, `total_allocations`, `total_bytes`,
`peak_live_bytes`, `failed_allocations`.

### Small value structs

| Struct | Header | Size | Align | Fields |
| --- | --- | --- | --- | --- |
| fc_hsv_t | fc_color.h | 12 | 4 | float h (0), s (4), v (8) |
| fc_yuv_t | fc_color.h | 12 | 4 | float y (0), u (4), v (8) |
| fc_complex_t | fc_fft.h | 8 | 4 | float re (0), im (4) |
| fc_cpu_features_t | fc_cpu.h | 32 | 4 | int sse2, ssse3, sse41, avx, avx2, avx512f, avx512bw, neon at 0, 4, ..., 28 |
| fc_av_sync_t | fc_video.h | 16 | 8 | int64_t audio_start_us (0), video_start_us (8) |

### fc_device_info_t (`fc_device.h`), size 84, alignment 4

| Field | Type | Offset |
| --- | --- | --- |
| backend | fc_device_backend_t | 0 |
| available | int | 4 |
| name | char[64] | 8 |
| supports_compute | int | 72 |
| supports_video_decode | int | 76 |
| supports_video_encode | int | 80 |

### fc_video_stream_info_t (`fc_video.h`), size 56, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| codec | fc_video_codec_t | 0 |
| is_audio | int | 4 |
| width | uint32_t | 8 |
| height | uint32_t | 12 |
| fps_num | uint32_t | 16 |
| fps_den | uint32_t | 20 |
| sample_rate | uint32_t | 24 |
| channels | uint32_t | 28 |
| duration_us | int64_t | 32 |
| codec_private | const uint8_t * | 40 |
| codec_private_size | size_t | 48 |

`codec_private` borrows storage owned by the container handle. It
stays valid only while the container is open, per `fc_video.h`.

### fc_video_info_t (`fc_video.h`), size 464, alignment 8

| Field | Type | Offset |
| --- | --- | --- |
| stream_count | uint32_t | 0 |
| pad | 4 bytes | 4 |
| duration_us | int64_t | 8 |
| streams | fc_video_stream_info_t[8] | 16 |

The array bound is `FC_VIDEO_MAX_STREAMS`, currently 8. Changing that
macro changes this struct's size and is an ABI break.

### Opaque types

These are incomplete types in the headers. Only pointers to them cross
the ABI, so their layouts are free to change.

| Type | Header |
| --- | --- |
| fc_arena_t | fc_alloc.h |
| fc_pool_t | fc_alloc.h |
| fc_thread_t | fc_thread.h |
| fc_mutex_t | fc_thread.h |
| fc_cond_t | fc_thread.h |
| fc_tpool_t | fc_thread.h |
| fc_container_t | fc_video.h |

### Enums

Every public enum is 4 bytes on the measured platform. Values are
frozen as written here. Ranges summarize the header definitions.

| Enum | Header | Values |
| --- | --- | --- |
| fc_status_t | fc_error.h | FC_OK = 0; FC_ERR_INVALID_ARG = -1; FC_ERR_OOM = -2; FC_ERR_IO = -3; FC_ERR_INVALID_FORMAT = -4; FC_ERR_TRUNCATED = -5; FC_ERR_UNSUPPORTED = -6; FC_ERR_OVERFLOW = -7; FC_ERR_BOUNDS = -8; FC_ERR_NOT_FOUND = -9; FC_ERR_INTERNAL = -10; FC_ERR_CANCELED = -11 |
| fc_audio_format_t | fc_audio.h | FC_AUDIO_FMT_UNKNOWN = 0 through FC_AUDIO_FMT_F32 = 5 |
| fc_pixel_format_t | fc_image.h | FC_PIXFMT_UNKNOWN = 0 through FC_PIXFMT_BGRA32 = 6 |
| fc_log_level_t | fc_log.h | FC_LOG_TRACE = 0 through FC_LOG_NONE = 5 |
| fc_simd_backend_t | fc_cpu.h | FC_SIMD_SCALAR = 0 through FC_SIMD_NEON = 5; FC_SIMD_AUTO = 100 |
| fc_device_backend_t | fc_device.h | FC_DEVICE_CPU = 0 through FC_DEVICE_MEDIACODEC = 7 |
| fc_video_codec_t | fc_video.h | FC_VIDEO_CODEC_UNKNOWN = 0 through FC_VIDEO_CODEC_OTHER = 8 |
| fc_resample_method_t | fc_audio_ops.h | FC_RESAMPLE_LINEAR = 0, FC_RESAMPLE_SINC = 1 |
| fc_rotation_t | fc_transform.h | FC_ROTATE_90_CW = 0, FC_ROTATE_90_CCW = 1, FC_ROTATE_180 = 2 |
| fc_resize_filter_t | fc_transform.h | FC_RESIZE_NEAREST = 0 through FC_RESIZE_LANCZOS = 3 |

`FC_ERR_CANCELED = -11` is the newest error code, added in wave 4 for
bounded thread pool cancellation. Appending it after
`FC_ERR_INTERNAL = -10` without touching earlier values is the pattern
all future enum additions must follow. `FC_SIMD_AUTO = 100` is an older
gap in the numbering. Leave the gap alone. Renumbering it to 6 would
break any caller that stored the value.

## Freeze rules

These rules bind from this snapshot forward.

1. Enum values never change and are never removed. Add new enumerators
   at the end of the enum, with an explicit value if the existing
   numbering has gaps you want to keep.
2. Struct fields keep their order, names, and types. Never insert,
   remove, rename, or retype a field in a complete public struct.
3. Appending a field to a complete struct changes its size. That is an
   ABI break for any struct the caller allocates, which includes
   `fc_video_info_t`, `fc_audio_metadata_t`, `fc_device_info_t`, and
   the info structs. None of the current structs carries a size or
   version field, so there is no safe way to append yet. Treat a size
   change as a major version break and call it out in the changelog.
   New structs should either be opaque or carry a size field as their
   first member.
4. Changing a function signature is a major version break. Adding a
   function is a minor version change. Removing a function is major.
   Keep error returns in `fc_status_t` for new functions.
5. Prefer opaque handle types for new APIs that own state. The pattern
   already in use for arenas, pools, threads, and containers keeps
   layout freedom for the future.
6. Calling convention is the platform default for C. The headers use
   `extern "C"` guards for C++ callers and no calling convention
   annotations anywhere. Do not add `fastcall`, `stdcall`, or similar
   qualifiers to public declarations.
7. The ABI is per platform width. Layouts were verified on LP64 where
   `size_t` and pointers are 8 bytes. On a 32-bit target `size_t` is
   4 bytes and every struct holding `size_t` or pointer fields shrinks
   with different offsets. Headers and archive must come from the same
   build configuration. Mixing widths breaks.
8. Padding is part of the layout and its contents are undefined. Do
   not compare whole structs with memcmp, and do not expect padding
   bytes to be zero. Field order in C is declaration order, so the
   offsets above hold on any conforming compiler for the same width.
9. Pointer fields keep the ownership the headers state. In
   particular `fc_video_stream_info_t.codec_private` borrows from the
   container, and `fc_image_t.data` / `fc_audio_buffer_t.data` are
   owned by their structs and freed by their destroy functions.
10. Constants that size structs or arrays are ABI. `FC_VIDEO_MAX_STREAMS`
    (8), the fixed char arrays in `fc_audio_metadata_t` and
    `fc_device_info_t`, and the max dimension macros in `fc_image.h`
    and `fc_audio.h` change layouts or limits when changed. Treat edits
    to them as ABI changes.

## Recommendations (not implemented)

Nothing in this section exists in the build or headers today. This
wave owns docs only, so these are written down for a follow-up change.

- Add an export macro and use it on every public declaration once a
  shared build exists. A minimal form:

  ```c
  #if defined(FC_SHARED) && defined(_WIN32)
  #  define FC_API __declspec(dllexport)
  #elif defined(FC_SHARED) && defined(__GNUC__)
  #  define FC_API __attribute__((visibility("default")))
  #else
  #  define FC_API
  #endif
  ```

- Add a shared library option (for example `FC_BUILD_SHARED` mapping
  to `BUILD_SHARED_LIBS`) and compile the library with
  `-fvisibility=hidden` for shared builds. Static builds keep today's
  behavior.
- Ship a version script with any shared build so the dynamic symbol
  table holds exactly the public set, for example:

  ```
  {
      global:
          fc_*;
      local:
          *;
  };
  ```

  The kernel symbols and the nine internal helpers named above would
  then stay local at the dynamic level too.
- Add a CI check that rebuilds the archive and diffs
  `nm -g --defined-only` output against a checked-in symbol list, plus
  a header parse that fails when a declared `fc_*` function has no
  definition. The two pending FLAC encode names are exactly the kind
  of drift this catches.
- Add `static_assert` sizeof checks for the tabled structs to the test
  suite, so a layout change fails a build instead of a consumer.
- Give new complete structs a `size_t size` first field (and consider
  a version field) so future field appends become safe. Existing
  structs cannot gain one without a major break.

## Header self-containment

Each public header was compiled alone in its own translation unit,
`#include "framecore/<name>.h"` with `gcc -std=c17 -fsyntax-only
-Iinclude`, in one locked batch. Result: 33 of 33 headers pass,
including the wave 4 additions `fc_accel.h`, `fc_mkv_write.h`, and the
updated `fc_h264.h` and `fc_flac.h`.

One cosmetic inconsistency, reported and not fixed because headers are
outside this task's ownership: `fc_h265.h` includes its siblings as
`"framecore/fc_image.h"` while the other headers use `"fc_image.h"`.
Both forms pass with `-Iinclude` because the compiler searches the
including file's directory first and then the include path. Pick one
form in a later cleanup if it matters.

## Verification commands

Rebuild the inventory after any header or symbol change. Builds in
this repo run under the wave lock where one is in force.

```sh
# Symbol inventory
nm -g --defined-only /tmp/fc-w4-e8/libframecore.a | grep ' T fc_' | sort -u

# Header self-containment (one locked batch)
flock /tmp/framecore-wave4.lock -c '
  for h in include/framecore/*.h; do
    b=$(basename "$h")
    printf "#include \"framecore/%s\"\nint main(void){return 0;}\n" "$b" > /tmp/e8-one.c
    gcc -std=c17 -fsyntax-only -Iinclude /tmp/e8-one.c || echo "FAIL $b"
  done'
```

For struct layouts, compile a small program that prints `sizeof`,
`_Alignof`, and `offsetof` for each field against the headers, as was
done for the tables above. Compare declared names to defined names by
parsing the headers with comments stripped and matching `fc_name(`
occurrences, then diffing against the `nm` output. That is how the
missing and extra lists in this note were produced.
