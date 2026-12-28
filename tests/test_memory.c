#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framecore/fc_alloc.h"
#include "framecore/fc_buffer.h"
#include "framecore/fc_checked.h"
#include "framecore/fc_error.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        g_checks++;                                                                                \
        if (cond) {                                                                                \
            printf("PASS: %s\n", (msg));                                                           \
        } else {                                                                                   \
            g_failures++;                                                                          \
            printf("FAIL: %s (%s:%d)\n", (msg), __FILE__, __LINE__);                               \
        }                                                                                          \
    } while (0)

/* Failing custom allocator: succeeds for `budget` allocation calls,
   then returns NULL. Realloc/free always go through when allowed. */
typedef struct {
    long budget;
} failing_ctx_t;

static void *failing_malloc(void *ctx, size_t size)
{
    failing_ctx_t *c = (failing_ctx_t *)ctx;
    if (c->budget <= 0) {
        return NULL;
    }
    c->budget--;
    return malloc(size);
}

static void *failing_calloc(void *ctx, size_t count, size_t size)
{
    failing_ctx_t *c = (failing_ctx_t *)ctx;
    if (c->budget <= 0) {
        return NULL;
    }
    c->budget--;
    return calloc(count, size);
}

static void *failing_realloc(void *ctx, void *ptr, size_t size)
{
    failing_ctx_t *c = (failing_ctx_t *)ctx;
    if (c->budget <= 0) {
        return NULL;
    }
    c->budget--;
    return realloc(ptr, size);
}

static void failing_free(void *ctx, void *ptr)
{
    (void)ctx;
    free(ptr);
}

static void test_checked(void)
{
    size_t out = 0;
    uint32_t out32 = 0;

    CHECK(fc_checked_add_size(2, 3, &out) == FC_OK && out == 5, "checked_add_size basic");
    CHECK(fc_checked_add_size(SIZE_MAX, 1, &out) == FC_ERR_OVERFLOW, "checked_add_size overflow");
    CHECK(fc_checked_add_size(SIZE_MAX, 0, &out) == FC_OK && out == SIZE_MAX,
          "checked_add_size boundary max+0");
    CHECK(fc_checked_add_size(1, 1, NULL) == FC_ERR_INVALID_ARG, "checked_add_size NULL out");
    CHECK(fc_checked_mul_size(6, 7, &out) == FC_OK && out == 42, "checked_mul_size basic");
    CHECK(fc_checked_mul_size(SIZE_MAX, 2, &out) == FC_ERR_OVERFLOW,
          "checked_mul_size SIZE_MAX*2 overflow");
    CHECK(fc_checked_mul_size(SIZE_MAX, 1, &out) == FC_OK && out == SIZE_MAX,
          "checked_mul_size boundary max*1");
    CHECK(fc_checked_mul_size(0, SIZE_MAX, &out) == FC_OK && out == 0,
          "checked_mul_size zero factor");
    CHECK(fc_checked_mul_size3(2, 3, 4, &out) == FC_OK && out == 24, "checked_mul_size3 basic");
    CHECK(fc_checked_mul_size3(SIZE_MAX, 2, 1, &out) == FC_ERR_OVERFLOW,
          "checked_mul_size3 first-step overflow");
    CHECK(fc_checked_mul_size3(2, 3, SIZE_MAX, &out) == FC_ERR_OVERFLOW,
          "checked_mul_size3 second-step overflow");
    CHECK(fc_checked_mul_size3(1, 2, 3, NULL) == FC_ERR_INVALID_ARG, "checked_mul_size3 NULL out");

    CHECK(fc_checked_add_u32(1, 2, &out32) == FC_OK && out32 == 3, "checked_add_u32 basic");
    CHECK(fc_checked_add_u32(UINT32_MAX, 1, &out32) == FC_ERR_OVERFLOW, "checked_add_u32 overflow");
    CHECK(fc_checked_add_u32(UINT32_MAX, 0, &out32) == FC_OK && out32 == UINT32_MAX,
          "checked_add_u32 boundary");
    CHECK(fc_checked_add_u32(1, 1, NULL) == FC_ERR_INVALID_ARG, "checked_add_u32 NULL out");
    CHECK(fc_checked_mul_u32(3, 4, &out32) == FC_OK && out32 == 12, "checked_mul_u32 basic");
    CHECK(fc_checked_mul_u32(UINT32_MAX, 2, &out32) == FC_ERR_OVERFLOW, "checked_mul_u32 overflow");
    CHECK(fc_checked_mul_u32(65535u, 65535u, &out32) == FC_OK && out32 == 0xFFFE0001u,
          "checked_mul_u32 boundary success");
    CHECK(fc_checked_mul_u32(65536u, 65536u, &out32) == FC_ERR_OVERFLOW,
          "checked_mul_u32 2^32 overflow");

    CHECK(fc_checked_align_up(0, 8, &out) == FC_OK && out == 0, "align_up zero value");
    CHECK(fc_checked_align_up(9, 8, &out) == FC_OK && out == 16, "align_up rounds up");
    CHECK(fc_checked_align_up(16, 8, &out) == FC_OK && out == 16, "align_up already aligned");
    CHECK(fc_checked_align_up(10, 3, &out) == FC_ERR_INVALID_ARG,
          "align_up non-power-of-two alignment");
    CHECK(fc_checked_align_up(10, 0, &out) == FC_ERR_INVALID_ARG, "align_up zero alignment");
    CHECK(fc_checked_align_up(SIZE_MAX, 8, &out) == FC_ERR_OVERFLOW, "align_up overflow");
    CHECK(fc_checked_align_up(5, 8, NULL) == FC_ERR_INVALID_ARG, "align_up NULL out");

    CHECK(fc_is_power_of_two_size(1) == 1, "is_pow2(1)");
    CHECK(fc_is_power_of_two_size(2) == 1, "is_pow2(2)");
    CHECK(fc_is_power_of_two_size(64) == 1, "is_pow2(64)");
    CHECK(fc_is_power_of_two_size(0) == 0, "is_pow2(0) false");
    CHECK(fc_is_power_of_two_size(3) == 0, "is_pow2(3) false");
    CHECK(fc_is_power_of_two_size(6) == 0, "is_pow2(6) false");
}

