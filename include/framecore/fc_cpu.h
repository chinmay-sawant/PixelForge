#pragma once
#include "fc_error.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FC_SIMD_SCALAR = 0,
    FC_SIMD_SSE2 = 1,
    FC_SIMD_SSSE3 = 2,
    FC_SIMD_AVX2 = 3,
    FC_SIMD_AVX512 = 4,
    FC_SIMD_NEON = 5,
    FC_SIMD_AUTO = 100
} fc_simd_backend_t;

typedef struct {
    int sse2;
    int ssse3;
    int sse41;
    int avx;
    int avx2;
    int avx512f;
    int avx512bw;
    int neon;
} fc_cpu_features_t;

/* Detected once, cached. Never returns NULL. */
const fc_cpu_features_t *fc_cpu_features(void);
fc_simd_backend_t fc_simd_best_backend(void);
int fc_simd_backend_is_supported(fc_simd_backend_t backend);
const char *fc_simd_backend_name(fc_simd_backend_t backend);
/* Effective backend: the forced one if set and supported, else the best
   supported backend for this CPU. Forcing an unsupported backend is not an
   error; the effective backend then falls back as described. FC_SIMD_AUTO
   clears the override. */
fc_status_t fc_simd_force_backend(fc_simd_backend_t backend);
fc_simd_backend_t fc_simd_current_backend(void);

#ifdef __cplusplus
}
#endif
