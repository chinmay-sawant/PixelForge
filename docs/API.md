# FrameCore API index

This index was generated from the public headers under `include/framecore/` on 2026-12-28. It lists every declared function and public type found there, header by header. Signatures are copied from the headers with whitespace collapsed to one line. Return types are the text before the function name in the declaration.

`docs/ABI.md` is the frozen snapshot from the wave 4 audit (206 declared functions at that time). This file is the living index. If the two disagree, the headers win and this file should be regenerated.

## Counts

| Item | Count |
| --- | --- |
| Public headers (`include/framecore/*.h`) | 33 |
| Declared functions | 206 |
| Struct typedefs, complete | 18 |
| Struct typedefs, opaque (incomplete) | 7 |
| Struct typedefs, total | 25 |
| Enum typedefs | 10 |
| Function-pointer typedefs | 3 |
| Other typedefs | 0 |
| Typedefs, total | 38 |
| Macros (`#define FC_*`) | 11 |

Struct counts count typedefs. A complete struct contributes one, and so does an opaque struct such as `fc_arena_t`. Member counts for complete structs are in the per-header tables below.

## Headers at a glance

| Header | Functions | Structs | Enums | Macros |
| --- | --- | --- | --- | --- |
| [`fc_aac.h`](#fc_aach) | 3 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_accel.h`](#fc_accelh) | 2 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_alloc.h`](#fc_alloch) | 24 | 4 (2 complete, 2 opaque) | 0 | 0 |
| [`fc_audio.h`](#fc_audioh) | 10 | 3 (3 complete, 0 opaque) | 1 | 3 |
| [`fc_audio_ops.h`](#fc_audio_opsh) | 6 | 0 (0 complete, 0 opaque) | 1 | 0 |
| [`fc_av1.h`](#fc_av1h) | 2 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_avi.h`](#fc_avih) | 1 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_bmp.h`](#fc_bmph) | 4 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_buffer.h`](#fc_bufferh) | 22 | 2 (2 complete, 0 opaque) | 0 | 0 |
| [`fc_checked.h`](#fc_checkedh) | 7 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_color.h`](#fc_colorh) | 4 | 2 (2 complete, 0 opaque) | 0 | 0 |
| [`fc_cpu.h`](#fc_cpuh) | 6 | 1 (1 complete, 0 opaque) | 1 | 0 |
| [`fc_deflate.h`](#fc_deflateh) | 6 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_device.h`](#fc_deviceh) | 3 | 1 (1 complete, 0 opaque) | 1 | 0 |
| [`fc_error.h`](#fc_errorh) | 1 | 0 (0 complete, 0 opaque) | 1 | 0 |
| [`fc_fft.h`](#fc_ffth) | 2 | 1 (1 complete, 0 opaque) | 0 | 0 |
| [`fc_filter.h`](#fc_filterh) | 11 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_flac.h`](#fc_flach) | 5 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_h264.h`](#fc_h264h) | 2 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_h265.h`](#fc_h265h) | 2 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_image.h`](#fc_imageh) | 12 | 3 (3 complete, 0 opaque) | 1 | 2 |
| [`fc_jpeg.h`](#fc_jpegh) | 4 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_log.h`](#fc_logh) | 4 | 0 (0 complete, 0 opaque) | 1 | 5 |
| [`fc_mkv_write.h`](#fc_mkv_writeh) | 1 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_mp3.h`](#fc_mp3h) | 3 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_png.h`](#fc_pngh) | 4 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_ppm.h`](#fc_ppmh) | 4 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_thread.h`](#fc_threadh) | 24 | 4 (0 complete, 4 opaque) | 0 | 0 |
| [`fc_transform.h`](#fc_transformh) | 7 | 0 (0 complete, 0 opaque) | 2 | 0 |
| [`fc_video.h`](#fc_videoh) | 11 | 4 (3 complete, 1 opaque) | 1 | 1 |
| [`fc_vp8.h`](#fc_vp8h) | 2 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_vp9.h`](#fc_vp9h) | 2 | 0 (0 complete, 0 opaque) | 0 | 0 |
| [`fc_wav.h`](#fc_wavh) | 5 | 0 (0 complete, 0 opaque) | 0 | 0 |

## fc_aac.h

ADTS AAC decoding (clean-room): AAC LC profile, channel configurations 1 (mono) and 2 (stereo), no SBR/PS.

Functions: 3. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_aac_decode` | `fc_status_t` | `fc_status_t fc_aac_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)` |
| `fc_aac_decode_file` | `fc_status_t` | `fc_status_t fc_aac_decode_file(const char *path, fc_audio_buffer_t **out)` |
| `fc_aac_probe` | `fc_status_t` | `fc_status_t fc_aac_probe(const uint8_t *data, size_t len, fc_audio_info_t *out, fc_audio_metadata_t *meta)` |

## fc_accel.h

Hardware-accelerated image resize.

Functions: 2. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_accel_resize` | `fc_status_t` | `fc_status_t fc_accel_resize(const fc_image_t *src, uint32_t width, uint32_t height, fc_resize_filter_t filter, fc_device_backend_t requested, fc_image_t **out, fc_device_backend_t *backend_used)` |
| `fc_accel_box_blur` | `fc_status_t` | `fc_status_t fc_accel_box_blur(const fc_image_t *src, uint32_t radius, fc_device_backend_t requested, fc_image_t **out, fc_device_backend_t *backend_used)` |

## fc_alloc.h

Pluggable allocator vtable.

Functions: 24. Structs: 4 (2 complete, 2 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_allocator_default` | `const fc_allocator_t *` | `const fc_allocator_t *fc_allocator_default(void)` |
| `fc_allocator_validate` | `fc_status_t` | `fc_status_t fc_allocator_validate(const fc_allocator_t *alloc)` |
| `fc_mem_alloc` | `void *` | `void *fc_mem_alloc(const fc_allocator_t *alloc, size_t size)` |
| `fc_mem_calloc` | `void *` | `void *fc_mem_calloc(const fc_allocator_t *alloc, size_t count, size_t size)` |
| `fc_mem_realloc` | `void *` | `void *fc_mem_realloc(const fc_allocator_t *alloc, void *ptr, size_t size)` |
| `fc_mem_free` | `void` | `void fc_mem_free(const fc_allocator_t *alloc, void *ptr)` |
| `fc_mem_aligned_alloc` | `void *` | `void *fc_mem_aligned_alloc(size_t size, size_t alignment)` |
| `fc_mem_aligned_free` | `void` | `void fc_mem_aligned_free(void *ptr)` |
| `fc_mem_get_stats` | `void` | `void fc_mem_get_stats(fc_mem_stats_t *out)` |
| `fc_mem_reset_stats` | `void` | `void fc_mem_reset_stats(void)` |
| `fc_arena_create` | `fc_status_t` | `fc_status_t fc_arena_create(size_t block_size, const fc_allocator_t *alloc, fc_arena_t **out)` |
| `fc_arena_alloc` | `void *` | `void *fc_arena_alloc(fc_arena_t *arena, size_t size)` |
| `fc_arena_alloc_aligned` | `void *` | `void *fc_arena_alloc_aligned(fc_arena_t *arena, size_t size, size_t alignment)` |
| `fc_arena_calloc` | `void *` | `void *fc_arena_calloc(fc_arena_t *arena, size_t count, size_t size)` |
| `fc_arena_reset` | `void` | `void fc_arena_reset(fc_arena_t *arena)` |
| `fc_arena_destroy` | `void` | `void fc_arena_destroy(fc_arena_t *arena)` |
| `fc_arena_bytes_used` | `size_t` | `size_t fc_arena_bytes_used(const fc_arena_t *arena)` |
| `fc_arena_bytes_capacity` | `size_t` | `size_t fc_arena_bytes_capacity(const fc_arena_t *arena)` |
| `fc_pool_create` | `fc_status_t` | `fc_status_t fc_pool_create(size_t block_size, size_t alignment, const fc_allocator_t *alloc, fc_pool_t **out)` |
| `fc_pool_acquire` | `void *` | `void *fc_pool_acquire(fc_pool_t *pool)` |
| `fc_pool_release` | `void` | `void fc_pool_release(fc_pool_t *pool, void *ptr)` |
| `fc_pool_destroy` | `void` | `void fc_pool_destroy(fc_pool_t *pool)` |
| `fc_pool_capacity` | `size_t` | `size_t fc_pool_capacity(const fc_pool_t *pool)` |
| `fc_pool_in_use` | `size_t` | `size_t fc_pool_in_use(const fc_pool_t *pool)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_allocator_t` | struct | 5 members (struct fc_allocator) |
| `fc_mem_stats_t` | struct | 6 members |
| `fc_arena_t` | struct (opaque) | opaque (incomplete struct fc_arena); 0 visible members |
| `fc_pool_t` | struct (opaque) | opaque (incomplete struct fc_pool); 0 visible members |

## fc_audio.h

Audio buffer and info types, sample formats, creation, cloning, conversion, and float sample access. (no top comment in the header; inferred from its declarations)

Functions: 10. Structs: 3 (3 complete, 0 opaque). Enums: 1. Macros: 3.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_audio_bytes_per_sample` | `size_t` | `size_t fc_audio_bytes_per_sample(fc_audio_format_t format)` |
| `fc_audio_bits_per_sample` | `int` | `int fc_audio_bits_per_sample(fc_audio_format_t format)` |
| `fc_audio_metadata_init` | `void` | `void fc_audio_metadata_init(fc_audio_metadata_t *meta)` |
| `fc_audio_create` | `fc_status_t` | `fc_status_t fc_audio_create(uint32_t sample_rate, uint32_t channels, fc_audio_format_t format, uint64_t frames, fc_audio_buffer_t **out)` |
| `fc_audio_destroy` | `void` | `void fc_audio_destroy(fc_audio_buffer_t *buf)` |
| `fc_audio_clone` | `fc_status_t` | `fc_status_t fc_audio_clone(const fc_audio_buffer_t *src, fc_audio_buffer_t **out)` |
| `fc_audio_get_info` | `fc_status_t` | `fc_status_t fc_audio_get_info(const fc_audio_buffer_t *buf, fc_audio_info_t *out)` |
| `fc_audio_get_sample_f32` | `fc_status_t` | `fc_status_t fc_audio_get_sample_f32(const fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel, float *out)` |
| `fc_audio_set_sample_f32` | `fc_status_t` | `fc_status_t fc_audio_set_sample_f32(fc_audio_buffer_t *buf, uint64_t frame, uint32_t channel, float value)` |
| `fc_audio_convert` | `fc_status_t` | `fc_status_t fc_audio_convert(const fc_audio_buffer_t *src, fc_audio_format_t format, fc_audio_buffer_t **out)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_audio_format_t` | enum | 6 enumerators: FC_AUDIO_FMT_UNKNOWN, FC_AUDIO_FMT_U8, FC_AUDIO_FMT_S16, FC_AUDIO_FMT_S24, FC_AUDIO_FMT_S32, FC_AUDIO_FMT_F32 |
| `fc_audio_buffer_t` | struct | 6 members |
| `fc_audio_info_t` | struct | 6 members |
| `fc_audio_metadata_t` | struct | 5 members |

### Macros

| Macro | Definition |
| --- | --- |
| `FC_AUDIO_MAX_CHANNELS` | `64u` |
| `FC_AUDIO_MAX_SAMPLE_RATE` | `768000u` |
| `FC_AUDIO_MAX_FRAMES` | `(256ull * 1024ull * 1024ull)` |

## fc_audio_ops.h

Audio operations on buffers: resample, mix, gain, channel volume, stereo pan, and fades. (no top comment in the header; inferred from its declarations)

Functions: 6. Structs: 0 (0 complete, 0 opaque). Enums: 1. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_audio_resample` | `fc_status_t` | `fc_status_t fc_audio_resample(const fc_audio_buffer_t *src, uint32_t target_rate, fc_resample_method_t method, fc_audio_buffer_t **out)` |
| `fc_audio_mix_into` | `fc_status_t` | `fc_status_t fc_audio_mix_into(fc_audio_buffer_t *dst, const fc_audio_buffer_t *src, uint64_t dst_frame, float gain)` |
| `fc_audio_apply_gain` | `fc_status_t` | `fc_status_t fc_audio_apply_gain(fc_audio_buffer_t *buf, float gain)` |
| `fc_audio_set_channel_volume` | `fc_status_t` | `fc_status_t fc_audio_set_channel_volume(fc_audio_buffer_t *buf, uint32_t channel, float volume)` |
| `fc_audio_pan_stereo` | `fc_status_t` | `fc_status_t fc_audio_pan_stereo(fc_audio_buffer_t *buf, float pan)` |
| `fc_audio_apply_fades` | `fc_status_t` | `fc_status_t fc_audio_apply_fades(fc_audio_buffer_t *buf, uint64_t fade_in_frames, uint64_t fade_out_frames)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_resample_method_t` | enum | 2 enumerators: FC_RESAMPLE_LINEAR, FC_RESAMPLE_SINC |

## fc_av1.h

AV1 (AOMedia AV1 Video Codec, low-overhead bitstream format) support is evaluation-tier only: an OBU walk plus sequence-header parsing for probing.

Functions: 2. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_av1_probe` | `fc_status_t` | `fc_status_t fc_av1_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out)` |
| `fc_av1_decode_frame` | `fc_status_t` | `fc_status_t fc_av1_decode_frame(const uint8_t *data, size_t len, fc_image_t **out)` |

## fc_avi.h

Writes an MJPEG AVI.

Functions: 1. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_avi_write_mjpeg_file` | `fc_status_t` | `fc_status_t fc_avi_write_mjpeg_file(const char *path, fc_image_t *const *frames, size_t frame_count, uint32_t fps_num, uint32_t fps_den)` |

## fc_bmp.h

Windows BMP, BITMAPINFOHEADER and later.

Functions: 4. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_bmp_decode` | `fc_status_t` | `fc_status_t fc_bmp_decode(const uint8_t *data, size_t len, fc_image_t **out)` |
| `fc_bmp_decode_file` | `fc_status_t` | `fc_status_t fc_bmp_decode_file(const char *path, fc_image_t **out)` |
| `fc_bmp_encode` | `fc_status_t` | `fc_status_t fc_bmp_encode(const fc_image_t *image, fc_buffer_t *out)` |
| `fc_bmp_encode_file` | `fc_status_t` | `fc_status_t fc_bmp_encode_file(const fc_image_t *image, const char *path)` |

## fc_buffer.h

Growable byte buffer.

Functions: 22. Structs: 2 (2 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_buffer_init` | `void` | `void fc_buffer_init(fc_buffer_t *buf)` |
| `fc_buffer_free` | `void` | `void fc_buffer_free(fc_buffer_t *buf)` |
| `fc_buffer_reset` | `void` | `void fc_buffer_reset(fc_buffer_t *buf)` |
| `fc_buffer_reserve` | `fc_status_t` | `fc_status_t fc_buffer_reserve(fc_buffer_t *buf, size_t extra)` |
| `fc_buffer_append` | `fc_status_t` | `fc_status_t fc_buffer_append(fc_buffer_t *buf, const void *data, size_t len)` |
| `fc_buffer_append_u8` | `fc_status_t` | `fc_status_t fc_buffer_append_u8(fc_buffer_t *buf, uint8_t v)` |
| `fc_buffer_append_u16le` | `fc_status_t` | `fc_status_t fc_buffer_append_u16le(fc_buffer_t *buf, uint16_t v)` |
| `fc_buffer_append_u32le` | `fc_status_t` | `fc_status_t fc_buffer_append_u32le(fc_buffer_t *buf, uint32_t v)` |
| `fc_buffer_append_u16be` | `fc_status_t` | `fc_status_t fc_buffer_append_u16be(fc_buffer_t *buf, uint16_t v)` |
| `fc_buffer_append_u32be` | `fc_status_t` | `fc_status_t fc_buffer_append_u32be(fc_buffer_t *buf, uint32_t v)` |
| `fc_buffer_append_fill` | `fc_status_t` | `fc_status_t fc_buffer_append_fill(fc_buffer_t *buf, uint8_t v, size_t count)` |
| `fc_reader_init` | `void` | `void fc_reader_init(fc_reader_t *r, const uint8_t *data, size_t len)` |
| `fc_reader_remaining` | `size_t` | `size_t fc_reader_remaining(const fc_reader_t *r)` |
| `fc_reader_eof` | `int` | `int fc_reader_eof(const fc_reader_t *r)` |
| `fc_reader_read_u8` | `fc_status_t` | `fc_status_t fc_reader_read_u8(fc_reader_t *r, uint8_t *out)` |
| `fc_reader_read_u16le` | `fc_status_t` | `fc_status_t fc_reader_read_u16le(fc_reader_t *r, uint16_t *out)` |
| `fc_reader_read_u32le` | `fc_status_t` | `fc_status_t fc_reader_read_u32le(fc_reader_t *r, uint32_t *out)` |
| `fc_reader_read_u16be` | `fc_status_t` | `fc_status_t fc_reader_read_u16be(fc_reader_t *r, uint16_t *out)` |
| `fc_reader_read_u32be` | `fc_status_t` | `fc_status_t fc_reader_read_u32be(fc_reader_t *r, uint32_t *out)` |
| `fc_reader_read_bytes` | `fc_status_t` | `fc_status_t fc_reader_read_bytes(fc_reader_t *r, void *out, size_t len)` |
| `fc_reader_skip` | `fc_status_t` | `fc_status_t fc_reader_skip(fc_reader_t *r, size_t len)` |
| `fc_reader_peek_u8` | `fc_status_t` | `fc_status_t fc_reader_peek_u8(const fc_reader_t *r, uint8_t *out)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_buffer_t` | struct | 3 members |
| `fc_reader_t` | struct | 3 members |

## fc_checked.h

Checked size and unsigned arithmetic helpers that report overflow in the result instead of wrapping. (no top comment in the header; inferred from its declarations)

Functions: 7. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_checked_add_size` | `fc_status_t` | `fc_status_t fc_checked_add_size(size_t a, size_t b, size_t *out)` |
| `fc_checked_mul_size` | `fc_status_t` | `fc_status_t fc_checked_mul_size(size_t a, size_t b, size_t *out)` |
| `fc_checked_mul_size3` | `fc_status_t` | `fc_status_t fc_checked_mul_size3(size_t a, size_t b, size_t c, size_t *out)` |
| `fc_checked_add_u32` | `fc_status_t` | `fc_status_t fc_checked_add_u32(uint32_t a, uint32_t b, uint32_t *out)` |
| `fc_checked_mul_u32` | `fc_status_t` | `fc_status_t fc_checked_mul_u32(uint32_t a, uint32_t b, uint32_t *out)` |
| `fc_checked_align_up` | `fc_status_t` | `fc_status_t fc_checked_align_up(size_t value, size_t alignment, size_t *out)` |
| `fc_is_power_of_two_size` | `int` | `int fc_is_power_of_two_size(size_t v)` |

## fc_color.h

Per-pixel colour conversion between RGB, HSV, and YUV. (no top comment in the header; inferred from its declarations)

Functions: 4. Structs: 2 (2 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_rgb_to_hsv` | `void` | `void fc_rgb_to_hsv(uint8_t r, uint8_t g, uint8_t b, fc_hsv_t *out)` |
| `fc_hsv_to_rgb` | `void` | `void fc_hsv_to_rgb(const fc_hsv_t *in, fc_pixel_t *out)` |
| `fc_rgb_to_yuv` | `void` | `void fc_rgb_to_yuv(uint8_t r, uint8_t g, uint8_t b, fc_yuv_t *out)` |
| `fc_yuv_to_rgb` | `void` | `void fc_yuv_to_rgb(const fc_yuv_t *in, fc_pixel_t *out)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_hsv_t` | struct | 3 members |
| `fc_yuv_t` | struct | 3 members |

## fc_cpu.h

CPU feature detection and SIMD backend selection. (no top comment in the header; inferred from its declarations)

Functions: 6. Structs: 1 (1 complete, 0 opaque). Enums: 1. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_cpu_features` | `const fc_cpu_features_t *` | `const fc_cpu_features_t *fc_cpu_features(void)` |
| `fc_simd_best_backend` | `fc_simd_backend_t` | `fc_simd_backend_t fc_simd_best_backend(void)` |
| `fc_simd_backend_is_supported` | `int` | `int fc_simd_backend_is_supported(fc_simd_backend_t backend)` |
| `fc_simd_backend_name` | `const char *` | `const char *fc_simd_backend_name(fc_simd_backend_t backend)` |
| `fc_simd_force_backend` | `fc_status_t` | `fc_status_t fc_simd_force_backend(fc_simd_backend_t backend)` |
| `fc_simd_current_backend` | `fc_simd_backend_t` | `fc_simd_backend_t fc_simd_current_backend(void)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_simd_backend_t` | enum | 7 enumerators: FC_SIMD_SCALAR, FC_SIMD_SSE2, FC_SIMD_SSSE3, FC_SIMD_AVX2, FC_SIMD_AVX512, FC_SIMD_NEON, FC_SIMD_AUTO |
| `fc_cpu_features_t` | struct | 8 members |

## fc_deflate.h

DEFLATE and zlib compression, decompression, and CRC-32/Adler-32 checksums. (no top comment in the header; inferred from its declarations)

Functions: 6. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_crc32` | `uint32_t` | `uint32_t fc_crc32(const uint8_t *data, size_t len)` |
| `fc_adler32` | `uint32_t` | `uint32_t fc_adler32(const uint8_t *data, size_t len)` |
| `fc_deflate_decompress` | `fc_status_t` | `fc_status_t fc_deflate_decompress(const uint8_t *in, size_t in_len, fc_buffer_t *out)` |
| `fc_zlib_decompress` | `fc_status_t` | `fc_status_t fc_zlib_decompress(const uint8_t *in, size_t in_len, fc_buffer_t *out)` |
| `fc_deflate_compress` | `fc_status_t` | `fc_status_t fc_deflate_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out)` |
| `fc_zlib_compress` | `fc_status_t` | `fc_status_t fc_zlib_compress(const uint8_t *in, size_t in_len, fc_buffer_t *out)` |

## fc_device.h

Device and backend enumeration for CPU and optional accelerated backends. (no top comment in the header; inferred from its declarations)

Functions: 3. Structs: 1 (1 complete, 0 opaque). Enums: 1. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_device_enumerate` | `fc_status_t` | `fc_status_t fc_device_enumerate(fc_device_info_t *out, size_t max, size_t *count)` |
| `fc_device_best_video_decode_backend` | `fc_device_backend_t` | `fc_device_backend_t fc_device_best_video_decode_backend(void)` |
| `fc_device_backend_name` | `const char *` | `const char *fc_device_backend_name(fc_device_backend_t backend)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_device_backend_t` | enum | 8 enumerators: FC_DEVICE_CPU, FC_DEVICE_VULKAN, FC_DEVICE_METAL, FC_DEVICE_D3D12, FC_DEVICE_VAAPI, FC_DEVICE_D3D11VA, FC_DEVICE_VIDEOTOOLBOX, FC_DEVICE_MEDIACODEC |
| `fc_device_info_t` | struct | 6 members |

## fc_error.h

Status codes shared by all FrameCore APIs, and their string names. (no top comment in the header; inferred from its declarations)

Functions: 1. Structs: 0 (0 complete, 0 opaque). Enums: 1. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_status_str` | `const char *` | `const char *fc_status_str(fc_status_t status)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_status_t` | enum | 12 enumerators: FC_OK, FC_ERR_INVALID_ARG, FC_ERR_OOM, FC_ERR_IO, FC_ERR_INVALID_FORMAT, FC_ERR_TRUNCATED, FC_ERR_UNSUPPORTED, FC_ERR_OVERFLOW, FC_ERR_BOUNDS, FC_ERR_NOT_FOUND, FC_ERR_INTERNAL, FC_ERR_CANCELED |

## fc_fft.h

Radix-2 FFT on complex samples, and a mono audio spectrum helper in decibels. (no top comment in the header; inferred from its declarations)

Functions: 2. Structs: 1 (1 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_fft` | `fc_status_t` | `fc_status_t fc_fft(const fc_complex_t *in, fc_complex_t *out, size_t n, int inverse)` |
| `fc_audio_spectrum_db` | `fc_status_t` | `fc_status_t fc_audio_spectrum_db(const fc_audio_buffer_t *buf, size_t fft_size, float *out_db)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_complex_t` | struct | 2 members |

## fc_filter.h

Image filters and adjustments: grayscale, blur, sharpen, edge detect, brightness/contrast/saturation, and alpha compositing. (no top comment in the header; inferred from its declarations)

Functions: 11. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_image_to_grayscale` | `fc_status_t` | `fc_status_t fc_image_to_grayscale(const fc_image_t *src, fc_image_t **out)` |
| `fc_image_box_blur` | `fc_status_t` | `fc_status_t fc_image_box_blur(const fc_image_t *src, uint32_t radius, fc_image_t **out)` |
| `fc_image_gaussian_blur` | `fc_status_t` | `fc_status_t fc_image_gaussian_blur(const fc_image_t *src, double sigma, fc_image_t **out)` |
| `fc_image_sharpen` | `fc_status_t` | `fc_status_t fc_image_sharpen(const fc_image_t *src, float amount, fc_image_t **out)` |
| `fc_image_edge_detect` | `fc_status_t` | `fc_status_t fc_image_edge_detect(const fc_image_t *src, fc_image_t **out)` |
| `fc_image_adjust_brightness_contrast` | `fc_status_t` | `fc_status_t fc_image_adjust_brightness_contrast(fc_image_t *image, int brightness, float contrast)` |
| `fc_image_adjust_saturation` | `fc_status_t` | `fc_status_t fc_image_adjust_saturation(fc_image_t *image, float saturation)` |
| `fc_image_adjust_brightness_contrast_copy` | `fc_status_t` | `fc_status_t fc_image_adjust_brightness_contrast_copy(const fc_image_t *src, int brightness, float contrast, fc_image_t **out)` |
| `fc_image_adjust_saturation_copy` | `fc_status_t` | `fc_status_t fc_image_adjust_saturation_copy(const fc_image_t *src, float saturation, fc_image_t **out)` |
| `fc_image_alpha_composite` | `fc_status_t` | `fc_status_t fc_image_alpha_composite(fc_image_t *dst, const fc_image_t *src, int32_t dst_x, int32_t dst_y, float opacity)` |
| `fc_alpha_blend_pixel` | `fc_pixel_t` | `fc_pixel_t fc_alpha_blend_pixel(fc_pixel_t fg, fc_pixel_t bg, float opacity)` |

## fc_flac.h

FLAC decoding (clean-room): STREAMINFO, VORBIS_COMMENT metadata, frames with constant/verbatim/fixed/LPC subframes, Rice residual coding (partitions order 0-5), wasted-bits.

Functions: 5. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_flac_decode` | `fc_status_t` | `fc_status_t fc_flac_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)` |
| `fc_flac_decode_file` | `fc_status_t` | `fc_status_t fc_flac_decode_file(const char *path, fc_audio_buffer_t **out)` |
| `fc_flac_probe` | `fc_status_t` | `fc_status_t fc_flac_probe(const uint8_t *data, size_t len, fc_audio_info_t *out, fc_audio_metadata_t *meta)` |
| `fc_flac_encode` | `fc_status_t` | `fc_status_t fc_flac_encode(const fc_audio_buffer_t *buf, fc_buffer_t *out)` |
| `fc_flac_encode_file` | `fc_status_t` | `fc_status_t fc_flac_encode_file(const fc_audio_buffer_t *buf, const char *path)` |

## fc_h264.h

H.264 (AVC) decoder: intra-only subset.

Functions: 2. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_h264_decode_frame` | `fc_status_t` | `fc_status_t fc_h264_decode_frame(const uint8_t *data, size_t len, const uint8_t *codec_private, size_t cp_len, fc_image_t **out)` |
| `fc_h264_probe` | `fc_status_t` | `fc_status_t fc_h264_probe(const uint8_t *data, size_t len, const uint8_t *codec_private, size_t cp_len, fc_video_stream_info_t *out)` |

## fc_h265.h

Parses VPS/SPS/PPS from Annex B data (or hvcc in codec_private) and fills out (codec H265, w/h from SPS, fps from VUI timing if present).

Functions: 2. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_h265_probe` | `fc_status_t` | `fc_status_t fc_h265_probe(const uint8_t *data, size_t len, const uint8_t *codec_private, size_t cp_len, fc_video_stream_info_t *out)` |
| `fc_h265_decode_frame` | `fc_status_t` | `fc_status_t fc_h265_decode_frame(const uint8_t *data, size_t len, const uint8_t *codec_private, size_t cp_len, fc_image_t **out)` |

## fc_image.h

Image buffer and info types, pixel formats, dimension limits, creation, cloning, conversion, and pixel access. (no top comment in the header; inferred from its declarations)

Functions: 12. Structs: 3 (3 complete, 0 opaque). Enums: 1. Macros: 2.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_image_num_channels` | `int` | `int fc_image_num_channels(fc_pixel_format_t format)` |
| `fc_image_bits_per_pixel` | `int` | `int fc_image_bits_per_pixel(fc_pixel_format_t format)` |
| `fc_image_stride_for_width` | `fc_status_t` | `fc_status_t fc_image_stride_for_width(uint32_t width, fc_pixel_format_t format, size_t *out)` |
| `fc_image_validate_dimensions` | `fc_status_t` | `fc_status_t fc_image_validate_dimensions(uint32_t width, uint32_t height)` |
| `fc_image_create` | `fc_status_t` | `fc_status_t fc_image_create(uint32_t width, uint32_t height, fc_pixel_format_t format, fc_image_t **out)` |
| `fc_image_destroy` | `void` | `void fc_image_destroy(fc_image_t *image)` |
| `fc_image_clone` | `fc_status_t` | `fc_status_t fc_image_clone(const fc_image_t *src, fc_image_t **out)` |
| `fc_image_get_info` | `fc_status_t` | `fc_status_t fc_image_get_info(const fc_image_t *image, fc_image_info_t *out)` |
| `fc_image_fill` | `fc_status_t` | `fc_status_t fc_image_fill(const fc_image_t *image, fc_pixel_t color)` |
| `fc_image_get_pixel` | `fc_status_t` | `fc_status_t fc_image_get_pixel(const fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t *out)` |
| `fc_image_set_pixel` | `fc_status_t` | `fc_status_t fc_image_set_pixel(fc_image_t *image, uint32_t x, uint32_t y, fc_pixel_t color)` |
| `fc_image_convert` | `fc_status_t` | `fc_status_t fc_image_convert(const fc_image_t *src, fc_pixel_format_t format, fc_image_t **out)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_pixel_format_t` | enum | 7 enumerators: FC_PIXFMT_UNKNOWN, FC_PIXFMT_GRAY8, FC_PIXFMT_GRAY_ALPHA8, FC_PIXFMT_RGB24, FC_PIXFMT_BGR24, FC_PIXFMT_RGBA32, FC_PIXFMT_BGRA32 |
| `fc_pixel_t` | struct | 4 members |
| `fc_image_t` | struct | 6 members |
| `fc_image_info_t` | struct | 7 members |

### Macros

| Macro | Definition |
| --- | --- |
| `FC_IMAGE_MAX_DIMENSION` | `16384u` |
| `FC_IMAGE_MAX_PIXELS` | `(64u * 1024u * 1024u)` |

## fc_jpeg.h

Baseline JPEG (SOF0), Huffman coding, 8-bit samples.

Functions: 4. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_jpeg_decode` | `fc_status_t` | `fc_status_t fc_jpeg_decode(const uint8_t *data, size_t len, fc_image_t **out)` |
| `fc_jpeg_decode_file` | `fc_status_t` | `fc_status_t fc_jpeg_decode_file(const char *path, fc_image_t **out)` |
| `fc_jpeg_encode` | `fc_status_t` | `fc_status_t fc_jpeg_encode(const fc_image_t *image, fc_buffer_t *out, int quality)` |
| `fc_jpeg_encode_file` | `fc_status_t` | `fc_status_t fc_jpeg_encode_file(const fc_image_t *image, const char *path, int quality)` |

## fc_log.h

Log level control, log output destination, formatted log writes, and `FC_LOG_*_MSG` macros. (no top comment in the header; inferred from its declarations)

Functions: 4. Structs: 0 (0 complete, 0 opaque). Enums: 1. Macros: 5.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_log_set_level` | `void` | `void fc_log_set_level(fc_log_level_t level)` |
| `fc_log_get_level` | `fc_log_level_t` | `fc_log_level_t fc_log_get_level(void)` |
| `fc_log_set_file` | `void` | `void fc_log_set_file(FILE *file)` |
| `fc_log_write` | `void` | `void fc_log_write(fc_log_level_t level, const char *tag, const char *fmt, ...)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_log_level_t` | enum | 6 enumerators: FC_LOG_TRACE, FC_LOG_DEBUG, FC_LOG_INFO, FC_LOG_WARN, FC_LOG_ERROR, FC_LOG_NONE |

### Macros

| Macro | Definition |
| --- | --- |
| `FC_LOG_TRACE_MSG(tag, ...)` | `fc_log_write(FC_LOG_TRACE, (tag), __VA_ARGS__)` |
| `FC_LOG_DEBUG_MSG(tag, ...)` | `fc_log_write(FC_LOG_DEBUG, (tag), __VA_ARGS__)` |
| `FC_LOG_INFO_MSG(tag, ...)` | `fc_log_write(FC_LOG_INFO, (tag), __VA_ARGS__)` |
| `FC_LOG_WARN_MSG(tag, ...)` | `fc_log_write(FC_LOG_WARN, (tag), __VA_ARGS__)` |
| `FC_LOG_ERROR_MSG(tag, ...)` | `fc_log_write(FC_LOG_ERROR, (tag), __VA_ARGS__)` |

## fc_mkv_write.h

Remuxes the video track(s) of a supported container file (MP4/MOV, Matroska/WebM, AVI) into a Matroska file by copying samples without re-encoding.

Functions: 1. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_video_remux_mkv` | `fc_status_t` | `fc_status_t fc_video_remux_mkv(const char *input_path, const char *output_path)` |

## fc_mp3.h

MPEG audio Layer III decoding (clean-room): MPEG 1/2/2.5, mono, stereo and joint stereo (including intensity/MS), free-format bitrate is unsupported.

Functions: 3. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_mp3_decode` | `fc_status_t` | `fc_status_t fc_mp3_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)` |
| `fc_mp3_decode_file` | `fc_status_t` | `fc_status_t fc_mp3_decode_file(const char *path, fc_audio_buffer_t **out)` |
| `fc_mp3_probe` | `fc_status_t` | `fc_status_t fc_mp3_probe(const uint8_t *data, size_t len, fc_audio_info_t *out, fc_audio_metadata_t *meta)` |

## fc_png.h

PNG decode: color types 0, 2, 3, 4, 6 at bit depths 1, 2, 4, 8, 16 (16-bit samples reduced to 8, sub-byte gray packed per spec), all five row filters, interlace type 0 only.

Functions: 4. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_png_decode` | `fc_status_t` | `fc_status_t fc_png_decode(const uint8_t *data, size_t len, fc_image_t **out)` |
| `fc_png_decode_file` | `fc_status_t` | `fc_status_t fc_png_decode_file(const char *path, fc_image_t **out)` |
| `fc_png_encode` | `fc_status_t` | `fc_status_t fc_png_encode(const fc_image_t *image, fc_buffer_t *out)` |
| `fc_png_encode_file` | `fc_status_t` | `fc_status_t fc_png_encode_file(const fc_image_t *image, const char *path)` |

## fc_ppm.h

Binary P6 (RGB24), P5 (GRAY8) and ASCII P3/P2 PPM/PGM.

Functions: 4. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_ppm_decode` | `fc_status_t` | `fc_status_t fc_ppm_decode(const uint8_t *data, size_t len, fc_image_t **out)` |
| `fc_ppm_decode_file` | `fc_status_t` | `fc_status_t fc_ppm_decode_file(const char *path, fc_image_t **out)` |
| `fc_ppm_encode` | `fc_status_t` | `fc_status_t fc_ppm_encode(const fc_image_t *image, fc_buffer_t *out)` |
| `fc_ppm_encode_file` | `fc_status_t` | `fc_status_t fc_ppm_encode_file(const fc_image_t *image, const char *path)` |

## fc_thread.h

Portable threads, mutexes, condition variables, fixed and bounded thread pools, and parallel-for over ranges. (no top comment in the header; inferred from its declarations)

Functions: 24. Structs: 4 (0 complete, 4 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_thread_hardware_concurrency` | `size_t` | `size_t fc_thread_hardware_concurrency(void)` |
| `fc_thread_create` | `fc_status_t` | `fc_status_t fc_thread_create(fc_thread_t **out, fc_thread_fn fn, void *arg)` |
| `fc_thread_join` | `fc_status_t` | `fc_status_t fc_thread_join(fc_thread_t *thread)` |
| `fc_thread_destroy` | `void` | `void fc_thread_destroy(fc_thread_t *thread)` |
| `fc_mutex_create` | `fc_status_t` | `fc_status_t fc_mutex_create(fc_mutex_t **out)` |
| `fc_mutex_lock` | `void` | `void fc_mutex_lock(fc_mutex_t *mutex)` |
| `fc_mutex_unlock` | `void` | `void fc_mutex_unlock(fc_mutex_t *mutex)` |
| `fc_mutex_destroy` | `void` | `void fc_mutex_destroy(fc_mutex_t *mutex)` |
| `fc_cond_create` | `fc_status_t` | `fc_status_t fc_cond_create(fc_cond_t **out)` |
| `fc_cond_wait` | `fc_status_t` | `fc_status_t fc_cond_wait(fc_cond_t *cond, fc_mutex_t *mutex)` |
| `fc_cond_signal` | `fc_status_t` | `fc_status_t fc_cond_signal(fc_cond_t *cond)` |
| `fc_cond_broadcast` | `fc_status_t` | `fc_status_t fc_cond_broadcast(fc_cond_t *cond)` |
| `fc_cond_destroy` | `void` | `void fc_cond_destroy(fc_cond_t *cond)` |
| `fc_tpool_create` | `fc_status_t` | `fc_status_t fc_tpool_create(size_t workers, fc_tpool_t **out)` |
| `fc_tpool_submit` | `fc_status_t` | `fc_status_t fc_tpool_submit(fc_tpool_t *pool, fc_task_fn fn, void *arg)` |
| `fc_tpool_wait` | `void` | `void fc_tpool_wait(fc_tpool_t *pool)` |
| `fc_tpool_destroy` | `void` | `void fc_tpool_destroy(fc_tpool_t *pool)` |
| `fc_tpool_workers` | `size_t` | `size_t fc_tpool_workers(const fc_tpool_t *pool)` |
| `fc_tpool_create_bounded` | `fc_status_t` | `fc_status_t fc_tpool_create_bounded(size_t workers, size_t capacity, fc_tpool_t **out)` |
| `fc_tpool_try_submit` | `fc_status_t` | `fc_status_t fc_tpool_try_submit(fc_tpool_t *pool, fc_task_fn fn, void *arg)` |
| `fc_tpool_cancel_pending` | `size_t` | `size_t fc_tpool_cancel_pending(fc_tpool_t *pool)` |
| `fc_tpool_default` | `fc_tpool_t *` | `fc_tpool_t *fc_tpool_default(void)` |
| `fc_tpool_default_shutdown` | `void` | `void fc_tpool_default_shutdown(void)` |
| `fc_parallel_for` | `fc_status_t` | `fc_status_t fc_parallel_for(fc_tpool_t *pool, size_t count, size_t grain, fc_range_fn fn, void *ctx)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_thread_t` | struct (opaque) | opaque (incomplete struct fc_thread); 0 visible members |
| `fc_thread_fn` | typedef (function pointer) | callback: int (*)(void *arg) |
| `fc_mutex_t` | struct (opaque) | opaque (incomplete struct fc_mutex); 0 visible members |
| `fc_cond_t` | struct (opaque) | opaque (incomplete struct fc_cond); 0 visible members |
| `fc_tpool_t` | struct (opaque) | opaque (incomplete struct fc_tpool); 0 visible members |
| `fc_task_fn` | typedef (function pointer) | callback: void (*)(void *arg) |
| `fc_range_fn` | typedef (function pointer) | callback: void (*)(void *ctx, size_t begin, size_t end) |

## fc_transform.h

Image geometry operations: crop, flips, rotation, and resize, with their filter and rotation enums. (no top comment in the header; inferred from its declarations)

Functions: 7. Structs: 0 (0 complete, 0 opaque). Enums: 2. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_image_crop` | `fc_status_t` | `fc_status_t fc_image_crop(const fc_image_t *src, uint32_t x, uint32_t y, uint32_t width, uint32_t height, fc_image_t **out)` |
| `fc_image_flip_horizontal` | `fc_status_t` | `fc_status_t fc_image_flip_horizontal(const fc_image_t *src, fc_image_t **out)` |
| `fc_image_flip_vertical` | `fc_status_t` | `fc_status_t fc_image_flip_vertical(const fc_image_t *src, fc_image_t **out)` |
| `fc_image_flip_horizontal_inplace` | `fc_status_t` | `fc_status_t fc_image_flip_horizontal_inplace(fc_image_t *image)` |
| `fc_image_flip_vertical_inplace` | `fc_status_t` | `fc_status_t fc_image_flip_vertical_inplace(fc_image_t *image)` |
| `fc_image_rotate` | `fc_status_t` | `fc_status_t fc_image_rotate(const fc_image_t *src, fc_rotation_t rotation, fc_image_t **out)` |
| `fc_image_resize` | `fc_status_t` | `fc_status_t fc_image_resize(const fc_image_t *src, uint32_t width, uint32_t height, fc_resize_filter_t filter, fc_image_t **out)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_rotation_t` | enum | 3 enumerators: FC_ROTATE_90_CW, FC_ROTATE_90_CCW, FC_ROTATE_180 |
| `fc_resize_filter_t` | enum | 4 enumerators: FC_RESIZE_NEAREST, FC_RESIZE_BILINEAR, FC_RESIZE_BICUBIC, FC_RESIZE_LANCZOS |

## fc_video.h

Video container probing and opening, stream and container info, frame extraction, thumbnails, A/V sync, and MJPEG transcode. (no top comment in the header; inferred from its declarations)

Functions: 11. Structs: 4 (3 complete, 1 opaque). Enums: 1. Macros: 1.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_video_probe` | `fc_status_t` | `fc_status_t fc_video_probe(const uint8_t *data, size_t len, fc_video_info_t *out)` |
| `fc_container_open` | `fc_status_t` | `fc_status_t fc_container_open(const uint8_t *data, size_t len, fc_container_t **out)` |
| `fc_container_open_file` | `fc_status_t` | `fc_status_t fc_container_open_file(const char *path, fc_container_t **out)` |
| `fc_container_close` | `void` | `void fc_container_close(fc_container_t *container)` |
| `fc_container_info` | `fc_status_t` | `fc_status_t fc_container_info(const fc_container_t *container, fc_video_info_t *out)` |
| `fc_container_extract_frame` | `fc_status_t` | `fc_status_t fc_container_extract_frame(const fc_container_t *container, uint32_t video_stream_index, int64_t timestamp_us, fc_image_t **out)` |
| `fc_video_extract_thumbnail` | `fc_status_t` | `fc_status_t fc_video_extract_thumbnail(const fc_container_t *container, uint32_t video_stream_index, int64_t timestamp_us, uint32_t width, uint32_t height, fc_image_t **out)` |
| `fc_av_sync_init` | `void` | `void fc_av_sync_init(fc_av_sync_t *sync, int64_t audio_start_us, int64_t video_start_us)` |
| `fc_av_sync_audio_time` | `fc_status_t` | `fc_status_t fc_av_sync_audio_time(const fc_av_sync_t *sync, int64_t video_us, int64_t *audio_us)` |
| `fc_av_sync_video_time` | `fc_status_t` | `fc_status_t fc_av_sync_video_time(const fc_av_sync_t *sync, int64_t audio_us, int64_t *video_us)` |
| `fc_video_transcode_mjpeg` | `fc_status_t` | `fc_status_t fc_video_transcode_mjpeg(const char *input_path, const char *output_path, uint32_t width, uint32_t height)` |

### Types

| Type | Kind | Detail |
| --- | --- | --- |
| `fc_video_codec_t` | enum | 9 enumerators: FC_VIDEO_CODEC_UNKNOWN, FC_VIDEO_CODEC_H264, FC_VIDEO_CODEC_H265, FC_VIDEO_CODEC_VP8, FC_VIDEO_CODEC_VP9, FC_VIDEO_CODEC_AV1, FC_VIDEO_CODEC_MJPEG, FC_VIDEO_CODEC_MPEG4, FC_VIDEO_CODEC_OTHER |
| `fc_video_stream_info_t` | struct | 11 members |
| `fc_video_info_t` | struct | 3 members |
| `fc_container_t` | struct (opaque) | opaque (incomplete struct fc_container); 0 visible members |
| `fc_av_sync_t` | struct | 2 members |

### Macros

| Macro | Definition |
| --- | --- |
| `FC_VIDEO_MAX_STREAMS` | `8u` |

## fc_vp8.h

VP8 (evaluation tier): probing parses the uncompressed frame header plus the literal (L(n), probability-128 bool-decoder) fields of the compressed frame header up to the refresh flags (RFC 6386 sections 9.1, 9.2-9.10, 19.1, 19.2); pixel decoding is not implemented and fc_vp8_decode_frame always returns FC_ERR_UNSUPPORTED.

Functions: 2. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_vp8_probe` | `fc_status_t` | `fc_status_t fc_vp8_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out)` |
| `fc_vp8_decode_frame` | `fc_status_t` | `fc_status_t fc_vp8_decode_frame(const uint8_t *data, size_t len, fc_image_t **out)` |

## fc_vp9.h

VP9 (evaluation tier): probing parses only the uncompressed frame header (VP9 bitstream spec section 6.2); pixel decoding is not implemented and fc_vp9_decode_frame always returns FC_ERR_UNSUPPORTED.

Functions: 2. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_vp9_probe` | `fc_status_t` | `fc_status_t fc_vp9_probe(const uint8_t *data, size_t len, fc_video_stream_info_t *out)` |
| `fc_vp9_decode_frame` | `fc_status_t` | `fc_status_t fc_vp9_decode_frame(const uint8_t *data, size_t len, fc_image_t **out)` |

## fc_wav.h

RIFF/WAVE PCM (8 unsigned, 16, 24, 32-bit) and IEEE float (tag 3), including WAVE_FORMAT_EXTENSIBLE with a PCM or float subformat.

Functions: 5. Structs: 0 (0 complete, 0 opaque). Enums: 0. Macros: 0.

### Functions

| Function | Return type | Signature |
| --- | --- | --- |
| `fc_wav_decode` | `fc_status_t` | `fc_status_t fc_wav_decode(const uint8_t *data, size_t len, fc_audio_buffer_t **out)` |
| `fc_wav_decode_file` | `fc_status_t` | `fc_status_t fc_wav_decode_file(const char *path, fc_audio_buffer_t **out)` |
| `fc_wav_encode` | `fc_status_t` | `fc_status_t fc_wav_encode(const fc_audio_buffer_t *buf, fc_buffer_t *out)` |
| `fc_wav_encode_file` | `fc_status_t` | `fc_status_t fc_wav_encode_file(const fc_audio_buffer_t *buf, const char *path)` |
| `fc_wav_probe` | `fc_status_t` | `fc_status_t fc_wav_probe(const uint8_t *data, size_t len, fc_audio_info_t *out, fc_audio_metadata_t *meta)` |

## Internal (not API)

Headers under `src/` are not installed and are not part of the public API, even though the static archive still exports their `fc_k_*` and helper symbols. This list comes from globbing `src/**/*.h` at generation time.

| Header | Why it is internal |
| --- | --- |
| `src/gpu/fc_accel_internal.h` | Accelerated backend entry points behind fc_accel_resize and fc_accel_box_blur. The header says not installed. |
| `src/gpu/fc_device_internal.h` | Single-backend probe contract behind fc_device_enumerate (fc_gpu_probe_*). |
| `src/simd/fc_k_adjust.h` | Brightness/contrast and saturation row kernels. Public callers use fc_image_adjust_* instead. |
| `src/simd/fc_k_adler.h` | Adler-32 kernel behind fc_adler32. |
| `src/simd/fc_k_alpha.h` | Source-over alpha blend row kernel behind fc_alpha_blend_pixel. |
| `src/simd/fc_k_convert.h` | Pixel-format conversion and fill row kernels behind fc_image_convert and fc_image_fill. |
| `src/simd/fc_k_crc.h` | CRC-32 kernel behind fc_crc32. |
| `src/simd/fc_k_dct.h` | 8x8 DCT kernels for the baseline JPEG codec. |
| `src/simd/fc_k_dct_tables.h` | Generated cosine tables included once per translation unit by the DCT kernels; not a standalone header API. |
| `src/simd/fc_k_filter.h` | Plane kernels for box blur, Gaussian blur, and Sobel edge detection behind the fc_image_* filters. |
| `src/simd/fc_k_resize.h` | Resize kernels on float planes and rows behind fc_image_resize. |
| `src/video/fc_container_internal.h` | Parsed-container model shared by the MP4, Matroska, and AVI parsers behind fc_video and fc_container_*. The header says not installed. |

No `fc_d3d12*.h` header was found under `src/` at generation time. The D3D12 backend is `src/gpu/fc_d3d12.c` and declares its entry points through `src/gpu/fc_accel_internal.h`, listed above. The only tables header under `src/` is `src/simd/fc_k_dct_tables.h`, also listed above.

## How this file was generated

Generated on 2026-12-28 by a throwaway Python 3 script run from `/tmp` against the headers in this repository. The script is not checked in. The rules below are the whole method, so the file can be regenerated by anyone with Python 3 and the headers.

Parse rules used:

- Headers are taken in alphabetical order from `include/framecore/*.h`. The C++ wrapper `framecore.hpp` is not a C header and is excluded.
- Purpose line: the first block comment in the header if it appears before the first typedef, `#define`, or function declaration, collapsed to one line and cut at the first sentence. Inside-struct field comments and trailing comments do not count. 15 headers have no such top comment. For those, the purpose line is inferred from the declarations in the header and marked as inferred in the text.
- Macros: every `#define FC_*` line is recorded before any other parsing, with its parameter list if it is function-like. `FC_LOG_*_MSG` macros are listed under Macros in `fc_log.h`, not as functions.
- Preprocessor lines (`#include`, guards, `#pragma`, conditional attribute guards) and `__attribute__((...))` lines are then removed. Block comments are stripped next, so comment text cannot be mistaken for declarations.
- Typedefs are scanned to the semicolon at brace depth zero. `typedef enum { ... } name;` gives one enum and one enumerator per top-level comma in the body. `typedef struct { ... } name;` and `typedef struct tag { ... } name;` give one complete struct. `typedef struct tag name;` with no body is an opaque struct. `typedef ret (*name)(params);` is a function-pointer typedef, counted as a type and never as a function.
- Struct member counts split the struct body on semicolons at brace depth zero, then split each field declaration on top-level commas. A function-pointer field counts as one member. `uint8_t r, g, b, a;` counts as four members. Array brackets are kept with their field and do not add members.
- Functions: after the typedef spans are removed, the remaining text is split on semicolons. A chunk that contains a parenthesis pair and whose identifier before the first `(` starts with `fc_` is a function declaration. The return type is the collapsed text before that identifier. The signature is the collapsed declaration up to the closing parenthesis of the parameter list, with no trailing semicolon.

Known limitations:

- Function-pointer fields in structs, such as the four callbacks in `fc_allocator_t`, count as one member each. The parser does not inspect the callback parameter or return types in member counts. The full field text is in the header.
- Nested anonymous structs, unions, bit-fields with width expressions containing commas, and declarations built by macros would be miscounted. No public header uses those forms at generation time, but the parser would not prove that.
- Macros are listed, not expanded. A function declared through a macro would be missed. No public header declares a function that way at generation time.
- Conditional compilation is not evaluated. Declarations inside `#ifdef` blocks would be counted as always present.
- The `__attribute__` line in front of `fc_log_write` is dropped, so the signature table shows the plain declaration. The attribute is a compiler format check on `fmt`, not part of the C signature.

Spot checks:

| Header | Function | Return type | Signature matches header (whitespace collapsed) |
| --- | --- | --- | --- |
| `fc_accel.h` | `fc_accel_resize` | `fc_status_t` | yes |
| `fc_alloc.h` | `fc_allocator_default` | `const fc_allocator_t *` | yes |
| `fc_h264.h` | `fc_h264_decode_frame` | `fc_status_t` | yes |
| `fc_log.h` | `fc_log_write` | `void` | yes |
| `fc_mkv_write.h` | `fc_video_remux_mkv` | `fc_status_t` | yes |

Each spot-check signature was searched for in the same header with all whitespace collapsed. All five matched. The five were picked to cover a multi-line declaration (`fc_h264_decode_frame`), a declaration behind a conditional attribute (`fc_log_write`), a pointer return (`fc_allocator_default`), a new single-function header (`fc_video_remux_mkv`), and a multi-line header with a following comment (`fc_accel_resize`).

Regeneration and cross-checks without the original script:

```sh
# list headers covered
ls -1 include/framecore/*.h

# find one declaration exactly as written (multi-line declarations need -A)
grep -rn -A3 'fc_accel_resize' include/framecore/fc_accel.h

# cross-check of the function count; anchored at line start so comment mentions and FC_LOG_*_MSG macros do not count
# (works while every declaration starts in column 1 with the function name on that line)
grep -hE '^[A-Za-z_][A-Za-z0-9_ \*]*\bfc_[A-Za-z0-9_]+\(' include/framecore/*.h | wc -l

# internal headers
find src -name '*.h' | sort
```

A full regeneration needs a small parser for the rules above. `grep` alone cannot handle multi-line parameter lists or tell callback typedefs from functions. If counts in this file and `docs/ABI.md` differ, re-run the parser and check the header diff first.
