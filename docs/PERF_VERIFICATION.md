# Wave 10 performance verification

This record covers execution checks for the wave 10 performance
changes described in `docs/PERF_IMPROVEMENTS.md`, committed in
`ab3b1af`. Wave 10 ran compile only checks. This wave ran the
existing tests under AddressSanitizer and UndefinedBehaviorSanitizer.
No benchmark ran. No code was changed for this record.

## How the run was done

- One locked, serial command sequence under
  `flock /tmp/framecore-wave4.lock -c '...'`: configure, build with
  `-j2`, then `ctest -R "^<target>$"` one target at a time.
- Build directory `/tmp/fc-w11-perf`, `RelWithDebInfo`,
  `FC_SANITIZERS=address,undefined`, GCC 11.4.0 on x86_64.
- `ASAN_OPTIONS=detect_leaks=1` and
  `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1` were set for
  the test runs.
- 23 unique targets ran. `fc_flac_encode` appears twice in the
  assigned matrix. It ran once.
- Result: 22 targets passed, 1 failed. No log contains an ASan or
  UBSan report. The one failure is described below.

### Snapshot provenance

The live tree was not stable during this task. A first locked build
on the live tree failed to compile `src/audio/fc_mp3.c` (first error
at line 674, `invalid storage class for function
'fc_mp3_br_peek'`) while another wave 11 agent was mid-edit on that
file. File modification times were seconds old at that point, and
the file read clean moments later. That attempt was discarded. No
test ran from it.

After waiting for source and header modification times to stop
changing, I copied `CMakeLists.txt`, `include/`, `src/`, and
`tests/` to `/tmp/fc-w11-perf-src` and built that frozen copy.
`diff -qr` against the live tree was clean for `src/`, `include/`,
and `tests/` at capture time, 2026-12-28 19:05:58 +05:30.

The snapshot is HEAD `ab3b1af` plus uncommitted wave 11 edits: 48
dirty status entries, 45 tracked files changed with 5926 insertions
and 680 deletions. The dirty set includes most of the wave 10 files
under test, among them `fc_mp3.c`, `fc_aac.c`, `fc_flac.c`,
`fc_jpeg.c`, `fc_png.c`, `fc_deflate.c`, `fc_image.c`, the convert,
CRC, filter, and resize kernels, and `fc_tpool.c`. The verdicts
below therefore apply to that snapshot of the current tree, not to
`ab3b1af` in isolation. If a wave 11 edit after the snapshot fixed a
wave 10 bug, this run cannot see that fix, and the reverse also
holds. Logs and the snapshot status list are in
`/tmp/fc-w11-perf-logs/` on this host.

## Results by area

| Area | Tests run | Verdict | Equivalence claim assessment |
| --- | --- | --- | --- |
| JPEG Huffman LUT, 64-bit bit reader, batched entropy writer, IDCT clip inline | `fc_jpeg` | PASS (0.04 s) | Held within test strength. Roundtrip decode checks pass at the stated error tolerances. No test compares encoded bytes against pre-wave-10 golden bytes, so byte identity of encode is not directly proven. |
| DCT hoists | `fc_simd_dct` | PASS (0.01 s) | Held. Kernel outputs match the test references. The AVX-512 padded-copy removal was not executed on this host. See coverage gaps. |
| PNG and DEFLATE decode (memcpy window copy, 64-bit reader, Huffman LUT, unfilter loops, single IDAT) | `fc_png_deflate` | FAIL (0.03 s), 51 checks pass and 1 fails | Decode claims held. Every decompression, roundtrip, handcrafted-filter decode, and rejection check passes. The single failure is an encode-side assertion that expects the old None-only bytes. Details below. |
| PNG encode bit writer and long-match hash-insert skip | `fc_png_deflate` | FAIL (same single check) | Valid output held. Encoded output decodes to identical pixels in all roundtrips, including the 51000-byte repeating pattern and 70000-byte random cases. Byte identity against pre-wave-10 output is refuted by design for this item and is not a valid-output failure. |
| PNG encode filter selection (None, Sub, Up, Paeth by MSAD) | `fc_png_deflate` | FAIL (same single check) | Decoded pixels identical claim held. The failing check asserts filter byte 0 and verbatim rows for a padded-stride image. Wave 10 intentionally changes those bytes. This is a stale test assertion, not a pixel correctness bug. See the failure section. |
| Resize kernels | `fc_simd_resize`, `fc_transform_resize` | PASS (0.02 s each) | Held within test tolerances. Note that the resize section of `docs/PERF_IMPROVEMENTS.md` still says pending at lines 21 to 25 and 123 to 127, so there are no per-item equivalence rows in that document to check against. The commit message for `ab3b1af` describes the resize changes. |
| Filter kernels (box, Gaussian) | `fc_simd_filter`, `fc_filter_color` | PASS (0.02 s, 0.01 s) | Held. Box results match scalar references byte for byte in the tests. Gaussian results match within the test tolerance. NEON variants were not executed on this host. |
| MP3 Huffman LUTs, peek/drop reader, window precompute | `fc_mp3`, `fc_mp3_gapless` | PASS (2.92 s, 0.03 s) | Held within test strength. Decode and gapless checks pass under ASan and UBSan with no reports. |
| AAC Huffman LUTs, byte-chunk `getbits`, direct IMDCT index carry | `fc_aac`, `fc_aac_tns` | PASS (13.48 s, 0.05 s) | Held within test strength. No sanitizer reports. |
| FLAC decode (bulk refill, clz unary scan, unrolled LPC, table CRCs) | `fc_flac`, `fc_audio_golden` | PASS (0.09 s, 0.03 s) | Held. Decoded PCM checks pass. |
| FLAC encode Rice and decorrelation pruning, WAV | `fc_flac_encode`, `fc_wav` | PASS (0.92 s, 0.01 s) | Held. Encode and decode-back checks pass. `fc_wav` had no wave 10 code change, and passes as expected. |
| Format conversion fallbacks | `fc_image`, `fc_simd_convert`, `fc_integration` | PASS (0.01 s, 0.02 s, 0.02 s) | Held. `test_simd_convert.c` runs every ordered pair among the six formats through the public API and compares against scalar-backend results, which covers the eight composed pairs and the four generic-loop alpha pairs. The 512-pixel stack intermediate is exercised by images wider than 512 pixels only if a test uses one. The public-pair tests use small images. |
| CRC32 slicing-by-16 | `fc_simd_crc` | PASS (0.03 s) | Held for every tested length, including the known vector `0xCBF43926` for `"123456789"`. Residues 10 to 13 mod 16 are not tested. See coverage gaps. |
| Thread pool, allocator, buffer, arena | `fc_thread_pool`, `fc_thread_pool_pipeline`, `fc_memory` | PASS (0.07 s, 0.05 s, 0.01 s) | Held. Range covering checks catch missed or overlapping `fc_parallel_for` ranges. Chunk count is capped at workers times 4, so the explicit 4-worker pool stays on the 64-entry stack path, while the NULL-pool calls use hardware concurrency (24 processors here, cap 96) and reach the heap path. `fc_alloc_ceilings` was not in the assigned matrix and did not run. |
| BMP and PPM loops | `fc_ppm_bmp` | PASS (0.01 s) | Held. Decode and encode roundtrip checks pass. |

