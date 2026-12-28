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

## Resize/blur (wave 11, unmeasured)

Subagent 16 of wave 11. Files changed: `src/filter/fc_resize.c`,
`src/filter/fc_filter.c`, `src/simd/fc_k_resize_scalar.c`,
`src/simd/fc_k_resize_sse2.c`, `src/simd/fc_k_resize_avx2.c`,
`src/simd/fc_k_resize_avx512.c`, `src/simd/fc_k_filter_scalar.c`,
`src/simd/fc_k_filter_sse2.c`, `src/simd/fc_k_filter_avx2.c`,
`src/simd/fc_k_filter_avx512.c`, and this section. The dispatch TU,
`fc_k_resize.h`, and the NEON kernels were outside this wave's file
set and were not edited. No benchmarks and no test executions were
run for this wave. Every item below is argued bit-identical per
backend by construction, and is unverified by execution until the
resize and filter tests run. Wave 7 context from
`benchmarks/RESULTS.md`: box_blur_r2 AUTO 1.05x, gaussian_sigma2
1.66x, resize_lanczos 1.78x, resize_bilinear 0.92x (scalar vs AUTO).

### Horizontal resize: one tap table per resize call

`fc_image_resize` called `fc_k_resize_h_f32` once per row per channel,
and each call re-evaluated every tap weight for every dst position
(two `sin()` calls per tap for lanczos), even though the weights
depend only on the dst index. `fc_resize.c` now builds the taps once
(raw double weights, clamped indices, weight sums, tap counts,
nearest-fallback indices, and the bilinear lerp parameters) for the
`src_width -> dst_width` geometry and passes them to new
table-based kernel variants. The table is read-only after the build,
so parallel row workers share it safely. Past a 2^20 entry cap, on
allocation failure, or for a single-column source, the table stays
invalid and the existing per-row kernels run unchanged.

Each backend variant replays its own original arithmetic on the
stored values, which is what keeps the output bit-identical per
backend rather than merely close to the scalar reference:

- Scalar: same `(w / sum) * src` double accumulation in tap order,
  with the stored sum and the same `sum_abs < 1e-12` nearest fallback.
  The non-table scalar kernel also now normalises its stored weights
  once per tap before accumulating; the division produces the same
  double it produced inside the accumulation loop.
- SSE2, AVX2, AVX-512 generic paths: stored raw weights cast to float
  exactly as before, the same 4/8/16-wide gathered tap chunks with
  zero-padded remainders, the same horizontal sum, and the same final
  division by `(float)sum`. Storing raw weights (not pre-normalised
  floats) is deliberate: dividing each product at the end is the
  original rounding, and normalising up front would move it.
- Bilinear upscale fast paths keep their lerp form
  (`(1-f) * src[i0] + f * src[i1]`) with the stored float fractions;
  the AVX-512 bilinear tail, which the old kernel computed through
  the scalar double dot, replays that dot from the stored taps.
- A NULL table delegates each variant to its non-table kernel, and
  the `src_len > INT32_MAX` scalar delegations are unchanged. All
  existing kernel signatures are untouched, so direct backend calls
  from tests behave as before.

The dispatched wrapper `fc_k_resize_h_f32_table` lives in
`fc_k_resize_scalar.c` and replicates the resolve logic in
`fc_k_resize_dispatch.c` (forced backend, then feature fallback
AVX-512 -> AVX2 -> SSE2 -> scalar), because the dispatch TU was not
in this wave's file set. On ARM it calls the NEON kernel's non-table
entry point, so NEON arithmetic is unchanged there. The byte-dot
fallback used when a worker cannot claim deinterleave scratch still
evaluates weights per pixel; it only runs when the scratch pool is
exhausted, and was left alone.

Skipped: reusing the vertical tables across channels the same way.
The vertical kernels already build a per-range table once per call,
but `fc_resize.c` re-enters per channel and per parallel chunk, so
the vertical taps are still evaluated once per channel. An external
vertical table needs a dispatched vertical variant and the same
table plumbing as the horizontal one; the horizontal win (one
evaluation per dst position instead of per row per channel) is the
larger and safer step, so the vertical variant was not taken here.

### Vertical resize: normalised float weights in the SIMD tables

The SSE2, AVX2, and AVX-512 vertical range kernels stored raw double
weights plus a per-row sum and computed `(float)(w / sum)` once per
tap per row in the accumulation loop. The tables now store that
normalised float directly, computed once per tap at build time from
a one-row raw buffer. The division is the same double division on
the same operands, so each stored float is bit-identical to the
value the accumulation loop used, and the broadcast, tap order, and
vector mul/add sequence are unchanged. A row whose weight sum is
~0 now keeps count 0 at build time, which the accumulation treats
as the existing nearest-row fallback, replacing the per-row
`sum_abs` check. Table rows also skip the per-row
center/tap-range recomputation the old loop ran even when a table
was present. The scalar vertical backend already stored normalised
double weights and is unchanged. Past the entry cap, or on
allocation failure, the original two-evaluation per-row path runs
with the same `(float)(w / sum)` computation as before.

Skipped: the scalar vertical fallback that recomputes weights per
pixel (`fc_k_resize_v_row_scalar` with no taps). It runs only when
the tap buffers cannot be allocated or the tap bound exceeds the
1M cap, where building a per-row buffer would change the
allocation-failure behaviour for an extreme-downscale corner.

### Gaussian vertical: tap-major scalar loop, bumped SIMD tap rows

The scalar vertical kernel resolved clamped row pointers per output
row already (wave 10), but gathered one column at a time across
taps. The row-pointer path now accumulates tap-major: the output
row starts at 0.0f and each element adds `weights[k] * rows[k][x]`
in ascending k order through sequential pointers. Every element
sees the same sequence of float multiplications and additions as
the per-pixel loop, starting from the same 0.0f, so each partial
sum is identical; only the traversal order changes. The
long-kernel per-pixel clamp path (kernel length over the 256 stack
cap) is unchanged.

The x86 SIMD vertical kernels recomputed `src + ys * width + x` per
tap per chunk. The middle-row loops now carry one pointer bumped by
`width` per tap (guarded so no pointer past the last tap row is
formed), visiting the same addresses in the same tap order. Edge
rows keep the scalar clamped pixel loop.

### Box blur and plane extract/repack audits

