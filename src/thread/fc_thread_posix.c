/* Standard feature test macro. The underscore name is reserved by design. */
// NOLINTNEXTLINE(bugprone-reserved-identifier)
#define _POSIX_C_SOURCE 200809L
#include "framecore/fc_thread.h"

#if !defined(_WIN32)

#include "framecore/fc_alloc.h"
#include "framecore/fc_error.h"

#include <pthread.h>
#include <stddef.h>
#include <unistd.h>

/* POSIX implementation of fc_thread / fc_mutex / fc_cond.
   fc_thread_destroy only frees the wrapper struct; the thread must have
   been joined first (destroying a running thread is undefined behaviour).
   Likewise destroying a locked mutex or a condition variable that still
   has waiters is undefined behaviour and is not guarded against. */

/* misc-include-cleaner maps the pthread types to the glibc internal
   <bits/pthreadtypes.h>. <pthread.h> above already provides them on
   every platform, so the per-field suppressions below are deliberate. */
struct fc_thread {
    // NOLINTNEXTLINE(misc-include-cleaner)
    pthread_t handle;
    fc_thread_fn fn;
    void *arg;
    int joined;
};

struct fc_mutex {
    // NOLINTNEXTLINE(misc-include-cleaner)
    pthread_mutex_t mutex;
};

struct fc_cond {
    // NOLINTNEXTLINE(misc-include-cleaner)
    pthread_cond_t cond;
};

size_t fc_thread_hardware_concurrency(void)
{
    long processors = sysconf(_SC_NPROCESSORS_ONLN);

    if (processors <= 0) {
        return 1;
    }
    return (size_t)processors;
}

static void *fc_thread_trampoline(void *arg)
{
    fc_thread_t *thread = (fc_thread_t *)arg;

    (void)thread->fn(thread->arg);
    return NULL;
}

fc_status_t fc_thread_create(fc_thread_t **out, fc_thread_fn fn, void *arg)
{
    fc_thread_t *thread = NULL;
    int rc = 0;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (fn == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    thread = (fc_thread_t *)fc_mem_alloc(NULL, sizeof(*thread));
    if (thread == NULL) {
        return FC_ERR_OOM;
    }
    thread->fn = fn;
    thread->arg = arg;
    thread->joined = 0;
    rc = pthread_create(&thread->handle, NULL, fc_thread_trampoline, thread);
    if (rc != 0) {
        fc_mem_free(NULL, thread);
        return FC_ERR_INTERNAL;
    }
    *out = thread;
    return FC_OK;
}

fc_status_t fc_thread_join(fc_thread_t *thread)
{
    if (thread == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (thread->joined) {
        return FC_ERR_INVALID_ARG;
    }
    if (pthread_join(thread->handle, NULL) != 0) {
        return FC_ERR_INTERNAL;
    }
    thread->joined = 1;
    return FC_OK;
}

void fc_thread_destroy(fc_thread_t *thread)
{
    if (thread == NULL) {
        return;
    }
    /* Caller must have joined the thread first; see file comment. */
    fc_mem_free(NULL, thread);
}

fc_status_t fc_mutex_create(fc_mutex_t **out)
{
    fc_mutex_t *mutex = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    mutex = (fc_mutex_t *)fc_mem_alloc(NULL, sizeof(*mutex));
    if (mutex == NULL) {
        return FC_ERR_OOM;
    }
    if (pthread_mutex_init(&mutex->mutex, NULL) != 0) {
        fc_mem_free(NULL, mutex);
        return FC_ERR_INTERNAL;
    }
    *out = mutex;
    return FC_OK;
}

void fc_mutex_lock(fc_mutex_t *mutex)
{
    if (mutex == NULL) {
        return;
    }
    (void)pthread_mutex_lock(&mutex->mutex);
}

void fc_mutex_unlock(fc_mutex_t *mutex)
{
    if (mutex == NULL) {
        return;
    }
    (void)pthread_mutex_unlock(&mutex->mutex);
}

void fc_mutex_destroy(fc_mutex_t *mutex)
{
    if (mutex == NULL) {
        return;
    }
    /* Destroying a locked mutex is undefined behaviour; see file comment. */
    (void)pthread_mutex_destroy(&mutex->mutex);
    fc_mem_free(NULL, mutex);
}

fc_status_t fc_cond_create(fc_cond_t **out)
{
    fc_cond_t *cond = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    cond = (fc_cond_t *)fc_mem_alloc(NULL, sizeof(*cond));
    if (cond == NULL) {
        return FC_ERR_OOM;
    }
    if (pthread_cond_init(&cond->cond, NULL) != 0) {
        fc_mem_free(NULL, cond);
        return FC_ERR_INTERNAL;
    }
    *out = cond;
    return FC_OK;
}

fc_status_t fc_cond_wait(fc_cond_t *cond, fc_mutex_t *mutex)
{
    if (cond == NULL || mutex == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (pthread_cond_wait(&cond->cond, &mutex->mutex) != 0) {
        return FC_ERR_INTERNAL;
    }
    return FC_OK;
}

fc_status_t fc_cond_signal(fc_cond_t *cond)
{
    if (cond == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (pthread_cond_signal(&cond->cond) != 0) {
        return FC_ERR_INTERNAL;
    }
    return FC_OK;
}

fc_status_t fc_cond_broadcast(fc_cond_t *cond)
{
    if (cond == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (pthread_cond_broadcast(&cond->cond) != 0) {
        return FC_ERR_INTERNAL;
    }
    return FC_OK;
}

void fc_cond_destroy(fc_cond_t *cond)
{
    if (cond == NULL) {
        return;
    }
    (void)pthread_cond_destroy(&cond->cond);
    fc_mem_free(NULL, cond);
}

#endif /* !defined(_WIN32) */
