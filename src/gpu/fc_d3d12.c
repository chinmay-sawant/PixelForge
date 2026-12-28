/* Must precede every include: MinGW headers reached through the
   framecore headers below default _WIN32_WINNT to 0x0502, which
   hides the SRW lock APIs the process-lifetime cache uses. */
#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#endif

#include "fc_accel_internal.h"
#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_transform.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * D3D12 backend entries: fc_gpu_d3d12_resize / fc_gpu_d3d12_box_blur.
 *
 * On Windows with FC_GPU_ENABLED the entries run a real D3D12 compute
 * path: DXGI factory and first non-software adapter, an 11_0 device,
 * a compute queue/allocator/list, a root signature (SRV table for the
 * source buffer, UAV table for the destination buffer, and five root
 * constants for the dimensions plus mode/radius), runtime-compiled
 * HLSL (cs_5_0), a compute pipeline, upload via a staging buffer into
 * DEFAULT-heap buffers, an 8x8 dispatch, and readback through a
 * READBACK-heap buffer into a fresh RGBA32 fc_image_t.
 *
 * Status: compile-verified only. The _WIN32 branch cross-compiles
 * clean under MinGW-w64 with the project's -Werror settings (see
 * docs/GPU_D3D12.md), but it has never run on Windows hardware or
 * under MSVC. Treat it as written and type-checked, not as proven.
 *
 * No link dependency on dxgi.lib, d3d12.lib, or d3dcompiler.lib: the
 * library `framecore` is a static lib and neither the build nor its
 * consumers link those import libraries. Like the wave-5 probe, this
 * file loads dxgi.dll, d3d12.dll, and d3dcompiler_47.dll with
 * LoadLibraryExW restricted to System32 and resolves
 * CreateDXGIFactory1, D3D12CreateDevice,
 * D3D12SerializeRootSignature, and D3DCompile with GetProcAddress.
 * Under _WIN32 it includes the real SDK headers (<windows.h>,
 * <dxgi1_6.h>, <d3d12.h>, <d3dcompiler.h>), so every interface call
 * goes through the header vtables, and the resolved function pointers
 * use header types (PFN_D3D12_CREATE_DEVICE and pD3DCompile come from
 * the headers; the other two typedefs below spell the header
 * signatures with header types). INITGUID is defined before the SDK
 * headers so this translation unit defines the IID_* constants the
 * headers would otherwise leave as externs for a GUID library to
 * provide, which keeps the no-link-dependency rule intact without
 * hand-copied GUID values.
 *
 * Error mapping decision: every D3D12, DXGI, D3DCompile, resource,
 * fence, or mapping failure maps to FC_ERR_UNSUPPORTED, never to
 * FC_ERR_INTERNAL. fc_accel.c treats a non-UNSUPPORTED backend status
 * as a hard error and does not fall back, so a driver quirk or a
 * kernel bug would otherwise fail the whole operation. This backend
 * is opportunistic acceleration only; returning UNSUPPORTED lets the
 * CPU path produce the correct result (and the correct plain-API
 * error for invalid arguments). Argument validation that mirrors the
 * plain CPU APIs (NULL image, zero size, bad stride, bad filter,
 * radius over 1024) still returns FC_ERR_INVALID_ARG before any
 * D3D12 object exists, exactly as the Metal backend does.
 *
 * Input contract of the real path: RGBA32 only, like the Metal
 * backend. fc_accel.c passes the caller's image through without
 * conversion, so any other format returns FC_ERR_UNSUPPORTED here
 * and the CPU path handles it. Lanczos also returns
 * FC_ERR_UNSUPPORTED (no kernel). Resize kernels cover nearest,
 * bilinear, and bicubic with the CPU weight math from
 * src/simd/fc_k_resize.h (centre, support widening on downscale,
 * edge clamp, renormalisation; the direct 2D product form mirrors
 * the Metal kernel, in float where the CPU uses double, so results
 * sit inside the documented +-2 per-channel tolerance). Extreme
 * downscales whose direct tap product would exceed
 * FC_D3D12_MAX_RESIZE_TAPS fall back to CPU. The box blur kernel is
 * the direct (2r+1)^2 form, capped at radius 128 on the host side;
 * larger radii fall back to the CPU separable kernel.
 *
 * Process-lifetime cache: the DLL handles, factory, adapter,
 * device, queue, fence, and root signature are created once behind
 * an SRW lock and never released, and each pipeline state is built
 * at most once per kernel per process. Per-call setup cost (device
 * creation plus runtime shader compilation, tens to hundreds of
 * milliseconds) would otherwise make this path unusable from
 * fc_accel. Committed buffers, the descriptor heap, allocator,
 * command list, and event stay per-call. See the cache section
 * below for the thread-safety argument.
 *
 * Everywhere else (not _WIN32, or FC_GPU_ENABLED undefined) the
 * entries are the old stubs: *out is nulled when non-NULL and
 * FC_ERR_UNSUPPORTED is returned, so fc_accel falls back to CPU,
 * which validates arguments and reports the plain API codes.
 */

#if defined(FC_GPU_ENABLED) && defined(_WIN32)

#define INITGUID
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <d3dcompiler.h>

/* Header signatures for the entry points resolved by name at runtime.
   PFN_D3D12_CREATE_DEVICE and pD3DCompile come from the headers; the
   other two spell the header prototypes with header types. */
/* Root-constant count shared by the root signature builder, the
   cbuffer in both HLSL sources, and fc_d3d12_params_t below. */
#define FC_D3D12_PARAM_COUNT 5u

/* D3DCompile flags for both kernels. OPTIMIZATION_LEVEL3 (0x8000 in
   the SDK and MinGW headers) buys the fastest shader at a one-time
   compile cost, which the per-process pipeline cache (below) pays
   once per kernel rather than per call, so the trade is a win. No
   DEBUG flag: this backend only ships optimised pipelines, and debug
   info would need a matching symbol path to be useful. Guarded so a
   header without the macro falls back to the compiler default (0,
   i.e. OPTIMIZATION_LEVEL1) instead of failing to build. */
#ifdef D3DCOMPILE_OPTIMIZATION_LEVEL3
#define FC_D3D12_COMPILE_FLAGS ((UINT)D3DCOMPILE_OPTIMIZATION_LEVEL3)
#else
#define FC_D3D12_COMPILE_FLAGS 0u
#endif

typedef HRESULT(WINAPI *fc_d3d12_create_dxgi_factory1_fn)(REFIID riid, void **factory_out);
typedef HRESULT(WINAPI *fc_d3d12_serialize_root_signature_fn)(
    const D3D12_ROOT_SIGNATURE_DESC *root_signature_desc, D3D_ROOT_SIGNATURE_VERSION version,
    ID3DBlob **blob, ID3DBlob **error_blob);

/* memcpy keeps the FARPROC-to-function-pointer step free of the
   pedantic object-to-function pointer conversion warning. */
static int fc_d3d12_load_proc(HMODULE module, const char *name, void *out, size_t out_size)
{
    FARPROC proc = NULL;

    if (module == NULL || name == NULL || out == NULL || out_size < sizeof(proc)) {
        return 0;
    }
    proc = GetProcAddress(module, name);
    if (proc == NULL) {
        return 0;
    }
    (void)memcpy(out, &proc, sizeof(proc));
    return 1;
}

/* ID3DBlob and descriptor-heap handle getters go through the vtbl
   directly. The ID3DBlob_* macros do not exist in the MinGW C
   headers (MinGW typedefs ID3DBlob to ID3D10Blob), and the heap
   handle getters return aggregates, which both header sets model in
   C with a hidden out-parameter slot instead of a usable macro. The
   vtbl member names and the out-parameter form are the same in the
   MinGW and Microsoft SDK C headers. */
