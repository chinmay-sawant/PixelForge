# GPU (Vulkan) benchmark — lavapipe run, 2026-12-28

> **Caveat, read first:** every number below was measured on **lavapipe**
> (Mesa 23.2.1 `llvmpipe (LLVM 15.0.7, 256 bits)`), a CPU-backed
> *software* Vulkan ICD running on the same CPU as the CPU baseline.
> These numbers measure dispatch, format-conversion, per-call setup and
> transfer **plumbing overhead on software Vulkan only. They are not
> GPU performance**, they are expected to be at or above CPU time, and
> they must not be quoted as real-GPU speedups or slowdowns of any
> kind. The harness repeats this caveat on every output line and in
> its header (`caveat=lavapipe-plumbing-only-not-real-gpu`).

Harness: `benchmarks/bench_gpu.c` (public `fc_accel_*` API only; see
its file header for methodology). Background:
`docs/GPU_VULKAN_KERNELS.md` (kernel support matrix, per-call
instance/device setup), `docs/BENCHMARKING.md` (protocol conventions:
deterministic inputs, FNV-1a64, environment header lines).

## Environment

| | |
| --- | --- |
| Date (run) | 2026-12-28 02:17 +05:30 |
| Host | `Chinmay`, Linux 6.6.87.2-microsoft-standard-WSL2 x86_64 |
| CPU | 13th Gen Intel(R) Core(TM) i7-13700HX (from `/proc/cpuinfo`) |
| RAM | 7985296 kB (`/proc/meminfo` MemTotal) |
| Compiler | gcc 11.4.0 (`__VERSION__` as printed by the harness) |
| Build | CMake Release, `-DFC_ENABLE_GPU=ON`, sanitizers off, into `/tmp/fc-w4-g2b` |
| Git | `unknown (no -DFC_GIT_HASH)` (harness compile-time macro unset) |
| Vulkan device | `llvmpipe (LLVM 15.0.7, 256 bits)`, `available=1 supports_compute=0` |
| ICD selector | `VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json` |

Notes on the environment:

- `supports_compute=0` in enumeration does **not** mean the Vulkan
  path is unused: `fc_accel.c` deliberately tries compute backends
  that are merely available, and treats `FC_ERR_UNSUPPORTED` as CPU
  fallback. The authoritative signal is `backend_used` printed per op.
- The harness accepts one argument, iterations (default 5). This run
  used **2** timed iterations (plus 1 untimed warmup/probe per
  backend per op) to keep the serialized lavapipe runtime at 1080p
  modest. With 2 samples the reported median is the mean of the two.
- Single invocation, no repeats, while other work ran on the same
  host: treat values as order-of-magnitude plumbing overhead, not
  precise timings. Raw output sha256:
  `3c769e181426b920f92749530495240954f6f1302c82c93b07f7c2912586dc1a`
  (`/tmp/bench_gpu_out.txt`, 22 lines including headers).

## Results

Inputs are a deterministic RGBA32 gradient (red channel additionally
carries a non-linear `((x*y)>>4)&0xFF` term so bilinear and bicubic
outputs differ). `us/op` is the median per-iteration time of the
`fc_accel_*` call only. `maxdiff` is the max absolute per-channel
difference vs a CPU-reference run of the same op (tolerance class per
`fc_accel.h` is ±2; observed 0 wherever Vulkan executed). FNV is
FNV-1a64 of one output; CPU and Vulkan FNVs are identical on every
row where Vulkan executed.

