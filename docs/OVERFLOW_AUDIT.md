# Integer overflow audit (wave 5, phase 11)

Scope. Every multiply, add, shift, and narrowing cast that sizes an
allocation or indexes a buffer in `src/`, with depth on the files the
wave 4 review named and the ones this wave assigned: H.264 plane and
transform math, Matroska EBML sizes and timestamps, MP3 scan growth,
PNG unfilter rows, resize sizes, the memory pool, SIMD kernel indexes,
image strides, and AVI/MP4/Matroska timestamp conversions. Line numbers
are the tree at the end of this audit. Other agents edited the tree
during the audit, so a line number in a file another agent owns may
drift by the time you read this.

Verdict in brief. The three wave 4 fixes from the parent are in and
correct. This audit fixed four more sites, all timestamp arithmetic in
AVI and Matroska. No allocation-size overflow reachable on a 64-bit
host turned up in the free files. The serious open items sit in
`fc_h264.c`, which agent V1 owns this wave. They are reported in detail
below and not edited here.

## Wave 4 fixes, verified by reading

1. Matroska sample cap. `fc_parsed_add_sample` in `src/video/fc_video.c:72`
   to `:81` counts samples across all streams and returns
   `FC_ERR_OVERFLOW` at 1,000,000 entries. The old 1280-to-1 lacing
   amplification now stops at about 40 MB of table. Closed.
2. MP4 linear chunk mapping. `src/video/fc_mp4.c:1127` precomputes
   per-chunk counts with one sorted stsc cursor into a `per_chunk_counts`
   array, instead of rescanning every entry per chunk. Closed.
3. AVI saturating add. The audio base add at `src/video/fc_avi.c:555`
   saturates against `INT64_MAX` before adding. Closed for that site.
   Two neighbouring sites still overflowed. This audit fixed those.

One more fix landed in the tree during this audit. The MP3 scan table
now grows with `fc_checked_mul_size` and a 4,000,000 frame ceiling at
`src/audio/fc_mp3.c:515`, `:938`, and `:943` to `:969`. The reservoir
append uses a checked add and checked doubling at
`src/audio/fc_mp3.c:2013` to `:2024`. I verified the logic and did not
edit the file.

## Fixes applied by this audit

### AVI timestamp arithmetic (`src/video/fc_avi.c`, free file)

`units_to_us` at `:147` computed `(r * per) / den` directly. With scale
and rate both near `UINT32_MAX`, `r` (up to about 4.3e9) times `per`
(up to about 4.3e15) wraps uint64 and returns a timestamp about a
million times too small. The rewrite splits units into quotient and
remainder over rate first, checks the quotient term against
`INT64_MAX` before multiplying, and computes the remainder term as
`(t / rate) * 1e6 + ((t % rate) * 1e6) / rate` where `t = r * scale`
fits uint64 because both factors are under 2^32. The now unused
`gcd_u64` helper was removed. `bytes_to_us` at `:176` now sums through
the new `add_sat_u64` at `:117`, so a saturated first term cannot wrap
back to a small value at `:191`.

The two duration sums at `:815` and `:820` added `last_pts` (which can
be `INT64_MAX` after saturation) to a positive duration with no check.
Signed overflow, undefined behaviour. Both now call the new
`add_sat_i64_u64` at `:128`. Its precondition holds at both sites:
`last_pts` is clamped non-negative in `handle_sample` before it is
stored, and every source of `last_dur_us` is clamped to at most
`INT64_MAX`.

The `avih_micro` pts path at `:589` multiplied `(start + frame_index)`
by a uint32 microsecond value in uint64 and cast the result to int64
with no range check. A product past `INT64_MAX` wrapped negative and
then clamped to 0 at the next line, so a crafted file reported pts 0
for a late frame. It now saturates through `mul_sat_u64`.

PoC inputs were generated in Python (`/tmp/fc-s1/`). A 236-byte AVI
with scale 4294967295, rate 4294967291, and length 4294967290 probed as
duration 4287967300 before the fix and 4294967293999999 after, which is
the exact integer value of `length * scale * 1e6 / rate`. An AVI with
start 4294967295, scale 4294967295, and rate 1000000 probed as duration
-1 before (the wrapped negative sum fell into the ignore branch) and
9223372036854775807 after. An `avih_micro` case with start 4000000000
and micro 3000000000 probed as 3000000000 before and INT64_MAX after.
Regression tests are the three cases in `test_avi_timestamp_saturation`
in `tests/test_avi_mjpeg.c`, which builds the same files byte for byte.

### Matroska Info duration cast (`src/video/fc_mkv.c`, free file)

At `:1153` the code tested `us <= (double)INT64_MAX` before casting a
double duration to int64. `(double)INT64_MAX` rounds to exactly 2^63,
so a crafted Duration element that maps to us == 2^63 passed the test
and the cast overflowed int64, which is undefined behaviour and
produced INT64_MIN on this host. The test is now a strict
`us < 9223372036854775808.0` at `:1158`. The largest double below 2^63
still converts exactly. A 43-byte Matroska file with TimestampScale
1000 and Duration 2^63 probed as duration_us -9223372036854775808
before the fix and -1 (the unset sentinel) after. Regression test:
`test_duration_double_edge` in `tests/test_mkv.c`, with a control case
at 2^63 - 1024 that must still convert.

