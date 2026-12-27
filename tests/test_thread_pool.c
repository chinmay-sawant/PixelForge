#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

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

/* ---- simple thread: sum through arg struct ---- */

typedef struct {
    const int *values;
    size_t count;
    long long sum;
} sum_arg_t;

static int sum_thread(void *arg)
{
    sum_arg_t *data = (sum_arg_t *)arg;
    size_t i = 0;

    data->sum = 0;
    for (i = 0; i < data->count; i++) {
        data->sum += (long long)data->values[i];
    }
    return 0;
}

static void test_thread_create_join(void)
{
    int values[] = {1, 2, 3, 4, 5};
    sum_arg_t arg;
    fc_thread_t *thread = NULL;

    arg.values = values;
    arg.count = sizeof(values) / sizeof(values[0]);
    arg.sum = 0;
    CHECK(fc_thread_create(&thread, sum_thread, &arg) == FC_OK && thread != NULL,
          "thread create");
    CHECK(fc_thread_join(thread) == FC_OK, "thread join");
    CHECK(arg.sum == 15, "thread computed sum via arg");
    CHECK(fc_thread_join(thread) == FC_ERR_INVALID_ARG, "double join rejected");
    fc_thread_destroy(thread);
}

/* ---- mutex counter ---- */

typedef struct {
    fc_mutex_t *mutex;
    int *counter;
    int iterations;
} mutex_arg_t;

static int mutex_counter_thread(void *arg)
{
    mutex_arg_t *data = (mutex_arg_t *)arg;
    int i = 0;

    for (i = 0; i < data->iterations; i++) {
        fc_mutex_lock(data->mutex);
        *data->counter += 1;
        fc_mutex_unlock(data->mutex);
    }
    return 0;
}

static void test_mutex_counter(void)
{
    fc_mutex_t *mutex = NULL;
    fc_thread_t *threads[4];
    mutex_arg_t args[4];
    int counter = 0;
    int i = 0;
    int created = 0;

    CHECK(fc_mutex_create(&mutex) == FC_OK && mutex != NULL, "mutex create");
    for (i = 0; i < 4; i++) {
        args[i].mutex = mutex;
        args[i].counter = &counter;
        args[i].iterations = 10000;
        threads[i] = NULL;
        if (fc_thread_create(&threads[i], mutex_counter_thread, &args[i]) == FC_OK) {
            created++;
        }
    }
    CHECK(created == 4, "mutex counter threads created");
    for (i = 0; i < 4; i++) {
        fc_thread_join(threads[i]);
        fc_thread_destroy(threads[i]);
    }
    CHECK(counter == 40000, "mutex counter 4x10000 exact");
    fc_mutex_destroy(mutex);
}

/* ---- condition variable ---- */

typedef struct {
    fc_mutex_t *mutex;
    fc_cond_t *cond;
    int ready;
} cond_arg_t;

static int cond_producer(void *arg)
{
    cond_arg_t *data = (cond_arg_t *)arg;

    fc_mutex_lock(data->mutex);
    data->ready = 1;
    (void)fc_cond_signal(data->cond);
    fc_mutex_unlock(data->mutex);
    return 0;
}

static void test_cond(void)
{
    cond_arg_t arg;
    fc_thread_t *thread = NULL;

    arg.ready = 0;
    arg.mutex = NULL;
    arg.cond = NULL;
    CHECK(fc_mutex_create(&arg.mutex) == FC_OK, "cond test mutex create");
    CHECK(fc_cond_create(&arg.cond) == FC_OK && arg.cond != NULL, "cond create");
    CHECK(fc_thread_create(&thread, cond_producer, &arg) == FC_OK, "cond producer create");
    fc_mutex_lock(arg.mutex);
    while (!arg.ready) {
        (void)fc_cond_wait(arg.cond, arg.mutex);
    }
    fc_mutex_unlock(arg.mutex);
    CHECK(arg.ready == 1, "cond wait observed producer signal");
    fc_thread_join(thread);
    fc_thread_destroy(thread);
    fc_cond_destroy(arg.cond);
    fc_mutex_destroy(arg.mutex);
}

/* ---- task pool ---- */

