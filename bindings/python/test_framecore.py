"""Tests for bindings/python/framecore.py.

Runs as a plain script and under pytest (test_* functions).
If the shared library is missing the script prints SKIP and exits 0,
so CI without a built .so does not fail. Build the library first
(see README.md) to actually exercise the C code.
"""

import sys

try:
    import framecore as fc
except ImportError:
    # Allow running from the repo root: python3 bindings/python/test_framecore.py
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import framecore as fc


def test_create_set_get_pixel():
    img = fc.Image(4, 3, fc.RGBA32)
    try:
        assert img.width == 4
        assert img.height == 3
        assert img.format == fc.RGBA32
        img.set_pixel(1, 2, (10, 20, 30, 40))
        assert img.get_pixel(1, 2) == (10, 20, 30, 40)
        img.set_pixel(0, 0, (1, 2, 3))
        assert img.get_pixel(0, 0) == (1, 2, 3, 255)
    finally:
        img.close()


def test_fill():
    with fc.Image(3, 3, fc.RGB24) as img:
        img.fill((200, 100, 50, 255))
        for y in range(3):
            for x in range(3):
                assert img.get_pixel(x, y) == (200, 100, 50, 255)


def test_clone_and_context_manager():
    with fc.Image(2, 2, fc.RGBA32) as img:
        img.set_pixel(0, 1, (5, 6, 7, 8))
        clone = img.clone()
        try:
            assert clone.get_pixel(0, 1) == (5, 6, 7, 8)
        finally:
            clone.close()
    try:
        img.width
        raise AssertionError("closed Image should raise")
    except RuntimeError:
        pass


def test_convert_gray_red():
    with fc.Image(1, 1, fc.RGBA32) as img:
        img.set_pixel(0, 0, (255, 0, 0, 255))
        gray = img.convert(fc.GRAY8)
        try:
            assert gray.format == fc.GRAY8
            # BT.601 luma for pure red is 76.
            assert gray.get_pixel(0, 0)[0] == 76
        finally:
            gray.close()


def test_png_roundtrip():
    with fc.Image(5, 4, fc.RGBA32) as img:
        expected = {}
        for y in range(4):
            for x in range(5):
                pixel = (x * 40, y * 50, (x + y) * 20, 255)
                img.set_pixel(x, y, pixel)
                expected[(x, y)] = pixel
        data = img.to_png_bytes()
        assert data[:8] == b"\x89PNG\r\n\x1a\n"
        decoded = fc.Image.from_png(data)
        try:
            assert decoded.width == 5
            assert decoded.height == 4
            for (x, y), pixel in expected.items():
                assert decoded.get_pixel(x, y) == pixel
        finally:
            decoded.close()


def test_jpeg_roundtrip():
    with fc.Image(32, 32, fc.RGB24) as img:
        img.fill((120, 60, 200, 255))
        data = img.to_jpeg_bytes(quality=95)
        assert data[:2] == b"\xff\xd8"
        decoded = fc.Image.from_jpeg(data)
        try:
            assert decoded.width == 32
            assert decoded.height == 32
            for y in (0, 16, 31):
                for x in (0, 16, 31):
                    r, g, b, _a = decoded.get_pixel(x, y)
                    assert abs(r - 120) <= 12, (x, y, r, g, b)
                    assert abs(g - 60) <= 12, (x, y, r, g, b)
                    assert abs(b - 200) <= 12, (x, y, r, g, b)
        finally:
            decoded.close()


