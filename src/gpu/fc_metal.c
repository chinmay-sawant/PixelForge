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
 * dlsym(RTLD_DEFAULT, ...), falling back to dlopen of Metal.framework
 * when the host process has not already loaded it, so the core
 * library gains no link-time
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
 * Nearest, bilinear and Catmull-Rom bicubic (wave 6) run through
 * the MSL kernels below. Lanczos has no MSL kernel; wave 11 wires
 * it -- and only it -- through MPSImageLanczosScale behind the MPS
 * probe (fc_metal_run_mps_lanczos()), every failure falling back
 * to CPU via FC_ERR_UNSUPPORTED.
 *
 * The MSL kernels are embedded as string literals and compiled
 * at runtime with newLibraryWithSource:options:error:, but only
 * once: the device, library, function and compute pipeline are
 * cached for the process lifetime behind pthread_once (wave 6,
 * see fc_metal_cached_pipeline_for()). Wave 9 adds the precompiled
 * path ahead of the runtime compile: cache creation first asks the
 * device for newDefaultLibrary and uses it when it actually holds
 * the kernel, and only then falls back to compiling the embedded
 * source. No build step here produces a .metallib yet, so on hosts
 * whose bundle has no default library that first step simply
 * misses and the embedded source is compiled as before. Wave 10
 * refines that chain: when newDefaultLibrary returns nil, cache
 * creation probes the main bundle's library
 * (newDefaultLibraryWithBundle:error:, then a responds-guarded
 * NSBundle defaultLibrary) before compiling the source, and
 * fc_metal_mps_probe() loadability-checks the MetalPerformanceShaders
 * classes (wave 10 skeleton). Wave 11 wires the Lanczos encode path
 * behind a targeted Lanczos-only probe; the wave 10 probe remains
 * the pipeline-failure diagnostic in fc_metal_run_rgba().
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "framecore/fc_error.h"
#include "framecore/fc_image.h"
#include "framecore/fc_transform.h"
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
#include <pthread.h>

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

/* MTLSize, by value, as passed to dispatchThreadgroups:. MTLSize is
 * three NSUInteger fields (width, height, depth, in that order);
 * NSUInteger is unsigned long, 8 bytes on every LP64 Apple target
 * (arm64 macOS/iOS, x86_64 macOS), and size_t matches it there, so
 * this layout is field-for-field the ABI layout. The asserts pin
 * the sizes/offsets so a target where that stops holding fails to
 * compile instead of silently dispatching a malformed grid. */
typedef struct {
    size_t width;
    size_t height;
    size_t depth;
} fc_metal_size_t;

_Static_assert(sizeof(fc_metal_size_t) == 3u * sizeof(size_t),
               "MTLSize must be three word-sized fields");
_Static_assert(offsetof(fc_metal_size_t, width) == 0u, "MTLSize.width must be first");
_Static_assert(offsetof(fc_metal_size_t, height) == sizeof(size_t),
               "MTLSize.height must follow width with no padding");
_Static_assert(offsetof(fc_metal_size_t, depth) == 2u * sizeof(size_t),
               "MTLSize.depth must follow height with no padding");
#if defined(__LP64__)
_Static_assert(sizeof(size_t) == 8u, "MTLSize fields are 8-byte NSUInteger on LP64");
#endif

/* Buffer creation options (MTLResourceOptions). The bare storage
 * enum is MTLStorageModeShared = 0, Managed = 1, Private = 2,
 * Memoryless = 3, but buffer options pack the storage mode into
 * bits 4 and up: MTLResourceStorageModeShared = 0 << 4 = 0,
 * Managed = 1 << 4 = 16, Private = 2 << 4 = 32 (so passing a bare
 * MTLStorageMode value as options would land in the CPU-cache-mode
 * field, not the storage field). 0 here also selects the default
 * CPU cache mode. Shared is the right mode for both buffers:
 * newBufferWithBytes copies in on the CPU side, and the output
 * buffer is read back through contents after waitUntilCompleted,
 * with no explicit synchronise step; it is also the mode Apple
 * Silicon requires in practice (Managed has no effect there).
 * The Managed/Private resource-option values are recorded here
 * only so the shift above cannot be misread as the bare enum. */
enum {
    FC_METAL_STORAGE_MODE_SHARED = 0,
    FC_METAL_STORAGE_MODE_MANAGED = 1,
    FC_METAL_STORAGE_MODE_PRIVATE = 2,
    FC_METAL_RESOURCE_OPTIONS_SHARED = FC_METAL_STORAGE_MODE_SHARED << 4,
    FC_METAL_RESOURCE_OPTIONS_MANAGED = FC_METAL_STORAGE_MODE_MANAGED << 4,
    FC_METAL_RESOURCE_OPTIONS_PRIVATE = FC_METAL_STORAGE_MODE_PRIVATE << 4,
};

_Static_assert(FC_METAL_RESOURCE_OPTIONS_SHARED == 0,
               "MTLResourceStorageModeShared is (0 << 4) == 0");
_Static_assert(FC_METAL_RESOURCE_OPTIONS_MANAGED == 16,
               "MTLResourceStorageModeManaged is (1 << 4) == 16");
_Static_assert(FC_METAL_RESOURCE_OPTIONS_PRIVATE == 32,
               "MTLResourceStorageModePrivate is (2 << 4) == 32");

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

    (void)memcpy((void *)&raw, (const void *)&send, sizeof(raw));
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

/* One-SEL-argument predicate send (respondsToSelector: and kin),
 * returning the BOOL result as its low byte. Deliberately the
 * direct variadic objc_msgSend rather than a typed function
 * pointer routed through memcpy (see fc_metal_msgsend_raw): the
 * argument is a pointer-sized SEL and the result byte sits in the
 * low byte of the return register, so the variadic call is
 * ABI-exact here and adds no bounded-copy site. Wave 10 uses this
 * to guard every selector that is not present on older/newer OS
 * versions: sending an unimplemented selector raises instead of
 * returning nil, so a probed selector is the only safe way to
 * attempt a deprecated or version-gated API. */
static unsigned char fc_metal_send_bool_sel(fc_objc_id_t obj, const char *name,
                                            const char *arg_name)
{
    if (obj == NULL || name == NULL || arg_name == NULL) {
        return (unsigned char)0;
    }
    return (unsigned char)(uintptr_t)objc_msgSend(obj, fc_metal_sel(name),
                                                  fc_metal_sel(arg_name));
}

static unsigned char fc_metal_responds(fc_objc_id_t obj, const char *name)
{
    return fc_metal_send_bool_sel(obj, "respondsToSelector:", name);
}

