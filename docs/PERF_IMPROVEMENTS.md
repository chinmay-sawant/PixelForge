# Performance improvements

## Wave 10 summary (unmeasured)

This summary collects the wave 10 sections below, including the
wave 10 overflow sections that landed after them. Every item is
unmeasured. No benchmark ran this wave and no test execution ran
this wave, so no speedup is claimed anywhere below.

Equivalence classes used in the tables:

- Bit-identical. Output is argued unchanged by construction.
- Valid output changes. Output bytes can change, but the result
  stays a valid file in the same format and decodes to the same
  content.
- Float tolerance. Output moves within a stated tolerance. No
  item this wave took this class. The MP3/AAC section records
  the FFT IMDCT as a skipped decision for this reason, and
  every retained float summation order is unchanged.

One section is still pending at the end of polling. Resize code
changed in this tree, but no resize section had landed in this
file when polling ended. The resize rows below therefore list
no changes. Add them when that section lands, and do not fill
them in from guesses.

### [Threading/allocator](#threadingallocator-wave-10-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| `fc_parallel_for` chunk descriptors on a 64 entry stack array at or below 64 chunks, heap path above that | Bit-identical ranges and returns. Allocation counters no longer count the stack array | No |
| `fc_tpool_submit` node freelist considered and skipped | No change | No |
| `fc_mem_realloc` same size fast path returns the pointer unchanged | Bit-identical, counters unchanged | No |
| `fc_buffer_append` and `fc_buffer_append_fill` direct write when bytes fit | Bit-identical | No |
| `fc_arena` header bytes by mask, align mask computed once per call | Bit-identical | No |
| `fc_mem_free` audited and left alone | No change | No |

### [FLAC decode](#flac-wave-10-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| Bit reader refill loads up to 8 bytes at once, tail keeps the byte loop | Bit-identical PCM | No |
| Rice unary quotient by `clz` family count, corrected for buffer fill | Bit-identical PCM | No |
| Rice signed decode folded into one inline helper | Bit-identical PCM | No |
| Fixed predictors switched once per order, orders 0 to 4 | Bit-identical PCM | No |
| LPC restore with `restrict` pointers, unrolled orders 1 to 4, bit depth bounds hoisted | Bit-identical PCM | No |
| CRC-8 and CRC-16 table driven, one lookup per byte | Bit-identical PCM | No |

### [MP3/AAC](#mp3aac-wave-10-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| MP3 pair Huffman 9 bit primary tables, count1 table A 6 bit table, peek and drop helpers | Bit-identical PCM | No |
| MP3 `fc_mp3_br_get` whole byte chunk fast path in range | Bit-identical PCM | No |
| MP3 IMDCT and synthesis windows precomputed at init, row pointers hoisted, accumulation order kept | Bit-identical PCM | No |
| AAC Huffman 512 entry primary tables per codebook, symbol index only | Bit-identical PCM | No |
| AAC `fc_aac_getbits` byte chunk extraction under the existing overrun check | Bit-identical PCM | No |
| AAC FFT IMDCT not taken. Direct IMDCT carries the cosine index instead of a multiply and modulo per term | Bit-identical PCM for the change taken. The FFT route was left out because it would move the class to float tolerance | No |

### [Convert/CRC/DCT](#convertcrcdct-wave-10-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| 8 of 12 ordered `fc_image_convert` pairs composed through existing kernels, 512 pixel stack intermediate | Bit-identical pixels | No |
| CRC32 scalar slicing by 16 with const tables, runtime table build removed | Bit-identical CRC | No |
| DCT row pointer and 0.25 broadcast hoists, AVX512 padded input copy removed | Bit-identical, float order kept | No |

### [JPEG](#jpeg-wave-10-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| Huffman decode 512 entry lookup table built at SOS, peek of 9 bits, slow walk on a miss | Bit-identical decoded output | No |
| 64 bit top aligned bit reader, restart marker rewind over whole unconsumed bytes | Bit-identical decoded output | No |
| IDCT clip inlined and row pointers hoisted in the clip loop | Bit-identical decoded output | No |
| FDCT reciprocal multiply considered and skipped | No change | No |
| Entropy encode bit writer in a 64 bit buffer, flush of 4 bytes at a time | Bit-identical emitted bytes on success | No |

### [PNG/DEFLATE](#pngdeflate-wave-10-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| Decode match copy by `memcpy` when length at least 8 and distance at least length | Bit-identical output | No |
| Inflate bit reader widened to 64 bits, peek only with at least 9 real bits buffered | Bit-identical output | No |
| Decode Huffman 512 entry primary tables, slow walk on a miss | Bit-identical output | No |
| PNG unfilter loops switched once per row, one loop per filter | Bit-identical output | No |
| Single IDAT chunk inflated in place from the caller buffer | Bit-identical output | No |
| Encode bit writer flushes 4 bytes per append | Byte-identical for the same token stream | No |
| Encode skips hash inserts for interior positions of matches of length at least 32 | Valid output changes. Stream stays valid deflate and zlib, output can grow slightly | No |

### [Blur kernels](#blur-kernels-wave-10-overflow-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| Box V initial column sums in epi32 lanes where the backend allows, dead zero pass removed | Bit-identical per backend | No |
| Box H middle region by vector prefix differences instead of per tap loads | Bit-identical per backend | No |
| Gaussian weight broadcast shared over two chunks per tap pass | Bit-identical per backend, per accumulator order kept | No |
| Sobel audited, no change | No change | No |

### [PNG encode filters](#png-encode-filters-wave-10-overflow-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| Per row filter choice over None, Sub, Up and Paeth by MSAD score, Average not scored | Valid output changes. Encoded bytes change, decoded pixels identical, PNG stays valid | No |

### [BMP/PPM](#bmpppm-wave-10-overflow-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| BMP decode one loop per bpp with pointer bumps | Bit-identical output | No |
| BMP encode reserve up front, header built on the stack and appended once | Bit-identical on success | No |
| PPM binary decode `memcpy` path at maxval 255, pointer walks elsewhere | Bit-identical output | No |
| PPM ASCII decode inline digit fast path, parser kept for fallthrough cases | Bit-identical output | No |
| PPM encode size checks and reserve before the header is appended | Bit-identical on success | No |

### [WAV/FLAC encode](#wavflac-encode-wave-10-overflow-unmeasured)

| Change | Equivalence | Measured |
| --- | --- | --- |
| WAV sample copy and pad byte audited, already single appends | No change | No |
| FLAC Rice candidate pruning tightened with partition minima | Byte-identical FLAC output | No |
| FLAC stereo decorrelation budget tightened with a per channel cost floor | Byte-identical FLAC output | No |

### Resize

| Change | Equivalence | Measured |
| --- | --- | --- |
| Section pending. No rows until the resize section lands in this file | Unknown until that section lands | No |

### Verification status

Verification this wave is compile only. Each section below
records its own gcc and clang translation unit compiles, and
some record a library or test target build. No benchmark ran,
no test binary ran, and no output comparison ran for wave 10.
Treat every equivalence claim above as an argument checked by
reading code, not as a result checked by execution, until the
next verification wave runs the existing tests.

Existing test targets for that wave, by the naming rule in
`CMakeLists.txt` where each `tests/test_<name>.c` builds a
target named `fc_<name>`:

- Threading and allocator. `fc_thread_pool`,
  `fc_thread_pool_pipeline`, `fc_memory`, `fc_alloc_ceilings`.
- FLAC decode and encode. `fc_flac`, `fc_flac_encode`.
- MP3 and AAC. `fc_mp3`, `fc_mp3_gapless`, `fc_aac`,
  `fc_aac_tns`, `fc_audio_golden`.
- Convert, CRC and DCT. `fc_image`, `fc_simd_convert`,
  `fc_simd_crc`, `fc_simd_dct`.
- JPEG. `fc_jpeg`.
- PNG and DEFLATE, including the encode filter choice.
  `fc_png_deflate`.
