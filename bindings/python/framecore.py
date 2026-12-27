"""Stdlib-only ctypes bindings for FrameCore (Phase 10, Python).

Covers a subset of the C API: image create/destroy/clone/convert/fill and
pixel access, PNG and JPEG encode/decode, audio create/destroy/sample
access/convert, and WAV encode/decode. See README.md in this directory
for how to build the shared library. CMakeLists.txt builds only a STATIC
library, so there is no CMake shared-library option to use.
"""

import ctypes
import os
from pathlib import Path

__all__ = [
    "FrameCoreError",
    "Image",
    "AudioBuffer",
    # status codes (fc_error.h)
    "FC_OK", "FC_ERR_INVALID_ARG", "FC_ERR_OOM", "FC_ERR_IO",
    "FC_ERR_INVALID_FORMAT", "FC_ERR_TRUNCATED", "FC_ERR_UNSUPPORTED",
    "FC_ERR_OVERFLOW", "FC_ERR_BOUNDS", "FC_ERR_NOT_FOUND", "FC_ERR_INTERNAL",
    "FC_ERR_CANCELED",
    "OK", "INVALID_ARG", "OOM", "IO", "INVALID_FORMAT", "TRUNCATED",
    "UNSUPPORTED", "OVERFLOW", "BOUNDS", "NOT_FOUND", "INTERNAL", "CANCELED",
    # pixel formats (fc_image.h)
    "FC_PIXFMT_UNKNOWN", "FC_PIXFMT_GRAY8", "FC_PIXFMT_GRAY_ALPHA8",
    "FC_PIXFMT_RGB24", "FC_PIXFMT_BGR24", "FC_PIXFMT_RGBA32", "FC_PIXFMT_BGRA32",
    "PIXEL_FORMAT_UNKNOWN", "GRAY8", "GRAY_ALPHA8", "RGB24", "BGR24",
    "RGBA32", "BGRA32",
    # audio formats (fc_audio.h)
    "FC_AUDIO_FMT_UNKNOWN", "FC_AUDIO_FMT_U8", "FC_AUDIO_FMT_S16",
    "FC_AUDIO_FMT_S24", "FC_AUDIO_FMT_S32", "FC_AUDIO_FMT_F32",
    "AUDIO_FMT_UNKNOWN", "U8", "S16", "S24", "S32", "F32",
    "lib_path", "is_available", "load_error",
]

# ---------------------------------------------------------------------------
# Status codes, mirrored from include/framecore/fc_error.h (fc_status_t).
# ---------------------------------------------------------------------------
FC_OK = 0
FC_ERR_INVALID_ARG = -1
FC_ERR_OOM = -2
FC_ERR_IO = -3
FC_ERR_INVALID_FORMAT = -4
FC_ERR_TRUNCATED = -5
FC_ERR_UNSUPPORTED = -6
FC_ERR_OVERFLOW = -7
FC_ERR_BOUNDS = -8
FC_ERR_NOT_FOUND = -9
FC_ERR_INTERNAL = -10
FC_ERR_CANCELED = -11

OK = FC_OK
INVALID_ARG = FC_ERR_INVALID_ARG
OOM = FC_ERR_OOM
IO = FC_ERR_IO
INVALID_FORMAT = FC_ERR_INVALID_FORMAT
TRUNCATED = FC_ERR_TRUNCATED
UNSUPPORTED = FC_ERR_UNSUPPORTED
OVERFLOW = FC_ERR_OVERFLOW
BOUNDS = FC_ERR_BOUNDS
NOT_FOUND = FC_ERR_NOT_FOUND
INTERNAL = FC_ERR_INTERNAL
CANCELED = FC_ERR_CANCELED

_STATUS_NAMES = {
    FC_OK: "FC_OK",
    FC_ERR_INVALID_ARG: "FC_ERR_INVALID_ARG",
    FC_ERR_OOM: "FC_ERR_OOM",
    FC_ERR_IO: "FC_ERR_IO",
    FC_ERR_INVALID_FORMAT: "FC_ERR_INVALID_FORMAT",
    FC_ERR_TRUNCATED: "FC_ERR_TRUNCATED",
    FC_ERR_UNSUPPORTED: "FC_ERR_UNSUPPORTED",
    FC_ERR_OVERFLOW: "FC_ERR_OVERFLOW",
    FC_ERR_BOUNDS: "FC_ERR_BOUNDS",
    FC_ERR_NOT_FOUND: "FC_ERR_NOT_FOUND",
    FC_ERR_INTERNAL: "FC_ERR_INTERNAL",
    FC_ERR_CANCELED: "FC_ERR_CANCELED",
}

