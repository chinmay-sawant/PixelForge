# Helgrind run, wave 11

Helgrind completed clean on both test binaries in wave 11. The run
used a Focal glibc 2.31 sysroot on this jammy WSL2 host, with Focal's
own valgrind 3.15.0. Both binaries printed every PASS line, exited 0,
and ended with `ERROR SUMMARY: 0 errors from 0 contexts`. This page
records my locked re-runs, not agent 1's first runs. Agent 1 prepared
the environment and left the marker at `/tmp/helgrind-ok`. I found
that marker, then ran both binaries myself under valgrind 3.18.1 and
under valgrind 3.15.0. The 3.15.0 runs are the clean verdict. The
3.18.1 runs completed too, but every printed report in them is a
glibc-internal false positive caused by a suppression pattern
mismatch. The categorization below covers all 121 contexts from my
3.18.1 logs. No true race in `fc_tpool`, `fc_alloc`, `fc_log`, or the
test harness appears in any wave 11 log.

Verdict: completed clean on both binaries, tickable. One intermittent
non-race context appeared in one of agent 1's four pipeline runs under
3.15.0 and never reproduced. It is recorded near the end so the tick
decision rests on the full record, not just the cleanest run.

## Environment agent 1 prepared

The host did not change. It is still WSL2, kernel
`6.6.87.2-microsoft-standard-WSL2`, Ubuntu 22.04, glibc 2.35, and no
system valgrind. Waves 5 to 9 showed that the jammy pairing aborts
helgrind at the first `pthread_join`. Agent 1 built the pairing wave 9
named as a candidate, glibc at or below 2.33, without installing
anything system-wide.

Focal packages were downloaded from `focal-security` and extracted to
`/tmp/focal-root`. The set was `libc6`, `libc6-dbg`, and `libc6-dev`
at 2.31-0ubuntu9.18, `linux-libc-dev` 5.4.0-216.236, and
`libgcc-s1` 10.5.0-1ubuntu1~20.04. Compiler wrappers at
`/tmp/helgrind-w11/wrappers/focal-gcc` and `focal-g++` add
`--sysroot=/tmp/focal-root` plus `-B` paths into the sysroot library
directories. Two focal builds of the tests exist.

- `/tmp/helgrind-w11/fc-focal-build`, plain Debug, no sanitizers.
  Agent 1 and I used this build for the valgrind 3.18.1 runs. My
  categorization of those logs uses the function names printed in the
  logs. Line numbers in that build predate the node-cache refactor in
  `src/thread/fc_tpool.c`, so some `fc_tpool.c` lines there sit about
  37 lines above the current file. The `fc_thread_posix.c` and
  `fc_alloc.c` lines match the current file.
- `/tmp/helgrind-w11/fc-focal-d4`, plain Debug, no sanitizers, built
  with `-DCMAKE_C_FLAGS=-gdwarf-4` through the same wrapper. Valgrind
  3.15.0 cannot read the DWARF 5 output that GCC 11 emits by default.
  It prints a serious debug-info warning and loses frame lines. The
  d4 build fixes that for 3.15.0, and it matches the current source,
  including the node-cache helpers at `src/thread/fc_tpool.c:61` to
  `:105`. Agent 1 and I used this build for the 3.15.0 runs.

Both builds are dynamic executables that need only `libpthread.so.0`
and `libc.so.6`, with no `GLIBC_2.34` references. A jammy-built binary
cannot run here. Under the focal loader it fails with a
`GLIBC_2.34 not found` error, which agent 1 confirmed before building
the focal pair. Every run below therefore invokes the focal loader as
the valgrind client:

```
/tmp/focal-root/lib/x86_64-linux-gnu/ld-2.31.so \
  --library-path /tmp/focal-root/lib/x86_64-linux-gnu:/tmp/focal-root/usr/lib/x86_64-linux-gnu \
  /tmp/helgrind-w11/fc-focal-d4/fc_thread_pool
```

The mini gate from `scripts/run_helgrind.sh` passes in this
environment. Agent 1 ran the sequential mini under 3.18.1 and under
3.15.0, linked for the focal sysroot, and both runs ended
`ERROR SUMMARY: 0 errors from 0 contexts` with exit 0. The same mini
linked for jammy still aborts under 3.18.1 on this host. That pair of
results confirms the diagnosis from waves 5 to 9. The break sits in
the glibc 2.34 and later pthread symbol layout against helgrind join
registration, not in this codebase.

## Positive controls

