#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("fc_device_internal.h")
#include "fc_device_internal.h"
#else
typedef struct {
    int present;
    char name[64];
} fc_gpu_probe_result_t;
#endif
#else
typedef struct {
    int present;
    char name[64];
} fc_gpu_probe_result_t;
#endif

#if defined(FC_GPU_ENABLED) && !defined(__APPLE__)

/* Loader shim: keeps <dlfcn.h> off Windows and the Windows loader off
   POSIX, so this file never needs a link-time Vulkan dependency. */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define FC_VK_LIBRARY_NAME "vulkan-1.dll"

/* vulkan-1.dll is an inbox DLL in System32 on Windows 10 and later, so
   LOAD_LIBRARY_SEARCH_SYSTEM32 finds it there and nowhere else. That
   blocks DLL search-order hijacking from the application directory or
   PATH, which a plain LoadLibraryA of an unqualified name allows.
   Names longer than the buffer, non-ASCII names, and names carrying a
   path separator or drive colon are rejected. */
static HMODULE fc_vk_load_system32(const char *ascii_name)
{
    WCHAR wide[MAX_PATH];
    size_t i = 0;

    if (ascii_name == NULL) {
        return NULL;
    }
    for (i = 0; ascii_name[i] != '\0'; i++) {
        unsigned char c = (unsigned char)ascii_name[i];

        if (i >= (size_t)MAX_PATH - 1u || c > 127u || c == (unsigned char)'\\' ||
            c == (unsigned char)'/' || c == (unsigned char)':') {
            return NULL;
        }
        wide[i] = (WCHAR)c;
    }
    wide[i] = L'\0';
    return LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

static void *fc_vk_dlopen(const char *path)
{
    return (void *)fc_vk_load_system32(path);
}

static void *fc_vk_dlsym(void *handle, const char *name)
{
    FARPROC proc = GetProcAddress((HMODULE)handle, name);
    void *result = NULL;
    size_t copy = sizeof(result) < sizeof(proc) ? sizeof(result) : sizeof(proc);

    if (copy > 0) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memcpy((void *)&result, (const void *)&proc, copy);
    }
    return result;
}

static void fc_vk_dlclose(void *handle)
{
    if (handle != NULL) {
        (void)FreeLibrary((HMODULE)handle);
    }
}

#else /* POSIX: Linux, Android, and other Unix hosts with dlopen. */

#include <dlfcn.h>

#if defined(__ANDROID__)
#define FC_VK_LIBRARY_NAME "libvulkan.so"
#else
#define FC_VK_LIBRARY_NAME "libvulkan.so.1"
#endif

static void *fc_vk_dlopen(const char *path)
{
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}

static void *fc_vk_dlsym(void *handle, const char *name)
{
    return dlsym(handle, name);
}

static void fc_vk_dlclose(void *handle)
{
    if (handle != NULL) {
        (void)dlclose(handle);
    }
}

#endif

/* Minimal Vulkan declarations; no vulkan.h is available or wanted here.
   Only the fields read by this probe are modelled. */
typedef int32_t fc_vk_result_t;
typedef struct fc_vk_instance_type *fc_vk_instance_t;
typedef struct fc_vk_physical_device_type *fc_vk_physical_device_t;

typedef struct {
    uint32_t api_version;
    uint32_t driver_version;
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t device_type;
    char device_name[256];
    /* The driver writes the full VkPhysicalDeviceProperties (limits and
       sparse properties included) through this pointer, so callers must
       back it with oversized storage; only this prefix is read here. */
} fc_vk_physical_device_properties_prefix_t;

typedef union {
    fc_vk_physical_device_properties_prefix_t prefix;
    uint64_t alignment;
    unsigned char bytes[8192];
} fc_vk_physical_device_properties_storage_t;

/* Layout-complete VkInstanceCreateInfo (Vulkan 1.x has no further fields;
   extensions chain through pNext). */
typedef struct {
    uint32_t s_type;
    const void *p_next;
    uint32_t flags;
    const void *p_application_info;
    uint32_t enabled_layer_count;
    const char *const *enabled_layer_names;
    uint32_t enabled_extension_count;
    const char *const *enabled_extension_names;
} fc_vk_instance_create_info_t;

typedef fc_vk_result_t (*fc_vk_create_instance_fn)(
    const fc_vk_instance_create_info_t *create_info, const void *allocator,
    fc_vk_instance_t *instance);
typedef fc_vk_result_t (*fc_vk_enumerate_physical_devices_fn)(
    fc_vk_instance_t instance, uint32_t *count,
    fc_vk_physical_device_t *devices);
typedef void (*fc_vk_get_physical_device_properties_fn)(
    fc_vk_physical_device_t device,
    fc_vk_physical_device_properties_prefix_t *properties);
