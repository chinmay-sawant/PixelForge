#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FC_ARENA_MIN_BLOCK 4096u

typedef struct fc_arena_block {
    struct fc_arena_block *next;
    size_t capacity; /* payload bytes */
    size_t used;     /* payload bytes consumed (incl. alignment padding) */
} fc_arena_block_t;

struct fc_arena {
    const fc_allocator_t *alloc;
    size_t block_size;
    fc_arena_block_t *head; /* first block (kept across reset) */
    fc_arena_block_t *tail;
    fc_arena_block_t *current; /* block currently being bumped */
    size_t bytes_used;
    size_t bytes_capacity;
};

static size_t fc_arena_header_bytes(void)
{
    /* Header struct followed by payload; payload start aligned to
       max_align_t so default allocations are maximally aligned. Both
       inputs are compile-time constants: _Alignof(max_align_t) is a
       power of two and sizeof the block header is far from overflow,
       so this mask form gives exactly the value fc_checked_align_up
       returned for them, without a call on every allocation. */
    return (sizeof(fc_arena_block_t) + (_Alignof(max_align_t) - 1u)) &
           ~(size_t)(_Alignof(max_align_t) - 1u);
}

static uint8_t *fc_arena_block_payload(fc_arena_block_t *block)
{
    return (uint8_t *)block + fc_arena_header_bytes();
}

static fc_arena_block_t *fc_arena_new_block(fc_arena_t *arena, size_t payload_capacity)
{
    size_t total = 0;
    fc_arena_block_t *block = NULL;

    if (fc_checked_add_size(payload_capacity, fc_arena_header_bytes(), &total) != FC_OK) {
        return NULL;
    }
    block = (fc_arena_block_t *)fc_mem_alloc(arena->alloc, total);
    if (block == NULL) {
        return NULL;
    }
    block->next = NULL;
    block->capacity = payload_capacity;
    block->used = 0;
    arena->bytes_capacity += payload_capacity;
    return block;
}

static void fc_arena_link_block(fc_arena_t *arena, fc_arena_block_t *block)
{
    if (arena->tail == NULL) {
        arena->head = block;
        arena->tail = block;
    } else {
        arena->tail->next = block;
        arena->tail = block;
    }
    arena->current = block;
}

fc_status_t fc_arena_create(size_t block_size, const fc_allocator_t *alloc, fc_arena_t **out)
{
    fc_arena_t *arena = NULL;
    fc_arena_block_t *first = NULL;
    size_t effective_block = block_size;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (fc_allocator_validate(alloc) != FC_OK) {
        return FC_ERR_INVALID_ARG;
    }
    if (effective_block < (size_t)FC_ARENA_MIN_BLOCK) {
        effective_block = (size_t)FC_ARENA_MIN_BLOCK;
    }
    arena = (fc_arena_t *)fc_mem_alloc(alloc, sizeof(*arena));
    if (arena == NULL) {
        return FC_ERR_OOM;
    }
    arena->alloc = alloc;
    arena->block_size = effective_block;
    arena->head = NULL;
    arena->tail = NULL;
    arena->current = NULL;
    arena->bytes_used = 0;
    arena->bytes_capacity = 0;

    first = fc_arena_new_block(arena, effective_block);
    if (first == NULL) {
        fc_mem_free(alloc, arena);
        return FC_ERR_OOM;
    }
    fc_arena_link_block(arena, first);
    *out = arena;
    return FC_OK;
}

