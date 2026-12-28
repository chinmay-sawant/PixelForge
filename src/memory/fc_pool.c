#include "framecore/fc_alloc.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Chunk allocation layout: [fc_pool_chunk_t header][in-use bitmap]
   [alignment padding][blocks]. The bitmap lives in trailing space in
   the same allocation as the header: one bit per block (1 = in use),
   ceil(block_count / 64) uint64_t words. It tracks block ownership so
   a double release can be detected and ignored instead of threading
   the same block onto the free list twice (which would cycle it). */
typedef struct fc_pool_chunk {
    struct fc_pool_chunk *next;
    size_t block_count;
    uint64_t *in_use_bitmap; /* ceil(block_count/64) words after the header */
    uint8_t *blocks; /* first block; aligned to the pool alignment */
} fc_pool_chunk_t;

struct fc_pool {
    const fc_allocator_t *alloc;
    size_t block_size; /* effective: >= sizeof(void*), multiple of alignment */
    size_t alignment;
    size_t blocks_per_chunk;
    fc_pool_chunk_t *chunks;
    void *free_list; /* threaded through free blocks */
    size_t capacity;
    size_t in_use;
};

static size_t fc_pool_header_bytes(void)
{
    size_t aligned = 0;
    (void)fc_checked_align_up(sizeof(fc_pool_chunk_t), _Alignof(max_align_t), &aligned);
    return aligned;
}

static int fc_pool_bitmap_test(const fc_pool_chunk_t *chunk, size_t index)
{
    return (int)((chunk->in_use_bitmap[index / 64] >> (index % 64)) & 1u);
}

static void fc_pool_bitmap_set(fc_pool_chunk_t *chunk, size_t index)
{
    chunk->in_use_bitmap[index / 64] |= (uint64_t)1 << (index % 64);
}

static void fc_pool_bitmap_clear(fc_pool_chunk_t *chunk, size_t index)
{
    chunk->in_use_bitmap[index / 64] &= ~((uint64_t)1 << (index % 64));
}

/* Find the chunk owning ptr and, when index_out is non-NULL, the block
   index within it. Returns NULL for foreign pointers and for pointers
   inside a chunk that are not block-aligned. */
static fc_pool_chunk_t *fc_pool_find_chunk(fc_pool_t *pool, const void *ptr,
                                           size_t *index_out)
{
    fc_pool_chunk_t *chunk = NULL;
    uintptr_t addr = (uintptr_t)ptr;

    for (chunk = pool->chunks; chunk != NULL; chunk = chunk->next) {
        uintptr_t start = (uintptr_t)chunk->blocks;
        uintptr_t end = start + (uintptr_t)(chunk->block_count * pool->block_size);
        if (addr >= start && addr < end) {
            size_t offset = (size_t)(addr - start);
            if ((offset % pool->block_size) != 0) {
                return NULL;
            }
            if (index_out != NULL) {
                *index_out = offset / pool->block_size;
            }
            return chunk;
        }
    }
    return NULL;
}

static int fc_pool_grow(fc_pool_t *pool)
{
    size_t payload = 0;
    size_t total = 0;
    fc_pool_chunk_t *chunk = NULL;
    uint8_t *blocks = NULL;
    size_t i = 0;

    if (fc_checked_mul_size(pool->blocks_per_chunk, pool->block_size, &payload) != FC_OK) {
        return 0;
    }
    /* Reserve header, in-use bitmap, and up to alignment-1 bytes so the
       block array itself can start at the (effective) pool alignment.
       The raw allocation comes from the pool allocator, so aligning
       the blocks inside the reservation -- rather than requiring an
       aligned allocation from fc_mem_aligned_alloc, which bypasses the
       pool allocator -- guarantees block alignment for any base. */
    {
        size_t bitmap_words = (pool->blocks_per_chunk + 63) / 64;
        size_t bitmap_bytes = 0;
        size_t prefix = 0;
        if (fc_checked_mul_size(bitmap_words, sizeof(uint64_t), &bitmap_bytes) != FC_OK ||
            fc_checked_add_size(fc_pool_header_bytes(), bitmap_bytes, &prefix) != FC_OK ||
            fc_checked_add_size(payload, prefix, &total) != FC_OK ||
            fc_checked_add_size(total, pool->alignment - 1, &total) != FC_OK) {
            return 0;
        }
        chunk = (fc_pool_chunk_t *)fc_mem_alloc(pool->alloc, total);
        if (chunk == NULL) {
            return 0;
        }
        chunk->next = pool->chunks;
        chunk->block_count = pool->blocks_per_chunk;
        /* header_bytes is a multiple of _Alignof(max_align_t), so the
           bitmap words after the header are uint64_t-aligned. All
           blocks start out free, hence the zeroed bitmap. */
        chunk->in_use_bitmap =
            (uint64_t *)((uint8_t *)chunk + fc_pool_header_bytes());
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(chunk->in_use_bitmap, 0, bitmap_bytes);
        {
            uintptr_t raw_addr = (uintptr_t)chunk + prefix;
            uintptr_t aligned_addr = (raw_addr + (uintptr_t)(pool->alignment - 1)) &
                                     ~(uintptr_t)(pool->alignment - 1);
            /* Pointer arithmetic from chunk, so there is no
               integer-to-pointer cast. */
            chunk->blocks =
                (uint8_t *)chunk + prefix + (size_t)(aligned_addr - raw_addr);
        }
    }
    pool->chunks = chunk;
    blocks = chunk->blocks;
    pool->capacity += pool->blocks_per_chunk;
    /* Thread every block onto the free list. */
    for (i = pool->blocks_per_chunk; i > 0; i--) {
        uint8_t *block = blocks + ((i - 1) * pool->block_size);
        void **slot = (void **)block;
        *slot = pool->free_list;
        pool->free_list = block;
    }
    return 1;
}

