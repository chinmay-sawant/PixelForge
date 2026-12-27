#include "framecore/fc_cpu.h"
#include "framecore/fc_error.h"

#include <stdatomic.h>
#include <threads.h>

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__GNUC__) || defined(__clang__)
#include <cpuid.h>
#endif
#endif

#if defined(__linux__) && defined(__aarch64__)
#include <sys/auxv.h>
#endif

static fc_cpu_features_t fc_features_cache;
/* ONCE_FLAG_INIT/once_flag come from <threads.h>; include-cleaner maps them to C++ <mutex>, wrong for C. */
// NOLINTNEXTLINE(misc-include-cleaner)
static once_flag fc_features_once = ONCE_FLAG_INIT;

/* 0 means no override (AUTO). Otherwise the forced backend value plus one,
   so that forcing FC_SIMD_SCALAR (0) is distinct from "no override". */
static _Atomic int fc_forced_backend_plus_one = 0;

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
static unsigned long long fc_xgetbv0_gnu(void)
{
#if !defined(_MSC_VER) && (defined(__GNUC__) || defined(__clang__))
    unsigned int eax = 0;
    unsigned int edx = 0;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0u));
    return ((unsigned long long)edx << 32) | (unsigned long long)eax;
#else
    return 0ULL;
#endif
}
#endif

static void fc_detect_cpu(void)
{
    fc_cpu_features_t features = {0};

#if defined(__i386__) || defined(__x86_64__) || defined(_M_IX86) || defined(_M_X64)
    {
        unsigned int ecx1 = 0;
        unsigned int edx1 = 0;
        unsigned int ebx7 = 0;
        unsigned long long xcr0 = 0ULL;
        int osxsave = 0;
        int avx_os = 0;
        int avx512_os = 0;

#if defined(_MSC_VER)
        int regs[4] = {0, 0, 0, 0};
        __cpuid(regs, 1);
        ecx1 = (unsigned int)regs[2];
        edx1 = (unsigned int)regs[3];
        if (regs[0] >= 7) {
            __cpuidex(regs, 7, 0);
            ebx7 = (unsigned int)regs[1];
        }
        osxsave = ((ecx1 >> 27) & 1u) != 0u;
        if (osxsave) {
            xcr0 = (unsigned long long)_xgetbv(0u);
        }
#elif defined(__GNUC__) || defined(__clang__)
        unsigned int eax = 0;
        unsigned int ebx = 0;
        unsigned int ecx = 0;
        unsigned int edx = 0;
        if (__get_cpuid(1u, &eax, &ebx, &ecx, &edx)) {
            ecx1 = ecx;
            edx1 = edx;
            if (eax >= 7u && __get_cpuid_count(7u, 0u, &eax, &ebx, &ecx, &edx)) {
                ebx7 = ebx;
            }
        }
        osxsave = ((ecx1 >> 27) & 1u) != 0u;
        if (osxsave) {
            xcr0 = fc_xgetbv0_gnu();
        }
#endif

        /* XCR0: AVX needs the SSE (bit 1) and YMM (bit 2) state saved by
           the OS. AVX-512 additionally needs opmask (bit 5) and the
           ZMM state (bits 6-7); bit 0 (x87) is part of the base mask. */
        avx_os = osxsave && ((xcr0 & 0x6ULL) == 0x6ULL);
        avx512_os = osxsave && ((xcr0 & 0xE6ULL) == 0xE6ULL);

        features.sse2 = (int)((edx1 >> 26) & 1u);
        features.ssse3 = (int)((ecx1 >> 9) & 1u);
        features.sse41 = (int)((ecx1 >> 19) & 1u);
        features.avx = avx_os && (((ecx1 >> 28) & 1u) != 0u);
        features.avx2 = avx_os && (((ebx7 >> 5) & 1u) != 0u);
        features.avx512f = avx512_os && (((ebx7 >> 16) & 1u) != 0u);
        features.avx512bw = avx512_os && (((ebx7 >> 30) & 1u) != 0u);
    }
#endif

#if defined(__aarch64__) || defined(__arm__) || defined(_M_ARM64) || defined(_M_ARM)
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    features.neon = 1;
#endif
#if defined(__linux__) && defined(__aarch64__)
    /* HWCAP_ASIMD is bit 1 of AT_HWCAP on AArch64. */
    if ((getauxval(AT_HWCAP) & (1UL << 1)) != 0UL) {
        features.neon = 1;
    }
#endif
#endif

    fc_features_cache = features;
}

const fc_cpu_features_t *fc_cpu_features(void)
{
    call_once(&fc_features_once, fc_detect_cpu);
    return &fc_features_cache;
}

fc_simd_backend_t fc_simd_best_backend(void)
{
    const fc_cpu_features_t *features = fc_cpu_features();

    if (features->avx512f && features->avx512bw) {
        return FC_SIMD_AVX512;
    }
    if (features->avx2) {
        return FC_SIMD_AVX2;
    }
    if (features->ssse3) {
        return FC_SIMD_SSSE3;
    }
    if (features->sse2) {
        return FC_SIMD_SSE2;
    }
    if (features->neon) {
        return FC_SIMD_NEON;
    }
    return FC_SIMD_SCALAR;
}

int fc_simd_backend_is_supported(fc_simd_backend_t backend)
{
    const fc_cpu_features_t *features = fc_cpu_features();

    switch (backend) {
    case FC_SIMD_SCALAR:
        return 1;
    case FC_SIMD_SSE2:
        return features->sse2;
    case FC_SIMD_SSSE3:
        return features->ssse3;
    case FC_SIMD_AVX2:
        return features->avx2;
    case FC_SIMD_AVX512:
        return features->avx512f && features->avx512bw;
    case FC_SIMD_NEON:
        return features->neon;
    case FC_SIMD_AUTO:
        return 0;
    }
    return 0;
}

const char *fc_simd_backend_name(fc_simd_backend_t backend)
{
    switch (backend) {
    case FC_SIMD_SCALAR:
        return "scalar";
    case FC_SIMD_SSE2:
        return "sse2";
    case FC_SIMD_SSSE3:
        return "ssse3";
    case FC_SIMD_AVX2:
        return "avx2";
    case FC_SIMD_AVX512:
        return "avx512";
    case FC_SIMD_NEON:
        return "neon";
    case FC_SIMD_AUTO:
        return "auto";
    }
    return "unknown";
}

fc_status_t fc_simd_force_backend(fc_simd_backend_t backend)
{
    switch (backend) {
    case FC_SIMD_SCALAR:
    case FC_SIMD_SSE2:
    case FC_SIMD_SSSE3:
    case FC_SIMD_AVX2:
    case FC_SIMD_AVX512:
    case FC_SIMD_NEON:
        atomic_store(&fc_forced_backend_plus_one, (int)backend + 1);
        return FC_OK;
    case FC_SIMD_AUTO:
        atomic_store(&fc_forced_backend_plus_one, 0);
        return FC_OK;
    }
    return FC_ERR_INVALID_ARG;
}

fc_simd_backend_t fc_simd_current_backend(void)
{
    const int forced_plus_one = atomic_load(&fc_forced_backend_plus_one);

    if (forced_plus_one != 0) {
        const fc_simd_backend_t forced = (fc_simd_backend_t)(forced_plus_one - 1);
        if (fc_simd_backend_is_supported(forced)) {
            return forced;
        }
    }
    return fc_simd_best_backend();
}
