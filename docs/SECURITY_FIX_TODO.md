# Security fix todo list (external static review, wave 8)

Source: teammate's static security review (1 Critical, 5 High, 8 Medium, 8 Low).
Status values: OPEN, FIXED (fix code signature present in the tree),
VERIFIED (integration re-ran tests/PoC).
The wave-8 monitor updates rows to FIXED only when it finds the fix code in
the tree, with a file and line citation. The monitor never flips a row to
VERIFIED. Integration agent 20 flips rows to VERIFIED after re-running the
affected tests and PoCs.

| # | Sev | Finding | Location | Owner agent | Status | Evidence (monitor) | PoC verdict |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | Critical | P-frame slice boundary: `peeks[si+1].first_mb` unchecked vs `mb_w*mb_h`, heap overflow in MB decode | `src/video/fc_h264_p.c` p_peek_slices / p_state_decode_p | 1 | VERIFIED | `src/video/fc_h264_p.c:4292` peeks[0] checked against total_mb64. `:4301` later peeks must strictly increase and stay below total_mb64. `:4396` end_mb uses the validated peeks or total_mb64. | CONFIRMED-FIXED. PoC file finding 1: ASan heap-buffer-overflow write on the old tree, clean FC_ERR_INVALID_FORMAT on the new tree, valid control still decodes. |
| 2 | High | P-frame SPS crop signed overflow + OOB read in RGB conversion | `src/video/fc_h264_p.c` p_parse_sps | 1 | VERIFIED | `src/video/fc_h264_p.c:387` crop fields are uint32_t. `:747` crop operands bounded by mb_width*8 and mb_height_map*8 before scaling. `:763` crop sums in uint64_t. `:774` fc_image_validate_dimensions on the cropped size. | CONFIRMED-FIXED for the signed overflow leg (UBSan on old, clean -4 on new). The RGB OOB read leg is code-verified only in the PoC file, finding 2. |
| 3 | High | Uninitialized heap read / OOM suppression in `fc_image_resize` horizontal-first path | `src/filter/fc_resize.c` | 2 | VERIFIED | `src/filter/fc_resize.c:436` vertical pass runs only under `if (status == FC_OK)` after the scratch pool init. Comment at `:432` marks wave8 #3. A failed init no longer gets overwritten before tmp is read. | CONFIRMED-FIXED. PoC file finding 3: old tree returns FC_OK with 256 of 256 garbage pixels on scratch-pool OOM, new tree returns FC_ERR_OOM with out NULL. |
| 4 | High | PNG decompression bomb: inflate up to 512 MiB before expected-size reject | `src/codec/fc_png.c`, `src/codec/fc_deflate.c` | 3 | VERIFIED | `src/codec/fc_png.c:308` expected_raw computed from IHDR with checked maths. `:313` calls fc_zlib_decompress_bounded with expected_raw. Bounded entry point at `src/codec/fc_deflate.c:632`, declared `include/framecore/fc_deflate.h:20`. | CONFIRMED-FIXED. PoC file finding 4: peak live bytes fall from 8,396,800 and 33,587,200 on the old tree to 8,256 and 32,832 on the new tree. |
| 5 | High | JPEG pre-scan allocation ~960 MiB from tiny header | `src/codec/fc_jpeg.c` | 4 | VERIFIED | `src/codec/fc_jpeg.c:37` 768 MiB ceiling FC_JPEG_MAX_DECODE_BYTES. `:867` peak summed with checked arithmetic before plane allocation. `:915` peak over the ceiling returns FC_ERR_OVERFLOW. Coefficients are held for one MCU row only (comment `:25`). See monitor log for the residual full-frame plane note. | CONFIRMED-FIXED for the 960 MiB claim. PoC file finding 5: peak 1,006,632,960 B old at 16384x4096, 204,472,320 B new. The 16384x16384 variant does not reproduce on either tree, and the residual plane allocation is noted for integration to judge. |
| 6 | High | Windows DLL search-order hijacking (unqualified LoadLibrary) | `src/gpu/fc_vulkan.c`, `fc_vulkan_compute.c`, `fc_d3d12.c`, `fc_d3d11va.c` | 5 | VERIFIED | `src/gpu/fc_vulkan.c:58` LoadLibraryExW with LOAD_LIBRARY_SEARCH_SYSTEM32 through a validating shim. `src/gpu/fc_vulkan_compute.c:12729` same shim. `src/gpu/fc_d3d12.c:558` to `:561` dxgi.dll, d3d12.dll and d3dcompiler_47.dll loaded with ExW and SEARCH_SYSTEM32. Grep for bare LoadLibrary calls under src/gpu returns none. fc_d3d11va.c has no LoadLibrary site (link-time d3d11 import). | CONFIRMED-FIXED for fc_vulkan.c, fc_vulkan_compute.c and fc_d3d12.c (source grep plus MinGW compiles, no runtime test possible here). NOT-REPRODUCED for fc_d3d11va.c, which never loads a DLL. PoC file finding 6. |
| 7 | Medium | Thread-pool deadlock: `done_cond` signal instead of broadcast, multiple waiters | `src/thread/fc_tpool.c` | 7 | VERIFIED | `src/thread/fc_tpool.c:163` worker broadcasts done_cond when pending hits 0. `:343` cancel_pending broadcasts too. `:105` stop_and_join broadcasts. No signal on done_cond remains. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 8 | Medium | UAF on bounded pool destroy vs blocked submitters | `src/thread/fc_tpool.c` | 7 | VERIFIED | `src/thread/fc_tpool.c:259` blocked_submitters incremented before the wait, `:265` decremented after. `:359` waiters incremented in fc_tpool_wait. `:394` destroy waits while either count is above 0 before freeing storage. Departing threads broadcast done_cond at `:268` and `:367`. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 9 | Medium | MP3 bit-reservoir unbounded growth | `src/audio/fc_mp3.c` | 8 | FIXED | `src/audio/fc_mp3.c:2070` fc_mp3_reservoir_compact keeps the last 511 bytes (lookback at `:2016`). Called between frames at `:2312` and `:2344`. Append rejects past the 64 KiB live ceiling at `:2018` and `:2034`. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 10 | Medium | NULL deref in `fc_mp3_probe` (`fill_id3v1` before NULL check) | `src/audio/fc_mp3.c` | 8 | VERIFIED | `src/audio/fc_mp3.c:2215` data NULL check now sits before `fc_mp3_fill_id3v1` at `:2219`. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 11 | Medium | PPM allocates full image before validating raster length | `src/codec/fc_ppm.c` | 9 | VERIFIED | `src/codec/fc_ppm.c:218` binary raster length checked against raster_bytes before fc_image_create at `:227`. `:221` ASCII path rejects when sample_count exceeds the remaining bytes. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 12 | Medium | P-decoder SPS poisoning (no dimension validation) + unchecked grid multiplies | `src/video/fc_h264_p.c` | 1 | VERIFIED | `src/video/fc_h264_p.c:774` fc_image_validate_dimensions in p_parse_sps. `:4287` same check in state decode. `:4311` mb_count and mode4_count use fc_checked_mul_size. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 13 | Medium | Unsynchronized logger globals (level/FILE*) | `src/core/fc_log.c` | 10 | VERIFIED | `src/core/fc_log.c:27` and `:28` both globals are _Atomic. Stores at `:52` and `:62`, loads at `:74` and `:83`, all relaxed. Note the file is untracked in git (src/core/ is not committed yet). | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 14 | Medium | Missing compiler/linker hardening flags | `CMakeLists.txt` | 11 | FIXED | `CMakeLists.txt:119` stack protector and stack clash probes. `:129` to `:132` pie, relro, now and noexecstack linker probes. `:171` fc_apply_hardening, `:193` fc_apply_hardening_exe. Applied to the library via fc_apply_common at `:241`. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 15 | Low | `image_valid` size multiplication unchecked on 32-bit | `src/filter/fc_filter.c:44` | 9 | VERIFIED | `src/filter/fc_filter.c:45` packed row bytes come from fc_image_stride_for_width. `:52` stride times (height-1) uses fc_checked_mul_size, then a checked add for the needed size. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 16 | Low | Encoder row-padding leak (PNG) + missing `data_size` row validation (BMP/PPM/JPEG) | `fc_png.c`, `fc_bmp.c`, `fc_ppm.c`, `fc_jpeg.c` | 3, 4, 9 | VERIFIED | `src/codec/fc_png.c:645` appends packed_row_bytes per row, not the full stride. data_size row checks at `src/codec/fc_png.c:567` and `:633`, `src/codec/fc_bmp.c:280`, `src/codec/fc_ppm.c:322` and `src/codec/fc_jpeg.c:1423`. Each requires stride*(height-1) plus packed row bytes with checked arithmetic. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 17 | Low | CLI TOCTOU double-open + `parse_u32` accepts negatives | `tools/fcimg.c` | 12 | FIXED | `tools/fcimg.c:220` decode_image_buffer decodes from the already-read buffer. `:348` audio decode uses the memory variants. cmd_info and cmd_convert reuse their single buffer instead of reopening (diff hunks at the old decode_audio_by_format and decode_image_file call sites). `:705` parse_u32 rejects a non-digit first character, so negatives and signs fail. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 18 | Low | `fc_pool` alignment below `alignof(void*)`; double-release cycles free-list | `src/memory/fc_pool.c` | 13 | VERIFIED | `src/memory/fc_pool.c:169` effective alignment raised to at least _Alignof(void *). `:260` bitmap test in release ignores a block that is not in use, so a double release cannot thread the block twice. Bitmap helpers at `:40`. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 19 | Low | Leak on OOM in `fc_container_wrap` when `data_owned` | `src/video/fc_video.c` | 14 | VERIFIED | `src/video/fc_video.c:287` the calloc failure path frees data when data_owned is set. `:300` the parse failure path frees it the same way. fc_container_open_file at `:379` does not free the buffer again after a wrap failure. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 20 | Low | Remux deletes pre-existing output file on unsupported input | `src/video/fc_mkv_write.c` | 14 | VERIFIED | `src/video/fc_mkv_write.c:365` output_opened flag. `:657` set only after a successful fopen "wb". `:673` remove runs only when output_opened is set, so failures before creation never unlink a pre-existing file. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 21 | Low | `open("/dev/dri/renderD128")` without `O_CLOEXEC` | `src/gpu/fc_platform_backends.c`, `fc_vaapi.c` | 5, 6 | FIXED | `src/gpu/fc_platform_backends.c:99` open with O_CLOEXEC. `src/gpu/fc_vaapi.c:2275` same flag. Grep for renderD128 under src/gpu shows no open without O_CLOEXEC. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |
| 22 | Low | Minor wraparounds: h265 `i+4`, h264 bit_depth signed overflow, `2u*num_units` wrap, avi >4GB truncation, `getenv("PDBG")` debug prints | `fc_h265.c`, `fc_h264.c`, `fc_avi.c`, `fc_h264_p.c` | 1, 15 | FIXED | `src/video/fc_h265.c:334` i above 12 rejected before i+4. `:674` and `:683` start-code scan uses subtraction form (len - i). `src/video/fc_h264.c:734` and `:743` depth above 56 rejected before the (int)depth + 8 cast. `:1054` 2*num_units computed in uint64_t. `src/video/fc_avi.c:1112`, `:1135`, `:1146`, `:1157` sizes past UINT32_MAX fail instead of truncating. Grep for PDBG and getenv under src/video, src/core, tools and include returns no hits. | No verdict yet. SECURITY_POC_RESULTS.md covers findings 1 to 6 only. |