Scalar box-V initialisation was audited first: wave 10 already
replaced the per-column index math with sequential pointers over
rows of the scratch array, and the sliding update is sequential as
well. No per-sample index math remains there, so it was left alone.
The `fc_filter.c` float plane extract/write-back loops were already
stepped pointers; they gain a contiguous single-channel loop for
GRAY8, converting the same bytes in the same order (the uint8 plane
helpers already had a `memcpy` fast path for that case). The
remaining per-row offset multiplications in the gaussian and box
row-range wrappers run once per row, not per sample, and were left
as they are.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`, no runs:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`, TU
  compiles of `fc_resize.c`, `fc_filter.c`, `fc_k_resize_scalar.c`,
  `fc_k_filter_scalar.c`, the SSE2 pair with `-msse2`, the AVX2 pair
  with `-mavx2`, and the AVX-512 pair with `-mavx512f -mavx512bw`:
  passed for both compilers. The AVX2 and AVX-512 files were also
  compiled without their SIMD flags to cover the fallback branches:
  passed.
- CMake configured in `/tmp/fc-w11-16` with `FC_WERROR=ON`, then
  `cmake --build --target fc_simd_resize fc_filter_color`: passed,
  linking included. Neither binary was run.

No benchmarks and no test executions were done for this section.
The equivalence claims rest on the construction arguments above,
pending the resize (`fc_simd_resize`, `fc_transform_resize`) and
filter (`fc_simd_filter`, `fc_filter_color`) tests. The first
verification run should include same-size resampling (exact
identity), upscale and downscale per filter, single-column and
single-row sources, extreme downscale past the table cap, forced
scalar backend, and GRAY8 gaussian/box blur.

## FLAC (wave 11, unmeasured)

All code changes are in `src/audio/fc_flac.c`, plus this section.
No benchmarks were run and no tests were executed, so every effect
below is unmeasured. Each item taken aims for bit-identical PCM by
construction. The arguments below are checked by reading code, not
by execution, until a later wave runs the FLAC tests.

### LPC orders 5 to 8

Orders 5, 6, 7 and 8 now have unrolled restore loops next to the
wave 10 orders 1 to 4. Each sum is written as separate statements
in ascending coefficient order, `coeffs[0] * out[n-1]`, then
`sum += coeffs[1] * out[n-2]`, and so on, which matches the generic
loop. The floor shift, the residual add, and the bit depth bounds
check per sample are the same expressions as in the wave 10 cases.
Orders 9 to 32 keep the generic loop. Integer addition keeps the
same partial sums in the same order, so the restored samples are
the same values.

### Rice remainder fast path

Audit found that `flac_read_rice_signed` still sent the remainder
through `flac_br_read`, with its refill call and its argument and
bounds checks, on every residual sample. The helper now handles
the common case inline. When the Rice parameter is between 1 and
16 and at least that many bits are already buffered, it takes the
remainder from the top of the accumulator directly. Valid bits sit
in the low `bitcnt` bits, so the remainder starts at
`bitcnt - rice_param`, masked to `rice_param` bits. It then drops
`rice_param` from `bitcnt`, adds it to `bits_consumed`, and clears
the consumed top bits, or zeroes the accumulator when none remain.
Those are the same steps `flac_br_read` took after its checks.
When fewer bits are buffered, or the parameter is above 16, the
code falls through to `flac_br_read` unchanged, which refills or
reports truncation as before. Parameters above 16 can occur with
the 5 bit parameter field, up to 30, and they keep the generic
path.

Order is preserved. The quotient is read first, the remainder
second, and only then do the quotient overflow check and the
zigzag unfold run, so a truncated remainder still returns
`FC_ERR_TRUNCATED` ahead of the overflow check, exactly as before.
The unary counter refills toward 64 bits before counting, so the
buffered case should be the usual one mid-frame. That expectation
is unmeasured.

### Stereo decorrelation pointer walks

The three decorrelation modes in `flac_decode_frame` recomputed
`samples[(size_t)blocksize + i]` on every sample. They now walk
a pointer per channel and compare against the end of the first
channel. The left-side and side-right modes drop the old store of
a channel back onto itself, which wrote the value already there.
Each iteration reads both channel samples before it writes either.
Mid-side still reads mid and side into locals first, and the
shift and floor shift expressions, including the odd-side test on
the low bit of the side sample cast to unsigned, are unchanged.
The values written per sample are the same, so the PCM is the
same.

### Frame append direct writes

`flac_append_frame` already reserved the full frame size once,
but then appended sample by sample through `fc_buffer_append_u16le`,
`fc_buffer_append` for 24 bit, or `fc_buffer_append_u32le`. Each
of those redid a checked add and capacity and ceiling checks that
the reserve had already settled for the whole frame. The function
now reserves once, then writes bytes through a cursor at
`buf->data + buf->len` and advances `buf->len` once at the end.
The format branch sits outside the sample loops, and the source
walks the planar sample array by stepping `blocksize` per channel
instead of multiplying `ch * blocksize + i` per sample.

Byte for byte, each branch emits what the append it replaces
emitted. S16 writes the low 2 bytes little-endian, S24 writes the
low 3 bytes, and the remaining branch writes the low 4 bytes
little-endian, with the same masks and shifts. The width used for
the reserve is 2, 3 or 4 by branch, which equals
`fc_audio_bytes_per_sample` for S16, S24 and S32. Those are the
only formats the sole caller passes, since it builds the format
with `flac_format_for_bps`, so `frame_bytes` is unchanged on every
reachable path. A failed size multiplication or reserve still
returns before any byte is written, with the same status as
before. The appends after a successful full-frame reserve could
not fail on capacity, so removing their per-sample checks removes
no failure the caller could observe. A zero frame size returns
`FC_OK` with no writes, as the old empty loop did.

Two ordering points are unchanged. `flac_decode_frame` verifies
the frame CRC-16 before it returns samples, so direct writes only
ever run for a frame that already passed, and the STREAMINFO
total sample count check in `fc_flac_decode` still runs after the
whole decode loop, as before.

### CRC tables and fixed predictors, audited with no change

The header CRC-8 is already table driven since wave 10. The
`flac_crc8_table` lookup runs once per byte in `flac_crc8`, and
the frame header check calls it. CRC-16 is likewise one table
lookup per byte. No change was needed there.

The fixed predictors already switch on the order once, outside
the restore loop, with one loop per order 0 to 4 and no
per-sample branch on the order and no coefficient table indexing.
The default case is the order 4 loop, reachable only for fixed
type 12 because fixed types run from 8 to 12. No change was
needed there either.

