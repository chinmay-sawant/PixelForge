#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

#if defined(__unix__) || defined(__APPLE__)
#include <sched.h>
#define FC_TEST_YIELD sched_yield()
#else
#define FC_TEST_YIELD ((void)0)
#endif

#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"
#include "framecore/fc_thread.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                        \
    do {                                                                        \
        g_checks++;                                                             \
        if (cond) {                                                             \
            printf("PASS: %s\n", (msg));                                        \
        } else {                                                                \
            g_failures++;                                                       \
            printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);            \
        }                                                                       \
    } while (0)

static void atomic_increment_task(void *arg)
{
    _Atomic int *counter = (_Atomic int *)arg;

    (void)atomic_fetch_add(counter, 1);
}

static int wait_for_flag(_Atomic int *flag, int expected)
{
    size_t i = 0;

    for (i = 0; i < 2000000; i++) {
        if (atomic_load(flag) == expected) {
            return 1;
        }
        FC_TEST_YIELD;
    }
    return atomic_load(flag) == expected;
}

/* Gate: a task that signals it is running, then blocks until released.
   entered/released are protected by mutex; counter is atomic. */
typedef struct {
    fc_mutex_t *mutex;
    fc_cond_t *cond;
    int entered;
    int released;
    _Atomic int *counter;
} gate_t;

static int gate_init(gate_t *gate, _Atomic int *counter)
{
    gate->mutex = NULL;
    gate->cond = NULL;
    gate->entered = 0;
    gate->released = 0;
    gate->counter = counter;
    if (fc_mutex_create(&gate->mutex) != FC_OK) {
        return 0;
    }
    if (fc_cond_create(&gate->cond) != FC_OK) {
        fc_mutex_destroy(gate->mutex);
        gate->mutex = NULL;
        return 0;
    }
    return 1;
}

static void gate_wait_entered(gate_t *gate)
{
    fc_mutex_lock(gate->mutex);
    while (!gate->entered) {
        (void)fc_cond_wait(gate->cond, gate->mutex);
    }
    fc_mutex_unlock(gate->mutex);
}

static void gate_release(gate_t *gate)
{
    fc_mutex_lock(gate->mutex);
    gate->released = 1;
    (void)fc_cond_broadcast(gate->cond);
    fc_mutex_unlock(gate->mutex);
}

static void gate_destroy(gate_t *gate)
{
    fc_cond_destroy(gate->cond);
    fc_mutex_destroy(gate->mutex);
    gate->cond = NULL;
    gate->mutex = NULL;
}

static void gated_task(void *arg)
{
    gate_t *gate = (gate_t *)arg;

    fc_mutex_lock(gate->mutex);
    gate->entered = 1;
    (void)fc_cond_signal(gate->cond);
    while (!gate->released) {
        (void)fc_cond_wait(gate->cond, gate->mutex);
    }
    fc_mutex_unlock(gate->mutex);
    if (gate->counter != NULL) {
        (void)atomic_fetch_add(gate->counter, 1);
    }
}

/* ---- NULL / edge cases ---- */

static void test_edges(void)
{
    _Atomic int counter;
    fc_tpool_t *pool = NULL;

    atomic_init(&counter, 0);
    CHECK(fc_tpool_cancel_pending(NULL) == 0, "cancel_pending NULL pool returns 0");
    CHECK(fc_tpool_try_submit(NULL, atomic_increment_task, &counter) == FC_ERR_INVALID_ARG,
          "try_submit NULL pool rejected");
    CHECK(strcmp(fc_status_str(FC_ERR_CANCELED), "cancelled") == 0,
          "FC_ERR_CANCELED string is cancelled");
    CHECK(fc_tpool_create_bounded(1, 1, NULL) == FC_ERR_INVALID_ARG,
          "create_bounded NULL out rejected");
    CHECK(fc_tpool_create_bounded(0, 4, &pool) == FC_OK && pool != NULL,
          "create_bounded 0 workers creates pool");
    CHECK(fc_tpool_workers(pool) >= 1, "create_bounded 0 workers uses hardware concurrency");
    CHECK(fc_tpool_try_submit(pool, NULL, NULL) == FC_ERR_INVALID_ARG,
          "try_submit NULL fn rejected");
    CHECK(fc_tpool_try_submit(pool, atomic_increment_task, &counter) == FC_OK,
          "try_submit on non-full bounded pool succeeds");
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == 1, "try_submit task ran");
    CHECK(fc_tpool_cancel_pending(pool) == 0, "cancel_pending on empty pool returns 0");
    fc_tpool_destroy(pool);
}

