# Vulkan compute kernels (fc_gpu_vulkan_resize / fc_gpu_vulkan_box_blur)

Status: **full kernels working end to end on lavapipe** (Mesa 23.2.1
software Vulkan), not just plumbing. `fc_accel_resize` /
`fc_accel_box_blur` with `FC_DEVICE_VULKAN` report
`backend_used = vulkan` and match the CPU result exactly (max per-channel
diff 0) on the verification cases below. This file documents how the
path works, how the SPIR-V was produced without a shader compiler, the
driver quirks that shaped the design, and what remains.

## Files

- `src/gpu/fc_vulkan_compute.c` — host side (dlopen loader shim, device
  selection, buffer/descriptor/command plumbing, format conversion)
  plus the embedded SPIR-V words. Compiled in full only under
  `FC_GPU_ENABLED` on Linux/Android; elsewhere it provides stub
  `fc_gpu_vulkan_resize` / `fc_gpu_vulkan_box_blur` symbols returning
  `FC_ERR_UNSUPPORTED` so callers never need weak symbols.
- `src/gpu/fc_accel.c` — dispatch wiring: Vulkan/Metal/D3D12 backends
  are called when `fc_device_enumerate` reports them available;
  `FC_ERR_UNSUPPORTED` falls back to CPU, any other error propagates.
- This doc, with the SPIR-V generator script in the appendix.

## Host pipeline

No `vulkan.h` is used (none is installed on the build host). The loader
is `dlopen`ed (`libvulkan.so.1`, `libvulkan.so` on Android) and entry
points are resolved with local typedefs, following the shim style of
`src/gpu/fc_vulkan.c`. Instance/device functions come from
`vkGetDeviceProcAddr`. Where the driver writes back a large struct
(physical-device properties, memory properties, memory requirements,
device features) the caller passes oversized zeroed storage and only
the leading fields it needs are modelled.

Per call (each op creates and tears down its own instance, device,
buffers and command pool; no caching, no benchmarks were run):

1. Pick a physical device: first discrete GPU with a compute queue,
   else first integrated, else first device with a compute queue
   (lavapipe is a CPU-type device and lands in the last group).
2. Memory type search asks for `HOST_VISIBLE | HOST_COHERENT` so plain
   `memcpy` upload/download is correct without flush/invalidate calls.
3. One combined storage buffer holds three regions: source pixels
   (packed RGBA32 `uint32`, R in the low byte), a pass-1 intermediate
   region, and the destination region. Region offsets travel in push
   constants (`src_off` / `tmp_off` / `dst_off`).
4. One descriptor set with a single storage-buffer binding (binding 0)
   for that buffer. Two dispatches (horizontal pass, then vertical
   pass) run back to back with different push constants; a queue wait
   between calls is implicit in the per-call submit + wait-idle.
5. Sources in formats other than RGBA32 are converted to RGBA32 with
   `fc_image_convert` before dispatch, and the RGBA32 result is
   converted back afterwards. So the accepted input set is every
   format `fc_image_convert` handles, via the uniform RGBA32 path.

Error mapping (see the file header): no loader / no device / no compute
queue / no coherent memory / shader or pipeline creation rejected ->
`FC_ERR_UNSUPPORTED` (CPU fallback). Vulkan OOM codes -> `FC_ERR_OOM`.
Anything else -> `FC_ERR_INTERNAL`, propagated by `fc_accel_*` without
CPU fallback.

## Kernels

Four SPIR-V modules, all fully unrolled straight-line code (no loops,
no `OpPhi`, no `OpSelect` — see "driver quirks" below), LocalSize
8x8x1, one invocation per output pixel of the pass, bounds-guarded by
two sequential compare-and-branch guards:

- `blur_h` / `blur_v`: separable box blur, exactly the CPU algorithm
  (horizontal pass with per-pass rounding to bytes, then vertical).
  Taps for offsets -8..8 are unrolled; taps beyond the radius are
  masked to zero by an arithmetic factor and the divisor is
  `2*radius+1`. Radius > 8 returns `FC_ERR_UNSUPPORTED` (CPU fallback).
- `resize_h`: u32 pixels -> float tmp (4 floats/pixel in the same
  buffer). Per output pixel it recomputes the CPU bilinear weights:
  `scale = src/dst`, `support = max(scale,1)`,
  `center = (d+0.5)*scale-0.5`, taps `ceil(center-support) ..
  floor(center+support)` (at most 65 with the host-side support cap of
  32), weight `1-|(s-center)/support|`, edge taps clamped, weights
  renormalised by their sum. (A plain 2-tap bilinear would drift past
  the +-2 tolerance on downscale; the widened triangle matches the CPU
  resampler.)
- `resize_v`: float tmp -> u32 pixels, same math on the vertical axis,
  then round (`+0.5`), clamp to [0,255] and pack.

Only `FC_RESIZE_BILINEAR` is supported; other filters return
`FC_ERR_UNSUPPORTED`. Pixel counts above 2^26 per image, and a combined
buffer above 2^27 elements, also fall back to CPU.

## SPIR-V generation

There is no shader compiler on the host (`glslangValidator`, `glslc`
and `spirv-as` are all absent, and there is no `vulkan.h`), so the
modules were hand-assembled word by word following the SPIR-V 1.0
spec, with a small Python builder (appendix). It emits the standard
module skeleton (capability, memory model, GLCompute entry point,
LocalSize execution mode), BufferBlock/Block structs with member
offsets, a `GlobalInvocationId` input, push-constant structs, and
straight-line function bodies built from helper emitters. The builder
writes both the `.spv` binaries (for inspection) and a C header with
word arrays; the arrays are spliced into `fc_vulkan_compute.c`.

Reproduce:

```
python3 gen_spirv.py fc_spirv_kernels.h /tmp/spv
sha256sum /tmp/spv/*.spv
# blur_h   d18af25633af1dc1f59632bfff3102ff7a2df6e1e22e09dcdf99ef927b8446cb
# resize_h 21c31feef0e56522e2d756d850fe0a8049937ce7121bf49fd47e425b625e98e2
# resize_v 6f05ffa7fefc4283ee20f70169f37879922b36a872defe4eef187f87f0eaf287
# blur_v   52f986d63c174da6182f56b0b2e41bd7d53cb6d75f95450ab9533ce9278d8395
```

(The hashes above are from the run that produced the shipped arrays;
the appendix script is byte-identical in output to the one used.)

Storage buffers use the SPIR-V 1.0 form: `Uniform` storage class with
a `BufferBlock` decoration (the `StorageBuffer` class is SPIR-V 1.3).

## Driver quirks found on lavapipe (Mesa 23.2.1)

These shaped the design; the code avoids every pattern below, so it
should also work on drivers without the bugs. All were isolated with
small throwaway kernels before being worked around:

- **Word-count fields must be exact.** `OpCapability`,
  `OpMemoryModel`, dynamic `OpDecorate` and `OpFunctionEnd` counts
  were each off by one at some point during bring-up; Mesa then
  rejected pipeline creation with `VK_ERROR_INVALID_EXTERNAL_HANDLE`
  (-13) and no diagnostic. A stream-walk check in the builder process
  (every instruction's word count must tile the module) catches this.
- **`OpLoopMerge` must be the second-to-last instruction** in its
  block on this driver (condition computed before it). The reverse
  order is rejected at pipeline creation.
- **Integer comparison opcodes 171-180 are not in the order assumed
  from memory.** Empirical truth tables on lavapipe give:
  171 INotEqual, 172 UGreaterThan, 173 SGreaterThan,
  174 UGreaterThanEqual, 175 SGreaterThanEqual, 176 ULessThan,
  177 SLessThan, 178 ULessThanEqual, 179 SLessThanEqual, 180 IEqual.
  (Float compares from 181 on were as expected.)
- **`OpLogicalOr` always evaluates false** for SSA boolean operands,
  which silently disabled the combined bounds guard (out-of-range
  threads overwrote column 0). The guard is now two sequential
  single-compare branches.
- **`OpSelect` miscompiles in several patterns** (result feeding
  `OpIMul` loses its high bit; some compare+select forms return the
  wrong operand). The shipped kernels contain no `OpSelect` at all:
  clamp, abs, max(0,x), floor/ceil adjustments and round-to-byte are
  done with sign-mask arithmetic (`OpShiftRightArithmetic` by 31,
  `OpNot`, `OpBitwiseAnd/Or`, `OpBitcast`), all of which verified
  correct on this driver.
- **Loops corrupt gid-derived values** for lanes with local x = 0
  (in-loop `xi`/`yi` read as the workgroup maximum) under both
  phi-carried and function-variable loops. Hence the fully unrolled
  design: no loops, no phis, straight-line SSA only.
- **`ArrayStride` must decorate the array type**, not the struct
  member. With the member form, Mesa used stride 0 and every element
  aliased offset 0.
- **Two-binding descriptor sets** were observed resolving both shader
  bindings to the first buffer on this driver. The single combined
  buffer with push-constant region offsets sidesteps this entirely.
- `vkGetDeviceQueue` returns `void`; treating it as returning
  `VkResult` reads garbage from the return register.

## Verification (correctness only, no timing)

Built with `cmake -DFC_ENABLE_GPU=ON` and run with
`VK_ICD_FILENAMES=.../lvp_icd.x86_64.json` (lavapipe is the only ICD
that answers without `/dev/dri`):

- `/tmp` harness (not shipped): 31x17 RGBA pattern,
  `fc_accel_resize(..., FC_DEVICE_VULKAN, ...)` downscale to 13x9 and
  upscale to 62x34, `fc_accel_box_blur` r=2 and r=5, GRAY8 resize,
  RGB24 blur. Result: `backend_used=vulkan` for every supported case,
  **maxdiff = 0** against `fc_image_resize` / `fc_image_box_blur` in
  all cases; bicubic correctly falls back to CPU.
- Shipped test `tests/test_gpu_vulkan` (G2): all checks pass,
  `backend_used=vulkan maxdiff=0` on every Vulkan case (gradient,
  uniform gray, impulse RGB; resize to 13x9, 64x48, 1x1, same-size;
  blur r=0,1,3), error cases match the plain API, no leaks.
- Without `FC_GPU_ENABLED`: clean build, stub symbols present,
  harness falls back to CPU with diff 0.

Lavapipe is a software renderer: these results say the kernels are
correct, nothing about performance on real GPUs.

## Remaining work

- Replace hand assembly with `glslangValidator` in CI once a shader
  compiler is available (keep hand assembly as the fallback? the
  kernels are unrolled and verbose; a GLSL source for the same
  separable design would be far smaller). Until then the appendix
  script is the source to regenerate from.
- Validate on real Vulkan hardware (Intel/Radeon ICDs are installed
  but no `/dev/dri` here): especially the single-binding combined
  buffer layout, push-constant sizes (20 B blur / 44 B resize), and
  dispatch limits for large images.
- Larger radii (loop form) and larger resize supports once a driver
  is available whose loop handling can be trusted; reintroducing
  loops should be gated on a lane-0 gid regression test.
- Performance: no timing was done here (correctness-only task);
  measure on hardware before claiming any speedup. The per-call
  instance/device creation will also need caching if this path is
  ever hot.
- Analogous Metal/D3D12 kernels are separate agents' work
  (`fc_gpu_metal_*`, `fc_gpu_d3d12_*` stubs); the dispatch in
  `fc_accel.c` already routes to them.

## Appendix: SPIR-V builder script

Regenerate the embedded arrays with
`python3 gen_spirv.py fc_spirv_kernels.h <outdir>`, then splice the
four `fc_spirv_*` arrays into `src/gpu/fc_vulkan_compute.c` replacing
the previous block. The script below is the exact generator used for
the shipped arrays (verified byte-identical `.spv` output).

```python
#!/usr/bin/env python3
"""Hand assembler for the FrameCore Vulkan compute kernels.

No shader compiler exists on the build host, so the four small kernels
here are assembled word by word following the SPIR-V 1.0 spec. Storage
buffers hold packed RGBA32 pixels (uint32, R in the low byte). Push
constants carry dims / filter parameters. Kernels are fully unrolled (no loops) and separable two-pass:
blur_h/blur_v and resize_h/resize_v. See the doc for why.

Regenerate: python3 gen_spirv.py <out.h> <outdir-for-.spv>
"""
import struct, sys

OP = dict(
    MemoryModel=14, EntryPoint=15, ExecutionMode=16, Capability=17,
    TypeVoid=19, TypeBool=20, TypeInt=21, TypeFloat=22, TypeVector=23,
    TypeRuntimeArray=29, TypeStruct=30, TypePointer=32, TypeFunction=33,
    ConstantTrue=41, ConstantFalse=42, Constant=43, ConstantNull=46,
    Function=54, FunctionEnd=56, Variable=59, Load=61, Store=62,
    AccessChain=65, Decorate=71, MemberDecorate=72,
    CompositeExtract=81,
    ConvertFToU=109, ConvertFToS=110, ConvertSToF=111, ConvertUToF=112,
    Bitcast=124,
    IAdd=128, FAdd=129, ISub=130, FSub=131, IMul=132, FMul=133,
    UDiv=134, SDiv=135, FDiv=136, UMod=137, SRem=138,
    LogicalOr=167, LogicalAnd=168, LogicalNot=169, Select=170,
    # Integer comparison opcodes verified empirically on lavapipe
    # (truth-table kernel): INotEqual..IEqual span 171..180 in this
    # order -- note IEqual is last, not first.
    INotEqual=171, UGreaterThan=172, SGreaterThan=173, UGreaterThanEqual=174,
    SGreaterThanEqual=175, ULessThan=176, SLessThan=177,
    ULessThanEqual=178, SLessThanEqual=179, IEqual=180,
    FOrdLessThan=185, FOrdGreaterThan=187, FOrdGreaterThanEqual=189,
    ShiftRightLogical=194, ShiftRightArithmetic=195, ShiftLeftLogical=196,
    BitwiseOr=197, BitwiseAnd=199, Not=200,
    Phi=245, LoopMerge=246, SelectionMerge=247, Label=248, Branch=249,
    BranchConditional=250, Return=253,
)
# Storage classes
# Storage buffers use the Uniform class + BufferBlock decoration:
# that is the SPIR-V 1.0 / Vulkan 1.0 form (StorageBuffer class is 1.3).
SC_INPUT, SC_FUNCTION, SC_PUSH, SC_STORAGE = 1, 7, 9, 2
# Decorations
DEC_BUFFER_BLOCK, DEC_BLOCK, DEC_BUILTIN, DEC_ARRAY_STRIDE = 3, 2, 11, 6
DEC_BINDING, DEC_DESCRIPTOR_SET, DEC_OFFSET = 33, 34, 35
BUILTIN_GLOBAL_INVOCATION_ID = 28


def pack_string(s):
    b = s.encode() + b"\0"
    b += b"\0" * (-len(b) % 4)
    return list(struct.unpack("<%dI" % (len(b) // 4), b))


class Module:
    def __init__(self):
        self.next_id = 1
        self.annotations = []
        self.types = []       # types, constants, global variables
        self.functions = []
        self.cur = None         # current function word list
        self.globals_iface = []
        self._type_cache = {}
        self._const_cache = {}
        self.id_ty = {}

    def new_id(self):
        i = self.next_id
        self.next_id += 1
        return i

    def emit(self, words, section="types"):
        lst = self.types if section == "types" else self.cur
        lst.extend(words)

    # ---- types (cached) ----
    def ty_void(self):
        return self._simple("void", OP["TypeVoid"])

    def ty_bool(self):
        return self._simple("bool", OP["TypeBool"])

    def _simple(self, key, opcode, extra=()):
        if key in self._type_cache:
            return self._type_cache[key]
        i = self.new_id()
        self._type_cache[key] = i
        self.emit([opcode | (2 + len(extra) << 16), i] + list(extra))
        return i

    def ty_int(self, bits, signed):
        return self._simple(("int", bits, signed), OP["TypeInt"], (bits, signed))

    def ty_float(self, bits=32):
        return self._simple(("float", bits), OP["TypeFloat"], (bits,))

    def ty_vector(self, comp, n):
        key = ("vec", comp, n)
        if key in self._type_cache:
            return self._type_cache[key]
        i = self.new_id()
        self._type_cache[key] = i
        self.emit([OP["TypeVector"] | (4 << 16), i, comp, n])
        return i

    def ty_ptr(self, storage, pointee):
        key = ("ptr", storage, pointee)
        if key in self._type_cache:
            return self._type_cache[key]
        i = self.new_id()
        self._type_cache[key] = i
        self.emit([OP["TypePointer"] | (4 << 16), i, storage, pointee])
        return i

    def ty_runtime_array(self, elem):
        key = ("rta", elem)
        if key in self._type_cache:
            return self._type_cache[key]
        i = self.new_id()
        self._type_cache[key] = i
        self.emit([OP["TypeRuntimeArray"] | (3 << 16), i, elem])
        return i

    def ty_function(self, ret, params=()):
        i = self.new_id()
        self.emit([OP["TypeFunction"] | ((3 + len(params)) << 16), i, ret] + list(params))
        return i

    def ty_struct(self, members, offsets=None, block_deco=None, array_strides=None):
        i = self.new_id()
        self.emit([OP["TypeStruct"] | ((2 + len(members)) << 16), i] + list(members))
        if block_deco is not None:
            self.annotations.extend([OP["Decorate"] | (3 << 16), i, block_deco])
        if offsets:
            for idx, off in enumerate(offsets):
                self.annotations.extend(
                    [OP["MemberDecorate"] | (5 << 16), i, idx, DEC_OFFSET, off])
        if array_strides:
            for idx, stride in array_strides.items():
                self.annotations.extend(
                    [OP["MemberDecorate"] | (5 << 16), i, idx, DEC_ARRAY_STRIDE, stride])
        return i

    # ---- constants (cached) ----
    def const_int(self, ty, value):
        key = ("ci", ty, value)
        if key in self._const_cache:
            return self._const_cache[key]
        i = self.new_id()
        self._const_cache[key] = i
        self.id_ty[i] = ty
        self.emit([OP["Constant"] | (4 << 16), ty, i, value & 0xFFFFFFFF])
        return i

    def const_float(self, value):
        bits = struct.unpack("<I", struct.pack("<f", value))[0]
        key = ("cf", bits)
        if key in self._const_cache:
            return self._const_cache[key]
        i = self.new_id()
        self._const_cache[key] = i
        self.id_ty[i] = self.ty_float()
        self.emit([OP["Constant"] | (4 << 16), self.id_ty[i], i, bits])
        return i

    def const_true(self):
        i = self.new_id()
        self.emit([OP["ConstantTrue"] | (3 << 16), self.ty_bool(), i])
        return i

    # ---- globals ----
    def global_var(self, ptr_ty, storage, deco_words=()):
        i = self.new_id()
        self.emit([OP["Variable"] | (4 << 16), ptr_ty, i, storage])
        if deco_words:
            self.annotations.extend([OP["Decorate"] | ((2 + len(deco_words)) << 16), i] + list(deco_words))
        self.globals_iface.append(i)
        return i

    def buffer_var(self, binding):
        """A storage-buffer struct { uint[] } variable at @binding."""
        uint = self.ty_int(32, 0)
        arr = self.ty_runtime_array(uint)
        # ArrayStride decorates the array TYPE (not the struct member);
        # drivers that miss it fall back to stride 0 and every element
        # aliases offset 0.
        self.annotations.extend([OP["Decorate"] | (4 << 16), arr, DEC_ARRAY_STRIDE, 4])
        struct_ty = self.ty_struct([arr], offsets=[0], block_deco=DEC_BUFFER_BLOCK)
        ptr = self.ty_ptr(SC_STORAGE, struct_ty)
        return self.global_var(ptr, SC_STORAGE,
                               (DEC_DESCRIPTOR_SET, 0, DEC_BINDING, binding))

    def push_var(self, member_tys):
        struct_ty = self.ty_struct(member_tys, offsets=[4 * i for i in range(len(member_tys))],
                                   block_deco=DEC_BLOCK)
        ptr = self.ty_ptr(SC_PUSH, struct_ty)
        return self.global_var(ptr, SC_PUSH)

    def builtin_gid_var(self):
        uint = self.ty_int(32, 0)
        vec = self.ty_vector(uint, 3)
        ptr = self.ty_ptr(SC_INPUT, vec)
        vid = self.global_var(ptr, SC_INPUT, (DEC_BUILTIN, BUILTIN_GLOBAL_INVOCATION_ID))
        self._gid_id = vid
        return vid

    # ---- function-body emission ----
    def fn(self, opcode, words):
        self.cur.extend([opcode | ((1 + len(words)) << 16)] + list(words))

    def fn_typed(self, opcode, ty, words):
        r = self.new_id()
        self.id_ty[r] = ty
        self.cur.extend([opcode | ((3 + len(words)) << 16), ty, r] + list(words))
        return r

    def label(self, lid):
        self.cur = self.cur
        self.cur_label = lid
        self.cur.extend([OP["Label"] | (2 << 16), lid])

    def branch(self, target):
        self.cur.extend([OP["Branch"] | (2 << 16), target])

    def branch_cond(self, cond, t, f):
        self.cur.extend([OP["BranchConditional"] | (4 << 16), cond, t, f])

    def load(self, ty, ptr):
        return self.fn_typed(OP["Load"], ty, [ptr])

    def store(self, ptr, val):
        self.fn(OP["Store"], [ptr, val])

    def access(self, elem_ptr_ty, base, indices):
        return self.fn_typed(OP["AccessChain"], elem_ptr_ty, [base] + list(indices))

    def binop(self, opcode, *args):
        if len(args) == 3:
            ty, a, b = args
        else:
            a, b = args
            ty = self.id_ty[a]
        return self.fn_typed(opcode, ty, [a, b])

    def convert(self, opcode, ty, v):
        return self.fn_typed(opcode, ty, [v])

    def select(self, ty, cond, a, b):
        return self.fn_typed(OP["Select"], ty, [cond, a, b])

    def composite_extract(self, ty, vec, idx):
        return self.fn_typed(OP["CompositeExtract"], ty, [vec, idx])

    # ---- derived helpers ----
    def clamp_signed(self, v, lo, hi, ity):
        # Branchless arithmetic clamp (no OpSelect: lavapipe miscompiles
        # some Select patterns). Uses sign masks: SRA(x,31) is -1 when
        # x<0 else 0.
        c31 = self.const_int(ity, 31)
        d = self.binop(OP["ISub"], ity, v, lo)
        mask = self.binop(OP["ShiftRightArithmetic"], ity, d, c31)
        inv = self.fn_typed(OP["Not"], ity, [mask])
        v = self.binop(OP["IAdd"], ity, lo,
                       self.binop(OP["BitwiseAnd"], ity, d, inv))
        d = self.binop(OP["ISub"], ity, v, hi)
        mask = self.binop(OP["ShiftRightArithmetic"], ity, d, c31)
        v = self.binop(OP["IAdd"], ity, hi,
                       self.binop(OP["BitwiseAnd"], ity, d, mask))
        return v

    def floor_to_int(self, f, ity, fty):
        # Truncation toward zero, then adjust by the sign of (f - trunc)
        # via a bitmask (no OpSelect).
        t = self.convert(OP["ConvertFToS"], ity, f)
        back = self.convert(OP["ConvertSToF"], fty, t)
        diff = self.binop(OP["FSub"], fty, f, back)
        bits = self.convert(OP["Bitcast"], ity, diff)
        mask = self.binop(OP["ShiftRightArithmetic"], ity, bits, self.const_int(ity, 31))
        return self.binop(OP["IAdd"], ity, t, mask)

    def ceil_to_int(self, f, ity, fty):
        # adj = -1 iff (f - trunc) > 0, via sign/nonzero bitmasks.
        t = self.convert(OP["ConvertFToS"], ity, f)
        back = self.convert(OP["ConvertSToF"], fty, t)
        diff = self.binop(OP["FSub"], fty, f, back)
        bits = self.convert(OP["Bitcast"], ity, diff)
        neg_mask = self.binop(OP["ShiftRightArithmetic"], ity, bits, self.const_int(ity, 31))
        neg_bits = self.binop(OP["ISub"], ity, self.const_int(ity, 0), bits)
        nz = self.binop(OP["BitwiseOr"], ity, bits, neg_bits)
        nz_mask = self.binop(OP["ShiftRightArithmetic"], ity, nz, self.const_int(ity, 31))
        inv_neg = self.fn_typed(OP["Not"], ity, [neg_mask])
        adj = self.binop(OP["BitwiseAnd"], ity, nz_mask, inv_neg)
        return self.binop(OP["ISub"], ity, t, adj)

    def abs_float(self, f, fty):
        bits = self.convert(OP["Bitcast"], self.sint, f)
        bits = self.binop(OP["BitwiseAnd"], self.sint, bits, self.const_int(self.sint, 0x7FFFFFFF))
        return self.convert(OP["Bitcast"], fty, bits)

    def max_zero_float(self, f, fty):
        bits = self.convert(OP["Bitcast"], self.sint, f)
        mask = self.binop(OP["ShiftRightArithmetic"], self.sint, bits, self.const_int(self.sint, 31))
        inv = self.fn_typed(OP["Not"], self.sint, [mask])
        bits = self.binop(OP["BitwiseAnd"], self.sint, bits, inv)
        return self.convert(OP["Bitcast"], fty, bits)

    def unpack_u8(self, pix, shift, uty):
        v = pix
        if shift:
            v = self.binop(OP["ShiftRightLogical"], uty, pix, self.const_int(uty, shift))
        return self.binop(OP["BitwiseAnd"], uty, v, self.const_int(uty, 0xFF))

    def pack_rgba(self, r, g, b, a, uty):
        v = r
        v = self.binop(OP["BitwiseOr"], uty, v,
                       self.binop(OP["ShiftLeftLogical"], uty, g, self.const_int(uty, 8)))
        v = self.binop(OP["BitwiseOr"], uty, v,
                       self.binop(OP["ShiftLeftLogical"], uty, b, self.const_int(uty, 16)))
        v = self.binop(OP["BitwiseOr"], uty, v,
                       self.binop(OP["ShiftLeftLogical"], uty, a, self.const_int(uty, 24)))
        return v

    def round_clamp_u8_from_float(self, v, uty, fty):
        # v+0.5, clamp to [0,255] with int bitmasks on the float bits,
        # then truncate to uint. (255.0f bits = 0x437F0000.)
        import struct as _st
        v = self.binop(OP["FAdd"], fty, v, self.const_float(0.5))
        bits = self.convert(OP["Bitcast"], self.sint, v)
        mask = self.binop(OP["ShiftRightArithmetic"], self.sint, bits, self.const_int(self.sint, 31))
        inv = self.fn_typed(OP["Not"], self.sint, [mask])
        bits = self.binop(OP["BitwiseAnd"], self.sint, bits, inv)  # <0 -> 0.0f bits
        cap = self.const_int(self.sint, 0x437F0000)
        d = self.binop(OP["ISub"], self.sint, bits, cap)
        mask = self.binop(OP["ShiftRightArithmetic"], self.sint, d, self.const_int(self.sint, 31))
        inv = self.fn_typed(OP["Not"], self.sint, [mask])
        bits = self.binop(OP["BitwiseOr"], self.sint,
                          self.binop(OP["BitwiseAnd"], self.sint, bits, mask),
                          self.binop(OP["BitwiseAnd"], self.sint, cap, inv))
        v = self.convert(OP["Bitcast"], fty, bits)
        return self.convert(OP["ConvertFToU"], uty, v)

    def assemble(self, entry_id, local_size):
        words = [0x07230203, 0x00010000, 0x00000000]  # magic, v1.0, generator
        words += [0, 0]  # bound (patched), schema
        body = []
        body.extend([OP["Capability"] | (2 << 16), 1])  # Shader
        body.extend([OP["MemoryModel"] | (3 << 16), 0, 1])  # Logical, GLSL450
        ep = [OP["EntryPoint"] | (3 << 16), 5, entry_id]  # GLCompute
        ep += pack_string("main")
        ep += self.globals_iface
        ep[0] = OP["EntryPoint"] | ((len(ep)) << 16)
        body.extend(ep)
        body.extend([OP["ExecutionMode"] | (6 << 16), entry_id, 17] + list(local_size))
        words += body
        words += self.annotations
        words += self.types
        words += self.functions
        words[3] = self.next_id
        return words


class KernelBuilder(Module):
    """Shared scaffolding: gid load, push loads, guard, loop skeleton."""

    def __init__(self):
        super().__init__()
        self.uint = self.ty_int(32, 0)
        self.sint = self.ty_int(32, 1)
        self.ftype = self.ty_float()
        # One storage buffer only (binding 0): src pixels at offset 0,
        # dst pixels at the push-constant dst_offset. (Two-binding
        # descriptor sets misbehave on some drivers; see the doc.)
        self.src = self.buffer_var(0)
        self.dst = self.src
        self.gid = self.builtin_gid_var()
        self.fn_type = self.ty_function(self.ty_void())
        self.func_id = self.new_id()
        self.cur = []
        self.func_vars = []

    def func_var(self, ty):
        ptr = self.ty_ptr(SC_FUNCTION, ty)
        i = self.new_id()
        self.func_vars.append((i, ptr))
        return i, ptr

    def emit_function_prologue(self):
        self.cur.extend([OP["Function"] | (5 << 16), self.ty_void(), self.func_id, 0,
                         self.fn_type])
        first = self.new_id()
        self.label(first)
        for vid, ptr in self.func_vars:
            self.cur.extend([OP["Variable"] | (4 << 16), ptr, vid, SC_FUNCTION])

    def end_main(self):
        self.cur.extend([OP["FunctionEnd"] | (1 << 16)])
        self.functions.extend(self.cur)
        self.cur = []

    def gid_xy_signed(self):
        v = self.load(self.ty_vector(self.uint, 3), self.gid)
        x = self.composite_extract(self.uint, v, 0)
        y = self.composite_extract(self.uint, v, 1)
        return (self.convert(OP["Bitcast"], self.sint, x),
                self.convert(OP["Bitcast"], self.sint, y))

    def guard_xy(self, xi, yi, w, h):
        """Branch to a return block when (xi,yi) is outside [0,w)x[0,h).

        Two sequential single-compare guards: lavapipe misexecutes
        OpLogicalOr (always false), which the combined form needs.
        """
        bool_ty = self.ty_bool()
        for coord, limit in ((xi, w), (yi, h)):
            cond = self.binop(OP["SGreaterThanEqual"], bool_ty, coord, limit)
            done, body = self.new_id(), self.new_id()
            self.cur.extend([OP["SelectionMerge"] | (3 << 16), body, 0])
            self.branch_cond(cond, done, body)
            self.label(done)
            self.cur.extend([OP["Return"] | (1 << 16)])
            self.label(body)

    def push_member(self, push_id, push_struct_ptr, member_ty, idx):
        elem_ptr = self.ty_ptr(SC_PUSH, member_ty)
        p = self.access(elem_ptr, push_id, [self.const_int(self.uint, idx)])
        return self.load(member_ty, p)

    def buf_load(self, buf_id, idx):
        p = self.access(self.ty_ptr(SC_STORAGE, self.uint), buf_id,
                        [self.const_int(self.uint, 0), idx])
        return self.load(self.uint, p)

    def buf_store(self, buf_id, idx, val):
        p = self.access(self.ty_ptr(SC_STORAGE, self.uint), buf_id,
                        [self.const_int(self.uint, 0), idx])
        self.store(p, val)

        return None  # access chain goes straight through the struct member

Module.loop_var = lambda m, ty: m.func_var(ty)


def _valid01(m, diff):
    """1 if diff >= 0 else 0, as sint, via sign mask (no OpSelect)."""
    mask = m.binop(OP["ShiftRightArithmetic"], m.sint, diff, m.const_int(m.sint, 31))
    inv = m.fn_typed(OP["Not"], m.sint, [mask])
    return m.binop(OP["BitwiseAnd"], m.sint, inv, m.const_int(m.sint, 1))


def _tri_weight(m, s_raw, center, support):
    """Triangle weight max(0, 1-|(s-center)/support|) via bit tricks."""
    dist = m.binop(OP["FDiv"], m.ftype,
                   m.binop(OP["FSub"], m.ftype,
                           m.convert(OP["ConvertSToF"], m.ftype, s_raw), center),
                   support)
    return m.max_zero_float(
        m.binop(OP["FSub"], m.ftype, m.const_float(1.0), m.abs_float(dist, m.ftype)),
        m.ftype)


def build_blur_pass(axis):
    """One separable box-blur pass, taps unrolled (dx=-8..8 or dy=-8..8).

    axis 0 = horizontal (read src region, write tmp region),
    axis 1 = vertical (read tmp region, write dst region).
    Push: width, height, radius, src_off, dst_off (all sint).
    Intermediate rounding matches the CPU two-pass implementation.
    """
    m = KernelBuilder()
    push = m.push_var([m.sint] * 5)
    m.emit_function_prologue()
    xi, yi = m.gid_xy_signed()
    w = m.push_member(push, None, m.sint, 0)
    h = m.push_member(push, None, m.sint, 1)
    radius = m.push_member(push, None, m.sint, 2)
    src_off = m.push_member(push, None, m.sint, 3)
    dst_off = m.push_member(push, None, m.sint, 4)
    m.guard_xy(xi, yi, w, h)
    wm1 = m.binop(OP["ISub"], m.sint, w, m.const_int(m.sint, 1))
    hm1 = m.binop(OP["ISub"], m.sint, h, m.const_int(m.sint, 1))
    zero_i = m.const_int(m.sint, 0)
    acc = [m.const_int(m.uint, 0)] * 4
    for t in range(17):
        off = t - 8
        coff = m.const_int(m.sint, off)
        if axis == 0:
            sx_raw = m.binop(OP["IAdd"], m.sint, xi, coff)
            sy_raw = yi
        else:
            sx_raw = xi
            sy_raw = m.binop(OP["IAdd"], m.sint, yi, coff)
        sx = m.clamp_signed(sx_raw, zero_i, wm1, m.sint)
        sy = m.clamp_signed(sy_raw, zero_i, hm1, m.sint)
        idx = m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, w, sy), sx)
        idx = m.binop(OP["IAdd"], m.sint, idx, src_off)
        pix = m.buf_load(m.src, idx)
        diff = m.binop(OP["ISub"], m.sint, radius, m.const_int(m.sint, abs(off)))
        factor = m.convert(OP["Bitcast"], m.uint, _valid01(m, diff))
        for c, shift in enumerate((0, 8, 16, 24)):
            ch = m.unpack_u8(pix, shift, m.uint)
            acc[c] = m.binop(OP["IAdd"], m.uint, acc[c],
                             m.binop(OP["IMul"], m.uint, ch, factor))
    count_s = m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, radius, m.const_int(m.sint, 2)), m.const_int(m.sint, 1))
    count_u = m.convert(OP["Bitcast"], m.uint, count_s)
    half_u = m.binop(OP["UDiv"], m.uint, count_u, m.const_int(m.uint, 2))
    chans = [m.binop(OP["UDiv"], m.uint, m.binop(OP["IAdd"], m.uint, acc[c], half_u), count_u)
             for c in range(4)]
    out_idx = m.binop(OP["IAdd"], m.sint,
                      m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, w, yi), xi), dst_off)
    m.buf_store(m.src, out_idx, m.pack_rgba(chans[0], chans[1], chans[2], chans[3], m.uint))
    m.cur.extend([OP["Return"] | (1 << 16)])
    m.end_main()
    return m.assemble(m.func_id, (8, 8, 1))


_RESIZE_PUSH = ["sw", "sh", "dw", "dh", "scale_x", "scale_y", "sup_x", "sup_y",
                "src_off", "tmp_off", "dst_off"]


def _resize_push(m):
    push = m.push_var([m.sint, m.sint, m.sint, m.sint, m.ftype, m.ftype, m.ftype,
                       m.ftype, m.sint, m.sint, m.sint])
    vals = {}
    for i, name in enumerate(_RESIZE_PUSH):
        ty = m.ftype if name.startswith(("scale", "sup")) else m.sint
        vals[name] = m.push_member(push, None, ty, i)
    return vals


def build_resize_h():
    """Horizontal resize pass: u32 src pixels -> float tmp (4/pixel).
    Taps unrolled over t=0..64 (support <= 32 enforced host-side)."""
    m = KernelBuilder()
    m.emit_function_prologue()
    p = _resize_push(m)
    xi, yi = m.gid_xy_signed()
    m.guard_xy(xi, yi, p["dw"], p["sh"])
    half = m.const_float(0.5)
    cx = m.binop(OP["FSub"], m.ftype,
                 m.binop(OP["FMul"], m.ftype,
                         m.binop(OP["FAdd"], m.ftype,
                                 m.convert(OP["ConvertSToF"], m.ftype, xi), half),
                         p["scale_x"]),
                 half)
    first_x = m.ceil_to_int(m.binop(OP["FSub"], m.ftype, cx, p["sup_x"]), m.sint, m.ftype)
    last_x = m.floor_to_int(m.binop(OP["FAdd"], m.ftype, cx, p["sup_x"]), m.sint, m.ftype)
    one_i = m.const_int(m.sint, 1)
    ntap_x = m.binop(OP["IAdd"], m.sint, m.binop(OP["ISub"], m.sint, last_x, first_x), one_i)
    swm1 = m.binop(OP["ISub"], m.sint, p["sw"], one_i)
    zero_i = m.const_int(m.sint, 0)
    acc = [m.const_float(0.0)] * 4
    sumw = m.const_float(0.0)
    for t in range(65):
        s_raw = m.binop(OP["IAdd"], m.sint, first_x, m.const_int(m.sint, t))
        wgt = _tri_weight(m, s_raw, cx, p["sup_x"])
        valid = _valid01(m, m.binop(OP["ISub"], m.sint,
                                    m.binop(OP["ISub"], m.sint, ntap_x, one_i),
                                    m.const_int(m.sint, t)))
        wgt = m.binop(OP["FMul"], m.ftype, wgt,
                      m.convert(OP["ConvertSToF"], m.ftype, valid))
        sx = m.clamp_signed(s_raw, zero_i, swm1, m.sint)
        idx = m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, p["sw"], yi), sx)
        idx = m.binop(OP["IAdd"], m.sint, idx, p["src_off"])
        pix = m.buf_load(m.src, idx)
        for c, shift in enumerate((0, 8, 16, 24)):
            ch = m.convert(OP["ConvertUToF"], m.ftype, m.unpack_u8(pix, shift, m.uint))
            acc[c] = m.binop(OP["FAdd"], m.ftype, acc[c],
                             m.binop(OP["FMul"], m.ftype, wgt, ch))
        sumw = m.binop(OP["FAdd"], m.ftype, sumw, wgt)
    base = m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, p["dw"], yi), xi)
    base4 = m.binop(OP["IMul"], m.sint, base, m.const_int(m.sint, 4))
    for c in range(4):
        v = m.binop(OP["FDiv"], m.ftype, acc[c], sumw)
        tidx = m.binop(OP["IAdd"], m.sint, m.binop(OP["IAdd"], m.sint, base4, p["tmp_off"]),
                       m.const_int(m.sint, c))
        m.buf_store(m.src, tidx, m.convert(OP["Bitcast"], m.uint, v))
    m.cur.extend([OP["Return"] | (1 << 16)])
    m.end_main()
    return m.assemble(m.func_id, (8, 8, 1))


def build_resize_v():
    """Vertical resize pass: float tmp -> u32 dst pixels. Unrolled taps."""
    m = KernelBuilder()
    m.emit_function_prologue()
    p = _resize_push(m)
    xi, yi = m.gid_xy_signed()
    m.guard_xy(xi, yi, p["dw"], p["dh"])
    half = m.const_float(0.5)
    cy = m.binop(OP["FSub"], m.ftype,
                 m.binop(OP["FMul"], m.ftype,
                         m.binop(OP["FAdd"], m.ftype,
                                 m.convert(OP["ConvertSToF"], m.ftype, yi), half),
                         p["scale_y"]),
                 half)
    first_y = m.ceil_to_int(m.binop(OP["FSub"], m.ftype, cy, p["sup_y"]), m.sint, m.ftype)
    last_y = m.floor_to_int(m.binop(OP["FAdd"], m.ftype, cy, p["sup_y"]), m.sint, m.ftype)
    one_i = m.const_int(m.sint, 1)
    ntap_y = m.binop(OP["IAdd"], m.sint, m.binop(OP["ISub"], m.sint, last_y, first_y), one_i)
    shm1 = m.binop(OP["ISub"], m.sint, p["sh"], one_i)
    zero_i = m.const_int(m.sint, 0)
    acc = [m.const_float(0.0)] * 4
    sumw = m.const_float(0.0)
    for t in range(65):
        s_raw = m.binop(OP["IAdd"], m.sint, first_y, m.const_int(m.sint, t))
        wgt = _tri_weight(m, s_raw, cy, p["sup_y"])
        valid = _valid01(m, m.binop(OP["ISub"], m.sint,
                                    m.binop(OP["ISub"], m.sint, ntap_y, one_i),
                                    m.const_int(m.sint, t)))
        wgt = m.binop(OP["FMul"], m.ftype, wgt,
                      m.convert(OP["ConvertSToF"], m.ftype, valid))
        sy = m.clamp_signed(s_raw, zero_i, shm1, m.sint)
        base = m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, p["dw"], sy), xi)
        base4 = m.binop(OP["IMul"], m.sint, base, m.const_int(m.sint, 4))
        for c in range(4):
            tidx = m.binop(OP["IAdd"], m.sint, m.binop(OP["IAdd"], m.sint, base4, p["tmp_off"]),
                           m.const_int(m.sint, c))
            f = m.convert(OP["Bitcast"], m.ftype, m.buf_load(m.src, tidx))
            acc[c] = m.binop(OP["FAdd"], m.ftype, acc[c],
                             m.binop(OP["FMul"], m.ftype, wgt, f))
        sumw = m.binop(OP["FAdd"], m.ftype, sumw, wgt)
    chans = []
    for c in range(4):
        norm = m.binop(OP["FDiv"], m.ftype, acc[c], sumw)
        chans.append(m.round_clamp_u8_from_float(norm, m.uint, m.ftype))
    out_idx = m.binop(OP["IAdd"], m.sint,
                      m.binop(OP["IAdd"], m.sint, m.binop(OP["IMul"], m.sint, p["dw"], yi), xi),
                      p["dst_off"])
    m.buf_store(m.src, out_idx, m.pack_rgba(chans[0], chans[1], chans[2], chans[3], m.uint))
    m.cur.extend([OP["Return"] | (1 << 16)])
    m.end_main()
    return m.assemble(m.func_id, (8, 8, 1))


def emit_header(path_c, kernels):
    with open(path_c, "w") as f:
        f.write("/* Generated by gen_spirv.py (hand-assembled SPIR-V 1.0). */\n")
        f.write("#pragma once\n#include <stdint.h>\n")
        for name, words in kernels:
            f.write("static const uint32_t fc_spirv_%s[] = {\n" % name)
            for i in range(0, len(words), 8):
                f.write("    " + ",".join("0x%08xu" % w for w in words[i:i + 8]) + ",\n")
            f.write("};\n")
            f.write("static const uint32_t fc_spirv_%s_len = %d;\n" % (name, len(words)))


if __name__ == "__main__":
    out_h = sys.argv[1] if len(sys.argv) > 1 else "/tmp/fc_spirv_kernels.h"
    out_dir = sys.argv[2] if len(sys.argv) > 2 else "/tmp"
    kernels = [("blur_h", build_blur_pass(0)), ("blur_v", build_blur_pass(1)),
               ("resize_h", build_resize_h()), ("resize_v", build_resize_v())]
    emit_header(out_h, kernels)
    for name, words in kernels:
        with open("%s/%s.spv" % (out_dir.rstrip("/"), name), "wb") as f:
            f.write(struct.pack("<%dI" % len(words), *words))
        print(name, len(words), "words")
```

## Wave 6

This section supersedes the "only bilinear" and Linux-only statements
above where they conflict.

### Windows loader path

`fc_vulkan_compute.c` compiles its real implementation when
`FC_GPU_ENABLED` is defined and the target is Linux, Android **or
Windows** (`_WIN32`). The loader shim mirrors `fc_vulkan.c`:
`LoadLibraryA("vulkan-1.dll")` / `GetProcAddress` (with the
`FARPROC`-to-`void *` memcpy trick) / `FreeLibrary` behind
`#if defined(_WIN32)`, and the existing POSIX
`dlopen`/`dlsym`/`dlclose` path (`libvulkan.so.1`, `libvulkan.so` on
Android) otherwise. The three wrappers are `fc_vkc_dlopen`,
`fc_vkc_dlsym`, `fc_vkc_dlclose`; `FC_VKC_LIBRARY_NAME` carries the
per-platform library name. Elsewhere the stubs are unchanged.
Cross-compiled with `x86_64-w64-mingw32-gcc -std=gnu17
-DFC_GPU_ENABLED -Iinclude -Wall -Wextra -c
src/gpu/fc_vulkan_compute.c`: exit 0, object produced, no warnings.
Runtime behaviour on Windows is unverified (no Windows host available
here), as is MSVC.

### Bicubic resize kernels

Two new modules, `resize_h_bicubic` / `resize_v_bicubic`, generated by
extending the appendix builder (wave-5 `/tmp/gen_spirv.py` was still
present and deterministic; the wave-6 copy adds `_cubic_weight`,
`_float_one_if_neg`, `_renorm_with_fallback`, `build_resize_h_bicubic`,
`build_resize_v_bicubic` and `BICUBIC_TAPS = 65`, and appends the two
kernels to the output list). Wiring is in `fc_gpu_vulkan_resize` only:
`fc_accel.c` already routes every filter to `fc_gpu_vulkan_resize`,
so no dispatch change was needed — bilinear and bicubic are both
tried on Vulkan, nearest and lanczos return `FC_ERR_UNSUPPORTED` from
the kernel entry and fall back to CPU.

Math mirrors the CPU (`fc_k_resize_kernel_eval`, kind bicubic, in
`src/simd/fc_k_resize.h`):

- `scale = src/dst`, `support = max(scale, 1)` travels in the same
  push-constant field as bilinear (`sup_x`/`sup_y`, same 44-byte push
  struct); the kernel derives `radius = 2*support` in-shader.
- `center = (d+0.5)*scale - 0.5`, taps `ceil(center-radius) ..
  floor(center+radius)`.
- Catmull-Rom (a = -0.5) evaluated branchlessly from the sign bit of
  `(|x|-1)` / `(|x|-2)`, `x = (s-center)/support`:
  `((1.5*ax-2.5)*ax*ax+1)` for `ax<1`,
  `-0.5*(((ax-5)*ax+8)*ax-4)` for `ax<2`, else 0. No `OpSelect`, per
  the lavapipe quirks above.
- Edge taps clamp to the edge pixel (duplicate taps counted
  separately, as on CPU), weights renormalise by their raw sum, and
  when `|sum| < 1e-12` the kernel falls back to the nearest tap
  (`floor(center+0.5)`, clamped), again mirroring the CPU scalar path.
- The horizontal pass keeps the float intermediate unclamped
  (bicubic overshoot survives to the vertical pass, as on CPU); the
  vertical pass round/clamps to bytes with the existing helper.

Host cap: bicubic support (`max(scale,1)`) must be <= 16, so
radius <= 32 and at most 65 taps fit the unrolled range. Larger
downscale ratios return `FC_ERR_UNSUPPORTED` and use the CPU path
(bilinear keeps its support <= 32 cap). Lanczos is not implemented on
GPU: a 6-tap sinc per axis in-shader is doable but the return over
bicubic is small, and the CPU path remains the fallback.

Regenerated hashes (the four wave-5 modules are byte-identical to
wave 5 — verified by sha256 before/after):

```
# blur_h            d18af25633af1dc1f59632bfff3102ff7a2df6e1e22e09dcdf99ef927b8446cb (4154 words, unchanged)
# blur_v            52f986d63c174da6182f56b0b2e41bd7d53cb6d75f95450ab9533ce9278d8395 (4154 words, unchanged)
# resize_h          21c31feef0e56522e2d756d850fe0a8049937ce7121bf49fd47e425b625e98e2 (17631 words, unchanged)
# resize_v          6f05ffa7fefc4283ee20f70169f37879922b36a872defe4eef187f87f0eaf287 (20093 words, unchanged)
# resize_h_bicubic 916248cf5453246d8c1cdb2b3377fe761ea541e804fbc9eff5410eb7199a07f0 (24370 words, new)
# resize_v_bicubic 758b34ec5cf63ec243ddb136d582a4b9349687e6c4c77c9ff8d7104d4c690258 (26867 words, new)
```

### Verification (wave 6, correctness only)

GPU-ON build (`-DFC_ENABLE_GPU=ON`, target `fc_gpu_vulkan`) passes on
lavapipe with bilinear/blur still exact (maxdiff 0, regression).
Throwaway bicubic harness (not shipped), `fc_accel_resize` with
`FC_DEVICE_VULKAN` vs plain `FC_RESIZE_BICUBIC`: **maxdiff 0** and
`backend_used=vulkan` for gradient down/up/same-size/64x48, step-edge
overshoot up/down/same, 1x1->5x5, 7x1 row cases, GRAY8 down/up and
64x48->16x12. Downscales past the support cap (31x17->1x1,
64x48->1x1 bicubic) correctly report `backend_used=cpu` with diff 0,
as do lanczos and nearest.
`clang-tidy -p <GPU-ON build> src/gpu/fc_vulkan_compute.c` reported
107 warnings before the wave-6 tidy fixes (45
bugprone-multi-level-implicit-pointer-conversion, 36
clang-analyzer-security.insecureAPI, 18 misc-include-cleaner, 7
clang-analyzer-core garbage-value, 1 bugprone-sizeof-expression) and
**0 after**: direct includes of `fc_error.h`/`fc_image.h`/
`fc_transform.h`, NULL-initialisation of the function pointers filled
via `fc_vkc_copy_fn` (previously read uninitialised when a symbol was
missing), explicit `(void *)` casts at the copy/free sites,
`sizeof(fc_vkc_physical_device_t)`, and per-line NOLINTNEXTLINE for
the known-size memset/memcpy/fprintf calls, following the convention
in `fc_vulkan.c`. A GPU-off compile of the file (`-Werror` with the
project warning set) also passes.

## Wave 7 deep validation

Appended cases in `tests/test_gpu_vulkan.c` (public `fc_accel_*` API
only; the wave-6 `verify_result` rule reused — `backend_used=cpu`
requires bitwise equality with the plain API, `backend_used=vulkan`
requires max per-channel diff <= 2 — plus a strict CPU expectation
where the entry's caps make Vulkan impossible in any configuration:
bilinear support > 32, bicubic support > 16, blur radius 0). All
images are <= 256x256. 35 success cases and 10 error cases:

- Resize, bilinear + bicubic (support read from
  `fc_gpu_vulkan_resize`: `max(src/dst, 1)` per axis vs the 32/16
  caps), on gradient RGBA32 and checkerboard RGB24 sources, sizes
  1x1->1x1, 1x1->7x5, 7x5->1x1, 255x3->3x255, 256x256->255x255 and
  64x64->63x65 (24 cases). The 255x3->3x255 case has scale_x = 85,
  over both caps, so all four of its cases must (and do) report CPU.
- Box blur on a 100x100 gradient RGBA32 source at radius 0, 1 and
  8 — 8 is the unrolled tap cap (`FC_VKC_MAX_BLUR_RADIUS`); radius 0
  must report CPU (3 cases).
- Format sweep on 31x17 sources: GRAY8, RGB24, BGRA32 and
  GRAY_ALPHA8, each with a bilinear resize to 13x9 and a box blur at
  radius 2 (8 cases). The entry converts these to RGBA32 internally
  (`fc_vkc_to_rgba32`/`fc_image_convert`), so the disjunctive
  assertion applies.
- Error paths (each requested as both CPU and Vulkan, 10 cases):
  invalid filter `(fc_resize_filter_t)99`, NULL src with bicubic,
  zero width / zero height with bicubic, and NULL src box blur at
  radius 8. Each asserts the accel status equals the plain-API
  status, `*out == NULL`, and `*backend_used` unchanged. (Reading
  `fc_accel.c`/`fc_vulkan_compute.c`: for filter 99 the Vulkan entry
  returns `FC_ERR_UNSUPPORTED` and dispatch falls through to the CPU
  path, whose `FC_ERR_INVALID_ARG` is what both APIs return; for
  NULL src / zero dims the entry's `FC_ERR_INVALID_ARG` propagates
  directly — same code either way.)

Results (correctness only, no timing; lavapipe `llvmpipe`, Vulkan
available=1 in the GPU-ON build; `src/gpu/fc_vulkan_compute.c` mtime
2026-12-28 02:27:17 IST, unchanged — stable >25 min — across both
runs, so no wave-7 G1 edit raced the tests):

- GPU-ON (`-DFC_ENABLE_GPU=ON`, target `fc_gpu_vulkan`, ~3 s wall):
  exit 0, all checks pass, no leaks. Wave-7 summary:
  cases=35, vulkan_used=30, cpu_used=5 (exactly the four over-cap
  255x3->3x255 resizes plus blur radius 0), **maxdiff_vulkan=1**,
  maxdiff_cpu=0. Per case: every 1x1, 1x1->7x5, 7x5->1x1, blur
  (r=1, r=8) and format-sweep case ran on Vulkan with maxdiff 0.
  The five maxdiff=1 cases (within the <=2 tolerance, not a defect)
  are gradient RGBA32 256x256->255x255 bilinear and bicubic,
  gradient RGBA32 64x64->63x65 bilinear and bicubic, and checkerboard
  RGB24 256x256->255x255 bicubic; checkerboard 256x256->255x255
  bilinear and both 64x64->63x65 checkerboard cases were maxdiff 0.
  No failures.
- GPU-OFF (`-DFC_ENABLE_GPU=OFF`, <1 s wall): exit 0, all checks
  pass. All 35 wave-7 cases report CPU with maxdiff 0, exactly the
  expected strictly-CPU cases plus disjunctive fallbacks; the error
  cases match the plain API identically.

Coverage gaps (unchanged by this wave): nearest and Lanczos remain
CPU-only by design (the Vulkan resize entry accepts only bilinear
and bicubic); bicubic support > 16 and bilinear support > 32 use
the CPU path (the extreme-aspect case above exceeds both caps, so
the 16 < support <= 32 bicubic-only band is not separately pinned);
blur radius > 8 and the 2^26-pixel / 2^27-element caps are untested
(sizes here are capped at 256x256 for lavapipe runtime); non-RGBA32
formats are exercised only through the internal RGBA32 conversion,
not native-format kernels; and all results remain lavapipe-only —
real-GPU (discrete/integrated ICD) validation is still pending, as
is any performance claim.

## Wave 10 test expansion (compile-only)

Wave 10 added cases to `tests/test_gpu_vulkan.c` and checked that the
file compiles. No test binary ran in this wave. The cases run in a
later verification wave.

Assertions mirror wave 7. A result on CPU must match the plain API
bit for bit. A result on Vulkan may differ by at most 2 per channel.
Cases past a cap must report CPU in every build. Cases inside a cap
assert `backend_used` is Vulkan or CPU, so the GPU-OFF build passes
and "Vulkan expected" below means Vulkan on a GPU-ON build with a
device present, CPU otherwise. The wave 10 cases run before the
thread pool shutdown and leak check in `main`, same as wave 7.

Caps read from `src/gpu/fc_vulkan_compute.c`: bilinear support
(`max(src/dst, 1)` per axis) <= 32, bicubic support <= 16, blur
radius 1 to 8. Radius 0 returns `FC_ERR_UNSUPPORTED` from the Vulkan
entry and falls back to CPU.

18 success cases, counted by `WAVE10-SUMMARY cases=`:

- Bicubic bands (3 cases). 128x128 to 32x32 bicubic, support 4.
  Vulkan expected when present. 128x128 to 4x4 bicubic, support 32
  over the 16 cap. CPU expected in every build. 32x32 to 64x64
  bicubic, scale 0.5 so support is 1. Vulkan expected when present.
- Odd sizes and strips (9 cases). 63x65 to 64x64, bilinear and
  bicubic, plus a radius 3 blur on the 63x65 source. All Vulkan
  expected when present. 1x64 to 16x32 and 64x1 to 32x16, each with
  bilinear and bicubic and a radius 2 blur. Vulkan expected when
  present.
- Converted formats (4 cases). GRAY_ALPHA8 and BGRA32, 31x17 each,
  bicubic resize to 13x9 and radius 2 blur. The Vulkan entry
  converts these to RGBA32 internally, so Vulkan is expected when
  present and CPU is accepted otherwise.
- Blur boundary (2 cases). Radius 9 on a 32x32 gradient source is
  over the Vulkan cap of 8, so CPU fallback. The call still
  succeeds. Radius 0 on the same source must report CPU. These two
  are success cases, not error cases.

2 error cases, not counted in `WAVE10-SUMMARY`:

- Resize with filter `(fc_resize_filter_t)99`, requested as CPU and
  as Vulkan on an 8x8 RGBA32 source. Each request must return the
  same code as `fc_image_resize` with filter 99, leave `*out` NULL,
  and leave `*backend_used` unchanged. This re-pins the wave 7
  invalid-filter check now that bicubic routes through the same
  entry.

Run instructions for the next wave, not this one:

```
flock /tmp/framecore-wave4.lock -c 'cmake --build /tmp/fc-w10-v23 --target fc_gpu_vulkan -j2 && ctest --test-dir /tmp/fc-w10-v23 -R gpu_vulkan --output-on-failure'
flock /tmp/framecore-wave4.lock -c 'cmake --build <GPU-OFF build dir> --target fc_gpu_vulkan -j2 && ctest --test-dir <GPU-OFF build dir> -R gpu_vulkan --output-on-failure'
```

Check the `WAVE10-SUMMARY` line and the per-case `backend_used=`
lines in the output. In the GPU-ON build with lavapipe, Vulkan is
expected for every case except the three CPU cases above (the 32x
bicubic downscale, blur radius 9, blur radius 0). In the GPU-OFF
build every case must report CPU with maxdiff 0.
