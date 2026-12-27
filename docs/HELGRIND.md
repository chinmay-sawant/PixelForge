# Helgrind run on the thread pool tests

Helgrind did not complete a run on this host. Both test binaries aborted
inside helgrind itself at the first `pthread_join`, before either test
finished. Neither run produced an `ERROR SUMMARY` line, so there is no
helgrind error count to report for either binary. The reports that did
appear before the abort all come from one broken lock-tracking cascade
and are documented below. The Phase 6 helgrind item should not be
ticked from this data. The ThreadSanitizer evidence from wave 2
(`benchmarks/RESULTS.md`, verification matrix) remains the race
evidence for these tests. Exact commands for a machine where helgrind
works are at the end of this page.

## Environment

- Host: WSL2, kernel `6.6.87.2-microsoft-standard-WSL2`, Ubuntu 22.04
  (jammy), glibc 2.35-0ubuntu3.11, GCC 11.4.0.
- Valgrind was not installed. Two local copies were used instead, and
  both fail the same way.
  1. `apt-get download valgrind libc6-dbg` fetched valgrind
     1:3.18.1-1ubuntu2 and libc6-dbg 2.35-0ubuntu3.20. Both were
     extracted to `/tmp/vg` with `dpkg-deb -x`. The extracted launcher
     only works with `VALGRIND_LIB=/tmp/vg/usr/libexec/valgrind` set.
  2. Valgrind 3.24.0 was built from the sourceware tarball with
     `./configure --prefix=/tmp/vgbuild-install --enable-only64bit`
     and installed under `/tmp/vgbuild-install`. Its launcher needs no
     environment help.
- Test build: plain Debug, no sanitizers, in `/tmp/fc-w4-h1`.
  Helgrind needs an uninstrumented binary, so `FC_SANITIZERS` was left
  empty.

```
cmake -S . -B /tmp/fc-w4-h1 -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS= -DFC_BUILD_TESTS=ON
cmake --build /tmp/fc-w4-h1 -j2 --target fc_thread_pool fc_thread_pool_pipeline
```

The build was clean. Native runs before any tooling passed both
binaries. `fc_thread_pool` passes all 62 checks and
`fc_thread_pool_pipeline` passes all 51 checks. Only these two
binaries were run under helgrind.

## Commands run

Each command ran alone under `flock /tmp/framecore-wave4.lock` to
serialize builds and runs across the wave.

```
VALGRIND_LIB=/tmp/vg/usr/libexec/valgrind /tmp/vg/usr/bin/valgrind \
  --tool=helgrind --error-exitcode=99 \
  --extra-debuginfo-path=/tmp/vg/usr/lib/debug \
  --log-file=/tmp/helgrind-pool.log /tmp/fc-w4-h1/fc_thread_pool

/tmp/vgbuild-install/bin/valgrind --tool=helgrind --error-exitcode=99 \
  --extra-debuginfo-path=/tmp/vg/usr/lib/debug \
  --log-file=/tmp/helgrind-pool.log /tmp/fc-w4-h1/fc_thread_pool
```

The pipeline commands were the same with
`/tmp/fc-w4-h1/fc_thread_pool_pipeline` and `--log-file=/tmp/helgrind-pipeline.log`.
The pool test was also retried under 3.18.1 without
`--extra-debuginfo-path`. The result was identical, so the debuginfo
path is not a factor.

## Results per binary

| Binary | Valgrind | Exit | Race reports before abort | Error summary |
| --- | --- | --- | --- | --- |
| `fc_thread_pool` | 3.18.1 (apt extract) | 1, helgrind abort | 0 | none, aborted |
| `fc_thread_pool` | 3.24.0 (local build) | 1, helgrind abort | 0 | none, aborted |
| `fc_thread_pool_pipeline` | 3.18.1 (apt extract) | 1, helgrind abort | 26 | none, aborted |
| `fc_thread_pool_pipeline` | 3.24.0 (local build) | 1, helgrind abort | 27 | none, aborted |

### fc_thread_pool

Both valgrind versions abort at the first thread join in the first
test function. The 3.24.0 log shows the running thread inside
helgrind's `pthread_join` wrapper (`hg_intercepts.c:584`), called from
`fc_thread_join` (`src/thread/fc_thread_posix.c:96`), from
`test_thread_create_join` (`tests/test_thread_pool.c:57`). The abort
message is the same in both versions (line numbers differ by version).

```
Helgrind: hg_main.c:5421 (hg_handle_client_request): Assertion 'found' failed.
```