# ---------------------------------------------------------------------------
# Pixel formats, mirrored from fc_image.h (fc_pixel_format_t).
# ---------------------------------------------------------------------------
FC_PIXFMT_UNKNOWN = 0
FC_PIXFMT_GRAY8 = 1
FC_PIXFMT_GRAY_ALPHA8 = 2
FC_PIXFMT_RGB24 = 3
FC_PIXFMT_BGR24 = 4
FC_PIXFMT_RGBA32 = 5
FC_PIXFMT_BGRA32 = 6

PIXEL_FORMAT_UNKNOWN = FC_PIXFMT_UNKNOWN
GRAY8 = FC_PIXFMT_GRAY8
GRAY_ALPHA8 = FC_PIXFMT_GRAY_ALPHA8
RGB24 = FC_PIXFMT_RGB24
BGR24 = FC_PIXFMT_BGR24
RGBA32 = FC_PIXFMT_RGBA32
BGRA32 = FC_PIXFMT_BGRA32

# ---------------------------------------------------------------------------
# Audio formats, mirrored from fc_audio.h (fc_audio_format_t).
# ---------------------------------------------------------------------------
FC_AUDIO_FMT_UNKNOWN = 0
FC_AUDIO_FMT_U8 = 1
FC_AUDIO_FMT_S16 = 2
FC_AUDIO_FMT_S24 = 3
FC_AUDIO_FMT_S32 = 4
FC_AUDIO_FMT_F32 = 5

AUDIO_FMT_UNKNOWN = FC_AUDIO_FMT_UNKNOWN
U8 = FC_AUDIO_FMT_U8
S16 = FC_AUDIO_FMT_S16
S24 = FC_AUDIO_FMT_S24
S32 = FC_AUDIO_FMT_S32
F32 = FC_AUDIO_FMT_F32


class FrameCoreError(Exception):
    """Raised when a FrameCore call returns a non-zero fc_status_t."""

    def __init__(self, status, message=None):
        self.status = int(status)
        if message is None:
            message = _status_str(self.status)
        self.message = message or _STATUS_NAMES.get(self.status, "unknown error")
        super().__init__(
            "FrameCore error %d (%s): %s"
            % (self.status, _STATUS_NAMES.get(self.status, "?"), self.message)
        )


# ---------------------------------------------------------------------------
# ctypes mirrors of the C structs. Field order and types follow the headers.
# Layout risk: ctypes inserts the same padding as C for these fields on
# normal ABIs (pointer/size_t alignment after the enum/int fields), so
# _FcImage, _FcAudioBuffer and _FcBuffer match the C layout on Linux/macOS
# x86-64 and AArch64. If a future header reorders fields, update these.
# ---------------------------------------------------------------------------
class _FcPixel(ctypes.Structure):
    # fc_pixel_t in fc_image.h
    _fields_ = [
        ("r", ctypes.c_uint8),
        ("g", ctypes.c_uint8),
        ("b", ctypes.c_uint8),
        ("a", ctypes.c_uint8),
    ]


class _FcImage(ctypes.Structure):
    # fc_image_t in fc_image.h
    _fields_ = [
        ("width", ctypes.c_uint32),
        ("height", ctypes.c_uint32),
        ("format", ctypes.c_int),  # fc_pixel_format_t
        ("data", ctypes.c_void_p),  # uint8_t *
        ("stride", ctypes.c_size_t),
        ("data_size", ctypes.c_size_t),
    ]


class _FcAudioBuffer(ctypes.Structure):
    # fc_audio_buffer_t in fc_audio.h
    _fields_ = [
        ("sample_rate", ctypes.c_uint32),
        ("channels", ctypes.c_uint32),
        ("frames", ctypes.c_uint64),
        ("format", ctypes.c_int),  # fc_audio_format_t
        ("data", ctypes.c_void_p),  # uint8_t *
        ("data_size", ctypes.c_size_t),
    ]


