#pragma once
#if defined(__cplusplus) && __cplusplus < 201703L
#error "framecore.hpp requires C++17 or later"
#endif

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "fc_audio.h"
#include "fc_buffer.h"
#include "fc_error.h"
#include "fc_image.h"
#include "fc_jpeg.h"
#include "fc_png.h"
#include "fc_video.h"
#include "fc_wav.h"

/* Header-only C++17 RAII wrapper over the FrameCore C API.
 *
 * Error model: nothing throws by default. Factories and decoders never
 * throw; check .ok() / .status() on the returned object. Mutating and
 * accessor methods return fc_status_t and also record it as the object's
 * last status. The only throwing entry points are the encode_* free
 * functions, and only with std::bad_alloc from the result vector; on a
 * FrameCore encode error they return an empty vector instead.
 *
 * Ownership: Image, AudioBuffer and Container are move-only handles.
 * Copying is deleted; use clone() for a deep copy. A moved-from object
 * is empty (nullptr) and safe to destroy or reassign. Destructors are
 * nullptr-safe. get() returns a non-owning pointer; release() gives up
 * ownership without freeing (caller must use the matching C destroy /
 * close function).
 */
namespace framecore {

inline bool check(fc_status_t status) noexcept
{
    return status == FC_OK;
}

inline const char *status_str(fc_status_t status) noexcept
{
    return fc_status_str(status);
}

class Container;

class Image {
  public:
    Image() noexcept = default;
    ~Image() noexcept
    {
        reset();
    }

    Image(const Image &) = delete;
    Image &operator=(const Image &) = delete;

    Image(Image &&other) noexcept : p_(other.p_), status_(other.status_)
    {
        other.p_ = nullptr;
        other.status_ = FC_OK;
    }

    Image &operator=(Image &&other) noexcept
    {
        if (this != &other) {
            reset();
            p_ = other.p_;
            status_ = other.status_;
            other.p_ = nullptr;
            other.status_ = FC_OK;
        }
        return *this;
    }

    static Image create(std::uint32_t width, std::uint32_t height,
                        fc_pixel_format_t format) noexcept
    {
        fc_image_t *p = nullptr;
        fc_status_t status = fc_image_create(width, height, format, &p);
        if (status != FC_OK && p != nullptr) {
            fc_image_destroy(p);
            p = nullptr;
        }
        return Image(p, status);
    }

    fc_status_t status() const noexcept
    {
        return status_;
    }
    bool ok() const noexcept
    {
        return p_ != nullptr && status_ == FC_OK;
    }
    bool check() const noexcept
    {
        return ok();
    }
    bool valid() const noexcept
    {
        return p_ != nullptr;
    }
    bool empty() const noexcept
    {
        return p_ == nullptr;
    }
    explicit operator bool() const noexcept
    {
        return ok();
    }

    const fc_image_t *get() const noexcept
    {
        return p_;
    }
    fc_image_t *get() noexcept
    {
        return p_;
    }
    fc_image_t *release() noexcept
    {
        fc_image_t *p = p_;
        p_ = nullptr;
        status_ = FC_OK;
        return p;
    }
    void reset() noexcept
    {
        if (p_ != nullptr) {
            fc_image_destroy(p_);
            p_ = nullptr;
        }
        status_ = FC_OK;
    }

    std::uint32_t width() const noexcept
    {
        return p_ != nullptr ? p_->width : 0u;
    }
    std::uint32_t height() const noexcept
    {
        return p_ != nullptr ? p_->height : 0u;
    }
    fc_pixel_format_t format() const noexcept
    {
        return p_ != nullptr ? p_->format : FC_PIXFMT_UNKNOWN;
    }