static void atomic_increment_task(void *arg)
{
    _Atomic int *counter = (_Atomic int *)arg;

    (void)atomic_fetch_add(counter, 1);
}

static void test_pool(void)
{
    fc_tpool_t *pool = NULL;
    fc_tpool_t *auto_pool = NULL;
    _Atomic int counter;
    int i = 0;
    int submitted = 0;

    atomic_init(&counter, 0);
    CHECK(fc_tpool_create(4, &pool) == FC_OK && pool != NULL, "pool create 4 workers");
    CHECK(fc_tpool_workers(pool) == 4, "pool workers == 4");
    for (i = 0; i < 1000; i++) {
        if (fc_tpool_submit(pool, atomic_increment_task, &counter) == FC_OK) {
            submitted++;
        }
    }
    CHECK(submitted == 1000, "pool submitted 1000 tasks");
    fc_tpool_wait(pool);
    CHECK(atomic_load(&counter) == 1000, "pool ran all 1000 tasks after wait");
    CHECK(fc_tpool_submit(pool, NULL, NULL) == FC_ERR_INVALID_ARG,
          "pool submit NULL fn rejected");
    fc_tpool_destroy(pool);

    CHECK(fc_tpool_create(0, &auto_pool) == FC_OK && auto_pool != NULL,
          "pool create 0 workers");
    CHECK(fc_tpool_workers(auto_pool) >= 1, "pool 0 workers uses hardware concurrency");
    fc_tpool_destroy(auto_pool);
}

static void test_pool_destroy_drains(void)
{
    fc_tpool_t *pool = NULL;
    _Atomic int counter;
    int i = 0;

    atomic_init(&counter, 0);
    CHECK(fc_tpool_create(2, &pool) == FC_OK && pool != NULL, "drain pool create");
    for (i = 0; i < 500; i++) {
        (void)fc_tpool_submit(pool, atomic_increment_task, &counter);
    }
    fc_tpool_destroy(pool); /* no wait: destroy must drain queued work */
    CHECK(atomic_load(&counter) == 500, "pool destroy drained queued tasks");
}

/* ---- parallel_for ---- */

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
    memset(ctx, 0, sizeof(*ctx));
    ctx->result = result;
    atomic_init(&ctx->total, 0);
    atomic_init(&ctx->calls, 0);
}

static void test_parallel_for(void)
{
    const size_t count = 100000;
    long long expected_total = (long long)(count - 1) * (long long)count / 2;
    int *result = (int *)malloc(count * sizeof(*result));
    int *expected = (int *)malloc(count * sizeof(*expected));
    parallel_ctx_t ctx;
    fc_tpool_t *pool = NULL;
    size_t i = 0;

    CHECK(result != NULL && expected != NULL, "parallel_for buffers allocated");
    if (result == NULL || expected == NULL) {
        free(result);
        free(expected);
        return;
    }
    for (i = 0; i < count; i++) {
        expected[i] = (int)i;
    }

    /* Explicit pool, uneven grain. -1 fill + exact atomic total catch
       both missed indices and overlapping ranges. */
    CHECK(fc_tpool_create(4, &pool) == FC_OK && pool != NULL, "parallel_for pool create");
    memset(result, 0xFF, count * sizeof(*result));
    parallel_ctx_reset(&ctx, result);
    CHECK(fc_parallel_for(pool, count, 7, range_fill_sum, &ctx) == FC_OK,
          "parallel_for explicit pool returns OK");
    CHECK(atomic_load(&ctx.total) == expected_total, "parallel_for explicit pool exact sum");
    CHECK(memcmp(result, expected, count * sizeof(*result)) == 0,
          "parallel_for explicit pool disjoint covering ranges");
    CHECK(atomic_load(&ctx.calls) >= 1, "parallel_for explicit pool called fn");

    /* NULL pool: temporary pool path. */
    memset(result, 0xFF, count * sizeof(*result));
    parallel_ctx_reset(&ctx, result);
    CHECK(fc_parallel_for(NULL, count, 7, range_fill_sum, &ctx) == FC_OK,
          "parallel_for NULL pool returns OK");
    CHECK(atomic_load(&ctx.total) == expected_total, "parallel_for NULL pool exact sum");
    CHECK(memcmp(result, expected, count * sizeof(*result)) == 0,
          "parallel_for NULL pool disjoint covering ranges");

    /* count == 0 is a no-op and never calls fn. */
    parallel_ctx_reset(&ctx, result);
    CHECK(fc_parallel_for(pool, 0, 7, range_fill_sum, &ctx) == FC_OK,
          "parallel_for count 0 returns OK");
    CHECK(atomic_load(&ctx.calls) == 0, "parallel_for count 0 never calls fn");

    /* grain 0 behaves as grain 1. */
    memset(result, 0xFF, count * sizeof(*result));
    parallel_ctx_reset(&ctx, result);
    CHECK(fc_parallel_for(pool, 100, 0, range_fill_sum, &ctx) == FC_OK,
          "parallel_for grain 0 returns OK");
    CHECK(atomic_load(&ctx.total) == 100 * 99 / 2, "parallel_for grain 0 exact sum");
    CHECK(result[0] == 0 && result[99] == 99 && result[100] == -1,
          "parallel_for grain 0 covered [0,100)");

    fc_tpool_destroy(pool);
    free(result);
    free(expected);
}

