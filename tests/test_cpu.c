#include "framecore/fc_alloc.h"
#include "framecore/fc_cpu.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("PASS: %s\n", name);
    } else {
        printf("FAIL: %s\n", name);
        failures++;
    }
}

int main(void)
{
    static const fc_simd_backend_t backends[] = {
        FC_SIMD_SCALAR, FC_SIMD_SSE2, FC_SIMD_SSSE3, FC_SIMD_AVX2,
        FC_SIMD_AVX512, FC_SIMD_NEON, FC_SIMD_AUTO,
    };
    const size_t backend_count = sizeof(backends) / sizeof(backends[0]);

    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    const fc_cpu_features_t *features = fc_cpu_features();
    check(features != NULL, "fc_cpu_features() is non-NULL");
    if (features == NULL) {
        printf("FAIL: 1 check(s) failed\n");
        return 1;
    }
    printf("features: sse2=%d ssse3=%d sse41=%d avx=%d avx2=%d avx512f=%d "
           "avx512bw=%d neon=%d\n",
           features->sse2, features->ssse3, features->sse41, features->avx, features->avx2,
           features->avx512f, features->avx512bw, features->neon);
    printf("best backend: %s\n", fc_simd_backend_name(fc_simd_best_backend()));

    const fc_simd_backend_t best = fc_simd_best_backend();
    check(fc_cpu_features() == features, "feature detection is cached");
    check(fc_simd_backend_is_supported(best), "best backend is supported on this CPU");
    check(fc_simd_current_backend() == best, "current backend equals best with no override");

    check(fc_simd_backend_is_supported(FC_SIMD_SCALAR), "scalar backend is always supported");
    check(!fc_simd_backend_is_supported(FC_SIMD_AUTO), "AUTO is not a concrete supported backend");
    check(!fc_simd_backend_is_supported((fc_simd_backend_t)999),
          "unknown backend is not supported");

    int names_ok = 1;
    for (size_t i = 0; i < backend_count; i++) {
        if (fc_simd_backend_name(backends[i]) == NULL) {
            names_ok = 0;
        }
    }
    check(names_ok, "every backend name is non-NULL");
    check(strcmp(fc_simd_backend_name(FC_SIMD_SCALAR), "scalar") == 0, "scalar name");
    check(strcmp(fc_simd_backend_name(FC_SIMD_SSE2), "sse2") == 0, "sse2 name");
    check(strcmp(fc_simd_backend_name(FC_SIMD_SSSE3), "ssse3") == 0, "ssse3 name");
    check(strcmp(fc_simd_backend_name(FC_SIMD_AVX2), "avx2") == 0, "avx2 name");
    check(strcmp(fc_simd_backend_name(FC_SIMD_AVX512), "avx512") == 0, "avx512 name");
    check(strcmp(fc_simd_backend_name(FC_SIMD_NEON), "neon") == 0, "neon name");
    check(strcmp(fc_simd_backend_name(FC_SIMD_AUTO), "auto") == 0, "auto name");
    check(strcmp(fc_simd_backend_name((fc_simd_backend_t)999), "unknown") == 0,
          "unknown backend name");

    check(fc_simd_force_backend(FC_SIMD_SCALAR) == FC_OK, "force scalar returns FC_OK");
    check(fc_simd_current_backend() == FC_SIMD_SCALAR, "forced scalar backend is current");

    check(fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK, "force AUTO returns FC_OK");
    check(fc_simd_current_backend() == best, "force AUTO restores best backend");

    for (size_t i = 0; i < backend_count; i++) {
        const fc_simd_backend_t backend = backends[i];
        if (backend == FC_SIMD_AUTO) {
            continue;
        }
        check(fc_simd_force_backend(backend) == FC_OK, "forcing a backend does not error");
        if (fc_simd_backend_is_supported(backend)) {
            check(fc_simd_current_backend() == backend, "supported forced backend is current");
        } else {
            check(fc_simd_current_backend() != backend, "unsupported forced backend falls back");
            check(fc_simd_current_backend() == best,
                  "unsupported forced backend falls back to best");
        }
    }

    if (!fc_simd_backend_is_supported(FC_SIMD_AVX512)) {
        check(fc_simd_force_backend(FC_SIMD_AVX512) == FC_OK,
              "forcing unsupported AVX-512 is not an error");
        check(fc_simd_current_backend() != FC_SIMD_AVX512,
              "unsupported AVX-512 is not current on this CPU");
    }

    check(fc_simd_force_backend(FC_SIMD_AUTO) == FC_OK, "force AUTO again returns FC_OK");
    check(fc_simd_current_backend() == best, "current backend restored to best at end");

    check(fc_simd_force_backend((fc_simd_backend_t)999) == FC_ERR_INVALID_ARG,
          "forcing an unknown backend returns FC_ERR_INVALID_ARG");
    check(fc_simd_current_backend() == best,
          "unknown forced backend leaves current backend unchanged");

    memset(&after, 0, sizeof(after));
    fc_mem_get_stats(&after);
    check(after.live_allocations == baseline.live_allocations, "leak: live allocations");
    check(after.live_bytes == baseline.live_bytes, "leak: live bytes");

    if (failures != 0) {
        printf("FAIL: %d check(s) failed\n", failures);
        return 1;
    }
    printf("PASS: all checks passed\n");
    return 0;
}
