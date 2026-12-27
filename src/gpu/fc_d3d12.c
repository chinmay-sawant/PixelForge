#include "fc_accel_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * D3D12 backend entries. Status: probe only, no kernels yet.
 *
 * On Windows with FC_GPU_ENABLED the entries run a real probe first
 * (dxgi.dll factory, first adapter by EnumAdapters1, then a
 * D3D12CreateDevice attempt), release every COM object, and still
 * return FC_ERR_UNSUPPORTED. The probe result changes nothing today.
 * Everywhere else the entries return FC_ERR_UNSUPPORTED directly.
 *
 * FC_ERR_UNSUPPORTED is the fallback signal fc_accel.c expects, so
 * these stubs do not validate arguments. The CPU fallback validates
 * and reports the plain API error codes.
 *
 * TODO(kernel): build the real path behind this probe.
 *   1. Create device, command queue, allocator, and command list.
 *   2. Create a descriptor heap and a root signature.
 *   3. Compile embedded HLSL at runtime with D3DCompile from
 *      d3dcompiler_47.dll, then create the compute pipeline state.
 *   4. Upload the source pixels into a GPU buffer, bind constants
 *      (size, filter or radius), and Dispatch.
 *   5. Copy the result into a new fc_image_t and signal a fence.
 *   6. Release every COM object on every path, in reverse order.
 * Reuse the resize and box blur math from the Vulkan backend (G1).
 * Argument validation moves here with the kernel.
 */

#if defined(FC_GPU_ENABLED) && defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* Minimal COM declarations. Only the vtable slots called here are
   typed. The rest are void pointer placeholders that keep the slot
   offsets right. No d3d12.h or dxgi.h dependency, so this file
   syntax checks with any Windows C compiler. Slot numbers count
   from 0 and follow the published interface inheritance order:
   IUnknown (0 to 2), IDXGIObject (3 to 6), then each derived
   interface in declaration order. GUID values were checked against
   the mingw-w64 dxgi.h and d3d12.h headers. */
typedef struct {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
} fc_d3d12_guid_t;

typedef HRESULT(WINAPI *fc_d3d12_create_dxgi_factory1_fn)(const void *riid,
                                                          void **factory_out);
typedef HRESULT(WINAPI *fc_d3d12_create_device_fn)(void *adapter,
                                                   uint32_t feature_level,
                                                   const void *riid,
                                                   void **device_out);
typedef HRESULT(WINAPI *fc_dxgi_enum_adapters1_fn)(void *self,
                                                   uint32_t adapter_index,
                                                   void **adapter_out);
typedef ULONG(WINAPI *fc_d3d12_release_fn)(void *self);

/* DXGI_ADAPTER_DESC1 prefix: the driver writes the full struct
   (312 bytes on current SDKs) through this pointer, so callers back
   it with oversized storage and read only this prefix. */
typedef struct {
    WCHAR description[128];
    uint32_t vendor_id;
    uint32_t device_id;
} fc_dxgi_adapter_desc1_prefix_t;

typedef union {
    fc_dxgi_adapter_desc1_prefix_t prefix;
    uint64_t alignment;
    unsigned char bytes[8192];
} fc_dxgi_adapter_desc1_storage_t;

typedef HRESULT(WINAPI *fc_dxgi_adapter_get_desc1_fn)(
    void *self, fc_dxgi_adapter_desc1_prefix_t *desc);

/* IDXGIFactory1 vtable. EnumAdapters1 sits at slot 12: 3 slots of
   IUnknown, 4 of IDXGIObject, and 5 of IDXGIFactory come before it. */
typedef struct {
    void *query_interface;           /* 0: IUnknown */
    void *add_ref;                   /* 1: IUnknown */
    fc_d3d12_release_fn release;     /* 2: IUnknown */
    void *set_private_data;          /* 3: IDXGIObject */
    void *set_private_data_interface; /* 4: IDXGIObject */
    void *get_private_data;          /* 5: IDXGIObject */
    void *get_parent;                /* 6: IDXGIObject */
    void *enum_adapters;             /* 7: IDXGIFactory */
    void *make_window_association;   /* 8: IDXGIFactory */
    void *get_window_association;    /* 9: IDXGIFactory */
    void *create_swap_chain;         /* 10: IDXGIFactory */
    void *create_software_adapter;   /* 11: IDXGIFactory */
    fc_dxgi_enum_adapters1_fn enum_adapters1; /* 12: IDXGIFactory1 */
    void *is_current;                /* 13: IDXGIFactory1 */
} fc_dxgi_factory1_vtbl_t;