- Blur kernels. `fc_simd_filter`, `fc_filter_color`.
- BMP and PPM. `fc_ppm_bmp`.
- WAV. `fc_wav`.
- Resize, once its section lands. `fc_transform_resize`,
  `fc_simd_resize`.

## Threading/allocator (wave 10, unmeasured)

All changes below aim to remove overhead only. No benchmarks were run
and no tests were executed for this wave. The speedup, if any, is
unmeasured. Compile-only checks are listed at the end.

### fc_parallel_for stack descriptors

`fc_parallel_for` in `src/thread/fc_tpool.c` allocated the chunk
descriptor array with `fc_mem_calloc` on every call. When the chunk
count is at most 64, the descriptors now live in a fixed stack array
(`fc_range_task_t stack_desc[64]`) in the `fc_parallel_for` frame.
Above 64 chunks the heap path is unchanged, including the serial
fallback when that allocation fails.

Equivalence: task partitioning is untouched. The same ranges are
computed, filled into `tasks[i]`, submitted, or run inline on submit
failure. The descriptors must stay valid until the work is done, and
`fc_parallel_for` calls `fc_tpool_wait` before it returns, so stack
storage outlives every use. The two `fc_mem_free` calls for the array
(the no-pool fallback and the normal exit) now run only on the heap
path. One visible difference: on the stack path the descriptor array
no longer passes through `fc_mem_alloc`, so the allocation statistics
counters do not count it. Callback ranges and return values are the
same.

### fc_tpool_submit node allocation: skipped

Each submit allocates one queue node with `fc_mem_alloc`, under the
pool mutex. A spinlock freelist of reusable nodes could remove that
allocation, but it was not done here. Submit is a one-at-a-time API,
so there is no batch allocation to add without changing the API. A
freelist adds shared-state races and lifetime rules (when a node may
go back on the list, who may take it, what destroy does with pooled
nodes) that need runtime tests to settle. The risk is not worth it
for an unmeasured gain in a wave with no test runs. Left as is.

### fc_mem_realloc same-size fast path, and free audit

In `fc_mem_realloc` (`src/memory/fc_alloc.c`), when the requested
size equals the size stored in the block header, the pointer is now
returned unchanged instead of going through the allocator's realloc.

Equivalence: returning the same pointer is a valid result for a
same-size realloc. The old path computed a zero stats delta in this
case (live bytes and total bytes unchanged, peak unchanged), so the
counters end up the same. The check sits after the existing
`size == 0` case, so realloc to zero still frees the block and
returns NULL. The header read happens before the checked-add either
way, and a same-size request that fit in the header before cannot
overflow the checked add now.

`fc_mem_free` for the default allocator was audited and left alone:
it reads the header size and decrements the counters with relaxed
atomics. Those atomics are required for correctness under concurrent
callers, so there is no removable work there. Aligned alloc and free
are unchanged.

### fc_buffer append fast path

`fc_buffer_append` and `fc_buffer_append_fill` in
`src/memory/fc_buffer.c` called `fc_buffer_reserve` on every append,
including single-byte appends through `fc_buffer_append_u8` and the
other fixed-width appenders. Reserve redid the checked add and the
1 GiB ceiling check, then returned without allocating when the bytes
already fit.

Both functions now take a fast path: if the new length fits under
`cap` and under the size ceiling, the bytes are written directly.
Otherwise they call `fc_buffer_reserve` exactly as before, so growth,
overflow, and out-of-memory results are the same. The checked add
for the new length still runs first, so overflow results are handled
the same way. Growth policy in reserve (start at 64, then double) is
unchanged.

### fc_arena header bytes and align mask

`fc_arena_header_bytes` in `src/memory/fc_arena.c` called the
external `fc_checked_align_up` on every allocation, through
`fc_arena_block_payload`, always with the same compile-time inputs
(`sizeof(fc_arena_block_t)` and `_Alignof(max_align_t)`). It now
computes the same value with a mask expression in the function body.
`_Alignof(max_align_t)` is a power of two and the header size is far
from size_t overflow, so the checked call could never fail for these
inputs and the mask form returns the identical number.

In `fc_arena_alloc_aligned`, `effective_alignment - 1` is now
computed once into `align_mask` before the fit loop and reused for
the aligned address computation and for the fresh-block padding
bound. Same value, computed once per call instead of per attempt.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -Iinclude -Wall -Wextra -Werror`, TU
  compiles of `fc_tpool.c`, `fc_alloc.c`, `fc_buffer.c`, and
  `fc_arena.c`: passed.
- `cmake --build build --target framecore`: attempted twice, no run.
  Both attempts failed on unrelated files under concurrent edit in
  the tree (`src/audio/fc_mp3.c` on the first, `src/codec/fc_jpeg.c`
  on the second), not on this wave's files. The direct TU compiles
  above cover the four touched source files.

No benchmarks and no test executions were done for this wave. Every
effect described above is expected overhead removal, unmeasured.

## FLAC (wave 10, unmeasured)

All changes are in `src/audio/fc_flac.c` and aim to remove overhead
only. No benchmarks were run and no tests were executed, so every
effect below is unmeasured. There are no FLAC decode numbers to
compare against in `docs/PERF_COMPARISON.md`, which covers PNG, JPEG,
and the Go and Rust rows only. FLAC decode speed against ffmpeg is
unknown until someone measures it.

### Bit reader refill

`flac_br_refill` used to load one byte at a time. It now loads up to
8 bytes at once when at least 8 bytes remain in the stream, through
a single `memcpy` into a `uint64_t` plus a byte swap on little-endian
hosts. The load is capped by the free space in the 64-bit accumulator,
and the tail of the stream (fewer than 8 bytes left) keeps the old
byte loop. The accumulator still holds its valid bits in the low
`bitcnt` bits, and `byte_pos` and `bits_consumed` still track loading
and consumption separately, so every reader built on top sees the
same bit sequence and the same truncation results. One case needed
care. Loading a full 8 bytes into an empty accumulator would shift
left by 64, which is undefined, so that case assigns the chunk
directly instead of shifting.

Every field read goes through this refill, including the warm-up
samples read before the residuals in fixed and LPC subframes, so
those benefit without a separate change.

### Rice unary quotient

`flac_br_count_unary_zeros` used to find the terminating one bit with
a shift loop over the accumulator. It now refills to a full 64 bits
when available and counts leading zeros with one instruction
(`__builtin_clzll` on gcc and clang, `_BitScanReverse64` on MSVC, a
shift loop as the portable fallback). Because the valid bits sit in
the low `bitcnt` bits, the full-width count also includes the zero
pad above them, so the code subtracts `64 - bitcnt` to get the real
zero run. The count only runs when the accumulator is nonzero, so
the count instruction never sees zero. A quotient at or past the
available bits takes the same path as the old loop hitting the end
of the stream: consume what is there, refill, and report truncated
when nothing is left. That guard is unreachable while the
accumulator is nonzero, since a set bit inside the valid bits puts
the terminator inside them too. It stays in place so a zero-padded
peek can never report a quotient past the end.

### Rice signed decode

The residual loop called the unary counter and the remainder reader
as separate steps and then unfolded the zigzag inline. That sequence
is now one `static inline` helper, `flac_read_rice_signed`, holding
the same overflow check (`quotient > UINT64_MAX >> rice_param`), the
same folded-value limit, and the same zigzag expressions. The
remainder still goes through `flac_br_read`, so the bit extraction
logic lives in exactly one place.

### Fixed predictors

The fixed predictor restore looped over a coefficient table with an
inner loop per sample. It now switches on the order once, outside
the loop, with one loop per order 0 to 4. Each loop accumulates in
the same ascending order as the old inner loop,
`pred += coeff[k] * out[n-1-k]`, with the same coefficients (order 0:
none, 1: 1, 2: 2 and -1, 3: 3, -3 and 1, 4: 4, -6, 4 and -1). Order 0
has a zero prediction, which is what the old empty inner loop
produced. There is no per-sample predictor call to remove, since
the old code had none. The gain is the removal of the inner loop
and the table indexing.

### LPC restore

The LPC restore loop now takes `restrict` pointers for the output
and residual arrays, and orders 1 to 4 have unrolled variants.
Each unrolled sum adds its terms in the same ascending order as
the generic loop, `sum += coeffs[k] * out[n-1-k]`, and writes the
terms as separate statements in that order rather than one combined
expression. The accumulation expression shapes are unchanged, so
the int64 arithmetic, including where it could overflow, is the
same as before. Orders 5 to 32 keep the generic loop. The floor
shift and the residual add per sample are unchanged.

In both restore loops, the valid sample range for the current bit
depth is now computed once before the loop (`flac_bps_bounds`)
instead of inside `flac_sample_fits_bps` on every sample. The
bounds formulas are the same expressions. The old guard that
returned false for a bit depth of 0 or above 63 never fired in
these loops, because the effective bit depth there is already
checked nonzero and cannot exceed 33 (frame bit depth at most 32,
plus one side bit, minus wasted bits).

### Frame CRCs

CRC-8 and CRC-16 were bitwise, eight steps per byte. They are now
table driven, one lookup per byte. The tables are the standard
ones for the same polynomials the bitwise loops used (0x07 for
CRC-8, 0x8005 for CRC-16, both MSB-first with a zero initial
value). Entry n of each table is the result the old inner loop
produced starting from `crc = n` for CRC-8 and from
`crc = (uint16_t)n << 8` for CRC-16. The table values were
generated from those polynomials and checked against a model of
the old bitwise loops before being pasted in. Both functions keep
their signatures and call sites.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Werror -Iinclude`,
  TU compile of `src/audio/fc_flac.c`: passed.