static unsigned char fc_metal_instances_respond(fc_objc_id_t cls, const char *name)
{
    return fc_metal_send_bool_sel(cls, "instancesRespondToSelector:", name);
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

/* +1 retain, normalising a +0 getter result (wave 10's probed
 * NSBundle defaultLibrary) into the +1 ownership every library
 * local in the cache carries. Nil-safe via fc_metal_send_id0. */
static fc_objc_id_t fc_metal_retain(fc_objc_id_t obj)
{
    return fc_metal_send_id0(obj, "retain");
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
    fc_objc_id_t pool = NULL;

    if (cls == NULL) {
        return NULL;
    }
    raw = fc_metal_send_id0(cls, "alloc");
    if (raw == NULL) {
        return NULL;
    }
    pool = fc_metal_send_id0(raw, "init");
    if (pool == NULL) {
        /* init failed: the +1 alloc must not leak just because the
         * pool it was meant to become could not be created. */
        fc_metal_release(raw);
        return NULL;
    }
    if (pool != raw) {
        fc_metal_release(raw); /* init conventionally returns self */
    }
    return pool;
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(cls, fc_metal_sel("stringWithUTF8String:"), utf8);
}

/* MTLCreateSystemDefaultDevice, resolved at runtime so nothing
 * links against the Metal framework at build time. The function is
 * annotated NS_RETURNS_RETAINED, so its result is a +1 object the
 * cache may keep for the process lifetime. RTLD_DEFAULT only finds
 * the symbol when the host process has already loaded Metal (many
 * apps have, via AppKit/UIKit or an explicit link; a plain C tool
 * that linked only libobjc has not, and would otherwise always
 * fall back). So when the global lookup misses, load the system
 * Metal framework image explicitly and look there. The dlopen
 * handle is deliberately never dlclosed: the cached device's code
 * lives in that image for the life of the process anyway, and
 * closing it under a live device would be worse. Returns NULL
 * when no device factory is reachable (hence no usable Metal). */
typedef fc_objc_id_t (*fc_metal_create_device_fn)(void);

static fc_objc_id_t fc_metal_create_system_device(void)
{
    fc_metal_create_device_fn create_fn = NULL;
    void *raw = dlsym(RTLD_DEFAULT, "MTLCreateSystemDefaultDevice");
    void *handle = NULL;

    if (raw == NULL) {
        handle = dlopen("/System/Library/Frameworks/Metal.framework/Metal",
                        RTLD_NOW | RTLD_GLOBAL);
        if (handle != NULL) {
            raw = dlsym(handle, "MTLCreateSystemDefaultDevice");
        }
    }
    if (raw == NULL) {
        return NULL;
    }
    /* memcpy avoids the pedantic object-to-function pointer cast,
     * same pattern as fc_platform_backends.c. */
    (void)memcpy((void *)&create_fn, (const void *)&raw, sizeof(create_fn));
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

    if (error_out != NULL) {
        *error_out = NULL;
    }
    if (device == NULL || source_str == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newLibraryWithSource:options:error:"), source_str,
                NULL, error_out);
}

/* The bundle's precompiled default library (+1, new* create rule in
 * fc_metal_send_id0 terms: a nil device yields nil, and a device
 * with no default.metallib yields nil). Wave 9 cache creation tries
 * this first so a host app/framework that ships a .metallib skips
 * the runtime MSL compile; the caller must still confirm the
 * library holds the kernel (fc_metal_new_function) before using it,
 * because an unrelated default library is the common case, and
 * must release it when it does not. The selector takes no error
 * out-param, so a miss here is silent by design and the embedded
 * source compile below remains the path whose error gets recorded
 * in fc_metal_last_error. Wave 10 guards the send with
 * respondsToSelector:: newDefaultLibrary is deprecated in favour
 * of newDefaultLibraryWithBundle:error:, and if a future OS
 * removes it, an unguarded send would raise rather than miss.
 * Guarded, a device that no longer answers simply yields nil here
 * and the bundle attempt below (then the source compile) runs. */
static fc_objc_id_t fc_metal_new_default_library(fc_objc_id_t device)
{
    if (device == NULL || fc_metal_responds(device, "newDefaultLibrary") == 0) {
        return NULL;
    }
    return fc_metal_send_id0(device, "newDefaultLibrary");
}

/* Wave 10 bundle refinement (+1 on success, nil on any miss).
 * Cache creation attempts this only when newDefaultLibrary
 * returned nil, before the embedded-source compile. The documented
 * modern replacement is newDefaultLibraryWithBundle:error:
 * (macOS 10.13+ / iOS 11+), sent with the main bundle; it is a
 * new* selector, so its result is +1 and follows the same
 * release-on-miss / cache-retain-on-hit discipline as every other
 * library local. Its error out-param is deliberately discarded
 * (the +0 NSError is pool-drained by the caller): a bundle miss
 * is silent here exactly like a newDefaultLibrary miss, and the
 * source compile that follows remains the recorded path. Every
 * step is responds-guarded and nil-checked, so an OS without the
 * selector, a missing NSBundle class, or a nil main bundle all
 * collapse to nil and the source compile. The NSBundle
 * defaultLibrary getter named in the wave 10 brief is probed
 * second, likewise guarded: getters return +0, so a hit is
 * normalised to +1 through fc_metal_retain() before returning.
 * The main bundle itself is the +0 singleton NSBundle returns;
 * it is never released here and is reclaimed by the caller's
 * pool drain. */
static fc_objc_id_t fc_metal_new_bundle_default_library(fc_objc_id_t device)
{
    fc_objc_id_t bundle_cls = NULL;
    fc_objc_id_t bundle = NULL;
    fc_objc_id_t library = NULL;
    fc_objc_id_t error = NULL;

    if (device == NULL) {
        return NULL;
    }
    bundle_cls = objc_getClass("NSBundle");
    if (bundle_cls == NULL || fc_metal_responds(bundle_cls, "mainBundle") == 0) {
        return NULL;
    }
    bundle = fc_metal_send_id0(bundle_cls, "mainBundle");
    if (bundle == NULL) {
        return NULL;
    }
    if (fc_metal_responds(device, "newDefaultLibraryWithBundle:error:") != 0) {
        library = objc_msgSend(device, fc_metal_sel("newDefaultLibraryWithBundle:error:"),
                               bundle, &error);
        if (library != NULL) {
            return library; /* +1, new* create rule */
        }
    }
    if (fc_metal_responds(bundle, "defaultLibrary") != 0) {
        library = fc_metal_send_id0(bundle, "defaultLibrary"); /* +0 getter */
        if (library != NULL) {
            return fc_metal_retain(library); /* normalise to +1 */
        }
    }
    return NULL;
}

/* Wave 10 MPS probe skeleton -- deliberately probe only, no
 * encode. Returns non-zero only when the
 * MetalPerformanceShaders framework loads, both kernel classes
 * register, and each class's instances answer the encode and
 * creation selectors an encode path would send
 * (MPSImageLanczosScale: initWithDevice:; MPSImageGaussianBlur:
 * initWithDevice:sigma:; both:
 * encodeToCommandBuffer:sourceTexture:destinationTexture:).
 * The framework handle is never dlclosed, mirroring the Metal
 * framework handle in fc_metal_create_system_device(): classes
 * (and any future instances) live in that image for the process
 * lifetime. Creates no retained objects and no pool temporaries
 * beyond the selectors' interned names, so it is safe to call
 * inside fc_metal_run_rgba()'s pool. The full texture/encode
 * design and the reasons it is not wired yet (Gaussian blur is
 * not box blur; Lanczos still early-returns UNSUPPORTED; the
 * pixel-format enum and MTLRegion-by-value ABI cannot be
 * verified without an SDK) are recorded in docs/GPU_METAL.md
 * wave 10. Until that wiring exists a successful probe changes
 * nothing observable except the internal last-error note at the
 * call site, and every run still falls back to CPU. */
static int fc_metal_mps_probe(void)
{
    void *handle = dlopen("/System/Library/Frameworks/MetalPerformanceShaders.framework/"
                          "MetalPerformanceShaders",
                          RTLD_NOW | RTLD_LOCAL);
    fc_objc_id_t lanczos = NULL;
    fc_objc_id_t gaussian = NULL;

    if (handle == NULL) {
        return 0;
    }
    lanczos = objc_getClass("MPSImageLanczosScale");
    gaussian = objc_getClass("MPSImageGaussianBlur");
    if (lanczos == NULL || gaussian == NULL) {
        return 0;
    }
    if (fc_metal_instances_respond(lanczos, "initWithDevice:") == 0 ||
        fc_metal_instances_respond(gaussian, "initWithDevice:sigma:") == 0 ||
        fc_metal_instances_respond(lanczos,
                                   "encodeToCommandBuffer:sourceTexture:"
                                   "destinationTexture:") == 0 ||
        fc_metal_instances_respond(gaussian,
                                   "encodeToCommandBuffer:sourceTexture:"
                                   "destinationTexture:") == 0) {
        return 0;
    }
    return 1;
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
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

    if (error_out != NULL) {
        *error_out = NULL;
    }
    if (device == NULL || function == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newComputePipelineStateWithFunction:error:"),
                function, error_out);
}

/* maxTotalThreadsPerThreadgroup of a pipeline state, as NSUInteger
 * (unsigned long, 8 bytes on LP64 Apple targets, so size_t matches
 * it there, the same reasoning as fc_metal_size_t above). A no-arg
 * integer return shares the object-return register, so the plain
 * variadic objc_msgSend call (routed through uintptr_t) needs no
 * typed function pointer here. Returns 0 for a nil pipeline; the
 * caller treats 0 as "cannot size a dispatch" and falls back. */
static size_t fc_metal_pipeline_max_threads(fc_objc_id_t pipeline)
{
    if (pipeline == NULL) {
        return 0u;
    }
    return (size_t)(uintptr_t)objc_msgSend(pipeline,
                                           fc_metal_sel("maxTotalThreadsPerThreadgroup"));
}

/* Buffer copying `length` bytes from `bytes`. Options are the
 * shared-resource-options value (0; see the storage-mode enum
 * near fc_metal_size_t). */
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newBufferWithBytes:length:options:"), bytes, length,
                (size_t)FC_METAL_RESOURCE_OPTIONS_SHARED);
}

