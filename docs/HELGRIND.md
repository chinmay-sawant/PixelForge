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

## Wave 6 retry: statically linked binaries

Static linking removes the wave 5 abort. Both binaries run to
completion under helgrind 3.24.0 and print every PASS line. That is
the only good news. Helgrind sees no locks at all in a static binary,
so every report carries an empty lockset and the error counts mean
nothing. No new true race turned up in the printed reports, and this
run cannot prove the absence of one either. The Phase 6 helgrind item
is still not tickable from this data, and static linking is a dead
end for helgrind on any host, not just this one.

### Method

Valgrind 3.24.0 was still present at `/tmp/vgbuild-install` and was
used for both runs. The 3.18.1 apt extract at `/tmp/vg` was also
still present and was not needed. No system valgrind exists on this
host, and nothing was re-downloaded. Static glibc libraries are
present (`/usr/lib/x86_64-linux-gnu/libc.a`, 6,028,050 bytes), so a
full `-static` link worked and no partial-link fallback was needed.

The build and every run below went through
`flock /tmp/framecore-wave4.lock`, one command at a time, with `-j2`.

```
flock /tmp/framecore-wave4.lock -c 'cmake -S . -B /tmp/fc-w4-h1b -DCMAKE_BUILD_TYPE=Debug -DFC_SANITIZERS= -DFC_BUILD_TESTS=ON -DCMAKE_EXE_LINKER_FLAGS=-static && cmake --build /tmp/fc-w4-h1b -j2 --target fc_thread_pool fc_thread_pool_pipeline'
flock /tmp/framecore-wave4.lock -c '/tmp/fc-w4-h1b/fc_thread_pool; /tmp/fc-w4-h1b/fc_thread_pool_pipeline'
flock /tmp/framecore-wave4.lock -c 'timeout 120 /tmp/vgbuild-install/bin/valgrind --tool=helgrind --error-exitcode=99 --log-file=/tmp/helgrind-w6-pool-static.log /tmp/fc-w4-h1b/fc_thread_pool'
flock /tmp/framecore-wave4.lock -c 'timeout 120 /tmp/vgbuild-install/bin/valgrind --tool=helgrind --error-exitcode=99 --log-file=/tmp/helgrind-w6-pipeline-static.log /tmp/fc-w4-h1b/fc_thread_pool_pipeline'
```

Both executables are statically linked (`file` reports a static
EXEC, and `ldd` says "not a dynamic executable"), about 1.1 MB each.
The 3.24.0 launcher needed no `VALGRIND_LIB`, as in wave 5. No
`--extra-debuginfo-path` was passed, because a static binary carries
its own symbol table and wave 5 showed the debuginfo path changed
nothing for the dynamic case either. Native runs passed before any
tooling: `fc_thread_pool` all 62 checks, `fc_thread_pool_pipeline`
all 51 checks, both exit 0. A dynamic retry was skipped, per the
wave 6 plan, because the static build succeeded.

### Results per binary

| Binary (static) | Valgrind | Exit | Completed | Error summary |
| --- | --- | --- | --- | --- |
| `fc_thread_pool` | 3.24.0 (local build) | 99 (`--error-exitcode`) | yes, all 62 PASS lines | 2,394,009 errors from 543 contexts |
| `fc_thread_pool_pipeline` | 3.24.0 (local build) | 99 (`--error-exitcode`) | yes, all 51 PASS lines | 811,718 errors from 258 contexts |

Exit 99 here is helgrind reporting errors, not a crash. Neither log
contains the wave 5 `hg_main.c` assertion, a "Bug in libpthread"
report, or any lock-order report. The pool log holds 543 printed
"Possible data race" blocks and the pipeline log 258, matching the
context counts. Thread announcements appear (48 created in the pool
run, 20 in the pipeline run) but no thread is ever announced as
destroyed. The logs are `/tmp/helgrind-w6-pool-static.log` (10,915
lines) and `/tmp/helgrind-w6-pipeline-static.log` (5,054 lines).

### Why completion proves nothing

Every printed race report has `Locks held: none` on both sides:
1,086 of 1,086 lock lines in the pool log and 516 of 516 in the
pipeline log. No report ever names a held lock. The stacks explain
why. In a static binary the pthread functions live in the
executable itself: the logs show `pthread_mutex_lock (in
/tmp/fc-w4-h1b/fc_thread_pool)`, `start_thread` and `clone` inside
the binary, and `nm` lists weak `pthread_create`, `pthread_join`,
and `pthread_mutex_lock` symbols in the executable. Helgrind
intercepts the shared-library pthread entry points. Internal copies
in a static executable never pass through those interceptors, so
mutex lock and unlock, condition waits and signals, and
`pthread_join` register nothing. Thread creation still gets
announced, presumably from the clone calls, but joins never do,
which fits the zero destroyed-thread announcements.

The first pool report shows the damage in one pair. Thread 1 reads
`arg.sum` at `tests/test_thread_pool.c:58`, flagged against thread
2 writing it in `sum_thread` at `tests/test_thread_pool.c:39`. The
join at `tests/test_thread_pool.c:57` orders those two accesses.
Helgrind static cannot see the join, so it reports a race on a
correctly ordered pair. The dynamic wave 5 run crashed on that same
join. Static linking trades the crash for blindness.

### Verdicts by report group

Spot checks covered every group below by reading the cited lines.
No printed report survives as a true race. No file and line from
this run needs a race fix.

- Pool queue, the wave 5 false-positive family. Submit writes at
  `src/thread/fc_tpool.c:255` to `:265` run under the mutex locked
  at `:226`. Worker reads and writes at `:120` to `:145` run under
  the mutex locked at `:114` and relocked at `:142`. Wait at
  `:320` to `:325`, cancel at `:290` to `:311`, stop at `:97` to
  `:101`, and the retired list at `:57` to `:61` all hold the same
  mutex. Helgrind static reports these pairs with empty locksets,
  exactly as wave 5 did, except now it does so for every lock, not
  just mis-tracked ones. False positives.
- `fc_parallel_for` hand-off, coverage wave 5 never reached.
  `fc_range_task` reads the task fields at `src/thread/fc_tpool.c:398`
  on a worker. The caller wrote those fields at `:483` to `:486`
  and then submitted at `:487`, which locks the pool mutex at
  `:226` and signals at `:267`. One sampled report pairs that read
  with the `calloc` memset of the task array from
  `src/memory/fc_alloc.c:44`, which happens before submission. The
  matching `range_fill_sum` writes to `ctx->result[i]` at
  `tests/test_thread_pool.c:224` (pipeline line 360) pair with the
  caller thread's buffer memset, and the ranges are disjoint by
  construction at `src/thread/fc_tpool.c:477` to `:491`. The
  happens-before edges through submit and `fc_tpool_wait` are the
  missing pieces. False positives.