- CMake Release configure with `FC_WERROR=ON`, then the generated
  `fc_flac.c.o` object rule for the `framecore` target: passed
  clean, including `-Wconversion` and `-Wsign-conversion`. There is
  no cmake target named `fc_flac`, since `fc_flac.c` builds into
  the `framecore` static library. A full `framecore` build was
  attempted and stopped on an unused-function error in
  `src/audio/fc_aac.c`, which is not a file in this section. The TU
  compiles above cover the one touched source file.

No benchmarks and no test executions were done for this section.
Every effect described above is expected overhead removal,
unmeasured, and the output PCM is unchanged by construction.

### Expected hot spots, for when benchmarks run

Guesses from reading the code, not measurements. The Rice residual
decode calls the unary counter once per sample and should dominate
most frames. The LPC and fixed restores are serial per sample,
since each output feeds the next prediction, and LPC orders up to
32 make that chain longer. `flac_floor_shift_i64` runs per LPC
sample. CRC-16 still touches every frame byte once, now at one
table lookup per byte. Each subframe allocates its residual buffer
and each frame allocates its sample buffer with `fc_mem_calloc`,
so allocation traffic scales with subframe count. `flac_append_frame`
converts and appends sample by sample into the output buffer.
The STREAMINFO MD5 is already skipped, and the header CRC-8 covers
only a few bytes, so neither should matter.

## MP3/AAC (wave 10, unmeasured)

Subagent 19 of wave 10. Files touched: `src/audio/fc_mp3.c`,
`src/audio/fc_aac.c`, and this section. No benchmarks and no test
executions were run for this section, per the wave rules. Every change
below is meant to leave the decoded PCM bit-identical. No float
summation order was changed anywhere in this section. There are no
tolerance-class changes here.

One warning up front. Nothing in this section was verified by running
a decoder. The argument for correctness is construction, item by item
below, plus clean TU compiles. Treat the bit-exactness claims as
checked by reading, not by execution, until someone runs the audio
tests and a decode comparison.

### MP3 Huffman decode: 9-bit primary lookup tables

The pair decoder walked the flat Huffman trees one bit at a time,
calling the bounds-checking bit reader for every bit. It now peeks 9
bits and consults a primary lookup table first.

- 15 distinct trees cover the 31 table selectors (16 to 23 share one
  tree, 24 to 31 share another). The decoder builds one 512-entry
  table per tree at decoder init, by simulating the original tree walk
  on all 512 synthetic 9-bit prefixes. An entry holds the (x, y) pair
  and the consumed length when the walk reaches a leaf within 9 bits.
  Entries that need a tenth bit, or that leave the tree, keep length 0.
- On a miss the original walk runs unchanged, starting from the same
  bit position (the peek consumes nothing). Long codewords and invalid
  bit patterns therefore take exactly the old path, including its
  error returns. On a hit the reader drops exactly the codeword length
  the walk would have consumed.
- The count1 table A search got the same treatment with a 6-bit peek
  (16 patterns, lengths 1 to 6, Kraft sum exactly 1). Misses fall back
  to the original bit-by-bit search.
- Tables live in the per-decode decoder struct, not in globals, so
  concurrent decodes share no mutable state. The build costs a few
  tens of thousands of steps once per decode call.

The bit reader gained `fc_mp3_br_peek` and `fc_mp3_br_drop`. Peek
returns the next bits (zero padding outside the data, including
negative positions before the reservoir) without moving the position
or setting the overflow flag. Drop advances and sets overflow exactly
when a dropped bit was out of range, matching the old per-bit reads.
I did not add a persistent 64-bit accumulator cache. The granule loop
rewrites the reader position directly between channels, so a cache
would need invalidation there. A stateless peek has nothing to
invalidate and covers the 9-bit need.

`fc_mp3_br_get` also has a fast path. When every requested bit is in
range it extracts whole byte chunks instead of testing bounds per bit.
The returned value and final position match the per-bit loop. Ranges
that touch the boundary still run the original loop.

### MP3 IMDCT and synthesis filterbank

Two kinds of change, both order-preserving.

- The long-block window (`fc_mp3_long_window`, a `sin` call per output
  per subband) and the short-block window sine are now precomputed in
  the decoder struct at init, using the same functions and arguments.
  The float values are the same values the hot loop computed before.
- Inner loops hoist row pointers (`cos_long[i]`, `cos_short[i]`,
  `synth_n[i]`, `synth_d`, `xr + sb*18`). The k-ascending accumulation
  order in the IMDCT and in the synthesis matrix step is untouched, so
  every partial sum keeps its old value.

### AAC Huffman decode: 9-bit primary lookup tables

The spectral and scalefactor decoders walked tries one bit at a time.
Each codebook now also gets a 512-entry primary table, built lazily
next to the trie from the same codes/lengths arrays. Codewords of
length at most 9 fill their prefix range. Longer codewords keep
length 0 and the trie walk decides them, as before.

Details worth recording:

- Only the Huffman symbol index is looked up. Sign bits for unsigned
  books and the book 11 escape extensions are still read by the
  unchanged tuple code after the symbol resolves. An escape sequence
  therefore behaves exactly as before.
- A lookup commits only when the codeword length fits in the bits
  that remain in the frame. Zero padding past the end can fill a peek
  but cannot manufacture a short codeword the stream does not hold.
  Truncated streams fall through to the trie walk, which reports the
  truncation the old way.
- If a table ever failed validation during the build (a code wider
  than its stated length, or two codewords claiming one prefix), the
  build zeroes the table and disables the fast path. The trie remains
  the authority. The shipped tables are normative prefix codes, so
  this is a guard, not an expected path.
- `fc_aac_getbits` extracts byte chunks under its existing upfront
  overrun check. The sticky error flag, the no-advance-on-overrun
  rule, and the returned values are unchanged.

### AAC IMDCT: decision, and the direct micro-optimisations taken

Decision: the FFT-based IMDCT was not implemented this wave. What
shipped instead is a micro-optimised direct IMDCT that stays
bit-identical. Reasons, in the order they mattered:

1. `fc_fft` computes in float. This IMDCT computes in double. Moving
   to `fc_fft` changes the transform precision, so the output PCM
   would move at more than the last bit. That is a tolerance-class
   change, and this wave prefers none.