Verification: integration agent re-runs affected tests and PoCs, then flips
rows to VERIFIED. No row is ticked on the fix agent's word alone.

## Monitor log

- 2026-12-28 09:20 IST. Start. Read the 22-row table. Tree already dirty from
  earlier waves, so git diff alone mixes waves. `docs/SECURITY_POC_RESULTS.md`
  does not exist yet. Baseline checks: #3 bug present at
  `src/filter/fc_resize.c` (status overwritten after scratch pool init),
  #7 worker still signals done_cond, #9 reservoir has no compaction,
  #10 NULL check sits after fill_id3v1, #1 end_mb uses unchecked
  peeks[si+1].first_mb. Several gpu files touched seconds earlier
  (fc_vulkan.c 09:20:07, fc_vulkan_compute.c 09:20:14).
- 2026-12-28 09:20 IST. First landing batch hits the tree between 09:20:26
  and 09:20:38: fc_resize.c, fc_tpool.c (still being written, size growing),
  fc_deflate.c and fc_deflate.h, CMakeLists.txt, tools/fcimg.c, fc_ppm.c,
  fc_avi.c, fc_jpeg.c, fc_mkv_write.c, fc_pool.c, fc_h265.c, fc_video.c and
  fc_d3d12.c. fc_png.c, fc_mp3.c, fc_h264_p.c, fc_h264.c, fc_filter.c,
  fc_bmp.c, fc_vaapi.c and fc_d3d11va.c still carry pre-wave timestamps at
  this point.
