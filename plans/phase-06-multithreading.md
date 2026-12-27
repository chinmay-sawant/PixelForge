# Phase 6: multithreading (target v0.4.0)

- [x] Implement portable thread abstraction over pthreads and Windows threads
- [x] Implement thread pool with work queue and cancellation
- [x] Parallelise row-based image filters and resizers
- [x] Parallelise codec row decoding where the format allows it
- [x] Implement producer-consumer pipeline with bounded queues
- [x] Add thread-safety rules to the public API documentation
- [ ] Run ThreadSanitizer and helgrind clean on the test suite
- [ ] Benchmark scaling on 1, 2, 4 and 8 threads
- [x] Verify parallel output is bit-identical to serial output

Cancellation: `fc_tpool_cancel_pending` (queue-only, see `include/framecore/fc_thread.h`) drops queued tasks and wakes submitters blocked on a full bounded pool with `FC_ERR_CANCELED`; running tasks are unaffected and must poll their own flag. Bounded-pool producer-consumer and cancellation tests are in `tests/test_thread_pool_pipeline.c` (passed in the wave-4 final suite).

Thread-safety rules are documented in `docs/THREAD_SAFETY.md`. Wave 5: helgrind was run (two valgrind builds, `docs/HELGRIND.md`) but aborted inside helgrind itself at the first `pthread_join` on this WSL2/glibc 2.35 host before either thread-pool test finished, so there is no helgrind error summary and that item stays unticked; the wave-2 TSan run remains the race evidence. Thread-scaling benchmarks are deferred.

AVX-512 and NEON backends compile but were not executed on the dev host (no AVX-512 CPU, no ARM machine); runtime dispatch falls back safely.
