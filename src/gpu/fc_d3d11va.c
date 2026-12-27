#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fc_accel_internal.h"

/*
 * D3D11VA hardware video decode -- PROBE-ONLY scope.
 *
 * On Windows (FC_GPU_ENABLED + _WIN32) this file loads dxgi.dll and
 * d3d11.dll at runtime, creates a DXGI factory and a D3D11 device and
 * context, and QueryInterfaces the device for ID3D11VideoDevice. It
 * then releases everything and returns FC_ERR_UNSUPPORTED: no frame
 * is decoded yet. The remaining decode steps are enumerated in
 * docs/GPU_D3D11VA.md.
 *
 * Only slots 0 (QueryInterface) and 2 (Release) of IUnknown are used.
 * Those positions are fixed by COM convention for every interface.
 * No derived-interface vtable slot is called: the IDXGIFactory base
 * method count differs between header sets (mingw-w64 dxgi.h declares
 * 5 methods; the Microsoft SDK declares more, including occlusion /
 * stereo registration), so the IDXGIFactory1 EnumAdapters1 slot
 * (12 by one count, ~19-22 by others) is not assumed here.
 *
 * The GUID constants below were transcribed from the mingw-w64
 * headers installed on the development host (dxgi.h, d3d11.h), NOT
 * from memory. From-memory candidates were demonstrably wrong
 * (e.g. 7B7166EC-21C7-44AE-B21A-C9AE321AE369 is IID_IDXGIFactory,
 * not IID_IDXGIFactory1). They must still be re-verified against the
 * Microsoft SDK headers on Windows CI before this probe is trusted.
 */

#if defined(FC_GPU_ENABLED) && defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef int32_t fc_d3d_hresult_t;
typedef uint32_t fc_com_ulong_t;

typedef fc_com_ulong_t (*fc_com_release_fn)(void *self);
typedef fc_d3d_hresult_t (*fc_com_query_interface_fn)(void *self,
                                                      const GUID *iid,
                                                      void **out);
typedef fc_d3d_hresult_t (*fc_dxgi_create_factory1_fn)(const GUID *iid,
                                                       void **factory);
/* D3D11CreateDevice with every COM pointer as void*: the real
   signatures are in d3d11.h, which this file deliberately does not
   include. Parameter order/types follow that header. */
typedef fc_d3d_hresult_t (*fc_d3d11_create_device_fn)(
    void *adapter, int32_t driver_type, HMODULE software, uint32_t flags,
    const int32_t *feature_levels, uint32_t level_count,
    uint32_t sdk_version, void **device, int32_t *feature_level,
    void **context);

#define FC_D3D_DRIVER_TYPE_HARDWARE 1 /* D3D_DRIVER_TYPE_HARDWARE */
#define FC_D3D11_SDK_VERSION 7u       /* D3D11_SDK_VERSION */