2. A pre/post-twiddle FFT formulation has sign and index choices in
   several places (half-sample offset, forward versus inverse
   direction, even/odd unpacking, the 1/N scale). With test runs
   banned for the wave, a wrong choice would ship silently. Keeping
   the direct code as fallback behind a dispatch would not fix that,
   since the dispatch would select the unverified path.
3. The direct form had a cheaper exact win available, described next.

The direct change removes one multiply and one modulo per inner term.
For output n the cosine index was `j_k = (a*(2k+1)) mod 8N` with
`a = 2n+1+N`. Consecutive k advance the index by the constant step
`2a mod 8N`, so the loop now carries j and subtracts the period when
it wraps. The sequences match by induction on k: `j_0 = a` (since
`a <= 5N-1 < 8N`), and each step adds the same constant modulo 8N.
The k-ascending sum and the zero-skip test are unchanged, so partial
sums are the same doubles in the same order.

For a future wave with test runs allowed, the FFT route is still the
large win available here (direct is N squared per channel frame,
1024 by 2048 multiply-adds before the zero skip). It needs a reference
comparison against the direct path retained in the file, tolerance
stated in the test, and a decision on float versus double twiddles.

### Verification for this section

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Werror -Iinclude`,
  TU compile of `src/audio/fc_mp3.c` and `src/audio/fc_aac.c`: passed
  for both compilers.

No benchmarks and no test executions were done for this section. The
first person to run the audio suite should treat any MP3 or AAC
mismatch as a bug in this section until shown otherwise.

## Convert/CRC/DCT (wave 10, unmeasured)

All changes aim to reuse existing kernels or remove redundant work.
No benchmarks were run and no tests were executed for this wave, so
every effect below is unmeasured and unverified by execution.
Compile-only checks are listed at the end.

### Format conversion fallbacks

`fc_image_convert` in `src/image/fc_image.c` had 12 ordered format
pairs on the generic get/set pixel loop. Eight now compose two
existing kernels through a fixed 512 pixel stack intermediate per
row chunk. The stack buffer keeps the conversion thread safe under
row bands and bounds the extra storage whatever the row width.

- RGB24 to GRAY_ALPHA8 and BGR24 to GRAY_ALPHA8, via GRAY8. The luma
  kernel computes the same BT.601 gray the generic loop computes,
  and the second kernel writes alpha 255, which matches a source
  with no alpha channel.
- GRAY_ALPHA8 to RGB24 and to BGR24, via GRAY8. Byte 0 is the gray
  value, and both targets drop alpha, so discarding alpha in the
  first step loses nothing the target stores.
- RGBA32 to BGR24 and BGRA32 to BGR24, via RGB24. The first kernel
  drops alpha and keeps the colour bytes in RGB order. The second
  swaps red and blue, giving the BGR bytes the generic loop writes.
- RGB24 to BGRA32 and BGR24 to BGRA32, via RGBA32. The first kernel
  expands the colour bytes exactly and adds alpha 255. The second
  swaps red and blue and keeps that alpha.

Four pairs stay on the generic loop. RGBA32 and BGRA32 to
GRAY_ALPHA8, and GRAY_ALPHA8 to RGBA32 and BGRA32, all preserve a
real alpha byte. No existing kernel reads the alpha byte of a
gray-alpha pixel, and the only kernel that writes gray-alpha
synthesizes alpha 255. A chain through GRAY8, RGB24, or RGBA32
would lose the byte the generic loop keeps, so no exact composition
exists with the current kernels. Each pair has its proof or its
blocking reason in a comment at the dispatch site.

### CRC scalar slicing-by-16

`fc_k_crc32_scalar` in `src/simd/fc_k_crc_scalar.c` moved from
slicing-by-8 to slicing-by-16. The 16 tables are const arrays
generated offline by a Python script from the reflected polynomial
0xEDB88320. Table 0 uses the standard eight step byte construction.
Each later table advances the previous one by one byte step, the
same recurrence the old runtime builder used. The script, the
recurrence, and the table layout are recorded in the file header,
so the tables can be regenerated without guessing.

The main loop loads four unaligned words per 16 byte step and XORs
one table entry per byte. Inputs of 8 to 15 bytes reuse tables T0
to T7, which are the old slicing-by-8 tables held in the same const
array. Shorter tails keep the byte loop. The pre and post XOR with
0xFFFFFFFF is unchanged, so the CRC definition is unchanged by
construction. The dispatch in `fc_k_crc_dispatch.c` still calls the
scalar function. The AVX2 and SSE2 kernels are unchanged and remain
the slower measured paths described there.

Removing the runtime table build also removes the `call_once` lock
from this file. The tables now sit in read only data.

### DCT kernels

The DCT changes are pointer and constant hoists only. Float
summation order is unchanged in every kernel.

- Scalar (`fc_k_dct_scalar.c`): row pointers for the input, output,
  temporary, and cosine table rows are hoisted out of the inner
  loops. No `restrict` was added to the input or output pointers.
  The header allows those pointers to alias, and the private
  temporary is still the barrier between passes.
- SSE2, AVX2, NEON, and AVX512 IDCT: the constant 0.25 broadcast now
  sits outside the row loop instead of being rebuilt per row.
- AVX512 FDCT and IDCT: the padded input copy (`memset` plus eight
  row copies into a 16 wide stack array) is gone. The kernels only
  broadcast the first eight values of each row, so the zero padding
  was never read. Input values now broadcast straight from the
  caller's buffer. Aliasing still holds because the row pass reads
  all input into the temporary before any output is written.

Holding the whole 8 by 8 temporary in vector registers across the
row and column passes was not attempted. An indexed array of eight
vector rows would spill back to the stack without a full unroll,
and a hand unroll large enough to pin the rows risks changing the
accumulation order. Since this wave allows no test runs, that
restructure was not worth the risk for an unmeasured gain.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`, with the CMake warning
set (`-Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
-Wsign-conversion -Werror -std=c17 -O2 -Iinclude`):

- gcc TU compiles of `fc_image.c`, `fc_k_crc_scalar.c`,
  `fc_k_crc_dispatch.c`, `fc_k_dct_scalar.c`, `fc_k_dct_sse2.c`
  (`-msse2`), `fc_k_dct_avx2.c` (`-mavx2`), `fc_k_dct_avx512.c`
  (`-mavx512f -mavx512bw`), and `fc_k_dct_neon.c`: passed.
- clang TU compiles of the same files with the same flags: passed.
- The NEON branch itself was not compiled. This host has no AArch64
  compiler or sysroot, so clang targeting AArch64 stops in the
  system headers before reaching the kernel. The x86 compiles cover
  the fallback branch that every non NEON target builds.

No benchmarks and no test executions were done for this section.
The CRC equivalence, the eight composed conversions, and the DCT
hoists are unverified by execution. Each rests on the construction
arguments above and compile only checks.

## JPEG (wave 10, unmeasured)

Context from `docs/PERF_COMPARISON.md`: JPEG decode at 180104 us/op
against 23896 for stb_image on a 1024x1024 4:4:4 file, and encode
faster than FFmpeg but with larger files. All changes here are in
`src/codec/fc_jpeg.c`. No benchmarks and no tests were run for this
wave, so every expected gain below is unmeasured. Compile checks
are at the end.

### Huffman decode lookup table

`huff_table_t` gained a 512-entry lookup table, built at SOS by
`huff_build_lut` from the canonical codes the DHT parser already
stored. A code of length up to 9 fills every index whose top bits
equal the code. `huff_decode` peeks 9 bits, and takes the entry
only when its length is no more than the real bits loaded
(`len <= avail_bits`). On a miss nothing is consumed and the
original bit-by-bit walk runs unchanged, including for codes
longer than 9 bits. Building checks for overlapping or
out-of-range codes and clears `lut_valid` if either appears,
which disables the fast path for that table. A DHT segment that
redefines a table clears `lut_valid` too, so a stale table cannot
survive a redefinition.