class _FcBuffer(ctypes.Structure):
    # fc_buffer_t in fc_buffer.h: data, len, cap in that order.
    _fields_ = [
        ("data", ctypes.c_void_p),  # uint8_t *
        ("len", ctypes.c_size_t),
        ("cap", ctypes.c_size_t),
    ]


# ---------------------------------------------------------------------------
# Library loading. Tried at import, but importing this module does not crash
# when the library is missing. Calls then raise RuntimeError with build
# instructions. Set FRAMECORE_LIB to a shared library path to override.
# ---------------------------------------------------------------------------
def _candidate_paths():
    env = os.environ.get("FRAMECORE_LIB")
    if env:
        return [Path(env).expanduser()]
    repo_root = Path(__file__).resolve().parents[2]
    cwd = Path.cwd()
    names = ["libframecore.so", "libframecore.dylib", "framecore.dll"]
    paths = []
    for name in names:
        paths.append(repo_root / "build" / name)
    for name in names:
        paths.append(cwd / "build" / name)
    paths.append(repo_root / "build" / "Debug" / "libframecore.so")
    paths.append(cwd / "libframecore.so")
    return paths


def _build_instructions(tried):
    lines = [
        "libframecore shared library not found. Tried:",
    ]
    for path in tried:
        lines.append("  - %s" % path)
    lines.append(
        "CMakeLists.txt builds only a STATIC library, so build a shared "
        "library manually (see bindings/python/README.md), for example:"
    )
    lines.append("  mkdir -p /tmp/fc-lib")
    lines.append(
        "  # Prefer the per-file build in README.md. SIMD sources need "
        "per-file flags such as -mavx2, and *_neon.c files must stay in "
        "the build (they are scalar stubs on x86)."
    )
    lines.append(
        '  gcc -shared -fPIC -O2 -Iinclude $(find src -name "*.c" '
        '! -name "fc_thread_win.c" ! -path "src/video/*" '
        '! -path "src/gpu/*") -o /tmp/fc-lib/libframecore.so -lm -lpthread'
    )
    lines.append("  export FRAMECORE_LIB=/tmp/fc-lib/libframecore.so")
    return "\n".join(lines)