Per-target verdicts, in run order: `fc_jpeg` PASS, `fc_simd_dct`
PASS, `fc_png_deflate` FAIL, `fc_simd_resize` PASS,
`fc_transform_resize` PASS, `fc_simd_filter` PASS,
`fc_filter_color` PASS, `fc_mp3` PASS, `fc_mp3_gapless` PASS,
`fc_aac` PASS, `fc_aac_tns` PASS, `fc_flac` PASS, `fc_flac_encode`
PASS, `fc_audio_golden` PASS, `fc_image` PASS, `fc_simd_convert`
PASS, `fc_simd_crc` PASS, `fc_integration` PASS, `fc_thread_pool`
PASS, `fc_thread_pool_pipeline` PASS, `fc_memory` PASS,
`fc_ppm_bmp` PASS, `fc_wav` PASS.

## The one failure

`fc_png_deflate` fails a single check. CTest exit code was 8 for
this target. Relevant log excerpt:

```text
PASS: png encode padded-stride source decodes to logical pixels
FAIL: png encode padded stride: inflated IDAT has no 0xEE padding
PASS: no leaked allocations (fc_mem stats baseline)
FAIL: 1 check(s) failed
```

The check is at `tests/test_png_deflate.c:527` to `533` in the
snapshot. It inflates the IDAT data from a 3x2 RGB24 encode with a
padded stride and requires all of the following: no `0xEE` padding
byte anywhere, filter byte 0 on both rows, and row bytes equal to
the logical pixels verbatim. That expectation predates wave 10.
The wave 10 encoder now picks a filter per row by MSAD score
(`fc_png_filter_row` and the candidate loop in the snapshot
`src/codec/fc_png.c`, selection loop starting at line 848).

For this exact image the scores are not close. Row 0 bytes are
`10,20,30,40,50,60,70,80,90`: None scores 450, Sub scores 240.
Row 1 bytes are `15,25,35,45,55,65,75,85,95` with row 0 above
it: Up scores 45, Sub scores 255, None scores 495. So the encoder
writes Sub on row 0 and Up on row 1, both strictly lower than
None. The check fails on the filter bytes and on the verbatim row
comparison, not on length and not on padding content.

Classification: stale assertion triggered by an intentional
valid-output change. The check right before it, "png encode
padded-stride source decodes to logical pixels", passes, so the
padded-stride handling and the decoded pixels are correct. I did
not edit the test or the encoder. A follow-up should update this
assertion to reconstruct the rows from whatever filter was chosen,
or assert the deterministic MSAD winners (Sub, then Up) for this
fixed input if that choice is meant to be contract. Until that
test change lands, `fc_png_deflate` stays red, and any summary
should say why.

## PNG encode filter coverage

