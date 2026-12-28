#include "framecore/fc_thread.h"

#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"

#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>

/* Portable fixed-size thread pool on top of fc_thread/fc_mutex/fc_cond.
   - fc_tpool_destroy drains queued work: workers exit only when the
     queue is empty AND stopping is set.
   - fc_tpool_wait must be called from a non-worker thread; calling it
     from a task deadlocks by construction (the caller is itself counted
     as running work).
   - All pool-internal fc_mem_alloc/fc_mem_free calls for queue nodes
     happen under the pool mutex (submit takes a node from the bounded
     cache or allocates under it, finished and cancelled nodes go back
     to the cache under it, destroy frees the remainder after
     joining), so pool bookkeeping never races itself. The fc_mem
     statistics counters are atomic (see fc_alloc.c), so concurrent
     fc_mem_* calls from several producer threads are safe as well. */

#define FC_TPOOL_MAX_WORKERS ((size_t)256)
/* Cap on recycled queue nodes kept per pool. A finished or cancelled
 * node goes on the cache only below this count; past it the node is
 * freed instead, so a burst of submissions cannot pin memory. */
#define FC_TPOOL_NODE_CACHE_MAX ((size_t)256)

typedef struct fc_task_node {
    fc_task_fn fn;
    void *arg;
    struct fc_task_node *next;
} fc_task_node_t;

struct fc_tpool {
    fc_mutex_t *mutex;
    fc_cond_t *work_cond;
    fc_cond_t *done_cond;
    fc_cond_t *not_full_cond;
    fc_task_node_t *head;
    fc_task_node_t *tail;
    fc_task_node_t *free_nodes; /* bounded cache of reusable nodes */
    size_t free_count;          /* nodes currently in free_nodes */
    fc_thread_t **workers;
    size_t worker_count;
    size_t pending; /* queued + running */
    size_t queued_count; /* queued only (not yet running) */
    size_t capacity; /* 0 = unbounded */
    size_t cancel_generation; /* bumped by cancel_pending to fail blocked submitters */
    size_t blocked_submitters; /* threads waiting on not_full_cond (mutex-held count) */
    size_t waiters; /* threads inside fc_tpool_wait (mutex-held count) */
    int stopping;
};

static size_t fc_ceil_div(size_t value, size_t divisor)
{
    return value / divisor + ((value % divisor) != 0 ? (size_t)1 : (size_t)0);
}

/* Requires pool->mutex held. Sends a finished or cancelled node back
 * to the bounded cache for the next submit, or frees it when the
 * cache is full. A node enters the cache only when no task can still
 * be executing from it: workers copy fn and arg out under the mutex
 * before running the task and recycle the node only after the task
 * returns and the mutex is held again, and cancel_pending touches
 * queued nodes only. Every cache access sits under pool->mutex, and
 * destroy frees the cache after all workers are joined, so a cached
 * node is never read or written concurrently. */
static void fc_tpool_recycle_node_locked(fc_tpool_t *pool, fc_task_node_t *node)
{
    if (pool->free_count < FC_TPOOL_NODE_CACHE_MAX) {
        node->next = pool->free_nodes;
        pool->free_nodes = node;
        pool->free_count += 1;
    } else {
        fc_mem_free(NULL, node);
    }
}

/* Requires pool->mutex held. */
static void fc_tpool_recycle_list_locked(fc_tpool_t *pool, fc_task_node_t *head)
{
    while (head != NULL) {
        fc_task_node_t *next = head->next;

        fc_tpool_recycle_node_locked(pool, head);
        head = next;
    }
}

/* Requires pool->mutex held. Pops a cached node when one is free,
 * otherwise allocates. The next reuse overwrites fn, arg, and next
 * before the node is queued, so stale fields never survive. */
static fc_task_node_t *fc_tpool_take_node_locked(fc_tpool_t *pool)
{
    fc_task_node_t *node = pool->free_nodes;

    if (node != NULL) {
        pool->free_nodes = node->next;
        pool->free_count -= 1;
        return node;
    }
    return (fc_task_node_t *)fc_mem_alloc(NULL, sizeof(*node));
}

static void fc_tpool_free_node_list(fc_task_node_t *head)
{
    while (head != NULL) {
        fc_task_node_t *next = head->next;

        fc_mem_free(NULL, head);
        head = next;
    }
}

