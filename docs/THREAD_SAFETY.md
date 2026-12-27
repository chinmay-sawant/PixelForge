# Thread safety

FrameCore has no per-instance locks. A few global counters are atomic,
and the thread pool has its own mutex. Everything else is written so
that one thread at a time owns an object, or several threads only read
it. This page states the rules the code actually supports, with the
file and line where each rule comes from. Line numbers match the tree
at the time of writing.

Three words cover most of the public headers.

- Stateless pure. The function reads its inputs and writes only
  caller-owned outputs given as arguments. Two threads can call it at
  once on separate outputs.
- Instance-confined. One object, one thread at a time, unless the
  object is only being read and nobody writes or destroys it.
- Global-config. The function reads or writes state shared by the
  whole process. Setup calls belong before threads start.

The table at the end assigns each public header to one of these.

## Images

`fc_image_t` is a public struct with public fields (`width`, `height`,
`format`, `data`, `stride`, `data_size`) in `include/framecore/fc_image.h:26`.
Nothing stops a caller from writing those fields directly, and no lock
protects them. Treat the struct as owned by one thread from
`fc_image_create` to `fc_image_destroy`.

Reading is different. `fc_image_get_pixel`, `fc_image_get_info` and
`fc_image_clone` only read the struct and the pixel bytes, and offset
math uses `fc_checked_*` on values read once
(`src/image/fc_image.c:236`). Concurrent reads of one image are safe
when no thread writes to it, destroys it, or edits its fields at the
same time. The filter, transform, convert and encode functions follow
the same pattern. They read the source image and write a new image or
a caller buffer, for example `fc_image_convert` writes a fresh output
image (`include/framecore/fc_image.h:60`) and the `*_copy` adjust
functions in `include/framecore/fc_filter.h:18` do the same. Two
threads may run those on one shared source image and separate outputs.

Writing to one image from several threads needs care in two cases.

The first case is the in-place adjust functions. These mutate the
image they are given.

- `fc_image_fill`. It takes a `const fc_image_t *` in
  `include/framecore/fc_image.h:55` but writes pixel bytes through
  that pointer (`src/image/fc_image.c:390`). Do not let the `const`
  fool you. It is a writer.
- `fc_image_set_pixel` (`include/framecore/fc_image.h:57`). It
  computes the byte offset and writes only that pixel's bytes
  (`src/image/fc_image.c:472`).
- `fc_image_adjust_brightness_contrast` and
  `fc_image_adjust_saturation`. No `_inplace` suffix, but the single
  `fc_image_t *` argument is the image being changed
  (`include/framecore/fc_filter.h:15`).
- `fc_image_flip_horizontal_inplace` and
  `fc_image_flip_vertical_inplace`
  (`include/framecore/fc_transform.h:13`).
- `fc_image_alpha_composite`. It composites onto its first argument
  in place (`include/framecore/fc_filter.h:22`).

Call each of these from one thread at a time for a given image. The
`_copy` variants exist for the brightness and saturation adjusts, and
the plain flip functions return a new image, so prefer those when a
shared source must stay untouched.

The second case is disjoint pixel writes with `fc_image_set_pixel`.
The setter writes only the bytes of its own pixel, so threads writing
truly disjoint pixels do not overwrite each other's bytes. The library
does not lock this, test it, or promise it. It holds only if all of
these are true. The pixel ranges, including every channel byte, do not
overlap. No thread reads any pixel another thread is writing. The
image struct fields stay fixed for the whole operation. A happens-
before edge publishes the image to the workers and collects the
results, such as pool submit and wait or thread create and join. Do
not generalize this to the filter functions. A blur or sharpen call
reads neighbouring pixels, so two calls on bands of one image read
each other's bands and are not disjoint in any useful sense.

Do not share one `fc_image_t` between a writer thread and a reader
thread without your own lock around the writer calls. `fc_image_clone`
is the safe way to hand a copy to another thread.

## Audio buffers

`fc_audio_buffer_t` follows the image rules. `fc_audio_get_sample_f32`
reads one sample (`src/audio/fc_audio.c:237`), and
`fc_audio_get_info`, `fc_audio_clone` and `fc_audio_convert` read the
source and write a new buffer. Concurrent reads are safe with no
writer active.

The in-place audio operations are single-thread-per-buffer.