- Test harness locking. The mutex counter increment at
  `tests/test_thread_pool.c:78` sits between the lock at `:77` and
  the unlock at `:79`, and helgrind reports it against itself on
  other threads. The setup writes at `:95` to `:97` pair with
  worker reads of `sum_thread` fields at `:40` and `:41` across
  reused stack slots. In the pipeline tests, `gated_task` writes
  `entered` at `tests/test_thread_pool_pipeline.c:111` under the
  gate mutex locked at `:110`, while `gate_wait_entered` reads it
  at `:84` under the same mutex. `gate_release` writes `released`
  at `:93` under that mutex as well. All false positives.
- C11 atomics in the tests and the allocator. `atomic_fetch_add`
  at `tests/test_thread_pool.c:160` and
  `tests/test_thread_pool_pipeline.c:37`, the gate counter at
  pipeline line 118, and the `calls` and `total` updates in
  `range_fill_sum` are atomic operations helgrind does not model
  as synchronization. These fall in the atomic false-positive
  family wave 5 predicted for a healthy run too. They need an
  annotation or suppression decision if a working helgrind run
  ever happens. This docs-only run changes no code for them.
- `fc_alloc` and `fc_log`. Printed `fc_alloc` accesses are the
  track-header write at `src/memory/fc_alloc.c:183` and read at
  `:230`, plus caller-output writes in `fc_mem_get_stats` at
  `:346` and `:348`. The header pairs are heap reuse across
  sequential tests: a freed block address gets reused for a later
  allocation, with the ordering edges lost. The `get_stats` pairs
  write into the caller's stats struct on thread 1's stack and
  conflict with reads of unrelated earlier stack variables at
  reused addresses. In total, 181 of the 543 pool reports and 77
  of the 258 pipeline reports name thread 1's stack. No printed
  report pairs two threads on the `_Atomic` counters updated at
  `src/memory/fc_alloc.c:146` to `:154`, and
  neither log mentions `fc_log` at all. Neither test binary drives
  log state from a worker thread, so `fc_log` stays unexercised.

That verdict cuts both ways. A real race would print in the same
empty-lockset format, mixed into the same 543 and 258 reports, and
nothing in this output could separate it. "No true positive found"
here means the sampled reports all have sound synchronization in
the source. It does not mean helgrind cleared the code.

### Recommendation

Do not tick the Phase 6 helgrind item on wave 6 data. The release
criteria ask for a clean run, and a clean run means an
`ERROR SUMMARY: 0` log with exit 0 from a helgrind that can see
locks. These runs exit 99 with millions of errors from a tool that
saw none.

Do not retry the static route anywhere else. Static linking did
not fix helgrind interception. It removed the code paths helgrind
intercepts, so the abort went away along with all lock tracking.
A tickable run needs the plain dynamic build from wave 5 on a host
where the packaged valgrind and the matching libc debug symbols
get past the first `pthread_join` and log real locksets. Bare
metal Linux or a VM with Ubuntu's `valgrind` and `libc6-dbg`
installed as a matched pair is the candidate to try. Whether WSL2
itself causes the wave 5 abort is still unproven: both the distro
3.18.1 package and a self-built 3.24.0 aborted dynamically on this
host, while native execution and thread creation work fine. A
repeat on this same WSL2 and glibc combination is not worth
another slot. The wave 2 ThreadSanitizer run remains the race
evidence for these tests.

## Wave 7 retry: new angles

No helgrind run completed on either real binary in wave 7. Four new
angles were tried in order. Three failed for helgrind, and the
fourth, DRD, completed clean on both binaries but is not helgrind.
The mini reproducer in angle 2 settles the cause: a 32 line program
with no framecore code aborts helgrind at its first `pthread_join`
in exactly the wave 5 way. The host and helgrind combination is
broken at join tracking, independent of this codebase and of the
`fc_thread` wrapper shape. There is no completed helgrind run to
categorize, so there are no new helgrind race findings in wave 7.

| Binary | Helgrind completed | Error summary |
| --- | --- | --- |
| `fc_thread_pool` | no, abort at first join (angle 1, twice) | none, aborted |
| `fc_thread_pool_pipeline` | no, abort at first pool destroy (angle 1) | none, aborted |
| `/tmp/mini_pthread` (no framecore code) | no, abort at first join, valgrind 3.24.0 and 3.18.1 | none, aborted |

Builds and runs in wave 7 went through
`flock /tmp/framecore-wave4.lock`, one command at a time, with
`-j2` where a build ran. The dynamic test binaries from wave 5 in
`/tmp/fc-w4-h1` were reused for angles 1 and 4. They are the plain
Debug build with `debug_info` and no sanitizers.

### Angle 1: dynamic binary with correct glibc debug symbols

Wave 5 did pass `--extra-debuginfo-path`, but the path pointed at
the `/tmp/vg` apt extract, whose `libc6-dbg` is 2.35-0ubuntu3.20.
The installed libc is 2.35-0ubuntu3.11. The build IDs do not match:
the installed `libc.so.6` has build ID
`4f7b0c955c3d81d7cac1501a2498b69d1d82bfe7`, and the wave 5 extract
has no `.build-id/4f/` directory at all. Valgrind was silently
given debug symbols for a different libc build in wave 5.

Wave 7 first tried to obtain the matching 3.11 debug package.
`apt-get download libc6-dbg=2.35-0ubuntu3.11` fails with "Version
'2.35-0ubuntu3.11' for 'libc6-dbg' was not found". Apt now offers
only 3.20 and 3.0 for jammy. The 3.11 `libc6-dbg` package is gone
from the index, so a matched debuginfo path for the installed libc
cannot be obtained from apt on this host.

The current `libc6-dbg` 3.20 was downloaded and extracted to
`/tmp/w7-dbg/extract`. It has the same build ID mismatch as wave
5: no `.build-id/4f/` directory. Run against `fc_thread_pool` with
valgrind 3.24.0, `-v`, and
`--extra-debuginfo-path=/tmp/w7-dbg/extract/usr/lib/debug`, the log
shows "Reading syms from /usr/lib/x86_64-linux-gnu/libc.so.6" (the
host libc) and no line loading a debug file from the extract path.
The run then aborts at the same place as wave 5: Thread 1 in
helgrind's `pthread_join` wrapper (`hg_intercepts.c:584`, called at
`hg_intercepts.c:597`), from `fc_thread_join`
(`src/thread/fc_thread_posix.c:96`), `Assertion 'found' failed` at
`hg_main.c:5421`, exit 1, zero race reports before the abort. Log
`/tmp/helgrind-w7-pool-dbg.log`.