Why the output is the same: the tables hold the same canonical
codes, and a hit requires the code bits to be real loaded bits,
not zero padding below `avail_bits`. The slow walk finds the same
symbol after reading the same number of bits, because the codes
are prefix free and the build rejects overlaps. Validation after
decode (DC size, AC run and size limits) is untouched.

Expected area: decode entropy decoding, which was one bit load and
a linear scan over up to 256 symbols per bit before this change.

### 64-bit bit reader

The decoder bit reader is now a top-aligned `uint64_t` accumulator
with an `avail_bits` count of real loaded bits. `br_peek64` fills
the accumulator (loading entropy bytes through the unchanged
`br_fill_byte`, with the same 0xFF00 unstuffing and the same
failure statuses) and returns the window without consuming.
`br_get_bits` fills only until the requested count is loaded, then
takes bits from the top. A consume past `avail_bits` never
succeeds silently. It returns the status the load at that position
produces, truncated at the buffer end or invalid format at a
marker, which is what the old reader returned when it ran out of
bytes mid-read. A failed load is cached in `fill_blocked` because
the buffer is immutable and `pos` does not move on failure, so a
retry would return the same status. This also stops a long 0xFF
run at a truncated end from being rescanned on every peek.

Two details keep restart markers exact. A load never consumes a
marker byte as entropy data, so peeking near a restart boundary
loads only bytes before the marker. And a peek can load whole
bytes that the next symbol does not consume, which the old reader
never loaded. `br_expect_restart` therefore rewinds `pos` over
`avail_bits / 8` whole unconsumed bytes using a 16-entry history
of load end offsets (`load_ends`, indexed by load sequence, reset
at each boundary). After the rewind, `pos` is just past the byte
holding the last consumed bit, which is the position the old
reader had. The marker check itself is unchanged.

`receive_extend` goes through the new `br_get_bits`, so DC and AC
magnitude bits get the same fill and consume path.

Expected area: decode entropy decoding, shared with the lookup
table above. The per-bit byte loads with a bounds check per bit
are gone. Huffman symbols and magnitude reads now consume from
the accumulator.

### IDCT clip loop

Checked first: decode already calls `fc_k_idct8x8`, the SIMD
dispatch entry point, and encode already calls `fc_k_fdct8x8`.
No per-pixel kernel call exists to remove. The remaining per
pixel work in `jpeg_idct_range` was the `clamp_round_255` call and
the row offset arithmetic. `clamp_round_255` is now `static
inline` with the same double arithmetic (`floor(v + 0.5)`, same
clamp bounds), and the loop hoists a row pointer and a row pointer
into the spatial block. Same input values, same rounding, same
bytes out. This is a mechanical change only. Anything that changed
the float arithmetic, such as an integer IDCT, was out of scope
for an equivalence-preserving wave.

### FDCT quantize: reciprocal skipped

`quantize_fdct` still divides by the quantizer value per
coefficient. Replacing division with a multiply by a precomputed
reciprocal (`1.0f / q`) can differ by 1 ulp and can flip a rounded
coefficient at a boundary, so it was skipped under the equivalence
rule for this wave. No bounds or clamps in that loop changed
either, since the loop has neither beyond the sign branch, which
the division result decides. The encode FDCT path is otherwise as
it was: `fc_k_fdct8x8` into `quantize_fdct`, then zigzag reorder.

### Entropy encode bit writer

`bit_writer_t` now accumulates into a 64-bit buffer (`bitbuf`,
`bitcnt` kept in the low bits) and flushes 4 bytes at a time
through `bw_emit`. `bw_emit` stages the bytes, inserts the 0x00
stuffing byte after every 0xFF exactly as the per-byte writer did,
and appends them in one `fc_buffer_append` call. `bw_flush` pads
with one bits to a byte boundary as before, then emits the
remaining 1 to 4 bytes the same way. The emitted byte stream is
identical by construction. The only difference on a failure path
is how many bytes reached the output buffer before an append
failed, since a batch either appends or does not. Encode returns
the error either way, and the caller's buffer contents on an
encode error are not part of the result.

Expected area: encode entropy coding. The per-byte append calls
(and their reserve checks) drop to one call per 4 emitted bytes.
Encode was already faster than FFmpeg in the wave 7 comparison,
so this is a smaller target than decode entropy.

### Compile checks

Locked with `flock /tmp/framecore-wave4.lock`, compile only:

- gcc single TU compile of `src/codec/fc_jpeg.c` with `-std=c17
  -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wconversion
  -Wsign-conversion -Werror -O2`: passed.
- clang single TU compile with the same flags: passed.
- CMake configured in `/tmp/fc-w10-jpeg` (Release, `FC_WERROR=ON`,
  tests/tools/benchmarks off), built the `fc_jpeg.c` object target
  only: passed, exit 0. No test binary was built or run.

### Unmeasured

Nothing in this section is measured. No benchmark, no test run,
no output comparison was executed for this wave, per the wave
rules. The claims rest on the construction arguments above. The
decode changes target the entropy stage, which the wave 7 numbers
point at but do not isolate from IDCT and color conversion, so
the actual split of any gain is unknown until a later wave can
run the harness.

## PNG/DEFLATE (wave 10, unmeasured)

Wave 7 context from `docs/PERF_COMPARISON.md`: PNG decode took
93248 us against stb_image at 32887 us, and PNG encode ran faster
than spawn-adjusted FFmpeg while producing a 35% larger file
(343724 bytes against 254750 on the 512x512 gradient). The encoder
parameters in the code are a 15-bit hash, a maximum chain of 128,
one lazy step, 65535-byte blocks, and a per-block choice between
fixed Huffman and stored using the exact fixed-block bit cost.
This section changes `src/codec/fc_deflate.c` and
`src/codec/fc_png.c` only. Nothing here is measured.

### Decode window copy (bit-identical output)

A match copy with length at least 8 and distance at least the
length now reserves capacity once and uses `memcpy`. In that case
the source range ends at or before the destination start, so no
byte the copy writes is read back as a later source byte. The
bytes written are the already-produced bytes, which is what the
old byte loop copied. Capacity is reserved before the source
pointer is taken, because reserving can realloc the output
buffer. Overlapping matches and matches shorter than 8 bytes keep
the old byte loop.

### Decode bit reader (bit-identical output)

The inflate bit reader widens its accumulator to 64 bits. A fill
helper loads bytes while at most 56 bits are buffered, so it loads
at most 8 bytes and bits above the valid count stay zero.
`fc_br_bits` keeps its old logic. It loads only while fewer than
the requested bits are present and returns `FC_ERR_TRUNCATED`
when the input ends first, without consuming a value. The peek in
the Huffman fast path below is the only new reader. It runs only
when at least 9 real bits are buffered, so zero padding past the
end of input never takes part in a match. Stored blocks still
work from the same fields. Whole bytes already loaded sit in the
low bits (`bitcnt / 8` of them after alignment, at most 7), and
`pos` has advanced only past real input bytes, so the existing
buffered-then-contiguous-slice copy in the stored path reads the
same bytes as before.

### Decode Huffman lookup table (bit-identical output)

Each decoded Huffman tree now also builds a 512-entry primary
table in `fc_huff_build`. The table comes from the canonical code
assignment for the same lengths the slow walk decodes. `next[len]`
starts at the first code of each length and increments per symbol
of that length in symbol order. A code of length L at most 9 fills
the reversed-peek range `[code << (9 - L), (code + 1) << (9 - L))`.
Reversing the 9-bit peek puts the first stream bit, which is the
most significant bit of the code, at the top, and the code then
occupies the top L bits. Each entry packs the code length and
symbol plus one into one `uint16_t`. Entry 0 means no code of
length at most 9 matches there.

Codes longer than 9 bits leave entry 0 in their range. That range
cannot belong to a shorter code in a validated prefix code, since
a shorter code covering it would be a prefix of the longer code.
A table miss, a table with fewer than 9 real bits buffered, and an
empty distance tree all fall through to the unchanged one-bit-at-a
-time walk. That walk keeps the old results and the old errors,
including truncation partway through a code and invalid format
after 15 bits. The cost paid per block is building two 512-entry
tables. The saving aimed for is one peek and a 9-bit reversal per
symbol instead of up to 15 single-bit reads. That trade is
unmeasured.