- `fc_audio_set_sample_f32` (`include/framecore/fc_audio.h:62`,
  `src/audio/fc_audio.c:285`). Disjoint frames have the same footing
  as disjoint pixels, with the same conditions as above.
- `fc_audio_mix_into`, `fc_audio_apply_gain`,
  `fc_audio_set_channel_volume`, `fc_audio_pan_stereo` and
  `fc_audio_apply_fades` (`include/framecore/fc_audio_ops.h:22`).
  The fades header comment says plainly that the ramps apply in place
  (`include/framecore/fc_audio_ops.h:31`).
- `fc_audio_resample` reads its source and returns a new buffer
  (`include/framecore/fc_audio_ops.h:17`), so it belongs with the
  read-only group.

## Buffers and readers

An `fc_buffer_t` is instance-confined. `fc_buffer_append` can reallocate
the storage and rewrite `data`, `len` and `cap`
(`src/memory/fc_buffer.c:39`). Two threads appending to one buffer
race on all three fields. Decoders that write into a caller buffer,
such as `fc_png_encode`, inherit this rule for that buffer.

An `fc_reader_t` is a mutable cursor. Its read functions advance `pos`
and return `FC_ERR_TRUNCATED` past the end
(`src/memory/fc_buffer.c:182`). One reader, one thread. The exception
is a reader nobody advances. `fc_reader_peek_u8` and
`fc_reader_remaining` only look at `pos`, so concurrent peeks on a
stationary reader are fine.

## Containers

A container handle is read-only after `fc_container_open` or
`fc_container_open_file` returns. The parsed sample tables are built
once during open (`src/video/fc_video.c:258`) and extraction only
reads them. `fc_container_info` copies the public view out
(`src/video/fc_video.c:373`).

Frame extraction confirms the pattern. `fc_container_extract_frame`
walks the sample table without writing to it, picks one sample, and
decodes into a fresh caller output (`src/video/fc_video_pipeline.c:106`
and `src/video/fc_video_pipeline.c:139`). `fc_video_decode_sample`
reads the sample offset, size and codec-private bytes and passes them
to a decoder that writes a new image
(`src/video/fc_video_pipeline.c:62`). `fc_video_extract_thumbnail`
does the same and then resizes its own frame
(`src/video/fc_video_pipeline.c:155`).

So concurrent extracts on one container are safe when each call writes
to a distinct output slot, for instance separate `fc_image_t **` per
thread. Three conditions still bind the caller. Do not call
`fc_container_close` while another thread is extracting, because
close frees the parsed tables and any owned file bytes
(`src/video/fc_video.c:361`). For a borrowed buffer opened with
`fc_container_open`, keep the bytes alive and unchanged until close.
The header comment in `src/video/fc_video.c:17` states this lifetime.
And pointers handed out by `fc_container_info` for codec-private data
stay valid only while the container is open
(`include/framecore/fc_video.h:35`), so copy them before closing.

`fc_video_probe` needs no handle. It parses into a temporary on the
stack and frees it before returning (`src/video/fc_video.c:239`), so
concurrent probes on separate inputs, or on one read-only input byte
array, are fine. `fc_video_transcode_mjpeg` opens and closes its own
container (`src/video/fc_video_pipeline.c:224`). Two transcodes at
once are fine as long as the input and output paths differ.

`fc_av_sync_t` is a plain struct of two timestamps
(`include/framecore/fc_video.h:69`). The time functions only read it
(declaration at `include/framecore/fc_video.h:75`, body at
`src/video/fc_video.c:420`). Concurrent reads with no concurrent
`fc_av_sync_init` are safe.

## Allocators, arenas and pools

The `fc_mem_*` functions are safe to call from any thread on distinct
allocations, including at the same time as other threads allocate and
free. The six statistics counters are `_Atomic size_t`
(`src/memory/fc_alloc.c:74`), updates are relaxed atomic adds, and the
peak counter uses a compare-exchange loop so it stays exact
(`src/memory/fc_alloc.c:66`). This was a real fix. Plain counters race
under the thread pool, and ThreadSanitizer found 11 races there before
the change (see `benchmarks/RESULTS.md`, wave-2 follow-up fix 1).

Two limits apply. `fc_mem_get_stats` loads each field with a relaxed
atomic load (`src/memory/fc_alloc.c:70` and `src/memory/fc_alloc.c:338`).
Each field is consistent on its own, but a snapshot taken while other
threads allocate can mix fields from slightly different instants. Do
not assert that live bytes equal a sum of other fields in a
concurrent snapshot. And `fc_mem_reset_stats` stores zero to the total
and peak counters while other threads may still be adding to them
(`src/memory/fc_alloc.c:357`). Reset statistics from a quiescent
moment, or accept that in-flight adds land after the reset.