/* Frees pool storage; all worker threads must already be joined. */
static void fc_tpool_release_storage(fc_tpool_t *pool)
{
    fc_tpool_free_node_list(pool->head);
    fc_tpool_free_node_list(pool->free_nodes);
    fc_cond_destroy(pool->work_cond);
    fc_cond_destroy(pool->done_cond);
    fc_cond_destroy(pool->not_full_cond);
    fc_mutex_destroy(pool->mutex);
    fc_mem_free(NULL, (void *)pool->workers);
    fc_mem_free(NULL, pool);
}

/* Sets stopping, wakes workers and joins/destroys the first `started`. */
static void fc_tpool_stop_and_join(fc_tpool_t *pool, size_t started)
{
    size_t i = 0;

    if (pool->mutex != NULL) {
        fc_mutex_lock(pool->mutex);
        pool->stopping = 1;
        (void)fc_cond_broadcast(pool->work_cond);
        (void)fc_cond_broadcast(pool->not_full_cond);
        /* Wake waiters too: they recheck pending and re-wait while work
           drains, and exit once pending reaches 0. */
        (void)fc_cond_broadcast(pool->done_cond);
        fc_mutex_unlock(pool->mutex);
    }
    for (i = 0; i < started; i++) {
        (void)fc_thread_join(pool->workers[i]);
        fc_thread_destroy(pool->workers[i]);
        pool->workers[i] = NULL;
    }
}

static int fc_tpool_worker_main(void *arg)
{
    fc_tpool_t *pool = (fc_tpool_t *)arg;

    fc_mutex_lock(pool->mutex);
    for (;;) {
        fc_task_node_t *node = NULL;
        fc_task_fn fn = NULL;
        void *task_arg = NULL;

        while (pool->head == NULL && !pool->stopping) {
            (void)fc_cond_wait(pool->work_cond, pool->mutex);
        }
        if (pool->head == NULL) {
            break; /* stopping and queue drained */
        }
        node = pool->head;
        pool->head = node->next;
        if (pool->head == NULL) {
            pool->tail = NULL;
        }
        if (pool->queued_count > 0) {
            pool->queued_count -= 1;
        }
        fn = node->fn;
        task_arg = node->arg;
        /* A queue slot just freed: wake one blocked bounded submitter.
           One signal per dequeue is sufficient here (unlike done_cond):
           exactly one slot becomes available, the woken submitter
           rechecks queued_count under the mutex and re-waits if another
           producer took the slot first, and the next dequeue signals
           again. Cancel/destroy, which free every slot at once or fail
           every submitter, broadcast instead (see below). */
        if (pool->capacity > 0) {
            (void)fc_cond_signal(pool->not_full_cond);
        }
        fc_mutex_unlock(pool->mutex);
        fn(task_arg);
        fc_mutex_lock(pool->mutex);
        fc_tpool_recycle_node_locked(pool, node);
        pool->pending -= 1;
        if (pool->pending == 0) {
            /* Broadcast, not signal: several threads may wait in
               fc_tpool_wait/parallel_for on this pool. A single signal
               would wake one waiter, which returns, while the others
               stay asleep with pending==0 and no further transition to
               wake them (lost wakeup). */
            (void)fc_cond_broadcast(pool->done_cond);
        }
    }
    fc_mutex_unlock(pool->mutex);
    return 0;
}