static void test_buffer(void)
{
    fc_buffer_t buf;
    fc_reader_t r;
    uint8_t v8 = 0;
    uint16_t v16 = 0;
    uint32_t v32 = 0;
    uint8_t bytes[8];
    size_t cap_before = 0;
    size_t pos_before = 0;
    uint32_t sentinel = 0xDEADBEEFu;
    uint8_t fill = 0;

    fc_buffer_init(&buf);
    CHECK(buf.data == NULL && buf.len == 0 && buf.cap == 0, "buffer init zero");
    CHECK(fc_buffer_append_u8(&buf, 0x42) == FC_OK && buf.len == 1 && buf.cap >= 64,
          "buffer append_u8 grows from 64");
    CHECK(fc_buffer_append_u16le(&buf, 0x1234) == FC_OK, "buffer append_u16le");
    CHECK(fc_buffer_append_u32be(&buf, 0xAABBCCDDu) == FC_OK, "buffer append_u32be");
    CHECK(fc_buffer_append_u32le(&buf, 0x01020304u) == FC_OK, "buffer append_u32le");
    CHECK(fc_buffer_append_u16be(&buf, 0x00FF) == FC_OK, "buffer append_u16be");
    CHECK(buf.len == 13, "buffer length after scalar appends");
    /* Raw byte checks for endianness. */
    CHECK(buf.data[0] == 0x42, "buffer byte0");
    CHECK(buf.data[1] == 0x34 && buf.data[2] == 0x12, "buffer u16le bytes");
    CHECK(buf.data[3] == 0xAA && buf.data[6] == 0xDD, "buffer u32be bytes");
    CHECK(buf.data[7] == 0x04 && buf.data[10] == 0x01, "buffer u32le bytes");

    /* Grow well past initial capacity. */
    cap_before = buf.cap;
    {
        uint8_t chunk[200];
        size_t i;
        for (i = 0; i < sizeof(chunk); i++) {
            chunk[i] = (uint8_t)i;
        }
        CHECK(fc_buffer_append(&buf, chunk, sizeof(chunk)) == FC_OK, "buffer append blob");
        CHECK(buf.cap > cap_before && buf.len == 13 + sizeof(chunk),
              "buffer grows beyond initial cap");
        CHECK(buf.data[13] == 0 && buf.data[13 + 199] == 199, "buffer blob contents");
    }
    CHECK(fc_buffer_append_fill(&buf, 0x7F, 3) == FC_OK && buf.len == 216, "buffer append_fill");
    CHECK(buf.data[213] == 0x7F && buf.data[215] == 0x7F, "buffer fill bytes");

    /* Reader roundtrip. */
    fc_reader_init(&r, buf.data, buf.len);
    CHECK(fc_reader_remaining(&r) == buf.len && !fc_reader_eof(&r), "reader remaining/eof");
    CHECK(fc_reader_peek_u8(&r, &fill) == FC_OK && fill == 0x42 && r.pos == 0,
          "reader peek does not advance");
    CHECK(fc_reader_read_u8(&r, &v8) == FC_OK && v8 == 0x42, "reader read_u8");
    CHECK(fc_reader_read_u16le(&r, &v16) == FC_OK && v16 == 0x1234, "reader read_u16le roundtrip");
    CHECK(fc_reader_read_u32be(&r, &v32) == FC_OK && v32 == 0xAABBCCDDu,
          "reader read_u32be roundtrip");
    CHECK(fc_reader_read_u16be(&r, &v16) == FC_OK, "reader read_u16be (skip stage)");
    /* Rewind manually to test u32le at a known offset: build fresh. */
    {
        fc_buffer_t b2;
        fc_reader_t r2;
        uint32_t got32 = 0;
        uint8_t got8 = 0;
        fc_buffer_init(&b2);
        (void)fc_buffer_append_u32le(&b2, 0x01020304u);
        (void)fc_buffer_append_u16be(&b2, 0xBEEF);
        fc_reader_init(&r2, b2.data, b2.len);
        CHECK(fc_reader_read_u32le(&r2, &got32) == FC_OK && got32 == 0x01020304u,
              "reader read_u32le roundtrip");
        CHECK(fc_reader_read_u16be(&r2, &v16) == FC_OK && v16 == 0xBEEF,
              "reader read_u16be roundtrip");
        CHECK(fc_reader_eof(&r2) == 1, "reader eof at end");
        (void)got8;
        fc_buffer_free(&b2);
    }

    /* Truncation: all-or-nothing, position and out untouched. */
    fc_reader_init(&r, buf.data, 1);
    pos_before = r.pos;
    v32 = sentinel;
    CHECK(fc_reader_read_u32le(&r, &v32) == FC_ERR_TRUNCATED, "reader truncated u32le");
    CHECK(r.pos == pos_before && v32 == sentinel,
          "reader truncated read is all-or-nothing (pos+out unchanged)");
    CHECK(fc_reader_skip(&r, 5) == FC_ERR_TRUNCATED && r.pos == pos_before,
          "reader truncated skip does not advance");
    memset(bytes, 0xAA, sizeof(bytes));
    CHECK(fc_reader_read_bytes(&r, bytes, 4) == FC_ERR_TRUNCATED && r.pos == pos_before &&
              bytes[0] == 0xAA,
          "reader truncated read_bytes does not advance or write");
    CHECK(fc_reader_read_u8(NULL, &v8) == FC_ERR_INVALID_ARG, "reader NULL reader");
    CHECK(fc_reader_read_u8(&r, NULL) == FC_ERR_INVALID_ARG, "reader NULL out");
    CHECK(fc_reader_skip(NULL, 1) == FC_ERR_INVALID_ARG, "reader skip NULL");
    CHECK(fc_reader_read_bytes(&r, NULL, 1) == FC_ERR_INVALID_ARG, "reader read_bytes NULL out");
    CHECK(fc_reader_remaining(NULL) == 0, "reader remaining NULL safe");

    /* Buffer invalid args / reset / free. */
    CHECK(fc_buffer_append(NULL, "x", 1) == FC_ERR_INVALID_ARG, "buffer append NULL buf");
    CHECK(fc_buffer_append(&buf, NULL, 1) == FC_ERR_INVALID_ARG, "buffer append NULL data");
    CHECK(fc_buffer_append(&buf, NULL, 0) == FC_OK, "buffer append zero len");
    CHECK(fc_buffer_reserve(NULL, 1) == FC_ERR_INVALID_ARG, "buffer reserve NULL");
    cap_before = buf.cap;
    fc_buffer_reset(&buf);
    CHECK(buf.len == 0 && buf.cap == cap_before && buf.data != NULL, "buffer reset keeps storage");
    fc_buffer_free(&buf);
    CHECK(buf.data == NULL && buf.len == 0 && buf.cap == 0, "buffer free zeroes struct");
    fc_buffer_free(NULL);
    fc_buffer_init(NULL);
    CHECK(1, "buffer NULL init/free safe (no crash)");
}