/* ---- concurrent producers: pool submits + fc_mem churn ---- */

typedef struct {
    fc_tpool_t *pool;
    _Atomic int *counter;
    int submits;
    int submitted_ok;
    int allocs_ok;
} producer_arg_t;

static int producer_thread(void *arg)
{
    producer_arg_t *data = (producer_arg_t *)arg;
    int i = 0;

    for (i = 0; i < data->submits; i++) {
        uint8_t *block = NULL;

        if (fc_tpool_submit(data->pool, atomic_increment_task, data->counter) == FC_OK) {
            data->submitted_ok++;
        }
        block = (uint8_t *)fc_mem_alloc(NULL, 64);
        if (block != NULL) {
            memset(block, 0xA5, 64);
            fc_mem_free(NULL, block);
            data->allocs_ok++;
        }
    }
    return 0;
}

static void test_concurrent_producers(void)
{
    fc_tpool_t *pool = NULL;
    _Atomic int counter;
    producer_arg_t args[4];
    fc_thread_t *threads[4];
    int created = 0;
    int i = 0;
    int submitted = 0;
    int allocs = 0;

    atomic_init(&counter, 0);
    CHECK(fc_tpool_create(4, &pool) == FC_OK && pool != NULL,
          "concurrent producers pool create");
    for (i = 0; i < 4; i++) {
        args[i].pool = pool;
        args[i].counter = &counter;
        args[i].submits = 2500;
        args[i].submitted_ok = 0;
        args[i].allocs_ok = 0;
        threads[i] = NULL;
        if (fc_thread_create(&threads[i], producer_thread, &args[i]) == FC_OK) {
            created++;
        }
    }
    CHECK(created == 4, "concurrent producer threads created");
    for (i = 0; i < 4; i++) {
        fc_thread_join(threads[i]);
        fc_thread_destroy(threads[i]);
        submitted += args[i].submitted_ok;
        allocs += args[i].allocs_ok;
    }
    fc_tpool_wait(pool);
    CHECK(submitted == 10000, "concurrent producers submitted 4x2500 tasks");
    CHECK(allocs == 10000, "concurrent producers alloc/free 4x2500 blocks");
    CHECK(atomic_load(&counter) == 10000,
          "concurrent producers ran all 10000 tasks after wait");
    fc_tpool_destroy(pool);
}

/* ---- shared default pool ---- */