def _configure(lib):
    """Set argtypes/restype explicitly for every function used below."""
    i_ptr = ctypes.POINTER(_FcImage)
    a_ptr = ctypes.POINTER(_FcAudioBuffer)
    buf_ptr = ctypes.POINTER(_FcBuffer)
    px = _FcPixel

    lib.fc_status_str.argtypes = [ctypes.c_int]
    lib.fc_status_str.restype = ctypes.c_char_p

    lib.fc_buffer_init.argtypes = [buf_ptr]
    lib.fc_buffer_init.restype = None
    lib.fc_buffer_free.argtypes = [buf_ptr]
    lib.fc_buffer_free.restype = None
    lib.fc_buffer_reset.argtypes = [buf_ptr]
    lib.fc_buffer_reset.restype = None

    lib.fc_image_create.argtypes = [
        ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int,
        ctypes.POINTER(i_ptr),
    ]
    lib.fc_image_create.restype = ctypes.c_int
    lib.fc_image_destroy.argtypes = [i_ptr]
    lib.fc_image_destroy.restype = None
    lib.fc_image_clone.argtypes = [i_ptr, ctypes.POINTER(i_ptr)]
    lib.fc_image_clone.restype = ctypes.c_int
    lib.fc_image_convert.argtypes = [
        i_ptr, ctypes.c_int, ctypes.POINTER(i_ptr)
    ]
    lib.fc_image_convert.restype = ctypes.c_int
    lib.fc_image_fill.argtypes = [i_ptr, px]
    lib.fc_image_fill.restype = ctypes.c_int
    lib.fc_image_get_pixel.argtypes = [
        i_ptr, ctypes.c_uint32, ctypes.c_uint32, ctypes.POINTER(px)
    ]
    lib.fc_image_get_pixel.restype = ctypes.c_int
    lib.fc_image_set_pixel.argtypes = [
        i_ptr, ctypes.c_uint32, ctypes.c_uint32, px
    ]
    lib.fc_image_set_pixel.restype = ctypes.c_int

    lib.fc_png_decode.argtypes = [
        ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(i_ptr)
    ]
    lib.fc_png_decode.restype = ctypes.c_int
    lib.fc_png_encode.argtypes = [i_ptr, buf_ptr]
    lib.fc_png_encode.restype = ctypes.c_int

    lib.fc_jpeg_decode.argtypes = [
        ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(i_ptr)
    ]
    lib.fc_jpeg_decode.restype = ctypes.c_int
    lib.fc_jpeg_encode.argtypes = [i_ptr, buf_ptr, ctypes.c_int]
    lib.fc_jpeg_encode.restype = ctypes.c_int

    lib.fc_audio_create.argtypes = [
        ctypes.c_uint32, ctypes.c_uint32, ctypes.c_int, ctypes.c_uint64,
        ctypes.POINTER(a_ptr),
    ]
    lib.fc_audio_create.restype = ctypes.c_int
    lib.fc_audio_destroy.argtypes = [a_ptr]
    lib.fc_audio_destroy.restype = None
    lib.fc_audio_clone.argtypes = [a_ptr, ctypes.POINTER(a_ptr)]
    lib.fc_audio_clone.restype = ctypes.c_int
    lib.fc_audio_get_sample_f32.argtypes = [
        a_ptr, ctypes.c_uint64, ctypes.c_uint32, ctypes.POINTER(ctypes.c_float)
    ]
    lib.fc_audio_get_sample_f32.restype = ctypes.c_int
    lib.fc_audio_set_sample_f32.argtypes = [
        a_ptr, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_float
    ]
    lib.fc_audio_set_sample_f32.restype = ctypes.c_int
    lib.fc_audio_convert.argtypes = [
        a_ptr, ctypes.c_int, ctypes.POINTER(a_ptr)
    ]
    lib.fc_audio_convert.restype = ctypes.c_int

    lib.fc_wav_decode.argtypes = [
        ctypes.c_char_p, ctypes.c_size_t, ctypes.POINTER(a_ptr)
    ]
    lib.fc_wav_decode.restype = ctypes.c_int
    lib.fc_wav_encode.argtypes = [a_ptr, buf_ptr]
    lib.fc_wav_encode.restype = ctypes.c_int
    return lib


_tried_paths = _candidate_paths()
_lib = None
_lib_path = None
_load_error = None

for _candidate in _tried_paths:
    if _candidate.is_file():
        try:
            _lib = _configure(ctypes.CDLL(str(_candidate)))
            _lib_path = str(_candidate)
            break
        except Exception as exc:  # OSError, AttributeError, etc.
            _load_error = "%s: %s" % (_candidate, exc)
            _lib = None


def lib_path():
    """Path of the loaded shared library, or None if none was found."""
    return _lib_path


def is_available():
    return _lib is not None


def load_error():
    return _load_error


def _require_lib():
    if _lib is None:
        msg = _build_instructions(_tried_paths)
        if _load_error:
            msg += "\nLast load attempt failed: %s" % _load_error
        raise RuntimeError(msg)
    return _lib


def _status_str(status):
    if _lib is not None:
        try:
            raw = _lib.fc_status_str(int(status))
        except Exception:
            raw = None
        if raw:
            return raw.decode("utf-8", "replace")
    return _STATUS_NAMES.get(int(status), "unknown error")


def _check(status):
    if int(status) != FC_OK:
        raise FrameCoreError(int(status))
    return status


def _as_bytes(data):
    if isinstance(data, (bytes, bytearray, memoryview)):
        return bytes(data)
    raise TypeError("expected bytes-like object, got %s" % type(data).__name__)


def _pixel_to_struct(pixel):
    try:
        values = tuple(pixel)
    except TypeError:
        raise TypeError("pixel must be a tuple of 3 or 4 ints (r, g, b[, a])")
    if len(values) == 3:
        values = values + (255,)
    if len(values) != 4:
        raise ValueError("pixel must have 3 or 4 components, got %d" % len(values))
    try:
        return _FcPixel(*[int(v) for v in values])
    except (ValueError, OverflowError) as exc:
        raise ValueError("pixel components must be ints in 0..255: %s" % exc)


