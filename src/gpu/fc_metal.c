/* Metal backend entry points: fc_gpu_metal_resize /
 * fc_gpu_metal_box_blur (declared in fc_accel_internal.h).
 *
 * Structure: the symbols are always defined so callers never need
 * weak symbols or platform ifdefs. The real body exists only under
 * `#if defined(FC_GPU_ENABLED) && defined(__APPLE__)`. Everywhere
 * else -- in particular on this Linux host, with or without
 * FC_GPU_ENABLED -- this translation unit is the stub branch and
 * both entries return FC_ERR_UNSUPPORTED, which fc_accel treats as
 * "fall back to CPU". Being honest about that: the Apple block
 * below is preprocessed out here, has never been compiled against
 * an Apple SDK, and has never run on Apple hardware. It is written
 * against the documented Objective-C runtime selectors and needs a
 * macOS CI job (compile with the project's -Werror settings, then
 * run the tolerance tests) before it can be claimed working.
 *
 * The Apple body deliberately does not import <Metal/Metal.h> (or
 * any objc runtime header). It declares the handful of runtime entry
 * points it uses (sel_registerName, objc_msgSend, objc_getClass)
 * itself and reaches MTLCreateSystemDefaultDevice through
 * dlsym(RTLD_DEFAULT, ...), so the core library gains no link-time
 * dependency on the Metal framework: a binary using this file
 * still loads and runs on hosts where Metal is unavailable, it
 * just falls back to CPU. That mirrors the dlopen discipline of
 * the Vulkan probe in fc_vulkan.c. (Linking the Objective-C
 * runtime itself is a build-system follow-up outside this file;
 * on Apple platforms the consuming app/framework link must pull
 * in libobjc for sel_registerName/objc_msgSend/objc_getClass.)
 *
 * Input contract of the real body: RGBA32 only. Any other pixel
 * format returns FC_ERR_UNSUPPORTED and the caller runs its CPU
 * path, exactly as it would for an Apple host with no Metal
 * device. GRAY8 and friends are not converted implicitly here:
 * their packed-byte layout differs, and keeping the MSL kernels
 * to one packed-uint layout keeps them simple and auditable.
 * Filters other than nearest/bilinear (bicubic, lanczos) also
 * return FC_ERR_UNSUPPORTED for the same fallback reason.
 *
 * The MSL kernels are embedded as string literals and compiled
 * at runtime with newLibraryWithSource:options:error:. That is
 * the slowest possible way to ship Metal (shader compile on
 * first use, every call), kept deliberately for this first
 * bring-up: correctness first, pipeline/device caching and
 * precompiled binary libraries are listed as remaining work in
 * docs/GPU_METAL.md.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "fc_accel_internal.h"

#if defined(FC_GPU_ENABLED) && defined(__APPLE__)

/* ------------------------------------------------------------------ */
/* Minimal Objective-C runtime declarations. No <Metal/Metal.h> and  */
/* no objc headers: these three symbols are all the runtime surface  */
/* this file needs, and declaring them locally is what keeps the    */
/* TU free of SDK headers (and compilable in principle on a macOS   */
/* CI runner that has the runtime but where we still do not want a  */
/* link-time Metal framework dependency).                            */
/* ------------------------------------------------------------------ */

#include <dlfcn.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

#include "framecore/fc_alloc.h"

typedef struct fc_objc_object fc_objc_object_t;
typedef struct fc_objc_selector fc_objc_selector_t;
typedef fc_objc_object_t *fc_objc_id_t;
typedef fc_objc_selector_t *fc_objc_sel_t;

extern fc_objc_id_t objc_msgSend(fc_objc_id_t obj, fc_objc_sel_t sel, ...);
extern fc_objc_sel_t sel_registerName(const char *name);
extern fc_objc_id_t objc_getClass(const char *name);

/* MTLSize, by value, as passed to dispatchThreadgroups:. */
typedef struct {
    size_t width;
    size_t height;
    size_t depth;
} fc_metal_size_t;

static fc_objc_sel_t fc_metal_sel(const char *name)
{
    return sel_registerName(name);
}