A custom allocator changes the picture. The library calls your
`malloc_fn` and friends on the caller's thread. If several threads
allocate through one custom allocator, your callbacks must be safe to
call concurrently. The default allocator just calls `malloc`, `calloc`,
`realloc` and `free` (`src/memory/fc_alloc.c:34`), which the platform
libc already serializes.

Arenas and pools are instance-confined. An arena bumps a `current`
block pointer and `used` counter with no lock
(`src/memory/fc_arena.c:16` and `src/memory/fc_arena.c:149`). A pool
threads its free list and counts `in_use` with no lock
(`src/memory/fc_pool.c:14` and `src/memory/fc_pool.c:137`). One arena
or pool per thread, or your own mutex around it. The blocks handed out
are then yours to use as you like until reset, release or destroy from
the owning thread. Call `fc_arena_reset`, `fc_arena_destroy`,
`fc_pool_release` of another thread's block, and `fc_pool_destroy`
only when no other thread is touching the arena or pool.

## Global state

Four pieces of process-wide state need setup-order care.

Logging keeps a level and a `FILE *` in plain static variables
(`src/core/fc_log.c:10`). `fc_log_set_level` and `fc_log_set_file` are
plain stores (`src/core/fc_log.c:33` and `src/core/fc_log.c:43`).
`fc_log_write` reads both without any lock, then writes one formatted
line under `flockfile` on POSIX (`src/core/fc_log.c:77`). On Windows
the same function writes with plain `fprintf` calls and no lock
(`src/core/fc_log.c:71`), so lines from two threads can interleave
there. The POSIX lock makes each call's output atomic as a line, but
it does not make the setters safe to race with writers. A thread
reading the level or file pointer while another stores to it is a data
race in C terms, whatever the practical outcome on common hardware.
Call `fc_log_set_level` and `fc_log_set_file` before you spawn
threads, or synchronize the changes yourself. Also never change the
log file while another thread may write to the old one, and do not
close a `FILE *` you handed to `fc_log_set_file` until logging is
quiescent. Logging from a signal handler is not supported on either
platform. `fprintf` and `flockfile` are not async-signal-safe.

CPU features are detected once and cached. `fc_cpu_features` runs the
detection under `call_once` (`src/simd/fc_cpu.c:117`) and returns a
pointer to the cached struct (`src/simd/fc_cpu.c:18`). Concurrent
first calls are fine, and the returned struct is read-only in
practice. Do not write through it.

The forced SIMD backend is an atomic override
(`src/simd/fc_cpu.c:23`). `fc_simd_force_backend` stores to it with
`atomic_store` (`src/simd/fc_cpu.c:196`) and every dispatch reads it
with `atomic_load` (`src/simd/fc_cpu.c:207`). There is no data race.
There is a semantics catch. Changing the backend mid-operation
changes which kernel in-flight dispatchers pick on their next call,
because dispatch reads the override each time. Set the backend at
startup, and treat later changes as a deliberate global switch, not as
a per-call setting.

The shared default thread pool is created lazily. Racers each build a
pool, one compare-exchange on `_Atomic(fc_tpool_t *) g_default_pool`
wins, and losers destroy their pool and use the winner
(`src/thread/fc_tpool.c:351` and `src/thread/fc_tpool.c:370`).
`fc_tpool_default` is safe to call from many threads at once.
`fc_tpool_default_shutdown` swaps the pointer out and destroys the
pool (`src/thread/fc_tpool.c:379`). The header is blunt about the
limit. Shutdown must not run concurrently with other users of the
default pool (`include/framecore/fc_thread.h:70`). A thread that
already holds the pool pointer and submits while shutdown destroys it
is using freed memory. Shut the default pool down only at exit, after
worker threads and callers are done, and expect a later
`fc_tpool_default` call to build a fresh pool.

## Thread pool rules

A user-created pool is built for concurrent submitters. Submit,
wait and the worker loop all hold the pool mutex around queue state
(`src/thread/fc_tpool.c:225`). Submitting from several producer
threads at once is the intended use.