### Verification (compile only)

Compile-only checks, run under
`flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`,
  TU compiles of `src/audio/fc_flac.c`: passed for both compilers.
- CMake Release configure in `/tmp/opencode/fc-w11-flac` with
  `FC_WERROR=ON`, tools and benchmarks off, then a build of the
  `fc_flac` target: it stopped on errors in `src/audio/fc_aac.c`
  from a concurrent edit in the tree (an implicit declaration of
  `fc_aac_peek9` and an unused `fc_aac_peek_lut`), not on this
  file. The generated object rule for `fc_flac.c.o` in that build
  was then rebuilt on its own and passed clean. No test binary
  was built to completion from that target and nothing was run.

No benchmarks, no test executions, and no output comparisons were
done for this section. Treat every equivalence claim above as an
argument checked by reading code, pending the next verification
wave.

## Convert/CRC/DCT/threading (wave 11, unmeasured)

Subagent 19 of wave 11. Files touched: the convert dispatch in
`src/image/fc_image.c`, the convert kernels and their header,
`src/simd/fc_k_crc_avx2.c`, `src/simd/fc_k_crc_sse2.c`,
`src/simd/fc_k_crc_dispatch.c` (comment only), `src/thread/fc_tpool.c`,
and this section. The DCT files and the allocator files
(`src/memory/fc_alloc.c`, `src/memory/fc_buffer.c`,
`src/memory/fc_arena.c`) were read and left unchanged, for the
reasons given below. No benchmarks were run and no tests were
executed this wave. Every change below is meant to leave output
bit-identical. Compile-only checks are at the end, and the
equivalence claims rest on construction arguments plus those
checks until the next wave runs the tests.

### Two new convert kernels

Wave 10 left four ordered pairs on the generic get/set pixel loop:
RGBA32 and BGRA32 to GRAY_ALPHA8, and GRAY_ALPHA8 to RGBA32 and
BGRA32. All four preserve a real alpha byte, and no existing kernel
chain is exact for them. A chain through GRAY8 loses the alpha byte
on the way into GRAY_ALPHA8. Feeding a gray-alpha buffer to the
packed-gray expansion kernel reads alpha bytes as gray values.
Wave 11 adds the two missing kernels instead of composing.

- `fc_k_rgba4_to_grayalpha(src, dst, count, bgr_order)` writes
  (BT.601 luma, source alpha) per pixel. The luma uses the same
  integer formula as every other luma kernel in the set,
  `(299*r + 587*g + 114*b + 500) / 1000` with the weights swapped
  when `bgr_order` is nonzero, and the alpha byte is copied from
  byte 3 of the source pixel. That is exactly what the generic loop
  computed: it expanded the pixel, replaced r, g, and b with the
  luma, and wrote r then a.
- `fc_k_grayalpha_to_rgba(src, dst, count)` writes (gray, gray,
  gray, alpha) per pixel, reading both bytes of each gray-alpha
  source pixel. The generic loop expanded the source to
  (g, g, g, a) and stored those four bytes for an RGBA32 target.
  For a BGRA32 target the stored bytes are the same four values in
  the same order, because the blue and red channels both hold the
  gray value, so the dispatch uses this one kernel for both
  targets. No separate BGRA kernel name was added.

Backends, following the existing file patterns:

- Scalar is the reference for both kernels.
- AVX2 has real kernels. The luma kernel reuses the planar shuffle
  and the shared luma core of `fc_k_rgba4_to_gray_avx2`, stages the
  eight luma bytes on the stack, then packs each (luma, alpha) pair
  from the source bytes the shuffle read. The expansion kernel is
  one per-lane shuffle, indices (0,0,0,1, 2,2,2,3, 4,4,4,5,
  6,6,6,7) repeated in both lanes, 8 pixels per block.
- SSE2 has real kernels. The luma kernel reuses the planar
  permutation and the shared luma core of
  `fc_k_rgba4_to_gray_sse2` and packs pairs the same way, 4 pixels
  per block. The expansion kernel builds on the two gray
  permutations already in the file: expand the gray bytes (which
  writes 255 at the alpha positions), clear those four positions
  with an and mask, then OR in the alpha bytes shifted from source
  bytes 1, 3, 5, and 7 to output bytes 3, 7, 11, and 15. Each
  alpha mask keeps exactly one byte, so the four terms are easy to
  check by reading.
- AVX512 and NEON delegate to the scalar reference in both
  branches of their files. Their output is the scalar output by
  construction. A vector version can replace the delegation later
  without changing results. Dispatchers for both kernels were
  added in `fc_k_convert_dispatch.c` with the usual backend
  fallback chain, and the backend declarations went into
  `fc_k_convert.h` next to the other convert kernels.

Wiring in `fc_convert_row` (`src/image/fc_image.c`): RGBA32 and
BGRA32 sources in the GRAY_ALPHA8 branch now call
`fc_k_rgba4_to_grayalpha` with `bgr_order` 0 and 1. A GRAY_ALPHA8
source in the RGBA32 branch and in the BGRA32 branch now calls
`fc_k_grayalpha_to_rgba`. With those four pairs wired, all 30
ordered pairs of distinct known formats go through kernels. The
generic get/set loop stays in the file as a defensive fallback. No
known pair reaches it now. It keeps the old semantics ready for a
format added later, instead of leaving such rows unwritten.

One honest limit: the AVX2 and SSE2 shuffle indices and masks are
hand-derived and were checked by reading plus compilation only.
No convert test ran this wave, so a wrong index would ship
silently until `fc_simd_convert` and `fc_image` run. Run those
first in the next verification wave.

### CRC AVX2 and SSE2 index construction

The wave 7 measurement had the AVX2 PSHUFB kernel at about 53 ms
per 1 MiB against about 0.9 ms for scalar, and the dispatch has
called scalar since. The cause named then was the index vectors:
inside the per-byte-position loop, both kernels built a full-width
index vector with a set intrinsic (32 bytes for AVX2, 16 for
SSE2) holding one variable nibble byte and zeros elsewhere, twice
per input byte, per block.

Wave 11 replaces those sets with a broadcast of the nibble to
every byte lane (`_mm256_set1_epi8` and `_mm_set1_epi8`). Only
byte 0 of each accumulator is read back, and byte 0 of a shuffle
with a broadcast index is the same table entry the zero-padded
index produced there. The other lanes now hold copies of that
entry instead of zeros, and nothing reads them. The extracted
CRC terms are unchanged, so the CRC output is unchanged. The
nibble table arrays also gained `_Alignas(32)` in the AVX2 file
and `_Alignas(16)` in the SSE2 file, and the per-iteration table
loads switched from unaligned to aligned loads. Table values are
unchanged. They are still built once at first use from the same
reflected polynomial 0xEDB88320 by the same recurrence, so no
const table paste was needed.

