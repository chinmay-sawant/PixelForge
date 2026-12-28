#pragma once
#include <stddef.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

size_t fc_thread_hardware_concurrency(void);

/* Minimal portable thread wrapper. The thread function return value is
   ignored; report results through arg. */
typedef struct fc_thread fc_thread_t;
typedef int (*fc_thread_fn)(void *arg);
fc_status_t fc_thread_create(fc_thread_t **out, fc_thread_fn fn, void *arg);
fc_status_t fc_thread_join(fc_thread_t *thread);
void fc_thread_destroy(fc_thread_t *thread); /* joined or never started only; NULL-safe */

typedef struct fc_mutex fc_mutex_t;
fc_status_t fc_mutex_create(fc_mutex_t **out);
void fc_mutex_lock(fc_mutex_t *mutex);
void fc_mutex_unlock(fc_mutex_t *mutex);
void fc_mutex_destroy(fc_mutex_t *mutex); /* NULL-safe */

typedef struct fc_cond fc_cond_t;
fc_status_t fc_cond_create(fc_cond_t **out);
fc_status_t fc_cond_wait(fc_cond_t *cond, fc_mutex_t *mutex);
fc_status_t fc_cond_signal(fc_cond_t *cond);
fc_status_t fc_cond_broadcast(fc_cond_t *cond);
void fc_cond_destroy(fc_cond_t *cond); /* NULL-safe */

/* Fixed-size worker pool with an unbounded task queue. */
typedef struct fc_tpool fc_tpool_t;
typedef void (*fc_task_fn)(void *arg);
fc_status_t fc_tpool_create(size_t workers, fc_tpool_t **out); /* workers 0 = hardware concurrency */
fc_status_t fc_tpool_submit(fc_tpool_t *pool, fc_task_fn fn, void *arg);
void fc_tpool_wait(fc_tpool_t *pool); /* returns when the queue is empty and no task is running */
void fc_tpool_destroy(fc_tpool_t *pool); /* drains queued work first, then stops
    workers; releases threads already blocked in submit (FC_ERR_CANCELED) or
    wait before freeing pool storage; NULL-safe */
size_t fc_tpool_workers(const fc_tpool_t *pool);

/* Bounded pool: fc_tpool_submit blocks while `capacity` tasks are already
   queued, until a worker frees a slot. If a blocked submit is woken by
   fc_tpool_cancel_pending() or by destroy beginning, it returns
   FC_ERR_CANCELED and its task is not queued; submitting to a pool that is
   already stopping returns FC_ERR_INVALID_ARG. capacity 0 means unbounded
   (the same as fc_tpool_create); fc_tpool_create is create_bounded with
   capacity 0. fc_tpool_create_bounded with workers 0 uses hardware
   concurrency. */
fc_status_t fc_tpool_create_bounded(size_t workers, size_t capacity, fc_tpool_t **out);
/* Never blocks; returns FC_ERR_BOUNDS when a bounded pool's queue is full
   (unbounded pools never return FC_ERR_BOUNDS). */
fc_status_t fc_tpool_try_submit(fc_tpool_t *pool, fc_task_fn fn, void *arg);
/* Removes every queued (not yet running) task. Returns how many were dropped. Dropped tasks never run and their arg ownership stays with the submitter. */
size_t fc_tpool_cancel_pending(fc_tpool_t *pool);
/* Cancellation is queue-only: tasks already running are unaffected.
   Cooperative tasks that want to honour cancellation should poll their
   own _Atomic flag (passed via arg) and return early when it is set;
   fc_tpool_cancel_pending does not set any task-visible flag and cannot
   interrupt a running task. Cancelling also wakes submitters blocked in
   fc_tpool_submit on a full bounded pool with FC_ERR_CANCELED (their
   tasks are not queued); submits made after cancel_pending returns are
   unaffected and may succeed normally. */

/* Lazily created shared pool (workers = hardware concurrency, min 1).
   Callers never destroy the returned pool; it lives until
   fc_tpool_default_shutdown() or process exit. Returns NULL if creation
   fails. Not called automatically at exit, so the OS reclaims it when
   the process ends; tests and CLIs may shut it down explicitly. */
fc_tpool_t *fc_tpool_default(void);

/* Destroys the shared pool. Optional, for tests/CLIs at exit. Safe to
   call when the pool was never created, and safe to call repeatedly.
   Must not run concurrently with other users of the default pool; a
   later fc_tpool_default() creates a fresh pool. */
void fc_tpool_default_shutdown(void);

/* Splits [0, count) into grain-sized ranges and runs fn(ctx, begin, end) for
   each. pool may be NULL, in which case the shared default pool is used
   when available (fc_tpool_default()), otherwise a temporary pool is
   created, or the call runs serially if that also fails. Ranges of one
   call must not overlap; fn must be safe to run concurrently on disjoint
   ranges.
   On a bounded pool, chunk submission applies backpressure: the calling
   thread blocks while the queue is full until workers make room, which
   is the intended producer-consumer behaviour. Calling fc_parallel_for
   from a worker of the same bounded pool can deadlock when the queue is
   full, because that worker-thread submitter blocks waiting for a slot
   that only pool workers can free; use a different (or unbounded) pool
   in that case. */
typedef void (*fc_range_fn)(void *ctx, size_t begin, size_t end);
fc_status_t fc_parallel_for(fc_tpool_t *pool, size_t count, size_t grain,
                            fc_range_fn fn, void *ctx);

#ifdef __cplusplus
}
#endif