## Method

Patterns searched over `src/` with grep and then read in context:

- allocation calls (`malloc`, `calloc`, `realloc`, `fc_mem_*`): 80 sites
- `fc_checked_*` call sites: 119, used to check which multiplications
  already had guards
- plain doubling (`cap * 2`): 4 sites
- shifts (`<<`): 218 lines triaged for shift widths fed by input
- narrowing casts (`(size_t)`, `(uint32_t)`, `(int)`): 429 lines triaged
- all int64 timestamp additions and uint64-to-int64 casts, read by hand

Rows below are the sites read in depth: 52 sites. Each row gives the
computation and the verdict. "Safe by argument" means a guard or a
caller bound elsewhere in the tree makes the overflow unreachable, and
the row names that guard. "Fixed" means this audit changed the code.
"Reported" means another wave 5 agent owns the file.

## Audit table

| Subsystem | Site | Computation | Verdict |
|---|---|---|---|
| AVI | `fc_avi.c:147` `units_to_us` | `(r*per)/den` remainder term | Fixed. Decomposition described above |
| AVI | `fc_avi.c:191` `bytes_to_us` | saturated term + remainder term | Fixed sum. `r*1e6` safe by argument: `r <= bytes`, and callers pass one chunk size or a sum of disjoint in-file chunk sizes, so wrapping needs an input past 18 TB in memory |
| AVI | `fc_avi.c:815`, `:820` | `last_pts + last_dur_us` | Fixed with `add_sat_i64_u64` |
| AVI | `fc_avi.c:589` | `(start+index) * avih_micro` cast to int64 | Fixed with `mul_sat_u64` plus cap |
| AVI | `fc_avi.c:555` | audio pts saturating add (wave 4 fix) | Safe, verified |
| AVI | `fc_avi.c:819` | `avih_total * avih_micro`, capped after | Safe by argument. Both uint32, product fits uint64, cap test follows |
| AVI | `fc_avi.c:574` | `audio_bytes += csize`, `frame_index += 1` | Safe by argument. Chunks partition the file, so the sum is at most the input length. `frame_index` increments only after a successful sample add, and the 1M sample cap in `fc_video.c` bounds it |
| Container model | `fc_video.c:81` | 1M total sample ceiling (wave 4 fix) | Safe, verified |
| Container model | `fc_video.c:87`, `:94` | checked doubling and checked bytes for sample table | Safe |
| MP4 (owned by E-MKV2 this wave) | `fc_mp4.c:1127` | linear stsc cursor (wave 4 fix) | Safe, verified |
| MP4 | `fc_mp4.c:132` `mp4_time_us_sat` | seconds*1e6 + remainder term | Safe by argument. Seconds are checked against `INT64_MAX/1e6` before multiplying. Remainder is under the uint32 timescale, so remainder*1e6 fits uint64 |
| MP4 | `fc_mp4.c:175` `mp4_add_sat` | signed saturating add | Safe, verified |
| MP4 | `fc_mp4.c:266` | `(size_t)box_size` for largesize boxes | Safe by argument. `box_size <= remaining` is tested at `:261` before the cast, so the cast is lossless |
| MP4 | `fc_mp4.c:1152` area | `memcpy` of `stsc_count * sizeof(entry)` | Safe by argument. The count was validated against payload size through the checked `mp4_alloc_array` at `fc_mp4.c:194`, so the product equals an already checked byte count |
| MP4 | table entry offsets, e.g. `(size_t)i * 12u` | index into box payload | Safe by argument. Counts are checked against payload length before the loops, so offsets stay inside the buffer |
| MP4 | `fc_mp4.c:1236`, `:1279` | pts and duration saturating adds | Safe, verified |
| MKV | `fc_mkv.c:373` `fc_mkv_ticks_to_us` | `ticks * (scale/1000) + ticks*(scale%1000)/1000` | Safe, verified. `TimestampScale` can be up to 2^64-1 from the file, but both products go through the checked `fc_mkv_mul_i64_u64` at `:331`, which returns `FC_ERR_OVERFLOW`, and the caller propagates it. The decomposition the task asked about cannot overflow silently |
| MKV | `fc_mkv.c:1153` | Info double duration to int64 | Fixed. Strict `< 2^63` test |
| MKV | `fc_mkv.c:232` | `cursor + (size_t)size_value` after EBML vint | Safe by argument. `size_value > limit - cursor` is rejected at `:229` first, so the cast fits size_t on any width, including 32-bit |
| MKV | `fc_mkv.c:625` | `cursor += (size_t)frame_size` | Safe by argument. Frame sizes are summed against `remaining` in the block parser before this loop, so each size fits the remaining buffer |
| MKV | lace size accumulation (`fc_mkv_parse_block`) | Xiph sums with overflow test, EBML deltas through checked add | Safe |
| MP3 | `fc_mp3.c:943` | scan table doubling | Fixed in tree during audit (not by S1). Checked mul for count and bytes, 4M frame ceiling at `:515` |
| MP3 | `fc_mp3.c:2013` | reservoir `len + n` | Fixed in tree during audit (not by S1). Checked add, checked doubling |
| MP3 | decode sample offset at `:2038` area | `(out_frame_pos + t) * channels * 2` | Safe by argument. Total frames are capped at `FC_AUDIO_MAX_FRAMES` (256M) before decoding, so the offset stays under about 1e9 |
| MP3 | gapless trim byte counts | `head * channels * 2`, `kept * channels * 2` | Safe by argument. Same 256M frame cap bounds both |
| MP3 | bit reader `len * 8` | reservoir bit length | Safe. The length is widened to uint64 before multiplying |
| AAC | `fc_aac.c:2178` | `written * channels * bps` output offset | Safe by argument. Written frames are capped at 256M by the scan, channels at 2, bps at 2, so the offset stays near 1e9 |
| AAC | `fc_aac.c:64` | bit reader `len * 8u` in size_t | Safe by argument. The slice length is an ADTS frame length, 13 bits, so at most 8191 bytes regardless of host word size |
| AAC | `fc_aac.c:2088` | cumulative frame total | Safe. Each add is guarded by a `> MAX - frames` test and the invariant `frames <= MAX` holds |
| AAC | `fc_aac.c:543` | Huffman node table `fc_mem_calloc(total, sizeof)` | Safe. Table sizes are static, and `fc_mem_calloc` checks the count-by-size product internally |
| PNG | `fc_png.c:123` | `(size_t)chunk_len_u32` against `remaining - 12` | Safe. `remaining >= 12` is tested first, and a uint32 chunk length fits a 32-bit size_t exactly |
| PNG | `fc_png.c:309` | expected raster size | Safe. Checked mul and add from validated dimensions |
| PNG | `fc_png.c:328`, `:391` area | unfilter row offsets `(size_t)y * row_total + 1` | Safe by argument. `expected = row_total * height` was computed with a checked multiply and `raw.len` must equal it exactly, so every row offset is inside the buffer |
| PNG | `fc_png.c:323` | `bpp_filter` | Safe. Channels at most 4 and bit depth at most 16, both validated in IHDR |
| PNG | `fc_png.c:46` `extract_subbyte` | `x * bitdepth`, shift amount | Safe. Width is at most 16384, bit depth is 1, 2, or 4 on this path, so the shift stays in 0..7 |
| PNG | `fc_png.c:473` | `4u + len` CRC length | Safe. Lengths past 0x7fffffff are rejected at `:455` before this |
| Resize | `fc_resize.c:402` and neighbours | plane element and byte counts | Safe. All go through the local checked `fc_resize_mul_size` at `:31` |
| Resize | `fc_resize.c:131` | scratch pool slots times elems per slot | Safe. Checked mul, slots capped by worker count and row chunks |
| Resize | `fc_resize.c:321` | `(size_t)dst->width * sizeof(uint32_t)` plain | Safe by argument. Dst dimensions passed `fc_image_validate_dimensions` (width at most 16384) before `fc_image_create`, so the product is at most 65536 |
| Resize | `fc_resize.c:121` | `(rows + 7) / grain` | Safe on 64-bit by argument (rows is a uint32 height). See the 32-bit residual list for the hand-built image caveat |
| Pool | `fc_pool.c:41` | chunk payload and total | Safe. Checked mul then two checked adds in `fc_pool_grow` |
| Pool | `fc_pool.c:167` | `block_count * block_size` in release path | Safe by argument. The same product was checked as `payload` in grow before the chunk was created, and neither field changes afterwards |
| Pool | `fc_pool.c:67`, `:152` | `capacity +=`, `in_use +=` plain increments | Safe in practice. Wrapping needs SIZE_MAX blocks, and each chunk allocation fails long before that. Listed under residual notes |
| SIMD resize | `fc_k_resize_scalar.c:121` | `malloc(bound * sizeof(size_t))` plain | Safe by argument. `bound` is capped at about 1M taps by the `extended <= 1048576` test, so the product fits even a 32-bit size_t |
| SIMD resize | `fc_k_resize_scalar.c:43` | `indices[t] * width + x` | Safe by argument. Indexes are clamped to the source length and the caller allocates planes through checked counts |
| SIMD filter | `fc_k_filter_scalar.c:259` area (all backends) | `ym * width + xm` neighbour indexes | Safe by argument. Loop variables are size_t, neighbour indexes clamp to the plane, and plane counts come from the checked `fc_filter_plane_count` |
| SIMD other kernels | DCT, convert, adler loops | fixed 8x8 blocks, size_t row loops | Safe. No input-sized int indexes found |
| Image | `fc_image.c:63`, `:74` | stride and pixel count | Safe. Checked mul |
| Image | `fc_image.c:215` to `:225` | last-row and needed-size checks | Safe. Checked mul and add |
| Image | `fc_image.c:236` | `pixel_offset` row and column terms | Safe. Checked mul and add |
| Image | `fc_image.c:271` | data size in create | Safe. Checked mul after dimension validation |
| Transcode pipeline | `fc_video_pipeline.c:329`, `:337` | `frame_capacity * 2`, `new_capacity * sizeof(ptr)` plain | Safe by argument. Capacity is clamped to the 100000 frame ceiling at `:333`, and the count check at `:322` stops growth past it, so neither plain operation can wrap |
| Filter | `fc_filter.c:523` | `(size_t)ksize * sizeof(double)` plain | Safe by argument. Radius is clamped to 64 at `:518`, so ksize is at most 129 |
| FFT | `fc_fft.c:127` | spectrum byte size | Safe. Checked mul |
| Pool header | `fc_pool.c:28` | align-up of a small struct size | Safe. The checked result cannot fail for a 24-byte struct at max alignment, and the value is only used as a header size |
| Deflate (owned by E-PNG2) | `fc_deflate.c:1095` | `tok_cap * sizeof(token)` plain | Safe by argument, reported only. `tok_cap` is at most `FC_CMP_BLOCK_INPUT`, a compile-time block size |