fc_status_t fc_tpool_create_bounded(size_t workers, size_t capacity, fc_tpool_t **out)
{
    fc_tpool_t *pool = NULL;
    fc_status_t status = FC_OK;
    size_t started = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (workers == 0) {
        workers = fc_thread_hardware_concurrency();
    }
    if (workers > FC_TPOOL_MAX_WORKERS) {
        workers = FC_TPOOL_MAX_WORKERS;
    }
    pool = (fc_tpool_t *)fc_mem_calloc(NULL, 1, sizeof(*pool));
    if (pool == NULL) {
        return FC_ERR_OOM;
    }
    status = fc_mutex_create(&pool->mutex);
    if (status == FC_OK) {
        status = fc_cond_create(&pool->work_cond);
    }
    if (status == FC_OK) {
        status = fc_cond_create(&pool->done_cond);
    }
    if (status == FC_OK) {
        status = fc_cond_create(&pool->not_full_cond);
    }
    pool->capacity = capacity;
    if (status == FC_OK) {
        pool->workers =
            (fc_thread_t **)fc_mem_calloc(NULL, workers, sizeof(fc_thread_t *));
        if (pool->workers == NULL) {
            status = FC_ERR_OOM;
        }
    }
    if (status == FC_OK) {
        pool->worker_count = workers;
        for (size_t i = 0; i < workers; i++) {
            status = fc_thread_create(&pool->workers[i], fc_tpool_worker_main, pool);
            if (status != FC_OK) {
                break;
            }
            started += 1;
        }
    }
    if (status != FC_OK) {
        fc_tpool_stop_and_join(pool, started);
        fc_tpool_release_storage(pool);
        return status;
    }
    *out = pool;
    return FC_OK;
}

fc_status_t fc_tpool_create(size_t workers, fc_tpool_t **out)
{
    return fc_tpool_create_bounded(workers, 0, out);
}

