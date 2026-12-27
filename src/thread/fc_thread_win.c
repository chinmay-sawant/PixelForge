#if defined(_WIN32)

#include "framecore/fc_thread.h"

/* Windows implementation of fc_thread / fc_mutex / fc_cond.
   fc_thread_destroy only frees the wrapper struct; the thread must have
   been joined first. Destroying a locked mutex is undefined behaviour
   and is not guarded against. This file is empty on non-Windows hosts. */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
/* SRWLOCK and CONDITION_VARIABLE need Vista+; raise the floor for this
   TU when the toolchain default is older (e.g. MinGW's 0x0502). */
#if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0600)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>

#include "framecore/fc_alloc.h"

#include <stddef.h>

struct fc_thread {
    HANDLE handle;
    fc_thread_fn fn;
    void *arg;
    int joined;
};

struct fc_mutex {
    SRWLOCK lock;
};

struct fc_cond {
    CONDITION_VARIABLE cond;
};

size_t fc_thread_hardware_concurrency(void)
{
    SYSTEM_INFO info;
    DWORD processors = 0;

    GetSystemInfo(&info);
    processors = info.dwNumberOfProcessors;
    if (processors == 0) {
        return 1;
    }
    return (size_t)processors;
}

static DWORD WINAPI fc_thread_trampoline(void *arg)
{
    fc_thread_t *thread = (fc_thread_t *)arg;

    (void)thread->fn(thread->arg);
    return 0;
}

fc_status_t fc_thread_create(fc_thread_t **out, fc_thread_fn fn, void *arg)
{
    fc_thread_t *thread = NULL;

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
    thread->handle = CreateThread(NULL, 0, fc_thread_trampoline, thread, 0, NULL);
    if (thread->handle == NULL) {
        fc_mem_free(NULL, thread);
        return FC_ERR_INTERNAL;
    }
    *out = thread;
    return FC_OK;
}

fc_status_t fc_thread_join(fc_thread_t *thread)
{
    DWORD waited = 0;

    if (thread == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (thread->joined) {
        return FC_ERR_INVALID_ARG;
    }
    waited = WaitForSingleObject(thread->handle, INFINITE);
    if (waited != WAIT_OBJECT_0) {
        return FC_ERR_INTERNAL;
    }
    (void)CloseHandle(thread->handle);
    thread->handle = NULL;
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
    InitializeSRWLock(&mutex->lock);
    *out = mutex;
    return FC_OK;
}

void fc_mutex_lock(fc_mutex_t *mutex)
{
    if (mutex == NULL) {
        return;
    }
    AcquireSRWLockExclusive(&mutex->lock);
}

void fc_mutex_unlock(fc_mutex_t *mutex)
{
    if (mutex == NULL) {
        return;
    }
    ReleaseSRWLockExclusive(&mutex->lock);
}

void fc_mutex_destroy(fc_mutex_t *mutex)
{
    if (mutex == NULL) {
        return;
    }
    /* SRWLOCK needs no teardown. Destroying a locked mutex is UB. */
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
    InitializeConditionVariable(&cond->cond);
    *out = cond;
    return FC_OK;
}

fc_status_t fc_cond_wait(fc_cond_t *cond, fc_mutex_t *mutex)
{
    if (cond == NULL || mutex == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    if (SleepConditionVariableSRW(&cond->cond, &mutex->lock, INFINITE, 0) == 0) {
        return FC_ERR_INTERNAL;
    }
    return FC_OK;
}

fc_status_t fc_cond_signal(fc_cond_t *cond)
{
    if (cond == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    WakeConditionVariable(&cond->cond);
    return FC_OK;
}

fc_status_t fc_cond_broadcast(fc_cond_t *cond)
{
    if (cond == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    WakeAllConditionVariable(&cond->cond);
    return FC_OK;
}

void fc_cond_destroy(fc_cond_t *cond)
{
    if (cond == NULL) {
        return;
    }
    /* CONDITION_VARIABLE needs no teardown. */
    fc_mem_free(NULL, cond);
}

#endif /* defined(_WIN32) */

#if !defined(_WIN32)
/* ISO C requires a translation unit to hold at least one declaration. */
typedef int fc_thread_win_placeholder_t;
#endif