Dispatch is unchanged. `fc_k_crc32` in
`fc_k_crc_dispatch.c` still calls the scalar slicing-by-16 kernel.
The comment there now records the wave 11 fix. Whether the PSHUFB
kernels beat scalar after this change is unknown until someone
measures them, so they stay direct-call only for tests and
benchmarks. The table loads per byte position stay as they are.
Eight lookups per position are inherent to the nibble design, and
they hit cache after the first block. The removable overhead was
the index construction, and that is what changed.

### DCT kernels: audited, no change

All five DCT backend files were read. Wave 10 already hoisted the
0.25 broadcast in the SSE2, AVX2, NEON, and AVX512 IDCT loops,
hoisted row and table pointers in the scalar kernels, and removed
the AVX512 padded input copy. The remaining repeated work is
table row loads inside the tap loops. Those tables are const, so
the compiler can keep or reload them as it sees fit. Pinning eight
table rows in registers would need a local array that spills back
to the stack on the backends with fewer vector registers, or a
full unroll that risks changing the float summation order. With
no test runs allowed this wave, that trade was not worth it. No
DCT file changed. Float order is untouched because float code is
untouched.

### Thread pool node cache

Wave 10 considered a reusable node freelist for
`fc_tpool_submit` and skipped it. Wave 11 adds a bounded version
in `src/thread/fc_tpool.c`. Each pool now carries a free node
stack (`free_nodes` and `free_count` in `struct fc_tpool`), capped
at 256 nodes by `FC_TPOOL_NODE_CACHE_MAX`.

- Submit takes a node from the cache when one is free and
  allocates only when the cache is empty
  (`fc_tpool_take_node_locked`).
- A worker returns its node to the cache after the task finishes
  and the mutex is held again (`fc_tpool_recycle_node_locked`).
  The old retired list is gone. There is no deferred reaping on
  submit or wait any more.
- `fc_tpool_cancel_pending` recycles the dropped queue nodes into
  the cache instead of freeing them.
- Past the cap, a recycled node is freed instead of cached, so a
  submission burst cannot pin memory in the pool.
- Destroy frees the cached nodes in `fc_tpool_release_storage`,
  after the workers are joined, as it freed the retired list
  before.

Safety argument, by code reading. Every cache access happens
under the pool mutex, the same lock that already guarded the
queue and the old retired list. A node enters the cache only when
no task can still be executing from it. Workers copy fn and arg
into locals under the mutex before unlocking to run the task, and
the node is touched again only after the task returns and the
mutex is reacquired. Cancel touches queued nodes only, and queued
nodes are not running. Submit overwrites fn, arg, and next right
after taking a node, before queueing it, so stale fields from a
previous task never survive into a new queue entry. Queue order,
pending and queued counts, wakeup signals, and every return value
are unchanged. Node storage is internal to the pool, so reusing
it changes no observable output.

One visible side effect: the `fc_mem` allocation counters see
fewer node allocations and frees while the cache is warm, and
cached nodes stay live until the pool is destroyed or the cap
pushes a node out. That is the same kind of counter change wave
10 accepted for the stack descriptor array. It is a stats
difference, not an output difference.

The allocator files were read at the points wave 10 touched
(`fc_mem_realloc` same-size fast path, buffer append fast path,
arena header mask). No further identical-safe change was taken
there this wave.

### Verification (compile only)

Run locked with `flock /tmp/framecore-wave4.lock`. No benchmarks
ran and no test binary ran. Binaries built by the cmake step were
not executed.

- gcc and clang, `-std=c17 -O2 -Iinclude -Wall -Wextra -Wpedantic
  -Wshadow -Wformat=2 -Wconversion -Wsign-conversion -Werror`,
  TU compiles with the per-file SIMD flags passed for:
  `src/image/fc_image.c`, `fc_k_convert_scalar.c`,
  `fc_k_convert_sse2.c` (`-msse2`), `fc_k_convert_avx2.c`
  (`-mavx2`), `fc_k_convert_avx512.c` (`-mavx512f -mavx512bw`),
  `fc_k_convert_neon.c` (x86 fallback branch),
  `fc_k_convert_dispatch.c`, `fc_k_crc_avx2.c` (`-mavx2`),
  `fc_k_crc_sse2.c` (`-msse2`), `fc_k_crc_dispatch.c`,
  `fc_k_crc_scalar.c`, and `src/thread/fc_tpool.c`.
- A clang `--target=aarch64-linux-gnu` syntax check of the NEON
  file stopped in the host system headers (`bits/libc-header-start.h`
  not found) before reaching the kernel. This host has no AArch64
  sysroot. The x86 compiles cover the fallback branch, and the two
  new NEON entries are plain scalar calls in both branches, so
  the NEON branch adds no new intrinsic surface to check.
- `cmake --build build --target fc_simd_convert fc_simd_crc
  fc_thread_pool_pipeline`: all three targets built, including
  the framecore library with the new kernels and the pool cache.
  Nothing was run.

Treat every equivalence claim in this section as checked by
reading and compilation only. The next verification wave should
run `fc_simd_convert`, `fc_image`, `fc_simd_crc`, and
`fc_thread_pool_pipeline` before anyone trusts the new shuffle
indices, the CRC broadcast change, or the node cache under load.

## MP3/AAC (wave 11, unmeasured)

Subagent 17 of wave 11. Files touched: `src/audio/fc_mp3.c`,
`src/audio/fc_aac.c`, and this section. No benchmarks and no test
executions were run for this section, per the wave rules. Every
change below aims for bit-identical PCM. No float summation or
multiplication order changed anywhere in this section. There are no
tolerance-class changes here. The claims rest on reading code plus
compile-only checks, not on execution.