typedef struct {
    const fc_dxgi_factory1_vtbl_t *vtbl;
} fc_dxgi_factory1_t;

/* IDXGIAdapter1 vtable. GetDesc1 sits at slot 10. */
typedef struct {
    void *query_interface;            /* 0: IUnknown */
    void *add_ref;                    /* 1: IUnknown */
    fc_d3d12_release_fn release;      /* 2: IUnknown */
    void *set_private_data;           /* 3: IDXGIObject */
    void *set_private_data_interface; /* 4: IDXGIObject */
    void *get_private_data;           /* 5: IDXGIObject */
    void *get_parent;                 /* 6: IDXGIObject */
    void *enum_outputs;               /* 7: IDXGIAdapter */
    void *get_desc;                   /* 8: IDXGIAdapter */
    void *check_interface_support;    /* 9: IDXGIAdapter */
    fc_dxgi_adapter_get_desc1_fn get_desc1; /* 10: IDXGIAdapter1 */
} fc_dxgi_adapter1_vtbl_t;

typedef struct {
    const fc_dxgi_adapter1_vtbl_t *vtbl;
} fc_dxgi_adapter1_t;

/* ID3D12Device vtable prefix. Only Release (slot 2) is called, so
   only the first three slots are modelled. */
typedef struct {
    void *query_interface;       /* 0: IUnknown */
    void *add_ref;               /* 1: IUnknown */
    fc_d3d12_release_fn release; /* 2: IUnknown */
} fc_d3d12_device_vtbl_t;

typedef struct {
    const fc_d3d12_device_vtbl_t *vtbl;
} fc_d3d12_device_t;

/* IID_IDXGIFactory1 and IID_ID3D12Device, from the SDK headers. */
static const fc_d3d12_guid_t fc_d3d12_iid_factory1 = {
    0x770aae78u, 0xf26fu, 0x4dbau,
    {0xa8u, 0x29u, 0x25u, 0x3cu, 0x83u, 0xd1u, 0xb3u, 0x87u}};
static const fc_d3d12_guid_t fc_d3d12_iid_device = {
    0x189819f1u, 0x1db6u, 0x4b57u,
    {0xbeu, 0x54u, 0x18u, 0x21u, 0x33u, 0x9bu, 0x85u, 0xf7u}};

#define FC_D3D12_FEATURE_LEVEL_11_0 0xb000u /* D3D_FEATURE_LEVEL_11_0 */

/* memcpy avoids the pedantic object to function pointer conversion. */
static int fc_d3d12_load_proc(void *handle, const char *name, void *out,
                              size_t out_size)
{
    FARPROC proc = GetProcAddress((HMODULE)handle, name);
    size_t copy = 0;

    if (proc == NULL || out == NULL) {
        return 0;
    }
    copy = out_size < sizeof(proc) ? out_size : sizeof(proc);
    if (copy == 0) {
        return 0;
    }
    memcpy(out, &proc, copy);
    return 1;
}

/* Release through the shared IUnknown slot 2 layout. Safe on NULL. */
static ULONG fc_d3d12_com_release(void *object)
{
    void **vtbl = NULL;
    fc_d3d12_release_fn release = NULL;
    size_t copy = 0;

    if (object == NULL) {
        return 0;
    }
    memcpy(&vtbl, object, sizeof(vtbl));
    if (vtbl == NULL) {
        return 0;
    }
    copy = sizeof(release) < sizeof(vtbl[2]) ? sizeof(release) : sizeof(vtbl[2]);
    if (copy > 0) {
        memcpy(&release, &vtbl[2], copy);
    }
    if (release == NULL) {
        return 0;
    }
    return release(object);
}

/* Returns 1 when adapter 0 enumerates and D3D12CreateDevice succeeds
   on it. Copies the adapter description into name_out lossily (wide
   characters above 127 become '?') when name_out is large enough.
   Every failure path releases what it acquired and frees both
   libraries. The name stays inside this file; the entries that call
   this probe discard it. */
