# 32-bit build validation (wave 8)

Scope. Whether the wave 8 overflow fixes hold up when `size_t` is 32 bits.
Findings in play: SECURITY_FIX_TODO #1, #2, #12, #15, #22, the wave 5 parent
fixes H1 (H.264 plane allocations), H2 (H.264 crop), H4 (list growth), and the
container sample cap. The tree was moving during this audit. Agent 1 landed
the fc_h264_p.c crop and slice-boundary fixes partway through, so early reads
in this session show the pre-fix code. Line numbers below are the tree at
audit end.

Verdict in brief. A real 32-bit build ran and all six requested targets
passed. No 32-bit-specific failure turned up. The static audit found one
remaining 32-bit-only wrap shape, the bit reader length test, and it needs an
input over 512 MiB. Everything else either goes through the checked size
helpers or carries a guard that makes the wrap unreachable at either width.

## Toolchain verdict

Multilib on the host: no. Ubuntu 22.04, gcc 11.4.0, x86_64 kernel. The probe
`gcc -m32` on a hello file failed with missing `Scrt1.o`, `crti.o`, and
`libgcc`, and `/usr/include/gnu/stubs-32.h` does not exist.

An extracted sysroot worked instead. Packages came from `apt-get download`
(not installed) into `/tmp/multi32dl`, then `dpkg-deb -x` into
`/tmp/multi32root`: `libc6-dev-i386`, `libc6-i386`, `lib32gcc-11-dev`,
`gcc-11-multilib`, `lib32gcc-s1`, `lib32stdc++-11-dev`, `libstdc++-11-dev`,
`lib32stdc++6`. Two additions on top of the plain extraction:

- A symlink farm (`cp -as` of host `/usr/include`, the gcc internal include
  dir, and `/usr/include/c++`) fills the gaps the 32-bit debs leave, since
  most headers are arch-independent.
- `usr/include/i386-linux-gnu -> x86_64-linux-gnu`, because `-m32` looks for
  `asm/errno.h` under the i386 multiarch dir and the deb does not ship it.
  Without this the build dies in `bits/errno.h`.

`gcc --sysroot` alone does not relocate the libgcc and libstdc++ search, so
the working flag set adds `-B` and `-L` for the sysroot 32-bit dirs, plus a
dynamic linker override because the host has no 32-bit loader in the default
path:

```
-m32 --sysroot=/tmp/multi32root
-B/tmp/multi32root/usr/lib/gcc/x86_64-linux-gnu/11/32
-B/tmp/multi32root/usr/lib32 -B/tmp/multi32root/lib32
-L/tmp/multi32root/usr/lib32 -L/tmp/multi32root/lib32
-Wl,-rpath,/tmp/multi32root/lib32:/tmp/multi32root/usr/lib32
-Wl,--dynamic-linker,/tmp/multi32root/lib32/ld-linux.so.2
```

C++ also needs `-I/tmp/multi32root/usr/include/c++/11` and
`-I/tmp/multi32root/usr/include/x86_64-linux-gnu/c++/11`, because g++ does
not sysroot its C++ include dirs. Hello-world C and C++ programs compiled,
linked, and ran under this setup before the real build.

## Build and test results

Build ran locked (`flock /tmp/framecore-wave4.lock -c ...`), `-j2`, in
`/tmp/fc-w8-32`, Debug, with the flags above in `CMAKE_C_FLAGS`,
`CMAKE_CXX_FLAGS`, and the linker flag variables. Configure and build both
completed with exit 0 and zero warnings in the build log. All six binaries
are ELF32 Intel 80386 (`readelf` Class ELF32, Machine Intel 80386). Each
binary ran directly and exited 0.

| Target | Result | Output evidence |
| --- | --- | --- |
| fc_h264 | PASS | `PASS test_h264`. The `-6` lines (CABAC 8x8, P-slice) are the test's expected unsupported paths. bit_depth overflow probe `-4`, fps wrap probe `0` with fps 0/0 |
| fc_h264_p | PASS | `PASS test_h264_p`. Wave 8 probes: bad second slice past end `-4`, duplicate `-4`, crop 2^30+2^30 `-4`, crop 2^31 `-4`, poisoned SPS `-1` at parse and in state decode |
| fc_mp4 | PASS | `ALL PASS (0 failures)`, includes leak checks at baseline |
| fc_mkv | PASS | `PASS (84 checks)` |
| fc_memory | PASS | `166 checks, 0 failures`, pool stats back at baseline |
| fc_png_deflate | PASS | `PASS: all checks passed`, includes the PNG bomb reject and leak baseline |