/* objc_msgSend as a raw void*, for the typed wrappers below.
 * Calling the variadic objc_msgSend through a cast to a
 * non-variadic function-pointer type is the textbook ObjC-runtime
 * idiom, but GCC rejects it ("function called through a
 * non-compatible type" / -Wcast-function-type under -Werror).
 * Routing the pointer through memcpy -- the same pattern
 * fc_platform_backends.c uses for dlsym results -- keeps the
 * wrappers cast-free and -Werror clean on both GCC and Clang. */
static void *fc_metal_msgsend_raw(void)
{
    typedef fc_objc_id_t (*fc_metal_msgsend_fn)(fc_objc_id_t, fc_objc_sel_t, ...);
    fc_metal_msgsend_fn send = objc_msgSend;
    void *raw = NULL;

    (void)memcpy(&raw, &send, sizeof(raw));
    return raw;
}

/* Send a no-argument selector returning an object. NULL receiver
 * (or a missing selector result) yields NULL, matching the nil
 * messaging behaviour callers expect when a step has failed. */
static fc_objc_id_t fc_metal_send_id0(fc_objc_id_t obj, const char *name)
{
    if (obj == NULL) {
        return NULL;
    }
    return objc_msgSend(obj, fc_metal_sel(name));
}

static void fc_metal_send_void0(fc_objc_id_t obj, const char *name)
{
    if (obj != NULL) {
        (void)objc_msgSend(obj, fc_metal_sel(name));
    }
}

/* Release a +1 (create-rule) object. Autoreleased (+0) temporaries
 * -- NSStrings built here, the command buffer, the compute encoder,
 * NSError objects -- are deliberately NOT released through this:
 * they are reclaimed by draining the NSAutoreleasePool created in
 * fc_metal_run_rgba(). Releasing only the retained objects and
 * draining the pool is what makes every exit path leak-free. */
static void fc_metal_release(fc_objc_id_t obj)
{
    if (obj != NULL) {
        (void)objc_msgSend(obj, fc_metal_sel("release"));
    }
}

/* Autorelease pool bracketing one Metal run, so +0 objects created
 * by selectors above (commandBuffer, computeCommandEncoder,
 * stringWithUTF8String:, error out-params) are reclaimed even
 * though this is plain C with no ARC. Returns NULL if the class
 * is somehow unavailable; the run then still works, merely
 * leaning on any pool the host app provides. */
static fc_objc_id_t fc_metal_pool_begin(void)
{
    fc_objc_id_t cls = objc_getClass("NSAutoreleasePool");
    fc_objc_id_t raw = NULL;

    if (cls == NULL) {
        return NULL;
    }
    raw = fc_metal_send_id0(cls, "alloc");
    if (raw == NULL) {
        return NULL;
    }
    return fc_metal_send_id0(raw, "init");
}