/* ---- bounded pipeline: blocking submit as backpressure ---- */

typedef struct {
    fc_tpool_t *pool;
    _Atomic int *counter;
    int submits;
    int submitted_ok;
    fc_status_t last_status;
} pipeline_producer_t;

static int pipeline_producer_thread(void *arg)
{
    pipeline_producer_t *data = (pipeline_producer_t *)arg;
    int i = 0;

    for (i = 0; i < data->submits; i++) {
        fc_status_t status = fc_tpool_submit(data->pool, atomic_increment_task, data->counter);

        data->last_status = status;
        if (status == FC_OK) {
            data->submitted_ok++;
        }
    }
    return 0;
}

static void test_bounded_pipeline(void)
{
    _Atomic int counter;
    fc_tpool_t *pool = NULL;
    fc_thread_t *thread = NULL;
    pipeline_producer_t producer;

    atomic_init(&counter, 0);
    CHECK(fc_tpool_create_bounded(2, 4, &pool) == FC_OK && pool != NULL,
          "bounded pipeline pool create");
    CHECK(fc_tpool_workers(pool) == 2, "bounded pipeline workers == 2");
    producer.pool = pool;
    producer.counter = &counter;
    producer.submits = 1000;
    producer.submitted_ok = 0;
    producer.last_status = FC_OK;
    /* The producer blocks inside submit whenever 4 tasks are queued and
       resumes as the 2 workers dequeue them. */
    CHECK(fc_thread_create(&thread, pipeline_producer_thread, &producer) == FC_OK,
          "bounded pipeline producer created");
    CHECK(fc_thread_join(thread) == FC_OK, "bounded pipeline producer joined");
    fc_thread_destroy(thread);
    CHECK(producer.submitted_ok == 1000, "bounded pipeline producer submitted 1000 tasks");
    CHECK(producer.last_status == FC_OK, "bounded pipeline producer last submit OK");
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == 1000, "bounded pipeline ran all 1000 tasks after wait");
    fc_tpool_destroy(pool);
}

/* ---- try_submit on a full bounded pool ---- */

static void test_try_submit_full(void)
{
    _Atomic int counter;
    fc_tpool_t *pool = NULL;
    gate_t gate;

    atomic_init(&counter, 0);
    CHECK(gate_init(&gate, &counter), "try_submit gate init");
    CHECK(fc_tpool_create_bounded(1, 1, &pool) == FC_OK && pool != NULL,
          "try_submit pool create");
    CHECK(fc_tpool_submit(pool, gated_task, &gate) == FC_OK, "try_submit gated task submitted");
    gate_wait_entered(&gate); /* worker occupied, queue empty */
    CHECK(fc_tpool_try_submit(pool, atomic_increment_task, &counter) == FC_OK,
          "try_submit queues one task on occupied worker");
    CHECK(fc_tpool_try_submit(pool, atomic_increment_task, &counter) == FC_ERR_BOUNDS,
          "try_submit on full queue returns FC_ERR_BOUNDS");
    gate_release(&gate);
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == 2, "try_submit gated + queued tasks both ran");
    fc_tpool_destroy(pool);
    gate_destroy(&gate);
}

/* ---- cancel_pending drops queued work only ---- */

