#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

#include "framecore/fc_alloc.h"
#include "framecore/fc_thread.h"
#include "framecore/framecore.hpp"

namespace {

int g_checks = 0;
int g_failures = 0;

void report(bool ok, const char *expr, int line)
{
    ++g_checks;
    if (ok) {
        std::printf("PASS line %d: %s\n", line, expr);
    } else {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, expr);
    }
}

bool pixel_eq(fc_pixel_t a, fc_pixel_t b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool near(float a, float b, float eps)
{
    return std::fabs(a - b) <= eps;
}

bool rgb_near(fc_pixel_t a, fc_pixel_t b, int eps)
{
    int dr = static_cast<int>(a.r) - static_cast<int>(b.r);
    int dg = static_cast<int>(a.g) - static_cast<int>(b.g);
    int db = static_cast<int>(a.b) - static_cast<int>(b.b);
    if (dr < 0) {
        dr = -dr;
    }
    if (dg < 0) {
        dg = -dg;
    }
    if (db < 0) {
        db = -db;
    }
    return dr <= eps && dg <= eps && db <= eps;
}

} // namespace

#define CHECK(expr) report(static_cast<bool>(expr), #expr, __LINE__)

int main()
{
    fc_mem_stats_t baseline{};
    fc_mem_get_stats(&baseline);

    {
        using namespace framecore;

        /* Image create, set/get pixel, fill. */
        Image img = Image::create(4, 3, FC_PIXFMT_RGBA32);
        CHECK(img.ok());
        CHECK(img.check());
        CHECK(img.valid());
        CHECK(img.width() == 4u);
        CHECK(img.height() == 3u);
        CHECK(img.format() == FC_PIXFMT_RGBA32);
        CHECK(check(img.status()));

        const fc_pixel_t red{255, 0, 0, 255};
        const fc_pixel_t green{0, 200, 40, 128};
        CHECK(img.set_pixel(1, 2, green) == FC_OK);
        fc_pixel_t got{};
        CHECK(img.get_pixel(1, 2, got) == FC_OK);
        CHECK(pixel_eq(got, green));
        CHECK(pixel_eq(img.pixel_at(1, 2), green));
        CHECK(img.get_pixel(4, 0, got) == FC_ERR_BOUNDS);
        CHECK(img.status() == FC_ERR_BOUNDS);

        CHECK(img.fill(red) == FC_OK);
        CHECK(pixel_eq(img.pixel_at(0, 0), red));
        CHECK(pixel_eq(img.pixel_at(3, 2), red));
        CHECK(img.set_pixel(2, 1, green) == FC_OK);

        /* Convert to GRAY8: pure red luma (BT.601) is 76. */
        Image gray = img.convert(FC_PIXFMT_GRAY8);
        CHECK(gray.ok());
        CHECK(gray.format() == FC_PIXFMT_GRAY8);
        fc_pixel_t gray_pixel = gray.pixel_at(0, 0);
        CHECK(static_cast<int>(gray_pixel.r) == 76);

        /* Clone independence. */
        Image cloned = img.clone();
        CHECK(cloned.ok());
        const fc_pixel_t blue{0, 0, 255, 255};
        CHECK(cloned.set_pixel(0, 0, blue) == FC_OK);
        CHECK(pixel_eq(cloned.pixel_at(0, 0), blue));
        CHECK(pixel_eq(img.pixel_at(0, 0), red));

        /* Move semantics: moved-to valid, moved-from empty and reusable. */
        Image moved_to = std::move(img);
        CHECK(moved_to.valid());
        CHECK(moved_to.ok());
        CHECK(!img.valid());
        CHECK(!img.ok());
        CHECK(img.width() == 0u);
        CHECK(pixel_eq(moved_to.pixel_at(2, 1), green));

        Image move_target;
        move_target = std::move(moved_to);
        CHECK(move_target.valid());
        CHECK(!moved_to.valid());

        Image &self_alias = move_target;
        move_target = std::move(self_alias);
        CHECK(move_target.valid());
        CHECK(pixel_eq(move_target.pixel_at(2, 1), green));

        img = Image::create(2, 2, FC_PIXFMT_RGB24);
        CHECK(img.ok());
        CHECK(img.width() == 2u);

        /* PNG roundtrip is pixel-exact. */
        std::vector<std::uint8_t> png = encode_png(move_target);
        CHECK(!png.empty());
        Image png_back = decode_png(png);
        CHECK(png_back.ok());
        CHECK(png_back.width() == move_target.width());
        CHECK(png_back.height() == move_target.height());
        bool png_exact = png_back.valid();
        for (std::uint32_t y = 0; png_exact && y < move_target.height(); ++y) {
            for (std::uint32_t x = 0; x < move_target.width(); ++x) {
                if (!pixel_eq(png_back.pixel_at(x, y), move_target.pixel_at(x, y))) {
                    png_exact = false;
                }
            }
        }
        CHECK(png_exact);

        /* JPEG q90 roundtrip within tolerance (alpha is dropped). */
        Image jpeg_src = Image::create(16, 16, FC_PIXFMT_RGB24);
        CHECK(jpeg_src.ok());
        bool jpeg_filled = true;
        for (std::uint32_t y = 0; y < jpeg_src.height(); ++y) {
            for (std::uint32_t x = 0; x < jpeg_src.width(); ++x) {
                fc_pixel_t p{static_cast<std::uint8_t>(x * 16u), static_cast<std::uint8_t>(y * 16u),
                             static_cast<std::uint8_t>((x + y) * 8u), 255};
                if (jpeg_src.set_pixel(x, y, p) != FC_OK) {
                    jpeg_filled = false;
                }
            }
        }
        CHECK(jpeg_filled);
        std::vector<std::uint8_t> jpeg = encode_jpeg(jpeg_src, 90);
        CHECK(!jpeg.empty());
        Image jpeg_back = decode_jpeg(jpeg);
        CHECK(jpeg_back.ok());
        CHECK(jpeg_back.width() == 16u);
        CHECK(jpeg_back.height() == 16u);
        bool jpeg_close = jpeg_back.valid();
        for (std::uint32_t y = 0; jpeg_close && y < jpeg_src.height(); ++y) {
            for (std::uint32_t x = 0; x < jpeg_src.width(); ++x) {
                if (!rgb_near(jpeg_back.pixel_at(x, y), jpeg_src.pixel_at(x, y), 12)) {
                    jpeg_close = false;
                }
            }
        }
        CHECK(jpeg_close);

        /* AudioBuffer: set/get in S16, convert to F32. */
        AudioBuffer audio = AudioBuffer::create(48000, 2, FC_AUDIO_FMT_S16, 8);
        CHECK(audio.ok());
        CHECK(audio.sample_rate() == 48000u);
        CHECK(audio.channels() == 2u);
        CHECK(audio.frames() == 8ull);
        CHECK(audio.format() == FC_AUDIO_FMT_S16);
        CHECK(audio.set_sample_f32(3, 1, 0.5f) == FC_OK);
        float sample = 0.0f;
        CHECK(audio.get_sample_f32(3, 1, sample) == FC_OK);
        CHECK(near(sample, 0.5f, 1e-3f));
        CHECK(near(audio.sample_at(3, 1), 0.5f, 1e-3f));
        CHECK(audio.get_sample_f32(8, 0, sample) == FC_ERR_BOUNDS);
        fc_audio_info_t audio_info = audio.info();
        CHECK(audio_info.sample_rate == 48000u);
        CHECK(audio_info.frames == 8ull);
        CHECK(audio_info.duration_seconds > 0.0);

        AudioBuffer as_f32 = audio.convert(FC_AUDIO_FMT_F32);
        CHECK(as_f32.ok());
        CHECK(as_f32.format() == FC_AUDIO_FMT_F32);
        CHECK(as_f32.frames() == 8ull);
        CHECK(near(as_f32.sample_at(3, 1), 0.5f, 1e-3f));

        AudioBuffer audio_moved = std::move(as_f32);
        CHECK(audio_moved.valid());
        CHECK(!as_f32.valid());
        CHECK(near(audio_moved.sample_at(3, 1), 0.5f, 1e-3f));

        /* WAV encode/decode roundtrip through the wrapper. */
        std::vector<std::uint8_t> wav = encode_wav(audio_moved);
        CHECK(!wav.empty());
        AudioBuffer wav_back = decode_wav(wav);
        CHECK(wav_back.ok());
        CHECK(wav_back.frames() == 8ull);
        CHECK(near(wav_back.sample_at(3, 1), 0.5f, 1e-3f));

        /* Garbage decodes fail cleanly with a status, never a crash. */
        const std::vector<std::uint8_t> garbage{0x6e, 0x6f, 0x70, 0x65, 0x00, 0x01, 0x02};
        Image bad_png = decode_png(garbage);
        CHECK(!bad_png.ok());
        CHECK(bad_png.status() != FC_OK);
        Image empty_img;
        CHECK(!empty_img.valid());
        CHECK(empty_img.convert(FC_PIXFMT_GRAY8).status() == FC_ERR_INVALID_ARG);
        CHECK(encode_png(empty_img).empty());

        /* Container on garbage bytes: invalid object, zeroed info. */
        Container container = Container::open(garbage);
        CHECK(!container.ok());
        CHECK(!container.valid());
        CHECK(container.status() != FC_OK);
        CHECK(container.info().stream_count == 0u);
        CHECK(container.info().duration_us == 0);
        Image no_frame = container.extract_frame(0, 0);
        CHECK(!no_frame.valid());
        CHECK(no_frame.status() != FC_OK);

        Container empty_container;
        CHECK(!empty_container.valid());
        CHECK(empty_container.info().stream_count == 0u);
        CHECK(empty_container.info().duration_us == 0);

        Container missing = Container::open_file("/tmp/framecore-cpp-wrapper-missing.bin");
        CHECK(!missing.valid());
        CHECK(missing.status() != FC_OK);
        CHECK(missing.info().stream_count == 0u);
    }

    fc_mem_stats_t end{};
    fc_tpool_default_shutdown();
    fc_mem_get_stats(&end);
    CHECK(end.live_allocations == baseline.live_allocations);
    CHECK(end.live_bytes == baseline.live_bytes);

    std::printf("%s: %d checks, %d failures\n", g_failures == 0 ? "PASS" : "FAIL", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