fc_status_t fc_pool_create(size_t block_size, size_t alignment, const fc_allocator_t *alloc,
                           fc_pool_t **out)
{
    fc_pool_t *pool = NULL;
    size_t effective_alignment = alignment;
    size_t need = block_size;
    size_t rounded = 0;
    size_t blocks_per_chunk = 64;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (fc_allocator_validate(alloc) != FC_OK) {
        return FC_ERR_INVALID_ARG;
    }
    if (effective_alignment == 0) {
        effective_alignment = _Alignof(max_align_t);
    } else if (!fc_is_power_of_two_size(effective_alignment)) {
        return FC_ERR_INVALID_ARG;
    }
    /* Free-list next pointers are stored inside free blocks, so every
       block must admit a void * store: raise the effective alignment
       to at least _Alignof(void *). Without this, alignment 1 with a
       block_size that is not a multiple of sizeof(void *) would space
       blocks at unaligned offsets and make *(void **)block UB. */
    if (effective_alignment < _Alignof(void *)) {
        effective_alignment = _Alignof(void *);
    }
    if (need < sizeof(void *)) {
        need = sizeof(void *);
    }
    if (fc_checked_align_up(need, effective_alignment, &rounded) != FC_OK) {
        return FC_ERR_OVERFLOW;
    }
    /* ~64 KiB per chunk, at most 64 blocks, at least 1. */
    if (rounded != 0) {
        size_t by_bytes = (size_t)65536u / rounded;
        if (by_bytes < 1) {
            blocks_per_chunk = 1;
        } else if (by_bytes < 64) {
            blocks_per_chunk = by_bytes;
        } else {
            blocks_per_chunk = 64;
        }
    }

    pool = (fc_pool_t *)fc_mem_alloc(alloc, sizeof(*pool));
    if (pool == NULL) {
        return FC_ERR_OOM;
    }
    pool->alloc = alloc;
    pool->block_size = rounded;
    pool->alignment = effective_alignment;
    pool->blocks_per_chunk = blocks_per_chunk;
    pool->chunks = NULL;
    pool->free_list = NULL;
    pool->capacity = 0;
    pool->in_use = 0;
    *out = pool;
    return FC_OK;
}

void *fc_pool_acquire(fc_pool_t *pool)
{
    void *block = NULL;

    if (pool == NULL) {
        return NULL;
    }
    if (pool->free_list == NULL) {
        if (!fc_pool_grow(pool)) {
            return NULL;
        }
    }
    block = pool->free_list;
    if (block == NULL) {
        /* grow() either threads at least one block and returns 1, or
           returns 0 above. This guards the invariant directly. */
        return NULL;
    }
    {
        /* Mark the block in use before handing it out, so release()
           can tell a live block from a double release. The free list
           only ever holds blocks from this pool's chunks, so the
           lookup cannot fail; bail out without popping if it does. */
        size_t index = 0;
        fc_pool_chunk_t *chunk = fc_pool_find_chunk(pool, block, &index);
        if (chunk == NULL) {
            return NULL;
        }
        pool->free_list = *(void **)block;
        fc_pool_bitmap_set(chunk, index);
        pool->in_use += 1;
    }
    return block;
}

/* Release semantics: releasing a pointer this pool does not own, a
   non-block-aligned interior pointer, or a block that is not currently
   in use (a double release) is a silent no-op. Release returns void,
   so there is no error channel; silently ignoring a double release
   keeps the free list sound -- pushing the block a second time would
   create a cycle and hand the same block out twice. Correct programs
   (each acquired block released at most once) are unaffected. */
void fc_pool_release(fc_pool_t *pool, void *ptr)
{
    size_t index = 0;
    fc_pool_chunk_t *chunk = NULL;

    if (pool == NULL || ptr == NULL) {
        return;
    }
    chunk = fc_pool_find_chunk(pool, ptr, &index);
    if (chunk == NULL) {
        return; /* foreign or not block-aligned: ignore safely */
    }
    if (!fc_pool_bitmap_test(chunk, index)) {
        return; /* double release: already free, ignore */
    }
    fc_pool_bitmap_clear(chunk, index);
    *(void **)ptr = pool->free_list;
    pool->free_list = ptr;
    if (pool->in_use > 0) {
        pool->in_use -= 1;
    }
}

void fc_pool_destroy(fc_pool_t *pool)
{
    fc_pool_chunk_t *chunk = NULL;
    const fc_allocator_t *alloc = NULL;

    if (pool == NULL) {
        return;
    }
    alloc = pool->alloc;
    chunk = pool->chunks;
    while (chunk != NULL) {
        fc_pool_chunk_t *next = chunk->next;
        fc_mem_free(alloc, chunk);
        chunk = next;
    }
    fc_mem_free(alloc, pool);
}

size_t fc_pool_capacity(const fc_pool_t *pool)
{
    if (pool == NULL) {
        return 0;
    }
    return pool->capacity;
}

size_t fc_pool_in_use(const fc_pool_t *pool)
{
    if (pool == NULL) {
        return 0;
    }
    return pool->in_use;
}