void *fc_arena_alloc_aligned(fc_arena_t *arena, size_t size, size_t alignment)
{
    size_t effective_alignment = alignment;
    size_t align_mask = 0;
    size_t request = size;

    if (arena == NULL) {
        return NULL;
    }
    if (alignment == 0 || !fc_is_power_of_two_size(alignment)) {
        return NULL;
    }
    if (effective_alignment < _Alignof(max_align_t)) {
        effective_alignment = _Alignof(max_align_t);
    }
    align_mask = effective_alignment - 1;
    if (request == 0) {
        request = 1;
    }

    for (;;) {
        fc_arena_block_t *block = arena->current;
        uint8_t *payload;
        uintptr_t raw_addr;
        uintptr_t aligned_addr;
        size_t offset;
        size_t new_used = 0;

        if (block == NULL) {
            block = fc_arena_new_block(arena, arena->block_size);
            if (block == NULL) {
                return NULL;
            }
            fc_arena_link_block(arena, block);
        }
        payload = fc_arena_block_payload(block);
        raw_addr = (uintptr_t)(payload + block->used);
        aligned_addr = (raw_addr + (uintptr_t)align_mask) &
                       ~(uintptr_t)align_mask;
        offset = (size_t)(aligned_addr - (uintptr_t)payload);
        if (fc_checked_add_size(offset, request, &new_used) == FC_OK &&
            new_used <= block->capacity) {
            void *result = payload + offset;
            arena->bytes_used += (new_used - block->used);
            block->used = new_used;
            return result;
        }
        /* Does not fit in current block: make a fresh block.  Its
           payload capacity is at least block_size, or exactly enough
           for this (oversize) request including alignment padding. */
        {
            /* Padding depends on the fresh block's payload address,
               which we do not know yet; bound it by alignment-1. */
            size_t padding = align_mask;
            size_t needed_payload = 0;
            if (fc_checked_add_size(request, padding, &needed_payload) != FC_OK) {
                return NULL;
            }
            block = fc_arena_new_block(
                arena, (needed_payload > arena->block_size) ? needed_payload : arena->block_size);
            if (block == NULL) {
                return NULL;
            }
            fc_arena_link_block(arena, block);
            /* Loop again: retry fitting (now guaranteed to fit unless
               alignment padding in the fresh block is worse than the
               bound, which cannot happen since padding <= align-1). */
        }
    }
}

void *fc_arena_alloc(fc_arena_t *arena, size_t size)
{
    return fc_arena_alloc_aligned(arena, size, _Alignof(max_align_t));
}

void *fc_arena_calloc(fc_arena_t *arena, size_t count, size_t size)
{
    size_t total = 0;
    void *ptr = NULL;

    if (arena == NULL) {
        return NULL;
    }
    if (fc_checked_mul_size(count, size, &total) != FC_OK) {
        return NULL;
    }
    ptr = fc_arena_alloc(arena, total);
    if (ptr == NULL) {
        return NULL;
    }
    /* total passed the checked multiply above and ptr holds total bytes. */
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(ptr, 0, total);
    return ptr;
}

void fc_arena_reset(fc_arena_t *arena)
{
    fc_arena_block_t *block = NULL;

    if (arena == NULL) {
        return;
    }
    /* Keep the first block, free every later block, restart bump. */
    if (arena->head == NULL) {
        arena->current = NULL;
        arena->bytes_used = 0;
        arena->bytes_capacity = 0;
        return;
    }
    block = arena->head->next;
    while (block != NULL) {
        fc_arena_block_t *next = block->next;
        arena->bytes_used -= block->used;
        arena->bytes_capacity -= block->capacity;
        fc_mem_free(arena->alloc, block);
        block = next;
    }
    arena->head->next = NULL;
    arena->head->used = 0;
    arena->tail = arena->head;
    arena->current = arena->head;
    arena->bytes_used = 0;
}

void fc_arena_destroy(fc_arena_t *arena)
{
    fc_arena_block_t *block = NULL;
    const fc_allocator_t *alloc = NULL;

    if (arena == NULL) {
        return;
    }
    alloc = arena->alloc;
    block = arena->head;
    while (block != NULL) {
        fc_arena_block_t *next = block->next;
        fc_mem_free(alloc, block);
        block = next;
    }
    fc_mem_free(alloc, arena);
}

size_t fc_arena_bytes_used(const fc_arena_t *arena)
{
    if (arena == NULL) {
        return 0;
    }
    return arena->bytes_used;
}

size_t fc_arena_bytes_capacity(const fc_arena_t *arena)
{
    if (arena == NULL) {
        return 0;
    }
    return arena->bytes_capacity;
}