- 2026-12-28 09:21 IST. Second landing batch: fc_bmp.c 09:20:41,
  fc_mp3.c 09:21:08, fc_png.c 09:21:20, fc_h264_p.c 09:21:27 and
  fc_h264.c 09:21:31. fc_filter.c 09:20:39 and fc_vaapi.c 09:21:15 land in
  the same window. fc_d3d11va.c keeps its 02:58 timestamp (it has no
  LoadLibrary site, see row 6).
- 2026-12-28 09:22 IST. Signature scan of all 22 rows. Every row has its
  fix signature in the tree (citations in the table). Rows flipped
  OPEN to FIXED. None flipped to VERIFIED. PoC file still absent.
- Residual note on #5. The jpeg fix removes the full-frame coefficient
  buffer and adds a 768 MiB peak ceiling with checked sums, but component
  planes are still allocated full-frame before entropy data is validated.
  The code states this at `src/codec/fc_jpeg.c:921`. A tiny header claiming
  the largest legal dimensions can still commit the planes, bounded by
  fc_image_validate_dimensions plus the ceiling. Integration should check
  what the PoC expects here.
- Residual note on #16, BMP and PPM. The data_size check skips when height
  is 0 (`src/codec/fc_bmp.c:271`, `src/codec/fc_ppm.c:313`). Both
  encoders validate dimensions later, so this reads as harmless, but
  integration may want a zero-height case in the PoC set.