### PNG unfilter loops (bit-identical output)

The unfilter loop now switches on the filter type once per row
instead of once per byte, with one loop per filter. None adds a
predictor of 0, so it does nothing. Up with no row above also does
nothing, and Up otherwise adds the row above through `restrict`
pointers to two disjoint row ranges. Sub splits the row into
chains by index modulo the filter bytes-per-pixel. A chain's
predictor is the previous reconstructed byte in the same chain,
chains do not interact, and each chain runs front to back, so the
result matches one ascending pass. The first bytes-per-pixel
bytes have predictor 0 in both forms. Average and Paeth split
each row into a head segment before one full pixel and a tail.
In the head the left and upper-left predictors are 0. In the tail
the left predictor is the already reconstructed byte one pixel
back, because the tail runs in ascending order. The formulas are
the old ones, including Paeth. Paeth selection keeps its tests
and their order, written as conditional expressions instead of
early returns. Ties still resolve to the left predictor first,
then the row above, so the chosen predictor is the same for every
input. Byte addition still reduces modulo 256.

### PNG single IDAT path (bit-identical output)

The first IDAT chunk is no longer copied into a growable buffer.
Decode keeps its pointer and length into the caller's buffer and
inflates from there when there is only one IDAT chunk, which is
the same byte stream the copy held. When a second IDAT chunk
arrives, decode materializes the first chunk into the buffer,
appends the second, and appends any later chunks as before, so
multi-IDAT files take the old path and inflate the same bytes.
The empty-stream check uses the single-chunk length when there is
one chunk and the buffer length otherwise, so one empty IDAT is
still invalid as before. The one path that can differ is out of
memory timing, since the single-chunk path skips one allocation.

### Encode bit writer (byte-identical for the same token stream)

The deflate bit writer accumulates into a 32-bit buffer and
flushes 4 bytes per append, least-significant byte first, which
is the order the old per-byte flushes emitted. A write that
crosses the 32-bit fill is split at the boundary and the rest
continues after the flush, so no bits are dropped. Alignment now
flushes any complete bytes still buffered and then the padded
partial byte, where the old writer had already flushed complete
bytes as it went. The stored-block cost check reads
`(bitcnt + 3) % 8`, which is still the bit offset in the current
byte because complete buffered bytes contribute whole multiples
of 8. With the same token stream this item emits the same bytes
as before.

### Encode long-match insert skip (token stream changes)

After a match of length at least 32, the tokenizer no longer
inserts hash entries for interior positions of the match. It
moves the inserted cursor to the last matched position and
inserts only that position, then continues at the end of the
match. The cursor still ends at the match end, so the block entry
invariant is unchanged. A later position can lose a candidate it
would have found through an interior entry, so tokens after a
long match can differ and the output can grow slightly. Every
token emitted is still a literal or a match that was actually
found in the input, so the stream stays valid deflate and zlib.
Alone, the bit writer item above is byte-identical. Combined with
this item, encode output bytes can change. No roundtrip or size
comparison was run in this wave, so the size effect is unmeasured
and the roundtrip claim rests on the token argument above.

### Verification (compile only)

Compile checks only, per the wave rules. No benchmark ran, no
test binary ran, and no output comparison ran.

- gcc `-std=c17 -Iinclude -Wall -Wextra -Werror -O2` compiled
  `src/codec/fc_deflate.c` and `src/codec/fc_png.c` as single
  translation units. Passed.
- clang with the same flags compiled both files the same way.
  Passed.
- `flock /tmp/framecore-wave10.lock cmake --build build --target
  fc_png_deflate` built the library and the `fc_png_deflate`
  target. Passed, and the built binary was not run. The existing
  build cache is not a WERROR build, and the build printed one
  warning from an unrelated file, `src/simd/fc_k_resize_scalar.c`
  (unused parameter). No warning came from the two files above.

### What a first measured run should check

The construction arguments cover equivalence, but they are not a
substitute for the corpus checks this wave was not allowed to
run. Those checks should include dynamic Huffman blocks with
codes longer than 9 bits and a single-code distance tree,
truncated streams with fewer than 9 bits left mid-symbol, a
stored block after a compressed block, overlapping matches and
non-overlapping matches of length at least 8, all five PNG filter
types on the first row and later rows, sub-byte rows and 16-bit
RGBA rows, single-IDAT and multi-IDAT files, and encode
roundtrips through an independent inflater with a size report on
data that produces matches of length at least 32.

## Blur kernels (wave 10 overflow, unmeasured)

All changes are in `src/simd/fc_k_filter_avx2.c`,
`src/simd/fc_k_filter_sse2.c`, `src/simd/fc_k_filter_avx512.c`, and
`src/simd/fc_k_filter_neon.c`. No benchmarks were run and no tests
were executed. Every output below is meant to be bit-identical to
the old kernel for the same backend. Nothing here was verified by
execution. Treat the equivalence claims as construction arguments
plus clean compiles until someone runs the filter tests.

One premise in the task brief was stale. Box V in all four files
already used sliding column sums before this section. There was no
direct per-tap reload loop to replace. The audit found the remaining
redundant work listed below instead.

### Box V sliding sums, and the initial sums

The sliding state was already in place in every backend.
`box_v_init_col_sums` builds the clamped window for output row 0:
`radius + 1` copies of row 0 standing in for the clamped negative
taps, rows 1 to `min(radius, height - 1)`, and the extra clamped
copies of the last row when radius reaches past the bottom. Each
step to the next output row then adds row `clamp(y + radius + 1)`
and subtracts row `clamp(y - radius)`. Integer add and subtract are
exact, so each lane holds the same window sum at every row as a
direct clamped tap sum would. That part is unchanged.

What changed is the cost of building those initial sums. The row
adds now run in epi32 lanes for full vector chunks in the AVX2,
AVX512, and SSE2 files. AVX2 and AVX512 also run the multiply rows
through `mullo_epi32`. The low 32 bits of an epi32 multiply are the
same bits as the scalar `(uint32_t)(multiplier * byte)` product,
for every multiplier and byte, so the stored sums match lane by
lane. Each lane adds rows in ascending row order, which is the
scalar order. Tails stay scalar, with the same expressions.

SSE2 keeps its multiply rows scalar. The file restricts itself to
SSE2 instructions, and SSE2 has no 32-bit lane multiply. Its row
adds are vectorized, which is the repeated part when radius is
large. The old zero pass over scratch is gone in all three x86
files. It was dead work: the height 1 path assigns `count * byte`
to every element, and the height above 1 path assigns
`top_mult * byte` to every element, before anything reads scratch.

NEON keeps scalar initial sums. Its widen helper for the sliding
update loads 8 bytes to widen 4 lanes, which is not safe at a row
end, and this host has no AArch64 compiler to check a safer variant
against. I did not mirror the init change there. The NEON sliding
update itself is unchanged and was already present.

Two options were considered and left alone. Keeping the column
sums in registers across all rows means swapping the loop order to
column chunks. That turns a streaming row traversal of the source
into repeated narrow column traversals, so wide planes would reread
source cache lines instead of consuming each line once. The scratch
traffic it saves is cache resident, while the per-pixel scalar
division stays either way. I did not take that trade without
measurements. The division itself is unchanged everywhere. Box
kernels still compute `(sum + count / 2) / count` in scalar code
per lane. No reciprocal multiply and no vector integer divide was
introduced, so no new exactness question arises for any radius the
kernels accept.

### Box H middle region

The middle region used to load and widen `2 * radius + 1` shifted
vectors per chunk of pixels. It now takes vector prefix
differences from the prefix sums the function already builds.
Lane `i` of a chunk starting at `x` computes
`P[x + i + radius + 1] - P[x + i - radius]` in epi32 lanes, adds
`count / 2`, and divides scalarly, exactly as the old epi16 path
did after its tap adds.