    fc_status_t get_pixel(std::uint32_t x, std::uint32_t y, fc_pixel_t &out) const noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return status_;
        }
        status_ = fc_image_get_pixel(p_, x, y, &out);
        return status_;
    }
    /* Convenience: zero pixel on failure (status_ records the error). */
    fc_pixel_t pixel_at(std::uint32_t x, std::uint32_t y) const noexcept
    {
        fc_pixel_t pixel{0, 0, 0, 0};
        (void)get_pixel(x, y, pixel);
        return pixel;
    }
    fc_status_t set_pixel(std::uint32_t x, std::uint32_t y, fc_pixel_t color) noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return status_;
        }
        status_ = fc_image_set_pixel(p_, x, y, color);
        return status_;
    }
    fc_status_t fill(fc_pixel_t color) noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return status_;
        }
        status_ = fc_image_fill(p_, color);
        return status_;
    }
    Image clone() const noexcept
    {
        if (p_ == nullptr) {
            return Image(nullptr, FC_ERR_INVALID_ARG);
        }
        fc_image_t *p = nullptr;
        fc_status_t status = fc_image_clone(p_, &p);
        if (status != FC_OK && p != nullptr) {
            fc_image_destroy(p);
            p = nullptr;
        }
        return Image(p, status);
    }
    Image convert(fc_pixel_format_t format) const noexcept
    {
        if (p_ == nullptr) {
            return Image(nullptr, FC_ERR_INVALID_ARG);
        }
        fc_image_t *p = nullptr;
        fc_status_t status = fc_image_convert(p_, format, &p);
        if (status != FC_OK && p != nullptr) {
            fc_image_destroy(p);
            p = nullptr;
        }
        return Image(p, status);
    }

  private:
    Image(fc_image_t *p, fc_status_t status) noexcept : p_(p), status_(status)
    {
    }

    friend class Container;
    friend Image decode_png(const std::uint8_t *data, std::size_t len) noexcept;
    friend Image decode_png(const std::vector<std::uint8_t> &data) noexcept;
    friend Image decode_jpeg(const std::uint8_t *data, std::size_t len) noexcept;
    friend Image decode_jpeg(const std::vector<std::uint8_t> &data) noexcept;

    fc_image_t *p_ = nullptr;
    mutable fc_status_t status_ = FC_OK;
};

class AudioBuffer {
  public:
    AudioBuffer() noexcept = default;
    ~AudioBuffer() noexcept
    {
        reset();
    }

    AudioBuffer(const AudioBuffer &) = delete;
    AudioBuffer &operator=(const AudioBuffer &) = delete;

    AudioBuffer(AudioBuffer &&other) noexcept : p_(other.p_), status_(other.status_)
    {
        other.p_ = nullptr;
        other.status_ = FC_OK;
    }

    AudioBuffer &operator=(AudioBuffer &&other) noexcept
    {
        if (this != &other) {
            reset();
            p_ = other.p_;
            status_ = other.status_;
            other.p_ = nullptr;
            other.status_ = FC_OK;
        }
        return *this;
    }

    static AudioBuffer create(std::uint32_t sample_rate, std::uint32_t channels,
                              fc_audio_format_t format, std::uint64_t frames) noexcept
    {
        fc_audio_buffer_t *p = nullptr;
        fc_status_t status = fc_audio_create(sample_rate, channels, format, frames, &p);
        if (status != FC_OK && p != nullptr) {
            fc_audio_destroy(p);
            p = nullptr;
        }
        return AudioBuffer(p, status);
    }

    fc_status_t status() const noexcept
    {
        return status_;
    }
    bool ok() const noexcept
    {
        return p_ != nullptr && status_ == FC_OK;
    }
    bool check() const noexcept
    {
        return ok();
    }
    bool valid() const noexcept
    {
        return p_ != nullptr;
    }
    bool empty() const noexcept
    {
        return p_ == nullptr;
    }
    explicit operator bool() const noexcept
    {
        return ok();
    }

    const fc_audio_buffer_t *get() const noexcept
    {
        return p_;
    }
    fc_audio_buffer_t *get() noexcept
    {
        return p_;
    }
    fc_audio_buffer_t *release() noexcept
    {
        fc_audio_buffer_t *p = p_;
        p_ = nullptr;
        status_ = FC_OK;
        return p;
    }
    void reset() noexcept
    {
        if (p_ != nullptr) {
            fc_audio_destroy(p_);
            p_ = nullptr;
        }
        status_ = FC_OK;
    }