## Reported-only findings for files other agents own

### H.264 (`src/video/fc_h264.c`, agent V1)

H1. Coded plane and grid allocations use plain multiplies at
`fc_h264.c:4204` to `:4225` and again in the memsets at `:4239` to
`:4246`. Counts such as `(size_t)ctx.coded_w * ctx.coded_h` are computed
in size_t arithmetic before the call, so the checked multiply inside
`fc_mem_calloc` sees an already wrapped count with element size 1.
Coded dimensions reach 262144 by 262144 (macroblock counts are bounded
at 16384 each at `:833` and `:842`), so the byte count reaches about
2^36. Harmless on 64-bit, where calloc fails cleanly. On 32-bit the
count wraps, the plane is undersized, and later writes use the full
coded stride, for example the reconstruction writes at `:2959` area and
the PCM copies. The index multiplies there use size_t too, so the shape
is an undersized allocation plus coded-coordinate writes. Fix by
computing each byte count with `fc_checked_mul_size` and rejecting
coded dimensions that are unreasonable next to the cropped size.

H2. Crop offsets can wrap and defeat the crop check. The multiplies at
`fc_h264.c:894` to `:897` store `cl * 2u` and so on in uint32.
Exp-Golomb values reach past 2^31, so a crop operand of 2147483647
stores 4294967294, and the sums at `:903` and `:904` wrap again in
uint32. Example: coded height 16, top operand 7 (stores 14), bottom
operand 2147483647 (stores 4294967294). The wrapped crop sum is 12,
which passes `crop_y < coded_h`, height becomes 4, and dimensions pass
validation. The final copy at `:4313` to `:4317` then reads plane rows
14 to 17 from a 16-row plane, and chroma rows past the chroma plane as
well. The wave 4 review called the crop multiply a wrong-picture issue
only. The sum wrap is what turns it into an out-of-bounds read.
Fix by checking each operand against coded_w/2 and coded_h/2 (or by
using 64-bit sums) before the comparison at `:905`. I did not build a
full SPS and slice PoC for this one. The arithmetic above is checkable
by hand from the cited lines, and the ue decoder at `:92` accepts the
operand values used.