A clean result only counts if the detector can still fail. Agent 1
ran three control programs under valgrind 3.15.0 in the focal
environment. I cite his logs here. I did not run the minis myself,
because my runs were restricted to the two test binaries.

- Sequential mini, one thread at a time under a mutex. Clean,
  0 errors from 0 contexts, exit 0.
  Log `/tmp/helgrind-w11/mini-focalB-318.log` for 3.18.1 and the
  summary block in `/tmp/helgrind-w11/23-focal-vg315-minis-fixed.log`
  for 3.15.0.
- Concurrent mini, four threads incrementing one counter under one
  mutex, 1,000 times each. Clean under 3.15.0, 0 errors from 0
  contexts, exit 0, with 9,012 suppressed errors from 7 contexts.
  The suppressed errors are the glibc-internal mutex accesses
  discussed below. Log
  `/tmp/helgrind-w11/mini-concurrent-focal-vg315.log`.
- Racy mini, the same four-thread counter with no mutex,
  `counter++` at `mini_racy.c:10`. Helgrind 3.15.0 caught it. Exit
  99, 6 errors from 2 contexts, both sides at `mini_racy.c:10` with
  `Locks held: none`. Log `/tmp/helgrind-w11/mini-racy-vg315.log`.

So the 3.15.0 setup in this environment detects a real unlocked race
in user code and reports a correctly locked concurrent counter as
clean. That is the behaviour class a tickable run needs.

## Commands I ran

Every build and run below went through
`flock /tmp/framecore-wave4.lock`, one command at a time. Builds used
`-j2`. Logs from my runs are in `/tmp/helgrind-w11-run/`. The two
3.18.1 runs came first, then the two 3.15.0 runs. Each valgrind run
used `--error-exitcode=99` and its own `--log-file`. The 3.15.0 runs
also used `-s`, which lists the suppressions that fired. Sequential
order matters here only for lock discipline across the wave. The
results do not depend on it.

My 3.18.1 runs used the extract at `/tmp/helgrind-w11/vg318` with
`VALGRIND_LIB=/tmp/helgrind-w11/vg318/usr/libexec/valgrind`. My
3.15.0 runs used the extract at `/tmp/helgrind-w11/vg315` with
`VALGRIND_LIB=/tmp/helgrind-w11/vg315/usr/lib/x86_64-linux-gnu/valgrind`.
The focal loader invocation was the same shape in all four runs. Only
the client binary changed between the 3.18.1 pair and the 3.15.0 pair.

```
flock /tmp/framecore-wave4.lock -c 'VALGRIND_LIB=/tmp/helgrind-w11/vg318/usr/libexec/valgrind timeout 180 /tmp/helgrind-w11/vg318/usr/bin/valgrind --tool=helgrind --error-exitcode=99 --log-file=/tmp/helgrind-w11-run/helgrind-fc_thread_pool.log /tmp/focal-root/lib/x86_64-linux-gnu/ld-2.31.so --library-path /tmp/focal-root/lib/x86_64-linux-gnu:/tmp/focal-root/usr/lib/x86_64-linux-gnu /tmp/helgrind-w11/fc-focal-build/fc_thread_pool > /tmp/helgrind-w11-run/stdout-fc_thread_pool.log 2>&1'
```

The pipeline command was the same with
`fc-focal-build/fc_thread_pool_pipeline` and the matching log names.
The 3.15.0 commands were the same with the `vg315` paths, `-s` added,
`fc-focal-d4` binaries, and `helgrind315-` log names. Full command
text is in the section on reproducing this run at the end, and in
each log a `Command:` line records the exact client invocation.

I did not run `scripts/run_helgrind.sh` itself. The script assumes a
system valgrind in `PATH` and builds against the host glibc. On this
host its mini gate fails for the reasons waves 5 to 9 documented, and
it has no sysroot or explicit-loader mode. The direct runs above are
the equivalent runs inside agent 1's environment, which is what the
task asked for. The script remains the right entry point on a healthy
host with a matched distro valgrind and libc debug package.

## Results per binary

| Binary | Valgrind | Exit | Checks printed | Error summary (my runs) |
| --- | --- | --- | --- | --- |
| `fc_thread_pool` | 3.18.1 | 99 | all 62 PASS | 153,724 errors from 48 contexts (suppressed: 369 from 8) |
| `fc_thread_pool` | 3.15.0 | 0 | all 62 PASS | 0 errors from 0 contexts (suppressed: 154,574 from 57) |
| `fc_thread_pool_pipeline` | 3.18.1 | 99 | all 88 PASS | 9,453 errors from 73 contexts (suppressed: 1,650 from 17) |
| `fc_thread_pool_pipeline` | 3.15.0 | 0 | all 88 PASS | 0 errors from 0 contexts (suppressed: 10,525 from 90) |