typedef void (*fc_vk_destroy_instance_fn)(fc_vk_instance_t instance,
                                          const void *allocator);

/* Returns 1 when at least one physical device is enumerated, copying its
   name (possibly empty) into name_out. Every failure returns 0. */
static int fc_vulkan_probe_first_device(char *name_out, size_t name_cap)
{
    void *handle = NULL;
    fc_vk_create_instance_fn create_instance = NULL;
    fc_vk_enumerate_physical_devices_fn enumerate_devices = NULL;
    fc_vk_get_physical_device_properties_fn get_properties = NULL;
    fc_vk_destroy_instance_fn destroy_instance = NULL;
    fc_vk_instance_create_info_t create_info;
    fc_vk_instance_t instance = NULL;
    fc_vk_physical_device_t device = NULL;
    fc_vk_physical_device_properties_storage_t storage;
    uint32_t count = 0;
    uint32_t one = 0;
    size_t len = 0;
    size_t copy = 0;

    if (name_cap > 0) {
        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(name_out, 0, name_cap);
    }

    handle = fc_vk_dlopen(FC_VK_LIBRARY_NAME);
    if (handle == NULL) {
        return 0;
    }
    {
        void *sym = fc_vk_dlsym(handle, "vkCreateInstance");
        if (sym != NULL) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy((void *)&create_instance, (const void *)&sym, sizeof(sym));
        }
    }
    {
        void *sym = fc_vk_dlsym(handle, "vkEnumeratePhysicalDevices");
        if (sym != NULL) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy((void *)&enumerate_devices, (const void *)&sym, sizeof(sym));
        }
    }
    {
        void *sym = fc_vk_dlsym(handle, "vkGetPhysicalDeviceProperties");
        if (sym != NULL) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy((void *)&get_properties, (const void *)&sym, sizeof(sym));
        }
    }
    {
        void *sym = fc_vk_dlsym(handle, "vkDestroyInstance");
        if (sym != NULL) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy((void *)&destroy_instance, (const void *)&sym, sizeof(sym));
        }
    }
    if (create_instance == NULL || enumerate_devices == NULL ||
        get_properties == NULL || destroy_instance == NULL) {
        fc_vk_dlclose(handle);
        return 0;
    }

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&create_info, 0, sizeof(create_info));
    create_info.s_type = 1u; /* VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO */
    create_info.p_next = NULL;
    create_info.flags = 0;
    /* pApplicationInfo may be NULL per spec; no app-info struct needed. */
    create_info.p_application_info = NULL;

    if (create_instance(&create_info, NULL, &instance) != 0 ||
        instance == NULL) {
        fc_vk_dlclose(handle);
        return 0;
    }

    if (enumerate_devices(instance, &count, NULL) != 0 || count == 0) {
        destroy_instance(instance, NULL);
        fc_vk_dlclose(handle);
        return 0;
    }

    one = 1;
    if (enumerate_devices(instance, &one, &device) != 0 || one == 0 ||
        device == NULL) {
        destroy_instance(instance, NULL);
        fc_vk_dlclose(handle);
        return 0;
    }

    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(&storage, 0, sizeof(storage));
    get_properties(device, &storage.prefix);
    storage.prefix.device_name[sizeof(storage.prefix.device_name) - 1] = '\0';

    while (len < sizeof(storage.prefix.device_name) &&
           storage.prefix.device_name[len] != '\0') {
        len++;
    }
    if (name_cap > 0) {
        copy = len < name_cap - 1 ? len : name_cap - 1;
        if (copy > 0) {
            // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
            memcpy(name_out, storage.prefix.device_name, copy);
        }
        name_out[copy] = '\0';
    }

    destroy_instance(instance, NULL);
    fc_vk_dlclose(handle);
    return 1;
}

#endif /* defined(FC_GPU_ENABLED) && !defined(__APPLE__) */

void fc_gpu_probe_vulkan(fc_gpu_probe_result_t *out)
{
    if (out == NULL) {
        return;
    }
    out->present = 0;
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memset(out->name, 0, sizeof(out->name));
    // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
    memcpy(out->name, "vulkan", sizeof("vulkan") - 1);

#if defined(FC_GPU_ENABLED) && !defined(__APPLE__)
    {
        char device_name[64];

        // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
        memset(device_name, 0, sizeof(device_name));
        if (fc_vulkan_probe_first_device(device_name, sizeof(device_name))) {
            out->present = 1;
            if (device_name[0] != '\0') {
                // NOLINTNEXTLINE(clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling)
                memcpy(out->name, device_name, sizeof(out->name) - 1);
            }
        }
    }
#elif defined(__APPLE__)
    /* Metal is the Apple path; Vulkan via MoltenVK is not probed, so
       present stays 0 with the plain backend name above. */
#endif
}