static void fc_d3d12_blob_release(ID3DBlob *blob)
{
    if (blob != NULL) {
        (void)blob->lpVtbl->Release(blob);
    }
}

static const void *fc_d3d12_blob_data(ID3DBlob *blob)
{
    return blob->lpVtbl->GetBufferPointer(blob);
}

static SIZE_T fc_d3d12_blob_size(ID3DBlob *blob)
{
    return blob->lpVtbl->GetBufferSize(blob);
}

static D3D12_CPU_DESCRIPTOR_HANDLE fc_d3d12_heap_cpu_handle(ID3D12DescriptorHeap *heap)
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle;

    memset(&handle, 0, sizeof(handle));
    (void)heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &handle);
    return handle;
}

static D3D12_GPU_DESCRIPTOR_HANDLE fc_d3d12_heap_gpu_handle(ID3D12DescriptorHeap *heap)
{
    D3D12_GPU_DESCRIPTOR_HANDLE handle;

    memset(&handle, 0, sizeof(handle));
    (void)heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(heap, &handle);
    return handle;
}

/* One committed buffer. heap_type selects UPLOAD, DEFAULT, or
   READBACK; flags carries ALLOW_UNORDERED_ACCESS for the UAV buffer.
   The struct fills are plain memset-plus-assign to match the rest of
   the gpu/ backends. */
static HRESULT fc_d3d12_create_buffer(ID3D12Device *device, size_t bytes,
                                      D3D12_HEAP_TYPE heap_type, D3D12_RESOURCE_FLAGS flags,
                                      D3D12_RESOURCE_STATES initial_state,
                                      ID3D12Resource **resource_out)
{
    D3D12_HEAP_PROPERTIES heap_properties;
    D3D12_RESOURCE_DESC resource_desc;

    if (device == NULL || resource_out == NULL) {
        return E_INVALIDARG;
    }
    *resource_out = NULL;

    memset(&heap_properties, 0, sizeof(heap_properties));
    heap_properties.Type = heap_type;
    heap_properties.CreationNodeMask = 1u;
    heap_properties.VisibleNodeMask = 1u;

    memset(&resource_desc, 0, sizeof(resource_desc));
    resource_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    resource_desc.Width = (UINT64)bytes;
    resource_desc.Height = 1u;
    resource_desc.DepthOrArraySize = 1u;
    resource_desc.MipLevels = 1u;
    resource_desc.Format = DXGI_FORMAT_UNKNOWN;
    resource_desc.SampleDesc.Count = 1u;
    resource_desc.SampleDesc.Quality = 0u;
    /* Buffers must use ROW_MAJOR layout (D3D12_RESOURCE_DESC). */
    resource_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    resource_desc.Flags = flags;

    return ID3D12Device_CreateCommittedResource(device, &heap_properties,
                                                D3D12_HEAP_FLAG_NONE, &resource_desc,
                                                initial_state, NULL, &IID_ID3D12Resource,
                                                (void **)resource_out);
}

/* Factory, first non-software adapter that yields an 11_0 device.
   On failure the factory may be non-NULL (the caller owns it and
   releases it in cleanup); adapter and device stay NULL unless the
   call succeeded. */