No race report, lock report, or thread announcement appears before
the abort. The mutex counter test, the condition variable test, pool
submit and wait, destroy draining, `fc_parallel_for`, the concurrent
producer test with `fc_mem` churn, and the default pool test never
ran under helgrind. Test stdout is empty because the abort loses the
buffered output.

### fc_thread_pool_pipeline

This binary gets further because its first test function,
`test_edges`, uses a pool before any explicit thread join. It aborts
at the matching point, the first pool destroy. The 3.24.0 stack is
`test_edges` (`tests/test_thread_pool_pipeline.c:147`) to
`fc_tpool_destroy` (`src/thread/fc_tpool.c:335`) to
`fc_tpool_stop_and_join` (`src/thread/fc_tpool.c:104`) to
`fc_thread_join` (`src/thread/fc_thread_posix.c:96`), then the same
`Assertion 'found' failed` at `hg_main.c:5421`.

Before the abort the 3.24.0 log holds 27 possible data race reports,
24 "Bug in libpthread" lock reports, 9 reports of a thread unlocking
a lock held by another thread, and 20 thread creation announcements.
The 3.18.1 log holds the same families with counts 26, 27, and 4.
The bounded pipeline test, try_submit on a full pool, cancel_pending
with queued tasks, the blocked submitter test, and bounded
`fc_parallel_for` never ran under helgrind. One `test_edges` call to
`fc_tpool_cancel_pending` on an empty pool did run, and its accesses
appear in the reports below.

## What the pipeline reports actually are

Every race report pairs a submitter-side access with a worker-side
access to thread pool queue state. That is the whole set. No report
names an `fc_alloc` counter, a log variable, or a test harness access
as either side of a conflict. Allocation site stacks mention
`fc_alloc.c:38` and `fc_alloc.c:44` only as the place the block was
allocated.

The accesses fall into groups. All of them run under the same pool
mutex in the source.

| Group | Accesses | Mutex held |
| --- | --- | --- |
| Submit (`fc_tpool_submit_common`) | `head` write `src/thread/fc_tpool.c:261`, `tail` write `:263`, `pending` write `:264`, `queued_count` write `:265` | locked at `:226`, unlocked at `:268` |
| Worker loop (`fc_tpool_worker_main`) | `head` read `:120`, `head` write `:127`, `tail` write `:129`, `queued_count` read and write `:131` and `:132`, task fields read `:134` and `:135`, retired list writes `:143` and `:144`, `pending` write `:145` | locked at `:114`, unlocked at `:140`, relocked at `:142` |
| Wait and reap | `pending` read `src/thread/fc_tpool.c:321`, retired list read and write `:57`, `:59`, `:61` | locked at `:320`; reap runs under caller-held mutex |
| Cancel (`fc_tpool_cancel_pending`) | queue reads and writes `src/thread/fc_tpool.c:291` to `:297` | locked at `:290` |
| Stop (`fc_tpool_stop_and_join`) | `stopping` write `src/thread/fc_tpool.c:98` | locked at `:97` |

Helgrind reports these pairs with empty locksets. The 3.18.1 log
states `Locks held: none` for the submit write at
`src/thread/fc_tpool.c:261` and for the conflicting worker read at
`src/thread/fc_tpool.c:120`, even though both run under the pool
mutex. The lock reports prove the tracking loss directly. A worker
taking the pool mutex for the first time at
`src/thread/fc_tpool.c:114` (through `fc_mutex_lock`,
`src/thread/fc_thread_posix.c:137`) is told a write lock was granted
on a mutex currently write-held by a different thread. The pool mutex
is freshly created and unlocked at that point, so no other thread can
hold it. Submitter unlocks at `src/thread/fc_tpool.c:268` are in turn
reported as unlocking a lock currently held by a worker thread, even
though the submitter locked that mutex itself at `:226`.

Verdict for all 27 reports: false positives caused by helgrind losing
pthread thread and lock registration on this host. Severity for the
code is none. Severity for the verification attempt is total, because
the tool aborts at the first join and most of both test files never
ran under it.

The likely mechanism is known. Glibc 2.34 moved the pthread symbols
from `libpthread.so.0` into `libc.so.6`. The test binaries have only
`libc.so.6` in `DT_NEEDED`. Helgrind's own comment on this assertion
says the join wrapper saw a successful join for a thread that never
registered itself. Red Hat bug 1974357 documents the identical
assertion after the glibc 2.34 pthreads merge. The Ubuntu 3.18.1
package carries a `glibc 2.34` suppression backport and a glibc 2.35
syscall patch, and it still asserts here. A from-source 3.24.0 build
against this host asserts identically. Treat this host and valgrind
combination as broken for helgrind until a run gets past the first
join. Do not treat the reports above as code defects.

