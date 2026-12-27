#include "framecore/fc_alloc.h"
#include "framecore/fc_device.h"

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
    static const fc_device_backend_t backends[] = {
        FC_DEVICE_CPU,   FC_DEVICE_VULKAN,  FC_DEVICE_METAL,        FC_DEVICE_D3D12,
        FC_DEVICE_VAAPI, FC_DEVICE_D3D11VA, FC_DEVICE_VIDEOTOOLBOX, FC_DEVICE_MEDIACODEC,
    };
    static const char *const expected_names[] = {
        "cpu", "vulkan", "metal", "d3d12", "vaapi", "d3d11va", "videotoolbox", "mediacodec",
    };
    const size_t backend_count = sizeof(backends) / sizeof(backends[0]);

    fc_device_info_t devices[8];
    fc_device_info_t again[8];
    size_t count = 0;
    size_t i;
    fc_mem_stats_t baseline;
    fc_mem_stats_t after;
    memset(&baseline, 0, sizeof(baseline));
    fc_mem_get_stats(&baseline);

    /* backend_name(): exact strings, non-NULL, pairwise distinct. */
    for (i = 0; i < backend_count; i++) {
        char label[64];
        snprintf(label, sizeof(label), "backend_name(%d) is \"%s\"", (int)backends[i],
                 expected_names[i]);
        check(fc_device_backend_name(backends[i]) != NULL &&
                  strcmp(fc_device_backend_name(backends[i]), expected_names[i]) == 0,
              label);
    }
    check(strcmp(fc_device_backend_name((fc_device_backend_t)999), "unknown") == 0,
          "unknown backend name is \"unknown\"");
    {
        int distinct = 1;
        for (i = 0; i < backend_count; i++) {
            for (size_t j = i + 1; j < backend_count; j++) {
                if (strcmp(fc_device_backend_name(backends[i]),
                           fc_device_backend_name(backends[j])) == 0) {
                    distinct = 0;
                }
            }
        }
        check(distinct, "backend names are pairwise distinct");
    }

    /* Enumerate into an 8-entry array. */
    check(fc_device_enumerate(devices, 8, &count) == FC_OK, "enumerate 8 returns FC_OK");
    check(count == 8, "enumerate reports total count 8");
    check(devices[0].backend == FC_DEVICE_CPU, "entry 0 is the CPU backend");
    check(devices[0].available == 1, "CPU entry is always available");
    check(strcmp(devices[0].name, "CPU (scalar/SIMD)") == 0, "CPU entry name");
    check(devices[0].supports_compute == 1, "CPU supports compute (software paths)");
    check(devices[0].supports_video_decode == 1, "CPU supports video decode (software)");
    check(devices[0].supports_video_encode == 1, "CPU supports video encode (software)");
    {
        int enum_order = 1;
        int names_present = 1;
        int honest_flags = 1;
        for (i = 0; i < backend_count; i++) {
            if (devices[i].backend != backends[i]) {
                enum_order = 0;
            }
            if (devices[i].name[0] == '\0') {
                names_present = 0;
            }
            /* supports_* means present AND implemented. No accelerated
               kernels are implemented yet, so non-CPU entries must not
               claim support even if a probe finds hardware. */
            if (i > 0 &&
                (devices[i].supports_compute != 0 || devices[i].supports_video_decode != 0 ||
                 devices[i].supports_video_encode != 0)) {
                honest_flags = 0;
            }
            if (!devices[i].available &&
                (devices[i].supports_compute != 0 || devices[i].supports_video_decode != 0 ||
                 devices[i].supports_video_encode != 0)) {
                honest_flags = 0;
            }
        }
        check(enum_order, "entries are in enum order, CPU first");
        check(names_present, "every entry has a non-empty name");
        check(honest_flags, "unimplemented backends do not claim supports_*");
    }
    printf("devices:");
    for (i = 0; i < count; i++) {
        printf(" [%s: %s%s]", fc_device_backend_name(devices[i].backend), devices[i].name,
               devices[i].available ? "" : ", unavailable");
    }
    printf("\n");

    /* Truncated enumeration: writes max entries, still reports total. */
    {
        fc_device_info_t small[2];
        size_t small_count = 0;
        memset(small, 0, sizeof(small));
        check(fc_device_enumerate(small, 2, &small_count) == FC_OK,
              "enumerate with max=2 returns FC_OK");
        check(small_count == 8, "enumerate with max=2 still reports total 8");
        check(small[0].backend == FC_DEVICE_CPU && small[1].backend == FC_DEVICE_VULKAN,
              "enumerate with max=2 writes the first 2 entries");
    }

    /* Count-only query: out NULL with max=0 is valid. */
    {
        size_t query_count = 0;
        check(fc_device_enumerate(NULL, 0, &query_count) == FC_OK,
              "enumerate(NULL, 0, &count) returns FC_OK");
        check(query_count == 8, "count-only query reports total 8");
    }

    /* Argument validation. */
    {
        size_t c = 0;
        check(fc_device_enumerate(NULL, 8, &c) == FC_ERR_INVALID_ARG,
              "NULL out with max>0 returns FC_ERR_INVALID_ARG");
        check(fc_device_enumerate(devices, 8, NULL) == FC_ERR_INVALID_ARG,
              "NULL count returns FC_ERR_INVALID_ARG");
        check(fc_device_enumerate(NULL, 8, NULL) == FC_ERR_INVALID_ARG,
              "NULL out and count returns FC_ERR_INVALID_ARG");
    }

    /* Best video-decode backend: no accelerated decode path is
       implemented yet, so the honest answer is always the CPU software
       path. If a hardware path lands, this assertion (and the
       supports_* honesty check above) must be updated to match the
       implemented backend. */
    check(fc_device_best_video_decode_backend() == FC_DEVICE_CPU,
          "best video decode backend is CPU (no accelerated path implemented)");

    /* Enumeration is deterministic across repeated calls. */
    {
        size_t count2 = 0;
        int same = 1;
        check(fc_device_enumerate(again, 8, &count2) == FC_OK, "second enumerate returns FC_OK");
        check(count2 == count, "second enumerate reports the same total");
        for (i = 0; i < backend_count; i++) {
            if (again[i].backend != devices[i].backend ||
                again[i].available != devices[i].available ||
                strcmp(again[i].name, devices[i].name) != 0 ||
                again[i].supports_compute != devices[i].supports_compute ||
                again[i].supports_video_decode != devices[i].supports_video_decode ||
                again[i].supports_video_encode != devices[i].supports_video_encode) {
                same = 0;
            }
        }
        check(same, "repeated enumeration is deterministic");
    }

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