H3. The 4x4 inverse transform adds clamped dequant values in int32.
Dequant output is clamped to 2e9 at `fc_h264.c:1658`, and with a custom
scaling list at 255, norm adjustment 16, level 16384 (the CAVLC cap at
`:1945` area), and qp 51, one coefficient reaches about 1.07e9 through
the shift path at `:1647`. The horizontal pass at `:1688` to `:1695`
sums pairs and then sums of pairs in int32, which passes INT32_MAX for
coefficients near the maximum. Signed overflow, undefined behaviour,
visible under UBSan. The DC Hadamard paths are fine because their
inputs are DCT levels bounded at 16384 and the scaling multiply widens
to int64 first. Fix by widening the transform intermediates to int64
or clamping dequant output lower.

H4. Plain doubling remains in the NAL list at `fc_h264.c:1262` and the
slice list at `:4165`, each with a plain `new_cap * sizeof` product.
Counts are bounded by the input (each NAL needs a start code), so
wrapping needs an input too large for the address space. Policy fix
for V1, same shape as the MP3 fix that already landed.

Checked and fine in this file: Exp-Golomb leading zeros are capped at
31 (`:112`), level magnitudes at 16384 (`:1945`), se values at about
1e9 (`:140`), and qp stays in 0 to 51 after the modulo at `:2777` and
`:3333`, so the qp additions cannot overflow int.

### MP4 and deflate (owned by E-MKV2 and E-PNG2)

No open overflow found by reading. The table rows above give the
arguments. The one plain product at `fc_mp4.c:1152` area is covered by
the earlier checked allocation, and the deflate token product is
covered by a compile-time block cap.

### Tools

No overflow fix is proposed for `tools/fcimg.c`. It was not edited, per
the ownership note. Its size arithmetic follows the library calls it
makes, and any finding there belongs to the integration agent.

## Residual 32-bit notes

These are places where 64-bit arithmetic carries the safety proof and
a 32-bit `size_t` build needs the guard or the argument named here.

1. H.264 plane and grid allocations and index products (H1 above).
   Real heap overflow shape on 32-bit. Owned by V1.
2. H.264 bit reader length test at `fc_h264.c:74` uses
   `br->len * 8u` in size_t. A NAL payload past 512 MiB wraps the bit
   length on 32-bit. VP9 has the same shape at `src/video/fc_vp9.c:30`.
   MP3 and AAC readers are safe for the reasons in the table.