static void test_default_pool(void)
{
    fc_tpool_t *def = fc_tpool_default();
    parallel_ctx_t ctx;
    const size_t count = 10000;
    long long expected_total = (long long)(count - 1) * (long long)count / 2;
    int first_run = 0;
    int second_run = 0;
    int after_shutdown = 0;

    CHECK(def != NULL, "default pool created");
    CHECK(fc_tpool_default() == def, "default pool is shared (same pointer)");
    CHECK(fc_tpool_workers(def) >= 1, "default pool workers >= 1");

    parallel_ctx_reset(&ctx, NULL);
    if (fc_parallel_for(NULL, count, 7, range_fill_sum, &ctx) == FC_OK &&
        atomic_load(&ctx.total) == expected_total) {
        first_run = 1;
    }
    CHECK(first_run, "parallel_for NULL pool first call exact sum (default pool)");

    parallel_ctx_reset(&ctx, NULL);
    if (fc_parallel_for(NULL, count, 7, range_fill_sum, &ctx) == FC_OK &&
        atomic_load(&ctx.total) == expected_total) {
        second_run = 1;
    }
    CHECK(second_run, "parallel_for NULL pool second call exact sum (default pool reused)");

    fc_tpool_default_shutdown();
    CHECK(fc_tpool_default() != NULL, "default pool recreated after shutdown");

    parallel_ctx_reset(&ctx, NULL);
    if (fc_parallel_for(NULL, count, 7, range_fill_sum, &ctx) == FC_OK &&
        atomic_load(&ctx.total) == expected_total) {
        after_shutdown = 1;
    }
    CHECK(after_shutdown, "parallel_for NULL pool works after shutdown/recreate");

    fc_tpool_default_shutdown();
    fc_tpool_default_shutdown(); /* repeated shutdown is safe */
    CHECK(1, "default pool double shutdown no crash");
}

/* ---- NULL safety ---- */

static void test_null_safety(void)
{
    fc_thread_t *thread = NULL;
    fc_mutex_t *mutex = NULL;
    fc_cond_t *cond = NULL;
    fc_tpool_t *pool = NULL;

    fc_thread_destroy(NULL);
    fc_mutex_destroy(NULL);
    fc_cond_destroy(NULL);
    fc_tpool_destroy(NULL);
    fc_tpool_wait(NULL);
    fc_mutex_lock(NULL);
    fc_mutex_unlock(NULL);
    CHECK(1, "destroy/lock/wait NULL no crash");

    CHECK(fc_thread_join(NULL) == FC_ERR_INVALID_ARG, "join NULL rejected");
    CHECK(fc_tpool_submit(NULL, atomic_increment_task, NULL) == FC_ERR_INVALID_ARG,
          "submit NULL pool rejected");
    CHECK(fc_tpool_workers(NULL) == 0, "workers NULL pool is 0");
    CHECK(fc_thread_create(NULL, sum_thread, NULL) == FC_ERR_INVALID_ARG,
          "thread create NULL out rejected");
    CHECK(fc_thread_create(&thread, NULL, NULL) == FC_ERR_INVALID_ARG && thread == NULL,
          "thread create NULL fn rejected");
    CHECK(fc_mutex_create(NULL) == FC_ERR_INVALID_ARG, "mutex create NULL out rejected");
    CHECK(fc_cond_create(NULL) == FC_ERR_INVALID_ARG, "cond create NULL out rejected");
    CHECK(fc_cond_wait(NULL, NULL) == FC_ERR_INVALID_ARG, "cond wait NULL rejected");
    CHECK(fc_cond_signal(NULL) == FC_ERR_INVALID_ARG, "cond signal NULL rejected");
    CHECK(fc_cond_broadcast(NULL) == FC_ERR_INVALID_ARG, "cond broadcast NULL rejected");
    CHECK(fc_tpool_create(1, NULL) == FC_ERR_INVALID_ARG, "pool create NULL out rejected");
    CHECK(fc_parallel_for(NULL, 10, 1, NULL, NULL) == FC_ERR_INVALID_ARG,
          "parallel_for NULL fn rejected");
    (void)mutex;
    (void)cond;
    (void)pool;
}

int main(void)
{
    fc_mem_stats_t baseline;
    fc_mem_stats_t now;

    fc_mem_get_stats(&baseline);
    CHECK(fc_thread_hardware_concurrency() >= 1, "hardware concurrency >= 1");

    test_thread_create_join();
    test_mutex_counter();
    test_cond();
    test_pool();
    test_pool_destroy_drains();
    test_parallel_for();
    test_concurrent_producers();
    test_default_pool();
    test_null_safety();

    /* The NULL-pool parallel_for above uses the shared default pool,
       which holds fc_mem allocations until shut down. */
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
