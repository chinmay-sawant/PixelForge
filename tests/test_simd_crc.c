/* Standalone tests for the CRC32/Adler32 SIMD kernels
 * (src/simd/fc_k_crc*.c, fc_k_adler*.c).
 *
 * Reference values come from the public fc_crc32()/fc_adler32() in
 * src/codec/fc_deflate.c, whose conventions the kernels mirror
 * (see fc_k_crc.h / fc_k_adler.h): fc_k_crc32(data, len, 0) must
 * equal fc_crc32(data, len), fc_k_adler32(data, len, 1) must equal
 * fc_adler32(data, len), and both must chain:
 *     k(b, len2, k(a, len1, init)) == public(a++b).
 * If fc_crc32()/fc_adler32() are later rewired to call these
 * dispatchers, every check here must still pass, because the
 * expected values then come from the dispatcher itself and the
 * known-answer vectors below pin the absolute results.
 *
 * Backends are exercised two ways: direct calls to
 * fc_k_*_<backend>() when fc_simd_backend_is_supported() says the
 * CPU can run them (unsupported backends are reported and skipped,
 * never executed), and the public fc_k_* dispatcher with each
 * backend forced via fc_simd_force_backend() (forcing an
 * unsupported backend must fall back, per fc_cpu.h, and stay
 * correct). */

#include "framecore/fc_alloc.h"
#include "framecore/fc_cpu.h"
#include "framecore/fc_deflate.h"

#include "../src/simd/fc_k_adler.h"
#include "../src/simd/fc_k_crc.h"

#include <stdio.h>
#include <string.h>

static int fc_checks;
static int fc_failures;

#define FC_CHECK(cond, ...)                                                                        \
    do {                                                                                           \
        fc_checks++;                                                                               \
        if (!(cond)) {                                                                             \
            fc_failures++;                                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
        }                                                                                          \
    } while (0)

#define FC_CHECK_EQ32(got, want, ...)                                                              \
    do {                                                                                           \
        const uint32_t fc_got_ = (got);                                                            \
        const uint32_t fc_want_ = (want);                                                          \
        fc_checks++;                                                                               \
        if (fc_got_ != fc_want_) {                                                                 \
            fc_failures++;                                                                         \
            printf("FAIL %s:%d: got 0x%08X want 0x%08X: ", __FILE__, __LINE__, (unsigned)fc_got_,  \
                   (unsigned)fc_want_);                                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
        }                                                                                          \
    } while (0)

typedef uint32_t (*fc_crc_fn_t)(const uint8_t *data, size_t len, uint32_t crc);
typedef uint32_t (*fc_adler_fn_t)(const uint8_t *data, size_t len, uint32_t adler);

typedef struct {
    const char *name;
    fc_crc_fn_t crc;
    fc_adler_fn_t adler;
    fc_simd_backend_t backend;
} fc_backend_entry_t;

static const fc_backend_entry_t fc_backends[] = {
    {"scalar", fc_k_crc32_scalar, fc_k_adler32_scalar, FC_SIMD_SCALAR},
    {"sse2", fc_k_crc32_sse2, fc_k_adler32_sse2, FC_SIMD_SSE2},
    {"avx2", fc_k_crc32_avx2, fc_k_adler32_avx2, FC_SIMD_AVX2},
    {"avx512", fc_k_crc32_avx512, fc_k_adler32_avx512, FC_SIMD_AVX512},
    {"neon", fc_k_crc32_neon, fc_k_adler32_neon, FC_SIMD_NEON},
};

static uint8_t fc_buf[100000];

static void fc_fill_buf(void)
{
    uint32_t state = 0x9E3779B9u;
    size_t i;
    for (i = 0; i < sizeof(fc_buf); i++) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        fc_buf[i] = (uint8_t)(state >> 24);
    }
}