| op | requested | us/op | backend_used | maxdiff | fnv |
| --- | --- | --- | --- | --- | --- |
| resize_bilinear_512x512_to_128x128 | cpu | 6074.123 | cpu | 0 | 8133307559171331079 |
| resize_bilinear_512x512_to_128x128 | vulkan | 219146.607 | vulkan | 0 | 8133307559171331079 |
| resize_bicubic_512x512_to_128x128 | cpu | 8192.913 | cpu | 0 | 2894427916829142755 |
| resize_bicubic_512x512_to_128x128 | vulkan | — (no-vulkan-execution) | cpu | n/a | 2894427916829142755 * |
| resize_bilinear_512x512_to_1024x1024 | cpu | 29585.938 | cpu | 0 | 6433570804606107181 |
| resize_bilinear_512x512_to_1024x1024 | vulkan | 410047.458 | vulkan | 0 | 6433570804606107181 |
| resize_bicubic_512x512_to_1024x1024 | cpu | 41576.567 | cpu | 0 | 9340593217557687313 |
| resize_bicubic_512x512_to_1024x1024 | vulkan | — (no-vulkan-execution) | cpu | n/a | 9340593217557687313 * |
| resize_bilinear_1920x1080_to_640x360 | cpu | 34509.592 | cpu | 0 | 4058766340534225681 |
| resize_bilinear_1920x1080_to_640x360 | vulkan | 238781.169 | vulkan | 0 | 4058766340534225681 |
| resize_bicubic_1920x1080_to_640x360 | cpu | 62930.164 | cpu | 0 | 12199302899360020313 |
| resize_bicubic_1920x1080_to_640x360 | vulkan | — (no-vulkan-execution) | cpu | n/a | 12199302899360020313 * |
| box_blur_r2_512x512 | cpu | 55659.808 | cpu | 0 | 17614688902110543982 |
| box_blur_r2_512x512 | vulkan | 71552.408 | vulkan | 0 | 17614688902110543982 |
| box_blur_r2_1920x1080 | cpu | 94664.606 | cpu | 0 | 16271197588140315480 |
| box_blur_r2_1920x1080 | vulkan | 151959.333 | vulkan | 0 | 16271197588140315480 |

\* Bicubic rows marked `no-vulkan-execution`: the probe run's
`backend_used` was `cpu`, so the harness skipped Vulkan timing
entirely and reported no number. The FNV shown is the CPU-fallback
probe output (reference only), not a Vulkan result. Per
`docs/GPU_VULKAN_KERNELS.md` only bilinear resize has a Vulkan
kernel; bicubic (and blur radius > 8, not exercised here) fall back
to CPU by design. Box blur preserves size, so the 1920x1080 case is
a blur on the full frame; the 1920x1080 → 640x360 resize pair is
listed separately above.

Reading of the lavapipe numbers (plumbing only, not GPU performance):

- Vulkan-executed rows are slower than CPU on every op (roughly
  1.3×–36× this run), dominated by the per-call instance/device/
  buffer/pipeline setup described in `docs/GPU_VULKAN_KERNELS.md`
  (lavapipe also re-JITs the SPIR-V on each pipeline creation) plus
  host↔device buffer copies. Fixed setup cost makes the smallest
  resize (512→128) the worst ratio.
- Correctness signal is independent of timing: `backend_used=vulkan`
  with **maxdiff 0** and identical FNV vs CPU on all executed Vulkan
  rows (bilinear ×3 sizes, box blur r2 ×2 sizes).

## How to rerun (including on a real GPU)

Build with GPU support, compile the harness manually against the
static library (no CMake target exists for it yet), and run:

```sh
cmake -S . -B /tmp/fc-w4-g2b \
  -DCMAKE_BUILD_TYPE=Release -DFC_ENABLE_GPU=ON \
  -DFC_BUILD_TESTS=OFF -DFC_BUILD_TOOLS=OFF -DFC_BUILD_BENCHMARKS=OFF
cmake --build /tmp/fc-w4-g2b -j2
gcc -O2 -Wall -Wextra benchmarks/bench_gpu.c -Iinclude \
  /tmp/fc-w4-g2b/libframecore.a -lm -lpthread -ldl -o /tmp/bench_gpu

# This run (lavapipe, software Vulkan — NOT a real GPU):
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json /tmp/bench_gpu 2

# On a machine with a real Vulkan device: use the same binary and
# build flags, but do NOT point VK_ICD_FILENAMES at the lavapipe ICD
# (unset it, or point it at the hardware ICD JSON, e.g.
# intel_icd.x86_64.json / radeon_icd.x86_64.json), then:
/tmp/bench_gpu 5
```

Before quoting any real-GPU number, check the output lines: only
rows with `backend_used=vulkan` executed on Vulkan. Rows reporting
`no-vulkan-execution backend_used=cpu` (expected for bicubic) are
CPU fallback with no Vulkan timing. The `# vulkan_device` header
line names the device the loader enumerated (e.g. a real
Intel/Radeon GPU name instead of `llvmpipe ...`); if it says
llvmpipe, you are still measuring software-Vulkan plumbing overhead,
not GPU performance.