    std::uint32_t sample_rate() const noexcept
    {
        return p_ != nullptr ? p_->sample_rate : 0u;
    }
    std::uint32_t channels() const noexcept
    {
        return p_ != nullptr ? p_->channels : 0u;
    }
    std::uint64_t frames() const noexcept
    {
        return p_ != nullptr ? p_->frames : 0ull;
    }
    fc_audio_format_t format() const noexcept
    {
        return p_ != nullptr ? p_->format : FC_AUDIO_FMT_UNKNOWN;
    }

    /* Zero-initialised info on an empty buffer or on error. */
    fc_audio_info_t info() const noexcept
    {
        fc_audio_info_t info{};
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return info;
        }
        status_ = fc_audio_get_info(p_, &info);
        if (status_ != FC_OK) {
            return fc_audio_info_t{};
        }
        return info;
    }
    double duration_seconds() const noexcept
    {
        return info().duration_seconds;
    }

    fc_status_t get_sample_f32(std::uint64_t frame, std::uint32_t channel,
                               float &out) const noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return status_;
        }
        status_ = fc_audio_get_sample_f32(p_, frame, channel, &out);
        return status_;
    }
    /* Convenience: 0.0f on failure (status_ records the error). */
    float sample_at(std::uint64_t frame, std::uint32_t channel) const noexcept
    {
        float value = 0.0f;
        (void)get_sample_f32(frame, channel, value);
        return value;
    }
    fc_status_t set_sample_f32(std::uint64_t frame, std::uint32_t channel, float value) noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return status_;
        }
        status_ = fc_audio_set_sample_f32(p_, frame, channel, value);
        return status_;
    }
    AudioBuffer clone() const noexcept
    {
        if (p_ == nullptr) {
            return AudioBuffer(nullptr, FC_ERR_INVALID_ARG);
        }
        fc_audio_buffer_t *p = nullptr;
        fc_status_t status = fc_audio_clone(p_, &p);
        if (status != FC_OK && p != nullptr) {
            fc_audio_destroy(p);
            p = nullptr;
        }
        return AudioBuffer(p, status);
    }
    AudioBuffer convert(fc_audio_format_t format) const noexcept
    {
        if (p_ == nullptr) {
            return AudioBuffer(nullptr, FC_ERR_INVALID_ARG);
        }
        fc_audio_buffer_t *p = nullptr;
        fc_status_t status = fc_audio_convert(p_, format, &p);
        if (status != FC_OK && p != nullptr) {
            fc_audio_destroy(p);
            p = nullptr;
        }
        return AudioBuffer(p, status);
    }

  private:
    AudioBuffer(fc_audio_buffer_t *p, fc_status_t status) noexcept : p_(p), status_(status)
    {
    }

    friend AudioBuffer decode_wav(const std::uint8_t *data, std::size_t len) noexcept;
    friend AudioBuffer decode_wav(const std::vector<std::uint8_t> &data) noexcept;

    fc_audio_buffer_t *p_ = nullptr;
    mutable fc_status_t status_ = FC_OK;
};

/* Container handle. open(data, len) borrows the caller's bytes (see
 * fc_container_open): keep them alive until this object is destroyed or
 * reset. open_file() copies the file inside the C handle, so no such
 * constraint applies. info() returns a reference to an owned copy of
 * fc_video_info_t; on an invalid container it is zero-initialised.
 * Streams' codec_private pointers inside it stay valid only while the
 * container is open. */
class Container {
  public:
    Container() noexcept = default;
    ~Container() noexcept
    {
        reset();
    }

    Container(const Container &) = delete;
    Container &operator=(const Container &) = delete;