/* IID_IDXGIFactory1: 770aae78-f26f-4dba-a829-253c83d1b387 (mingw dxgi.h). */
static const GUID fc_iid_idxgi_factory1 = {
    0x770aae78u, 0xf26fu, 0x4dbau, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
/* IID_ID3D11VideoDevice: 10ec4d5b-975a-4689-b9e4-d0aac30fe333 (mingw d3d11.h). */
static const GUID fc_iid_id3d11_video_device = {
    0x10ec4d5bu, 0x975au, 0x4689u, {0xb9, 0xe4, 0xd0, 0xaa, 0xc3, 0x0f, 0xe3, 0x33}};

static void *fc_d3d11va_get_proc(void *handle, const char *name)
{
    FARPROC proc = GetProcAddress((HMODULE)handle, name);
    void *result = NULL;
    size_t copy = sizeof(result) < sizeof(proc) ? sizeof(result) : sizeof(proc);

    if (copy > 0) {
        memcpy(&result, &proc, copy);
    }
    return result;
}

/* Calls vtable slot 2 (IUnknown::Release). NULL-safe. */
static void fc_com_release(void *object)
{
    const void *const *vtable = NULL;
    void *raw_slot = NULL;
    fc_com_release_fn release = NULL;
    size_t copy;

    if (object == NULL) {
        return;
    }
    memcpy(&vtable, object, sizeof(vtable));
    if (vtable == NULL) {
        return;
    }
    memcpy(&raw_slot, &vtable[2], sizeof(raw_slot));
    copy = sizeof(release) < sizeof(raw_slot) ? sizeof(release) : sizeof(raw_slot);
    if (copy > 0) {
        memcpy(&release, &raw_slot, copy);
    }
    if (release != NULL) {
        (void)release(object);
    }
}

/* Calls vtable slot 0 (IUnknown::QueryInterface). NULL-safe. */
static fc_d3d_hresult_t fc_com_query_interface(void *object, const GUID *iid,
                                               void **out)
{
    const void *const *vtable = NULL;
    void *raw_slot = NULL;
    fc_com_query_interface_fn query_interface = NULL;
    size_t copy;

    if (out != NULL) {
        *out = NULL;
    }
    if (object == NULL || iid == NULL || out == NULL) {
        return -1; /* E_FAIL-shaped; caller treats any failure alike */
    }
    memcpy(&vtable, object, sizeof(vtable));
    if (vtable == NULL) {
        return -1;
    }
    memcpy(&raw_slot, &vtable[0], sizeof(raw_slot));
    copy = sizeof(query_interface) < sizeof(raw_slot)
               ? sizeof(query_interface)
               : sizeof(raw_slot);
    if (copy > 0) {
        memcpy(&query_interface, &raw_slot, copy);
    }
    if (query_interface == NULL) {
        return -1;
    }
    return query_interface(object, iid, out);
}

static fc_status_t fc_d3d11va_windows_probe(void)
{
    HMODULE dxgi_lib = NULL;
    HMODULE d3d11_lib = NULL;
    void *factory = NULL;
    void *device = NULL;
    void *context = NULL;
    void *video_device = NULL;
    fc_dxgi_create_factory1_fn create_factory1 = NULL;
    fc_d3d11_create_device_fn create_device = NULL;
    fc_d3d_hresult_t hr = -1;

    dxgi_lib = LoadLibraryA("dxgi.dll");
    d3d11_lib = LoadLibraryA("d3d11.dll");
    if (dxgi_lib == NULL || d3d11_lib == NULL) {
        goto done;
    }

    {
        void *raw_factory = fc_d3d11va_get_proc(dxgi_lib, "CreateDXGIFactory1");
        void *raw_device = fc_d3d11va_get_proc(d3d11_lib, "D3D11CreateDevice");

        /* memcpy avoids the pedantic object-to-function pointer cast. */
        memcpy(&create_factory1, &raw_factory,
               sizeof(create_factory1) < sizeof(raw_factory)
                   ? sizeof(create_factory1)
                   : sizeof(raw_factory));
        memcpy(&create_device, &raw_device,
               sizeof(create_device) < sizeof(raw_device)
                   ? sizeof(create_device)
                   : sizeof(raw_device));
    }
    if (create_factory1 == NULL || create_device == NULL) {
        goto done;
    }

    hr = create_factory1(&fc_iid_idxgi_factory1, &factory);
    if (hr != 0 || factory == NULL) {
        goto done;
    }

    /* Default adapter, hardware driver, no feature-level list (NULL/0
       lets the runtime pick), SDK version 7. */
    hr = create_device(NULL, FC_D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
                       FC_D3D11_SDK_VERSION, &device, NULL, &context);
    if (hr != 0 || device == NULL || context == NULL) {
        goto done;
    }

    /* Probe only: confirm the device exposes ID3D11VideoDevice, then
       release it. Decoding (CreateVideoDecoder onward) is not
       implemented; see docs/GPU_D3D11VA.md. */
    hr = fc_com_query_interface(device, &fc_iid_id3d11_video_device,
                                &video_device);
    (void)hr;
    (void)video_device;

done:
    fc_com_release(video_device);
    fc_com_release(context);
    fc_com_release(device);
    fc_com_release(factory);
    if (d3d11_lib != NULL) {
        (void)FreeLibrary(d3d11_lib);
    }
    if (dxgi_lib != NULL) {
        (void)FreeLibrary(dxgi_lib);
    }
    return FC_ERR_UNSUPPORTED;
}

#endif /* defined(FC_GPU_ENABLED) && defined(_WIN32) */

fc_status_t fc_gpu_d3d11va_decode_frame(const uint8_t *data, size_t len,
                                        const uint8_t *codec_private,
                                        size_t cp_len, fc_image_t **out)
{
    (void)len;
    (void)codec_private;
    (void)cp_len;

    if (data == NULL || out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

#if defined(FC_GPU_ENABLED) && defined(_WIN32)
    /* Probe-level path: validates the platform can create a D3D11
       device with a video device interface, but decodes nothing. */
    return fc_d3d11va_windows_probe();
#else
    return FC_ERR_UNSUPPORTED;
#endif
}