static void test_cancel_pending(void)
{
    _Atomic int counter;
    _Atomic int queued[5];
    fc_tpool_t *pool = NULL;
    gate_t gate;
    int i = 0;
    int submitted = 0;
    int untouched = 1;

    atomic_init(&counter, 0);
    for (i = 0; i < 5; i++) {
        atomic_init(&queued[i], 0);
    }
    CHECK(gate_init(&gate, &counter), "cancel gate init");
    CHECK(fc_tpool_create_bounded(1, 16, &pool) == FC_OK && pool != NULL,
          "cancel pool create");
    CHECK(fc_tpool_submit(pool, gated_task, &gate) == FC_OK, "cancel gated task submitted");
    gate_wait_entered(&gate); /* worker occupied, nothing else can run yet */
    for (i = 0; i < 5; i++) {
        if (fc_tpool_submit(pool, atomic_increment_task, &queued[i]) == FC_OK) {
            submitted++;
        }
    }
    CHECK(submitted == 5, "cancel queued 5 tasks behind gated worker");
    CHECK(fc_tpool_cancel_pending(pool) == 5, "cancel_pending dropped 5 queued tasks");
    CHECK(fc_tpool_cancel_pending(pool) == 0, "cancel_pending second call drops 0");
    gate_release(&gate);
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == 1, "cancel only the running gated task ran");
    for (i = 0; i < 5; i++) {
        if (atomic_load(&queued[i]) != 0) {
            untouched = 0;
        }
    }
    CHECK(untouched, "cancelled tasks never ran (args untouched)");
    fc_tpool_destroy(pool);
    gate_destroy(&gate);
}

/* ---- a submitter blocked on a full queue is cancelled by cancel_pending ---- */

typedef struct {
    fc_tpool_t *pool;
    _Atomic int *counter;
    _Atomic int started;
    _Atomic int finished;
    fc_status_t status;
} blocked_producer_t;

static int blocked_producer_thread(void *arg)
{
    blocked_producer_t *data = (blocked_producer_t *)arg;

    atomic_store(&data->started, 1);
    data->status = fc_tpool_submit(data->pool, atomic_increment_task, data->counter);
    atomic_store(&data->finished, 1);
    return 0;
}

static void test_blocked_submitter_cancelled(void)
{
    _Atomic int counter;
    fc_tpool_t *pool = NULL;
    fc_thread_t *thread = NULL;
    blocked_producer_t producer;
    gate_t gate;
    int i = 0;

    atomic_init(&counter, 0);
    CHECK(gate_init(&gate, &counter), "blocked-submitter gate init");
    CHECK(fc_tpool_create_bounded(1, 2, &pool) == FC_OK && pool != NULL,
          "blocked-submitter pool create");
    CHECK(fc_tpool_submit(pool, gated_task, &gate) == FC_OK,
          "blocked-submitter gated task submitted");
    gate_wait_entered(&gate);
    for (i = 0; i < 2; i++) {
        (void)fc_tpool_submit(pool, atomic_increment_task, &counter);
    } /* queue now full (capacity 2) behind the gated worker */

    producer.pool = pool;
    producer.counter = &counter;
    atomic_init(&producer.started, 0);
    atomic_init(&producer.finished, 0);
    producer.status = FC_OK;
    CHECK(fc_thread_create(&thread, blocked_producer_thread, &producer) == FC_OK,
          "blocked producer created");
    CHECK(wait_for_flag(&producer.started, 1), "blocked producer started");
    /* Yield repeatedly so the producer reaches and blocks inside submit
       (there is no pool introspection to observe the block directly). */
    for (i = 0; i < 10000; i++) {
        FC_TEST_YIELD;
    }
    CHECK(atomic_load(&producer.finished) == 0, "producer still blocked before cancel");
    CHECK(fc_tpool_try_submit(pool, atomic_increment_task, &counter) == FC_ERR_BOUNDS,
          "queue still full before cancel");
    CHECK(fc_tpool_cancel_pending(pool) == 2, "cancel_pending dropped the 2 queued tasks");
    CHECK(wait_for_flag(&producer.finished, 1),
          "blocked producer unblocked by cancel_pending");
    gate_release(&gate);
    CHECK(fc_thread_join(thread) == FC_OK, "blocked producer joined");
    fc_thread_destroy(thread);
    CHECK(producer.status == FC_ERR_CANCELED,
          "blocked submit returned FC_ERR_CANCELED");
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == 1,
          "blocked submitter task not queued (only gated task ran)");
    fc_tpool_destroy(pool);
    gate_destroy(&gate);
}