    Container(Container &&other) noexcept
        : p_(other.p_), status_(other.status_), info_cache_(other.info_cache_),
          info_cached_(other.info_cached_)
    {
        other.p_ = nullptr;
        other.status_ = FC_OK;
        other.info_cache_ = fc_video_info_t{};
        other.info_cached_ = false;
    }

    Container &operator=(Container &&other) noexcept
    {
        if (this != &other) {
            reset();
            p_ = other.p_;
            status_ = other.status_;
            info_cache_ = other.info_cache_;
            info_cached_ = other.info_cached_;
            other.p_ = nullptr;
            other.status_ = FC_OK;
            other.info_cache_ = fc_video_info_t{};
            other.info_cached_ = false;
        }
        return *this;
    }

    static Container open(const std::uint8_t *data, std::size_t len) noexcept
    {
        fc_container_t *p = nullptr;
        fc_status_t status = fc_container_open(data, len, &p);
        if (status != FC_OK && p != nullptr) {
            fc_container_close(p);
            p = nullptr;
        }
        Container container(p, status);
        if (status == FC_OK) {
            (void)container.refresh_info();
        }
        return container;
    }
    static Container open(const std::vector<std::uint8_t> &data) noexcept
    {
        return open(data.data(), data.size());
    }
    static Container open_file(const char *path) noexcept
    {
        fc_container_t *p = nullptr;
        fc_status_t status = fc_container_open_file(path, &p);
        if (status != FC_OK && p != nullptr) {
            fc_container_close(p);
            p = nullptr;
        }
        Container container(p, status);
        if (status == FC_OK) {
            (void)container.refresh_info();
        }
        return container;
    }
    static Container open_file(const std::string &path) noexcept
    {
        return open_file(path.c_str());
    }

    fc_status_t status() const noexcept
    {
        return status_;
    }
    bool ok() const noexcept
    {
        return p_ != nullptr && status_ == FC_OK;
    }
    bool check() const noexcept
    {
        return ok();
    }
    bool valid() const noexcept
    {
        return p_ != nullptr;
    }
    bool empty() const noexcept
    {
        return p_ == nullptr;
    }
    explicit operator bool() const noexcept
    {
        return ok();
    }

    const fc_container_t *get() const noexcept
    {
        return p_;
    }
    fc_container_t *get() noexcept
    {
        return p_;
    }
    fc_container_t *release() noexcept
    {
        fc_container_t *p = p_;
        p_ = nullptr;
        status_ = FC_OK;
        info_cache_ = fc_video_info_t{};
        info_cached_ = false;
        return p;
    }
    void reset() noexcept
    {
        if (p_ != nullptr) {
            fc_container_close(p_);
            p_ = nullptr;
        }
        status_ = FC_OK;
        info_cache_ = fc_video_info_t{};
        info_cached_ = false;
    }

    const fc_video_info_t &info() const noexcept
    {
        if (p_ != nullptr && !info_cached_) {
            (void)refresh_info();
        }
        return info_cache_;
    }
    fc_status_t refresh_info() const noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            info_cache_ = fc_video_info_t{};
            info_cached_ = false;
            return status_;
        }
        fc_video_info_t fresh{};
        status_ = fc_container_info(p_, &fresh);
        if (status_ == FC_OK) {
            info_cache_ = fresh;
            info_cached_ = true;
        } else {
            info_cache_ = fc_video_info_t{};
            info_cached_ = false;
        }
        return status_;
    }

    Image extract_frame(std::uint32_t stream_index, std::int64_t timestamp_us) const noexcept
    {
        if (p_ == nullptr) {
            status_ = FC_ERR_INVALID_ARG;
            return Image(nullptr, FC_ERR_INVALID_ARG);
        }
        fc_image_t *p = nullptr;
        status_ = fc_container_extract_frame(p_, stream_index, timestamp_us, &p);
        if (status_ != FC_OK && p != nullptr) {
            fc_image_destroy(p);
            p = nullptr;
        }
        return Image(p, status_);
    }

  private:
    Container(fc_container_t *p, fc_status_t status) noexcept : p_(p), status_(status)
    {
    }

    fc_container_t *p_ = nullptr;
    mutable fc_status_t status_ = FC_OK;
    mutable fc_video_info_t info_cache_{};
    mutable bool info_cached_ = false;
};