3. Plain doubling at `fc_h264.c:1262` and `:4165`. Bounded by input
   size in practice, unchecked in code.
4. `fc_resize.c:121` adds 7 to a row count that came from a uint32
   height field. For an image built by `fc_image_create` the height is
   at most 16384 and nothing wraps. A hand-built image struct with
   height near UINT32_MAX is outside the image contract and breaks
   other loops first, so this is a contract note, not a patch.
5. `fc_pool.c:67` and `:152` increment counters without a check.
   Wrapping needs SIZE_MAX chunks or acquisitions, and allocation
   failure stops the pool first. Theoretical only.
6. Loop headers of the form `pos + 8u <= end` in the AVI, MP4, and
   Matroska walkers. `pos` never passes `end`, which never passes the
   input length, so wrapping needs a buffer within 8 bytes of SIZE_MAX.
   No real allocation qualifies.
7. Casts from uint64 element sizes to size_t in Matroska
   (`fc_mkv.c:232`, `:625`) and MP4 (`fc_mp4.c:266`) are safe on both
   widths because a range test against the remaining buffer runs
   first. They are listed here so a future edit does not remove the
   test and keep the cast.

## Verification

All builds ran under `flock /tmp/framecore-wave4.lock` with `-j2`. No
benchmarks ran. Tests ran only for the modules changed here, plus the
two PoC harnesses.

- Before/after PoC harness (plain build, `/tmp/fc-s1/`): avi_units
  4287967300 before, 4294967293999999 after. avi_satur -1 before,
  INT64_MAX after. avi_micro 3000000000 before, INT64_MAX after.
  mkv_2^63 INT64_MIN before, -1 after.
- Sanitizer build (clang, address and undefined, Debug) at
  `/tmp/fc-s1/build-asan`: full library and test build passed.
  `ctest -R "avi|mkv"` passed 3 of 3 (`fc_avi_mjpeg`, `fc_mkv`,
  `fc_mkv_write`).
- The same four PoC files under the sanitizer harness with
  `UBSAN_OPTIONS=halt_on_error=1` ran clean and printed the after
  values.
- The tree had two transient build breaks from other agents editing in
  parallel (the POSIX thread unit, then `fc_bmp.c`). Both were fixed by
  their owners before the final build. The before-fix numbers above
  came from the pre-existing plain library build, so they stand
  independent of those breaks.

Files changed by this audit: `src/video/fc_avi.c`, `src/video/fc_mkv.c`,
`tests/test_avi_mjpeg.c`, `tests/test_mkv.c`, and this file. The MP3
checked-growth fix was verified but not written by this audit.

## Wave 6 follow-up

Scope. Code added since the wave 5 audit: the Vulkan compute kernels
and accel dispatch, the Matroska writer, the FLAC encoder, the bounded
thread pool counters, and the 1 GiB buffer cap. The H.264 plane file
from agent 11 was also in scope, plus a recheck of the wave 5 parent
fixes. Fixes by this follow-up are limited to `fc_mkv_write.c`,
`fc_flac_encode.c`, `fc_buffer.c`, `fc_tpool.c`, `fc_vulkan.c`, and
`fc_platform_backends.c`. The sites read in depth are listed in the
table below. Line numbers are the tree at the end of this follow-up.
Other agents were editing `fc_h264.c` and `fc_vulkan_compute.c` during
the audit, so lines in those two files may have drifted.

Verdict in brief. Two small fixes landed, both in this follow-up's own
files. One is a latent signed overflow in the Matroska writer's signed
element helper. The other is a 32-bit truncation shape in the FLAC
encoder's size check. Neither is reachable to overflow on a 64-bit
host through the public entry points today, and the audit says why at
each site. The buffer cap, the thread pool counters, and the Vulkan
compute size math all hold up. The H.264 H1 to H4 fixes from the parent
are present, with one partial item left in H2 that is a wrong-picture
issue and not an out-of-bounds read any more. Agent 11's
`fc_h264_p.c` was not in the tree at audit end, so its motion vector
math could not be reviewed. That file still needs the pass when it
lands.

### Fixes applied by this follow-up

Signed element lower bound (`src/video/fc_mkv_write.c:176`). The helper
`fc_mkw_append_sint_element` computed the lower bound for an 8-byte
value as `-(int64_t)(1ULL << 63)`. Converting 2^63 to int64 is out of
range, and negating the result overflows int64. Both steps are
undefined or implementation defined. The sole caller passes a cluster
timestamp in milliseconds, which is `pts_us / 1000` and so at most
about 9.2e15 in magnitude. That fits in 7 bytes, since the 7-byte
range reaches 2^55. The 8-byte path is unreachable through the caller
today. The fix names the bound directly: bytes 8 uses `INT64_MIN` and
smaller widths keep the old computation. No public-API regression test
can reach the path, so this one rests on the reachability argument
above. The cluster delta subtraction at `:599` and `:619` is safe for
the same reason. Both operands come from `fc_mkw_pts_ms` at `:285`,
so each is at most about 9.2e15 and the difference fits int64 with
room to spare. The cast to int16 at `:631` runs only after the range
test at `:620` to `:623` and after the new-cluster refresh, so the
stored value is always in int16 range when the cast runs.