No 32-bit-specific failure. One caveat on the artifacts: the interpreter is
baked to `/tmp/multi32root/lib32/ld-linux.so.2` and the rpath points into the
sysroot. These binaries only run on this machine as-is. That is a test rig
detail, not a code finding.

## Static 32-bit audit

Patterns swept with grep over `src/video/fc_h264.c`, `fc_h264_p.c`,
`fc_mp4.c`, `fc_avi.c`, `fc_h265.c`, plus `fc_video.c`, `fc_filter.c`, and
`fc_d3d11va.c`, then read in context. "Safe by argument" names the guard that
bounds the value.

| Site | Computation | 32-bit verdict |
| --- | --- | --- |
| `fc_h264.c:899` to `:908` crop | Operands rejected above `mb*8` before `cl * 2u` in uint32. mb counts are capped below 16384 at `:843`, `:852`, so the bound is 131072 and the product is at most 262144 | Safe. Wave 5 H2 is closed in this file |
| `fc_h264.c:912` to `:921` crop sums | `(uint64)crop_left + crop_right`, reject at or past coded size, subtract in uint32 after the test | Safe |
| `fc_h264_p.c:741` to `:749` crop | Same operand guard, landed during this audit. The u32 operands then land in int fields, safe because the guard caps them at 131072. This replaces the pre-fix `(int)cl` casts plus signed `(sum)*2` at old `:735` to `:743`, which was signed-overflow UB on both widths | Safe now. Test probes confirm (2^30+2^30 and 2^31 rejected) |
| `fc_h264_p.c:754` to `:771`, `:4281` SPS dims | uint64 crop sums, then `fc_image_validate_dimensions` at parse (16384 per dim, 64M pixels, `fc_image.h:9`). Poisoned SPS test gets `-1` before the SPS is stored | Safe. This is the #12 fix |
| `fc_h264.c:4529` to `:4534` first_mb (I path) | Each slice header's first_mb checked against `(uint32)mb_w * (uint32)mb_h`, at most 2^28, before the slice is stored. `end_mb` at `:4640` reuses those stored values | Safe |
| `fc_h264_p.c:4285` to `:4300` first_mb (P path) | `total_mb64` in uint64. Every peeked first_mb must be strictly increasing and below total, first must be 0. `end_mb` at `:4390` then casts total to uint32, safe because total is at most 2^28 from the mb caps | Safe now. This is the #1 fix. Pre-fix, `end_mb` took `peeks[si+1].first_mb` unchecked, and `p_skip_full` at `:3785` and `p_decode_mb_full` at `:3364` write `mb_slice[addr]` with no entry bounds check |
| `fc_h264.c:4590` to `:4612` H1 plane allocs | Every count through `fc_checked_mul_size`, including `y_count`, nnz counts, `mb_count`. The pre-checked factors like `(size_t)mb_w * 4u` are at most 65536, computed before the checked call without wrapping | Safe. Overflow on 32-bit returns `FC_ERR_OVERFLOW` before any allocation |
| `fc_h264.c:4577` coded size cap | `coded_px > 4*cropped + 4M` rejected in uint64. Cropped pixels are at most 64M after validation at `:926`, so y_count stays near 260M and fits a 32-bit size_t. Checked mul is the backstop | Safe |
| `fc_h264.c:4642` to `:4649` memsets | Plain products recomputed, e.g. `(size_t)ctx.coded_w * ctx.coded_h` and `(size_t)mb_w * 4u * mb_h * 4u` | Safe by argument. They equal the checked counts whenever the checked calls pass, and passing on 32-bit means the product fits size_t. Fragile ordering only. fc_h264_p.c does this better at `:4321` to `:4324`, reusing count variables |
| `fc_h264_p.c:4302` to `:4315` plane allocs | y, chroma, `mb_count`, `mode4_count` all checked before calloc, NULLs checked after | Safe. The earlier plain `(size_t)mb_w * dec.mb_h` form in this file is gone |
| `fc_h264.c:4742`, `fc_h264_p.c:4444` final copy | `sy = crop_top + y`, `sx = crop_left + x` in uint32, indexes `(size_t)sy * coded_w + sx`. By construction sy stays below coded_h because height equals coded minus crop_y | Safe for admitted streams on both widths |
| `fc_h264.c:2890`, `:3156`, grid indexes | `mb_w * 2u` in uint32 caps at 32768. Index products promote to size_t and stay near 2^30 at the extreme mb counts | Safe by the 16384 mb cap |
| `fc_h264.c:76`, `fc_h264_p.c:76`, `fc_vp9.c:30` bit readers | `br->len * 8u` in size_t, tested against bitpos | Wraps uncaught on 32-bit only. A NAL or frame payload past 512 MiB wraps the bit length and reads run past the buffer. Needs a payload that large resident in a sub-4GiB address space, so practicality is low. Same shape in the trailing-zeros helpers at `fc_h264.c:172`, `fc_h264_p.c:195` |
| `fc_h264.c:94` ue decode | Leading zeros capped at 31 at `:114`. Value `(1u<<leading)-1+suffix` tops out at 2^32-2 in uint32, no wrap. se capped at 2e9 at `:142` | Safe |
| `fc_h264.c:1048` timing den (#22) | `2u * num_units` now computed as uint64 `den64`, narrowed only when at most 0xffffffff, else fps stays 0/0 | Safe. The old uint32 `2u * num_units` wrap is gone |
| List growth, `fc_h264.c:4541`, `fc_video.c:91` | Checked doubling plus checked byte counts, `FC_ERR_OVERFLOW` on failure | Safe |
| `fc_h264_p.c` peek list growth | `cap * 2u` plain at the doubling, checked byte count right after | Safe by argument. Cap entries each need a slice NAL in the input, so doubling wraps only past a SIZE_MAX-scale input that cannot be allocated |
| `fc_mp4.c:95`, `:920`, `:1207` chunk offsets | Stored as `uint64_t`. stco widens u32 to u64, co64 reads u64. Use site keeps offset in uint64, bounds test at `:1227` compares in uint64 against `(uint64_t)len`, advance checked at `:1264` | Safe on 32-bit. No narrowing to size_t before the bounds test. `(size_t)box_size` at `:266` is guarded by box_size at most remaining |
| MP4 table offsets, e.g. `:738` `(size_t)i * 8u` | Counts validated against payload bytes through the checked `mp4_alloc_array` at `:704` first | Safe by argument |
| Container sample cap, `fc_video.c:75` to `:99` | 1M global sample ceiling summed in uint32 (per-stream counts cannot pass the ceiling by construction), then checked doubling and checked bytes | Safe. About 40 MB of table worst case, fits 32-bit |
| `fc_avi.c:699` to `:710` RIFF end | `riff_end64 = 8 + riff_size` in uint64, tested against `(uint64_t)len` before the `(size_t)` cast | Safe. The cast is lossless on both widths |
| `fc_avi.c` chunk walks, `:313`, `:350`, `:633`, `:727` | `(size_t)csize` for a uint32 file field, exact fit in a 32-bit size_t, tested against remaining bytes | Safe |
| `fc_avi.c` writer sizes (#22) | `(uint32_t)jpg.len` at `:1080`, `(uint32_t) riff_size` at `:1139`, movi, hdrl, strl, idx sizes all sit behind `> UINT32_MAX` rejects (`:1062`, `:1074`, `:1112`, `:1123`, `:1135`, `:1146`, `:1157`) | Safe, caught. The >4GB truncation is fixed in this tree. Caveat: `ftell` returns long, 32 bits on 32-bit Linux, so writes past about 2 GiB fail with `FC_ERR_IO` at `:1068` long before the 4 GiB fields matter |
| `fc_filter.c:52` image_valid (#15) | Was a plain size_t multiply of stride by height-1. Now `fc_checked_mul_size` plus `fc_checked_add_size` | Safe on 32-bit |
| `fc_h265.c:334` `i + 4` | i is a ue result in uint32. `i + 4` wraps for i near UINT32_MAX, and the wrapped value can pass the `> 16` test at `:335` | Wraps uncaught, both widths (defined unsigned wrap). Memory impact is nil because the value is only a later bit-read width and the bit reader bounds every read. Picture semantics only |
| `fc_h265.c:675` `i + 4` | i is size_t inside `i + 3 < len`, so `i + 4` is at most len | Safe by the loop guard |
| `fc_d3d11va.c` DXVA fields | Windows-only file. It compiles to a stub on Linux, so this build never exercised it. Widths in `DXVA_PicParams_H264` are fixed by the API, and the file already carries explicit `(size_t)0xffffffffu / sizeof` guards at `:391`, `:1208`. Its private bit reader at `:133` has the same `len * 8u` shape as the H.264 readers | Not applicable on Linux. On Windows the fields take API widths and buffer sizes come from the structs, so no size_t narrowing of sizes was found. Untested here |

## Residual 32-bit risks, ranked

1. Bit reader `len * 8u` wraps for payloads over 512 MiB on 32-bit
   (`fc_h264.c:76`, `fc_h264_p.c:76`, `fc_vp9.c:30`, plus the DXVA copy).
   This is the one uncaught wrap that is specific to a 32-bit size_t. A
   checked multiply, or a `len > SIZE_MAX/8` reject at reader setup, closes
   it. Low practicality today because the payload still has to fit in memory.
2. `p_skip_full` and `p_decode_mb_full` in fc_h264_p.c trust their callers.
   Neither checks `mb_y < mb_h` at entry before writing `mb_slice[addr]`.
   Safe today through the total_mb64 peek validation, but a future caller
   that skips that validation reopens finding #1.
3. The fc_h264.c plane memsets at `:4642` recompute plain products instead
   of reusing the checked counts. Correct today because the checked calls
   ran first. Anyone removing a check reintroduces the H1 shape silently.
4. The AVI writer on 32-bit Linux stops near 2 GiB because it uses `ftell`
   and long offsets. It fails clean with `FC_ERR_IO`, never truncates.
   Worth knowing, not a corruption risk.
5. Peek list doubling in fc_h264_p.c is plain `cap * 2u` with only the byte
   count checked. The input-size argument holds, but a checked doubling
   would match the rest of the tree.
6. `fc_h265.c:334` `i + 4` wraps in uint32 for huge ue values. Semantic
   only, memory-safe through the bit reader bounds.
7. Windows paths (DXVA, D3D11VA, D3D12) did not compile into this Linux
   build beyond stubs. A Windows 32-bit run is still untested territory.

## Finding cross-check

- #1 P-frame slice boundary: fixed in tree (`fc_h264_p.c:4285` to `:4300`),
  verified by the past-end and duplicate probes in fc_h264_p at 32-bit.
- #2 P-frame crop: fixed in tree (`fc_h264_p.c:741` guard plus uint64 sums),
  verified by the crop probes at 32-bit.
- #12 SPS poisoning: fixed in tree (`fc_h264_p.c:768`,
  `fc_image_validate_dimensions`), verified by the poisoned SPS probes.
- #15 image_valid multiply: fixed in tree (`fc_filter.c:52`).
- #22 minor wraparounds: timing den and AVI writer sizes fixed in tree,
  fc_h264 test probes pass at 32-bit. Remaining items are h265 `i + 4`
  (semantic) and the bit-depth path, which the fc_h264 bit_depth probe
  prints as `-4` as expected.
- H1 plane allocs: fixed in both H.264 files, checked counts verified by
  reading plus the 32-bit build linking and running.
- H2 crop: closed in fc_h264.c, and now mirrored in fc_h264_p.c.
- H4 list growth: checked doubling in place in fc_h264.c and fc_video.c.
- Container sample cap: present and checked at `fc_video.c:81` to `:99`.

No code was changed for this validation. Build artifacts and the sysroot
live under `/tmp` (`/tmp/fc-w8-32`, `/tmp/multi32root`, logs in
`/tmp/fc-w8-32-*.log`). No benchmarks ran.