/* ---- parallel_for on a bounded pool ---- */

typedef struct {
    int *result;
    _Atomic long long total;
    _Atomic int calls;
} parallel_ctx_t;

static void range_fill_sum(void *ctx_ptr, size_t begin, size_t end)
{
    parallel_ctx_t *ctx = (parallel_ctx_t *)ctx_ptr;
    long long partial = 0;
    size_t i = 0;

    (void)atomic_fetch_add(&ctx->calls, 1);
    for (i = begin; i < end; i++) {
        if (ctx->result != NULL) {
            ctx->result[i] = (int)i;
        }
        partial += (long long)i;
    }
    (void)atomic_fetch_add(&ctx->total, partial);
}

static void parallel_ctx_reset(parallel_ctx_t *ctx, int *result)
{
    ctx->result = result;
    atomic_init(&ctx->total, 0);
    atomic_init(&ctx->calls, 0);
}

static void test_parallel_for_bounded(void)
{
    const size_t count = 100000;
    long long expected_total = (long long)(count - 1) * (long long)count / 2;
    int *result = (int *)malloc(count * sizeof(*result));
    int *expected = (int *)malloc(count * sizeof(*expected));
    parallel_ctx_t ctx;
    fc_tpool_t *pool = NULL;
    size_t i = 0;

    CHECK(result != NULL && expected != NULL, "bounded parallel_for buffers allocated");
    if (result == NULL || expected == NULL) {
        free(result);
        free(expected);
        return;
    }
    for (i = 0; i < count; i++) {
        expected[i] = (int)i;
    }
    /* Capacity 2 < chunks (workers*4 capped): submission from this
       non-worker thread blocks for backpressure until workers drain. */
    CHECK(fc_tpool_create_bounded(2, 2, &pool) == FC_OK && pool != NULL,
          "bounded parallel_for pool create");
    memset(result, 0xFF, count * sizeof(*result));
    parallel_ctx_reset(&ctx, result);
    CHECK(fc_parallel_for(pool, count, 7, range_fill_sum, &ctx) == FC_OK,
          "parallel_for on bounded pool returns OK");
    CHECK(atomic_load(&ctx.total) == expected_total,
          "parallel_for on bounded pool exact sum");
    CHECK(memcmp(result, expected, count * sizeof(*result)) == 0,
          "parallel_for on bounded pool disjoint covering ranges");
    CHECK(atomic_load(&ctx.calls) >= 1, "parallel_for on bounded pool called fn");
    fc_tpool_destroy(pool);
    free(result);
    free(expected);
}

/* ---- multiple concurrent fc_tpool_wait callers (lost-wakeup regression) ---- */

typedef struct {
    fc_tpool_t *pool;
    _Atomic int started;
    _Atomic int done;
} waiter_arg_t;

static int waiter_thread(void *arg)
{
    waiter_arg_t *data = (waiter_arg_t *)arg;

    atomic_store(&data->started, 1);
    fc_tpool_wait(data->pool);
    atomic_store(&data->done, 1);
    return 0;
}