Frame count cast (`src/audio/fc_flac_encode.c:1306` area). The encoder
checked `frames * channels * bytes_per_sample` through
`fc_checked_mul_size3` with `(size_t)buf->frames` as the first factor.
On a 32-bit size_t build a hand-built buffer with frames between 2^32
and 2^36 would truncate in that cast, the expected size would wrap to
a small value, and a matching small `data_size` would pass validation.
The MD5 pass and the sample conversion would then read past the data.
The existing 2^36 guard at `:1299` does not stop this on 32-bit,
because 2^36 is above SIZE_MAX there. The fix rejects
`frames > (size_t)-1` at `:1306` to `:1308`, before the cast. That costs nothing on 64-bit.
Regression case: `frames = 4294967296` with `data_size = 0` in
`test_errors` in `tests/test_flac_encode.c`. On this 64-bit host the
data_size mismatch rejects it either way. On 32-bit the pre-fix code
would have passed validation and read out of bounds in the MD5 pass.

### Audit table, wave 6 sites

| Subsystem | Site | Computation | Verdict |
|---|---|---|---|
| MKV write | `fc_mkv_write.c:96` vint value | width search, `1ULL << (7*width)` | Safe. Width stops at 8, the shift is at most 56, and values at or past 2^56 return `FC_ERR_OVERFLOW` |
| MKV write | `fc_mkv_write.c:116` element size | same search with the all-ones value excluded | Safe. Same shift bound, and payloads arrive through `fc_buffer_t` capped at 1 GiB |
| MKV write | `fc_mkv_write.c:165` signed element | width search over int64 ranges | Fixed. The 8-byte lower bound at `:176` no longer negates an out-of-range cast |
| MKV write | `fc_mkv_write.c:285` pts to ms | `pts_us / 1000`, decrement on remainder | Safe. Magnitude stays near 9.2e15, so the decrement cannot overflow |
| MKV write | `fc_mkv_write.c:509` default duration | `1e9 * fps_den / fps_num` in uint64 | Safe. `fps_den` is uint32, so the product tops out near 4.3e18 against a 1.8e19 ceiling, and `fps_num > 0` is tested first |
| MKV write | `fc_mkv_write.c:590` sample range | `offset > len` or `size > len - offset` | Safe. Short-circuit order means the subtraction runs only when offset fits, and the casts to size_t at `:634` are then lossless because both values are bounded by `container->len` |
| MKV write | `fc_mkv_write.c:599`, `:619`, `:631` | cluster delta and int16 timecode | Safe by argument given above. Delta is bounded by the ms conversion, and the int16 cast follows a range test |
| FLAC encode | `fc_flac_encode.c:243` coded number | thresholds to 2^36, continuation shifts by 6 | Safe. Shifts stay at 36 or under, the loop breaks at i == 1 before the unsigned counter wraps, and the frame index is under 2^36 because frames is capped at `:1299` |
| FLAC encode | `fc_flac_encode.c:161` MD5 length | `total_len * 8` in uint64 | Safe. Input bytes are at most frames 2^36 times channels 8 times 4, near 2^41, so the bit length stays near 2^44. The bit length is captured before padding bytes are fed |
| FLAC encode | `fc_flac_encode.c:1325` workspace sizes | checked mul3 and checked mul for planar, residual, folded, transformed arrays | Safe. Block size is at most 4096 and channels at most 8, and every product goes through the checked helpers |
| FLAC encode | `fc_flac_encode.c:1306` expected input size | checked mul3 of frames, channels, bytes per sample | Fixed. The frames cast guard added at `:1302` to `:1308` stops the 32-bit truncation described above |
| FLAC encode | `fc_flac_encode.c:489`, `:510` predictor sums | fixed coeffs times samples, LPC coeffs times samples in int64 | Safe by argument. Samples are at most 2^32 in magnitude on the stereo side channel, fixed coeffs sum to 15 in absolute value, and LPC coeffs are at most 16384 per term over 12 terms, giving a sum near 8.4e14 against an int64 ceiling near 9.2e18 |
| FLAC encode | `fc_flac_encode.c:693`, `:721` Rice bit sums | folded sum over a partition, then bits per sample | Safe by argument. Folded values follow from the residual bound above, near 1.7e15 each. A full 4096-sample partition sums near 6.9e18, under the uint64 ceiling near 1.8e19, and the early break only tightens it |
| FLAC encode | `fc_flac_encode.c:225`, `:977` masks | `(1ULL << nbits) - 1`, `(1ULL << param) - 1` | Safe. The mask helper guards nbits at 64, and Rice param is at most 30 on the paths that shift. Escape partitions take the other branch |
| FLAC encode | `fc_flac_encode.c:598` LPC range | `1u << (precision - 1)` for lo and hi | Safe. Precision returns early past 15, so the shift is at most 14 |
| FLAC encode | `fc_flac_encode.c:1223` STREAMINFO packing | rate, channels, bps, frames shifts into 34 bytes | Safe. Sample rate is capped at 655350, channels at 8, bps at 32, and frames at 2^36, so the frames field at bits 32 to 35 fits its 4 bits |
| Thread pool | `fc_tpool.c:231` capacity test | `queued_count >= capacity` when capacity is nonzero | Safe. The test runs before queueing under the mutex, so queued count cannot pass a nonzero capacity through submits. A capacity of SIZE_MAX behaves as unbounded, which matches the field comment |
| Thread pool | `fc_tpool.c:263` counters | `pending += 1`, `queued_count += 1` after a successful node allocation | Safe in practice. Wrapping size_t needs SIZE_MAX live nodes, and each node allocation fails long before that. The same argument as the pool chunk counters in wave 5 |
| Thread pool | `fc_tpool.c:296`, `:145` decrements | cancel subtracts the queued count, workers decrement pending on completion | Safe. Cancel guards the subtraction, workers run only nodes that were counted at submit, and running tasks are not in the dropped set |
| Thread pool | `fc_tpool.c:49` ceil div | `value / divisor + (remainder ? 1 : 0)` | Safe. Callers pass divisors of at least 1 after normalizing grain 0 to 1 and capping workers at 256. The quotient reaches SIZE_MAX only when the remainder is 0, so the extra 1 never wraps |
| Thread pool | `fc_tpool.c:442` grain growth | `multiple * grain` for the effective grain | Safe. The product is tested against `SIZE_MAX / grain` at `:444` before multiplying |
| Thread pool | `fc_tpool.c:480` chunk end | `begin + effective_grain` | Safe. It runs only when `count - begin > effective_grain`, so the sum stays below count |
| Thread pool | `fc_tpool.c:304` cancel generation | `cancel_generation += 1` in size_t | Residual only. Wrapping needs SIZE_MAX cancels during one blocked submit. No cheap fix exists at this width, and the failure shape is a blocked submitter queueing after a cancel, not memory corruption |
| Buffer | `fc_buffer.c:49` reserve | checked `len + extra`, then the 1 GiB cap at `:61` | Safe. The add is checked before the cap test, so a wrapped sum returns `FC_ERR_OVERFLOW` instead of passing the cap |
| Buffer | `fc_buffer.c:67` doubling | checked doubling, clamp to the cap at `:74` | Safe at the boundary. When doubling passes 1 GiB the new capacity becomes exactly 1 GiB, which is at least the needed size because needed already passed the cap test. When the checked doubling itself fails the code falls back to allocating exactly needed, which is at most 1 GiB |
| Buffer | `fc_buffer.c:89`, `:158` append and append_fill | checked `len + count`, then reserve, then copy or fill | Safe. Both paths check the add first and reserve second, and the copy length is the same count that was reserved. append_fill multiplies by 1, so there is no product to overflow |
| Buffer | `fc_buffer.c:195` reader remaining | `len - pos` with a pos past len returning 0 | Safe. Reads test the need against remaining before advancing, so pos never passes len |
| Vulkan compute (G1) | `fc_vulkan_compute.c:13351` pixel count | `(uint64)width * height`, cap 2^26 | Safe. The product is computed in uint64 and oversized images return `FC_ERR_UNSUPPORTED` for the CPU path |
| Vulkan compute (G1) | `fc_vulkan_compute.c:13526` total elements | src plus tmp plus dst counts, cap 2^27 | Safe. Resize tmp count is `(uint64)dst_width * src_height * 4` at `:13648`. Dst width passed `fc_image_validate_dimensions` at `:13631`, so the product fits uint64 even for a hand-built source height, and the 2^27 cap test rejects it before use |
| Vulkan compute (G1) | `fc_vulkan_compute.c:13549` buffer bytes | `total_count * sizeof(uint32_t)` in uint64 device size | Safe. Total elements are capped at 2^27, so the byte size is at most 2^29 |
| Vulkan compute (G1) | `fc_vulkan_compute.c:13593` push offsets | int32 src, tmp, dst offsets | Safe by the same cap. Counts cast to int32 are at most 2^27, and offset sums in the setup functions stay at or below the capped total |
| Vulkan compute (G1) | `fc_vulkan_compute.c:13669` dispatch counts | `(dim + 7) / 8` in uint32 | Safe for images built through `fc_image_create`, where each dimension is at most 16384. For a hand-built source the addition can wrap, but the wrapped value is only an argument. The pixel cap test inside the shared body rejects the oversized image before any dispatch uses it. See the report note below |
| Vulkan compute (G1) | `fc_vulkan_compute.c:13379` pack allocation | `(size_t)pixels * sizeof(uint32_t)` | Safe. Pixels are capped at 2^26, so the product is at most 2^28 and fits even a 32-bit size_t |
| Vulkan probe | `fc_vulkan.c:189` device count | count used only as a zero test, then one slot | Safe. The probe enumerates into a single device slot and never multiplies the count. The name copy at `:212` tests `name_cap > 0` before subtracting 1 |
| Platform backends | `fc_platform_backends.c` probes | symbol and device node checks | Safe. No size arithmetic in this file beyond fixed struct copies |

