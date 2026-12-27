# Phase 5: CPU and SIMD optimization (target v0.4.0)

- [x] Establish scalar C performance baseline
- [x] Implement CPU feature detection
- [x] Implement SSE2 backend
- [x] Implement AVX2 backend
- [x] Implement optional AVX-512 backend
- [x] Implement ARM NEON backend
- [x] Implement runtime backend selection
- [x] Optimize cache locality and memory access
- [x] Reduce unnecessary allocations and buffer copies
- [x] Verify SIMD output against scalar implementation
- [x] Benchmark against equivalent Go and Rust code

AVX-512 and NEON backends compile but were not executed on the dev host (no AVX-512 CPU, no ARM machine); runtime dispatch falls back safely.