## Comparison with the TSan results

Wave 2 ran ThreadSanitizer with clang under `setarch -R ctest` on
this same WSL2 host. The full ctest run produced zero
`WARNING: ThreadSanitizer` lines, and the concurrent producer test
(4 threads submitting 10000 tasks with concurrent `fc_mem`
alloc/free) ran clean. That run is what proved the 11 races in the
plain allocator counters and led to the atomic counters now in
`src/memory/fc_alloc.c:75`. TSan tracks C11 atomics, so it reads the
`_Atomic size_t` statistics updates at `fc_alloc.c:146` to `:154`
and the `_Atomic` counters in the test files correctly.

Helgrind has a weaker record with lock-free atomics. It tracks locks
and happens-before edges from pthread primitives, and plain atomic
read-modify-write instructions do not register as lock operations.
A healthy helgrind run on these tests would likely flag the allocator
counters and the test `_Atomic` counters as false positives that need
annotation or suppression. This run gives no evidence on that point
either way. The pool binary aborted before any atomic counter test ran,
and the pipeline binary aborted in its first test function. Report
nothing about atomics from helgrind here.

## Relation to the claims in THREAD_SAFETY.md

Nothing in these logs confirms or refutes a claim in
`docs/THREAD_SAFETY.md`. The pool queue reports contradict the pool
mutex discipline only if helgrind's locksets are believed, and the
lock reports show they are not believable on this host. The source
still reads as documented. Submitter, worker, wait, cancel, and stop
paths all take the pool mutex around queue state, at the lines in
the table above.

Three documented patterns saw no helgrind report and stay as they
were, resting on source reading plus the wave 2 TSan run.

- The `fc_mem` statistics counters are atomic (`src/memory/fc_alloc.c:75`).
  No helgrind report names a counter access. The documented limits
  stand. A snapshot can mix fields from different instants, and
  `fc_mem_reset_stats` wants a quiescent moment.
- The log level and log file are plain globals
  (`src/core/fc_log.c:12` and `:13`, stores at `:37` and `:47`, reads
  at `:58` to `:66`). Neither test binary changes log state from a
  worker thread, so nothing here exercises that documented limit.
- The shared default pool swaps through one atomic pointer with a
  compare-exchange (`src/thread/fc_tpool.c:352` to `:385`). The tests
  call it from one thread at a time, so the creation race in that
  code never ran under helgrind.

One line deserves a note for a future fixed run.
`fc_tpool_workers` reads `worker_count` at `src/thread/fc_tpool.c:344`
with no lock. The field is set once during creation at `:194`, before
any worker starts, and every caller in these tests reads it after
create returns on the same thread that wrote it. No report appeared,
and no race exists in these tests. A caller that reads it while
another thread creates the default pool would rely on the atomic
pointer publish in `fc_tpool_default` for the happens-before edge.
Keep that in mind when the rerun happens.

## Commands for a machine with working valgrind

Install valgrind and the matching libc debug symbols, build the same
plain Debug configuration, and run the two binaries one at a time.
A passing run has three parts. Test stdout ends with the PASS line
for all checks. The log ends with `ERROR SUMMARY: 0 errors from 0
contexts`. The exit code is 0, since `--error-exitcode=99` turns any
reported error into 99.

```
sudo apt-get install -y valgrind libc6-dbg
cmake -S . -B /tmp/fc-helgrind -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS= -DFC_BUILD_TESTS=ON
cmake --build /tmp/fc-helgrind -j2 --target fc_thread_pool fc_thread_pool_pipeline
valgrind --tool=helgrind --error-exitcode=99 --log-file=/tmp/helgrind-pool.log /tmp/fc-helgrind/fc_thread_pool
valgrind --tool=helgrind --error-exitcode=99 --log-file=/tmp/helgrind-pipeline.log /tmp/fc-helgrind/fc_thread_pool_pipeline
```

If the log shows the `hg_main.c` assertion at the first join, the
host valgrind and glibc combination is the broken one described
above. Fix the environment first. Expect possible false positives on
the C11 atomic counters from `fc_alloc` and from the test files, and
judge those by access location before changing any code.