The window sum is at most `33 * 255` under the existing
`radius <= 16` gate, and the epi32 subtraction wraps modulo 2^32
exactly as the scalar `uint32_t` prefix difference does, so the
lane value is the exact window sum. Prefix loads stay inside
`scratch[0..width]`. A chunk is only issued in the middle region,
where `x + lanes - 1 < width - radius`, which bounds the highest
prefix index at `width` and the lowest at 0 or above. Edge pixels
and the middle tail still use the scalar prefix formula. The
radius above 16 and NULL scratch delegations are unchanged.

Per chunk this replaces `2 * radius + 1` tap loads and widens with
two prefix loads and one subtract. The scalar prefix build and the
scalar divisions are the same as before, so the saving is the tap
traffic only. Expect it to matter most at larger radius within the
gate, where the tap count is highest. That expectation is
unmeasured.

### Gaussian weight broadcasts

The weight broadcast sat inside the pixel loop, so each tap
rebroadcast its weight for every chunk. The middle loops now
process two chunks per tap pass in all four files. One broadcast
feeds two accumulators. Each accumulator still adds taps in
ascending order, and the x86 files still use mul+add with no FMA
added. NEON still uses `vfmaq_f32` per accumulator, as before.
Interleaving two independent accumulators does not change either
accumulator's sequence of float operations, so each output value
keeps its old rounding. The single chunk loops remain for the
remainder.

### Sobel audit, no change

Sobel already works row by row with three loaded rows per output
row. Consecutive chunks overlap by the vector width minus one
byte in each row, so the shifted loads hit cache lines that the
previous chunk touched. Reusing widened vectors across output rows
would need either register storage for a whole row, which width
does not bound, or column tiling that reloads rows per tile. The
scalar double sqrt per pixel is unchanged, since changing it is
what would put the bitwise result at risk. The AVX2 file already
clears YMM state before that scalar loop. No Sobel code changed.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`, with
`-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wformat=2
-Wconversion -Wsign-conversion -Werror -Iinclude`:

- gcc TU compiles with `-mavx2` for `fc_k_filter_avx2.c`, with
  `-msse2` for `fc_k_filter_sse2.c`, and with `-mavx512f
  -mavx512bw` for `fc_k_filter_avx512.c`: passed.
- clang TU compiles with the same per-file flags: passed.
- The NEON file compiled as an empty translation unit on x86 with
  both compilers: passed. The NEON branch itself was not compiled,
  since this host has no AArch64 compiler or sysroot. The NEON
  changes use only intrinsics already present in that file
  (`vld1q_u32`, `vsubq_u32`, `vaddq_u32`, `vdupq_n_u32`,
  `vst1q_u32`, `vld1q_f32`, `vfmaq_f32`) and mirror the x86 forms.
- Default target compiles of the AVX2 and AVX512 files, exercising
  their non-SIMD fallback branches: passed.

No benchmarks and no test executions were done for this section.
The first run of the filter tests should check box radii on both
sides of the vector chunk widths and the radius 16 gate, heights
of 1 and 2, widths below one chunk, and gaussian kernel lengths
that leave a one chunk remainder after the paired loop.

## PNG encode filters (wave 10 overflow, unmeasured)

Subagent 30 of wave 10 (overflow E). Only `src/codec/fc_png.c` and
this section changed. The encoder previously wrote filter type 0
(None) for every row and let zlib compress the raw scanlines. It now
chooses a filter per row. Filter selection typically improves the
compression ratio on photo-like rows. Output bytes change; the PNG
stays valid and the decoder is unchanged (it already un-filters all
five types). No benchmarks and no test executions were run for this
wave. Compile-only checks are at the end.

### What changed

`fc_png_encode` evaluates the candidates {None (0), Sub (1), Up (2),
Paeth (4)} for each row (Average is not evaluated) into two scratch
row buffers allocated once with `malloc` at `packed_row_bytes` bytes
each and freed on every exit path. The wave-8 `packed_row_bytes`
and `data_size` validation of the effective (post-conversion) image
is untouched and runs before any filtering; only packed row bytes
are ever read, never stride padding.

Each candidate is scored with the MSAD heuristic libpng uses: the
sum of the absolute values of the filtered bytes interpreted as
signed int8, accumulated in a `uint64_t` (a maximal 16384 by 4 row
is 65536 bytes times 255, far inside the range). The filtered byte
is computed as `(raw - predictor) mod 256` with the predictor taken
from the original, unfiltered left and prior-row bytes, exactly
inverting the decoder in the same file: Sub uses the byte one pixel
back (0 in the head), Up uses the prior row byte (0 on the first
row), and Paeth uses `fc_png_paeth(left, prior, upper-left)` with
each term 0 when out of range. Bytes per pixel is the channel count
from `fc_image_num_channels` on the effective format, which equals
the filter bpp for the 8-bit depths this encoder writes. Because
the predictors come from original bytes, any chosen filter decodes
to the identical pixels under a correct unfilter; the guarantee is
by construction, not by measurement in this wave.

Tie-breaking is deterministic: candidates are evaluated in the
order None, Sub, Up, Paeth and a candidate replaces the incumbent
only on a strictly lower score, so the earlier filter wins ties.
This is documented in a comment at the selection site. The chosen
filter byte and filtered row are appended to the same raw scanline
buffer the encoder already built, which is then zlib-compressed as
before, so the downstream deflate flow is unchanged.

First-row note: Up equals None there and Paeth equals Sub there, so
ties keep None and Sub respectively on the first row.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`,
  TU compiles of `src/codec/fc_png.c`: passed for both compilers.
- `cmake --build build --target fc_png_deflate`: built `libframecore.a`
  and the `fc_png_deflate` executable clean for this file (one
  unrelated warning in `src/audio/fc_flac_encode.c` from concurrent
  edits in the tree). The built binary was not run.

UNVERIFIED: no roundtrip was executed for this wave, so the
filter-selection logic is unverified by execution; this is also
flagged in a code comment at the selection site. Verify with the
`fc_png_deflate` roundtrip tests (`test_png_deflate`) in the next
verification wave, including rows where each of None/Sub/Up/Paeth
wins, first rows, padded-stride sources, and every encoded format
(GRAY8, GRAY_ALPHA8, RGB24 via BGR24 conversion, RGBA32 via BGRA32
conversion). The size effect is unmeasured.

## BMP/PPM (wave 10 overflow, unmeasured)

Changes are confined to `src/codec/fc_bmp.c` and `src/codec/fc_ppm.c`,
plus this section. No benchmarks and no test executions were run for
this wave. Every item below is argued byte-identical by construction.
The wave-8 `data_size` validation at both encode entries and all
decode-side bounds checks (`pixel_end`, palette availability, raster
presence) are untouched.

### BMP decode: one loop per bpp, pointer bumps

The unified loop branched on bpp and recomputed source and
destination offsets per pixel. It is now three loops selected once
before the row loop, with source and destination pointers advanced
per pixel instead of multiplied. Each loop makes the same byte
assignments as the branch it replaces (24bpp: BGR to RGB; 32bpp:
BGRA to RGBA, alpha copied; 8bpp: palette entry bytes 2, 1, 0), keeps
the same top-down/bottom-up source row mapping, and keeps the same
palette bounds check returning `FC_ERR_INVALID_FORMAT` at the same
first out-of-range pixel in output scan order.

Skipped: the bulk-copy-then-flip-rows variant. The channel swizzle is
unavoidable per pixel either way, and writing straight into the
correct destination row already avoids the extra copy and flip
passes, so that shape adds work rather than removing it. A 32bpp
word-wise R/B swap was also left as four byte moves; the byte form is
endianness-independent and the compiler sees the same values.

### BMP encode: reserve up front, one header append