Destroy is the sharp edge. `fc_tpool_destroy` drains queued work
first and then stops the workers (`include/framecore/fc_thread.h:37`
and `src/thread/fc_tpool.c:327`). Draining means queued tasks run to
completion, so destroy is a safe way to finish work. It does not mean
destroy is safe to race with other callers. A thread still holding the
pool pointer can submit just as destroy frees the pool storage. Call
destroy once, from one thread, when no other thread will submit to or
wait on that pool again. On a bounded pool the one designed exception
is a submitter already blocked on a full queue. Destroy beginning
wakes it and its submit returns `FC_ERR_CANCELED` without queueing
(`include/framecore/fc_thread.h:40`). That covers threads blocked
inside submit at the moment destroy starts. It does not cover a thread
that starts a new submit call after the pool is freed.

`fc_tpool_wait` must be called from a non-worker thread. Calling it
from inside a task deadlocks, because the caller counts itself as
running work (`src/thread/fc_tpool.c:12`).

`fc_tpool_cancel_pending` drops queued tasks only. It removes every
not-yet-running task under the pool mutex, returns how many were
dropped, and bumps a generation counter so submitters blocked on a
full bounded queue wake up with `FC_ERR_CANCELED`
(`src/thread/fc_tpool.c:281` and `src/thread/fc_tpool.c:295`). Tasks
already running are unaffected, and dropped tasks never run, so their
`arg` ownership stays with the submitter
(`include/framecore/fc_thread.h:52`). Cancellation sets no flag a
running task can see. A task that wants to stop early must poll its
own atomic flag passed through `arg`
(`include/framecore/fc_thread.h:54`). Submits made after
`fc_tpool_cancel_pending` returns are unaffected and queue normally.

`fc_parallel_for` splits `[0, count)` into ranges and calls
`fn(ctx, begin, end)` per range. Ranges of one call must not overlap,
and `fn` must be safe to run concurrently on disjoint ranges
(`include/framecore/fc_thread.h:80`). Your callback must touch only
its range of
any shared output, or use its own synchronization for shared parts.
With a NULL pool it uses the shared default pool when available, then
a temporary pool, then serial execution (`src/thread/fc_tpool.c:400`).
On a bounded pool, calling `fc_parallel_for` from a worker of that
same pool can deadlock when the queue is full, because the worker
blocks waiting for a slot only workers can free
(`include/framecore/fc_thread.h:82`). Use a different pool or an
unbounded one for nested parallel work.

Threads, mutexes and condition variables from `fc_thread.h` follow the
usual contract. A mutex is for concurrent lock and unlock from many
threads. `fc_thread_destroy` is for joined or never-started threads
only (`include/framecore/fc_thread.h:16`). Destroying a locked mutex
or signalling a condition whose mutex nobody holds is a caller error.

## Practical rules

Do:

- Publish an image, audio buffer or container to worker threads with
  thread create, pool submit or another happens-before edge, and join
  or wait before reading results or destroying the object.
- Share one source image or audio buffer across threads for reads
  only, and give each thread its own output.
- Clone an image or buffer when a thread needs mutable ownership.
- Run `fc_parallel_for` callbacks that write only inside their
  `[begin, end)` range.
- Set log level, log file and SIMD backend before spawning threads.
- Use `fc_tpool_cancel_pending` to drop queued work, and poll your
  own atomic flag from running tasks that should stop early.
- Call `fc_tpool_destroy` to drain queued work at a quiet point,
  when no other thread will touch the pool again.
- Call decoders concurrently on distinct output slots. Every decoder
  that returns a fresh image or audio buffer writes only into that
  new object and reads its input bytes.

Do not:

- Share one `fc_image_t` or `fc_audio_buffer_t` between writer and
  reader threads without your own lock around the writer calls.
  Remember `fc_image_fill` writes despite its `const` parameter.
- Call two in-place adjusts, flips or composites on the same image
  from two threads at once, even on supposedly separate regions.
  High-level filters read neighbours, so regions are not disjoint.
- Append to one `fc_buffer_t` from two threads, or read from one
  `fc_reader_t` cursor in two threads.
- Close a container, destroy an image or buffer, or shut down the
  default pool while another thread may still be using it.
- Change log level or log file, or force a SIMD backend, in the
  middle of concurrent work and expect a clean cutoff.
- Call `fc_tpool_wait` from a pool worker, or nest `fc_parallel_for`
  on the same bounded pool from its own worker.