Sites reviewed in depth in this follow-up: 38 rows in the table above,
plus the pattern sweeps from wave 5 rerun over the new files
(allocations, plain doubling, shifts, narrowing casts). The Rust
binding build script was out of scope here. Agent 20 covers it.

### Report-only findings for G1

The Vulkan compute file is close to clean on overflow. Two items are
worth G1's attention, neither reachable through images built by
`fc_image_create`.

First, the queue family and physical device arrays at
`fc_vulkan_compute.c:12789` and `:12864` multiply a driver-supplied
count by the struct size in plain size_t arithmetic. The count comes
from the Vulkan loader, so a hostile or broken driver controls it in
principle. On 64-bit the product fits for any uint32 count. On 32-bit
it wraps only past roughly a hundred million queue families. This is
the plain doubling shape from wave 5. A checked multiply there would
close it.

Second, `fc_vkc_validate_source` at `fc_vulkan_compute.c:13447` checks
that width and height are nonzero but does not run
`fc_image_validate_dimensions`. A hand-built image struct with a
dimension past INT32_MAX reaches the int32 casts in the push structs
at `:13650` and `:13702`, and the `(dim + 7) / 8` dispatch arguments
wrap in uint32. Those values are never used, because the pixel cap in
`fc_vkc_pixel_count` rejects the image first inside the shared body.
The casts themselves are implementation defined narrowing, not
undefined behaviour. Validating the source dimensions in
`fc_vkc_validate_source` would make the rejection explicit and remove
the reliance on ordering. The accel dispatch file itself has no size
arithmetic. It only forwards calls and falls back on
`FC_ERR_UNSUPPORTED`.