| Change | Equivalence | Measured |
| --- | --- | --- |
| MP3 requantize `pow(x, 4/3)` cached in an 8192 entry table at decoder init, same-pow fallback above the table | Bit-identical PCM | No |
| MP3 `x * cbrt(x)` rewrite considered and skipped | No change, would have been float tolerance | No |
| MP3 bit reader total bit count computed once per call in `fc_mp3_br_get` and `fc_mp3_br_peek` | Bit-identical PCM | No |
| MP3 IMDCT window and alias reduction audited, no change | No change | No |
| AAC per-band scale handled already, audited with no new band array, plus `pow(x, 4/3)` cached in an 8192 entry table and section pointer hoists in dequant | Bit-identical PCM | No |
| AAC TNS coefficient, offset, and row pointer hoists | Bit-identical PCM | No |
| AAC Huffman primary LUT widened from 9 bits (512 entries) to 10 bits (1024 entries) | Bit-identical PCM | No |

### MP3 requantize pow table

`fc_mp3_requantize` called `pow((double)abs(v), 4.0 / 3.0)` for every
nonzero spectral coefficient. The code uses double `pow`, not `powf`.
The decoder struct now holds `pow43[8192]`, filled once in
`fc_mp3_decoder_init` with `pow((double)i, 4.0 / 3.0)` for each index.
Requantize takes the table from its one caller and reads
`pow43[av]` for magnitudes below 8192. A cached entry is the exact
double the old call returned for that argument, since libm `pow` is
deterministic for a given input and the table stores its result.

Bound for the table size. In the big-values region each decoded pair
comes from a Huffman leaf value `e`, split as `x = e / 16` and
`y = e % 16`. Leaf values in the shipped trees run to at most 255, so
`x` and `y` start at most 15. `fc_mp3_decode_value` adds a linbits
field only when the value is 15, and the largest linbits among the
tables in use is 13, so that path reaches at most
`15 + (2^13 - 1) = 8206`. The count1 region produces only -1, 0, and
1. So reachable magnitudes above the table are only 8192 to 8206,
and those take the fallback.

Correctness does not rest on that bound. Magnitudes at or past 8192
call `pow` with the same converted double argument as before, through
an `int64_t` widening. For every value except `INT32_MIN` that is the
same double the old `(double)(v < 0 ? -v : v)` expression produced.
`INT32_MIN` cannot occur from the paths above, and negating it as
`int32_t` was undefined behaviour in the old form.

The `x * cbrt(x)` rewrite was skipped. `pow(x, 4/3)` and `x * cbrt(x)`
round differently in libm, by about 1 ulp, and there is no proof they
agree on every input. That change would move the class to float
tolerance. The table gets the same removal of per-coefficient libm
calls without that risk.

Cost note. The table adds 64 KiB to the heap allocated decoder struct
and 8192 `pow` calls to decoder init, which runs once per
`fc_mp3_decode` call. That trade is unmeasured.

### MP3 IMDCT, alias reduction, and bit reader audit

IMDCT and synthesis needed no change. The wave 10 pointer hoists are
already in place in `fc_mp3_imdct_granule` and `fc_mp3_synth_step`:
`xr_sb`, `xr_w`, `cos_long` and `cos_short` row pointers, the window
row pointer, `synth_d`, and `synth_n` row pointers. Accumulation
order is untouched there and stays untouched here.

`fc_mp3_alias_reduce` also needed no change under its audit-only
scope. The butterfly indexes the local `cs` and `ca` arrays by the
loop index and reads `xr[lo]` and `xr[hi]` directly. There is no
table pointer left to hoist. One observation for a later wave: the
eight `sqrt` calls that build `cs` and `ca` run on every call, before
the short non-mixed early return. Precomputing them would need a
signature change to pass decoder state in, so it stays out of this
audit-only item.

The bit reader change is small. `fc_mp3_br_get` and `fc_mp3_br_peek`
now compute `total_bits = len * 8` once per call instead of
recomputing it in the fast path test and again per bit in the slow
loop and peek loop. Nothing inside those calls writes `len`, so the
value is constant for the call and every bounds test keeps its old
result. The fast path itself was already one combined in-range test
with no per-bit bounds checks inside the byte chunk loop. The
stateless peek and drop helpers are unchanged, so the granule loop
rewriting `pos` directly still needs no cache invalidation.

### AAC dequant: per-band scale already cached, pow table added

One premise in the wave 11 brief did not match the code. The band
scale `pow(2.0, 0.25 * (sf - 100.0))` was not computed per
coefficient. `fc_aac_dequant` already computed it once per
group and band, before the coefficient loop for that band. The
intensity scale in `fc_aac_reconstruct_pair` and the PNS scale in
`fc_aac_pns_fill` are likewise computed once per band each. So no new
per-band gain array was needed, and no change was made to those
expressions.

The per-coefficient cost that does exist is the `4/3` power in the
first dequant loop, `pow(fabs((double)v), 4.0 / 3.0)` for each of the
1024 spectral values. That now reads `ctx->pow43[av]` for magnitudes
below 8192, with `pow43` filled in `fc_aac_ctx_init` by the same
`pow((double)i, 4.0 / 3.0)` calls. `copysign` then applies the sign
exactly as before, since the table value is the same non-negative
magnitude the old `pow` returned. Magnitudes at or past 8192 fall
back to the original `pow(fabs((double)v), 4.0 / 3.0)` expression.
Spectral values are stored as `int16_t`, so every magnitude up to
32768 is covered by either the table or the identical fallback.
Correctness does not depend on which magnitudes real streams reach.

The second dequant loop also hoists the section offset row pointer
and a per-group output row pointer. The scale multiply per
coefficient is the same `out[base + k] *= scale` operation at the
same indices, in the same order.

Cost note. The AAC table adds 64 KiB to the heap allocated decode
context and 8192 `pow` calls to context init, which runs once per
`fc_aac_decode` call. Unmeasured.

### AAC TNS pointer hoists

`fc_aac_apply_tns` now hoists three things that were re-indexed per
step or per sample.

- The coefficient pointer, compress flag, and coef_res flag for the
  current filter are loaded once before the step-up loop. The
  reflection helper still runs per stage in the same order with the
  same arguments.
- The scalefactor band offset array is taken into a local
  `swb_off` pointer once for the whole call.
- The synthesis loop works through `row = spec + p0`, so
  `row[m * inc]` and `row[m * inc - i * inc]` replace the old
  `spec[p]` and `spec[p - i * inc]` for `p = p0 + m * inc`. These are
  the same elements. The subtraction order over `i` is unchanged, so
  every output sample keeps its old rounding.

No change was made to the step-up conversion arithmetic, the scan
direction handling, or the limiter logic.

### AAC Huffman LUT widened to 10 bits