static int wait_all_done(waiter_arg_t *waiters, size_t count)
{
    size_t iter = 0;

    for (iter = 0; iter < 2000000; iter++) {
        size_t i = 0;
        size_t done_count = 0;

        for (i = 0; i < count; i++) {
            if (atomic_load(&waiters[i].done) == 1) {
                done_count++;
            }
        }
        if (done_count == count) {
            return 1;
        }
        FC_TEST_YIELD;
    }
    return 0;
}

static size_t count_done(waiter_arg_t *waiters, size_t count)
{
    size_t i = 0;
    size_t done_count = 0;

    for (i = 0; i < count; i++) {
        if (atomic_load(&waiters[i].done) == 1) {
            done_count++;
        }
    }
    return done_count;
}

static void waiter_args_init(waiter_arg_t *waiters, size_t count, fc_tpool_t *pool)
{
    size_t i = 0;

    for (i = 0; i < count; i++) {
        waiters[i].pool = pool;
        atomic_init(&waiters[i].started, 0);
        atomic_init(&waiters[i].done, 0);
    }
}

static void waiter_args_start(waiter_arg_t *waiters, size_t count, fc_thread_t **threads)
{
    size_t i = 0;

    for (i = 0; i < count; i++) {
        threads[i] = NULL;
        (void)fc_thread_create(&threads[i], waiter_thread, &waiters[i]);
    }
}

static void waiter_args_join(fc_thread_t **threads, size_t count)
{
    size_t i = 0;

    for (i = 0; i < count; i++) {
        (void)fc_thread_join(threads[i]);
        fc_thread_destroy(threads[i]);
        threads[i] = NULL;
    }
}

static void test_multi_waiter(void)
{
    enum { FC_MULTI_WAITERS = 4 };
    _Atomic int counter;
    fc_tpool_t *pool = NULL;
    gate_t gate;
    waiter_arg_t waiters[FC_MULTI_WAITERS];
    fc_thread_t *threads[FC_MULTI_WAITERS];
    int i = 0;
    int submitted = 0;

    atomic_init(&counter, 0);
    pool = fc_tpool_default();
    CHECK(pool != NULL, "multi-waiter default pool created");
    if (pool == NULL) {
        return;
    }
    CHECK(gate_init(&gate, &counter), "multi-waiter gate init");
    for (i = 0; i < FC_MULTI_WAITERS; i++) {
        if (fc_tpool_submit(pool, gated_task, &gate) == FC_OK) {
            submitted++;
        }
    }
    CHECK(submitted == FC_MULTI_WAITERS, "multi-waiter gated tasks submitted to default pool");
    gate_wait_entered(&gate);

    waiter_args_init(waiters, FC_MULTI_WAITERS, pool);
    waiter_args_start(waiters, FC_MULTI_WAITERS, threads);
    for (i = 0; i < FC_MULTI_WAITERS; i++) {
        CHECK(wait_for_flag(&waiters[i].started, 1), "multi-waiter thread started");
    }
    for (i = 0; i < 10000; i++) {
        FC_TEST_YIELD;
    }
    CHECK(count_done(waiters, FC_MULTI_WAITERS) == 0,
          "multi-waiter: no waiter returned while gated tasks pending");

    gate_release(&gate);
    /* Bounded poll: if the pending==0 wakeup is lost (signal instead of
       broadcast) this fails by count instead of hanging on join. */
    CHECK(wait_all_done(waiters, FC_MULTI_WAITERS),
          "multi-waiter: all 4 waiters returned after pending reached 0");
    waiter_args_join(threads, FC_MULTI_WAITERS);
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == FC_MULTI_WAITERS, "multi-waiter gated tasks all ran");
    /* The default pool is shut down by main before the leak check. */
    gate_destroy(&gate);
}

/* ---- cancel_pending wakes waiters once pending drains to 0 ---- */