static void test_alloc_and_stats(const fc_mem_stats_t *base)
{
    fc_mem_stats_t s;
    void *p = NULL;
    void *q = NULL;
    uint8_t *bytes = NULL;
    size_t aligns[3];
    size_t i = 0;
    const fc_allocator_t *bad = NULL;
    fc_allocator_t incomplete;
    failing_ctx_t fctx;
    fc_allocator_t falloc;
    void *kept = NULL;
    void *shrunk = NULL;

    /* Validator. */
    CHECK(fc_allocator_validate(NULL) == FC_OK, "validate NULL allocator ok");
    CHECK(fc_allocator_validate(fc_allocator_default()) == FC_OK, "validate default ok");
    incomplete = *fc_allocator_default();
    incomplete.realloc_fn = NULL;
    CHECK(fc_allocator_validate(&incomplete) == FC_ERR_INVALID_ARG,
          "validate incomplete allocator rejected");
    bad = &incomplete;
    CHECK(fc_mem_alloc(bad, 16) == NULL, "alloc with invalid allocator returns NULL");

    /* Basic alloc/calloc/free + stats. */
    p = fc_mem_alloc(NULL, 32);
    CHECK(p != NULL, "mem_alloc succeeds");
    memset(p, 0x5A, 32);
    fc_mem_get_stats(&s);
    CHECK(s.live_allocations == base->live_allocations + 1, "stats live_allocations increments");
    CHECK(s.live_bytes >= base->live_bytes + 32, "stats live_bytes increments");
    CHECK(s.peak_live_bytes >= s.live_bytes, "stats peak tracks live");

    q = fc_mem_calloc(NULL, 8, 4);
    CHECK(q != NULL, "mem_calloc succeeds");
    bytes = (uint8_t *)q;
    CHECK(bytes[0] == 0 && bytes[31] == 0, "mem_calloc zeroes");
    CHECK(fc_mem_calloc(NULL, SIZE_MAX / 2 + 1, 2) == NULL, "mem_calloc overflow returns NULL");

    /* Realloc grow/shrink keeps contents. */
    p = fc_mem_realloc(NULL, p, 64);
    CHECK(p != NULL && ((uint8_t *)p)[0] == 0x5A && ((uint8_t *)p)[31] == 0x5A,
          "realloc grow keeps contents");
    memset(p, 0xA5, 64);
    p = fc_mem_realloc(NULL, p, 8);
    CHECK(p != NULL && ((uint8_t *)p)[0] == 0xA5 && ((uint8_t *)p)[7] == 0xA5,
          "realloc shrink keeps contents");
    shrunk = fc_mem_realloc(NULL, NULL, 16);
    CHECK(shrunk != NULL, "realloc NULL acts as alloc");
    fc_mem_free(NULL, shrunk);
    CHECK(fc_mem_realloc(NULL, p, 0) == NULL, "realloc size 0 frees and returns NULL");
    p = NULL;
    fc_mem_free(NULL, q);
    q = NULL;
    fc_mem_free(NULL, NULL);
    fc_mem_get_stats(&s);
    CHECK(s.live_allocations == base->live_allocations && s.live_bytes == base->live_bytes,
          "stats live returns to baseline after frees");

    /* Reset stats: totals/peak cleared, live kept. */
    {
        void *live = fc_mem_alloc(NULL, 24);
        fc_mem_stats_t before;
        fc_mem_get_stats(&before);
        fc_mem_reset_stats();
        fc_mem_get_stats(&s);
        CHECK(s.live_allocations == before.live_allocations && s.live_bytes == before.live_bytes,
              "reset_stats keeps live counters");
        CHECK(s.total_allocations == 0 && s.total_bytes == 0 && s.peak_live_bytes == 0,
              "reset_stats clears totals and peak");
        fc_mem_free(NULL, live);
    }
    fc_mem_get_stats(&s);
    CHECK(s.live_allocations == base->live_allocations, "stats baseline after reset test");

    /* Aligned allocations: 8 / 16 / 64. */
    aligns[0] = 8;
    aligns[1] = 16;
    aligns[2] = 64;
    for (i = 0; i < 3; i++) {
        void *ap = fc_mem_aligned_alloc(100, aligns[i]);
        char msg[64];
        snprintf(msg, sizeof(msg), "aligned_alloc %zu non-NULL", aligns[i]);
        CHECK(ap != NULL, msg);
        if (ap != NULL) {
            snprintf(msg, sizeof(msg), "aligned_alloc %zu alignment valid", aligns[i]);
            CHECK(((uintptr_t)ap % (uintptr_t)aligns[i]) == 0, msg);
            memset(ap, 0x11, 100);
            fc_mem_aligned_free(ap);
        }
    }
    CHECK(fc_mem_aligned_alloc(16, 0) == NULL, "aligned_alloc zero alignment NULL");
    CHECK(fc_mem_aligned_alloc(16, 3) == NULL, "aligned_alloc non-pow2 alignment NULL");
    fc_mem_aligned_free(NULL);
    fc_mem_get_stats(&s);
    CHECK(s.live_allocations == base->live_allocations && s.live_bytes == base->live_bytes,
          "aligned alloc/free returns to baseline");

    /* Failing custom allocator. */
    {
        fc_mem_stats_t before;
        fc_mem_stats_t after;
        void *first = NULL;
        void *second = NULL;
        fctx.budget = 1;
        falloc.malloc_fn = failing_malloc;
        falloc.calloc_fn = failing_calloc;
        falloc.realloc_fn = failing_realloc;
        falloc.free_fn = failing_free;
        falloc.ctx = &fctx;

        fc_mem_get_stats(&before);
        first = fc_mem_alloc(&falloc, 48);
        CHECK(first != NULL, "failing allocator: first alloc within budget");
        second = fc_mem_alloc(&falloc, 48);
        CHECK(second == NULL, "failing allocator: alloc beyond budget returns NULL");
        fc_mem_get_stats(&after);
        CHECK(after.failed_allocations == before.failed_allocations + 1,
              "failing allocator increments failed count");
        CHECK(after.live_allocations == before.live_allocations + 1 &&
                  after.live_bytes == before.live_bytes + 48,
              "failing allocator leaves live stats uncorrupted");
        /* Failing realloc leaves the original block usable. */
        memset(first, 0x33, 48);
        kept = fc_mem_realloc(&falloc, first, 4096);
        CHECK(kept == NULL && ((uint8_t *)first)[0] == 0x33,
              "failing realloc returns NULL, original intact");
        fc_mem_get_stats(&after);
        CHECK(after.live_bytes == before.live_bytes + 48,
              "failing realloc does not corrupt live_bytes");
        fc_mem_free(&falloc, first);
        fc_mem_get_stats(&after);
        CHECK(after.live_allocations == before.live_allocations &&
                  after.live_bytes == before.live_bytes,
              "custom allocator frees restore baseline");
    }
}