Exit 99 under 3.18.1 means helgrind reported errors. It is not a
crash. Neither 3.18.1 log contains the wave 5 to 9 `hg_main.c`
assertion. Both binaries ran to completion under both versions. Test
stdout ends with the PASS line in all four runs.

Agent 1's runs agree. His 3.18.1 summaries were 154,419 errors from
48 contexts for the pool and 9,228 errors from 69 contexts for the
pipeline. His 3.15.0 summaries were 0 errors from 0 contexts for the
pool, suppressed 160,005 from 55, and 0 errors from 0 contexts for
the pipeline on rerun, suppressed 10,025 from 87. Error and
suppressed totals move between runs because the concurrent producer
and pipeline tests repeat the same conflicting accesses many times.
Context counts stay in the same range. Nothing in the variation
changes the families below.

The `-s` listing in my 3.15.0 runs shows one used suppression in each
binary. Pool: 154,574 hits of `helgrind-glibc2X-005` at
`vg315/.../default.supp:963`. Pipeline: 10,525 hits of the same
suppression. That suppression pattern is
`obj:*/lib*/libpthread-2.*so*`. It names the focal libpthread object
file directly. The next section explains why 3.18.1 left the same
accesses unsuppressed.

## Every 3.18.1 report, categorized

My 3.18.1 pool log prints 48 possible-data-race contexts. My
pipeline log prints 73. I parsed both logs by splitting on the race
reports and grouping on the first frame of each side. The groups
below sum to 48 and 73, so every printed context sits in exactly one
group. Agent 1's 3.18.1 logs contain the same groups, with 48 pool
contexts and 69 pipeline contexts. The four-context difference in
the pipeline is scheduling variation in which sides of the same
families got printed first. No agent 1 context falls outside these
families either.

All 242 lockset lines in my two 3.18.1 logs read `Locks held: none`.
That line needs care. In these reports the access itself sits inside
`pthread_mutex_lock`, `pthread_mutex_unlock`, or a condition wait
helper in libpthread. The access happens while libpthread performs
the lock operation, before helgrind registers the acquisition or
after it registers the release. An empty lockset at that instant is
expected for the internal access. It does not show that user code
ran unlocked. The proof for user code is the absence of user-code
contexts in runs that exercised the pool queue, the concurrent
producers, and `fc_parallel_for` in full. Wave 6 showed what a blind
helgrind prints instead. It printed queue accesses with empty
locksets by the hundreds of contexts. These logs print none.

### Group A: accesses inside libpthread mutex operations

116 of my 121 contexts belong here. Pool: all 48. Pipeline: 68 of 73.
In every case both conflicting accesses are inside libpthread, at an
offset of 40 or 44 bytes inside a 72-byte block, with one pipeline
destroy context at offset 48. The block is a `pthread_mutex_t`. Its
allocation stack is the same in every context. It runs through
`malloc` in the valgrind preload, `fc_default_malloc`
(`src/memory/fc_alloc.c:38`), `fc_mem_alloc`
(`src/memory/fc_alloc.c:178`), and `fc_mutex_create`
(`src/thread/fc_thread_posix.c:120`). Those two `fc_alloc.c` calls
are the only `fc_alloc` lines in either log. Each appears 48 times in
the pool log and 68 times in the pipeline log, always as the
allocation site for the mutex block. No context names a counter
access in `fc_alloc`.

The top-frame pairs split as follows. `fc_mutex_lock` means the
access sits in `pthread_mutex_lock` called from
`fc_mutex_lock` at `src/thread/fc_thread_posix.c:137`.
`fc_mutex_unlock` means `pthread_mutex_unlock` from
`src/thread/fc_thread_posix.c:145`. `fc_cond_wait` means
`__pthread_mutex_unlock_usercnt` or `__pthread_mutex_cond_lock`
inside `pthread_cond_wait` from `fc_cond_wait` at
`src/thread/fc_thread_posix.c:183`.