def test_audio_and_wav_roundtrip():
    audio = fc.AudioBuffer(44100, 2, fc.F32, 4)
    try:
        assert audio.sample_rate == 44100
        assert audio.channels == 2
        assert audio.frames == 4
        audio.set_sample(0, 0, 0.5)
        audio.set_sample(1, 1, -0.25)
        audio.set_sample(3, 0, 1.0)
        assert abs(audio.get_sample(0, 0) - 0.5) < 1e-6
        assert abs(audio.get_sample(1, 1) - (-0.25)) < 1e-6
        converted = audio.convert(fc.S16)
        try:
            assert converted.format == fc.S16
        finally:
            converted.close()
        wav = audio.to_wav_bytes()
        assert wav[:4] == b"RIFF"
        decoded = fc.AudioBuffer.from_wav(wav)
        try:
            assert decoded.sample_rate == 44100
            assert decoded.channels == 2
            assert decoded.frames == 4
            assert abs(decoded.get_sample(0, 0) - 0.5) < 1e-3
            assert abs(decoded.get_sample(1, 1) - (-0.25)) < 1e-3
            assert abs(decoded.get_sample(3, 0) - 1.0) < 1e-3
        finally:
            decoded.close()
    finally:
        audio.close()


def test_decode_png_garbage():
    # b"garbage" is only 7 bytes, shorter than the 8-byte PNG signature,
    # so the C decoder reports TRUNCATED (-5) before it can reject the
    # format. A longer garbage payload reaches the format check and
    # reports INVALID_FORMAT (-4).
    try:
        fc.Image.from_png(b"garbage")
    except fc.FrameCoreError as exc:
        assert exc.status == fc.TRUNCATED, exc.status
    else:
        raise AssertionError("from_png(b'garbage') should raise FrameCoreError")
    try:
        fc.Image.from_png(b"garbage!!")
    except fc.FrameCoreError as exc:
        assert exc.status == fc.INVALID_FORMAT, exc.status
        assert exc.status == -4
        return
    raise AssertionError("from_png(b'garbage!!') should raise FrameCoreError")


def test_canceled_status_and_close_guards():
    # fc_error.h gained FC_ERR_CANCELED = -11 in wave 5; constants must sync.
    assert fc.FC_ERR_CANCELED == -11
    assert fc.CANCELED == -11
    assert fc.FrameCoreError(fc.FC_ERR_CANCELED).status == -11

    # Empty decodes raise FrameCoreError (status from C), never crash.
    for decode in (fc.Image.from_png, fc.Image.from_jpeg, fc.AudioBuffer.from_wav):
        try:
            decode(b"")
        except fc.FrameCoreError:
            pass
        else:
            raise AssertionError("%r should raise on empty input" % (decode,))

    # close() is idempotent; use-after-close raises RuntimeError.
    img = fc.Image(2, 2, fc.RGBA32)
    img.close()
    img.close()
    for call in (lambda: img.width, lambda: img.get_pixel(0, 0),
                 lambda: img.set_pixel(0, 0, (1, 2, 3, 4)),
                 lambda: img.to_png_bytes(), lambda: img.clone()):
        try:
            call()
        except RuntimeError:
            pass
        else:
            raise AssertionError("use after close should raise RuntimeError")

    audio = fc.AudioBuffer(8000, 1, fc.S16, 0)
    wav = audio.to_wav_bytes()
    decoded = fc.AudioBuffer.from_wav(wav)
    assert decoded.frames == 0
    decoded.close()
    audio.close()
    audio.close()
    try:
        audio.get_sample(0, 0)
    except RuntimeError:
        pass
    else:
        raise AssertionError("use after close should raise RuntimeError")


TESTS = [
    test_create_set_get_pixel,
    test_fill,
    test_clone_and_context_manager,
    test_convert_gray_red,
    test_png_roundtrip,
    test_jpeg_roundtrip,
    test_audio_and_wav_roundtrip,
    test_decode_png_garbage,
    test_canceled_status_and_close_guards,
]


def main():
    if not fc.is_available():
        print("SKIP: libframecore not found (set FRAMECORE_LIB). "
              "See bindings/python/README.md")
        return 0
    print("lib: %s" % fc.lib_path())
    failures = 0
    for test in TESTS:
        try:
            test()
            print("PASS %s" % test.__name__)
        except Exception as exc:
            failures += 1
            print("FAIL %s: %s: %s" % (test.__name__, type(exc).__name__, exc))
    if failures:
        print("FAIL: %d of %d tests failed" % (failures, len(TESTS)))
        return 1
    print("PASS: all %d tests passed" % len(TESTS))
    return 0


if __name__ == "__main__":
    sys.exit(main())