static HRESULT fc_d3d12_acquire_device(fc_d3d12_create_dxgi_factory1_fn create_factory,
                                       PFN_D3D12_CREATE_DEVICE create_device,
                                       IDXGIFactory1 **factory_out, IDXGIAdapter1 **adapter_out,
                                       ID3D12Device **device_out)
{
    HRESULT hr = E_FAIL;
    UINT index = 0u;

    if (create_factory == NULL || create_device == NULL || factory_out == NULL ||
        adapter_out == NULL || device_out == NULL) {
        return E_INVALIDARG;
    }
    *factory_out = NULL;
    *adapter_out = NULL;
    *device_out = NULL;

    hr = create_factory(&IID_IDXGIFactory1, (void **)factory_out);
    if (FAILED(hr) || *factory_out == NULL) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    for (index = 0u;; index++) {
        IDXGIAdapter1 *adapter = NULL;
        DXGI_ADAPTER_DESC1 desc;

        hr = IDXGIFactory1_EnumAdapters1(*factory_out, index, &adapter);
        if (FAILED(hr) || adapter == NULL) {
            break;
        }
        memset(&desc, 0, sizeof(desc));
        hr = IDXGIAdapter1_GetDesc1(adapter, &desc);
        if (SUCCEEDED(hr) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) {
            (void)IDXGIAdapter1_Release(adapter);
            continue;
        }
        hr = create_device((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device,
                           (void **)device_out);
        if (SUCCEEDED(hr) && *device_out != NULL) {
            *adapter_out = adapter;
            return S_OK;
        }
        *device_out = NULL;
        (void)IDXGIAdapter1_Release(adapter);
    }
    return FAILED(hr) ? hr : E_FAIL;
}

/* Compile one embedded HLSL source with cs_5_0 and entry point main.
   Entry point and target are fixed here because both embedded
   sources declare exactly one compute entry, `void main(...)`, and
   use SM5-only constructs (StructuredBuffer, RWStructuredBuffer,
   [numthreads]), so cs_5_0 is the lowest target both accept. The
   error blob is released on every path; the shader blob is only
   handed out on success. */
static HRESULT fc_d3d12_compile_shader(pD3DCompile compile, const char *source,
                                       ID3DBlob **shader_out)
{
    ID3DBlob *shader = NULL;
    ID3DBlob *errors = NULL;
    HRESULT hr = E_FAIL;

    if (compile == NULL || source == NULL || shader_out == NULL) {
        return E_INVALIDARG;
    }
    *shader_out = NULL;

    hr = compile(source, (SIZE_T)strlen(source), NULL, NULL, NULL, "main", "cs_5_0",
                 FC_D3D12_COMPILE_FLAGS, 0u, &shader, &errors);
    if (errors != NULL) {
        fc_d3d12_blob_release(errors);
    }
    if (FAILED(hr) || shader == NULL) {
        if (shader != NULL) {
            fc_d3d12_blob_release(shader);
        }
        return FAILED(hr) ? hr : E_FAIL;
    }
    *shader_out = shader;
    return S_OK;
}

/* Root signature shared by both kernels: SRV table (t0), UAV table
   (u0), five 32-bit root constants (b0). The ranges and the constant
   count are the whole contract with the HLSL below, so they live in
   exactly one place here. The ranges use the v1
   D3D12_DESCRIPTOR_RANGE form that root signature version 1.0 takes:
   that struct has no Flags member (Flags exists only on
   D3D12_DESCRIPTOR_RANGE1 for the 1.1 form), so the memset below
   zeroes every field and each field is then set explicitly. */
static HRESULT fc_d3d12_create_root_signature(ID3D12Device *device,
                                              fc_d3d12_serialize_root_signature_fn serialize_root,
                                              ID3D12RootSignature **signature_out)
{
    D3D12_DESCRIPTOR_RANGE srv_range;
    D3D12_DESCRIPTOR_RANGE uav_range;
    D3D12_ROOT_PARAMETER root_params[3];
    D3D12_ROOT_SIGNATURE_DESC root_desc;
    ID3DBlob *root_blob = NULL;
    ID3DBlob *root_error = NULL;
    HRESULT hr = E_FAIL;

    if (device == NULL || serialize_root == NULL || signature_out == NULL) {
        return E_INVALIDARG;
    }
    *signature_out = NULL;

    memset(&srv_range, 0, sizeof(srv_range));
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 1u;
    srv_range.BaseShaderRegister = 0u;
    srv_range.RegisterSpace = 0u;
    srv_range.OffsetInDescriptorsFromTableStart = 0u;

    memset(&uav_range, 0, sizeof(uav_range));
    uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uav_range.NumDescriptors = 1u;
    uav_range.BaseShaderRegister = 0u;
    uav_range.RegisterSpace = 0u;
    uav_range.OffsetInDescriptorsFromTableStart = 0u;

    memset(&root_params[0], 0, sizeof(root_params[0]));
    root_params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    root_params[0].DescriptorTable.NumDescriptorRanges = 1u;
    root_params[0].DescriptorTable.pDescriptorRanges = &srv_range;
    root_params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    memset(&root_params[1], 0, sizeof(root_params[1]));
    root_params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    root_params[1].DescriptorTable.NumDescriptorRanges = 1u;
    root_params[1].DescriptorTable.pDescriptorRanges = &uav_range;
    root_params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    memset(&root_params[2], 0, sizeof(root_params[2]));
    root_params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    root_params[2].Constants.ShaderRegister = 0u;
    root_params[2].Constants.RegisterSpace = 0u;
    root_params[2].Constants.Num32BitValues = FC_D3D12_PARAM_COUNT;
    root_params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    memset(&root_desc, 0, sizeof(root_desc));
    root_desc.NumParameters = 3u;
    root_desc.pParameters = root_params;
    root_desc.NumStaticSamplers = 0u;
    root_desc.pStaticSamplers = NULL;
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    hr = serialize_root(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &root_blob, &root_error);
    if (root_error != NULL) {
        fc_d3d12_blob_release(root_error);
    }
    if (FAILED(hr) || root_blob == NULL) {
        if (root_blob != NULL) {
            fc_d3d12_blob_release(root_blob);
        }
        return FAILED(hr) ? hr : E_FAIL;
    }
    hr = ID3D12Device_CreateRootSignature(device, 0u, fc_d3d12_blob_data(root_blob),
                                          fc_d3d12_blob_size(root_blob),
                                          &IID_ID3D12RootSignature, (void **)signature_out);
    fc_d3d12_blob_release(root_blob);
    if (FAILED(hr) || *signature_out == NULL) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    return S_OK;
}

/* Compile one kernel and build its pipeline state against the cached
   root signature. CreateComputePipelineState copies the shader
   bytecode, so the blob is released here on every path. */
static HRESULT fc_d3d12_create_pipeline(ID3D12Device *device, ID3D12RootSignature *root_signature,
                                        pD3DCompile compile, const char *source,
                                        ID3D12PipelineState **pipeline_out)
{
    ID3DBlob *shader_blob = NULL;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc;
    HRESULT hr = E_FAIL;

    if (device == NULL || root_signature == NULL || compile == NULL || source == NULL ||
        pipeline_out == NULL) {
        return E_INVALIDARG;
    }
    *pipeline_out = NULL;

    hr = fc_d3d12_compile_shader(compile, source, &shader_blob);
    if (FAILED(hr) || shader_blob == NULL) {
        if (shader_blob != NULL) {
            fc_d3d12_blob_release(shader_blob);
        }
        return FAILED(hr) ? hr : E_FAIL;
    }

    memset(&pipeline_desc, 0, sizeof(pipeline_desc));
    pipeline_desc.pRootSignature = root_signature;
    pipeline_desc.CS.pShaderBytecode = fc_d3d12_blob_data(shader_blob);
    pipeline_desc.CS.BytecodeLength = fc_d3d12_blob_size(shader_blob);
    pipeline_desc.NodeMask = 0u;
    pipeline_desc.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
    hr = ID3D12Device_CreateComputePipelineState(device, &pipeline_desc,
                                                  &IID_ID3D12PipelineState, (void **)pipeline_out);
    fc_d3d12_blob_release(shader_blob);
    if (FAILED(hr) || *pipeline_out == NULL) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    return S_OK;
}

/* ------------------------------------------------------------------ */
/* Process-lifetime cache.                                            */
/*                                                                    */
/* Device creation plus runtime shader compilation cost tens to      */
/* hundreds of milliseconds on Windows, which once per call would    */
/* make the accel path unusable. The DLL handles, factory, adapter,  */
/* device, queue, fence, and root signature are therefore built      */
/* once behind fc_d3d12_cache_lock and never released; the OS        */
/* reclaims them at process exit, which also removes every           */
/* release-ordering question for objects concurrent calls share.     */
/* Each pipeline state is built at most once per kernel per process  */
/* under the same lock. Per-call objects (allocator, command list,   */
/* event, committed buffers, descriptor heap) are still created and  */
/* released per call, because a command allocator and list cannot    */
/* be shared between concurrent submissions.                          */
/*                                                                    */
/* Thread safety: ID3D12Device creation methods, command queue       */
/* ExecuteCommandLists/Signal, fence accessors, and pipeline state   */
/* use are thread-safe in D3D12. Cache fields are immutable once     */
/* the cache is ready, so callers copy a snapshot under the lock     */
/* and use it after releasing the lock; the borrowed pipeline        */
/* pointer is safe on the same terms. Submission is serialised by    */
/* fc_d3d12_submit_lock so fence values are incremented, executed,   */
/* and signalled in the same order on the shared queue.              */
/* ------------------------------------------------------------------ */

typedef struct {
    HMODULE dxgi_module;
    HMODULE d3d12_module;
    HMODULE compiler_module;
    pD3DCompile compile_shader;
    IDXGIFactory1 *factory;
    IDXGIAdapter1 *adapter;
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    ID3D12Fence *fence;
    ID3D12RootSignature *root_signature;
    ID3D12PipelineState *resize_pipeline;
    ID3D12PipelineState *blur_pipeline;
} fc_d3d12_cache_t;

static fc_d3d12_cache_t fc_d3d12_cache;
static SRWLOCK fc_d3d12_cache_lock = SRWLOCK_INIT;
static SRWLOCK fc_d3d12_submit_lock = SRWLOCK_INIT;
/* Guarded by fc_d3d12_cache_lock: 0 = untried, 1 = ready, 2 = failed.
   The failed state latches on purpose: a missing DLL, adapter, or
   feature level does not heal mid-process, so one failed attempt per
   process beats a device-create attempt on every call. */
static int fc_d3d12_cache_state = 0;
static int fc_d3d12_resize_pipeline_failed = 0;
static int fc_d3d12_blur_pipeline_failed = 0;
static volatile LONG64 fc_d3d12_fence_counter = 0;

/* Runs with fc_d3d12_cache_lock held. On failure, whatever was built
   stays in the cache struct unused: the latched failed state means
   nothing references the bundle again, and process exit reclaims
   the objects, so no release ordering is needed on this path. */
static int fc_d3d12_cache_fill_locked(void)
{
    fc_d3d12_create_dxgi_factory1_fn create_factory = NULL;
    PFN_D3D12_CREATE_DEVICE create_device_fn = NULL;
    fc_d3d12_serialize_root_signature_fn serialize_root = NULL;
    pD3DCompile compile_fn = NULL;
    D3D12_COMMAND_QUEUE_DESC queue_desc;
    HRESULT hr = E_FAIL;

    /* dxgi.dll, d3d12.dll, and d3dcompiler_47.dll are inbox DLLs in
       System32 on Windows 10 and later. LOAD_LIBRARY_SEARCH_SYSTEM32
       restricts the search to System32, blocking DLL search-order
       hijacking from the application directory or PATH. */
    fc_d3d12_cache.dxgi_module =
        LoadLibraryExW(L"dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    fc_d3d12_cache.d3d12_module =
        LoadLibraryExW(L"d3d12.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    fc_d3d12_cache.compiler_module =
        LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (fc_d3d12_cache.dxgi_module == NULL || fc_d3d12_cache.d3d12_module == NULL ||
        fc_d3d12_cache.compiler_module == NULL) {
        return 0;
    }
    if (!fc_d3d12_load_proc(fc_d3d12_cache.dxgi_module, "CreateDXGIFactory1", &create_factory,
                            sizeof(create_factory)) ||
        !fc_d3d12_load_proc(fc_d3d12_cache.d3d12_module, "D3D12CreateDevice", &create_device_fn,
                            sizeof(create_device_fn)) ||
        !fc_d3d12_load_proc(fc_d3d12_cache.d3d12_module, "D3D12SerializeRootSignature",
                            &serialize_root, sizeof(serialize_root)) ||
        !fc_d3d12_load_proc(fc_d3d12_cache.compiler_module, "D3DCompile", &compile_fn,
                            sizeof(compile_fn))) {
        return 0;
    }
    fc_d3d12_cache.compile_shader = compile_fn;

    hr = fc_d3d12_acquire_device(create_factory, create_device_fn, &fc_d3d12_cache.factory,
                                 &fc_d3d12_cache.adapter, &fc_d3d12_cache.device);
    if (FAILED(hr) || fc_d3d12_cache.device == NULL) {
        return 0;
    }

    memset(&queue_desc, 0, sizeof(queue_desc));
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    queue_desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queue_desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queue_desc.NodeMask = 0u;
    hr = ID3D12Device_CreateCommandQueue(fc_d3d12_cache.device, &queue_desc,
                                          &IID_ID3D12CommandQueue, (void **)&fc_d3d12_cache.queue);
    if (FAILED(hr) || fc_d3d12_cache.queue == NULL) {
        return 0;
    }

    hr = ID3D12Device_CreateFence(fc_d3d12_cache.device, (UINT64)0, D3D12_FENCE_FLAG_NONE,
                                   &IID_ID3D12Fence, (void **)&fc_d3d12_cache.fence);
    if (FAILED(hr) || fc_d3d12_cache.fence == NULL) {
        return 0;
    }

    hr = fc_d3d12_create_root_signature(fc_d3d12_cache.device, serialize_root,
                                        &fc_d3d12_cache.root_signature);
    return SUCCEEDED(hr) && fc_d3d12_cache.root_signature != NULL;
}

/* Snapshot of the cache bundle, or 0 when the build failed. The
   snapshot stays valid after the lock is released because the cache
   is never released or mutated once ready (pipeline slots aside,
   and those only transition NULL to built under the lock). */
static int fc_d3d12_cache_get(fc_d3d12_cache_t *out)
{
    int ready = 0;

    if (out == NULL) {
        return 0;
    }
    AcquireSRWLockExclusive(&fc_d3d12_cache_lock);
    if (fc_d3d12_cache_state == 0) {
        fc_d3d12_cache_state = fc_d3d12_cache_fill_locked() ? 1 : 2;
    }
    ready = fc_d3d12_cache_state == 1;
    if (ready) {
        *out = fc_d3d12_cache;
    }
    ReleaseSRWLockExclusive(&fc_d3d12_cache_lock);
    return ready;
}

int fc_gpu_d3d12_probe_device(char *name_out, size_t name_cap)
{
    fc_d3d12_cache_t cache;
    if (!fc_d3d12_cache_get(&cache)) {
        return 0;
    }
    if (name_out != NULL && name_cap > 0u) {
        const char *label = "Direct3D 12";
        size_t i = 0u;
        while (label[i] != '\0' && i + 1u < name_cap) {
            name_out[i] = label[i];
            i++;
        }
        name_out[i] = '\0';
    }
    return 1;
}

/* Borrowed per-kernel pipeline: the caller must not release it. A
   build failure latches per kernel, so one kernel that fails to
   compile never blocks the other. Building under the cache lock
   serialises the two threads that race to build the same pipeline;
   every other caller waits only for that one-time cost. */
static int fc_d3d12_cache_pipeline(int blur_pipeline, const char *source,
                                   ID3D12PipelineState **pipeline_out)
{
    ID3D12PipelineState *pipeline = NULL;
    int *failed = NULL;
    HRESULT hr = E_FAIL;

    if (source == NULL || pipeline_out == NULL) {
        return 0;
    }
    *pipeline_out = NULL;

    AcquireSRWLockExclusive(&fc_d3d12_cache_lock);
    if (fc_d3d12_cache_state == 0) {
        fc_d3d12_cache_state = fc_d3d12_cache_fill_locked() ? 1 : 2;
    }
    if (fc_d3d12_cache_state == 1) {
        failed = blur_pipeline ? &fc_d3d12_blur_pipeline_failed
                               : &fc_d3d12_resize_pipeline_failed;
        pipeline =
            blur_pipeline ? fc_d3d12_cache.blur_pipeline : fc_d3d12_cache.resize_pipeline;
        if (pipeline == NULL && *failed == 0) {
            hr = fc_d3d12_create_pipeline(fc_d3d12_cache.device, fc_d3d12_cache.root_signature,
                                          fc_d3d12_cache.compile_shader, source, &pipeline);
            if (SUCCEEDED(hr) && pipeline != NULL) {
                if (blur_pipeline) {
                    fc_d3d12_cache.blur_pipeline = pipeline;
                } else {
                    fc_d3d12_cache.resize_pipeline = pipeline;
                }
            } else {
                pipeline = NULL;
                *failed = 1;
            }
        }
    }
    ReleaseSRWLockExclusive(&fc_d3d12_cache_lock);

    *pipeline_out = pipeline;
    return pipeline != NULL;
}

/* ------------------------------------------------------------------ */
/* Embedded HLSL kernels.                                             */
/*                                                                    */
/* Pixels travel as packed uint32 with the little-endian RGBA byte    */
/* order of fc_pixel_t (r in bits 0..7, g 8..15, b 16..23, a          */
/* 24..31); StructuredBuffer<uint> with a 4-byte stride carries that  */
/* layout directly. Root signature: parameter 0 = SRV table (t0     */
/* source), parameter 1 = UAV table (u0 destination), parameter 2 =   */
/* 32-bit root constants (b0) holding the five uint32 params below.   */
/*                                                                    */
/* Resize math mirrors the CPU reference (src/simd/fc_k_resize.h):    */
/* centre = (dst + 0.5) * (src_len / dst_len) - 0.5 per axis,         */
/* support = max(scale, 1), taps over [ceil(centre - radius),         */
/* floor(centre + radius)] with radius = base * support (base 1 for   */
/* bilinear, 2 for bicubic), edge indices clamped (replicated),       */
/* weights renormalised by their sum -- per axis in the CPU, here as  */
/* the equivalent separable 2D product wx*wy, the same form the       */
/* Metal kernel uses. Mode 0 is nearest, 1 bilinear, 2 bicubic.       */
/* The blur kernel reads the fifth param as its radius instead.       */
/* ------------------------------------------------------------------ */

static const char fc_d3d12_resize_source[] =
    "cbuffer Params : register(b0) {\n"
    "    uint src_w;\n"
    "    uint src_h;\n"
    "    uint dst_w;\n"
    "    uint dst_h;\n"
    "    uint mode;\n"
    "};\n"
    "StructuredBuffer<uint> Input : register(t0);\n"
    "RWStructuredBuffer<uint> Output : register(u0);\n"
    "static float4 unpack_px(uint p) {\n"
    "    return float4(float(p & 0xffu), float((p >> 8u) & 0xffu),\n"
    "                  float((p >> 16u) & 0xffu), float((p >> 24u) & 0xffu));\n"
    "}\n"
    "static uint pack_px(float4 c) {\n"
    "    uint r = uint(clamp(c.r + 0.5f, 0.0f, 255.0f));\n"
    "    uint g = uint(clamp(c.g + 0.5f, 0.0f, 255.0f));\n"
    "    uint b = uint(clamp(c.b + 0.5f, 0.0f, 255.0f));\n"
    "    uint a = uint(clamp(c.a + 0.5f, 0.0f, 255.0f));\n"
    "    return r | (g << 8u) | (b << 16u) | (a << 24u);\n"
    "}\n"
    "static float eval_kernel(uint kern_mode, float x) {\n"
    "    float ax = abs(x);\n"
    "    if (kern_mode == 2u) {\n"
    "        float a = -0.5f;\n"
    "        if (ax < 1.0f) { return ((a + 2.0f) * ax - (a + 3.0f)) * ax * ax + 1.0f; }\n"
    "        if (ax < 2.0f) { return a * (((ax - 5.0f) * ax + 8.0f) * ax - 4.0f); }\n"
    "        return 0.0f;\n"
    "    }\n"
    "    if (ax >= 1.0f) { return 0.0f; }\n"
    "    return 1.0f - ax;\n"
    "}\n"
    "[numthreads(8, 8, 1)]\n"
    "void main(uint2 gid : SV_DispatchThreadID) {\n"
    "    if (gid.x >= dst_w || gid.y >= dst_h) { return; }\n"
    "    float scale_x = float(src_w) / float(dst_w);\n"
    "    float scale_y = float(src_h) / float(dst_h);\n"
    "    float cx = (float(gid.x) + 0.5f) * scale_x - 0.5f;\n"
    "    float cy = (float(gid.y) + 0.5f) * scale_y - 0.5f;\n"
    "    if (mode == 0u) {\n"
    "        int sx = clamp(int(floor(cx + 0.5f)), 0, int(src_w) - 1);\n"
    "        int sy = clamp(int(floor(cy + 0.5f)), 0, int(src_h) - 1);\n"
    "        Output[gid.y * dst_w + gid.x] = Input[uint(sy) * src_w + uint(sx)];\n"
    "        return;\n"
    "    }\n"
    "    float support_x = max(scale_x, 1.0f);\n"
    "    float support_y = max(scale_y, 1.0f);\n"
    "    float base_radius = (mode == 2u) ? 2.0f : 1.0f;\n"
    "    float radius_x = base_radius * support_x;\n"
    "    float radius_y = base_radius * support_y;\n"
    "    int x_first = int(ceil(cx - radius_x));\n"
    "    int x_last = int(floor(cx + radius_x));\n"
    "    int y_first = int(ceil(cy - radius_y));\n"
    "    int y_last = int(floor(cy + radius_y));\n"
    "    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);\n"
    "    float wsum = 0.0f;\n"
    "    for (int sy = y_first; sy <= y_last; sy++) {\n"
    "        float wy = eval_kernel(mode, (float(sy) - cy) / support_y);\n"
    "        if (wy == 0.0f) { continue; }\n"
    "        int yy = clamp(sy, 0, int(src_h) - 1);\n"
    "        for (int sx = x_first; sx <= x_last; sx++) {\n"
    "            float wx = eval_kernel(mode, (float(sx) - cx) / support_x);\n"
    "            if (wx == 0.0f) { continue; }\n"
    "            int xx = clamp(sx, 0, int(src_w) - 1);\n"
    "            float w = wx * wy;\n"
    "            acc += unpack_px(Input[uint(yy) * src_w + uint(xx)]) * w;\n"
    "            wsum += w;\n"
    "        }\n"
    "    }\n"
    "    if (abs(wsum) < 1e-12f) {\n"
    "        int sx = clamp(int(floor(cx + 0.5f)), 0, int(src_w) - 1);\n"
    "        int sy = clamp(int(floor(cy + 0.5f)), 0, int(src_h) - 1);\n"
    "        Output[gid.y * dst_w + gid.x] = Input[uint(sy) * src_w + uint(sx)];\n"
    "        return;\n"
    "    }\n"
    "    Output[gid.y * dst_w + gid.x] = pack_px(acc / wsum);\n"
    "}\n";

/* Box blur: direct (2r+1)^2 neighbourhood sum per output pixel,
 * edge coordinates clamped (replication), single final rounding
 * (sum + count/2) / count, the same rule the Metal kernel uses. The
 * CPU kernel is separable with a rounded intermediate, so this form
 * can differ by 1 LSB per channel, inside the +-2 tolerance the
 * fc_accel contract allows. The host refuses radius > 128. Here the
 * fifth cbuffer field (mode) carries the radius. */
static const char fc_d3d12_box_blur_source[] =
    "cbuffer Params : register(b0) {\n"
    "    uint src_w;\n"
    "    uint src_h;\n"
    "    uint dst_w;\n"
    "    uint dst_h;\n"
    "    uint mode;\n"
    "};\n"
    "StructuredBuffer<uint> Input : register(t0);\n"
    "RWStructuredBuffer<uint> Output : register(u0);\n"
    "[numthreads(8, 8, 1)]\n"
    "void main(uint2 gid : SV_DispatchThreadID) {\n"
    "    if (gid.x >= src_w || gid.y >= src_h) { return; }\n"
    "    int rad = int(mode);\n"
    "    uint rsum = 0u;\n"
    "    uint gsum = 0u;\n"
    "    uint bsum = 0u;\n"
    "    uint asum = 0u;\n"
    "    for (int dy = -rad; dy <= rad; dy++) {\n"
    "        int yy = clamp(int(gid.y) + dy, 0, int(src_h) - 1);\n"
    "        for (int dx = -rad; dx <= rad; dx++) {\n"
    "            int xx = clamp(int(gid.x) + dx, 0, int(src_w) - 1);\n"
    "            uint px = Input[uint(yy) * src_w + uint(xx)];\n"
    "            rsum += px & 0xffu;\n"
    "            gsum += (px >> 8u) & 0xffu;\n"
    "            bsum += (px >> 16u) & 0xffu;\n"
    "            asum += (px >> 24u) & 0xffu;\n"
    "        }\n"
    "    }\n"
    "    uint count = (2u * mode + 1u) * (2u * mode + 1u);\n"
    "    uint half = count / 2u;\n"
    "    uint r = (rsum + half) / count;\n"
    "    uint g = (gsum + half) / count;\n"
    "    uint b = (bsum + half) / count;\n"
    "    uint a = (asum + half) / count;\n"
    "    Output[gid.y * src_w + gid.x] = r | (g << 8u) | (b << 16u) | (a << 24u);\n"
    "}\n";

/* Must match cbuffer Params in both HLSL sources above. mode is the
   resize kernel id (0 nearest, 1 bilinear, 2 bicubic) for resize and
   the radius for box blur. */
typedef struct {
    uint32_t src_w;
    uint32_t src_h;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t mode;
} fc_d3d12_params_t;

/* Largest direct 2D tap product the resize kernel will run. Extreme
   downscales would need far more taps per pixel in this form, where
   the CPU separable passes stay linear; those fall back to CPU. */
#define FC_D3D12_MAX_RESIZE_TAPS 4096.0
/* Direct blur cost grows as (2r+1)^2 per pixel; beyond this radius
   the CPU kernel is the better implementation. */
#define FC_D3D12_MAX_BOX_RADIUS 128u
#define FC_D3D12_THREADGROUP 8u
/* Bound on the fence wait in fc_d3d12_run_rgba. A job that runs past
   the bound returns FC_ERR_UNSUPPORTED and the CPU path recomputes,
   which beats blocking the caller forever on a hung GPU. TDR device
   removal normally ends a hung job long before this bound. */
#define FC_D3D12_FENCE_TIMEOUT_MS 30000u
#define FC_D3D12_FENCE_POLL_MS 100u

/* fc_d3d12_params_t must stay a packed match for cbuffer Params in
   both HLSL sources: five uint32 fields, in order, no padding. */
_Static_assert(sizeof(fc_d3d12_params_t) == (size_t)FC_D3D12_PARAM_COUNT * 4u,
               "fc_d3d12_params_t layout must match HLSL cbuffer Params");

/* RGBA32-only input gate shared by both entries, mirroring the Metal
   backend: structurally invalid images are FC_ERR_INVALID_ARG
   (matching the plain CPU APIs), any other format is
   FC_ERR_UNSUPPORTED so the caller runs its CPU path. */
static fc_status_t fc_d3d12_validate_rgba_src(const fc_image_t *src)
{
    if (src == NULL || src->data == NULL || src->width == 0u || src->height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (src->format != FC_PIXFMT_RGBA32) {
        return FC_ERR_UNSUPPORTED;
    }
    if ((uint64_t)src->stride < (uint64_t)src->width * 4u) {
        return FC_ERR_INVALID_ARG;
    }
    return FC_OK;
}

/* Device-removed gate for the stages around the recorded work.
    GetDeviceRemovedReason returns S_OK while the device lives and a
    failure HRESULT (device removed/reset) once it does not, so a
    removed cached device fails fast to FC_ERR_UNSUPPORTED instead
    of running into a Map or, worse, a readback of never-copied data.
    The recording calls themselves (CopyBufferRegion, barriers,
    Dispatch, root binds) return void and have no HRESULT to check;
    removal there surfaces at Signal or at the bounded fence wait,
    and the completed-value sentinel check after the wait rejects it.
    Call sites: before the upload Map (nothing submitted yet, so the
    cleanup path safely releases per-call objects) and after the
    fence wait, before the readback Map. */
static int fc_d3d12_device_removed(ID3D12Device *device)
{
    return device == NULL || FAILED(ID3D12Device_GetDeviceRemovedReason(device));
}

/* One full D3D12 run: cached device/queue/fence/root signature and
 * pipeline (borrowed from the process-lifetime cache) -> per-call
 * allocator, list, event, buffers and views -> upload copy ->
 * dispatch -> fence wait -> readback copy into dst (already created
 * at the output size).
 *
 * Every D3D12/DXGI/D3DCompile failure maps to FC_ERR_UNSUPPORTED (the
 * status initialiser); dst is only written on FC_OK. Per-call COM
 * objects are released in reverse creation order on every path;
 * cached objects (device, queue, fence, root signature, pipeline,
 * DLL handles) are never released here. The one exception: if
 * ExecuteCommandLists has run but the fence wait did not complete,
 * the per-call allocator, list, buffers, heap, and event are
 * deliberately leaked, because the pending GPU work still
 * references them. */
static fc_status_t fc_d3d12_run_rgba(const fc_image_t *src, fc_image_t *dst,
                                     const char *hlsl_source, int blur_pipeline,
                                     const fc_d3d12_params_t *params)
{
    fc_status_t status = FC_ERR_UNSUPPORTED;
    fc_d3d12_cache_t cache;
    ID3D12PipelineState *pipeline = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    HANDLE event = NULL;
    ID3D12Resource *upload = NULL;
    ID3D12Resource *src_buffer = NULL;
    ID3D12Resource *dst_buffer = NULL;
    ID3D12Resource *readback = NULL;
    ID3D12DescriptorHeap *heap = NULL;
    uint64_t src_pixels = 0u;
    uint64_t dst_pixels = 0u;
    size_t src_packed_row = 0u;
    size_t dst_packed_row = 0u;
    size_t src_bytes = 0u;
    size_t dst_bytes = 0u;
    HRESULT hr = E_FAIL;
    UINT descriptor_increment = 0u;
    uint64_t fence_value = 0u;
    int submitted = 0;
    uint32_t y = 0u;

    memset(&cache, 0, sizeof(cache));

    if (src == NULL || dst == NULL || hlsl_source == NULL || params == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    src_pixels = (uint64_t)src->width * (uint64_t)src->height;
    dst_pixels = (uint64_t)dst->width * (uint64_t)dst->height;
    if (src_pixels > (uint64_t)UINT32_MAX || dst_pixels > (uint64_t)UINT32_MAX) {
        return FC_ERR_UNSUPPORTED;
    }
    if (src_pixels > (uint64_t)SIZE_MAX / 4u || dst_pixels > (uint64_t)SIZE_MAX / 4u) {
        return FC_ERR_UNSUPPORTED;
    }
    if ((uint64_t)dst->stride < (uint64_t)dst->width * 4u) {
        return FC_ERR_INVALID_ARG;
    }
    src_packed_row = (size_t)src->width * 4u;
    dst_packed_row = (size_t)dst->width * 4u;
    src_bytes = (size_t)src_pixels * 4u;
    dst_bytes = (size_t)dst_pixels * 4u;

    if (!fc_d3d12_cache_get(&cache)) {
        goto done;
    }
    /* Borrowed cached pipeline: built at most once per kernel per
       process, never released by this call. */
    if (!fc_d3d12_cache_pipeline(blur_pipeline, hlsl_source, &pipeline)) {
        goto done;
    }

    hr = ID3D12Device_CreateCommandAllocator(cache.device, D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                             &IID_ID3D12CommandAllocator, (void **)&allocator);
    if (FAILED(hr) || allocator == NULL) {
        goto done;
    }
    hr = ID3D12Device_CreateCommandList(cache.device, 0u, D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                        allocator, NULL, &IID_ID3D12GraphicsCommandList,
                                        (void **)&list);
    if (FAILED(hr) || list == NULL) {
        goto done;
    }
    event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (event == NULL) {
        goto done;
    }

    hr = fc_d3d12_create_buffer(cache.device, src_bytes, D3D12_HEAP_TYPE_UPLOAD,
                                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ,
                                &upload);
    if (FAILED(hr) || upload == NULL) {
        goto done;
    }
    hr = fc_d3d12_create_buffer(cache.device, src_bytes, D3D12_HEAP_TYPE_DEFAULT,
                                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST,
                                &src_buffer);
    if (FAILED(hr) || src_buffer == NULL) {
        goto done;
    }
    hr = fc_d3d12_create_buffer(cache.device, dst_bytes, D3D12_HEAP_TYPE_DEFAULT,
                                D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                D3D12_RESOURCE_STATE_COMMON, &dst_buffer);
    if (FAILED(hr) || dst_buffer == NULL) {
        goto done;
    }
    hr = fc_d3d12_create_buffer(cache.device, dst_bytes, D3D12_HEAP_TYPE_READBACK,
                                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST,
                                &readback);
    if (FAILED(hr) || readback == NULL) {
        goto done;
    }

    {
        D3D12_DESCRIPTOR_HEAP_DESC heap_desc;
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc;
        D3D12_CPU_DESCRIPTOR_HANDLE srv_handle;
        D3D12_CPU_DESCRIPTOR_HANDLE uav_handle;

        memset(&heap_desc, 0, sizeof(heap_desc));
        heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        /* Exactly the two root descriptor tables: slot 0 SRV (root
           parameter 0, t0) and slot 1 UAV (root parameter 1, u0),
           one descriptor each per the ranges in
           fc_d3d12_create_root_signature. Root parameter 2 is five
           32-bit constants (b0), which live in the command stream,
           not in this heap, so they add no descriptors. The heap
           stays per call even though the device is cached:
           concurrent calls each need their own shader-visible heap,
           and a shared heap would force a lock held from view
           creation until the fence wait. It is released in done:
           only with submitted clear, which on the success path is
           after the fence wait completes. */
        heap_desc.NumDescriptors = 2u;
        heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        heap_desc.NodeMask = 0u;
        hr = ID3D12Device_CreateDescriptorHeap(cache.device, &heap_desc,
                                               &IID_ID3D12DescriptorHeap, (void **)&heap);
        if (FAILED(hr) || heap == NULL) {
            goto done;
        }

        memset(&srv_desc, 0, sizeof(srv_desc));
        srv_desc.Format = DXGI_FORMAT_UNKNOWN;
        srv_desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv_desc.Buffer.FirstElement = 0u;
        srv_desc.Buffer.NumElements = (UINT)src_pixels;
        srv_desc.Buffer.StructureByteStride = 4u;
        srv_desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;

        memset(&uav_desc, 0, sizeof(uav_desc));
        uav_desc.Format = DXGI_FORMAT_UNKNOWN;
        uav_desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        uav_desc.Buffer.FirstElement = 0u;
        uav_desc.Buffer.NumElements = (UINT)dst_pixels;
        uav_desc.Buffer.StructureByteStride = 4u;
        uav_desc.Buffer.CounterOffsetInBytes = 0u;
        uav_desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;

        srv_handle = fc_d3d12_heap_cpu_handle(heap);
        descriptor_increment = ID3D12Device_GetDescriptorHandleIncrementSize(
            cache.device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        if (descriptor_increment == 0u) {
            goto done;
        }
        uav_handle = srv_handle;
        uav_handle.ptr += (SIZE_T)descriptor_increment;
        ID3D12Device_CreateShaderResourceView(cache.device, src_buffer, &srv_desc, srv_handle);
        ID3D12Device_CreateUnorderedAccessView(cache.device, dst_buffer, NULL, &uav_desc,
                                               uav_handle);
    }

    /* Stage the packed source rows into the upload buffer. The
       device-removed gate runs first: if the cached device died
       since it was built, fail here (still nothing submitted, so
       cleanup releases safely) rather than mapping an upload buffer
       on a dead device. The Map HRESULT is checked regardless. The
       Map read range is NULL, which means the whole resource (and
       for an upload heap the range does not narrow CPU visibility).
       The Unmap range is explicit instead of NULL: the packed rows
       cover the whole buffer, so the written range is
       [0, src_bytes), which states exactly what the CPU touched. */
    {
        void *mapped = NULL;
        D3D12_RANGE written_range;

        if (fc_d3d12_device_removed(cache.device)) {
            goto done;
        }
        hr = ID3D12Resource_Map(upload, 0u, NULL, &mapped);
        if (FAILED(hr) || mapped == NULL) {
            goto done;
        }
        for (y = 0u; y < src->height; y++) {
            (void)memcpy((uint8_t *)mapped + (size_t)y * src_packed_row,
                         src->data + (size_t)y * src->stride, src_packed_row);
        }
        written_range.Begin = (SIZE_T)0;
        written_range.End = (SIZE_T)src_bytes;
        ID3D12Resource_Unmap(upload, 0u, &written_range);
    }

    /* Freshly created lists may be open or closed depending on the
       runtime; Close (ignored if already closed) then Reset covers
       both, and a Reset failure falls back via UNSUPPORTED. */
    (void)ID3D12GraphicsCommandList_Close(list);
    hr = ID3D12GraphicsCommandList_Reset(list, allocator, NULL);
    if (FAILED(hr)) {
        goto done;
    }

    ID3D12GraphicsCommandList_CopyBufferRegion(list, src_buffer, (UINT64)0, upload, (UINT64)0,
                                               (UINT64)src_bytes);
    {
        D3D12_RESOURCE_BARRIER barriers[2];

        memset(&barriers[0], 0, sizeof(barriers[0]));
        barriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[0].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barriers[0].Transition.pResource = src_buffer;
        barriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        barriers[0].Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        memset(&barriers[1], 0, sizeof(barriers[1]));
        barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[1].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barriers[1].Transition.pResource = dst_buffer;
        barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
        barriers[1].Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        ID3D12GraphicsCommandList_ResourceBarrier(list, 2u, barriers);
    }

    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, cache.root_signature);
    {
        D3D12_GPU_DESCRIPTOR_HANDLE heap_handle =
            fc_d3d12_heap_gpu_handle(heap);

        ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1u, &heap);
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(list, 0u, heap_handle);
        heap_handle.ptr += (UINT64)descriptor_increment;
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(list, 1u, heap_handle);
    }
    ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(list, 2u, FC_D3D12_PARAM_COUNT, params,
                                                           0u);
    /* (dim - 1) / group + 1 cannot overflow the way dim + group - 1 can. */
    ID3D12GraphicsCommandList_Dispatch(
        list, (dst->width - 1u) / FC_D3D12_THREADGROUP + 1u,
        (dst->height - 1u) / FC_D3D12_THREADGROUP + 1u, 1u);

    {
        D3D12_RESOURCE_BARRIER barrier;

        memset(&barrier, 0, sizeof(barrier));
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = dst_buffer;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1u, &barrier);
    }
    ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, (UINT64)0, dst_buffer,
                                               (UINT64)0, (UINT64)dst_bytes);

    hr = ID3D12GraphicsCommandList_Close(list);
    if (FAILED(hr)) {
        goto done;
    }
    /* Increment, execute, and signal under one lock: on the shared
       queue and fence, values must land in strictly increasing
       submission order, and two threads racing here could otherwise
       signal a lower value after a higher one. */
    AcquireSRWLockExclusive(&fc_d3d12_submit_lock);
    fence_value = (uint64_t)InterlockedIncrement64(&fc_d3d12_fence_counter);
    ID3D12CommandQueue_ExecuteCommandLists(cache.queue, 1u, (ID3D12CommandList *const *)&list);
    submitted = 1;
    hr = ID3D12CommandQueue_Signal(cache.queue, cache.fence, fence_value);
    ReleaseSRWLockExclusive(&fc_d3d12_submit_lock);
    if (FAILED(hr)) {
        goto done;
    }
    /* Bounded wait on this call's fence value. The event wait runs
       in short slices against a deadline so a hung GPU cannot block
       the caller forever; expiry falls through to FC_ERR_UNSUPPORTED
       (CPU fallback) with submitted still set, so the per-call
       objects the pending work references stay alive. A completed
       value of UINT64_MAX is the device-removed sentinel, not
       success, and a removed device is also rejected through
       GetDeviceRemovedReason before the readback is mapped. */
    {
        uint64_t completed = ID3D12Fence_GetCompletedValue(cache.fence);
        /* DWORD tick subtraction stays correct across the 49-day wrap
           for any interval far below 2^31 ms, which 30 s is. */
        DWORD start_ms = GetTickCount();

        if (completed < fence_value) {
            hr = ID3D12Fence_SetEventOnCompletion(cache.fence, fence_value, event);
            if (FAILED(hr)) {
                goto done;
            }
            while (completed < fence_value) {
                DWORD elapsed_ms = GetTickCount() - start_ms;
                DWORD slice_ms;
                DWORD wait_result;

                if (elapsed_ms >= (DWORD)FC_D3D12_FENCE_TIMEOUT_MS) {
                    goto done;
                }
                slice_ms = (DWORD)FC_D3D12_FENCE_TIMEOUT_MS - elapsed_ms >
                                   (DWORD)FC_D3D12_FENCE_POLL_MS
                               ? (DWORD)FC_D3D12_FENCE_POLL_MS
                               : (DWORD)FC_D3D12_FENCE_TIMEOUT_MS - elapsed_ms;
                wait_result = WaitForSingleObject(event, slice_ms);
                if (wait_result == WAIT_FAILED) {
                    goto done;
                }
                if (wait_result != WAIT_OBJECT_0 && wait_result != WAIT_TIMEOUT) {
                    goto done;
                }
                completed = ID3D12Fence_GetCompletedValue(cache.fence);
            }
        }
        if (completed == UINT64_MAX || fc_d3d12_device_removed(cache.device)) {
            goto done;
        }
    }
    submitted = 0;

    {
        void *mapped = NULL;
        D3D12_RANGE empty_range;

        /* NULL read range again means the whole resource. The CPU
           only reads from this mapping, so the Unmap written range
           is the empty range [0, 0) rather than NULL, which would
           claim the whole resource was written. */
        hr = ID3D12Resource_Map(readback, 0u, NULL, &mapped);
        if (FAILED(hr) || mapped == NULL) {
            goto done;
        }
        for (y = 0u; y < dst->height; y++) {
            (void)memcpy(dst->data + (size_t)y * dst->stride,
                         (const uint8_t *)mapped + (size_t)y * dst_packed_row, dst_packed_row);
        }
        empty_range.Begin = (SIZE_T)0;
        empty_range.End = (SIZE_T)0;
        ID3D12Resource_Unmap(readback, 0u, &empty_range);
    }
    status = FC_OK;

done:
    /* Cached objects (device, queue, fence, root signature,
       pipeline, DLL handles) are process-lifetime and are never
       released here. When a submission is still pending they are
       joined by the per-call objects below: pending GPU work may
       reference the allocator, list, buffers, heap, and event, so
       releasing them would be a use-after-free. That leak is
       bounded to the timed-out call and needs a hung or removed
       device to happen at all. */
    if (!submitted) {
        if (heap != NULL) {
            (void)ID3D12DescriptorHeap_Release(heap);
        }
        if (list != NULL) {
            (void)ID3D12GraphicsCommandList_Release(list);
        }
        if (allocator != NULL) {
            (void)ID3D12CommandAllocator_Release(allocator);
        }
        if (readback != NULL) {
            (void)ID3D12Resource_Release(readback);
        }
        if (dst_buffer != NULL) {
            (void)ID3D12Resource_Release(dst_buffer);
        }
        if (src_buffer != NULL) {
            (void)ID3D12Resource_Release(src_buffer);
        }
        if (upload != NULL) {
            (void)ID3D12Resource_Release(upload);
        }
        if (event != NULL) {
            (void)CloseHandle(event);
        }
    }
    return status;
}

fc_status_t fc_gpu_d3d12_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                                fc_resize_filter_t filter, fc_image_t **out)
{
    fc_status_t status;
    fc_d3d12_params_t params;
    fc_image_t *dst = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

    status = fc_d3d12_validate_rgba_src(src);
    if (status != FC_OK) {
        return status;
    }
    if (filter == FC_RESIZE_LANCZOS) {
        return FC_ERR_UNSUPPORTED; /* no D3D12 kernel: CPU fallback */
    }
    if (filter != FC_RESIZE_NEAREST && filter != FC_RESIZE_BILINEAR &&
        filter != FC_RESIZE_BICUBIC) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_validate_dimensions(width, height);
    if (status != FC_OK) {
        return status;
    }

    memset(&params, 0, sizeof(params));
    params.src_w = src->width;
    params.src_h = src->height;
    params.dst_w = width;
    params.dst_h = height;
    params.mode = filter == FC_RESIZE_NEAREST ? 0u : (filter == FC_RESIZE_BILINEAR ? 1u : 2u);

    if (params.mode != 0u) {
        /* Guard the direct 2D tap loop, as the Metal backend does. */
        double base_radius = params.mode == 2u ? 2.0 : 1.0;
        double scale_x = (double)src->width / (double)width;
        double scale_y = (double)src->height / (double)height;
        double support_x = scale_x > 1.0 ? scale_x : 1.0;
        double support_y = scale_y > 1.0 ? scale_y : 1.0;
        double taps =
            (2.0 * base_radius * support_x + 1.0) * (2.0 * base_radius * support_y + 1.0);

        if (taps > FC_D3D12_MAX_RESIZE_TAPS) {
            return FC_ERR_UNSUPPORTED;
        }
    }

    status = fc_image_create(width, height, FC_PIXFMT_RGBA32, &dst);
    if (status != FC_OK) {
        return status;
    }
    status = fc_d3d12_run_rgba(src, dst, fc_d3d12_resize_source, 0, &params);
    if (status != FC_OK) {
        fc_image_destroy(dst);
        return status;
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_gpu_d3d12_box_blur(const fc_image_t *src, uint32_t radius, fc_image_t **out)
{
    fc_status_t status;
    fc_d3d12_params_t params;
    fc_image_t *dst = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

    status = fc_d3d12_validate_rgba_src(src);
    if (status != FC_OK) {
        return status;
    }
    if (radius > 1024u) {
        return FC_ERR_INVALID_ARG; /* same bound as fc_image_box_blur */
    }
    if (radius == 0u) {
        return fc_image_clone(src, out);
    }
    if (radius > FC_D3D12_MAX_BOX_RADIUS) {
        return FC_ERR_UNSUPPORTED; /* direct kernel too slow: CPU fallback */
    }

    status = fc_image_create(src->width, src->height, FC_PIXFMT_RGBA32, &dst);
    if (status != FC_OK) {
        return status;
    }
    memset(&params, 0, sizeof(params));
    params.src_w = src->width;
    params.src_h = src->height;
    params.dst_w = src->width;
    params.dst_h = src->height;
    params.mode = radius;
    status = fc_d3d12_run_rgba(src, dst, fc_d3d12_box_blur_source, 1, &params);
    if (status != FC_OK) {
        fc_image_destroy(dst);
        return status;
    }
    *out = dst;
    return FC_OK;
}

#else /* !(defined(FC_GPU_ENABLED) && defined(_WIN32)) */

/* Stub TU (all non-Windows hosts and Windows builds without
 * FC_GPU_ENABLED): the symbols exist so the dispatch layer links
 * everywhere, and each entry reports FC_ERR_UNSUPPORTED with *out
 * nulled when possible, which fc_accel treats as CPU fallback. No
 * argument validation happens here; the CPU path validates and
 * reports the plain API codes. */

fc_status_t fc_gpu_d3d12_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                                fc_resize_filter_t filter, fc_image_t **out)
{
    (void)src;
    (void)width;
    (void)height;
    (void)filter;
    if (out != NULL) {
        *out = NULL;
    }
    return FC_ERR_UNSUPPORTED;
}

fc_status_t fc_gpu_d3d12_box_blur(const fc_image_t *src, uint32_t radius, fc_image_t **out)
{
    (void)src;
    (void)radius;
    if (out != NULL) {
        *out = NULL;
    }
    return FC_ERR_UNSUPPORTED;
}

int fc_gpu_d3d12_probe_device(char *name_out, size_t name_cap)
{
    (void)name_out;
    (void)name_cap;
    return 0;
}

#endif /* defined(FC_GPU_ENABLED) && defined(_WIN32) */