| Pair of libpthread entry points | Pool contexts | Pipeline contexts |
| --- | --- | --- |
| `pthread_mutex_unlock` vs `pthread_mutex_unlock` | 13 | 18 |
| `pthread_mutex_lock` vs `pthread_mutex_unlock` | 12 | 10 |
| `pthread_mutex_lock` vs cond-wait unlock | 10 | 16 |
| `pthread_mutex_lock` vs `pthread_mutex_lock` | 6 | 12 |
| `pthread_mutex_unlock` vs cond-wait unlock | 4 | 8 |
| cond-wait lock vs cond-wait unlock | 2 | 2 |
| cond-wait unlock vs cond-wait unlock | 1 | 1 |
| `pthread_mutex_destroy` vs `pthread_mutex_unlock` | 0 | 1 |

The rows sum to 48 pool contexts and 68 pipeline contexts. Read them
by entry points, not by the wrapper names. The exact row follows
which internal helper libpthread used on that path. The substance
does not vary. One side is a lock or cond-wait operation on a mutex,
the other side is an unlock, lock, or cond-wait operation on the same
mutex, and both accesses touch libpthread's own words for that mutex.
The mutex operation itself is the synchronization. Two threads that
contend on one mutex access its internal words from their lock and
unlock calls by design. Helgrind's default suppressions exist for
exactly this access class. The parser groups behind the table are in
`/tmp/helgrind-w11-run/parsed-pool.txt` and
`/tmp/helgrind-w11-run/parsed-pipeline.txt`.

The user code above these entry points spans the whole test surface.
Deeper frames in the pool log include `test_mutex_counter` and
`mutex_counter_thread` (`tests/test_thread_pool.c:77` to `:79`),
`test_cond` and `cond_producer`, `test_pool`
submit and wait paths, `fc_tpool_worker_main`, `fc_tpool_destroy`
through `fc_tpool_stop_and_join`, `test_parallel_for`, and
`test_concurrent_producers`. The pipeline log adds the bounded
pipeline, cancel, gated task, blocked submitter, and destroy paths.
None of those frames is the conflicting access. Each context puts
the access at the libpthread frame on top. The frames below only
record which user lock operation happened to contend.

Group A verdict: false positives, all of them. The mechanism is a
suppression mismatch, and the next section proves it with the 3.15.0
suppression listing. No file and line in this group needs a code fix.

### Group B: accesses inside `__free_tcb` at join

Five pipeline contexts, and zero pool contexts, have a different top
frame. Both sides sit in `__free_tcb` inside `__pthread_clockjoin_ex`
in libpthread, called through the helgrind preload from
`fc_thread_join` at `src/thread/fc_thread_posix.c:96`. The addresses
are libpthread data symbols. The five contexts touch
`in_flight_stack` once, `stack_cache` twice, and
`stack_cache_actsize` twice. The two joining threads are thread 1 in
`test_destroy_releases_blocked_submitter`, joining the producer
thread, and a destroyer thread inside `fc_tpool_destroy` joining its
pool workers through `fc_tpool_stop_and_join`. Concurrent
`pthread_join` calls on different handles are legal. The stack cache
words belong to libpthread's thread teardown path. They are not
`fc_thread` state. The `fc_thread_t` wrapper fields helgrind would
need to flag sit in `src/thread/fc_thread_posix.c:88` to `:101`, and
no context names them.

Group B verdict: false positive. It is the same suppression mismatch
as group A, one level down in thread teardown instead of mutex
operations. Under 3.15.0 these accesses fall under the same
glibc-internal suppression umbrella and the pipeline run is clean.
Agent 1's 3.18.1 pipeline log contains the same five contexts. No
code fix belongs here.

### Why 3.18.1 printed group A and B while 3.15.0 suppressed them

Valgrind suppressions match on the object file name as loaded. The
focal libraries load as `libc-2.31.so` and `libpthread-2.31.so`. The
3.18.1 default suppression file carries patterns for the newer naming
scheme. Its `helgrind-glibc2X-005` entry matches
`obj:*/lib*/libc.so.6`, and its `helgrind-glibc2X-101` and
`helgrind-glibc2X-110` entries also key on `libc.so.6` object names.
None of
those patterns match `libpthread-2.31.so`. The 3.15.0 suppression
file, built for focal, carries `helgrind-glibc2X-005` as
`obj:*/lib*/libpthread-2.*so*` at line 963 of
`vg315/.../default.supp`, with a matching `libc-2.*so*` pattern for
`helgrind-glibc2X-004`. Those patterns match.