static void fc_check_chaining(fc_crc_fn_t crc_fn, fc_adler_fn_t adler_fn, const char *name,
                              size_t len, uint32_t want_crc, uint32_t want_adler)
{
    /* Split points: start, 1, middle, last byte starts the tail. */
    size_t splits[4];
    size_t s;

    splits[0] = 0;
    splits[1] = len > 0 ? 1u : 0u;
    splits[2] = len / 2u;
    splits[3] = len > 0 ? len - 1u : 0u;

    for (s = 0; s < 4; s++) {
        const size_t split = splits[s];
        const uint32_t chained_crc = crc_fn(fc_buf + split, len - split, crc_fn(fc_buf, split, 0u));
        const uint32_t chained_adler =
            adler_fn(fc_buf + split, len - split, adler_fn(fc_buf, split, 1u));
        FC_CHECK_EQ32(chained_crc, want_crc, "%s crc chaining len=%zu split=%zu", name, len, split);
        FC_CHECK_EQ32(chained_adler, want_adler, "%s adler chaining len=%zu split=%zu", name, len,
                      split);
    }
}

int main(void)
{
    static const size_t lengths[] = {0, 1, 7, 8, 9, 15, 16, 31, 32, 33, 100, 5552, 5553, 100000};
    static const char crc_vector[] = "123456789";
    static const char adler_vector[] = "Wikipedia";
    const size_t n_lengths = sizeof(lengths) / sizeof(lengths[0]);
    size_t bi;
    size_t li;
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    fc_fill_buf();

    printf("best backend: %s\n", fc_simd_backend_name(fc_simd_best_backend()));
    for (bi = 0; bi < sizeof(fc_backends) / sizeof(fc_backends[0]); bi++) {
        printf("backend %-7s supported=%d\n", fc_backends[bi].name,
               fc_simd_backend_is_supported(fc_backends[bi].backend));
    }

    /* Known-answer vectors and empty/NULL conventions. */
    FC_CHECK_EQ32(fc_crc32((const uint8_t *)crc_vector, 9u), 0xCBF43926u,
                  "fc_crc32(\"123456789\")");
    FC_CHECK_EQ32(fc_k_crc32((const uint8_t *)crc_vector, 9u, 0u), 0xCBF43926u,
                  "fc_k_crc32(\"123456789\", 0)");
    FC_CHECK_EQ32(fc_adler32((const uint8_t *)adler_vector, 9u), 0x11E60398u,
                  "fc_adler32(\"Wikipedia\")");
    FC_CHECK_EQ32(fc_k_adler32((const uint8_t *)adler_vector, 9u, 1u), 0x11E60398u,
                  "fc_k_adler32(\"Wikipedia\", 1)");

    FC_CHECK_EQ32(fc_crc32(fc_buf, 0u), 0u, "fc_crc32 empty");
    FC_CHECK_EQ32(fc_k_crc32(fc_buf, 0u, 0u), 0u, "fc_k_crc32 empty init 0");
    FC_CHECK_EQ32(fc_k_crc32(NULL, 0u, 0u), 0u, "fc_k_crc32 NULL empty");
    FC_CHECK_EQ32(fc_k_crc32(fc_buf, 0u, 0x12345678u), 0x12345678u,
                  "fc_k_crc32 empty is identity on state");
    FC_CHECK_EQ32(fc_crc32(NULL, 5u), 0u, "fc_crc32 NULL len>0");
    FC_CHECK_EQ32(fc_k_crc32(NULL, 5u, 0u), 0u, "fc_k_crc32 NULL len>0");

    FC_CHECK_EQ32(fc_adler32(fc_buf, 0u), 1u, "fc_adler32 empty");
    FC_CHECK_EQ32(fc_k_adler32(fc_buf, 0u, 1u), 1u, "fc_k_adler32 empty init 1");
    FC_CHECK_EQ32(fc_k_adler32(NULL, 0u, 1u), 1u, "fc_k_adler32 NULL empty");
    FC_CHECK_EQ32(fc_k_adler32(fc_buf, 0u, 0xDEADBEEFu), 0xDEADBEEFu,
                  "fc_k_adler32 empty is identity on state");
    FC_CHECK_EQ32(fc_adler32(NULL, 5u), 0u, "fc_adler32 NULL len>0");
    FC_CHECK_EQ32(fc_k_adler32(NULL, 5u, 1u), 0u, "fc_k_adler32 NULL len>0");

    /* Direct backend calls (only where the CPU can run them). */
    for (bi = 0; bi < sizeof(fc_backends) / sizeof(fc_backends[0]); bi++) {
        const fc_backend_entry_t *be = &fc_backends[bi];
        if (!fc_simd_backend_is_supported(be->backend)) {
            printf("skip direct backend %s (unsupported here)\n", be->name);
            continue;
        }
        FC_CHECK_EQ32(be->crc((const uint8_t *)crc_vector, 9u, 0u), 0xCBF43926u,
                      "%s crc known vector", be->name);
        FC_CHECK_EQ32(be->adler((const uint8_t *)adler_vector, 9u, 1u), 0x11E60398u,
                      "%s adler known vector", be->name);
        for (li = 0; li < n_lengths; li++) {
            const size_t len = lengths[li];
            const uint32_t want_crc = fc_crc32(fc_buf, len);
            const uint32_t want_adler = fc_adler32(fc_buf, len);
            FC_CHECK_EQ32(be->crc(fc_buf, len, 0u), want_crc, "%s crc len=%zu", be->name, len);
            FC_CHECK_EQ32(be->adler(fc_buf, len, 1u), want_adler, "%s adler len=%zu", be->name,
                          len);
            fc_check_chaining(be->crc, be->adler, be->name, len, want_crc, want_adler);
        }
    }

    /* Dispatcher with each backend forced (unsupported forcing must
     * fall back through fc_simd_current_backend() and stay correct;
     * SSSE3 forcing exercises the _sse2 kernel's SSSE3 path). */
    {
        static const fc_simd_backend_t forced[] = {
            FC_SIMD_SCALAR, FC_SIMD_SSE2, FC_SIMD_SSSE3, FC_SIMD_AVX2, FC_SIMD_AVX512, FC_SIMD_NEON,
        };
        size_t fi;
        for (fi = 0; fi < sizeof(forced) / sizeof(forced[0]); fi++) {
            const fc_simd_backend_t want = forced[fi];
            FC_CHECK(fc_simd_force_backend(want) == FC_OK, "fc_simd_force_backend(%s)",
                     fc_simd_backend_name(want));
            printf("forced %-7s effective %s\n", fc_simd_backend_name(want),
                   fc_simd_backend_name(fc_simd_current_backend()));
            for (li = 0; li < n_lengths; li++) {
                const size_t len = lengths[li];
                const uint32_t want_crc = fc_crc32(fc_buf, len);
                const uint32_t want_adler = fc_adler32(fc_buf, len);
                FC_CHECK_EQ32(fc_k_crc32(fc_buf, len, 0u), want_crc,
                              "dispatcher(forced %s) crc len=%zu", fc_simd_backend_name(want), len);
                FC_CHECK_EQ32(fc_k_adler32(fc_buf, len, 1u), want_adler,
                              "dispatcher(forced %s) adler len=%zu", fc_simd_backend_name(want),
                              len);
                fc_check_chaining(fc_k_crc32, fc_k_adler32, "dispatcher", len, want_crc,
                                  want_adler);
            }
            FC_CHECK(fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK, "fc_simd_force_backend(AUTO)");
        }
    }

    /* Dispatcher, unforced (best backend). */
    for (li = 0; li < n_lengths; li++) {
        const size_t len = lengths[li];
        FC_CHECK_EQ32(fc_k_crc32(fc_buf, len, 0u), fc_crc32(fc_buf, len),
                      "dispatcher(best) crc len=%zu", len);
        FC_CHECK_EQ32(fc_k_adler32(fc_buf, len, 1u), fc_adler32(fc_buf, len),
                      "dispatcher(best) adler len=%zu", len);
    }

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    FC_CHECK(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    FC_CHECK(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    printf("%d checks, %d failures: %s\n", fc_checks, fc_failures,
           fc_failures == 0 ? "PASS" : "FAIL");
    return fc_failures == 0 ? 0 : 1;
}