inline Image decode_png(const std::uint8_t *data, std::size_t len) noexcept
{
    if (data == nullptr) {
        return Image(nullptr, FC_ERR_INVALID_ARG);
    }
    fc_image_t *p = nullptr;
    fc_status_t status = fc_png_decode(data, len, &p);
    if (status != FC_OK && p != nullptr) {
        fc_image_destroy(p);
        p = nullptr;
    }
    return Image(p, status);
}

inline Image decode_png(const std::vector<std::uint8_t> &data) noexcept
{
    return decode_png(data.data(), data.size());
}

inline Image decode_jpeg(const std::uint8_t *data, std::size_t len) noexcept
{
    if (data == nullptr) {
        return Image(nullptr, FC_ERR_INVALID_ARG);
    }
    fc_image_t *p = nullptr;
    fc_status_t status = fc_jpeg_decode(data, len, &p);
    if (status != FC_OK && p != nullptr) {
        fc_image_destroy(p);
        p = nullptr;
    }
    return Image(p, status);
}

inline Image decode_jpeg(const std::vector<std::uint8_t> &data) noexcept
{
    return decode_jpeg(data.data(), data.size());
}

inline AudioBuffer decode_wav(const std::uint8_t *data, std::size_t len) noexcept
{
    if (data == nullptr) {
        return AudioBuffer(nullptr, FC_ERR_INVALID_ARG);
    }
    fc_audio_buffer_t *p = nullptr;
    fc_status_t status = fc_wav_decode(data, len, &p);
    if (status != FC_OK && p != nullptr) {
        fc_audio_destroy(p);
        p = nullptr;
    }
    return AudioBuffer(p, status);
}

inline AudioBuffer decode_wav(const std::vector<std::uint8_t> &data) noexcept
{
    return decode_wav(data.data(), data.size());
}

namespace detail {
template <typename Encode>
inline fc_status_t encode_to_vector(Encode &&encode, std::vector<std::uint8_t> &out)
{
    fc_buffer_t buf{};
    fc_buffer_init(&buf);
    fc_status_t status = encode(&buf);
    if (status == FC_OK && buf.len > 0u) {
        try {
            out.assign(buf.data, buf.data + buf.len);
        } catch (...) {
            fc_buffer_free(&buf);
            throw;
        }
    }
    fc_buffer_free(&buf);
    return status;
}
} // namespace detail

/* encode_* return an empty vector on a FrameCore error (invalid or
 * empty input included) and may throw only std::bad_alloc. */
inline std::vector<std::uint8_t> encode_png(const Image &image)
{
    if (!image.valid()) {
        return {};
    }
    std::vector<std::uint8_t> out;
    fc_status_t status = detail::encode_to_vector(
        [&image](fc_buffer_t *buf) { return fc_png_encode(image.get(), buf); }, out);
    if (status != FC_OK) {
        out.clear();
    }
    return out;
}

inline std::vector<std::uint8_t> encode_jpeg(const Image &image, int quality)
{
    if (!image.valid()) {
        return {};
    }
    std::vector<std::uint8_t> out;
    fc_status_t status = detail::encode_to_vector(
        [&image, quality](fc_buffer_t *buf) { return fc_jpeg_encode(image.get(), buf, quality); },
        out);
    if (status != FC_OK) {
        out.clear();
    }
    return out;
}

inline std::vector<std::uint8_t> encode_wav(const AudioBuffer &buffer)
{
    if (!buffer.valid()) {
        return {};
    }
    std::vector<std::uint8_t> out;
    fc_status_t status = detail::encode_to_vector(
        [&buffer](fc_buffer_t *buf) { return fc_wav_encode(buffer.get(), buf); }, out);
    if (status != FC_OK) {
        out.clear();
    }
    return out;
}

} // namespace framecore