static void test_cancel_wakes_waiters(void)
{
    enum { FC_CANCEL_WAITERS = 3 };
    _Atomic int counter;
    fc_tpool_t *pool = NULL;
    gate_t gate;
    waiter_arg_t waiters[FC_CANCEL_WAITERS];
    fc_thread_t *threads[FC_CANCEL_WAITERS];
    int i = 0;

    atomic_init(&counter, 0);
    CHECK(gate_init(&gate, &counter), "cancel-wakes-waiters gate init");
    CHECK(fc_tpool_create_bounded(1, 16, &pool) == FC_OK && pool != NULL,
          "cancel-wakes-waiters pool create");
    if (pool == NULL) {
        gate_destroy(&gate);
        return;
    }
    CHECK(fc_tpool_submit(pool, gated_task, &gate) == FC_OK,
          "cancel-wakes-waiters gated task submitted");
    gate_wait_entered(&gate);
    for (i = 0; i < 3; i++) {
        (void)fc_tpool_submit(pool, atomic_increment_task, &counter);
    } /* 3 queued behind the gated worker */

    waiter_args_init(waiters, FC_CANCEL_WAITERS, pool);
    waiter_args_start(waiters, FC_CANCEL_WAITERS, threads);
    for (i = 0; i < FC_CANCEL_WAITERS; i++) {
        CHECK(wait_for_flag(&waiters[i].started, 1), "cancel-wakes-waiters thread started");
    }
    for (i = 0; i < 10000; i++) {
        FC_TEST_YIELD;
    }
    CHECK(count_done(waiters, FC_CANCEL_WAITERS) == 0,
          "cancel-wakes-waiters: waiters blocked while work pending");
    CHECK(fc_tpool_cancel_pending(pool) == 3, "cancel-wakes-waiters dropped 3 queued tasks");
    for (i = 0; i < 10000; i++) {
        FC_TEST_YIELD;
    }
    /* The gated task is still running (pending == 1), so waiters must
       remain blocked; they are released when it finishes and pending
       reaches 0. */
    CHECK(count_done(waiters, FC_CANCEL_WAITERS) == 0,
          "cancel-wakes-waiters: waiters still blocked while gated task runs");
    gate_release(&gate);
    CHECK(wait_all_done(waiters, FC_CANCEL_WAITERS),
          "cancel-wakes-waiters: all waiters returned after pending reached 0");
    waiter_args_join(threads, FC_CANCEL_WAITERS);
    CHECK(atomic_load(&counter) == 1, "cancel-wakes-waiters only the gated task ran");
    fc_tpool_destroy(pool);
    gate_destroy(&gate);
}

/* ---- destroy releases a submitter blocked on a full queue ---- */

typedef struct {
    fc_tpool_t *pool;
    _Atomic int done;
} destroyer_arg_t;

static int destroyer_thread(void *arg)
{
    destroyer_arg_t *data = (destroyer_arg_t *)arg;

    fc_tpool_destroy(data->pool);
    atomic_store(&data->done, 1);
    return 0;
}