The wave 10 AAC primary tables used 9 bits and 512 entries, with the
width hardcoded in the builder, the peek helper, the decoder
signature, and the context arrays. This wave parameterizes the width
as `FC_AAC_HUFF_LUT_BITS` (10) and `FC_AAC_HUFF_LUT_SIZE` (1024) and
updates every one of those sites. The builder now fills codewords of
length at most 10, the peek helper reads 10 bits, and the context
holds 1024 entries per book plus the scalefactor table.

The equivalence argument is the wave 10 one with the width changed.
Entries come from the same codes and lengths the trie is built from,
so a hit returns the same symbol consuming the same number of bits.
The commit guard is unchanged in form: a hit is taken only when its
length fits in the real bits remaining in the frame, so zero padding
past the end can fill a 10 bit peek but cannot manufacture a short
codeword. Misses, longer codewords, invalid prefixes, and truncated
streams still fall through to the untouched trie walk with its old
error returns. The builder anomaly path is unchanged too: an overlap
or an over-wide code zeroes the table and disables the fast path for
that book. Sign bits and book 11 escape extensions are still read by
the unchanged tuple code after the symbol resolves.

What changes is coverage. Codewords of length exactly 10, which the
9 bit tables left to the trie walk, now hit the table. That includes
scalefactor codes of length 10 and the length 10 codes in several
spectral books. Entries stay 4 bytes with padding, so the tables
grow by about 24 KiB inside the heap allocated context. Unmeasured.

### Verification (compile only)

Run under `flock /tmp/framecore-wave11.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Werror -Iinclude`,
  TU compiles of `src/audio/fc_mp3.c` and `src/audio/fc_aac.c`:
  passed for both compilers.

No benchmarks and no test executions were done for this section. No
output comparison ran either. Treat the bit-identical claims above
as arguments checked by reading code, pending the next wave that
runs the audio tests.

## PNG/DEFLATE (wave 11, unmeasured)

Subagent 15 of wave 11. Files touched: `src/codec/fc_deflate.c`,
`src/codec/fc_png.c`, and this section. No benchmarks and no test
executions ran for this section. Decode changes are argued
bit-identical. The encode change alters bytes and stays in the valid
output changes class, because the result remains a valid zlib stream
that decodes to the same input. The hash insert skip threshold from
wave 10 (matches of length at least 32) is unchanged.

Wave 7 context from `docs/PERF_COMPARISON.md` still applies. PNG
decode was 93248 us against 32887 us for stb_image. PNG encode beat
spawn-adjusted FFmpeg on time and produced a 35% larger file (343724
bytes against 254750), because the encoder emitted fixed Huffman
blocks only. Wave 10 added the 9-bit primary LUTs, the memcpy window
copy and the encode filter choice.

### Inflate LUT width, and fixed tables built once (bit-identical output)

`fc_huff_build` takes a `lut_bits` argument now. The table holds
`1 << lut_bits` entries, indexed by the reversed peek exactly as in
wave 10, and an entry still packs `(code_len << 9) | (symbol + 1)`.
That packing holds for the new widths because a symbol index plus one
fits in 9 bits (at most 288 symbols) and a code length up to 11 fits
above it in the `uint16_t`. A code longer than `lut_bits` keeps entry
0 in its range, and `fc_huff_decode` still falls through to the
unchanged slow walk on a miss, on fewer than `lut_bits` real bits
buffered, and on an empty tree. A hit consumes the same code length
the walk would consume, so symbols and error returns are unchanged.
Only the set of symbols that take the fast path grows.

Widths by table. Dynamic litlen gets 11 bits, so codes of length 10
and 11 hit the table instead of the slow walk. Dynamic dist gets 10
bits, so length 10 dist codes hit. The code-length table stays at 9
bits, since its codes are at most 7 bits by construction (the header
fields are 3 bits each) and the 9-bit table already covers them. The
table arrays grow to a 2048 entry maximum, and a dynamic block now
builds a 2048 entry lit table and a 1024 entry dist table where wave
10 built two 512 entry tables. That build runs per dynamic block, as
before. A block with very few symbols may pay more in table builds
than it saves. That case is unmeasured and worth checking first in a
measured run.

The fixed tables changed shape instead of width. Their litlen
lengths are 7, 8 and 9 bits and their dist lengths are 5 bits, so the
wave 10 9-bit tables already covered every fixed code. Widening them
would add no hits. So `fc_fixed_lit` and `fc_fixed_dist` are now
process-wide statics built once through `call_once` from `<threads.h>`
and read by every fixed block after that. `call_once` publishes the
finished tables before any caller reads them, and the inflate path
only reads a table, so concurrent streams share them safely. This
removes two table builds per fixed block. Streams from our own
encoder emit a fixed block per 65535 input bytes, so an encode then
decode cycle pays the build once per process instead of once per
block.

### Overlapping match copy by pattern chunks (bit-identical output)

The memcpy path from wave 10 handles length at least 8 and distance
at least the length. The other wide case is now handled in chunks
too. When length is at least 8, distance is at least 8, and distance
is below the length, the byte loop defines each produced byte as the
byte `distance` positions earlier. The produced sequence is therefore
the `distance` byte pattern at the source, repeated. The new code
reserves capacity, takes the destination pointer, and copies the
pattern in chunks of at most `distance` bytes. After the first chunk
each source range ends at or before its destination starts, so
`memcpy` never overlaps, and every source byte was already final
before the chunk that reads it. The bytes match the recurrence by
induction on chunk position. Distance below 8 and length below 8
keep the byte loop, as before.

### PNG unfilter: Sub and Average unrolled, Paeth audited (bit-identical output)

`fc_png_paeth` already had the branchless-friendly shape from wave
10. It computes `pa`, `pb` and `pc` with conditional expressions and
selects with `(pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c)`, ties
going to `a` first and then `b`. That is the order the old early
return form used, and the compiler can emit conditional moves for
the selects. Rewriting it with explicit min and mask selects would
state the same choice with more arithmetic. No change was made there.

Sub now runs as one ascending pass with a four-statement unrolled
main loop and a scalar tail. The four statements run in ascending
order, so each byte reads the reconstructed byte `bpp_filter` back,
including a byte written by an earlier statement in the same group
when `bpp_filter` is 1 to 3. That is the same value the scalar pass
read. The old per-chain loop structure is gone.