`fc_buffer_reserve` now reserves the exact checked file size before
any bytes are written, so the header and row appends cannot grow the
buffer. The 54-byte header is built on the stack with little-endian
stores identical to the per-field appenders (`fc_buffer_append_u16le`
and `fc_buffer_append_u32le` emit the same shifts) and written in one
append. Row order, row bytes, and zero padding are unchanged. The
`fc_image_convert` step is retained: bypassing it with a direct
swizzle from the caller's format would have to reproduce its channel
semantics for every source format, which is not construction-equal
without a case-by-case proof. On a reserve failure the output buffer
now holds nothing yet, where partial header bytes could previously be
present; successful encodes emit the same bytes.

### PPM decode binary: memcpy fast path at maxval 255

When samples are one byte and `maxval` is 255, `ppm_scale_sample`
returns the sample unchanged for every byte value, so the validated
raster is already the decoded image: one `memcpy` when the image
stride is packed, one per row otherwise. All other binary cases keep
`ppm_scale_sample` per sample but walk source and destination with
pointers (flat over all samples when packed, per row otherwise)
instead of recomputing sample indices; the sample order, the 2-byte
big-endian read, and the scaling arithmetic are unchanged.

### PPM decode ASCII: inline token fast path

The ASCII loop now skips whitespace and accumulates digits inline,
reserving `ppm_parse_uint` for anything else. The overflow test
(`v > (UINT32_MAX - digit) / 10`) and the digit accumulation are the
same expressions, so an overflowing token returns
`FC_ERR_INVALID_FORMAT` exactly as before. End of input, a non-digit,
and `#` comments fall through to the untouched `ppm_parse_uint`, so
truncation and format errors, and comment handling mid-raster, are
unchanged. At `maxval` 255 the fast path writes the same clamp
`ppm_scale_sample` applies; other maxvals still call it. Destination
writes use a running pointer within each row (stride still honored
per row), replacing per-sample index arithmetic.

### PPM encode: reserve up front

Row size, the stride check, and the checked raster and total sizes
now run before the header is appended, followed by one
`fc_buffer_reserve` for header plus raster. The header text and the
per-row appends are unchanged, so a successful encode is byte
identical. On the size or stride errors the output buffer is now
untouched where the header was previously appended first; that is
the only observable difference, and it is on failure paths only.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`,
  TU compiles of `src/codec/fc_bmp.c` and `src/codec/fc_ppm.c`:
  passed for both compilers.
- `cmake --build build --target fc_ppm_bmp`: built `libframecore.a`
  and the `fc_ppm_bmp` executable. Passed. The binary was not run.

No benchmarks, no test executions, and no output comparisons were
done for this section. Every effect above is expected overhead
removal and is unmeasured; byte identity rests on the construction
arguments, pending the next verification wave.

## WAV/FLAC encode (wave 10 overflow, unmeasured)

Subagent 26 of wave 10. Files in scope were `src/audio/fc_wav.c`,
`src/audio/fc_flac_encode.c`, and this section. Only the FLAC file
changed. No benchmarks and no test executions were run for this
wave. Every effect below is unmeasured. Compile-only checks are at
the end of this section.

### WAV sample copy and pad: audited, no change (byte-identical)

`fc_wav_encode` already appends the sample payload in one call,
`fc_buffer_append(out, buf->data, expected)`, after checking that
`data_size` equals frames times channels times bytes per sample.
There is no per-frame or per-sample copy loop to replace. The odd
size pad is also already a single `fc_buffer_append_u8(out, 0u)`.
Both items from the task list were therefore already in the shape
wanted, so `fc_wav.c` is unchanged. No code change means the WAV
bytes stay byte-identical by construction.

### FLAC Rice candidate pruning (applied, byte-identical)

Exact bit simulation is the known cost in
`flacenc_eval_rice_candidate`. It already had two exact prunes. A
per-sample lower bound aborted a candidate once the running sum
reached the current best, and the Rice parameter loop stopped once
a parameter's partial cost reached that partition's best so far.
This wave tightens both with partition minima that hold for every
candidate, plus a slightly stronger form of the first bound.

- The lower bound now adds 4 bits for the minimum partition
  parameter field. Every encoding has at least one partition, and
  method 0 writes a 4-bit parameter per partition. Cost at least
  4 bits was missing from the bound before.
- Before a partition is costed, the code computes the minimum for
  the partitions after it. Each later partition costs at least its
  parameter bits (4 or 5 by method) plus one bit per sample it
  holds. A Rice sample costs quotient plus 1 plus parameter bits,
  which is at least 1. An escaped sample costs the raw width, at
  least 1 bit. So the current partition costs at least its
  parameter bits plus its sample count, and later partitions cost
  at least the sum above. When the running total plus those minima
  reaches the current best, the whole partition order and method
  pair is dropped before its samples are scanned.
- Inside the Rice parameter search, the stop limit is now the
  smaller of the partition best so far and the budget left for
  this partition after reserving the minima for later partitions.
  A partial cost at that limit can no longer lead to a winning
  total, so the scan stops. A `complete` flag keeps a stopped scan
  from being recorded as the partition best. Without the flag the
  partial sum would understate that parameter's true cost.
- After a partition's best is known, the same minima are checked
  again. If the total plus this partition plus the later minima
  reaches the current best, the candidate is dropped instead of
  costing the remaining partitions.

Equivalence class is byte-identical FLAC output, which is stronger
than the tolerance this wave allows for FLAC. The encoding path is
unchanged. Pruning only skips cost computation. A pruned candidate
could not reach a total below the current best, because its true
total is at least the running total plus the minima used to prune
it. Updates still happen only on a strict less-than, in the same
candidate order (fixed orders, then LPC orders and precisions, then
partition orders, then methods), so ties keep the first candidate
that reached the best total, as a full search would. The escape
candidate is costed by formula as before when it is the only option
left, and the after-partition check drops it on the same terms the
old total check did.

The cheaper fallback in the task list, skipping LPC orders above 4
for blocks under 512 samples, was not applied. It would change
chosen candidates on short blocks. The exact pruning above was
available in this code, so there was no need to trade output
choices for speed. That fallback stays available to a later wave
that accepts changed FLAC bytes.

### FLAC stereo decorrelation budget (applied, byte-identical)

Stereo frames already skipped the second channel when the first
channel alone reached the best mode total, and the second channel
already got a budget of best total minus the first channel cost.
This wave adds a floor for one channel's cost and uses it to
tighten the first channel's budget.

The new `flacenc_min_subframe_bits` returns 8 for blocks of at most
12 samples and blocksize plus 6 above that. Verbatim costs
8 plus blocksize times bits per sample, with at least 8 bits per
sample. A Rice choice costs a header of at least 8 bits, the 6
method and partition bits, at least one 4-bit parameter, and at
least one bit per residual sample. Order is at most 12, so at
least blocksize minus 12 samples remain. At 12 samples or below,
the no-residual case can cost just the 8-bit header, so the bound
stays at 8.

- A mode cannot replace the current best once the best total is
  at most twice that bound, since both channels together cost at
  least twice the bound. Such modes are skipped before the stereo
  transform runs.
- Otherwise channel 0 gets a budget of best total minus the bound
  for channel 1, instead of the full best total. A winning mode
  must satisfy that inequality, because its channel 1 cost is at
  least the bound.
- If channel 0 comes back at or above that tighter budget, channel
  1 is not evaluated. Its cost would push the mode total to the
  best total or past it.

Equivalence class is again byte-identical FLAC output. Mode order
and the strict less-than mode update are unchanged, so ties keep
the first mode that reached the best total. Every skipped mode or
skipped channel provably cannot produce a mode total below the
current best. The chosen mode, both subframe choices, and every
emitted bit follow the same path as before.

The other decorrelation idea in the task list, evaluating
independent and mid-side first and trying left-side and side-right
only under some condition, was not applied. It would change chosen
modes on some stereo material. The budget bound above prunes
inside the existing all-mode evaluation without giving up any
mode that could still win.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`,
  TU compiles of `src/audio/fc_wav.c` and
  `src/audio/fc_flac_encode.c`: passed for both compilers.

No benchmarks and no test executions were done for this section.
The byte-identity claims rest on the pruning arguments above,
pending the next verification wave.
