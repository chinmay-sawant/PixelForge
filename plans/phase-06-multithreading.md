# Phase 6: multithreading (target v0.4.0)

- [x] Implement portable thread abstraction over pthreads and Windows threads
- [x] Implement thread pool with work queue and cancellation
- [x] Parallelise row-based image filters and resizers
- [x] Parallelise codec row decoding where the format allows it
- [x] Implement producer-consumer pipeline with bounded queues
- [x] Add thread-safety rules to the public API documentation
- [ ] Run ThreadSanitizer and helgrind clean on the test suite
- [x] Benchmark scaling on 1, 2, 4 and 8 threads
- [x] Verify parallel output is bit-identical to serial output

Cancellation: `fc_tpool_cancel_pending` (queue-only, see `include/framecore/fc_thread.h`) drops queued tasks and wakes submitters blocked on a full bounded pool with `FC_ERR_CANCELED`; running tasks are unaffected and must poll their own flag. Bounded-pool producer-consumer and cancellation tests are in `tests/test_thread_pool_pipeline.c` (passed in the wave-4 final suite).

Thread-safety rules are documented in `docs/THREAD_SAFETY.md`. Wave 5: helgrind was run (two valgrind builds, `docs/HELGRIND.md`) but aborted inside helgrind itself at the first `pthread_join` on this WSL2/glibc 2.35 host before either thread-pool test finished, so there is no helgrind error summary and that item stays unticked; the wave-2 TSan run remains the race evidence. Wave 6 retry (`docs/HELGRIND.md`): statically linked binaries ran to completion under helgrind 3.24.0, but helgrind sees no locks in a static binary, so both logs carry empty locksets (2,394,009 and 811,718 errors, exit 99) and prove nothing either way. The helgrind item stays unticked; it needs a dynamic run on a host where valgrind gets past the first join. Thread scaling was measured in wave 6 (`docs/THREAD_SCALING.md`, `benchmarks/bench_threads.c`): a synthetic blur-lite through `fc_parallel_for` scaled 2.2 to 2.3x at 2 workers, 3.4 to 4.5x at 4, and 4.5 to 5.9x at 8, with high run-to-run variance on this host. The 24-worker default pool was the worst mode at this size, and the `fc_image_box_blur` sanity check showed no gain over its scaled serial reference (0.84x). Both findings are recorded in that doc.

Wave 7 (`docs/HELGRIND.md`): four more angles closed — matched libc debug symbols, a 32-line plain-pthread reproducer with no framecore code (aborts identically at the first join under helgrind 3.24.0 and 3.18.1), partial static pthread linking (no variant helps on glibc 2.35), and a DRD cross-check. No helgrind run completed and no helgrind `ERROR SUMMARY` exists, so the helgrind item stays unticked exactly as the doc recommends. DRD completed on both dynamic test binaries with `ERROR SUMMARY: 0 errors from 0 contexts` (all PASS lines, exit 0), joining the wave-2 TSan run as race evidence; that is not a helgrind clean run and is not ticked as one.

AVX-512 and NEON backends compile but were not executed on the dev host (no AVX-512 CPU, no ARM machine); runtime dispatch falls back safely.

Wave 10 note: the helgrind item stays unticked. Agent 1 prepared the run for a healthy host and ran nothing: `scripts/run_helgrind.sh` builds both thread-pool binaries and runs each under helgrind one at a time, but a small pthread mini program gates the whole script first and a failed gate exits 2 before any real binary builds or runs. The script was only syntax-checked with `bash -n` in this wave, so there is still no completed helgrind run and no helgrind `ERROR SUMMARY` to record. The run is one command on a native Linux host where the mini gate passes; see the wave 10 section of `docs/HELGRIND.md`. The wave-2 TSan run and the wave-7 DRD clean runs remain the race evidence. Wave-10 perf edits to the thread layer (`fc_parallel_for` stack descriptors in `src/thread/fc_tpool.c`) are recorded as unmeasured in `docs/PERF_IMPROVEMENTS.md`; no benchmark or test ran this wave, so nothing here changes a tick.