static fc_status_t fc_tpool_submit_common(fc_tpool_t *pool, fc_task_fn fn, void *arg,
                                           int blocking)
{
    fc_task_node_t *node = NULL;
    size_t generation = 0;
    int blocked_counted = 0;

    if (pool == NULL || fn == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    fc_mutex_lock(pool->mutex);
    if (pool->stopping) {
        fc_mutex_unlock(pool->mutex);
        return FC_ERR_INVALID_ARG;
    }
    generation = pool->cancel_generation;
    if (pool->capacity > 0 && pool->queued_count >= pool->capacity) {
        if (!blocking) {
            fc_mutex_unlock(pool->mutex);
            return FC_ERR_BOUNDS;
        }
        while (!pool->stopping && pool->cancel_generation == generation &&
               pool->queued_count >= pool->capacity) {
            /* Register before the first wait so fc_tpool_destroy can
               delay freeing the mutex/conds until this thread has
               reacquired the mutex, decremented, and left. */
            if (!blocked_counted) {
                pool->blocked_submitters += 1;
                blocked_counted = 1;
            }
            (void)fc_cond_wait(pool->not_full_cond, pool->mutex);
        }
        if (blocked_counted) {
            pool->blocked_submitters -= 1;
            if (pool->blocked_submitters == 0 && pool->waiters == 0) {
                /* Release a destroyer waiting for the counts to drain. */
                (void)fc_cond_broadcast(pool->done_cond);
            }
        }
        /* Woken because stopping began or cancel_pending bumped the
           generation while this submit was blocked: do not queue. A
           stopping pool is only reached here via that wait, since the
           entry check above already rejected stopping pools. */
        if (pool->stopping || pool->cancel_generation != generation) {
            fc_mutex_unlock(pool->mutex);
            return FC_ERR_CANCELED;
        }
    }
    node = fc_tpool_take_node_locked(pool);
    if (node == NULL) {
        fc_mutex_unlock(pool->mutex);
        return FC_ERR_OOM;
    }
    node->fn = fn;
    node->arg = arg;
    node->next = NULL;
    if (pool->tail != NULL) {
        pool->tail->next = node;
    } else {
        pool->head = node;
    }
    pool->tail = node;
    pool->pending += 1;
    pool->queued_count += 1;
    /* One signal per queued task: a worker that wakes to find the task
       already taken by another worker simply re-waits, and a worker
       that finishes a task rechecks head under the mutex before
       waiting, so no wakeup is lost. */
    (void)fc_cond_signal(pool->work_cond);
    fc_mutex_unlock(pool->mutex);
    return FC_OK;
}

fc_status_t fc_tpool_submit(fc_tpool_t *pool, fc_task_fn fn, void *arg)
{
    return fc_tpool_submit_common(pool, fn, arg, 1);
}

fc_status_t fc_tpool_try_submit(fc_tpool_t *pool, fc_task_fn fn, void *arg)
{
    return fc_tpool_submit_common(pool, fn, arg, 0);
}

size_t fc_tpool_cancel_pending(fc_tpool_t *pool)
{
    fc_task_node_t *dropped = NULL;
    size_t dropped_count = 0;

    if (pool == NULL) {
        return 0;
    }
    fc_mutex_lock(pool->mutex);
    dropped = pool->head;
    dropped_count = pool->queued_count;
    pool->head = NULL;
    pool->tail = NULL;
    pool->queued_count = 0;
    if (pool->pending >= dropped_count) {
        pool->pending -= dropped_count;
    } else {
        pool->pending = 0;
    }
    /* Fail submitters blocked on a full queue (they observe the new
       generation and return FC_ERR_CANCELED without queueing), then
       wake them; running tasks are unaffected. Future submitters
       capture the new generation and are unaffected. */
    pool->cancel_generation += 1;
    fc_tpool_recycle_list_locked(pool, dropped);
    if (pool->pending == 0) {
        /* Broadcast as in worker_main: every waiter must wake. */
        (void)fc_cond_broadcast(pool->done_cond);
    }
    (void)fc_cond_broadcast(pool->not_full_cond);
    fc_mutex_unlock(pool->mutex);
    return dropped_count;
}

void fc_tpool_wait(fc_tpool_t *pool)
{
    if (pool == NULL) {
        return;
    }
    fc_mutex_lock(pool->mutex);
    /* Register for the whole call (under the mutex) so a concurrent
       destroyer delays freeing the sync primitives until this thread
       has left; see fc_tpool_destroy. */
    pool->waiters += 1;
    while (pool->pending > 0) {
        (void)fc_cond_wait(pool->done_cond, pool->mutex);
    }
    pool->waiters -= 1;
    if (pool->waiters == 0 && pool->blocked_submitters == 0) {
        /* Release a destroyer waiting for the counts to drain. */
        (void)fc_cond_broadcast(pool->done_cond);
    }
    fc_mutex_unlock(pool->mutex);
}

void fc_tpool_destroy(fc_tpool_t *pool)
{
    if (pool == NULL) {
        return;
    }
    /* Workers drain the queue before observing stopping with an empty
       queue, so queued work always runs to completion here.
       stop_and_join sets stopping and broadcasts work/not_full/done:
       blocked submitters wake, reacquire the still-alive mutex, return
       FC_ERR_CANCELED, and unregister; waiters wake, recheck pending,
       and exit once the drain reaches 0. Only after the workers are
       joined does this thread wait (on done_cond, still alive) until
       both counts reach 0, so no thread can reacquire a mutex or cond
       that is being destroyed. Each departing submitter/waiter
       broadcasts done_cond when both counts hit 0. A submit/wait that
       acquires the mutex before this final check and observes stopping
       returns FC_ERR_INVALID_ARG / returns without touching the pool
       after unlocking; beginning a call on a pool whose destroy has
       already freed it remains a caller error (dangling pointer). */
    fc_tpool_stop_and_join(pool, pool->worker_count);
    if (pool->mutex != NULL) {
        fc_mutex_lock(pool->mutex);
        while (pool->blocked_submitters > 0 || pool->waiters > 0) {
            (void)fc_cond_wait(pool->done_cond, pool->mutex);
        }
        fc_mutex_unlock(pool->mutex);
    }
    fc_tpool_release_storage(pool);
}

size_t fc_tpool_workers(const fc_tpool_t *pool)
{
    if (pool == NULL) {
        return 0;
    }
    return pool->worker_count;
}

/* Shared default pool. Creation races are settled with one CAS on the
 * pointer: every racer may build a pool, the first store wins, and
 * losers destroy their pool and use the winner. Shutdown swaps the
 * pointer out and destroys, so the next call recreates. Shutdown must
 * not run concurrently with other users of the default pool. */
static _Atomic(fc_tpool_t *) g_default_pool; /* static storage: zero-initialized to NULL */

fc_tpool_t *fc_tpool_default(void)
{
    fc_tpool_t *pool = atomic_load(&g_default_pool);
    fc_tpool_t *expected = NULL;
    size_t workers = 0;

    if (pool != NULL) {
        return pool;
    }
    workers = fc_thread_hardware_concurrency();
    if (workers == 0) {
        workers = 1;
    }
    pool = NULL;
    if (fc_tpool_create(workers, &pool) != FC_OK || pool == NULL) {
        return NULL;
    }
    if (!atomic_compare_exchange_strong(&g_default_pool, &expected, pool)) {
        fc_tpool_destroy(pool);
        return expected;
    }
    return pool;
}

void fc_tpool_default_shutdown(void)
{
    fc_tpool_t *pool = atomic_exchange(&g_default_pool, NULL);

    if (pool != NULL) {
        fc_tpool_destroy(pool);
    }
}

typedef struct {
    fc_range_fn fn;
    void *ctx;
    size_t begin;
    size_t end;
} fc_range_task_t;

static void fc_range_task(void *arg)
{
    fc_range_task_t *task = (fc_range_task_t *)arg;

    task->fn(task->ctx, task->begin, task->end);
}

fc_status_t fc_parallel_for(fc_tpool_t *pool, size_t count, size_t grain,
                            fc_range_fn fn, void *ctx)
{
    fc_tpool_t *active = pool;
    fc_tpool_t *own_pool = NULL;
    fc_range_task_t *tasks = NULL;
    /* Stack fast path for the common small chunk count. The descriptors
       stay alive until fc_tpool_wait below returns, which is before this
       frame returns, so stack storage is safe here. */
    fc_range_task_t stack_desc[64];
    int tasks_on_heap = 0;
    size_t workers = 0;
    size_t cap = 0;
    size_t effective_grain = 0;
    size_t chunks = 0;
    size_t begin = 0;
    size_t i = 0;

    if (fn == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (count == 0) {
        return FC_OK;
    }
    if (grain == 0) {
        grain = 1;
    }
    if (active != NULL) {
        workers = fc_tpool_workers(active);
    } else {
        workers = fc_thread_hardware_concurrency();
    }
    if (workers == 0) {
        workers = 1;
    }
    if (workers > FC_TPOOL_MAX_WORKERS) {
        workers = FC_TPOOL_MAX_WORKERS;
    }
    /* Cap submitted tasks at workers*4 by enlarging the grain to a
       multiple of the requested grain. */
    cap = workers * 4;
    {
        size_t raw = fc_ceil_div(count, cap);

        if (raw <= grain) {
            effective_grain = grain;
        } else {
            size_t multiple = fc_ceil_div(raw, grain);

            if (multiple > SIZE_MAX / grain) {
                effective_grain = count;
            } else {
                effective_grain = multiple * grain;
            }
        }
    }
    chunks = fc_ceil_div(count, effective_grain);
    /* Descriptor array for all chunks: stack storage when the chunk
       count fits, heap otherwise. Either way it is filled by the caller
       thread before submission and dead after fc_tpool_wait, so no
       allocation happens on worker threads. Same ranges are submitted
       on both paths. */
    if (chunks <= (sizeof(stack_desc) / sizeof(stack_desc[0]))) {
        tasks = stack_desc;
    } else {
        tasks_on_heap = 1;
        tasks = (fc_range_task_t *)fc_mem_calloc(NULL, chunks, sizeof(*tasks));
        if (tasks == NULL) {
            fn(ctx, 0, count);
            return FC_OK;
        }
    }
    if (active == NULL) {
        /* Shared default pool first: creating and destroying a pool on
           every call made short parallel_for calls pay full spawn/join
           cost each time. The default pool is never destroyed here. */
        active = fc_tpool_default();
        if (active == NULL) {
            if (fc_tpool_create(0, &own_pool) != FC_OK) {
                fn(ctx, 0, count);
                if (tasks_on_heap) {
                    fc_mem_free(NULL, tasks);
                }
                return FC_OK; /* no pool available: run serially */
            }
            active = own_pool;
        }
        workers = fc_tpool_workers(active);
        (void)workers;
    }
    for (i = 0; i < chunks; i++) {
        size_t end = count;

        if (count - begin > effective_grain) {
            end = begin + effective_grain;
        }
        tasks[i].fn = fn;
        tasks[i].ctx = ctx;
        tasks[i].begin = begin;
        tasks[i].end = end;
        if (fc_tpool_submit(active, fc_range_task, &tasks[i]) != FC_OK) {
            fc_range_task(&tasks[i]); /* not queued: run inline */
        }
        begin = end;
    }
    fc_tpool_wait(active);
    if (tasks_on_heap) {
        fc_mem_free(NULL, tasks);
    }
    if (own_pool != NULL) {
        fc_tpool_destroy(own_pool);
    }
    return FC_OK;
}