def _encode_with_buffer(call):
    """Run an encode call that fills a fresh _FcBuffer, copy bytes out,
    and always free the buffer."""
    lib = _require_lib()
    buffer = _FcBuffer()
    lib.fc_buffer_init(ctypes.byref(buffer))
    try:
        _check(call(lib, ctypes.byref(buffer)))
        if not buffer.data or buffer.len == 0:
            return b""
        return ctypes.string_at(buffer.data, buffer.len)
    finally:
        lib.fc_buffer_free(ctypes.byref(buffer))


class Image:
    """Owns a fc_image_t created or decoded through this module."""

    def __init__(self, width, height, format=RGBA32, _ptr=None):
        self._ptr = None
        if _ptr is not None:
            self._ptr = _ptr
            return
        width = int(width)
        height = int(height)
        if width <= 0 or height <= 0:
            raise ValueError("width and height must be positive")
        lib = _require_lib()
        out = ctypes.POINTER(_FcImage)()
        _check(lib.fc_image_create(
            ctypes.c_uint32(width), ctypes.c_uint32(height),
            ctypes.c_int(int(format)), ctypes.byref(out)))
        self._ptr = out

    @classmethod
    def _wrap(cls, ptr):
        obj = cls.__new__(cls)
        obj._ptr = ptr
        return obj

    def _handle(self):
        if self._ptr is None:
            raise RuntimeError("Image is closed")
        return self._ptr

    def _struct(self):
        return self._handle().contents

    @property
    def width(self):
        return int(self._struct().width)

    @property
    def height(self):
        return int(self._struct().height)

    @property
    def format(self):
        return int(self._struct().format)

    @property
    def stride(self):
        return int(self._struct().stride)

    @property
    def data_size(self):
        return int(self._struct().data_size)

    def get_pixel(self, x, y):
        lib = _require_lib()
        out = _FcPixel()
        _check(lib.fc_image_get_pixel(
            self._handle(), ctypes.c_uint32(int(x)), ctypes.c_uint32(int(y)),
            ctypes.byref(out)))
        return (int(out.r), int(out.g), int(out.b), int(out.a))

    def set_pixel(self, x, y, pixel):
        lib = _require_lib()
        _check(lib.fc_image_set_pixel(
            self._handle(), ctypes.c_uint32(int(x)), ctypes.c_uint32(int(y)),
            _pixel_to_struct(pixel)))

    def fill(self, pixel):
        lib = _require_lib()
        _check(lib.fc_image_fill(self._handle(), _pixel_to_struct(pixel)))

    def clone(self):
        lib = _require_lib()
        out = ctypes.POINTER(_FcImage)()
        _check(lib.fc_image_clone(self._handle(), ctypes.byref(out)))
        return Image._wrap(out)

    def convert(self, format):
        lib = _require_lib()
        out = ctypes.POINTER(_FcImage)()
        _check(lib.fc_image_convert(
            self._handle(), ctypes.c_int(int(format)), ctypes.byref(out)))
        return Image._wrap(out)

    def to_png_bytes(self):
        self._handle()
        return _encode_with_buffer(
            lambda lib, buf: lib.fc_png_encode(self._handle(), buf))

    @classmethod
    def from_png(cls, data):
        lib = _require_lib()
        payload = _as_bytes(data)
        out = ctypes.POINTER(_FcImage)()
        _check(lib.fc_png_decode(
            payload, ctypes.c_size_t(len(payload)), ctypes.byref(out)))
        return cls._wrap(out)

    # Short aliases for the decode classmethods.
    decode_png = from_png

    def to_jpeg_bytes(self, quality=90):
        self._handle()
        quality = int(quality)
        if quality < 1 or quality > 100:
            raise ValueError("quality must be in 1..100")
        return _encode_with_buffer(
            lambda lib, buf: lib.fc_jpeg_encode(
                self._handle(), buf, ctypes.c_int(quality)))

    @classmethod
    def from_jpeg(cls, data):
        lib = _require_lib()
        payload = _as_bytes(data)
        out = ctypes.POINTER(_FcImage)()
        _check(lib.fc_jpeg_decode(
            payload, ctypes.c_size_t(len(payload)), ctypes.byref(out)))
        return cls._wrap(out)

    decode_jpeg = from_jpeg

    def close(self):
        ptr = getattr(self, "_ptr", None)
        if ptr is not None:
            self._ptr = None
            if _lib is not None:
                try:
                    _lib.fc_image_destroy(ptr)
                except Exception:
                    pass

    def __enter__(self):
        self._handle()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    def __repr__(self):
        if getattr(self, "_ptr", None) is None:
            return "Image(closed)"
        s = self._struct()
        return "Image(width=%d, height=%d, format=%d)" % (
            s.width, s.height, s.format)