/* +0 NSString from a UTF-8 C string (autoreleased; pool-drained). */
static fc_objc_id_t fc_metal_nsstring(const char *utf8)
{
    fc_objc_id_t cls = objc_getClass("NSString");

    typedef fc_objc_id_t (*fc_send_str_fn)(fc_objc_id_t, fc_objc_sel_t, const char *);
    fc_send_str_fn send = NULL;
    void *raw = NULL;

    if (cls == NULL || utf8 == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(cls, fc_metal_sel("stringWithUTF8String:"), utf8);
}

/* MTLCreateSystemDefaultDevice, resolved at runtime so nothing
 * links against the Metal framework at build time. Returns NULL
 * when the symbol (hence a Metal-capable system) is absent. */
typedef fc_objc_id_t (*fc_metal_create_device_fn)(void);

static fc_objc_id_t fc_metal_create_system_device(void)
{
    fc_metal_create_device_fn create_fn = NULL;
    void *raw = dlsym(RTLD_DEFAULT, "MTLCreateSystemDefaultDevice");

    if (raw == NULL) {
        return NULL;
    }
    /* memcpy avoids the pedantic object-to-function pointer cast,
     * same pattern as fc_platform_backends.c. */
    (void)memcpy(&create_fn, &raw, sizeof(create_fn));
    if (create_fn == NULL) {
        return NULL;
    }
    return create_fn();
}

static fc_objc_id_t fc_metal_new_library(fc_objc_id_t device, const char *source,
                                         fc_objc_id_t *error_out)
{
    fc_objc_id_t source_str = fc_metal_nsstring(source);

    typedef fc_objc_id_t (*fc_send_library_fn)(fc_objc_id_t, fc_objc_sel_t, fc_objc_id_t,
                                               fc_objc_id_t, fc_objc_id_t *);
    fc_send_library_fn send = NULL;
    void *raw = NULL;

    if (device == NULL || source_str == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newLibraryWithSource:options:error:"), source_str,
                NULL, error_out);
}

static fc_objc_id_t fc_metal_new_function(fc_objc_id_t library, const char *name)
{
    fc_objc_id_t name_str = fc_metal_nsstring(name);

    typedef fc_objc_id_t (*fc_send_function_fn)(fc_objc_id_t, fc_objc_sel_t, fc_objc_id_t);
    fc_send_function_fn send = NULL;
    void *raw = NULL;

    if (library == NULL || name_str == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(library, fc_metal_sel("newFunctionWithName:"), name_str);
}

static fc_objc_id_t fc_metal_new_pipeline(fc_objc_id_t device, fc_objc_id_t function,
                                          fc_objc_id_t *error_out)
{
    typedef fc_objc_id_t (*fc_send_pipeline_fn)(fc_objc_id_t, fc_objc_sel_t, fc_objc_id_t,
                                                fc_objc_id_t *);
    fc_send_pipeline_fn send = NULL;
    void *raw = NULL;

    if (device == NULL || function == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newComputePipelineStateWithFunction:error:"),
                function, error_out);
}

/* Buffer copying `length` bytes from `bytes` (options 0 ==
 * MTLResourceCPUCacheModeDefaultCache). */
static fc_objc_id_t fc_metal_new_buffer_with_bytes(fc_objc_id_t device, const void *bytes,
                                                   size_t length)
{
    typedef fc_objc_id_t (*fc_send_buffer_bytes_fn)(fc_objc_id_t, fc_objc_sel_t,
                                                    const void *, size_t, size_t);
    fc_send_buffer_bytes_fn send = NULL;
    void *raw = NULL;

    if (device == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newBufferWithBytes:length:options:"), bytes, length,
                (size_t)0);
}

/* Uninitialised buffer of `length` bytes (output readback). */
static fc_objc_id_t fc_metal_new_buffer_with_length(fc_objc_id_t device, size_t length)
{
    typedef fc_objc_id_t (*fc_send_buffer_length_fn)(fc_objc_id_t, fc_objc_sel_t, size_t,
                                                     size_t);
    fc_send_buffer_length_fn send = NULL;
    void *raw = NULL;

    if (device == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newBufferWithLength:options:"), length, (size_t)0);
}

static void *fc_metal_buffer_contents(fc_objc_id_t buffer)
{
    if (buffer == NULL) {
        return NULL;
    }
    return (void *)fc_metal_send_id0(buffer, "contents");
}

static void fc_metal_encoder_set_pipeline(fc_objc_id_t encoder, fc_objc_id_t pipeline)
{
    typedef void (*fc_send_set_pipeline_fn)(fc_objc_id_t, fc_objc_sel_t, fc_objc_id_t);
    fc_send_set_pipeline_fn send = NULL;
    void *raw = NULL;

    if (encoder == NULL || pipeline == NULL) {
        return;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send != NULL) {
        send(encoder, fc_metal_sel("setComputePipelineState:"), pipeline);
    }
}

static void fc_metal_encoder_set_buffer(fc_objc_id_t encoder, fc_objc_id_t buffer,
                                        size_t index)
{
    typedef void (*fc_send_set_buffer_fn)(fc_objc_id_t, fc_objc_sel_t, fc_objc_id_t,
                                          size_t, size_t);
    fc_send_set_buffer_fn send = NULL;
    void *raw = NULL;

    if (encoder == NULL || buffer == NULL) {
        return;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send != NULL) {
        send(encoder, fc_metal_sel("setBuffer:offset:atIndex:"), buffer, (size_t)0, index);
    }
}

static void fc_metal_encoder_set_bytes(fc_objc_id_t encoder, const void *bytes,
                                       size_t length, size_t index)
{
    typedef void (*fc_send_set_bytes_fn)(fc_objc_id_t, fc_objc_sel_t, const void *, size_t,
                                         size_t);
    fc_send_set_bytes_fn send = NULL;
    void *raw = NULL;

    if (encoder == NULL || bytes == NULL) {
        return;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send != NULL) {
        send(encoder, fc_metal_sel("setBytes:length:atIndex:"), bytes, length, index);
    }
}

static void fc_metal_encoder_dispatch(fc_objc_id_t encoder, fc_metal_size_t grid,
                                      fc_metal_size_t group)
{
    /* MTLSize is passed by value, three word-sized fields: the
     * standard small-struct register passing of the arm64 ABI,
     * which objc_msgSend forwarding preserves. */
    typedef void (*fc_send_dispatch_fn)(fc_objc_id_t, fc_objc_sel_t, fc_metal_size_t,
                                        fc_metal_size_t);
    fc_send_dispatch_fn send = NULL;
    void *raw = NULL;

    if (encoder == NULL) {
        return;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return;
    }
    (void)memcpy(&send, &raw, sizeof(send));
    if (send != NULL) {
        send(encoder, fc_metal_sel("dispatchThreadgroups:threadsPerThreadgroup:"), grid,
             group);
    }
}

/* ------------------------------------------------------------------ */
/* Embedded Metal Shading Language kernels.                           */
/*                                                                    */
/* Pixels travel as packed uint32 with the little-endian RGBA byte   */
/* order of fc_pixel_t (r in bits 0..7, g 8..15, b 16..23, a         */
/* 24..31); every Apple GPU target this can run on is little-endian. */
/* Buffer layout for both kernels: 0 = input (device const uint*),   */
/* 1 = output (device uint*), 2 = params struct (constant).          */
/*                                                                    */
/* Resize math mirrors the CPU reference (src/simd/fc_k_resize.h):   */
/* centre = (dst + 0.5) * (src_len / dst_len) - 0.5 per axis,        */
/* nearest = clamp(floor(centre + 0.5)), bilinear = the CPU's        */
/* support-widened triangle: support = max(scale, 1), taps over     */
/* [ceil(centre - support), floor(centre + support)] with weight    */
/* 1 - |tap - centre| / support, edge indices clamped (replicated), */
/* weights renormalised by their sum -- per axis in the CPU, here   */
/* as the equivalent separable 2D product wx*wy. Neighbouring       */
/* outputs therefore agree with the CPU path to float rounding.     */
/* ------------------------------------------------------------------ */

static const char fc_metal_resize_source[] =
    "struct ResizeParams { uint src_w; uint src_h; uint dst_w; uint dst_h; uint mode; };\n"
    "static inline float4 fc_unpack_px(uint p) {\n"
    "    return float4(float(p & 0xffu), float((p >> 8u) & 0xffu),\n"
    "                  float((p >> 16u) & 0xffu), float((p >> 24u) & 0xffu));\n"
    "}\n"
    "static inline uint fc_pack_px(float4 c) {\n"
    "    uint r = uint(clamp(c.r + 0.5f, 0.0f, 255.0f));\n"
    "    uint g = uint(clamp(c.g + 0.5f, 0.0f, 255.0f));\n"
    "    uint b = uint(clamp(c.b + 0.5f, 0.0f, 255.0f));\n"
    "    uint a = uint(clamp(c.a + 0.5f, 0.0f, 255.0f));\n"
    "    return r | (g << 8u) | (b << 16u) | (a << 24u);\n"
    "}\n"
    "kernel void fc_resize_bilinear(uint2 gid [[thread_position_in_grid]],\n"
    "                               device const uint *in [[buffer(0)]],\n"
    "                               device uint *out [[buffer(1)]],\n"
    "                               constant ResizeParams &p [[buffer(2)]]) {\n"
    "    if (gid.x >= p.dst_w || gid.y >= p.dst_h) { return; }\n"
    "    float scale_x = float(p.src_w) / float(p.dst_w);\n"
    "    float scale_y = float(p.src_h) / float(p.dst_h);\n"
    "    float cx = (float(gid.x) + 0.5f) * scale_x - 0.5f;\n"
    "    float cy = (float(gid.y) + 0.5f) * scale_y - 0.5f;\n"
    "    if (p.mode == 0u) {\n"
    "        int sx = clamp(int(floor(cx + 0.5f)), 0, int(p.src_w) - 1);\n"
    "        int sy = clamp(int(floor(cy + 0.5f)), 0, int(p.src_h) - 1);\n"
    "        out[gid.y * p.dst_w + gid.x] = in[uint(sy) * p.src_w + uint(sx)];\n"
    "        return;\n"
    "    }\n"
    "    float support_x = max(scale_x, 1.0f);\n"
    "    float support_y = max(scale_y, 1.0f);\n"
    "    int x_first = int(ceil(cx - support_x));\n"
    "    int x_last = int(floor(cx + support_x));\n"
    "    int y_first = int(ceil(cy - support_y));\n"
    "    int y_last = int(floor(cy + support_y));\n"
    "    float4 acc = float4(0.0f);\n"
    "    float wsum = 0.0f;\n"
    "    for (int sy = y_first; sy <= y_last; sy++) {\n"
    "        float wy = 1.0f - fabs((float(sy) - cy) / support_y);\n"
    "        if (wy <= 0.0f) { continue; }\n"
    "        int yy = clamp(sy, 0, int(p.src_h) - 1);\n"
    "        for (int sx = x_first; sx <= x_last; sx++) {\n"
    "            float wx = 1.0f - fabs((float(sx) - cx) / support_x);\n"
    "            if (wx <= 0.0f) { continue; }\n"
    "            int xx = clamp(sx, 0, int(p.src_w) - 1);\n"
    "            float w = wx * wy;\n"
    "            acc += fc_unpack_px(in[uint(yy) * p.src_w + uint(xx)]) * w;\n"
    "            wsum += w;\n"
    "        }\n"
    "    }\n"
    "    if (wsum <= 0.0f) {\n"
    "        int sx = clamp(int(floor(cx + 0.5f)), 0, int(p.src_w) - 1);\n"
    "        int sy = clamp(int(floor(cy + 0.5f)), 0, int(p.src_h) - 1);\n"
    "        out[gid.y * p.dst_w + gid.x] = in[uint(sy) * p.src_w + uint(sx)];\n"
    "        return;\n"
    "    }\n"
    "    out[gid.y * p.dst_w + gid.x] = fc_pack_px(acc / wsum);\n"
    "}\n";

/* Box blur: direct (2r+1)^2 neighbourhood sum per output pixel,
 * edge coordinates clamped (replication), single final rounding
 * (sum + count/2) / count -- the same rounding rule as the CPU
 * scalar kernel's box_round(). The CPU implementation is
 * separable (horizontal pass rounded to bytes, then vertical),
 * so this direct form can differ by 1 LSB per channel from it;
 * that sits inside the +-2 tolerance fc_accel.h contracts for
 * accelerated box blur. The host side refuses radius > 128
 * (direct cost grows as (2r+1)^2 per pixel while the CPU prefix
 * sums stay O(1) per pixel); a two-pass Metal kernel that lifts
 * the cap is listed as remaining work in docs/GPU_METAL.md. */
static const char fc_metal_box_blur_source[] =
    "struct BlurParams { uint width; uint height; uint radius; };\n"
    "kernel void fc_box_blur(uint2 gid [[thread_position_in_grid]],\n"
    "                        device const uint *in [[buffer(0)]],\n"
    "                        device uint *out [[buffer(1)]],\n"
    "                        constant BlurParams &p [[buffer(2)]]) {\n"
    "    if (gid.x >= p.width || gid.y >= p.height) { return; }\n"
    "    int rad = int(p.radius);\n"
    "    uint rsum = 0u;\n"
    "    uint gsum = 0u;\n"
    "    uint bsum = 0u;\n"
    "    uint asum = 0u;\n"
    "    for (int dy = -rad; dy <= rad; dy++) {\n"
    "        int yy = clamp(int(gid.y) + dy, 0, int(p.height) - 1);\n"
    "        for (int dx = -rad; dx <= rad; dx++) {\n"
    "            int xx = clamp(int(gid.x) + dx, 0, int(p.width) - 1);\n"
    "            uint px = in[uint(yy) * p.width + uint(xx)];\n"
    "            rsum += px & 0xffu;\n"
    "            gsum += (px >> 8u) & 0xffu;\n"
    "            bsum += (px >> 16u) & 0xffu;\n"
    "            asum += (px >> 24u) & 0xffu;\n"
    "        }\n"
    "    }\n"
    "    uint count = (2u * p.radius + 1u) * (2u * p.radius + 1u);\n"
    "    uint half = count / 2u;\n"
    "    uint r = (rsum + half) / count;\n"
    "    uint g = (gsum + half) / count;\n"
    "    uint b = (bsum + half) / count;\n"
    "    uint a = (asum + half) / count;\n"
    "    out[gid.y * p.width + gid.x] = r | (g << 8u) | (b << 16u) | (a << 24u);\n"
    "}\n";

/* must match struct ResizeParams in the MSL above */
typedef struct {
    uint32_t src_w;
    uint32_t src_h;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t mode; /* 0 = nearest, 1 = bilinear */
} fc_metal_resize_params_t;

/* must match struct BlurParams in the MSL above */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t radius;
} fc_metal_box_blur_params_t;

/* Largest bilinear tap product (taps_x * taps_y) the direct 2D
 * kernel will run. Extreme downscales (e.g. 16384 -> 1) would
 * need tens of thousands of taps per pixel in this form, where
 * the CPU's separable passes stay linear; those sizes fall back
 * to CPU via FC_ERR_UNSUPPORTED from the host check below. */
#define FC_METAL_MAX_RESIZE_TAPS 4096.0

#define FC_METAL_THREADGROUP 8u
/* Same direct-cost reasoning as the (2r+1)^2 blur loop: beyond
 * this radius the CPU separable prefix-sum kernel is the better
 * implementation, so the caller falls back to it. */
#define FC_METAL_MAX_BOX_RADIUS 128u

/* RGBA32-only input gate shared by both entries. Anything else
 * (GRAY8, RGB24, ...) is FC_ERR_UNSUPPORTED -- "no kernel for
 * this input on this backend", never an error to the caller --
 * while structurally invalid images are FC_ERR_INVALID_ARG,
 * matching the plain CPU APIs. */
static fc_status_t fc_metal_validate_rgba_src(const fc_image_t *src)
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

/* One full Metal run: device -> queue -> library -> function ->
 * pipeline -> buffers -> encode -> commit -> wait -> readback
 * into dst (already created at the output dimensions/format).
 *
 * Every failure to obtain a device, queue, library, pipeline or
 * buffer maps to FC_ERR_UNSUPPORTED (or FC_ERR_OOM for the
 * staging allocation) so the dispatch layer falls back to CPU
 * instead of failing the operation. All retained (+1) objects
 * are released and the autorelease pool drained on every path;
 * see fc_metal_release(). dst is only written on FC_OK. */
static fc_status_t fc_metal_run_rgba(const fc_image_t *src, fc_image_t *dst,
                                     const char *msl_source, const char *kernel_name,
                                     const void *params, size_t params_len)
{
    fc_status_t status = FC_ERR_UNSUPPORTED;
    fc_objc_id_t pool = NULL;
    fc_objc_id_t device = NULL;
    fc_objc_id_t queue = NULL;
    fc_objc_id_t library = NULL;
    fc_objc_id_t function = NULL;
    fc_objc_id_t pipeline = NULL;
    fc_objc_id_t in_buffer = NULL;
    fc_objc_id_t out_buffer = NULL;
    fc_objc_id_t command_buffer = NULL; /* +0, pool-drained */
    fc_objc_id_t encoder = NULL;        /* +0, pool-drained */
    fc_objc_id_t error = NULL;          /* +0, pool-drained */
    uint8_t *staging = NULL;
    uint64_t src_pixels = 0u;
    uint64_t dst_pixels = 0u;
    size_t packed_row = 0u;
    size_t src_bytes = 0u;
    size_t dst_bytes = 0u;
    uint32_t y = 0u;

    if (src == NULL || dst == NULL || msl_source == NULL || kernel_name == NULL ||
        params == NULL || params_len == 0u) {
        return FC_ERR_INVALID_ARG;
    }

    src_pixels = (uint64_t)src->width * (uint64_t)src->height;
    dst_pixels = (uint64_t)dst->width * (uint64_t)dst->height;
    if (src_pixels > (uint64_t)SIZE_MAX / 4u || dst_pixels > (uint64_t)SIZE_MAX / 4u) {
        return FC_ERR_OVERFLOW;
    }
    packed_row = (size_t)src->width * 4u;
    src_bytes = (size_t)src_pixels * 4u;
    dst_bytes = (size_t)dst_pixels * 4u;
    if ((uint64_t)dst->stride < (uint64_t)dst->width * 4u) {
        return FC_ERR_INVALID_ARG;
    }

    /* Metal buffers are tightly packed; stage a packed copy when
     * the source rows carry stride padding. */
    if (src->stride != packed_row) {
        staging = (uint8_t *)fc_mem_alloc(NULL, src_bytes);
        if (staging == NULL) {
            return FC_ERR_OOM;
        }
        for (y = 0u; y < src->height; y++) {
            (void)memcpy(staging + (size_t)y * packed_row,
                         src->data + (size_t)y * src->stride, packed_row);
        }
    }

    pool = fc_metal_pool_begin();
    device = fc_metal_create_system_device();
    if (device == NULL) {
        goto done; /* no Metal on this host: UNSUPPORTED above */
    }
    queue = fc_metal_send_id0(device, "newCommandQueue");
    if (queue == NULL) {
        goto done;
    }
    library = fc_metal_new_library(device, msl_source, &error);
    if (library == NULL) {
        goto done; /* MSL compile failed (error is pool-drained) */
    }
    function = fc_metal_new_function(library, kernel_name);
    if (function == NULL) {
        goto done;
    }
    pipeline = fc_metal_new_pipeline(device, function, &error);
    if (pipeline == NULL) {
        goto done;
    }
    in_buffer = fc_metal_new_buffer_with_bytes(device, staging != NULL ? (const void *)staging
                                                                     : (const void *)src->data,
                                               src_bytes);
    if (in_buffer == NULL) {
        goto done;
    }
    out_buffer = fc_metal_new_buffer_with_length(device, dst_bytes);
    if (out_buffer == NULL) {
        goto done;
    }

    command_buffer = fc_metal_send_id0(queue, "commandBuffer");
    if (command_buffer == NULL) {
        goto done;
    }
    encoder = fc_metal_send_id0(command_buffer, "computeCommandEncoder");
    if (encoder == NULL) {
        goto done;
    }

    {
        fc_metal_size_t group;
        fc_metal_size_t grid;

        group.width = FC_METAL_THREADGROUP;
        group.height = FC_METAL_THREADGROUP;
        group.depth = 1u;
        grid.width = (size_t)((dst->width + FC_METAL_THREADGROUP - 1u) / FC_METAL_THREADGROUP);
        grid.height =
            (size_t)((dst->height + FC_METAL_THREADGROUP - 1u) / FC_METAL_THREADGROUP);
        grid.depth = 1u;

        fc_metal_encoder_set_pipeline(encoder, pipeline);
        fc_metal_encoder_set_buffer(encoder, in_buffer, 0u);
        fc_metal_encoder_set_buffer(encoder, out_buffer, 1u);
        fc_metal_encoder_set_bytes(encoder, params, params_len, 2u);
        fc_metal_encoder_dispatch(encoder, grid, group);
    }
    fc_metal_send_void0(encoder, "endEncoding");
    fc_metal_send_void0(command_buffer, "commit");
    fc_metal_send_void0(command_buffer, "waitUntilCompleted");
    if (fc_metal_send_id0(command_buffer, "error") != NULL) {
        goto done; /* GPU-side failure: fall back via UNSUPPORTED */
    }

    {
        void *contents = fc_metal_buffer_contents(out_buffer);
        size_t dst_packed_row = (size_t)dst->width * 4u;

        if (contents == NULL) {
            goto done;
        }
        for (y = 0u; y < dst->height; y++) {
            (void)memcpy(dst->data + (size_t)y * dst->stride,
                         (const uint8_t *)contents + (size_t)y * dst_packed_row,
                         dst_packed_row);
        }
    }
    status = FC_OK;

done:
    /* Release every retained (+1) object, then drain the pool to
     * reclaim the autoreleased temporaries (command buffer,
     * encoder, NSStrings, NSError). Order matters only in that
     * the drain must come last. Leak-free on all paths above. */
    fc_metal_release(out_buffer);
    fc_metal_release(in_buffer);
    fc_metal_release(pipeline);
    fc_metal_release(function);
    fc_metal_release(library);
    fc_metal_release(queue);
    fc_metal_release(device);
    fc_metal_send_void0(pool, "drain");
    fc_mem_free(NULL, staging);
    return status;
}

fc_status_t fc_gpu_metal_resize(const fc_image_t *src, uint32_t width, uint32_t height,
                                fc_resize_filter_t filter, fc_image_t **out)
{
    fc_status_t status;
    fc_metal_resize_params_t params;
    fc_image_t *dst = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

    status = fc_metal_validate_rgba_src(src);
    if (status != FC_OK) {
        return status;
    }
    if (filter == FC_RESIZE_BICUBIC || filter == FC_RESIZE_LANCZOS) {
        return FC_ERR_UNSUPPORTED; /* no Metal kernel: CPU fallback */
    }
    if (filter != FC_RESIZE_NEAREST && filter != FC_RESIZE_BILINEAR) {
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
    params.mode = filter == FC_RESIZE_NEAREST ? 0u : 1u;

    if (params.mode == 1u) {
        /* Guard the direct 2D tap loop (see FC_METAL_MAX_RESIZE_TAPS). */
        double scale_x = (double)src->width / (double)width;
        double scale_y = (double)src->height / (double)height;
        double support_x = scale_x > 1.0 ? scale_x : 1.0;
        double support_y = scale_y > 1.0 ? scale_y : 1.0;
        double taps = (2.0 * support_x + 1.0) * (2.0 * support_y + 1.0);

        if (taps > FC_METAL_MAX_RESIZE_TAPS) {
            return FC_ERR_UNSUPPORTED;
        }
    }

    status = fc_image_create(width, height, FC_PIXFMT_RGBA32, &dst);
    if (status != FC_OK) {
        return status;
    }
    status = fc_metal_run_rgba(src, dst, fc_metal_resize_source, "fc_resize_bilinear",
                               &params, sizeof(params));
    if (status != FC_OK) {
        fc_image_destroy(dst);
        return status;
    }
    *out = dst;
    return FC_OK;
}

fc_status_t fc_gpu_metal_box_blur(const fc_image_t *src, uint32_t radius,
                                  fc_image_t **out)
{
    fc_status_t status;
    fc_metal_box_blur_params_t params;
    fc_image_t *dst = NULL;

    if (out == NULL) {
        return FC_ERR_INVALID_ARG;
    }
    *out = NULL;

    status = fc_metal_validate_rgba_src(src);
    if (status != FC_OK) {
        return status;
    }
    if (radius > 1024u) {
        return FC_ERR_INVALID_ARG; /* same bound as fc_image_box_blur */
    }
    if (radius == 0u) {
        return fc_image_clone(src, out);
    }
    if (radius > FC_METAL_MAX_BOX_RADIUS) {
        return FC_ERR_UNSUPPORTED; /* direct kernel too slow: CPU fallback */
    }

    status = fc_image_create(src->width, src->height, FC_PIXFMT_RGBA32, &dst);
    if (status != FC_OK) {
        return status;
    }
    memset(&params, 0, sizeof(params));
    params.width = src->width;
    params.height = src->height;
    params.radius = radius;
    status = fc_metal_run_rgba(src, dst, fc_metal_box_blur_source, "fc_box_blur", &params,
                               sizeof(params));
    if (status != FC_OK) {
        fc_image_destroy(dst);
        return status;
    }
    *out = dst;
    return FC_OK;
}

#else /* !(defined(FC_GPU_ENABLED) && defined(__APPLE__)) */

/* Stub TU (all non-Apple hosts, including this Linux build host,
 * and Apple builds without FC_GPU_ENABLED): the symbols exist so
 * the dispatch layer links everywhere, and each entry reports
 * FC_ERR_UNSUPPORTED -- "no kernel here", which the caller treats
 * as CPU fallback, never as an error. No Metal code is compiled
 * in this configuration, and nothing about the Apple branch can
 * be validated from a stub build. */

fc_status_t fc_gpu_metal_resize(const fc_image_t *src, uint32_t width, uint32_t height,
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

fc_status_t fc_gpu_metal_box_blur(const fc_image_t *src, uint32_t radius,
                                  fc_image_t **out)
{
    (void)src;
    (void)radius;
    if (out != NULL) {
        *out = NULL;
    }
    return FC_ERR_UNSUPPORTED;
}

#endif /* defined(FC_GPU_ENABLED) && defined(__APPLE__) */