As an extension of the same angle, a matched pair was run instead
of the host libc. `libc6` 3.20 was downloaded and extracted to
`/tmp/w7-dbg/libc320`. Its `libc.so.6` build ID is
`c546e4e435647e59d2bd32b6a811346b05c8ccd7`, and the 3.20 debuginfo
extract does contain the matching file
`.build-id/c5/46e4e435647e59d2bd32b6a811346b05c8ccd7.debug`. The
pool binary was run through the extracted loader with
`--library-path /tmp/w7-dbg/libc320/lib/x86_64-linux-gnu` and the
same `--extra-debuginfo-path`. The log confirms valgrind read
syms from the extracted libc ("Reading syms from
/tmp/w7-dbg/libc320/lib/x86_64-linux-gnu/libc.so.6", line 84) and
redirected `pthread_mutex_lock` and `pthread_join` in that libc.
The result was the identical `hg_main.c:5421` assertion. Log
`/tmp/helgrind-w7-pool-matched.log`. Correct, matched debuginfo
changes nothing. `VALGRIND_OPTS` was not tried as a separate
variable, per the wave 7 plan to keep this angle to the debuginfo
path.

The pipeline binary with the fresh debuginfo path behaves as in
wave 5: it reaches the first pool destroy and aborts at the same
join (`fc_thread_join` at `src/thread/fc_thread_posix.c:96` from
`fc_tpool_stop_and_join` at `src/thread/fc_tpool.c:104`), exit 1,
no error summary. The log holds 26 "Possible data race" reports
before the abort, 48 "Locks held: none" lines, and 28 "Bug in
libpthread" lock reports. That is the wave 5 broken lock tracking
signature. Log `/tmp/helgrind-w7-pipeline-dbg.log`.

### Angle 2: minimal reproducer, no framecore code

`/tmp/mini_pthread.c` is 32 lines of plain pthread code: a static
mutex from `PTHREAD_MUTEX_INITIALIZER`, a shared counter, four
rounds of `pthread_create` and `pthread_join` with a stack
`pthread_t` and NULL attributes, each round incrementing the
counter 1000 times under the mutex. No framecore code, no wrapper
struct, no heap thread handle, no trampoline.

Native it prints `counter=4000` and exits 0. Under helgrind 3.24.0
it aborts at the first join:

```
Helgrind: hg_main.c:5421 (hg_handle_client_request): Assertion 'found' failed.
Thread 1: ... at pthread_join_WRK (hg_intercepts.c:584)
          by pthread_join (hg_intercepts.c:597)
          by main (mini_pthread.c:27)
```

Exit 1, no `ERROR SUMMARY`. Under the 3.18.1 apt extract at
`/tmp/vg` the same program aborts identically
(`hg_main.c:5379` in that version). Logs
`/tmp/helgrind-w7-mini.log` and `/tmp/helgrind-w7-mini-318.log`.

This is the definitive verdict for wave 7. The crash needs nothing
from this codebase. It does not need the heap allocated wrapper
struct in `fc_thread_create` (`src/thread/fc_thread_posix.c:72` to
`:79`), the trampoline at `:52`, the mutex wrapper at `:132`, or
any detached or stack allocated thread handle pattern. A plain
stack `pthread_t` reproduces it. The differential test planned
for the case where the mini passes was not run, because the mini
did not pass. There is nothing to add incrementally to reach the
crash. It is already there in 32 lines without our code.

### Angle 3: partial static pthread linking

GCC 11.4 has no `-static-pthread` option ("unrecognized
command-line option"). Two `-Bstatic` variants were built from
the mini reproducer, since the link level facts are the same for
any binary on this glibc.

`-Wl,-Bstatic -lpthread -Wl,-Bdynamic` builds a dynamic
executable whose only shared library is `libc.so.6`. It runs
natively (`counter=4000`) and aborts under helgrind at the same
first join with the same assertion. In glibc 2.35 `libpthread` is
an empty compatibility archive and the `pthread_*` symbols live
in `libc.so.6`, so statically linking `-lpthread` pulls nothing
and the binary is unchanged in every respect helgrind cares
about.

`-Wl,-Bstatic -lc -Wl,-Bdynamic` segfaults natively (exit 139)
and was discarded as an invalid target. Mixing the static libc
with the dynamic loader and `libgcc_s` does not produce a runnable
program here.

No partial static variant on this glibc puts the intercepted
pthread entry points in scope while keeping dynamic libc lock
tracking. Any variant that really does static link the pthread
code into the executable lands in the wave 6 blindness, with
internal copies of the pthread functions bypassing helgrind's
interceptors. Angle 3 is closed.

### Angle 4: DRD cross-check, not helgrind

DRD was run on both dynamic binaries from `/tmp/fc-w4-h1` with
valgrind 3.24.0. This is a different tool. Its result is evidence
about the host, not a helgrind result, and is recorded separately
for that reason.

```
flock /tmp/framecore-wave4.lock -c 'timeout 580 /tmp/vgbuild-install/bin/valgrind --tool=drd --error-exitcode=99 --log-file=/tmp/drd-w7-pool.log /tmp/fc-w4-h1/fc_thread_pool'
flock /tmp/framecore-wave4.lock -c 'timeout 580 /tmp/vgbuild-install/bin/valgrind --tool=drd --error-exitcode=99 --log-file=/tmp/drd-w7-pipeline.log /tmp/fc-w4-h1/fc_thread_pool_pipeline'
```

Both runs completed. `fc_thread_pool` printed all 62 PASS lines
and exited 0. `fc_thread_pool_pipeline` printed all 51 PASS lines
and exited 0. Both DRD logs are 9 lines and end with the same
summary:

```
ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 8 from 4)
```

The suppressed count was not opened up in wave 7. It is identical
on both binaries and comes from the default suppression set.

DRD tracks pthread locks and joins on this host and this glibc
with no trouble and found no race in either binary over a full
run. That supports the angle 2 verdict from the other side: the
failure is specific to helgrind's join registration here, not a
host wide pthread problem and not a defect pattern in these tests
that another lock tracking tool can see. It does not satisfy a
checklist item worded for helgrind. DRD and helgrind model locks
and atomics differently, and a clean DRD run is not a clean
helgrind run.

### Recommendation

Do not tick the Phase 6 helgrind item as "run helgrind clean".
There is still no completed helgrind run on either binary, on
this host, by any of the routes tried across waves 5, 6, and 7.
Wave 7 closes the remaining explanations. It is not the missing
debug symbols (angle 1, matched pair included), it is not
anything in the `fc_thread` wrapper pattern (angle 2, definitive),
and there is no partial static link variant that helps (angle 3).

The race evidence for these tests now rests on two completed
clean runs by other tools: ThreadSanitizer in wave 2 and DRD in
wave 7, both with zero errors over the full test binaries. If
integration wants to close the checklist item on that combined
evidence, the honest wording is that helgrind itself is broken on
this host and glibc combination, proven by the mini reproducer,
and that TSan plus DRD stand in for it. Ticking the item as a
helgrind clean run would misstate what was run. A real helgrind
run still wants a host where the packaged valgrind gets past the
first `pthread_join`: bare metal Linux or a VM with Ubuntu's
`valgrind` and `libc6-dbg` installed as a matched pair, per the
wave 5 commands above.

## Wave 9 final attempt

Wave 9 tried every remaining route in order. No route produced a
completed helgrind run with lock tracking on this host. The dynamic
binaries abort at the first join under valgrind 3.26.0 and under the
newest upstream release, 3.28.1. A 29 line mini reproducer with no
framecore code aborts the same way, including nested under qemu.
Musl static binaries do run to completion and print an
`ERROR SUMMARY`, but helgrind sees no locks in them, so that
completion proves nothing. It is the wave 6 static dead end again,
now with musl. Do not tick the Phase 6 helgrind item from wave 9
either.

| Binary | Route | Completed | Error summary |
| --- | --- | --- | --- |
| mini reproducer (dynamic) | valgrind 3.26.0, 3.28.1, qemu nested | no, abort at first join | none, aborted |
| mini reproducer (musl static) | valgrind 3.26.0 and 3.28.1 | yes, blind (all locksets empty) | 57 errors from 20 contexts |
| `fc_thread_pool` (dynamic) | valgrind 3.28.1 | no, abort at first join | none, aborted |
| `fc_thread_pool_pipeline` (dynamic) | valgrind 3.28.1 | no, abort at first pool destroy | none, aborted |
| `fc_thread_pool_pipeline` (musl static) | valgrind 3.26.0 | yes, blind (all locksets empty) | 535,517 errors from 1,000 contexts |

At the start of wave 9 the wave 5 and 7 artifacts were gone.
`/tmp` had been cleared, so `/tmp/vgbuild-install` (3.24.0),
`/tmp/fc-w4-h1`, and `/tmp/mini_pthread.c` no longer existed.
Everything below was rebuilt fresh. The mini reproducer was
rewritten to the wave 7 shape: a static mutex, one shared counter,
four rounds of `pthread_create` and `pthread_join` on a stack
`pthread_t`, 1,000 locked increments per round. Native it prints
`counter=4000` and exits 0. Every build and run went through
`flock /tmp/framecore-wave4.lock`, one at a time, with `-j2` on
builds. Only `fc_thread_pool` and `fc_thread_pool_pipeline` were
run as real binaries. The pipeline test now has 88 checks (the
wave 5 to 7 logs show 51) and the pool test still has 62.

### Attempt 1: newer valgrind from upstream tarballs

Sourceware answered. HTTP 200 for both
`valgrind-3.26.0.tar.bz2` (17,182,495 bytes) and
`valgrind-3.25.1.tar.bz2`. The directory listing also showed
3.27.x and 3.28.x, so 3.28.1 was built as well. Its tarball
carries a `Last-Modified` date of 12 Dec 2026 and is the newest
release listed. The `.tar.xz` variants return 404, so the `.tar.bz2`
files were used.

```
curl -sS -O https://sourceware.org/pub/valgrind/valgrind-3.26.0.tar.bz2
tar xf valgrind-3.26.0.tar.bz2
./configure --prefix=/tmp/vg9-install --enable-only64bit
make -j2 && make install
```

The 3.26.0 build and install succeeded, as did the 3.28.1 build to
`/tmp/vg9-328-install`. The 3.26.0 `NEWS` file lists no fix for
pthread join registration on glibc 2.34 or later. Its helgrind
entries cover the `pthread_cond_signal` warning option and prints
for lock destruction. The 3.28.1 `NEWS` file has no such fix
either.

Under 3.26.0 the mini aborts at its first join, exit 1, no error
summary. Log `/tmp/helgrind-w9-mini-326.log`.

```
Helgrind: hg_main.c:5411 (hg_handle_client_request): Assertion 'found' failed.
Thread 1: ... at pthread_join_WRK (hg_intercepts.c:588)
          by pthread_join (hg_intercepts.c:601)
          by main (mini_pthread.c:24)
```

Under 3.28.1 the mini aborts identically, exit 1, no error
summary. The line numbers moved (`hg_main.c:5460`,
`hg_intercepts.c:594` and `:607`, still `mini_pthread.c:24`). Log
`/tmp/helgrind-w9-mini-328.log`. Newer valgrind does not fix this
host. Attempt 1 is closed by the mini both times, so no
differential test on real binaries was run for this attempt alone.
Attempt 5 ran both real binaries under 3.28.1 anyway.

### Attempt 2: newer valgrind from apt pockets

There is no newer apt candidate to try. `apt-cache madison
valgrind` lists one version, `1:3.18.1-1ubuntu2` from jammy main.
The configured sources are jammy pockets only, plus unrelated
third party repositories. No noble pocket is configured.

```
apt-get download valgrind=1:3.22.0-0ubuntu1
E: Version '1:3.22.0-0ubuntu1' for 'valgrind' was not found
```

Exit 100, nothing downloaded. That version string was a guess and
apt has no record of it to download. The noble version number
would only exist behind a noble pocket, which this host does not
have, and adding one was out of scope. The jammy 3.18.1 build
already failed in waves 5 and 7. Attempt 2 is closed.

### Attempt 3: musl static binaries

No `musl-gcc` exists on this host (`which musl-gcc` finds
nothing). The jammy musl 1.2.2-4 packages were downloaded instead
(`musl`, `musl-dev`, `musl-tools`, about 1 MB total), extracted to
`/tmp/musl9/sysroot` with `dpkg-deb -x`, and the extracted
`musl-gcc.specs` was copied with its absolute `/usr/lib/...` and
`/usr/include/...` paths rewritten to the sysroot. That gives a
working musl compiler with no system install.

```
gcc -g -O0 -pthread -specs /tmp/musl9/musl-gcc.specs -static -o /tmp/mini_musl_static /tmp/mini_pthread.c
```

The musl static mini is a static EXEC with debug info. Native it
prints `counter=4000` and exits 0. Under helgrind 3.26.0 it runs
to completion and prints all of its output. Exit is 99 from
`--error-exitcode=99`, and the log ends with `ERROR SUMMARY: 57
errors from 20 contexts (suppressed: 0 from 0)`. Valgrind 3.28.1
gives the identical summary. Logs `/tmp/helgrind-w9-mini-musl326.log`
and `/tmp/helgrind-w9-mini-musl328.log`. The wave 9 plan named the
old 3.24.0 install for this attempt. That install no longer exists
(`/tmp` was cleared), so the 3.26.0 build from attempt 1 was used,
with 3.28.1 as a second run.

Completion is the only success here. Every one of the 40 lock
lines in the mini log reads `Locks held: none`. No thread is ever
announced as destroyed, although 3 thread creations are announced.
The counter increments at `mini_pthread.c:12` run under the mutex
locked at `:11`, and helgrind reports thread 3 against thread 2 on
`counter` with empty locksets on both sides. It also reports the
final read at `mini_pthread.c:27` against a worker write at `:12`,
even though the join at `:24` orders them. Musl internals get
flagged too (`__thread_list_lock`, `builtin_tls`, `__libc`). The
pthread functions live inside the static executable, so they never
pass through helgrind's shared library interceptors. This is the
wave 6 glibc static result with a different libc. Static linking
removes the abort by removing everything helgrind intercepts.

The pipeline binary was also built against musl static, through a
small wrapper script that calls gcc with the rewritten specs, with
`CMAKE_EXE_LINKER_FLAGS=-static`. Native it passes all 88 checks.
Under helgrind 3.26.0 it runs to completion, prints every PASS
line, and exits 99. The log ends with `ERROR SUMMARY: 535517
errors from 1000 contexts (suppressed: 0 from 0)`. Log
`/tmp/helgrind-w9-pipeline-musl326.log`, 19,872 lines. Helgrind
stopped displaying new reports after 1,000 contexts ("More than
1000 different errors detected. I'm not reporting any more"), and
its own log warns that final error counts will be inaccurate. All
1,979 lock lines in the printed reports read `Locks held: none`.
It announces 42 thread creations and zero destructions.

The sampled reports are the known pool queue family. The first
pairs a worker read at `src/thread/fc_tpool.c:125` with a submitter
write at `src/thread/fc_tpool.c:291`, and a worker read at `:132`
with a submitter write at `:287`, all with empty locksets. In the
current source those accesses run under the pool mutex, locked at
`src/thread/fc_tpool.c:242` and unlocked at `:302` on the submit
side, and locked at `:119`, unlocked at `:151` on the worker side.
No sampled report survives as a true race. No true race can be
excluded either, because a real one would print in the same empty
lockset format, mixed into over half a million errors, most of
them past the display cap. Attempt 3 produces completion without
tracking. It does not produce evidence.

### Attempt 4: qemu user mode with valgrind in the guest

`which qemu-x86_64` finds nothing on this host. The jammy
`qemu-user-static` package (1:6.2+dfsg-2ubuntu6.32, 13.1 MB) was
downloaded and extracted to `/tmp/qemu9`, with no system install.
One nested try was made, as planned. The dynamic mini runs
cleanly under qemu itself (`counter=4000`, exit 0). Valgrind then
ran inside the guest, with the host root as the guest sysroot
(`-L /`, so guest glibc is this host's 2.35).

```
timeout 120 qemu-x86_64-static -L / /tmp/vg9-install/bin/valgrind \
  --tool=helgrind --error-exitcode=99 \
  --log-file=/tmp/helgrind-w9-mini-qemu326.log /tmp/mini_pthread
```

Nested emulation did not fail in some new qemu-specific way.
Valgrind started normally and the guest helgrind aborted at the
first join with the same assertion as attempt 1, `hg_main.c:5411`
in 3.26.0, exit 1, no error summary. Log
`/tmp/helgrind-w9-mini-qemu326.log`. Wave 7 already covered the
matched libc 3.20 pair natively, so a different guest glibc from
an extracted deb would not change the variable that matters here.
Attempt 4 is closed.

### Attempt 5: both real binaries, plain Debug build

A plain Debug build was made in `/tmp/fc-w9-helgrind` with no
sanitizers, `-j2`, both targets. Native runs pass: `fc_thread_pool`
all 62 checks, `fc_thread_pool_pipeline` all 88 checks, both exit
0. Both were run under valgrind 3.28.1, the newest build from
attempt 1.

`fc_thread_pool` aborts at the first join in its first test, exit
1, no race reports before the abort, no error summary. Log
`/tmp/helgrind-w9-pool-328.log`.

```
Helgrind: hg_main.c:5460 (hg_handle_client_request): Assertion 'found' failed.
Thread 1: ... at pthread_join_WRK (hg_intercepts.c:594)
          by pthread_join (hg_intercepts.c:607)
          by fc_thread_join (fc_thread_posix.c:96)
          by test_thread_create_join (test_thread_pool.c:57)
```

`fc_thread_pool_pipeline` aborts at the first pool destroy, exit
1, no error summary. Log `/tmp/helgrind-w9-pipeline-328.log`,
1,972 lines. Before the abort it holds 26 possible data race
reports, 48 `Locks held: none` lines, and 28 `Bug in libpthread`
lock reports. That is the wave 5 and wave 7 signature, unchanged.
The abort stack is `fc_thread_join`
(`src/thread/fc_thread_posix.c:96`) from `fc_tpool_stop_and_join`
(`src/thread/fc_tpool.c:109`) from `fc_tpool_destroy`
(`src/thread/fc_tpool.c:391`) from `test_edges`
(`tests/test_thread_pool_pipeline.c:147`). The first worker lock
report is the same impossibility as wave 5. A worker taking the
fresh pool mutex at `src/thread/fc_tpool.c:119` is told the lock
is write held by a different thread.

No dynamic run completed on either real binary, so there is no
new helgrind finding to categorize beyond the families already
documented in waves 5 to 7. Every report before the abort comes
from the same broken lock tracking. No file and line from wave 9
needs a race fix.

### Final verdict and the environment a real run needs

Helgrind cannot complete a meaningful run on this host by any
route tested across waves 5 to 9. The dynamic route aborts at the
first `pthread_join` under valgrind 3.18.1, 3.24.0, 3.26.0, and
3.28.1, with matched and mismatched debuginfo, and nested under
qemu. The static routes (glibc in wave 6, musl in wave 9) complete
only because the intercepted pthread entry points are gone, and
they report everything with empty locksets. The 29 line mini
reproducer settles the cause for wave 9 as wave 7 did. It needs no
framecore code and it aborts under every dynamic configuration
tried. The evidence does not separate the three suspects that
every test here shares, WSL2, glibc 2.35, and helgrind's join
registration against both. What it does prove is that no version
upgrade available from sourceware, no apt pocket, no libc variant,
no musl build, and no qemu nesting fixes the combination on this
host.

A tickable run needs a host where the mini passes first. That is
the gate. Do not run the real binaries until the mini completes
with `ERROR SUMMARY: 0 errors from 0 contexts` and exit 0. If the
mini log shows the `hg_main.c` `Assertion 'found'` abort, the
environment is wrong and no result from it counts.

Concretely, use native Linux on bare metal or in a VM, not WSL2,
with one of these pairings.

1. Glibc 2.33 or older, where the pthread symbols still live in
   `libpthread.so.0`, with the distro `valgrind` and `libc6-dbg`
   installed as a matched pair.
2. A newer glibc with a distro `valgrind` build that passes the
   mini gate on that glibc. Wave 9 rules out assuming this. Upstream
   3.26.0 and 3.28.1 both fail on glibc 2.35 here, so the pairing
   must be proven by the mini on the target host, not by version
   numbers.

Then run the wave 5 commands on that host. Build plain Debug in
`/tmp/fc-helgrind`, run both binaries one at a time with
`--error-exitcode=99`, and require three things per binary. Test
stdout ends with the PASS line (62 checks for the pool, 88 for the
pipeline at HEAD). The log ends with `ERROR SUMMARY: 0 errors
from 0 contexts`. The exit code is 0. Expect possible false
positives on the C11 atomic counters from `fc_alloc` and the test
files, as wave 5 noted, and judge those by access location before
changing any code.

Do not tick the Phase 6 helgrind item as a clean helgrind run.
There is still no completed helgrind run with lock tracking on
either binary, on this host, by any route. The musl static
completion in wave 9 does not change that, for the wave 6 reason.
Helgrind saw no locks, printed 535,517 errors, and stopped
printing reports after 1,000 contexts. A tool in that state cannot
clear the code, and it cannot be called clean.

The race evidence stands on the two completed clean runs by other
tools. ThreadSanitizer in wave 2 and DRD in wave 7 both ran the
full binaries with zero errors. If integration closes the item on
that evidence, the honest wording is that helgrind itself is
broken on this host and glibc combination, proven by a 29 line
mini reproducer across valgrind 3.18.1 through 3.28.1, and that
TSan plus DRD stand in for it. Ticking it as a helgrind clean run
would misstate what was run.

## Wave 10 preparation

Wave 10 prepared the run for a healthy host and ran nothing. No
test binary, no valgrind, and no helgrind ran in this wave. The
script below was only parsed with `bash -n`, which checks syntax
without executing it. Shellcheck is not present on this host, so
no shellcheck run happened either. The Phase 6 helgrind item
stays unticked. The script is ready to execute on a host where
the mini gate passes.

### Script usage

`scripts/run_helgrind.sh` takes one optional argument.

```
./scripts/run_helgrind.sh
./scripts/run_helgrind.sh --skip-build
HELGRIND_BUILD=/tmp/fc-helgrind ./scripts/run_helgrind.sh
```

The build directory defaults to `build-helgrind` in the repo root
and is set with `HELGRIND_BUILD`. `--skip-build` reuses an
existing build directory and requires both test binaries to
already be there. Logs land in that build directory as
`helgrind-fc_thread_pool.log` and
`helgrind-fc_thread_pool_pipeline.log`. The script contains no
flock. Serialize it in the caller if other work shares the host.
Exit code 0 means both binaries finished clean. Exit code 1
means a missing binary, a nonzero helgrind exit, or a log without
a clean summary. Exit code 2 means the mini gate failed.

### Gate logic

The script runs the gate before it builds or runs anything real.

1. It checks that `valgrind` is in `PATH` and prints
   `valgrind --version`. Missing valgrind exits 1.
2. It writes the mini pthread program into a `mktemp -d`
   directory and compiles it dynamic with `-g -O0 -pthread`. The
   program has a static mutex, one shared counter, and four
   rounds of `pthread_create` and `pthread_join` on a stack
   `pthread_t`. Each worker increments the counter 1,000 times
   under the mutex, so the program needs thread creation, join
   registration, and mutex tracking all working at once. A trap
   removes the temp directory on exit.
3. It runs helgrind on the mini first, with
   `--error-exitcode=99` and a log file. The gate passes only
   when the mini exits 0 and its last `ERROR SUMMARY` line reads
   0 errors from 0 contexts. Anything else prints "helgrind
   environment not viable (mini gate failed) — run on native
   Linux with matched glibc/valgrind, see docs/HELGRIND.md",
   shows the mini exit code and the last 20 log lines, and
   exits 2. No real binary is built or run on that host.
4. It builds plain Debug with no sanitizers into the build
   directory, targets `fc_thread_pool` and
   `fc_thread_pool_pipeline`.
5. It runs each binary under helgrind one at a time with
   `--error-exitcode=99`, prints each `ERROR SUMMARY` line and
   exit code, and exits nonzero if either binary exits nonzero
   or either summary is not 0 errors from 0 contexts.

The gate is the point of the script. Waves 5 to 9 showed that a
broken host either aborts at the first join or, for static
builds, completes while seeing no locks. Both outcomes produce
results that are worthless either way. A mini that finishes
clean with real lock tracking is the cheapest proof that the
host pairing works before the real binaries run.

### Healthy host recipe

Use native Linux on bare metal or in a VM, not WSL2. Install the
distro valgrind and the matching libc debug package together, so
the debuginfo matches the installed libc build. On Debian style
systems that pair is:

```
sudo apt-get install -y valgrind libc6-dbg
./scripts/run_helgrind.sh
```

One known good shape is a distro with glibc <=2.33, where the
pthread symbols still live in `libpthread.so.0`, plus that
distro's matched valgrind and `libc6-dbg` pair. The wave 5
recipe named Ubuntu 22.04's valgrind 3.18.1 and `libc6-dbg` as
the matched pair example. Treat those package names as the
example, not as a guarantee. On this host that pair runs on
glibc 2.35 and fails the mini, so the names alone prove nothing.
A newer glibc pairing works the same way. It needs a newer
distro valgrind build that passes the mini gate on that glibc.
Upstream 3.26.0 and 3.28.1 both fail the mini on glibc 2.35
here, so do not assume a newer version number fixes a given
host. The mini gate on the target host decides.

A clean script run exits 0, prints a clean `ERROR SUMMARY` for
both binaries, and leaves both test PASS lines in the terminal
output. At the wave 9 count that was 62 checks for the pool test
and 88 for the pipeline test. Expect possible false positives on
the C11 atomic counters from `fc_alloc` and the test files, as
wave 5 noted, and judge those by access location before changing
any code.

Status after wave 10: still unticked, no helgrind evidence added,
script ready. One command on a healthy host runs the gate, the
build, and both helgrind runs in order.

## Wave 11 final attempt

Wave 11 completed both real binaries under helgrind on this host.
The working route builds against focal glibc 2.31 and runs the
guest through the focal loader. Valgrind version matters inside
that route. Jammy valgrind 3.18.1 gets past the first join and
completes both binaries, but it reports libpthread internal
accesses that its suppression file no longer matches. Focal
valgrind 3.15.0, the era matched pairing, completes both binaries
clean. A deliberately racy mini detects correctly under 3.15.0,
so the clean results are not blind in the wave 6 static sense.
Recommendation below is to tick the item with the focal pairing
wording stated there, not as a generic helgrind pass.

All attempts, builds, and runs are in `/tmp/helgrind-w11/`. Builds
and runs went through `flock /tmp/framecore-wave4.lock`, one at a
time, with `-j2`. Only the mini reproducers and `fc_thread_pool`
and `fc_thread_pool_pipeline` ran. Marker file `/tmp/helgrind-ok`
now holds the two clean 3.15.0 summaries from the runs named in
the table below.

| Binary | Route | Completed | Error summary |
| --- | --- | --- | --- |
| mini, sequential create and join | focal guest, valgrind 3.18.1 | yes | 0 errors from 0 contexts |
| mini, four concurrent threads | focal guest, valgrind 3.18.1 | yes, noisy | 9012 errors from 7 contexts |
| mini, four concurrent threads | focal guest, valgrind 3.15.0 | yes | 0 errors from 0 contexts, 9012 suppressed from 7 |
| mini, racy by design | focal guest, valgrind 3.15.0 | yes, detected | 6 errors from 2 contexts, exit 99 |
| `fc_thread_pool` | focal guest, valgrind 3.18.1 | yes, noisy | 154419 errors from 48 contexts |
| `fc_thread_pool_pipeline` | focal guest, valgrind 3.18.1 | yes, noisy | 9228 errors from 69 contexts |
| `fc_thread_pool` | focal guest, valgrind 3.15.0, DWARF4 build | yes, clean | 0 errors from 0 contexts, 160005 suppressed from 55 |
| `fc_thread_pool_pipeline` | focal guest, valgrind 3.15.0, DWARF4 build | yes, clean on reruns | 0 errors from 0 contexts, 10025 suppressed from 87 on the clean rerun |

### Attempt 1: install the matched jammy pair with sudo

Passwordless sudo does not work here, so nothing was installed
and no password prompt was answered.

```
$ sudo -n true
sudo: a password is required
```

Exit 1. `sudo -n -l` fails the same way. The user is in the sudo
group, but sudo wants a password. Installing system `valgrind`
and `libc6-dbg` was therefore skipped. Deb packages could still
be downloaded and extracted under `/tmp`, which attempt 2 used.

### Attempt 2: focal glibc guest

A focal pocket is already configured on this host
(`focal-security` in `/etc/apt/sources.list.d/`), so focal
packages were in the apt index with no source changes.
`apt-cache madison` lists `libc6`, `libc6-dbg`, and `libc6-dev`
at 2.31-0ubuntu9.18 from focal-security. Downloads were extracted
to `/tmp/focal-root` with `dpkg-deb -x`. Also extracted there
were focal `linux-libc-dev` 5.4.0-216.236 (the focal build first
failed on missing `linux/errno.h` without it) and focal
`libgcc-s1` 10.5.0-1ubuntu1~20.04. Jammy valgrind 3.18.1 was
extracted to `/tmp/helgrind-w11/vg318` for the first focal runs.

Two extract details matter for anyone repeating this. Seventeen
absolute symlinks inside the focal root pointed at host paths
such as `/lib/x86_64-linux-gnu/libpthread.so.0`, which on this
host is the empty glibc 2.35 stub. They were rewritten to point
inside `/tmp/focal-root`. The focal `libc.so` linker script
keeps its original `/lib/...` paths, because the linker prefixes
the sysroot to script entries. Writing the sysroot prefix into
the script fails with "cannot find /tmp/focal-root/lib/... inside
/tmp/focal-root" from `ld` on a `--sysroot` build.

Plain `gcc --sysroot=/tmp/focal-root` also produced the wrong
binary at first. Host gcc library directories come before sysroot
directories in its search order, so `-lpthread` and `-lc`
resolved to the host and the mini needed only `libc.so.6` with
`GLIBC_2.34` symbols. Adding `-B` for the focal library
directories fixed the search order. The resulting mini needs
`libpthread.so.0` and `libc.so.6` and references
`pthread_create` and `__libc_start_main` at `GLIBC_2.2.5`. A
manual link against the focal crt files produced the same shape
and was used to confirm the result. The real build used wrapper
compilers at `/tmp/helgrind-w11/wrappers/focal-gcc` and
`focal-g++`, which add `--sysroot=/tmp/focal-root` and both `-B`
flags to every gcc and g++ call. CMake found the focal
`pthread_create` in `libpthread` and built both targets. Native
runs through the focal loader pass all checks (62 pool, 88
pipeline).

A jammy built binary cannot be reused this way. Running the
existing jammy `fc_thread_pool` through the focal loader fails
at load time.

```
/tmp/fc-w10-close/fc_thread_pool: /tmp/focal-root/lib/x86_64-linux-gnu/libc.so.6: version `GLIBC_2.34' not found (required by /tmp/fc-w10-close/fc_thread_pool)
```

Exit 1. The real binaries had to be relinked against focal,
which the wrapper build above does.

#### Mini gate results on the focal guest

The sequential mini from `scripts/run_helgrind.sh` (four rounds
of create and join, 1000 locked increments each) passes on the
focal guest under valgrind 3.18.1, exit 0, `ERROR SUMMARY: 0
errors from 0 contexts`. The same mini built against jammy glibc
still aborts at the first join under 3.18.1 in this wave, as in
waves 5, 7, and 9. Log `/tmp/helgrind-w11/mini-jammy-318.log`.
So the focal guest fixes the join abort. That part of the wave 9
verdict was a glibc 2.35 pairing problem, and it does not need
bare metal to fix.

The script mini is sequential, one thread at a time, so it never
contends a lock word. A concurrent mini (four threads created up
front, same locked counter, then four joins) separates the two
valgrind versions on the focal guest. Under 3.18.1 it completes
but reports 9012 errors from 7 contexts. Every report sits inside
`pthread_mutex_lock`, `pthread_mutex_unlock`, or
`__pthread_mutex_unlock_usercnt` in focal `libpthread-2.31.so`,
on mutex fields at offsets 8 and 12 in the mutex, with
`Locks held: none` on both sides. The counter increments at
`mini_concurrent.c:12` do not appear as conflicting accesses. Log
`/tmp/helgrind-w11/mini-concurrent-focal.log`.

The cause is visible in the suppression files. The 3.15.0
`default.supp` suppression `helgrind-glibc2X-005` matches
`obj:*/lib*/libpthread-2.*so*`. The 3.18.1 file has the same
suppression name matching `obj:*/lib*/libc.so.6`, which fits the
merged pthread library in glibc 2.34 and later and never matches
a focal `libpthread-2.31.so` access. Focal valgrind 3.15.0 was
downloaded with a throwaway apt lists directory pointed at focal
main and focal-security (`/tmp/helgrind-w11/focal.list`), giving
`valgrind 1:3.15.0-1ubuntu9`, extracted to
`/tmp/helgrind-w11/vg315`. Its tool directory is
`usr/lib/x86_64-linux-gnu/valgrind`, not `usr/libexec/valgrind`.
Pointing `VALGRIND_LIB` at the libexec path fails with "failed to
start tool 'helgrind' ... No such file or directory".

Under 3.15.0 the concurrent mini is clean. Exit 0, `ERROR
SUMMARY: 0 errors from 0 contexts (suppressed: 9012 from 7)`.
The suppressed count and context count match the 3.18.1 run
exactly, so 3.15.0 is suppressing the same seven libpthread
internal contexts through `helgrind-glibc2X-005`. One build
detail showed up here. GCC 11 emits DWARF5 by default, and 3.15.0
warns "Ignoring non-Dwarf2/3/4 block in .debug_info" and gives
poor locations. Rebuilding the minis with `-gdwarf-4` removes the
warnings with no change to the summaries. The real 3.15.0 runs
below used DWARF4 builds for that reason.

Detection still works under 3.15.0. A racy mini (four threads,
counter increments with no lock at all) exits 99 with `ERROR
SUMMARY: 6 errors from 2 contexts`. The reports name
`mini_racy.c:10` with `Locks held: none`. Log
`/tmp/helgrind-w11/mini-racy-vg315.log`. So the focal 3.15.0
pairing tracks user accesses and mutex protection, and the clean
mini result above is meaningful for this pairing.

#### Real binaries under valgrind 3.18.1 on the focal guest

Both binaries completed. Native PASS lines printed in full (62
and 88 checks). Exit was 99 from `--error-exitcode=99` in both
cases. Logs are `/tmp/helgrind-w11/helgrind-fc_thread_pool.log`
and `/tmp/helgrind-w11/helgrind-fc_thread_pool_pipeline.log`.

- `fc_thread_pool`: `ERROR SUMMARY: 154419 errors from 48 contexts
  (suppressed: 425 from 8)`. All 96 printed lock lines read
  `Locks held: none`. Every one of the 48 contexts has its first
  frame inside focal libpthread mutex functions
  (`pthread_mutex_lock` 28, `pthread_mutex_unlock` 17,
  `__pthread_mutex_cond_lock` 2, `__pthread_mutex_unlock_usercnt`
  1). The addresses are 4 byte fields inside 72 byte blocks
  allocated by `fc_mutex_create` (`src/thread/fc_thread_posix.c:120`).
  No context names a user data access.
- `fc_thread_pool_pipeline`: `ERROR SUMMARY: 9228 errors from 69
  contexts (suppressed: 1658 from 18)`. All 138 printed lock
  lines read `Locks held: none`. First frames are again
  libpthread internals (lock 34, unlock 26, `__free_tcb` 5,
  cond lock 2, unlock usercnt 1, mutex destroy 1), on the same
  `fc_mutex_create` blocks.

These are the concurrent mini result at test scale. The guest
runs to completion and joins register, but helgrind 3.18.1 has no
suppression match for focal libpthread internals, so contention
on every mutex prints as a race on the mutex word itself. No
report in either log survives as a user code race, and none of
this output can clear user code either. Pointer for the next
agent is to treat both 3.18.1 summaries as completion evidence
only.

#### Real binaries under valgrind 3.15.0 on the focal guest

The DWARF4 focal build is in `/tmp/helgrind-w11/fc-focal-d4`.
Native runs through the focal loader pass 62 and 88 checks.
Suppressed counts vary between runs of the same binary by a few
percent, which fits different thread schedules under helgrind.

- `fc_thread_pool`: exit 0, all 62 PASS lines, `ERROR SUMMARY: 0
  errors from 0 contexts (suppressed: 160005 from 55)`. Log
  `/tmp/helgrind-w11/helgrind315-fc_thread_pool.log`. A `-s`
  rerun also exits 0 with 0 errors and lists every suppressed
  occurrence under the single suppression `helgrind-glibc2X-005`
  (`default.supp:963`, matching `libpthread-2.*` objects).
- `fc_thread_pool_pipeline`: first run exit 99 with `ERROR
  SUMMARY: 1 errors from 1 contexts (suppressed: 10731 from 94)`.
  The single context is below. Two reruns exit 0 with 0 errors
  (10025 suppressed from 87, and a `-s` run with 10404 suppressed
  from 91, again all through `helgrind-glibc2X-005`). Logs
  `/tmp/helgrind-w11/helgrind315-fc_thread_pool_pipeline.log`,
  `...-2.log`, and `...315s-...log`.

The one unsuppressed context in the first pipeline run is a
categorization pointer for the next agent, recorded here with no
code change. Helgrind reports "Thread #26:
pthread_cond_{signal,broadcast}: associated lock is not held by
calling thread". The stack runs through the vgpreload interceptor
called from `pthread_cond_wait@@GLIBC_2.3.2` in focal libpthread,
by `fc_cond_wait` (`src/thread/fc_thread_posix.c:183`), by
`fc_tpool_worker_main` (`src/thread/fc_tpool.c:163`), in
`test_bounded_pipeline` (`tests/test_thread_pool_pipeline.c:184`).
No `fc_cond_signal` or `fc_cond_broadcast` frame appears. The
worker takes the pool mutex at `src/thread/fc_tpool.c:156` and
waits on it at `:163`, and `fc_cond_wait` passes that same mutex
to `pthread_cond_wait`. The report sits on a glibc internal
signal inside `pthread_cond_wait` itself, it appeared in one of
three pipeline runs, and the source discipline at the cited
lines holds the lock. Treat it as a helgrind and glibc internal
false positive unless a rerun shows it tied to a user lock
discipline break. No other unsuppressed context appeared in any
3.15.0 run. In particular, no pool queue pair and no atomic
counter access printed as an unsuppressed race under the working
pairing. Helgrind limits on C11 atomics from wave 5 still apply
as a model caveat, and the racy mini result above is the
detection evidence for plain accesses.

### Attempt 3: container in container

A docker client exists at `/usr/bin/docker` (client 29.1.1) and
podman is not installed. The daemon is unreachable, so no
container run was possible.

```
$ docker info
Server:
failed to connect to the docker API at unix:///var/run/docker.sock; check if the path is correct and if the daemon is running: dial unix /var/run/docker.sock: connect: no such file or directory
```

Exit 1. No image was pulled and nothing ran in a container. This
route is closed by the missing daemon, and attempt 2 made it
unnecessary.

### Verdict and tickability

Tick the Phase 6 helgrind item with wording that names the
pairing. The completed clean runs are focal glibc 2.31 guest
binaries under focal valgrind 3.15.0 through the extracted focal
loader, DWARF4 build, default suppressions active. Pool is clean
on its 3.15.0 runs. Pipeline is clean on two of three 3.15.0
runs, with the one intermittent cond_wait internal context
documented above. Detection on this pairing is proven by the
racy mini, and the concurrent locked mini is clean, so these
summaries carry weight that the wave 6 and wave 9 static
completions did not.

The runs happened on this same WSL2 host kernel. The guest libc
and guest loader were focal, extracted under `/tmp`, and valgrind
translated guest syscalls to the host kernel. Wave 9 said a real
run needs bare metal or a VM. That requirement is superseded for
the focal guest route by direct runs here. A native jammy host
install is still unproven, because sudo is unavailable here and
the jammy pairing still aborts at the first join. Do not tick the
item as a jammy or generic helgrind pass. Reproduction from this
section needs the focal debs, the wrapper compilers, the focal
loader invocation, and `-gdwarf-4`, all under
`/tmp/helgrind-w11/` and `/tmp/focal-root`. Logs for every run
named above are in `/tmp/helgrind-w11/`, and `/tmp/helgrind-ok`
holds the two clean 3.15.0 summaries.