/* Uninitialised buffer of `length` bytes (output readback). Same
 * shared options as the input buffer, so contents is CPU-readable
 * after the command buffer completes with no synchronise step. */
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(device, fc_metal_sel("newBufferWithLength:options:"), length,
                (size_t)FC_METAL_RESOURCE_OPTIONS_SHARED);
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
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
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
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
/* Bicubic (mode 2, wave 6) is the CPU's Catmull-Rom (a = -0.5 in   */
/* fc_k_resize_kernel_eval): radius = 2 * support, same tap range   */
/* and clamping/renormalisation, weight fc_bicubic_weight() below.  */
/* Unlike bilinear, bicubic weights go negative, so taps with weight */
/* exactly 0 are skipped but negative weights are accumulated; the  */
/* pack step clamps to [0, 255] as the CPU round-to-byte does.      */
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
    "static inline float fc_bicubic_weight(float x) {\n"
    "float ax = fabs(x);\n"
    "const float a = -0.5f;\n"
    "if (ax < 1.0f) {\n"
    "return ((a + 2.0f) * ax - (a + 3.0f)) * ax * ax + 1.0f;\n"
    "}\n"
    "if (ax < 2.0f) {\n"
    "return a * (((ax - 5.0f) * ax + 8.0f) * ax - 4.0f);\n"
    "}\n"
    "return 0.0f;\n"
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
    /* Bicubic lines are flush-left in the string to keep the
     * concatenated literal under the 4095-char ISO C limit that
     * -Wpedantic -Woverlength-strings enforces (wave 6 forced
     * __APPLE__ compile caught the overflow; do not re-indent). */
    "if (p.mode == 2u) {\n"
    "float support_x = max(scale_x, 1.0f);\n"
    "float support_y = max(scale_y, 1.0f);\n"
    "float radius_x = 2.0f * support_x;\n"
    "float radius_y = 2.0f * support_y;\n"
    "int x_first = int(ceil(cx - radius_x));\n"
    "int x_last = int(floor(cx + radius_x));\n"
    "int y_first = int(ceil(cy - radius_y));\n"
    "int y_last = int(floor(cy + radius_y));\n"
    "float4 acc = float4(0.0f);\n"
    "float wsum = 0.0f;\n"
    "for (int sy = y_first; sy <= y_last; sy++) {\n"
    "float wy = fc_bicubic_weight((float(sy) - cy) / support_y);\n"
    "if (wy == 0.0f) { continue; }\n"
    "int yy = clamp(sy, 0, int(p.src_h) - 1);\n"
    "for (int sx = x_first; sx <= x_last; sx++) {\n"
    "float wx = fc_bicubic_weight((float(sx) - cx) / support_x);\n"
    "if (wx == 0.0f) { continue; }\n"
    "int xx = clamp(sx, 0, int(p.src_w) - 1);\n"
    "float w = wx * wy;\n"
    "acc += fc_unpack_px(in[uint(yy) * p.src_w + uint(xx)]) * w;\n"
    "wsum += w;\n"
    "}\n"
    "}\n"
    "if (fabs(wsum) < 1e-12f) {\n"
    "int sx = clamp(int(floor(cx + 0.5f)), 0, int(p.src_w) - 1);\n"
    "int sy = clamp(int(floor(cy + 0.5f)), 0, int(p.src_h) - 1);\n"
    "out[gid.y * p.dst_w + gid.x] = in[uint(sy) * p.src_w + uint(sx)];\n"
    "return;\n"
    "}\n"
    "out[gid.y * p.dst_w + gid.x] = fc_pack_px(acc / wsum);\n"
    "return;\n"
    "}\n"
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
 * the cap is listed as remaining work in docs/GPU_METAL.md.
 * Wave 6 keeps the direct form deliberately: a separable GPU
 * blur needs an intermediate buffer, a second dispatch and a
 * between-passes byte round to reproduce the CPU exactly, all
 * for radii whose direct tap count is already bounded by the
 * 128 cap (<= 257^2 taps/pixel), while anything larger falls
 * back to the CPU's O(1)-per-pixel prefix sums anyway. */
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
    uint32_t mode; /* 0 = nearest, 1 = bilinear, 2 = bicubic */
} fc_metal_resize_params_t;

/* must match struct BlurParams in the MSL above */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t radius;
} fc_metal_box_blur_params_t;

/* The MSL structs above declare every field as `uint` (32-bit) in
 * the same order, with no padding between them, and the host sends
 * sizeof(struct) bytes at buffer index 2. Pin both layouts so a
 * field reorder or a wider host type fails to compile here rather
 * than corrupting the kernel's view of the parameters at runtime.
 * Buffer indices themselves are fixed by the [[buffer(n)]]
 * attributes in the kernels: 0 = input, 1 = output, 2 = params. */
_Static_assert(sizeof(fc_metal_resize_params_t) == 5u * sizeof(uint32_t),
               "must match MSL ResizeParams (five uint fields)");
_Static_assert(offsetof(fc_metal_resize_params_t, mode) == 4u * sizeof(uint32_t),
               "MSL ResizeParams.mode must be the fifth uint field");
_Static_assert(sizeof(fc_metal_box_blur_params_t) == 3u * sizeof(uint32_t),
               "must match MSL BlurParams (three uint fields)");
_Static_assert(offsetof(fc_metal_box_blur_params_t, radius) == 2u * sizeof(uint32_t),
               "MSL BlurParams.radius must be the third uint field");