Average splits on whether there is a row above, once per row. With
no row above the head predictor is 0 and the head bytes stay
unchanged, and the tail predictor is `a / 2`. With a row above, the
head and tail keep the old formulas, the previous row pointer is
`restrict` (the two rows are disjoint ranges), and the tail uses the
same four-statement unroll. The reads of `a` sit between the writes,
one per statement, for the same reason as Sub. Pre-reading all four
`a` values before the writes would be wrong when `bpp_filter` is
below 4, because later bytes in the group read earlier bytes after
reconstruction.

### Dynamic Huffman encode with a self-check (valid output changes)

The encoder can now emit dynamic Huffman blocks (BTYPE 10). Nothing
changes unless a dynamic block wins on exact bit cost and then
passes a verification step inside the encoder itself.

Building a candidate. `fc_cmp_build_dynamic` counts litlen and dist
frequencies from the block tokens (the end-of-block symbol counts
once). It builds code lengths with a plain Huffman tree over the
nonzero frequencies, picking the shallow node on frequency ties to
keep depths down. There is no package-merge step. If a litlen or dist
depth exceeds 15 bits, or the Kraft sum over the computed lengths is
not exactly 1, the candidate is dropped and the block encodes as
before. The concatenated litlen and dist lengths, trimmed after the
last nonzero entry, are run-length coded with symbols 16, 17 and 18
for repeats of the previous length and of zero lengths. A second
Huffman tree over those code-length symbols gives lengths of at most
7 bits, or the candidate is dropped again. Dist and code-length
trees with at most one real symbol get a dummy partner frequency, so
they emit a complete two-code 1-bit tree instead of a lone 1-bit
code. The litlen tree always has at least two real symbols, the
tokens plus the end-of-block symbol. Canonical codes come from the
existing `fc_cmp_build_codes`, and the exact bit cost covers the
3-bit header, the three count fields, the code-length table, the RLE
tokens, the payload and the end-of-block symbol.

Choosing and verifying. A dynamic block is used only when its exact
bit cost is strictly below both the fixed cost and the stored cost
for the same tokens. Ties keep the old fixed or stored choice. When
a dynamic block wins on cost, `fc_cmp_dynamic_verified` emits it into
a temporary buffer as a standalone final block, inflates the temporary
with `fc_deflate_decompress`, and compares the output with the block
input byte for byte. Any failure in building, emitting, inflating or
comparing, including an allocation failure, drops back to the fixed
or stored choice. The temporary uses BFINAL 1. The emitted bit
sequence after that first bit does not depend on BFINAL, so a pass
also covers the same block embedded as a non-final block in the real
stream. The cost of this safety is real. A block that passes the
cost test emits its dynamic form twice, once into the temporary and
once into the caller stream, plus one inflate of the block. A block
that fails the cost test pays only the candidate build. Bytes change
on blocks where dynamic wins, since dynamic blocks are new output.
Decoded bytes do not change, by the comparison inside the encoder
and, for blocks that fall back, by the old fixed and stored paths.