- Assume `fc_mem_get_stats` fields agree with each other in one
  snapshot taken during concurrent allocation.
- Log from a signal handler. `fc_log_write` calls `fprintf`,
  `vfprintf` and `flockfile`, none of which are async-signal-safe.

## Header by header

Classes use the three words defined at the top. Mixed headers name
the exception in the notes.

| Header | Class | Notes |
| --- | --- | --- |
| `fc_aac.h` | Stateless pure | Decode and probe read input bytes, write a fresh buffer or info. |
| `fc_alloc.h` | Mixed | `fc_mem_*` counters are atomic and safe from any thread. Arena and pool are instance-confined. Stats reset wants a quiet moment. Custom allocator callbacks must tolerate concurrent calls. |
| `fc_audio.h` | Instance-confined | Reads shareable with no writer. `fc_audio_set_sample_f32` writes samples. |
| `fc_audio_ops.h` | Instance-confined | Gain, volume, pan, fades and mix write in place. Resample reads source, writes new buffer. |
| `fc_av1.h` | Stateless pure | Probe parses a header. Decode currently returns `FC_ERR_UNSUPPORTED`. |
| `fc_avi.h` | Stateless pure | Writer reads frames, writes the given path. Keep paths distinct across threads. |
| `fc_bmp.h` | Stateless pure | Decode writes fresh image. Encode reads image, writes caller buffer. |
| `fc_buffer.h` | Instance-confined | Buffer appends reallocate. Reader cursor advances on reads. |
| `fc_checked.h` | Stateless pure | Arithmetic on values only. |
| `fc_color.h` | Stateless pure | Pixel math into caller out structs. |
| `fc_cpu.h` | Global-config | Features are `call_once` cached and read-only. Backend override is atomic. Set it at startup. |
| `fc_deflate.h` | Stateless pure | CRC and Adler are pure. Decompress and compress write a caller `fc_buffer_t`, which stays confined. |
| `fc_device.h` | Stateless pure | Enumerate and name queries write caller outputs only. |
| `fc_error.h` | Stateless pure | `fc_status_str` returns string literals. |
| `fc_fft.h` | Stateless pure | Reads `in`, writes `out`. They may alias only when they are the same array (`include/framecore/fc_fft.h:14`). |
| `fc_filter.h` | Instance-confined | Most functions read source, write new image. Brightness, saturation and alpha composite modify their image argument. |
| `fc_flac.h` | Stateless pure | Decode and probe read input bytes, write fresh outputs. |
| `fc_h264.h` | Stateless pure | Declared decode and probe signatures. No implementation file was present in `src/` at the time of writing, so treat H.264 decode as not landed. |
| `fc_h265.h` | Stateless pure | Probe parses headers. Decode currently returns `FC_ERR_UNSUPPORTED`. |
| `fc_image.h` | Instance-confined | Reads shareable with no writer. Fill, set-pixel and destroy write or free. |
| `fc_jpeg.h` | Stateless pure | Decode writes fresh image. Encode reads image, writes caller buffer. |
| `fc_log.h` | Global-config | Setters are plain stores for before threads start. Writes serialize per call on POSIX only. |
| `fc_mp3.h` | Stateless pure | Decode and probe read input bytes, write fresh outputs. |
| `fc_png.h` | Stateless pure | Decode writes fresh image. Encode reads image, writes caller buffer. |
| `fc_ppm.h` | Stateless pure | Decode writes fresh image. Encode reads image, writes caller buffer. |
| `fc_thread.h` | Mixed | Thread, mutex, cond and pool submit are built for concurrent callers. Pool destroy and default-pool shutdown need a quiet point. |
| `fc_transform.h` | Instance-confined | Crop, flip, rotate and resize write new images. The two `_inplace` flips modify their image. |
| `fc_video.h` | Instance-confined | Container is read-only after open. Concurrent extracts need distinct outputs and no concurrent close. |
| `fc_vp8.h` | Stateless pure | Probe parses a header. Decode currently returns `FC_ERR_UNSUPPORTED`. |
| `fc_vp9.h` | Stateless pure | Probe parses a header. Decode currently returns `FC_ERR_UNSUPPORTED`. |
| `fc_wav.h` | Stateless pure | Decode and probe read input bytes. Encode reads buffer, writes caller buffer or file. |
| `framecore.hpp` | Instance-confined | C++ RAII handles follow the C rules for the wrapped object. Moving a handle is single-threaded work. |