/* Largest bilinear tap product (taps_x * taps_y) the direct 2D
 * kernel will run. Extreme downscales (e.g. 16384 -> 1) would
 * need tens of thousands of taps per pixel in this form, where
 * the CPU's separable passes stay linear; those sizes fall back
 * to CPU via FC_ERR_UNSUPPORTED from the host check below. */
#define FC_METAL_MAX_RESIZE_TAPS 4096.0
/* Bicubic tap-product ceiling (wave 6). Bicubic radius is twice
 * bilinear's, so its per-axis tap count is ~(4*support+1) vs.
 * bilinear's ~(2*support+1); 16384 therefore admits about the
 * same downscale range as the bilinear 4096 ceiling
 * ((4s+1)^2 <= 16384 and (2s+1)^2 <= 4096 both give s ~= 31.8).
 * Beyond it the caller falls back to the CPU's separable pass,
 * whose cost stays linear in the tap count per axis. */
#define FC_METAL_MAX_BICUBIC_TAPS 16384.0

/* Preferred threadgroup side: 8x8 = 64 threads. Wave 9 clamps this
 * per pipeline (fc_metal_threadgroup_side below) so a device whose
 * pipeline reports fewer than 64 total threads still dispatches a
 * valid, smaller square threadgroup instead of one Metal would
 * reject at encode time. */
#define FC_METAL_THREADGROUP 8u

/* Square threadgroup side for one pipeline: FC_METAL_THREADGROUP
 * when the pipeline allows at least 64 threads, else the largest
 * side whose square fits the pipeline's own reported maximum.
 * Returns 0 when the pipeline reports no usable maximum, which
 * fc_metal_run_rgba maps to FC_ERR_UNSUPPORTED before any encoder
 * exists. The clamp branch only runs below 64, so the loop is
 * bounded by 8 iterations and cannot overflow. */
static size_t fc_metal_threadgroup_side(fc_objc_id_t pipeline)
{
    size_t max_total = fc_metal_pipeline_max_threads(pipeline);
    size_t side = (size_t)FC_METAL_THREADGROUP;

    if (max_total == 0u) {
        return 0u;
    }
    if (max_total < side * side) {
        size_t s = 0u;

        while ((s + 1u) * (s + 1u) <= max_total) {
            s++;
        }
        side = s;
    }
    return side;
}

/* Same direct-cost reasoning as the (2r+1)^2 blur loop: beyond
 * this radius the CPU separable prefix-sum kernel is the better
 * implementation, so the caller falls back to it. */
#define FC_METAL_MAX_BOX_RADIUS 128u

/* ------------------------------------------------------------------ */
/* Process-lifetime pipeline cache + last-error note (wave 6).        */
/*                                                                    */
/* The system-default device, one compiled library and compute      */
/* pipeline per kernel are created exactly once per process, behind */
/* pthread_once (the portable dispatch_once equivalent available    */
/* here; the only thread-safety claim made). The cached objects are */
/* intentionally retained for the process lifetime and never        */
/* released: there is no shutdown API in this layer to release them */
/* from, and Metal pipelines are normally kept for the app's life.  */
/* Runs borrow the cached pipeline/device; per-run objects (command */
/* queue, buffers, command buffer, encoder) are still created and   */
/* released/drained per call as before. A failed one-time creation  */
/* is cached as a NULL slot -- pthread_once does not retry -- so a  */
/* host with no usable Metal device keeps returning                */
/* FC_ERR_UNSUPPORTED (CPU fallback) instead of recompiling a        */
/* failing library on every call. Wave 10 latching interaction:      */
/* this also freezes the wave 9/10 library search -- a default or    */
/* bundle library that only became available after the first         */
/* (failed or source-compiled) creation is never consulted again     */
/* in this process. Accepted: a bundle's metallib is fixed at        */
/* launch, a successful source compile makes a later library moot,   */
/* and a latched failure is a correct CPU fallback, never a wrong    */
/* result. See docs/GPU_METAL.md wave 10. Creation runs in its own   */
/* autorelease pool so every +0 temporary (NSStrings, NSError) is   */
/* reclaimed before the +1 results move into the cache; on any      */
/* failure path the partially created +1 objects are released       */
/* before that drain, so the cache init is leak-free too.           */
/*                                                                    */
/* The last Metal error (compile/pipeline failure) is copied into   */
/* fc_metal_last_error before the pool drains. It is internal only: */
/* no public or internal-header accessor exists. The buffer is      */
/* written inside the pthread_once creations, and (wave 10) by    */
/* the MPS-probe note in fc_metal_run_rgba() when a pipeline is    */
/* unavailable but MPS classes load; the resize and blur          */
/* creations have separate once objects and can run                */
/* concurrently on two threads, so two failing creations could      */
/* otherwise write the buffer at the same time. Each note is        */
/* therefore composed in a stack buffer and published under         */
/* fc_metal_last_error_lock; the lock is held only for the copy,     */
/* never across Objective-C messaging.                              */
/* A library compile failure still maps to FC_ERR_UNSUPPORTED at    */
/* the dispatch layer -- the fallback contract -- never to          */
/* FC_ERR_INTERNAL, which fc_accel would propagate as a hard error  */
/* instead of running the CPU path.                                 */
/* ------------------------------------------------------------------ */

#define FC_METAL_CACHE_RESIZE 0
#define FC_METAL_CACHE_BLUR 1
/* Wave 11 audit: these two slots are named statics selected by
 * strcmp in fc_metal_cached_pipeline_for(), not an indexed array,
 * so there is no array bound to overrun. The MPS Lanczos path
 * deliberately gets no slot here: it bypasses the pipeline cache
 * entirely (see fc_metal_run_mps_lanczos()). */

static char fc_metal_last_error[256];
static pthread_mutex_t fc_metal_last_error_lock = PTHREAD_MUTEX_INITIALIZER;

static pthread_once_t fc_metal_device_once = PTHREAD_ONCE_INIT;
static pthread_once_t fc_metal_resize_cache_once = PTHREAD_ONCE_INIT;
static pthread_once_t fc_metal_blur_cache_once = PTHREAD_ONCE_INIT;

/* Intentionally retained for the process lifetime (see above). */
static fc_objc_id_t fc_metal_cached_device = NULL;
static fc_objc_id_t fc_metal_resize_library = NULL;
static fc_objc_id_t fc_metal_resize_function = NULL;
static fc_objc_id_t fc_metal_resize_pipeline = NULL;
static fc_objc_id_t fc_metal_blur_library = NULL;
static fc_objc_id_t fc_metal_blur_function = NULL;
static fc_objc_id_t fc_metal_blur_pipeline = NULL;

static void fc_metal_append_error_text(char *buf, size_t cap, const char *text)
{
    size_t len = 0u;
    size_t i = 0u;

    if (buf == NULL || cap == 0u || text == NULL) {
        return;
    }
    len = strlen(buf);
    while (text[i] != '\0' && len + 1u < cap) {
        buf[len] = text[i];
        len++;
        i++;
    }
    buf[len] = '\0';
}

/* UTF8String of an NSError's localizedDescription (+0, valid until
 * the caller's pool drains), or NULL when unavailable. */
static const char *fc_metal_error_utf8(fc_objc_id_t error)
{
    fc_objc_id_t desc = fc_metal_send_id0(error, "localizedDescription");

    typedef const char *(*fc_send_utf8_fn)(fc_objc_id_t, fc_objc_sel_t);
    fc_send_utf8_fn send = NULL;
    void *raw = NULL;

    if (desc == NULL) {
        return NULL;
    }
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return NULL;
    }
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send == NULL) {
        return NULL;
    }
    return send(desc, fc_metal_sel("UTF8String"));
}