static int fc_d3d12_probe(char *name_out, size_t name_cap)
{
    HMODULE dxgi = NULL;
    HMODULE d3d12 = NULL;
    fc_dxgi_factory1_t *factory = NULL;
    fc_dxgi_adapter1_t *adapter = NULL;
    fc_d3d12_device_t *device = NULL;
    fc_d3d12_create_dxgi_factory1_fn create_factory = NULL;
    fc_d3d12_create_device_fn create_device = NULL;
    fc_dxgi_adapter_desc1_storage_t storage;
    HRESULT hr = 0;
    int present = 0;
    size_t i = 0;

    if (name_out != NULL && name_cap > 0) {
        memset(name_out, 0, name_cap);
    }

    dxgi = LoadLibraryA("dxgi.dll");
    if (dxgi == NULL) {
        return 0;
    }
    if (!fc_d3d12_load_proc((void *)dxgi, "CreateDXGIFactory1",
                            &create_factory, sizeof(create_factory))) {
        goto cleanup;
    }

    hr = create_factory(&fc_d3d12_iid_factory1, (void **)&factory);
    if (FAILED(hr) || factory == NULL || factory->vtbl == NULL ||
        factory->vtbl->enum_adapters1 == NULL) {
        goto cleanup;
    }

    hr = factory->vtbl->enum_adapters1((void *)factory, 0u, (void **)&adapter);
    if (FAILED(hr) || adapter == NULL || adapter->vtbl == NULL) {
        goto cleanup;
    }

    /* A failed description read only loses the name. Device creation
       below is what gates the probe result. */
    memset(&storage, 0, sizeof(storage));
    hr = 0;
    if (adapter->vtbl->get_desc1 != NULL) {
        hr = adapter->vtbl->get_desc1((void *)adapter, &storage.prefix);
    }
    if (!FAILED(hr) && name_out != NULL && name_cap > 0) {
        while (i < 128u && storage.prefix.description[i] != 0 && i + 1 < name_cap) {
            WCHAR wc = storage.prefix.description[i];

            name_out[i] = (char)(wc < 128u ? wc : (WCHAR)'?');
            i++;
        }
        name_out[i] = '\0';
    }

    d3d12 = LoadLibraryA("d3d12.dll");
    if (d3d12 == NULL) {
        goto cleanup;
    }
    if (!fc_d3d12_load_proc((void *)d3d12, "D3D12CreateDevice",
                            &create_device, sizeof(create_device))) {
        goto cleanup;
    }

    hr = create_device((void *)adapter, FC_D3D12_FEATURE_LEVEL_11_0,
                       &fc_d3d12_iid_device, (void **)&device);
    if (FAILED(hr) || device == NULL) {
        goto cleanup;
    }

    present = 1;

cleanup:
    if (device != NULL) {
        (void)fc_d3d12_com_release((void *)device);
    }
    if (adapter != NULL) {
        (void)fc_d3d12_com_release((void *)adapter);
    }
    if (factory != NULL) {
        (void)fc_d3d12_com_release((void *)factory);
    }
    if (d3d12 != NULL) {
        (void)FreeLibrary(d3d12);
    }
    if (dxgi != NULL) {
        (void)FreeLibrary(dxgi);
    }
    return present;
}

static void fc_d3d12_probe_discard(void)
{
    char adapter_name[64];

    memset(adapter_name, 0, sizeof(adapter_name));
    (void)fc_d3d12_probe(adapter_name, sizeof(adapter_name));
}

#endif /* defined(FC_GPU_ENABLED) && defined(_WIN32) */

fc_status_t fc_gpu_d3d12_resize(const fc_image_t *src, uint32_t width,
                                uint32_t height, fc_resize_filter_t filter,
                                fc_image_t **out)
{
    (void)src;
    (void)width;
    (void)height;
    (void)filter;
    if (out != NULL) {
        *out = NULL;
    }

#if defined(FC_GPU_ENABLED) && defined(_WIN32)
    /* Real probe, no kernel. The result is discarded on purpose.
       TODO(kernel): replace this call with the steps in the file
       header comment, reusing the Vulkan resize math. */
    fc_d3d12_probe_discard();
#endif

    return FC_ERR_UNSUPPORTED;
}

fc_status_t fc_gpu_d3d12_box_blur(const fc_image_t *src, uint32_t radius,
                                  fc_image_t **out)
{
    (void)src;
    (void)radius;
    if (out != NULL) {
        *out = NULL;
    }

#if defined(FC_GPU_ENABLED) && defined(_WIN32)
    /* Real probe, no kernel. The result is discarded on purpose.
       TODO(kernel): replace this call with the steps in the file
       header comment, reusing the Vulkan box blur math. */
    fc_d3d12_probe_discard();
#endif

    return FC_ERR_UNSUPPORTED;
}