class AudioBuffer:
    """Owns a fc_audio_buffer_t created or decoded through this module."""

    def __init__(self, sample_rate, channels, format=F32, frames=0, _ptr=None):
        self._ptr = None
        if _ptr is not None:
            self._ptr = _ptr
            return
        sample_rate = int(sample_rate)
        channels = int(channels)
        frames = int(frames)
        if sample_rate <= 0 or channels <= 0 or frames < 0:
            raise ValueError("sample_rate and channels must be positive, frames >= 0")
        lib = _require_lib()
        out = ctypes.POINTER(_FcAudioBuffer)()
        _check(lib.fc_audio_create(
            ctypes.c_uint32(sample_rate), ctypes.c_uint32(channels),
            ctypes.c_int(int(format)), ctypes.c_uint64(frames),
            ctypes.byref(out)))
        self._ptr = out

    @classmethod
    def _wrap(cls, ptr):
        obj = cls.__new__(cls)
        obj._ptr = ptr
        return obj

    def _handle(self):
        if self._ptr is None:
            raise RuntimeError("AudioBuffer is closed")
        return self._ptr

    def _struct(self):
        return self._handle().contents

    @property
    def sample_rate(self):
        return int(self._struct().sample_rate)

    @property
    def channels(self):
        return int(self._struct().channels)

    @property
    def frames(self):
        return int(self._struct().frames)

    @property
    def format(self):
        return int(self._struct().format)

    @property
    def data_size(self):
        return int(self._struct().data_size)

    def get_sample(self, frame, channel):
        lib = _require_lib()
        out = ctypes.c_float(0.0)
        _check(lib.fc_audio_get_sample_f32(
            self._handle(), ctypes.c_uint64(int(frame)),
            ctypes.c_uint32(int(channel)), ctypes.byref(out)))
        return float(out.value)

    def set_sample(self, frame, channel, value):
        lib = _require_lib()
        _check(lib.fc_audio_set_sample_f32(
            self._handle(), ctypes.c_uint64(int(frame)),
            ctypes.c_uint32(int(channel)), ctypes.c_float(float(value))))

    def clone(self):
        lib = _require_lib()
        out = ctypes.POINTER(_FcAudioBuffer)()
        _check(lib.fc_audio_clone(self._handle(), ctypes.byref(out)))
        return AudioBuffer._wrap(out)

    def convert(self, format):
        lib = _require_lib()
        out = ctypes.POINTER(_FcAudioBuffer)()
        _check(lib.fc_audio_convert(
            self._handle(), ctypes.c_int(int(format)), ctypes.byref(out)))
        return AudioBuffer._wrap(out)

    def to_wav_bytes(self):
        self._handle()
        return _encode_with_buffer(
            lambda lib, buf: lib.fc_wav_encode(self._handle(), buf))

    @classmethod
    def from_wav(cls, data):
        lib = _require_lib()
        payload = _as_bytes(data)
        out = ctypes.POINTER(_FcAudioBuffer)()
        _check(lib.fc_wav_decode(
            payload, ctypes.c_size_t(len(payload)), ctypes.byref(out)))
        return cls._wrap(out)

    decode_wav = from_wav

    def close(self):
        ptr = getattr(self, "_ptr", None)
        if ptr is not None:
            self._ptr = None
            if _lib is not None:
                try:
                    _lib.fc_audio_destroy(ptr)
                except Exception:
                    pass

    def __enter__(self):
        self._handle()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    def __repr__(self):
        if getattr(self, "_ptr", None) is None:
            return "AudioBuffer(closed)"
        s = self._struct()
        return "AudioBuffer(sample_rate=%d, channels=%d, frames=%d, format=%d)" % (
            s.sample_rate, s.channels, s.frames, s.format)