/* Record "<context>: <localizedDescription>" for an NSError, or
 * just <context> when error is NULL (e.g. no device, or a selector
 * with no error out-param). Must be called before the pool that
 * owns error drains, so the text is copied while still valid. */
static void fc_metal_note_error(const char *context, fc_objc_id_t error)
{
    const char *text = fc_metal_error_utf8(error);
    char local[sizeof(fc_metal_last_error)] = {0};
    size_t i = 0u;

    fc_metal_append_error_text(local, sizeof(local), context);
    if (text != NULL) {
        fc_metal_append_error_text(local, sizeof(local), ": ");
        fc_metal_append_error_text(local, sizeof(local), text);
    }
    /* Publish under the lock; see the cache comment above for why
     * two concurrent creation failures need it. The copy is a
     * fixed-size byte loop (both buffers are 256 bytes and local
     * is zero-padded past the string) rather than memcpy, which
     * keeps this once-per-process diagnostic path out of the
     * analyzer's unsafe-function notices for no benefit. */
    (void)pthread_mutex_lock(&fc_metal_last_error_lock);
    for (i = 0u; i < sizeof(fc_metal_last_error); i++) {
        fc_metal_last_error[i] = local[i];
    }
    (void)pthread_mutex_unlock(&fc_metal_last_error_lock);
}

static void fc_metal_init_cached_device(void)
{
    fc_objc_id_t pool = fc_metal_pool_begin();
    fc_objc_id_t device = fc_metal_create_system_device();

    if (device != NULL) {
        fc_metal_cached_device = device; /* intentional retain */
    } else {
        fc_metal_note_error("metal device unavailable", NULL);
    }
    fc_metal_send_void0(pool, "drain");
}

static void fc_metal_init_pipeline_cache(int slot)
{
    /* Wave 11 audit fix: an out-of-range slot previously fell into
     * the else branch and silently initialised the blur cache.
     * Only the two named slots above may reach creation; anything
     * else logs nothing, creates nothing, and leaves its (absent)
     * pipeline NULL so callers fall back. */
    if (slot != FC_METAL_CACHE_RESIZE && slot != FC_METAL_CACHE_BLUR) {
        return;
    }
    const char *source = slot == FC_METAL_CACHE_RESIZE ? fc_metal_resize_source
                                                       : fc_metal_box_blur_source;
    const char *kernel_name = slot == FC_METAL_CACHE_RESIZE ? "fc_resize_bilinear" : "fc_box_blur";
    fc_objc_id_t pool = NULL;
    fc_objc_id_t library = NULL;
    fc_objc_id_t function = NULL;
    fc_objc_id_t pipeline = NULL;
    fc_objc_id_t error = NULL;
    int used_default_library = 0;

    (void)pthread_once(&fc_metal_device_once, fc_metal_init_cached_device);
    if (fc_metal_cached_device == NULL) {
        return; /* note already recorded by the device init */
    }
    pool = fc_metal_pool_begin();
    /* Library fallback chain (wave 9, refined wave 10). A
     * precompiled default library that actually holds this kernel
     * wins and skips the runtime MSL compile; anything else (no
     * default library, or an unrelated one without the kernel)
     * releases it and falls through to compiling the embedded
     * source, whose NSError is the one recorded in
     * fc_metal_last_error. Only a function found in the default
     * library counts as using it. Wave 10 inserts the bundle
     * attempt between the two: it runs only when
     * newDefaultLibrary returned nil (a function miss in a
     * non-nil default library is not retried through the bundle,
     * because the main-bundle library is the same metallib the
     * miss just searched). A bundle hit sets the same
     * used_default_library flag, so the pipeline-failure retry
     * below covers it identically; its miss stays silent, like
     * the wave 9 default-library miss. (Latching note: whichever
     * path wins, pthread_once freezes the result for the process
     * -- see the cache comment and docs/GPU_METAL.md wave 10.) */
    library = fc_metal_new_default_library(fc_metal_cached_device);
    if (library != NULL) {
        function = fc_metal_new_function(library, kernel_name);
        if (function == NULL) {
            fc_metal_release(library);
            library = NULL;
        } else {
            used_default_library = 1;
        }
    }
    if (library == NULL) {
        library = fc_metal_new_bundle_default_library(fc_metal_cached_device);
        if (library != NULL) {
            function = fc_metal_new_function(library, kernel_name);
            if (function == NULL) {
                fc_metal_release(library);
                library = NULL;
            } else {
                used_default_library = 1;
            }
        }
    }
    if (library == NULL) {
        library = fc_metal_new_library(fc_metal_cached_device, source, &error);
        if (library == NULL) {
            fc_metal_note_error("metal library compile failed", error);
            goto cleanup;
        }
        function = fc_metal_new_function(library, kernel_name);
        if (function == NULL) {
            fc_metal_note_error("metal function lookup failed", NULL);
            goto cleanup;
        }
    }
    pipeline = fc_metal_new_pipeline(fc_metal_cached_device, function, &error);
    if (pipeline == NULL && used_default_library) {
        /* The precompiled function yielded no pipeline on this
         * device (for example a metallib built for another GPU
         * family): discard that pair and retry once from the
         * embedded source before giving up. The locals are nulled
         * as they are released so cleanup cannot double-release. */
        fc_metal_release(function);
        function = NULL;
        fc_metal_release(library);
        library = NULL;
        library = fc_metal_new_library(fc_metal_cached_device, source, &error);
        if (library == NULL) {
            fc_metal_note_error("metal library compile failed", error);
            goto cleanup;
        }
        function = fc_metal_new_function(library, kernel_name);
        if (function == NULL) {
            fc_metal_note_error("metal function lookup failed", NULL);
            goto cleanup;
        }
        pipeline = fc_metal_new_pipeline(fc_metal_cached_device, function, &error);
    }
    if (pipeline == NULL) {
        fc_metal_note_error("metal pipeline creation failed", error);
        goto cleanup;
    }
    /* Success: the single +1 references move into the cache and
     * are intentionally retained for the process lifetime. */
    if (slot == FC_METAL_CACHE_RESIZE) {
        fc_metal_resize_library = library;
        fc_metal_resize_function = function;
        fc_metal_resize_pipeline = pipeline;
    } else {
        fc_metal_blur_library = library;
        fc_metal_blur_function = function;
        fc_metal_blur_pipeline = pipeline;
    }
    library = NULL;
    function = NULL;
    pipeline = NULL;

cleanup:
    /* No-ops on the success path (ownership moved to the cache);
     * releases the partial creations on every failure path. */
    fc_metal_release(pipeline);
    fc_metal_release(function);
    fc_metal_release(library);
    fc_metal_send_void0(pool, "drain");
}

static void fc_metal_init_resize_cache(void)
{
    fc_metal_init_pipeline_cache(FC_METAL_CACHE_RESIZE);
}

static void fc_metal_init_blur_cache(void)
{
    fc_metal_init_pipeline_cache(FC_METAL_CACHE_BLUR);
}

/* Borrowed (+0) cached pipeline for kernel_name, creating the
 * device/library/pipeline once on first use. kernel_name is the
 * cache key (each kernel lives in exactly one source above, so
 * the canonical source is selected by slot); any other name, or
 * a failed creation, yields NULL and the caller falls back. MPS
 * lanczos is not a kernel_name here -- it has no slot and never
 * reaches this function (wave 11, see fc_metal_run_mps_lanczos()). */