The self-check uses our own inflater, so it cannot catch a stream
shape that our inflater accepts and another inflater rejects. The
builder guards against the known cases. Litlen, dist and code-length
trees are complete when built by the Huffman step, dist trees never
emit a single-symbol table, HLIT stays at or below 286 symbols and
HDIST at or below 30 dist symbols, and symbol 16 never opens the
RLE sequence because a nonzero run starts with a literal length.
Treat those as construction arguments, not as checks that ran.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`,
  TU compiles of `src/codec/fc_deflate.c` and `src/codec/fc_png.c`:
  passed for both compilers.
- `cmake --build build --target fc_png_deflate -j2`: passed. It built
  `libframecore.a` and the `fc_png_deflate` executable from the
  current sources (object timestamps checked against the source
  files). The binary was not run.

No benchmarks and no test executions were done for this section. No
output comparison ran either.

### What a first measured run should check

Run the existing PNG and DEFLATE tests before trusting any of this.
Then check dynamic blocks whose litlen codes reach 10, 11 and 12+
bits, dist codes of length 10 and longer, blocks with no matches and
blocks with one dist symbol (the dummy partner cases), a code-length
table with one real symbol, truncated tails with fewer than 11 bits
left mid-symbol, overlapping matches with distance at least 8 and
length above distance (distances 8, 9 and a large non-multiple of 8
worth sampling), tiny dynamic blocks where the 2048 entry build may
cost more than it saves, and every PNG filter on first and later
rows with bpp_filter values 1, 2, 3, 4, 6 and 8, row lengths not a
multiple of 4, and rows shorter than one pixel. For encode, roundtrip
through an independent inflater such as Python zlib, not only ours,
and report sizes against the old fixed-only encoder on the gradient
and noisy fixtures from `docs/PERF_COMPARISON.md`. The self-check
proves our inflater accepts the dynamic blocks it emits. Only an
independent inflater proves other decoders do.

## JPEG (wave 11, unmeasured)

Subagent 14 of wave 11. Files touched: `src/codec/fc_jpeg.c` and
this section. Context is unchanged from the wave 10 JPEG section:
decode at 180104 us/op against stb_image at 23896 on the 1024x1024
4:4:4 fixture, encode faster than FFmpeg but with larger files.
No benchmarks and no test executions were run for this wave, so
every effect below is unmeasured and every equivalence claim is an
argument checked by reading code, pending the next verification
wave. All items taken are bit-identical by construction. No
tolerance-class change was taken.

### Clip helper without `floor()` (decode IDCT, decode conversion, encode conversion)

`clamp_round_255` called `floor(v + 0.5)` on every sample: every
IDCT output sample, every decode-side YCbCr-to-RGB channel, and
every encode-side RGB-to-YCbCr channel. It now tests the same
`v + 0.5` double directly: below 1.0 the old floor was at most 0
and clamped to 0, at or above 255.0 it was at least 255 and clamped
to 255, and between them truncation of a positive double equals
its floor, so the returned byte is the same. Testing the rounded
sum instead of `v` keeps the boundary exact when `v + 0.5` rounds
up to exactly 1.0 or 255.0. Positive and negative infinity take
the same clamp branches as before. NaN falls through to the cast
exactly as it fell through the old comparisons; NaN is unreachable
for the bounded inputs at the three call sites (IDCT samples from
bounded coefficients times 16-bit-max quantizers, byte-derived
conversion values).

### Huffman lookup widened to 10 bits, arithmetic slow walk

The wave 10 primary lookup was 9 bits (512 entries). It is now 10
bits (1024 entries, `FC_JPEG_HUFF_LUT_BITS` 10), built at SOS by
the same canonical fill: a code of length at most 10 fills every
index whose top bits equal it, the peek takes an entry only when
its length fits in the real loaded bits, and a miss consumes
nothing. Only the constant and its comments changed; the hit
condition, the overlap checks, and the fallback walk are the wave
10 ones. The build now also covers the one length-10 chroma DC
symbol and the length-10 AC symbols that previously took the miss
path. Cost is a 1024-entry zeroing and fill per table per SOS,
shared tables rebuilt per component as before.

The miss path changed more. The old walk rescanned all symbols
(and tested their lengths) for every bit of a long code. The SOS
build now also records, per code length, the first symbol index,
the first code, and the count, verifying as it goes that codes of
one length are consecutive and their symbols contiguous. The walk
then resolves a length arithmetically: a match exists exactly
when the accumulated code falls in `[first, first + count)`, at
index `first_idx + (code - first)`. That is the index the old scan
reached, because canonical assignment increments the code per
symbol within a length in symbol order, which is what the build
verifies before trusting it. If verification fails for any order
the DHT parser cannot currently produce, `range_valid` clears and
the original scan runs verbatim, including its error returns. A
DHT redefinition clears both validity flags, as lut_valid already
was. No-hit lengths fall through to the next bit exactly as
before, so truncation and invalid-format results are unchanged.

### Restart handling: countdown, masked ring index

The per-MCU restart test kept a 64-bit multiply (the MCU index)
and a modulo by `restart_interval` for every MCU when an interval
was set. A counter of MCUs since the scan start or last marker
replaces both. It equals the interval exactly at the positive
multiples of the interval (at MCU k from 1 it holds
`((k-1) mod interval) + 1`, so it reaches the interval precisely
when k is a positive multiple), resets there, and increments once
per MCU after the check. Mid-row boundaries, the reset of DC
predictions, and the `br_expect_restart` call itself are
unchanged, and the counter never exceeds the interval (at most
65535 from DRI). With no interval the counter stays at zero and
no test runs, as the old short-circuit behaved.

The load-end ring used `% 16` on the write side (every loaded
byte) and on the restart rewind. Both are now `& 15`, the same
slot for every non-negative load sequence and target, since the
history size is a power of two. The ring itself stays: mapping a
logical byte offset back to a file offset is not arithmetic under
0xFF00 stuffing and 0xFF padding runs, so the recorded load ends
are still needed, and at most 8 whole unconsumed bytes sit in the
accumulator at a restart, well inside the 16-entry ring.

### Decode upsampling and conversion coordinates

The output loop recomputed per component and per axis a 64-bit
division `cx = x*h_i/hmax`, `cy = y*v_i/vmax` for every pixel. It
now splits three ways, chosen once per image. One component has
`hmax`/`vmax` equal to its own factors, and a frame where every
component samples at `hmax`/`vmax` (the 4:4:4 fixture) has
`cx == x` and `cy == y` for all components; both cases walk plane
rows and the output row by pointer bump, with
`plane + y*plane_stride` computed once per row. The remaining
case keeps the old `cy` expression once per row and advances
`cx` incrementally: with `h_i <= hmax`, `floor(x*h_i/hmax)` with
remainder kept in `[0, hmax)` crosses its threshold at most once
per step, landing on the same value the division gave. Sample
loads, the `yy`/`cb`/`cr` derivations, the three conversion
expressions in their original operand order, and the per-row
output addressing are unchanged in all three paths.

### Encode plane fill and FDCT gather

The RGB-to-YCbCr plane fill clamped `sx` and multiplied out
`idx = y*pw + x` per pixel. It now splits at the true boundaries.
`pw >= width` by construction, so the main span is the old
`sx == x` iterations walked by source and destination pointer
bumps (source by 3 for colour), and the tail span is the old
`sx == width - 1` iterations with the source pixel fixed; the
tail's three converted bytes are computed once and stored
repeatedly, the same values per pixel. Rows past the last source
row clamped to the last row before, so they now `memcpy` the
previous plane row instead of reconverting it. The three
conversion expressions keep their exact shapes and order, the
gray span copies the same bytes, and the padded planes hold the
same values the FDCT phase read before.

`jpeg_fdct_range` gathered each block with a per-sample
`(by+yy)*pw + (bx+xx)` index. It now hoists the plane pointer and
one row pointer per gathered row, reading the same bytes into
`in[]` in the same order with the same float conversion. The
FDCT kernel call, `quantize_fdct` (division kept, as wave 10
decided), and the zigzag copy are unchanged.

### Skipped

- Scalar integer (AAN-style) IDCT. There is no scalar IDCT copy in
  `fc_jpeg.c` to optimize: decode dispatches `fc_k_idct8x8` and
  encode dispatches `fc_k_fdct8x8`, so the scalar fallback lives
  in the SIMD files, outside this section's files, and switching
  its rounding is tolerance-class against the current float
  kernel results. Skipped under the identical-output rule.
- Two-level or 16-bit Huffman lookup for long codes. A 65536-entry
  table per table does not fit the stack-resident table layout,
  and the arithmetic slow walk above now resolves long codes in
  one range test per bit without changing any symbol.
- Removing the load-end ring. The restart rewind needs the file
  offset of a logical byte boundary, which stuffing makes
  non-arithmetic; only the index arithmetic was cheapened.

### Verification (compile only)

Run under `flock /tmp/framecore-wave4.lock`:

- gcc and clang, `-std=c17 -O2 -Wall -Wextra -Wpedantic -Wshadow
  -Wformat=2 -Wconversion -Wsign-conversion -Werror -Iinclude`,
  TU compiles of `src/codec/fc_jpeg.c`: passed for both compilers.
- CMake Release configure in `/tmp/fc-w11-jpeg14` with
  `FC_WERROR=ON`, tests, tools, and benchmarks off. The generated
  `fc_jpeg.c.o` object rule for the `framecore` target rebuilt on
  its own passed clean, exit 0. A full `framecore` target attempt
  in the same build stopped on the pre-existing
  `src/video/fc_h264.c` maybe-uninitialized error under WERROR,
  not on this file (its object had already built clean in that
  attempt). Nothing was run.

No benchmarks and no test executions were done for this section.
The `fc_jpeg` test target named in the wave 10 summary is the one
the next verification wave should run first, with restart-marker
streams and long-code Huffman tables in the corpus, since the
countdown and the arithmetic walk are the two items whose
correctness rests most on the induction arguments above.