static void test_arena(const fc_mem_stats_t *base)
{
    fc_arena_t *arena = NULL;
    void *first_ptr = NULL;
    uint8_t *big = NULL;
    uint8_t *cz = NULL;
    size_t used_before = 0;
    int foreign = 42;
    fc_mem_stats_t s;

    CHECK(fc_arena_create(16, NULL, NULL) == FC_ERR_INVALID_ARG, "arena create NULL out invalid");
    CHECK(fc_arena_create(4096, NULL, &arena) == FC_OK && arena != NULL,
          "arena create (min block applied)");
    CHECK(fc_arena_bytes_capacity(arena) >= 4096, "arena capacity at least min block");
    CHECK(fc_arena_bytes_used(arena) == 0, "arena used starts zero");

    first_ptr = fc_arena_alloc(arena, 32);
    CHECK(first_ptr != NULL && ((uintptr_t)first_ptr % _Alignof(max_align_t)) == 0,
          "arena alloc aligned pointer");
    memset(first_ptr, 0xAB, 32);
    used_before = fc_arena_bytes_used(arena);
    CHECK(used_before >= 32, "arena bytes_used accounts allocation");

    cz = (uint8_t *)fc_arena_calloc(arena, 16, 4);
    CHECK(cz != NULL && cz[0] == 0 && cz[63] == 0, "arena calloc zeroes");
    CHECK(fc_arena_calloc(arena, SIZE_MAX / 2 + 1, 2) == NULL, "arena calloc overflow NULL");

    /* Aligned alloc inside arena. */
    {
        void *ap = fc_arena_alloc_aligned(arena, 24, 64);
        CHECK(ap != NULL && (((uintptr_t)ap) % 64u) == 0, "arena alloc_aligned 64 valid");
        if (ap != NULL) {
            memset(ap, 0x77, 24);
        }
    }
    CHECK(fc_arena_alloc_aligned(arena, 8, 3) == NULL, "arena alloc_aligned non-pow2 NULL");
    CHECK(fc_arena_alloc(NULL, 16) == NULL, "arena alloc NULL arena NULL");

    /* Oversize request gets a dedicated block. */
    big = (uint8_t *)fc_arena_alloc(arena, 100000);
    CHECK(big != NULL, "arena oversize alloc succeeds");
    if (big != NULL) {
        memset(big, 0xCD, 100000);
        CHECK(big[0] == 0xCD && big[99999] == 0xCD, "arena oversize contents");
    }
    CHECK(fc_arena_bytes_capacity(arena) >= 100000, "arena capacity covers oversize block");
    CHECK(fc_arena_bytes_used(arena) >= 100000, "arena used covers oversize");

    /* Reset: first block kept, bump restarted, reuse same address. */
    fc_arena_reset(arena);
    CHECK(fc_arena_bytes_used(arena) == 0, "arena reset zeroes used");
    {
        void *again = fc_arena_alloc(arena, 32);
        CHECK(again == first_ptr, "arena reset reuses first block address");
        CHECK(again != NULL, "arena alloc after reset succeeds");
    }
    (void)foreign;
    fc_arena_destroy(arena);
    arena = NULL;
    fc_arena_destroy(NULL);
    CHECK(fc_arena_bytes_used(NULL) == 0 && fc_arena_bytes_capacity(NULL) == 0,
          "arena NULL counters safe");
    fc_mem_get_stats(&s);
    CHECK(s.live_allocations == base->live_allocations && s.live_bytes == base->live_bytes,
          "arena destroy returns stats to baseline");
}