static fc_objc_id_t fc_metal_cached_pipeline_for(const char *kernel_name)
{
    if (kernel_name == NULL) {
        return NULL;
    }
    if (strcmp(kernel_name, "fc_resize_bilinear") == 0) {
        (void)pthread_once(&fc_metal_resize_cache_once, fc_metal_init_resize_cache);
        return fc_metal_resize_pipeline;
    }
    if (strcmp(kernel_name, "fc_box_blur") == 0) {
        (void)pthread_once(&fc_metal_blur_cache_once, fc_metal_init_blur_cache);
        return fc_metal_blur_pipeline;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Wave 11: MPS Lanczos path (FC_RESIZE_LANCZOS only).                */
/*                                                                    */
/* The MSL kernels above have no Lanczos kernel; MPSImage-          */
/* LanczosScale is the system implementation. This path is wired    */
/* -- and only wired -- for FC_RESIZE_LANCZOS. Nearest/bilinear/    */
/* bicubic/blur keep the pipeline-cache path above. It deliberately */
/* bypasses fc_metal_cached_pipeline_for(): no pipeline-cache slot  */
/* is added (slots are the two named statics, not an array), no     */
/* MSL library/function/pipeline is created, and the MPS kernel is  */
/* per-call (+1, released at done). Only the cached system device   */
/* is shared, via fc_metal_device_once.                             */
/*                                                                    */
/* Textures are buffer-backed (the wave 10 design): the shared      */
/* MTLBuffers become textures via                                   */
/* newTextureWithDescriptor:offset:bytesPerRow:, so no              */
/* replaceRegion upload send is needed -- newBufferWithBytes has    */
/* already copied the (possibly staged) source in. Descriptors use  */
/* texture2DDescriptorWithPixelFormat:width:height:mipped: with     */
/* ShaderRead|ShaderWrite usage and Shared storage, matching the    */
/* shared buffers. Readback is per-row getBytes:bytesPerRow:        */
/* fromRegion:mipmapLevel: into dst at dst->stride, so a strided    */
/* destination needs no packed staging buffer.                      */
/*                                                                    */
/* MTLPixelFormatRGBA8Unorm is 70 in the MTLPixelFormat enum        */
/* (documented enum order; from memory here, to be re-confirmed     */
/* against the SDK by the macOS job). Its R,G,B,A byte order        */
/* matches fc_pixel_t little-endian layout, as the MSL assumes.     */
/*                                                                    */
/* Every step is nil- or responds-guarded; every runtime failure    */
/* returns FC_ERR_UNSUPPORTED (CPU fallback), except staging OOM,   */
/* which follows fc_metal_run_rgba()'s precedent. Word-sized        */
/* scalar/pointer sends use direct variadic objc_msgSend (wave 10   */
/* precedent); the MTLRegion-by-value getBytes send uses a typed    */
/* function pointer, exactly like dispatchThreadgroups:. Ownership: */
/* kernel/textures/buffers/queue are +1, released at done;          */
/* descriptors/command buffer are +0, pool-drained; the cached      */
/* device is borrowed, never released.                              */
/*                                                                    */
/* Semantics risk for the macOS job: MPS Lanczos edge handling and  */
/* coefficients differ from the CPU Lanczos-3, so results may       */
/* exceed fc_accel.h's +-2 tolerance on some content (checker-      */
/* board/random corpora are the likely cases). Unmeasurable here;   */
/* the fallback stays correct whenever a step fails before encode.  */
/* ------------------------------------------------------------------ */

enum {
    FC_METAL_PIXEL_FORMAT_RGBA8_UNORM = 70,
    FC_METAL_TEXTURE_USAGE_SHADER_READ_WRITE = 1 | 2 /* ShaderRead|ShaderWrite */
};

_Static_assert(FC_METAL_PIXEL_FORMAT_RGBA8_UNORM == 70,
               "MTLPixelFormatRGBA8Unorm must be 70");
_Static_assert(FC_METAL_TEXTURE_USAGE_SHADER_READ_WRITE == 3,
               "MTLTextureUsage ShaderRead|ShaderWrite must be 1|2 == 3");

/* MTLRegion by value for getBytes: MTLOrigin{origin} + MTLSize{size},
 * six NSUInteger fields on LP64, same pinning as MTLSize above. */
typedef struct {
    size_t x;
    size_t y;
    size_t z;
} fc_metal_origin_t;

typedef struct {
    fc_metal_origin_t origin;
    fc_metal_size_t size;
} fc_metal_region_t;

_Static_assert(sizeof(fc_metal_region_t) == 6u * sizeof(size_t),
               "MTLRegion must be origin+size, six word-sized fields");
_Static_assert(offsetof(fc_metal_region_t, size) == 3u * sizeof(size_t),
               "MTLRegion.size must follow origin with no padding");

/* Lanczos-only readiness, behind which the encode path sits. The
 * wave 10 fc_metal_mps_probe() (both classes) stays the diagnostic
 * for MSL pipeline failures; Gaussian blur is not box blur and is
 * not needed here, so this probe requires only the Lanczos class
 * and its two selectors. The dlopen handle is never dlclosed,
 * mirroring that probe. */
static int fc_metal_mps_lanczos_probe(void)
{
    void *handle = dlopen("/System/Library/Frameworks/MetalPerformanceShaders.framework/"
                          "MetalPerformanceShaders",
                          RTLD_NOW | RTLD_LOCAL);
    fc_objc_id_t cls = NULL;

    if (handle == NULL) {
        return 0;
    }
    cls = objc_getClass("MPSImageLanczosScale");
    if (cls == NULL) {
        return 0;
    }
    return (fc_metal_instances_respond(cls, "initWithDevice:") != 0 &&
            fc_metal_instances_respond(cls,
                                       "encodeToCommandBuffer:sourceTexture:"
                                       "destinationTexture:") != 0)
               ? 1
               : 0;
}

/* MPSImageLanczosScale via alloc/initWithDevice: (+1 kernel). */
static fc_objc_id_t fc_metal_new_mps_lanczos(fc_objc_id_t device)
{
    fc_objc_id_t cls = NULL;
    fc_objc_id_t raw = NULL;
    fc_objc_id_t kernel = NULL;

    if (device == NULL) {
        return NULL;
    }
    cls = objc_getClass("MPSImageLanczosScale");
    if (cls == NULL || fc_metal_instances_respond(cls, "initWithDevice:") == 0) {
        return NULL;
    }
    raw = fc_metal_send_id0(cls, "alloc");
    if (raw == NULL || fc_metal_responds(raw, "initWithDevice:") == 0) {
        fc_metal_release(raw);
        return NULL;
    }
    kernel = objc_msgSend(raw, fc_metal_sel("initWithDevice:"), device);
    if (kernel == NULL) {
        fc_metal_release(raw);
        return NULL;
    }
    if (kernel != raw) {
        fc_metal_release(raw); /* init conventionally returns self */
    }
    return kernel;
}

/* +0 MTLTextureDescriptor (pool-drained) for one 2D RGBA8Unorm
 * texture, usage/storage set, or NULL when any step is missing. */
static fc_objc_id_t fc_metal_texture_descriptor_2d(uint32_t width, uint32_t height)
{
    fc_objc_id_t cls = objc_getClass("MTLTextureDescriptor");
    fc_objc_id_t desc = NULL;

    if (cls == NULL || width == 0u || height == 0u ||
        fc_metal_instances_respond(cls,
                                   "texture2DDescriptorWithPixelFormat:width:"
                                   "height:mipped:") == 0) {
        return NULL;
    }
    desc = objc_msgSend(cls,
                        fc_metal_sel("texture2DDescriptorWithPixelFormat:width:"
                                     "height:mipped:"),
                        (size_t)FC_METAL_PIXEL_FORMAT_RGBA8_UNORM, (size_t)width,
                        (size_t)height, (unsigned char)0);
    if (desc == NULL || fc_metal_responds(desc, "setUsage:") == 0 ||
        fc_metal_responds(desc, "setStorageMode:") == 0) {
        return NULL;
    }
    (void)objc_msgSend(desc, fc_metal_sel("setUsage:"),
                       (size_t)FC_METAL_TEXTURE_USAGE_SHADER_READ_WRITE);
    (void)objc_msgSend(desc, fc_metal_sel("setStorageMode:"),
                       (size_t)FC_METAL_STORAGE_MODE_SHARED);
    return desc;
}

/* One row of a texture via getBytes:bytesPerRow:fromRegion:
 * mipmapLevel: (MTLRegion by value, typed send as for dispatch). */
static void fc_metal_texture_get_row(fc_objc_id_t texture, void *dst, size_t bytes_per_row,
                                     uint32_t width, uint32_t y)
{
    typedef void (*fc_send_get_bytes_fn)(fc_objc_id_t, fc_objc_sel_t, void *, size_t,
                                         fc_metal_region_t, size_t);
    fc_send_get_bytes_fn send = NULL;
    void *raw = NULL;
    fc_metal_region_t region;

    if (texture == NULL || dst == NULL) {
        return;
    }
    region.origin.x = 0u;
    region.origin.y = (size_t)y;
    region.origin.z = 0u;
    region.size.width = (size_t)width;
    region.size.height = 1u;
    region.size.depth = 1u;
    raw = fc_metal_msgsend_raw();
    if (raw == NULL) {
        return;
    }
    (void)memcpy((void *)&send, (const void *)&raw, sizeof(send));
    if (send != NULL) {
        send(texture, fc_metal_sel("getBytes:bytesPerRow:fromRegion:mipmapLevel:"), dst,
             bytes_per_row, region, (size_t)0);
    }
}

static fc_status_t fc_metal_run_mps_lanczos(const fc_image_t *src, fc_image_t *dst)
{
    fc_status_t status = FC_ERR_UNSUPPORTED;
    fc_objc_id_t pool = NULL;
    fc_objc_id_t device = NULL; /* borrowed from the cache (+1 there) */
    fc_objc_id_t queue = NULL;
    fc_objc_id_t kernel = NULL;
    fc_objc_id_t in_buffer = NULL;
    fc_objc_id_t out_buffer = NULL;
    fc_objc_id_t src_tex = NULL;
    fc_objc_id_t dst_tex = NULL;
    fc_objc_id_t src_desc = NULL;    /* +0, pool-drained */
    fc_objc_id_t dst_desc = NULL;    /* +0, pool-drained */
    fc_objc_id_t command_buffer = NULL; /* +0, pool-drained */
    uint8_t *staging = NULL;
    uint64_t src_pixels = 0u;
    uint64_t dst_pixels = 0u;
    size_t packed_row = 0u;
    size_t dst_packed_row = 0u;
    size_t src_bytes = 0u;
    size_t dst_bytes = 0u;
    uint32_t y = 0u;

    if (src == NULL || dst == NULL || src->data == NULL || dst->data == NULL ||
        src->width == 0u || src->height == 0u || dst->width == 0u || dst->height == 0u) {
        return FC_ERR_INVALID_ARG;
    }
    if (src->format != FC_PIXFMT_RGBA32 || dst->format != FC_PIXFMT_RGBA32) {
        return FC_ERR_UNSUPPORTED;
    }
    if ((uint64_t)src->stride < (uint64_t)src->width * 4u ||
        (uint64_t)dst->stride < (uint64_t)dst->width * 4u) {
        return FC_ERR_INVALID_ARG;
    }
    src_pixels = (uint64_t)src->width * (uint64_t)src->height;
    dst_pixels = (uint64_t)dst->width * (uint64_t)dst->height;
    if (src_pixels > (uint64_t)SIZE_MAX / 4u || dst_pixels > (uint64_t)SIZE_MAX / 4u) {
        return FC_ERR_OVERFLOW;
    }
    packed_row = (size_t)src->width * 4u;
    dst_packed_row = (size_t)dst->width * 4u;
    src_bytes = (size_t)src_pixels * 4u;
    dst_bytes = (size_t)dst_pixels * 4u;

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
    (void)pthread_once(&fc_metal_device_once, fc_metal_init_cached_device);
    device = fc_metal_cached_device; /* borrowed; MPS needs no pipeline */
    if (device == NULL || fc_metal_mps_lanczos_probe() == 0 ||
        fc_metal_responds(device, "newCommandQueue") == 0) {
        goto done;
    }
    queue = fc_metal_send_id0(device, "newCommandQueue");
    if (queue == NULL || fc_metal_responds(queue, "commandBuffer") == 0) {
        goto done;
    }
    kernel = fc_metal_new_mps_lanczos(device);
    if (kernel == NULL) {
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
    if (fc_metal_responds(in_buffer, "newTextureWithDescriptor:offset:bytesPerRow:") == 0 ||
        fc_metal_responds(out_buffer, "newTextureWithDescriptor:offset:bytesPerRow:") == 0) {
        goto done;
    }
    src_desc = fc_metal_texture_descriptor_2d(src->width, src->height);
    dst_desc = fc_metal_texture_descriptor_2d(dst->width, dst->height);
    if (src_desc == NULL || dst_desc == NULL) {
        goto done;
    }
    src_tex = objc_msgSend(in_buffer,
                           fc_metal_sel("newTextureWithDescriptor:offset:bytesPerRow:"),
                           src_desc, (size_t)0, packed_row);
    dst_tex = objc_msgSend(out_buffer,
                           fc_metal_sel("newTextureWithDescriptor:offset:bytesPerRow:"),
                           dst_desc, (size_t)0, dst_packed_row);
    if (src_tex == NULL || dst_tex == NULL ||
        fc_metal_responds(dst_tex, "getBytes:bytesPerRow:fromRegion:mipmapLevel:") == 0) {
        goto done;
    }
    command_buffer = fc_metal_send_id0(queue, "commandBuffer");
    if (command_buffer == NULL) {
        goto done;
    }
    (void)objc_msgSend(kernel,
                       fc_metal_sel("encodeToCommandBuffer:sourceTexture:"
                                    "destinationTexture:"),
                       command_buffer, src_tex, dst_tex);
    fc_metal_send_void0(command_buffer, "commit");
    fc_metal_send_void0(command_buffer, "waitUntilCompleted");
    if (fc_metal_send_id0(command_buffer, "error") != NULL) {
        goto done; /* GPU-side failure: fall back via UNSUPPORTED */
    }
    for (y = 0u; y < dst->height; y++) {
        fc_metal_texture_get_row(dst_tex, (void *)(dst->data + (size_t)y * dst->stride),
                                 dst->stride, dst->width, y);
    }
    status = FC_OK;

done:
    fc_metal_release(dst_tex);
    fc_metal_release(src_tex);
    fc_metal_release(kernel);
    fc_metal_release(out_buffer);
    fc_metal_release(in_buffer);
    fc_metal_release(queue);
    fc_metal_send_void0(pool, "drain");
    fc_mem_free(NULL, staging);
    return status;
}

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

/* One full Metal run: cached device/pipeline (created once per
 * process, see fc_metal_cached_pipeline_for()) -> per-run queue ->
 * buffers -> encode -> commit -> wait -> readback into dst (already
 * created at the output dimensions/format). msl_source is validated
 * non-NULL for the caller's contract; the cache selects the
 * canonical source by kernel_name.
 *
 * Every failure to obtain a device, queue, library, pipeline or
 * buffer, and a pipeline reporting no usable threadgroup maximum,
 * maps to FC_ERR_UNSUPPORTED (or FC_ERR_OOM for the
 * staging allocation) so the dispatch layer falls back to CPU
 * instead of failing the operation. The borrowed cached device/
 * library/function/pipeline are deliberately NOT released here
 * (process-lifetime intentional retains); every per-run retained
 * (+1) object is released and the autorelease pool drained on
 * every path; see fc_metal_release(). dst is only written on FC_OK. */
static fc_status_t fc_metal_run_rgba(const fc_image_t *src, fc_image_t *dst,
                                     const char *msl_source, const char *kernel_name,
                                     const void *params, size_t params_len)
{
    fc_status_t status = FC_ERR_UNSUPPORTED;
    fc_objc_id_t pool = NULL;
    fc_objc_id_t device = NULL;   /* borrowed from the cache (+1 there) */
    fc_objc_id_t queue = NULL;
    fc_objc_id_t pipeline = NULL; /* borrowed from the cache (+1 there) */
    fc_objc_id_t in_buffer = NULL;
    fc_objc_id_t out_buffer = NULL;
    fc_objc_id_t command_buffer = NULL; /* +0, pool-drained */
    fc_objc_id_t encoder = NULL;        /* +0, pool-drained */
    uint8_t *staging = NULL;
    uint64_t src_pixels = 0u;
    uint64_t dst_pixels = 0u;
    size_t packed_row = 0u;
    size_t src_bytes = 0u;
    size_t dst_bytes = 0u;
    size_t tg_side = 0u;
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
    /* One-time creation (device/library/pipeline) happens inside
     * the cache init under its own pool; a NULL pipeline means no
     * usable device or a failed compile/creation, already noted
     * in fc_metal_last_error: fall back via UNSUPPORTED. */
    pipeline = fc_metal_cached_pipeline_for(kernel_name);
    if (pipeline == NULL) {
        /* Pipeline creation failed or no device (already noted in
         * fc_metal_last_error at cache creation; the device slot
         * is only read here, never created). Wave 10 MPS probe,
         * kept as a diagnostic: on a device-present host, note
         * whether the MPS classes load at all. Wave 11 routes
         * lanczos around this function entirely (MPS bypasses the
         * pipeline cache, see fc_metal_run_mps_lanczos()), so this
         * note covers only the MSL resize/blur kernels and changes
         * nothing observable: this run still falls back below. A
         * failed probe leaves the cache-creation note untouched.
         * dlopen of an already-loaded image is a dyld cache hit,
         * and the note publish is mutex-locked. */
        if (fc_metal_cached_device != NULL && fc_metal_mps_probe() != 0) {
            fc_metal_note_error("metal MPS available; pipeline unavailable (wave 11)",
                                NULL);
        }
        goto done;
    }
    device = fc_metal_cached_device; /* borrowed; set before pipeline */
    if (device == NULL) {
        goto done; /* unreachable when pipeline succeeded */
    }
    /* Threadgroup side from the pipeline's own reported maximum
     * (wave 9). Resolved here, before any encoder exists, so the
     * zero case (no usable maximum) can fall back through done:
     * with an open encoder that path would drain the pool under
     * an un-ended encoding session. The pipeline is non-nil here,
     * checked above. */
    tg_side = fc_metal_threadgroup_side(pipeline);
    if (tg_side == 0u) {
        goto done;
    }
    queue = fc_metal_send_id0(device, "newCommandQueue");
    if (queue == NULL) {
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

        group.width = tg_side;
        group.height = tg_side;
        group.depth = 1u;
        grid.width = ((size_t)dst->width + tg_side - 1u) / tg_side;
        grid.height = ((size_t)dst->height + tg_side - 1u) / tg_side;
        grid.depth = 1u;

        /* Buffer indices must stay in step with the [[buffer(n)]]
         * attributes in both kernels, checked in the wave 9 audit:
         * resize declares device const uint* [[buffer(0)]] in,
         * device uint* [[buffer(1)]] out, constant ResizeParams&
         * [[buffer(2)]]; blur declares the same shape with
         * BlurParams at (2). The host binds in_buffer at 0,
         * out_buffer at 1 and params (via setBytes, which copies
         * them) at 2. Pipeline is the non-nil cached state checked
         * above, so setComputePipelineState never receives nil. */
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
    /* Release every per-run retained (+1) object, then drain the
     * pool to reclaim the autoreleased temporaries (command
     * buffer, encoder). The cached device/library/function/
     * pipeline are borrowed here and intentionally NOT released:
     * their single +1 references live in the process-lifetime
     * cache. Order matters only in that the drain must come last.
     * Leak-free on all paths above (cache retains excepted, by
     * design). */
    fc_metal_release(out_buffer);
    fc_metal_release(in_buffer);
    fc_metal_release(queue);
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
    if (filter != FC_RESIZE_NEAREST && filter != FC_RESIZE_BILINEAR &&
        filter != FC_RESIZE_BICUBIC && filter != FC_RESIZE_LANCZOS) {
        return FC_ERR_INVALID_ARG;
    }
    status = fc_image_validate_dimensions(width, height);
    if (status != FC_OK) {
        return status;
    }
    if (filter == FC_RESIZE_LANCZOS) {
        /* Wave 11: MPS-only path (no MSL kernel, no pipeline-cache
         * slot). fc_metal_run_mps_lanczos() returns UNSUPPORTED on
         * any runtime failure, which fc_accel maps to CPU. */
        status = fc_image_create(width, height, FC_PIXFMT_RGBA32, &dst);
        if (status != FC_OK) {
            return status;
        }
        status = fc_metal_run_mps_lanczos(src, dst);
        if (status != FC_OK) {
            fc_image_destroy(dst);
            return status;
        }
        *out = dst;
        return FC_OK;
    }

    memset(&params, 0, sizeof(params));
    params.src_w = src->width;
    params.src_h = src->height;
    params.dst_w = width;
    params.dst_h = height;
    params.mode = filter == FC_RESIZE_NEAREST ? 0u : filter == FC_RESIZE_BILINEAR ? 1u : 2u;

    if (params.mode != 0u) {
        /* Guard the direct 2D tap loops (see the FC_METAL_MAX_*_TAPS
         * defines): per-axis taps ~ (2*factor*support + 1), with
         * factor 1 for bilinear and 2 for bicubic (radius 2*support). */
        double scale_x = (double)src->width / (double)width;
        double scale_y = (double)src->height / (double)height;
        double support_x = scale_x > 1.0 ? scale_x : 1.0;
        double support_y = scale_y > 1.0 ? scale_y : 1.0;
        double factor = params.mode == 2u ? 2.0 : 1.0;
        double limit = params.mode == 2u ? FC_METAL_MAX_BICUBIC_TAPS : FC_METAL_MAX_RESIZE_TAPS;
        double taps = (2.0 * factor * support_x + 1.0) * (2.0 * factor * support_y + 1.0);

        if (taps > limit) {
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
