#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Tracked allocation layout:
   Every pointer returned by fc_mem_alloc/calloc/realloc (and by the
   arena/pool on top of them) points just past a header stored in the
   raw block obtained from the underlying allocator:

       raw --> [ size_t requested_size ][ padding ][ user bytes ... ]

   The header is padded up to _Alignof(max_align_t) bytes so the user
   pointer keeps maximal alignment.  The header lets realloc/free
   bookkeep live_bytes without any side table.  Passing NULL as the
   allocator selects the default (malloc-based) allocator; a custom
   allocator is wrapped the same way, so all fc_mem_* pointers can be
   freed/realloc'd through fc_mem_* with the same allocator. */

typedef union {
    max_align_t align;
    size_t size;
} fc_track_header_t;

typedef struct {
    void *raw;
    size_t size;
} fc_aligned_header_t;

static void *fc_default_malloc(void *ctx, size_t size)
{
    (void)ctx;
    return malloc(size);
}

static void *fc_default_calloc(void *ctx, size_t count, size_t size)
{
    (void)ctx;
    return calloc(count, size);
}

static void *fc_default_realloc(void *ctx, void *ptr, size_t size)
{
    (void)ctx;
    return realloc(ptr, size);
}

static void fc_default_free(void *ctx, void *ptr)
{
    (void)ctx;
    free(ptr);
}

static const fc_allocator_t g_default_allocator = {
    fc_default_malloc,
    fc_default_calloc,
    fc_default_realloc,
    fc_default_free,
    NULL
};

/* The six counters are atomic: fc_mem_* is called concurrently
 * (e.g. each thread-pool worker allocates queue nodes, and producers
 * outside the pool allocate freely), so plain size_t counters race.
 * TSan proved 11 races here with 4x2500 concurrent submits. Adds are
 * relaxed fetch_add; peak uses a CAS loop so it stays exact. Loads in
 * fc_mem_get_stats are relaxed per field, so a snapshot taken while
 * other threads allocate may mix fields from slightly different
 * instants, but every field is individually consistent. */
typedef struct {
    _Atomic size_t live_allocations;
    _Atomic size_t live_bytes;
    _Atomic size_t total_allocations;
    _Atomic size_t total_bytes;
    _Atomic size_t peak_live_bytes;
    _Atomic size_t failed_allocations;
} fc_stats_atomic_t;

static fc_stats_atomic_t g_stats;

static void fc_stats_note_peak(size_t candidate)
{
    size_t current = atomic_load_explicit(&g_stats.peak_live_bytes,
                                          memory_order_relaxed);

    while (candidate > current &&
           !atomic_compare_exchange_weak_explicit(&g_stats.peak_live_bytes,
                                                  &current, candidate,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed)) {
    }
}

static void fc_stats_sub_saturating(_Atomic size_t *counter, size_t size)
{
    size_t current = atomic_load_explicit(counter, memory_order_relaxed);

    for (;;) {
        size_t desired = (current >= size) ? (current - size) : 0;

        if (atomic_compare_exchange_weak_explicit(counter, &current, desired,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed)) {
            break;
        }
    }
}

static void fc_stats_note_failed(void)
{
    (void)atomic_fetch_add_explicit(&g_stats.failed_allocations, (size_t)1,
                                     memory_order_relaxed);
}

const fc_allocator_t *fc_allocator_default(void)
{
    return &g_default_allocator;
}