static int cmp_void_ptr(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)(*(void *const *)a);
    uintptr_t y = (uintptr_t)(*(void *const *)b);
    return (x > y) - (x < y);
}

static void test_pool(const fc_mem_stats_t *base)
{
    fc_pool_t *pool = NULL;
    void *a = NULL;
    void *b = NULL;
    void *c = NULL;
    int stack_var = 0;
    size_t cap_before = 0;
    fc_mem_stats_t s;
    int i = 0;
    int all_ok = 1;
    void *many[200];

    CHECK(fc_pool_create(32, 8, NULL, NULL) == FC_ERR_INVALID_ARG, "pool create NULL out invalid");
    CHECK(fc_pool_create(32, 3, NULL, &pool) == FC_ERR_INVALID_ARG && pool == NULL,
          "pool create non-pow2 alignment invalid");
    CHECK(fc_pool_create(32, 16, NULL, &pool) == FC_OK && pool != NULL, "pool create succeeds");
    CHECK(fc_pool_capacity(pool) == 0 && fc_pool_in_use(pool) == 0,
          "pool counters start zero (lazy chunks)");
    CHECK(fc_pool_acquire(NULL) == NULL, "pool acquire NULL pool NULL");

    a = fc_pool_acquire(pool);
    b = fc_pool_acquire(pool);
    CHECK(a != NULL && b != NULL && a != b, "pool acquire distinct blocks");
    CHECK(a != NULL && (((uintptr_t)a) % 16u) == 0, "pool block alignment");
    CHECK(fc_pool_in_use(pool) == 2, "pool in_use tracks acquires");
    cap_before = fc_pool_capacity(pool);
    CHECK(cap_before >= 2, "pool capacity grows on acquire");
    if (a != NULL) {
        memset(a, 0x99, 32);
    }

    fc_pool_release(pool, a);
    CHECK(fc_pool_in_use(pool) == 1, "pool in_use decrements on release");
    c = fc_pool_acquire(pool);
    CHECK(c == a, "pool released block handed back first (LIFO reuse)");

    /* Foreign / NULL releases ignored safely. */
    fc_pool_release(pool, &stack_var);
    fc_pool_release(pool, NULL);
    fc_pool_release(NULL, b);
    CHECK(fc_pool_in_use(pool) == 2, "pool foreign/NULL release ignored");

    /* Exercise chunk growth with many blocks. */
    for (i = 0; i < 200; i++) {
        many[i] = fc_pool_acquire(pool);
        if (many[i] == NULL) {
            all_ok = 0;
        }
    }
    CHECK(all_ok, "pool acquires many blocks across chunks");
    CHECK(fc_pool_capacity(pool) >= 202, "pool capacity grows across chunks");
    (void)cap_before;
    for (i = 0; i < 200; i++) {
        if (many[i] != NULL) {
            memset(many[i], (int)(i & 0xFF), 32);
        }
    }
    for (i = 0; i < 200; i++) {
        fc_pool_release(pool, many[i]);
    }
    fc_pool_release(pool, b);
    fc_pool_release(pool, c);
    CHECK(fc_pool_in_use(pool) == 0, "pool in_use returns to zero");

    fc_pool_destroy(pool);
    pool = NULL;
    /* Alignment above max_align_t must still hold for block bases. */
    CHECK(fc_pool_create(32, 64, NULL, &pool) == FC_OK && pool != NULL,
          "pool create 64-aligned succeeds");
    if (pool != NULL) {
        void *p64 = fc_pool_acquire(pool);
        void *p64b = fc_pool_acquire(pool);
        CHECK(p64 != NULL && (((uintptr_t)p64) % 64u) == 0, "pool 64-aligned block base");
        CHECK(p64b != NULL && p64b != p64 && (((uintptr_t)p64b) % 64u) == 0,
              "pool 64-aligned second block base");
        fc_pool_release(pool, p64);
        fc_pool_release(pool, p64b);
        fc_pool_destroy(pool);
        pool = NULL;
    }
    fc_pool_destroy(NULL);
    CHECK(fc_pool_capacity(NULL) == 0 && fc_pool_in_use(NULL) == 0, "pool NULL counters safe");

    /* Alignment 1 with a 3-byte block: free-list pointers stored in
       blocks require void*-aligned blocks, so the effective alignment
       (and hence block spacing) must be raised above the request. */
    CHECK(fc_pool_create(3, 1, NULL, &pool) == FC_OK && pool != NULL,
          "pool create alignment 1 block_size 3 succeeds");
    if (pool != NULL) {
        void *p1 = fc_pool_acquire(pool);
        void *p2 = fc_pool_acquire(pool);
        CHECK(p1 != NULL && p2 != NULL && p1 != p2, "pool align-1 acquire distinct blocks");
        CHECK(p1 != NULL && (((uintptr_t)p1) % (uintptr_t)_Alignof(void *)) == 0,
              "pool align-1 block is void*-aligned (first)");
        CHECK(p2 != NULL && (((uintptr_t)p2) % (uintptr_t)_Alignof(void *)) == 0,
              "pool align-1 block is void*-aligned (second)");
        if (p1 != NULL) {
            memset(p1, 0x11, 3);
        }
        if (p2 != NULL) {
            memset(p2, 0x22, 3);
        }
        CHECK(p1 != NULL && p2 != NULL && ((uint8_t *)p1)[2] == 0x11 &&
                  ((uint8_t *)p2)[2] == 0x22,
              "pool align-1 blocks do not overlap");
        fc_pool_release(pool, p1);
        fc_pool_release(pool, p2);
        CHECK(fc_pool_in_use(pool) == 0, "pool align-1 in_use returns to zero");
        {
            void *again = fc_pool_acquire(pool);
            CHECK(again != NULL, "pool align-1 reacquire after releases works");
            fc_pool_release(pool, again);
        }
        fc_pool_destroy(pool);
        pool = NULL;
    }

    /* Double release must be a safe no-op: the block must not be
       threaded onto the free list twice (which would cycle the list
       and hand the same block out twice). */
    CHECK(fc_pool_create(8192, 8, NULL, &pool) == FC_OK && pool != NULL,
          "pool create for double-release test succeeds");
    if (pool != NULL) {
        void *p = fc_pool_acquire(pool);
        void *q = NULL;
        void *r = NULL;
        void *extra = NULL;
        size_t want = 0;
        size_t n = 0;
        size_t k = 0;
        void *all[64];
        int unique = 1;

        fc_pool_release(pool, p);
        fc_pool_release(pool, p); /* double release */
        CHECK(fc_pool_in_use(pool) == 0, "pool double-release ignored (in_use unchanged)");
        q = fc_pool_acquire(pool);
        CHECK(q == p && q != NULL, "pool double-release: block handed back exactly once");
        r = fc_pool_acquire(pool);
        CHECK(r != NULL && r != q, "pool double-release: next acquire distinct (no cycle)");

        /* Fill the chunk and check every live block is unique. */
        want = fc_pool_capacity(pool);
        all[n++] = q;
        all[n++] = r;
        while (n < want && n < sizeof(all) / sizeof(all[0])) {
            void *next = fc_pool_acquire(pool);
            if (next == NULL) {
                break;
            }
            all[n++] = next;
        }
        CHECK(n == want && fc_pool_in_use(pool) == want,
              "pool double-release: capacity-many blocks acquired");
        qsort(all, n, sizeof(all[0]), cmp_void_ptr);
        for (k = 1; k < n; k++) {
            if (all[k] == all[k - 1]) {
                unique = 0;
            }
        }
        CHECK(unique, "pool double-release: all acquired blocks unique");
        extra = fc_pool_acquire(pool); /* crosses into a fresh chunk */
        CHECK(extra != NULL, "pool double-release: acquire beyond capacity works");
        if (extra != NULL) {
            for (k = 0; k < n; k++) {
                if (extra == all[k]) {
                    unique = 0;
                }
            }
            CHECK(unique, "pool double-release: new-chunk block distinct from all");
            fc_pool_release(pool, extra);
        }
        for (k = 0; k < n; k++) {
            fc_pool_release(pool, all[k]);
        }
        CHECK(fc_pool_in_use(pool) == 0, "pool double-release: in_use returns to zero");
        fc_pool_destroy(pool);
        pool = NULL;
    }

    fc_mem_get_stats(&s);
    CHECK(s.live_allocations == base->live_allocations && s.live_bytes == base->live_bytes,
          "pool destroy returns stats to baseline");
}

int main(void)
{
    fc_mem_stats_t base;
    fc_mem_stats_t final_stats;

    fc_mem_get_stats(&base);

    test_checked();
    test_buffer();
    test_alloc_and_stats(&base);
    test_arena(&base);
    test_pool(&base);

    fc_mem_get_stats(&final_stats);
    CHECK(final_stats.live_allocations == base.live_allocations &&
              final_stats.live_bytes == base.live_bytes,
          "FINAL leak check: live counters at baseline");

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return (g_failures == 0) ? 0 : 1;
}
