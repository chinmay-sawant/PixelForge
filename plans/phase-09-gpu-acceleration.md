# Phase 9: GPU and hardware acceleration (target v0.7.0)

- [x] Define device capability detection and backend interface
- [ ] Implement Vulkan compute backend (Windows, Linux, Android)
- [ ] Implement Metal backend (macOS, iOS)
- [ ] Implement Direct3D 12 compute backend (Windows)
- [ ] Implement VA-API video acceleration backend (Linux)
- [ ] Implement D3D11VA video acceleration backend (Windows)
- [ ] Implement VideoToolbox acceleration backend (macOS, iOS)
- [ ] Implement MediaCodec acceleration backend (Android)
- [x] Add software fallback for every accelerated path
- [ ] Verify GPU output against CPU reference within tolerance
- [ ] Benchmark GPU paths against CPU baselines per device class
- [x] Gate all GPU code behind explicit build options, core stays dependency-free

Status notes (wave 5): entry-point implementations now exist for every backend (`src/gpu/fc_vulkan_compute.c`, `fc_metal.c`, `fc_d3d12.c`, `fc_vaapi.c`, `fc_d3d11va.c`, `fc_videotoolbox.c`, `fc_mediacodec.c`; see `docs/GPU_*.md`), but none is verified working on its target hardware, so no implementation item is ticked. On this Linux host with `FC_ENABLE_GPU=ON`, enumeration finds llvmpipe (Lavapipe) with `supports_compute=0`, and the first Vulkan resize dispatch in `fc_gpu_vulkan`/`fc_gpu_verify` segfaulted at wave-5 verification, so there is no `backend_used=VULKAN` evidence and the Vulkan item stays unticked. Metal and D3D12 entries are unvalidated best-effort code (Metal not compiled against an Apple SDK here; D3D12 returns `FC_ERR_UNSUPPORTED` with a Windows-only probe). The hardware video decode entries are probes or stubs on this host (VA-API/D3D11VA/VideoToolbox probe-only; MediaCodec stub off Android); the video pipeline tries them opportunistically for H.264 keyframes and falls back to software. `supports_compute`/`supports_video_decode`/`supports_video_encode` remain 0 for every accelerated backend. GPU-vs-CPU equivalence: `tests/test_gpu_verify.c` passes in the default (GPU-off) build, where every request reports `backend_used=CPU` and matches the plain API bitwise; it crashes in the Vulkan path under `FC_ENABLE_GPU=ON`, so the verification item stays unticked until a real kernel passes it. All GPU code remains behind `FC_ENABLE_GPU` (default off) and probes load libraries only at run time via dlopen.