- 2026-12-28 09:26 IST. Late edit after the first scan. Agent 1 adds two
  32-bit guards to `src/video/fc_h264_p.c` at 09:26:44 (size 140,645 to
  140,872 bytes). Citations for rows 1, 2 and 12 shift by six lines and
  are updated in the table (now `:4292`, `:4301`, `:4396` for row 1,
  `:747`, `:763`, `:774` for row 2, `:774`, `:4287`, `:4311` for row 12).
  Two more late touches land in the same window: `src/codec/fc_png.c` at
  09:26:21 (same size, row 4 and row 16 citations unchanged) and
  `src/video/fc_h264.c` at 09:26:38 (161,630 to 161,857 bytes, row 22
  citations shift by six lines to `:734`, `:743`, `:1054`).
- 2026-12-28 09:27 IST. `docs/SECURITY_POC_RESULTS.md` lands (agent 16,
  findings 1 to 6 only). Verdicts mirrored into rows 1 to 6. Status stays
  FIXED on every row. Rows 7 to 22 have no PoC verdict yet because the
  file covers findings 1 to 6 only. Integration agent 20 owns the
  VERIFIED flips, including the #5 residual plane question and the #2
  RGB OOB leg, which the PoC file marks code-verified only.

## Wave 8 integration (agent 20)

Polled inputs, all present before verification started:
`docs/SECURITY_POC_RESULTS.md` (agent 16), `docs/BUILD32.md` (agent 17),
the wave-8 section of `docs/FUZZ_CAMPAIGN.md` (agent 18, 60 s per target,
no crash, leak, OOM, or timeout artifact), and the monitor FIXED flips
above (agent 19). All builds and test runs went through
`flock /tmp/framecore-wave4.lock`, serial, `-j2`. No benchmarks ran.

Verification numbers, agent 20 reruns:

- Plain build: `-DFC_WERROR=ON`, Debug, `/tmp/fc-w8-final`. Build exit 0,
  no warnings in the build log. Full ctest once: 51 of 51 passed,
  0 failed (11.05 s).
- ASan+UBSan build (`-DFC_SANITIZERS=address,undefined`): build exit 0.
  Targeted ctest `-R "h264|thread|png|jpeg|resize|mp3|pool|log|ppm|avi|mkv|video_core"`
  passed 16 of 16. Supplementary targeted runs on the same build for the
  pool, filter, and h265 rows (the regex above matches no pool test by
  name) passed `fc_memory`, `fc_filter_color`, and `fc_h265`, 3 of 3.
- TSan build (`-DFC_SANITIZERS=thread`), targets `fc_thread_pool`,
  `fc_thread_pool_pipeline`, and `fc_error_log` only: build exit 0.
  Direct ctest startup fails on this host with "ThreadSanitizer:
  unexpected memory mapping" against the PIE binaries. That is a host
  and ASLR interaction, not a race report. Run under
  `setarch x86_64 -R`, all three pass clean with no ThreadSanitizer
  warning (62 checks, 88 checks, and all checks passed respectively).
