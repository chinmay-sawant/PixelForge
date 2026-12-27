#pragma once
#include <stddef.h>
#include <stdint.h>
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Pluggable allocator vtable. Passing NULL everywhere means the default
   allocator, which is fc_mem_* below and feeds the usage counters. */
typedef struct fc_allocator {
    void *(*malloc_fn)(void *ctx, size_t size);
    void *(*calloc_fn)(void *ctx, size_t count, size_t size);
    void *(*realloc_fn)(void *ctx, void *ptr, size_t size);
    void (*free_fn)(void *ctx, void *ptr);
    void *ctx;
} fc_allocator_t;

const fc_allocator_t *fc_allocator_default(void);
fc_status_t fc_allocator_validate(const fc_allocator_t *alloc);

void *fc_mem_alloc(const fc_allocator_t *alloc, size_t size);
void *fc_mem_calloc(const fc_allocator_t *alloc, size_t count, size_t size);
void *fc_mem_realloc(const fc_allocator_t *alloc, void *ptr, size_t size);
void fc_mem_free(const fc_allocator_t *alloc, void *ptr);
void *fc_mem_aligned_alloc(size_t size, size_t alignment);
void fc_mem_aligned_free(void *ptr);

typedef struct {
    size_t live_allocations;
    size_t live_bytes;
    size_t total_allocations;
    size_t total_bytes;
    size_t peak_live_bytes;
    size_t failed_allocations;
} fc_mem_stats_t;

void fc_mem_get_stats(fc_mem_stats_t *out);
void fc_mem_reset_stats(void); /* resets totals and peak, keeps live counters */

/* Arena: bump allocation over owned blocks. No individual free. */
typedef struct fc_arena fc_arena_t;
fc_status_t fc_arena_create(size_t block_size, const fc_allocator_t *alloc, fc_arena_t **out);
void *fc_arena_alloc(fc_arena_t *arena, size_t size);
void *fc_arena_alloc_aligned(fc_arena_t *arena, size_t size, size_t alignment);
void *fc_arena_calloc(fc_arena_t *arena, size_t count, size_t size);
void fc_arena_reset(fc_arena_t *arena);
void fc_arena_destroy(fc_arena_t *arena);
size_t fc_arena_bytes_used(const fc_arena_t *arena);
size_t fc_arena_bytes_capacity(const fc_arena_t *arena);

/* Pool: fixed-size blocks with a free list. Grows on demand. */
typedef struct fc_pool fc_pool_t;
fc_status_t fc_pool_create(size_t block_size, size_t alignment, const fc_allocator_t *alloc,
                           fc_pool_t **out);
void *fc_pool_acquire(fc_pool_t *pool);
void fc_pool_release(fc_pool_t *pool, void *ptr);
void fc_pool_destroy(fc_pool_t *pool);
size_t fc_pool_capacity(const fc_pool_t *pool);
size_t fc_pool_in_use(const fc_pool_t *pool);

#ifdef __cplusplus
}
#endif