The counts line up. My 3.18.1 pool run printed 153,724 errors from
48 contexts. My 3.15.0 pool run suppressed 154,574 errors from 57
contexts under the single `helgrind-glibc2X-005` suppression. My
3.18.1 pipeline run printed 9,453 errors from 73 contexts. My 3.15.0
pipeline run suppressed 10,525 errors from 90 contexts, again under
that one suppression alone. The runs execute the same tests. The
accesses 3.18.1 printed are the accesses 3.15.0 suppressed. The
difference is the suppression file, not the code under test and not
the test binary family.

This also settles the one question group A leaves open. If helgrind
had lost lock tracking for user code in the focal environment, the
pool queue accesses would have printed the way they did in wave 5
and wave 6. They printed nothing. The internals printed because the
suppression patterns missed the focal object names. User accesses
under the pool mutex shared a common lock and produced no context.

## What did not appear

Nothing in any wave 11 log names an access in the pool queue
fields, the allocator counters, the log globals, or the test atomics
as a conflicting side. That negative result covers the full test
binaries, including the paths waves 5 to 9 never reached under
helgrind.

- Pool queue. Submit writes the queue under the mutex locked at
  `src/thread/fc_tpool.c:278` and unlocked at `:337`. The worker
  loop holds the same mutex from `:156`, reads and unlinks the head
  at `:162` to `:175`, and waits on the work condition at `:163`.
  Wait holds it from `:390`. Cancel holds it from `:359`. Stop sets
  `stopping` under it at `src/thread/fc_tpool.c:136` to `:143`. No
  context pairs a submitter write with a worker read, or any other
  queue pair.
- Allocator counters. The counters are `_Atomic size_t` fields at
  `src/memory/fc_alloc.c:76` to `:81`, updated with atomic fetch-add
  operations at `:146` to `:154`. No context names those lines. The
  only `fc_alloc.c` lines in the 3.18.1 logs are the allocation site
  pair `:38` and `:178` from group A, and they appear as block
  provenance, not as conflicting accesses.
- Log state. Neither log mentions `fc_log` at all. The log level is
  now an `_Atomic int` at `src/core/fc_log.c:27`. Neither test binary
  drives log state from a worker thread. This run adds no evidence
  either way on log state. It simply has nothing to report there.
- Test atomics. The concurrent producer and pipeline tests use
  `_Atomic` counters with `atomic_fetch_add` at
  `tests/test_thread_pool.c:160`, `:221`, and `:228`, and at
  `tests/test_thread_pool_pipeline.c:37`, `:118`, `:357`, and `:364`.
  No context names any of them. Waves 5 and 6 expected possible false
  positives here, because helgrind models C11 atomics weakly. In this
  environment none printed, under either valgrind version. The joins
  and pool completion edges that order these counters are edges
  helgrind tracks through pthread calls.

One source line deserves the same note wave 5 left for a future run.
`fc_tpool_workers` reads `worker_count` with no lock. The field is
set during creation before any worker starts. No context names it.
No race exists in these tests, for the reasons wave 5 recorded.

## The one intermittent context

Agent 1's first pipeline run under 3.15.0, on the d4 build, ended
with exit 99 and one error from one context. The report was not a
data race. It read `pthread_cond_{signal,broadcast}: associated lock
is not held by calling thread`. Thread 26 was a pool worker created
from `test_bounded_pipeline`. Its stack ran through the helgrind
preload, `pthread_cond_wait@@GLIBC_2.3.2` in libpthread, the preload
again, `fc_cond_wait` at `src/thread/fc_thread_posix.c:183`, and
`fc_tpool_worker_main` at `src/thread/fc_tpool.c:163`. That worker
path holds the pool mutex. It locks at `src/thread/fc_tpool.c:156`
and waits at `:163` inside the queue-empty loop. No data access pair
exists in the context. The log is
`/tmp/helgrind-w11/helgrind315-fc_thread_pool_pipeline.log`.

The context never reproduced. Agent 1 reran the pipeline under
3.15.0 and got 0 errors from 0 contexts with exit 0. His `-s` rerun
also came back clean. My own 3.15.0 pipeline run came back clean.
That makes one dirty pipeline run out of four under 3.15.0, with the
other three clean, and no dirty pool run at all. I treat this as an
intermittent helgrind 3.15.0 false report inside its cond-wait
interception path. I cannot prove that mechanism from one stack.
What I can say is narrow. The source holds the associated lock on
that path, the report names no raced-on data, and three later runs
of the same binary under the same tool produced no such context. No
code change follows from it. If a future run reproduces it, the
stack above is the place to start.

## Tickability