fc_status_t fc_allocator_validate(const fc_allocator_t *alloc)
{
    if (alloc == NULL) {
        return FC_OK;
    }
    if (alloc->malloc_fn == NULL || alloc->calloc_fn == NULL ||
        alloc->realloc_fn == NULL || alloc->free_fn == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    return FC_OK;
}

static const fc_allocator_t *fc_effective_allocator(const fc_allocator_t *alloc)
{
    return (alloc != NULL) ? alloc : &g_default_allocator;
}

static void fc_stats_note_alloc(size_t size)
{
    size_t live_bytes = 0;

    (void)atomic_fetch_add_explicit(&g_stats.live_allocations, (size_t)1,
                                     memory_order_relaxed);
    live_bytes = atomic_fetch_add_explicit(&g_stats.live_bytes, size,
                                             memory_order_relaxed) +
                 size;
    (void)atomic_fetch_add_explicit(&g_stats.total_allocations, (size_t)1,
                                     memory_order_relaxed);
    (void)atomic_fetch_add_explicit(&g_stats.total_bytes, size,
                                     memory_order_relaxed);
    fc_stats_note_peak(live_bytes);
}

static void fc_stats_note_free(size_t size)
{
    fc_stats_sub_saturating(&g_stats.live_allocations, (size_t)1);
    fc_stats_sub_saturating(&g_stats.live_bytes, size);
}

void *fc_mem_alloc(const fc_allocator_t *alloc, size_t size)
{
    const fc_allocator_t *eff = fc_effective_allocator(alloc);
    size_t total = 0;
    void *raw = NULL;

    if (fc_allocator_validate(eff) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    if (fc_checked_add_size(size, sizeof(fc_track_header_t), &total) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    raw = eff->malloc_fn(eff->ctx, total);
    if (raw == NULL) {
        fc_stats_note_failed();
        return NULL;
    }
    ((fc_track_header_t *)raw)->size = size;
    fc_stats_note_alloc(size);
    return (uint8_t *)raw + sizeof(fc_track_header_t);
}

void *fc_mem_calloc(const fc_allocator_t *alloc, size_t count, size_t size)
{
    const fc_allocator_t *eff = fc_effective_allocator(alloc);
    size_t total_user = 0;
    size_t total = 0;
    void *raw = NULL;

    if (fc_allocator_validate(eff) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    if (fc_checked_mul_size(count, size, &total_user) != FC_OK ||
        fc_checked_add_size(total_user, sizeof(fc_track_header_t), &total) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    raw = eff->calloc_fn(eff->ctx, 1, total);
    if (raw == NULL) {
        fc_stats_note_failed();
        return NULL;
    }
    ((fc_track_header_t *)raw)->size = total_user;
    fc_stats_note_alloc(total_user);
    return (uint8_t *)raw + sizeof(fc_track_header_t);
}

void fc_mem_free(const fc_allocator_t *alloc, void *ptr)
{
    const fc_allocator_t *eff = NULL;
    void *raw = NULL;
    size_t size = 0;

    if (ptr == NULL) {
        return;
    }
    eff = fc_effective_allocator(alloc);
    if (fc_allocator_validate(eff) != FC_OK) {
        /* Cannot safely release without a complete vtable; leak rather
           than crash. */
        return;
    }
    raw = (uint8_t *)ptr - sizeof(fc_track_header_t);
    size = ((const fc_track_header_t *)raw)->size;
    eff->free_fn(eff->ctx, raw);
    fc_stats_note_free(size);
}

void *fc_mem_realloc(const fc_allocator_t *alloc, void *ptr, size_t size)
{
    const fc_allocator_t *eff = fc_effective_allocator(alloc);
    void *raw_old = NULL;
    void *raw_new = NULL;
    size_t old_size = 0;
    size_t total = 0;

    if (fc_allocator_validate(eff) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    if (ptr == NULL) {
        return fc_mem_alloc(alloc, size);
    }
    if (size == 0) {
        fc_mem_free(alloc, ptr);
        return NULL;
    }
    raw_old = (uint8_t *)ptr - sizeof(fc_track_header_t);
    old_size = ((const fc_track_header_t *)raw_old)->size;
    if (size == old_size) {
        /* Same-size realloc: returning the pointer unchanged is a valid
           realloc result. The stats path below would add a zero delta,
           so counters are identical too. Checked after the size == 0
           case above, so a zero-size block still frees and returns NULL. */
        return ptr;
    }
    if (fc_checked_add_size(size, sizeof(fc_track_header_t), &total) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    raw_new = eff->realloc_fn(eff->ctx, raw_old, total);
    if (raw_new == NULL) {
        fc_stats_note_failed();
        return NULL;
    }
    ((fc_track_header_t *)raw_new)->size = size;
    if (size >= old_size) {
        size_t delta = size - old_size;
        size_t live_bytes = atomic_fetch_add_explicit(&g_stats.live_bytes, delta,
                                                       memory_order_relaxed) +
                            delta;

        (void)atomic_fetch_add_explicit(&g_stats.total_bytes, delta,
                                         memory_order_relaxed);
        fc_stats_note_peak(live_bytes);
    } else {
        size_t delta = old_size - size;

        fc_stats_sub_saturating(&g_stats.live_bytes, delta);
        fc_stats_sub_saturating(&g_stats.total_bytes, delta);
    }
    return (uint8_t *)raw_new + sizeof(fc_track_header_t);
}

void *fc_mem_aligned_alloc(size_t size, size_t alignment)
{
    size_t effective = alignment;
    size_t total = 0;
    size_t pad_limit = 0;
    size_t aligned = 0;
    void *raw = NULL;
    uint8_t *aligned_ptr = NULL;
    fc_aligned_header_t *hdr = NULL;

    if (alignment == 0 || !fc_is_power_of_two_size(alignment)) {
        fc_stats_note_failed();
        return NULL;
    }
    if (effective < _Alignof(max_align_t)) {
        effective = _Alignof(max_align_t);
    }
    /* total = header + raw bytes; we need room for up to (effective-1)
       bytes of alignment padding plus the payload. */
    pad_limit = effective - 1;
    if (fc_checked_add_size(size, pad_limit, &total) != FC_OK ||
        fc_checked_add_size(total, sizeof(fc_aligned_header_t), &total) != FC_OK) {
        fc_stats_note_failed();
        return NULL;
    }
    raw = malloc(total);
    if (raw == NULL) {
        fc_stats_note_failed();
        return NULL;
    }
    if (fc_checked_align_up((size_t)(uintptr_t)raw + sizeof(fc_aligned_header_t),
                            effective, &aligned) != FC_OK) {
        free(raw);
        fc_stats_note_failed();
        return NULL;
    }
    /* Pointer arithmetic from raw, so there is no integer-to-pointer cast. */
    aligned_ptr = (uint8_t *)raw + sizeof(fc_aligned_header_t) +
                  (aligned - ((size_t)(uintptr_t)raw + sizeof(fc_aligned_header_t)));
    hdr = (fc_aligned_header_t *)(aligned_ptr - sizeof(fc_aligned_header_t));
    hdr->raw = raw;
    hdr->size = size;
    fc_stats_note_alloc(size);
    return aligned_ptr;
}

void fc_mem_aligned_free(void *ptr)
{
    fc_aligned_header_t *hdr = NULL;
    if (ptr == NULL) {
        return;
    }
    hdr = (fc_aligned_header_t *)((uint8_t *)ptr - sizeof(fc_aligned_header_t));
    fc_stats_note_free(hdr->size);
    free(hdr->raw);
}

void fc_mem_get_stats(fc_mem_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    out->live_allocations = atomic_load_explicit(&g_stats.live_allocations,
                                                  memory_order_relaxed);
    out->live_bytes = atomic_load_explicit(&g_stats.live_bytes,
                                           memory_order_relaxed);
    out->total_allocations = atomic_load_explicit(&g_stats.total_allocations,
                                                   memory_order_relaxed);
    out->total_bytes = atomic_load_explicit(&g_stats.total_bytes,
                                            memory_order_relaxed);
    out->peak_live_bytes = atomic_load_explicit(&g_stats.peak_live_bytes,
                                                 memory_order_relaxed);
    out->failed_allocations = atomic_load_explicit(&g_stats.failed_allocations,
                                                    memory_order_relaxed);
}

void fc_mem_reset_stats(void)
{
    /* Live counters are left untouched; totals, peak and failed reset. */
    atomic_store_explicit(&g_stats.total_allocations, (size_t)0,
                          memory_order_relaxed);
    atomic_store_explicit(&g_stats.total_bytes, (size_t)0,
                          memory_order_relaxed);
    atomic_store_explicit(&g_stats.peak_live_bytes, (size_t)0,
                          memory_order_relaxed);
    atomic_store_explicit(&g_stats.failed_allocations, (size_t)0,
                          memory_order_relaxed);
}