### H.264 fix verification, H1 to H4

The parent fixes are present in the current `fc_h264.c`. Line numbers
below are as read during this follow-up. Agent V2 was editing the
deblocking path in the same file during the audit, so the tree may
move after this point.

H1, plane allocations. Closed. The coded plane and grid counts are
computed with `fc_checked_mul_size` at `fc_h264.c:4233` to `:4240` and
rejected with `FC_ERR_OVERFLOW` before any allocation. The memsets at
`:4269` to `:4276` still use plain products, but those products equal
the checked counts whenever the checked calls succeed, and macroblock
counts are bounded at 16384 each at `:834` and `:843`, so the
intermediate products in the memsets cannot wrap either. Using the
checked count variables in the memsets would be tidier. It is not a
live overflow.

H2, crop offsets. Partially closed. The crop sums are now uint64 at
`fc_h264.c:904` and `:905`, and the comparison at `:906` rejects sums
at or past the coded size. The wave 5 example (top 7, bottom
2147483647, coded height 16) is now rejected instead of wrapping to a
passing height of 4. What remains is the multiply at `:895` to `:898`.
The ue decoder at `:125` can return values up to 2^32 - 2, so an
operand at or past 2^31 wraps in `cl * 2u` and stores a small even
crop. That produces a wrong picture. It does not produce an
out-of-bounds read any more, because width and height derive from the
stored crops at `:910` and `:911`, and the final copy at `:4342` to
`:4351` stays inside the coded planes: `sx = crop_left + x` with
`x < width` gives `sx < coded_w - crop_right`, and the same holds for
`sy` and for the chroma divisions. The clean fix for V2 is to reject
operands above half the coded dimension, or widen the multiply to 64
bits before storing.

H3, inverse transform sums. Closed for the 4x4 path. The transform
working array is int64 at `fc_h264.c:1672` and the horizontal and
vertical passes at `:1686` to `:1721` run in int64. The DC Hadamard
paths at `:1754` and `:1804` still sum in int32, but their inputs are
DCT levels bounded at 16384 at `:1948`, so the sums stay near 262144
and cannot overflow int32.

H4, list growth doubling. Closed. The NAL list growth at
`fc_h264.c:1268` and the slice list growth at `:4182` both use checked
doubling and checked byte counts, returning `FC_ERR_OVERFLOW` on
failure.

### Wave 5 parent fixes, reverified

| Fix | Current location | Verdict |
|---|---|---|
| Matroska sample cap | `fc_video.c:81` to `:83`, checked growth at `:91` to `:99` | Present. The 1,000,000 sample ceiling and the checked doubling are unchanged |
| MP4 linear chunk mapping | `fc_mp4.c:1127` comment, cursor loop at `:1162` to `:1181` | Present. One sorted cursor fills `per_chunk_counts`, and the implied total is checked against the sample count with a saturating add |
| AVI saturating add | `fc_avi.c:556` | Present. The guard against `INT64_MAX - pts` is unchanged. The wave 5 saturating helpers at `:109` to `:170` and their call sites at `:589` and `:815` are also still in place |
| MKV double duration edge | wave 5 fix in `fc_mkv.c` | Not reverified in this follow-up. It was outside the wave 6 file list and verified in wave 5 |

### Agent 11 plane file

`src/video/fc_h264_p.c` did not exist in the tree when this follow-up
ran. The directory held `fc_h264.c` and no plane split file. The
motion vector index math therefore has no verdict here. It needs a
short pass when the file lands, using the same pattern sweeps as
wave 5.

### Verification, wave 6

Builds ran under `flock /tmp/framecore-wave4.lock` with `-j2`. No
benchmarks ran. Only the two affected tests ran, `fc_flac_encode` and
`fc_mkv_write`, because those are the files this follow-up changed.
Both passed, 2 of 2. The buffer and thread pool files were reviewed
and not changed, so their tests did not rerun.

Files changed by this follow-up: `src/video/fc_mkv_write.c`,
`src/audio/fc_flac_encode.c`, `tests/test_flac_encode.c`, and this
file.