Tick the Phase 6 helgrind item as completed clean. The grounds are
concrete. Both binaries ran to completion under helgrind 3.15.0, a
version matched to the glibc they linked against. Both printed all
PASS lines, 62 checks for `fc_thread_pool` and 88 checks for
`fc_thread_pool_pipeline` at the current source. Both exited 0 with
`ERROR SUMMARY: 0 errors from 0 contexts`. The detector passed its
positive control in the same environment, catching the unlocked
counter mini. The large 3.18.1 counts do not block the tick. Every
context in them sits inside libpthread internals, and the matching
3.15.0 suppression listing shows the same access class suppressed
154,574 times in the pool run and 10,525 times in the pipeline run
under one glibc suppression. Keep the intermittent cond-wait
context on the record. It is one non-reproduced report with no data
pair and a source path that holds the lock. It does not turn a
completed clean run into a finding against the code.

Two limits belong next to the tick. First, this environment is a
sysroot on a WSL2 host, not a natively installed focal system and not
the healthy-host script path. The code under test is the same source
the script builds. Only the libc, loader, and valgrind pairing
differs, and that pairing is the variable waves 5 to 9 isolated. A
future rerun on native Linux through `scripts/run_helgrind.sh` would
still be worth doing once, to confirm the script path end to end.
Second, helgrind still models C11 atomics weakly in general. This
run printed no atomic false positives, and TSan plus DRD remain part
of the race evidence for these tests. The tick records that helgrind
ran clean here. It does not retire the other tools.

## Logs and reproduction

My run logs live in `/tmp/helgrind-w11-run/`. Agent 1's environment
and first-pass logs live in `/tmp/helgrind-w11/`, with the marker at
`/tmp/helgrind-ok`.

- My 3.18.1 logs: `helgrind-fc_thread_pool.log` and
  `helgrind-fc_thread_pool_pipeline.log`, with test stdout in
  `stdout-fc_thread_pool.log` and `stdout-fc_thread_pool_pipeline.log`.
- My 3.15.0 logs: `helgrind315-fc_thread_pool.log` and
  `helgrind315-fc_thread_pool_pipeline.log`, with test stdout in
  `stdout315-fc_thread_pool.log` and
  `stdout315-fc_thread_pool_pipeline.log`. These logs are short.
  Each ends with the clean summary and one `used_suppression` line.
- My parsed context groups: `parsed-pool.txt` and
  `parsed-pipeline.txt`. The parser is `parse.py` in the same
  directory. It splits each log on the race reports and groups
  contexts by the top frame pair. Group A and B above come from
  those files.
- Agent 1's logs: numbered step logs `01` to `30` in
  `/tmp/helgrind-w11/`, including `16-helgrind-pool.log` and
  `17-helgrind-pipeline.log` for 3.18.1, `27-helgrind315-pool.log`,
  `28-helgrind315-pipeline.log`, and `29-helgrind315-pipeline-rerun.log`
  for 3.15.0, and `30-helgrind315-suppressed-list.log` for the `-s`
  runs.

To reproduce the clean runs, agent 1's sysroot and extracts must
still exist. Then run each binary once, locked, with the focal loader
as shown in the commands section. The 3.15.0 form is:

```
flock /tmp/framecore-wave4.lock -c 'VALGRIND_LIB=/tmp/helgrind-w11/vg315/usr/lib/x86_64-linux-gnu/valgrind timeout 300 /tmp/helgrind-w11/vg315/usr/bin/valgrind --tool=helgrind -s --error-exitcode=99 --log-file=/tmp/helgrind-w11-run/helgrind315-fc_thread_pool.log /tmp/focal-root/lib/x86_64-linux-gnu/ld-2.31.so --library-path /tmp/focal-root/lib/x86_64-linux-gnu:/tmp/focal-root/usr/lib/x86_64-linux-gnu /tmp/helgrind-w11/fc-focal-d4/fc_thread_pool > /tmp/helgrind-w11-run/stdout315-fc_thread_pool.log 2>&1'
```

Swap `fc_thread_pool` for `fc_thread_pool_pipeline` in both the
binary path and the log names for the second run. A clean run exits
0, prints the PASS lines on stdout, and ends its log with
`ERROR SUMMARY: 0 errors from 0 contexts` plus one used-suppression
line for `helgrind-glibc2X-005`. Suppressed totals will differ from
the numbers above. That is expected. The zero-error summary and the
exit code are the pass criteria.

On a healthy native host, the shorter path still applies. Install
the matched distro valgrind and libc debug package, then run
`./scripts/run_helgrind.sh`. Its mini gate decides whether the host
pairing works before any real binary runs.