- GPU-ON build (`-DFC_ENABLE_GPU=ON`): `fc_accel_fallback` and
  `fc_gpu_vulkan` built and passed 2 of 2. This also covers the
  `fc_vulkan.c` fix compiling in the GPU configuration.

Final status counts: 17 VERIFIED, 5 FIXED, 0 OPEN.

- VERIFIED rows 1 to 6 rest on agent 16 PoC verdicts CONFIRMED-FIXED in
  `docs/SECURITY_POC_RESULTS.md`, plus the reruns above. Row 5 is
  verified for the 960 MiB claim. The residual below still applies.
  Row 2 is verified for the signed-overflow leg. The downstream RGB
  OOB-read leg is code-verified only, as the PoC file states. Row 6 is
  verified for `fc_vulkan.c`, `fc_vulkan_compute.c`, and `fc_d3d12.c`.
  `fc_d3d11va.c` never loads a DLL, so that part of the row is a scope
  correction, not a fix.
- VERIFIED rows 7, 8, 10, 11, 12, 13, 15, 16, 18, 19, and 20 each have a
  dedicated wave-8 regression assert in the tree (concurrent waiters and
  destroy blocked-submitter in `tests/test_thread_pool_pipeline.c`,
  NULL probe in `tests/test_mp3.c`, PPM prealloc peak and encoder
  `data_size` cases in `tests/test_ppm_bmp.c` and `tests/test_png_deflate.c`,
  poisoned SPS in `tests/test_h264_p.c`, concurrent log stress in
  `tests/test_error_log.c` under the TSan run, `image_valid` overflow in
  `tests/test_filter_color.c`, pool alignment and double-release in
  `tests/test_memory.c`, owned-buffer leak balance in
  `tests/test_video_core.c`, pre-existing output preservation in
  `tests/test_mkv_write.c`, and JPEG `data_size` in `tests/test_jpeg.c`).
  Those asserts passed in the plain and ASan+UBSan reruns above. Row 13
  also passed the TSan run with no race report.
- FIXED rows 9, 14, 17, 21, and 22 have the fix code in the tree and the
  full suite passing, but no assert that pins the row. Row 9's 100x
  concat test checks decode correctness, not the reservoir bound. Row 14's
  flags are confirmed in the plain build tree (`flags.make` shows
  `-fstack-protector-strong -fstack-clash-protection`, and the test link
  line shows `-pie -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack`). Row 17's
  negative-argument leg was run live against the plain build `fcimg`
  (usage exit 2, positive resize succeeds). The TOCTOU leg, row 21, and
  row 22's AVI-writer and `PDBG` legs rest on code reading and grep. Row
  22's h265 and h264 legs do have dedicated tests that passed.

Residuals integration is not hiding:

- Row 5: component planes are still allocated full-frame before the
  entropy scan is validated. The PoC peak on the new tree is 195 MiB at
  legal maximum dimensions, bounded by `fc_image_validate_dimensions`
  and the 768 MiB ceiling. The code comment at `src/codec/fc_jpeg.c:921`
  states streaming planes in row bands is deferred. The 960 MiB blowup
  from the finding is gone.
- Row 16, BMP and PPM: the `data_size` check skips when height is 0.
  Both encoders validate dimensions later, so this reads as harmless.
- Row 19: the parse-failure leg is test-pinned. The calloc-failure leg
  follows the same free pattern at `src/video/fc_video.c:287` and is
  code-verified only.
- Row 13: `src/core/fc_log.c` is untracked in git in this working tree
  (`src/core/` was never committed). The build picks it up through the
  source glob, so the fix runs, but a fresh clone still needs the
  `.gitignore` anchor fix and the commit itself. Nothing here was
  committed, tagged, or pushed.
- 32-bit, from agent 17 (`docs/BUILD32.md`), not rerun in this pass: six
  32-bit targets passed (`fc_h264`, `fc_h264_p`, `fc_mp4`, `fc_mkv`,
  `fc_memory`, `fc_png_deflate`). Its one new residual is the bit reader
  `len * 8u` wrap for payloads over 512 MiB on 32-bit. Its h265 `i + 4`
  note reads as superseded by the `i > 12` guard now at
  `src/video/fc_h265.c:334`, and the crafted-SPS wrap test in
  `tests/test_h265.c` passed in the ASan+UBSan rerun above.
- CMake test wire-up needed no edit. `CMakeLists.txt:296` globs
  `tests/test_*.c` with `CONFIGURE_DEPENDS`, and the plain build
  registered 51 tests.