No passing test in `fc_png_deflate` asserts a chosen filter byte,
except the failing padded-stride check, which asserts the old
None choice. Filter coverage in the passing roundtrips is
indirect. It depends on the test data pattern producing a
non-None winner, and on decode then catching a wrong filtered
byte through the pixel comparison.

To state which rows those are, I applied the snapshot MSAD
scoring and tie order (None, Sub, Up, Paeth, strictly lower wins)
to the patterns the tests build at `tests/test_png_deflate.c:167`
to `169`, where each byte is `(i * 37 + 11) & 0xFF`. This is a
calculation from the test pattern and the scoring code, not a new
test run. Winners:

- None wins every 1x1 row by a four-way tie, all RGB24 rows in
  the 3x2 and 17x5 cases, all RGBA32 rows in the 3x2 case, the
  first rows of the RGB, RGBA, and gray-alpha 17x5 cases, and
  every row where the pattern gives Sub a worse signed sum than
  the raw bytes.
- Sub wins gray 3x2 row 0, all five gray 17x5 rows (row 0 ties
  Paeth, and Sub comes first), gray-alpha 3x2 row 0, and padded
  row 0.
- Up wins gray-alpha 3x2 row 1, gray-alpha 17x5 rows 1 to 4,
  RGBA32 17x5 rows 1 to 4, and padded row 1 (tied with Paeth at
  45, and Up comes first).
- Paeth wins outright on exactly one row in these patterns:
  gray 3x2 row 1, with scores Paeth 185, Sub 196, None 279,
  Up 333.

So Paeth encode selection is exercised, but only on that one
3-row-wide gray row, and only indirectly. The `png roundtrip
gray 3x2` check would fail if Paeth filtering or Paeth
unfiltering produced a wrong byte there. Nothing names the
filter. Average is never a candidate in the encoder, and no
handcrafted Average or Paeth PNG decode assertion exists in the
test file. The handcrafted filter decode check covers Sub on
row 0 and Up on row 1 only, at `tests/test_png_deflate.c:766` to
784. The 128-row zlib case at lines 306 to 342 feeds filter
bytes 0, 1, and 2 as raw zlib input, not through PNG unfiltering.

## Coverage gaps

These paths pass or fail by construction argument only. The
tests above do not reach them, or reach them only indirectly.

- PNG Average decode (filter 3). No handcrafted assertion and
  the encoder never emits Average. The wave 10 unfilter
  restructuring for Average, and the further wave 11 unrolling
  in the snapshot, are unproven by this run.
- PNG Paeth decode as a direct assertion. Covered only through
  the one encoded gray 3x2 row above. First-row Paeth, sub-byte
  rows with Paeth, and 16-bit rows are not covered.
- CRC32 slicing-by-16 remainders 10, 11, 12, and 13 mod 16.
  Direct test lengths are 0, 1, 7, 8, 9, 15, 16, 31, 32, 33,
  100, 5552, 5553, and 100000. Chaining splits at 1, half, and
  len minus 1 add segment lengths that bring the covered
  residues to 0 to 9, 14, and 15. Residues 10 to 13, meaning an
  8-byte tail step followed by a 2 to 5 byte tail, never occur.
  The tables are the same const tables for every length, so
  the risk is low, but the tail length combination is untested.
- JPEG restart markers. The encoder never emits a restart
  interval, and `test_jpeg.c` has no DRI fixture. The wave 10
  bit-reader rewind in `br_expect_restart` is untested by this
  run.
- JPEG LUT hit versus slow-walk miss, and MP3 and AAC LUT miss
  paths. Roundtrips exercise the decoders as a whole. No test
  separates a 9-bit LUT hit from a longer code that falls
  through to the tree walk.
- AVX-512 and NEON kernels. This host is x86_64 with SSE2, SSSE3,
  and AVX2, and no AVX-512. The AVX-512 DCT padded-copy removal,
  the AVX-512 filter and resize changes, and all NEON changes
  compiled but did not execute here.
- Resize equivalence rows. `docs/PERF_IMPROVEMENTS.md` still
  marks the resize section pending. The tests pass, but there
  is no per-item claim list in that document to audit item by
  item.
- `fc_alloc_ceilings`. Listed in `docs/PERF_IMPROVEMENTS.md` as
  a threading and allocator target, but it was not in the
  assigned matrix for this run, so it did not execute.

## Bottom line

Twenty-two of 23 targets pass clean under ASan and UBSan,
including leak detection. That supports the wave 10 bit-identical
claims for FLAC, MP3, AAC, JPEG decode within tolerance,
conversions, CRC, DCT, filters, resize, BMP, PPM, and PNG decode,
to the strength of the existing tests.

The one red target, `fc_png_deflate`, fails on a pre-wave-10
assertion that the encoder must write filter 0. The wave 10
filter selection writes Sub and Up for that image, and the pixels
still decode identically. Fix the assertion, not the encoder,
unless deterministic MSAD output is meant to be a public
contract. The Average-decode and CRC remainder gaps above want
new test cases regardless of that fix.
