# FrameCore Python bindings

`framecore.py` is a stdlib-only `ctypes` wrapper around the C library. It
covers image creation, pixel access, PNG and JPEG encode/decode, and audio
buffers with WAV encode/decode. It does not cover video, GPU, filters, or
file-based encode/decode functions.

## Building the shared library

CMakeLists.txt builds `framecore` as a STATIC library only. There is no
CMake option for a shared library, so build the `.so` by hand. Use the
per-file loop below instead of one gcc command because SIMD sources need
their own flags, the same split CMake applies in its per-file section.

From the repo root on Linux x86-64, with bash or sh:

```sh
mkdir -p /tmp/fc-lib/obj
for f in $(find src -name '*.c' ! -name 'fc_thread_win.c' \
             ! -path 'src/video/*' ! -path 'src/gpu/*'); do
  flags=""
  case "$f" in
    *_avx2.c) flags="-mavx2" ;;
    *_avx512.c) flags="-mavx512f -mavx512bw" ;;
    *_ssse3.c) flags="-mssse3" ;;
  esac
  obj="/tmp/fc-lib/obj/$(echo "$f" | tr '/' '_').o"
  gcc -fPIC -O2 -Iinclude $flags -c "$f" -o "$obj" || exit 1
done
gcc -shared -o /tmp/fc-lib/libframecore.so /tmp/fc-lib/obj/*.o -lm -lpthread
```

Keep the `*_neon.c` files in the build on x86. They are guarded in the
source and compile to scalar stubs there, and the dispatchers reference
those symbols unconditionally, so leaving them out gives a shared library
that fails to load with undefined symbols. On AArch64 the same files
compile to real NEON kernels and need no extra flags. Drop the x86 flags
there.

`src/thread/fc_thread_win.c` is Windows-only and empty on other hosts, so
the loop skips it on Linux. The `src/video` and `src/gpu` exclusions are
optional for this binding. It does not call those symbols, and excluding
them helps when a tree in active development has video or GPU sources
that do not link yet. Add them back once they build cleanly. Do not drop
the AVX2 or AVX-512 files from a one-command build either. The
dispatchers reference those symbols too, so a `.so` built without them
fails to load the same way.

Set the library path before running Python:

```sh
export FRAMECORE_LIB=/tmp/fc-lib/libframecore.so
```

Without `FRAMECORE_LIB`, the module looks for `libframecore.so` in
`build/` at the repo root, then in the current directory. Importing the
module does not fail if the library is missing. The first call that needs
it raises `RuntimeError` with the paths it tried and these build steps.

## Usage

```python
import framecore as fc

with fc.Image(2, 2, fc.RGBA32) as img:
    img.set_pixel(0, 0, (255, 0, 0, 255))
    print(img.get_pixel(0, 0))   # (255, 0, 0, 255)
    png = img.to_png_bytes()

img2 = fc.Image.from_png(png)
print(img2.width, img2.height, img2.format)
img2.close()

audio = fc.AudioBuffer(44100, 2, fc.F32, 48000)
audio.set_sample(0, 0, 0.5)
print(audio.get_sample(0, 0))
wav = audio.to_wav_bytes()
audio.close()
```

Errors from C come back as `fc.FrameCoreError` with a `.status` int, for
example `-4` (`INVALID_FORMAT`) when decoding garbage bytes as PNG.

## Tests

```sh
FRAMECORE_LIB=/tmp/fc-lib/libframecore.so python3 bindings/python/test_framecore.py
```

The script prints `PASS` or `FAIL` per test and exits nonzero on failure.
It also works under pytest. If the library is missing it prints `SKIP`
and exits 0, so run it with `FRAMECORE_LIB` set if you want real coverage.

## Limits

Only the functions listed in `framecore.py` are bound. Pixel and sample
access goes through per-call C functions, so this is fine for tests and
small scripts and slow for per-pixel loops over large images. There is no
direct access to the raw `data` pointer. Decoded and created objects are
owned by the Python wrapper and freed by `close()`, the context manager,
or `__del__`.