static void test_destroy_releases_blocked_submitter(void)
{
    _Atomic int counter;
    _Atomic int blocked_counter;
    fc_tpool_t *pool = NULL;
    fc_thread_t *producer_thread = NULL;
    fc_thread_t *destroy_thread = NULL;
    blocked_producer_t producer;
    destroyer_arg_t destroyer;
    gate_t gate;
    int i = 0;
    int destroyer_started = 0;

    atomic_init(&counter, 0);
    atomic_init(&blocked_counter, 0);
    CHECK(gate_init(&gate, &counter), "destroy-blocked gate init");
    CHECK(fc_tpool_create_bounded(1, 1, &pool) == FC_OK && pool != NULL,
          "destroy-blocked pool create");
    if (pool == NULL) {
        gate_destroy(&gate);
        return;
    }
    CHECK(fc_tpool_submit(pool, gated_task, &gate) == FC_OK,
          "destroy-blocked gated task submitted");
    gate_wait_entered(&gate);
    CHECK(fc_tpool_submit(pool, atomic_increment_task, &counter) == FC_OK,
          "destroy-blocked queued task fills pool (capacity 1)");

    producer.pool = pool;
    producer.counter = &blocked_counter;
    atomic_init(&producer.started, 0);
    atomic_init(&producer.finished, 0);
    producer.status = FC_OK;
    CHECK(fc_thread_create(&producer_thread, blocked_producer_thread, &producer) == FC_OK,
          "destroy-blocked producer created");
    CHECK(wait_for_flag(&producer.started, 1), "destroy-blocked producer started");
    for (i = 0; i < 10000; i++) {
        FC_TEST_YIELD;
    }
    CHECK(atomic_load(&producer.finished) == 0, "destroy-blocked producer blocked on full queue");
    CHECK(fc_tpool_try_submit(pool, atomic_increment_task, &counter) == FC_ERR_BOUNDS,
          "destroy-blocked queue still full before destroy");

    destroyer.pool = pool;
    atomic_init(&destroyer.done, 0);
    destroyer_started =
        fc_thread_create(&destroy_thread, destroyer_thread, &destroyer) == FC_OK;
    CHECK(destroyer_started, "destroy-blocked destroyer thread created");
    if (destroyer_started) {
        /* Destroy sets stopping and broadcasts before joining the gated
           worker, so the blocked submitter must be released (and must
           touch only still-alive pool storage) while the worker is
           still gated. Bounded poll: fail by count, not by hanging. */
        CHECK(wait_for_flag(&producer.finished, 1),
              "destroy-blocked submitter released by destroy");
    }
    gate_release(&gate); /* worker drains gated+queued tasks, then exits */
    if (!destroyer_started) {
        /* Thread-creation failure cleanup only: wake the producer and
           destroy from this thread. */
        (void)fc_tpool_cancel_pending(pool);
        (void)wait_for_flag(&producer.finished, 1);
        fc_tpool_destroy(pool);
    } else {
        CHECK(wait_for_flag(&destroyer.done, 1), "destroy-blocked destroy completed");
    }
    CHECK(fc_thread_join(producer_thread) == FC_OK, "destroy-blocked producer joined");
    fc_thread_destroy(producer_thread);
    if (destroyer_started) {
        CHECK(fc_thread_join(destroy_thread) == FC_OK, "destroy-blocked destroyer joined");
        fc_thread_destroy(destroy_thread);
    }
    CHECK(producer.status == FC_ERR_CANCELED,
          "destroy-blocked submit returned FC_ERR_CANCELED");
    CHECK(atomic_load(&blocked_counter) == 0, "destroy-blocked submitter task never queued");
    if (destroyer_started) {
        /* Destroy drained the gated and queued tasks before freeing. */
        CHECK(atomic_load(&counter) == 2, "destroy-blocked gated + queued tasks ran");
    }
    /* Pool storage is freed by the destroyer thread; never touch pool. */
    gate_destroy(&gate);
}

int main(void)
{
    fc_mem_stats_t baseline;
    fc_mem_stats_t now;

    fc_mem_get_stats(&baseline);
    CHECK(fc_thread_hardware_concurrency() >= 1, "hardware concurrency >= 1");

    test_edges();
    test_bounded_pipeline();
    test_try_submit_full();
    test_cancel_pending();
    test_blocked_submitter_cancelled();
    test_parallel_for_bounded();
    test_multi_waiter();
    test_cancel_wakes_waiters();
    test_destroy_releases_blocked_submitter();

    /* Own pools are all destroyed above; shut the default pool down too
       in case anything created it, before the leak baseline check.
       Cancelled task nodes are freed by cancel_pending, so the leak
       check also proves they were reclaimed. */
    fc_tpool_default_shutdown();
    fc_mem_get_stats(&now);
    CHECK(now.live_allocations == baseline.live_allocations &&
              now.live_bytes == baseline.live_bytes,
          "no leaked fc_mem allocations");

    if (g_failures != 0) {
        printf("FAIL: %d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("PASS: all %d checks\n", g_checks);
    return 0;
}
