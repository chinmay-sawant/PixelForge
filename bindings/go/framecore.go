// Package framecore provides cgo bindings for a subset of the FrameCore
// C library: images (PNG/JPEG), pixel conversion, and audio buffers (WAV).
//
// The C library must be built first into the repository-root build/
// directory (see README.md in this directory). Linking is static via
// -lframecore and requires CGO_ENABLED=1.
package framecore

/*
#cgo CFLAGS: -I${SRCDIR}/../../include
#cgo LDFLAGS: -L${SRCDIR}/../../build -lframecore -lm -lpthread
#include <framecore/fc_error.h>
#include <framecore/fc_buffer.h>
#include <framecore/fc_image.h>
#include <framecore/fc_png.h>
#include <framecore/fc_jpeg.h>
#include <framecore/fc_audio.h>
#include <framecore/fc_wav.h>
*/
import "C"

import (
	"runtime"
	"unsafe"
)

// Status mirrors the C fc_status_t enum (see fc_error.h).
type Status int32

const (
	StatusOK            Status = Status(C.FC_OK)
	StatusInvalidArg    Status = Status(C.FC_ERR_INVALID_ARG)
	StatusOOM           Status = Status(C.FC_ERR_OOM)
	StatusIO            Status = Status(C.FC_ERR_IO)
	StatusInvalidFormat Status = Status(C.FC_ERR_INVALID_FORMAT)
	StatusTruncated     Status = Status(C.FC_ERR_TRUNCATED)
	StatusUnsupported   Status = Status(C.FC_ERR_UNSUPPORTED)
	StatusOverflow      Status = Status(C.FC_ERR_OVERFLOW)
	StatusBounds        Status = Status(C.FC_ERR_BOUNDS)
	StatusNotFound      Status = Status(C.FC_ERR_NOT_FOUND)
	StatusInternal      Status = Status(C.FC_ERR_INTERNAL)
	StatusCanceled      Status = Status(C.FC_ERR_CANCELED)
)

// Error returns the C string for the status via fc_status_str.
func (s Status) Error() string {
	return C.GoString(C.fc_status_str(C.fc_status_t(s)))
}

func statusErr(st C.fc_status_t) error {
	s := Status(st)
	if s == StatusOK {
		return nil
	}
	return s
}

// Format is the C fc_pixel_format_t type.
type Format = C.fc_pixel_format_t

const (
	FormatUnknown    Format = C.FC_PIXFMT_UNKNOWN
	FormatGray8      Format = C.FC_PIXFMT_GRAY8
	FormatGrayAlpha8 Format = C.FC_PIXFMT_GRAY_ALPHA8
	FormatRGB24      Format = C.FC_PIXFMT_RGB24
	FormatBGR24      Format = C.FC_PIXFMT_BGR24
	FormatRGBA32     Format = C.FC_PIXFMT_RGBA32
	FormatBGRA32     Format = C.FC_PIXFMT_BGRA32
)

// AudioFormat is the C fc_audio_format_t type.
type AudioFormat = C.fc_audio_format_t

const (
	AudioFormatUnknown AudioFormat = C.FC_AUDIO_FMT_UNKNOWN
	AudioFormatU8      AudioFormat = C.FC_AUDIO_FMT_U8
	AudioFormatS16     AudioFormat = C.FC_AUDIO_FMT_S16
	AudioFormatS24     AudioFormat = C.FC_AUDIO_FMT_S24
	AudioFormatS32     AudioFormat = C.FC_AUDIO_FMT_S32
	AudioFormatF32     AudioFormat = C.FC_AUDIO_FMT_F32
)

// Image wraps a C fc_image_t. Call Close when done; a finalizer is also
// registered as a safety net. Image is not safe for concurrent use.
type Image struct {
	ptr *C.fc_image_t
}

func wrapImage(p *C.fc_image_t) *Image {
	img := &Image{ptr: p}
	runtime.SetFinalizer(img, func(im *Image) {
		if im.ptr != nil {
			C.fc_image_destroy(im.ptr)
			im.ptr = nil
		}
	})
	return img
}

// NewImage creates a zero-filled image.
func NewImage(width, height uint32, format Format) (*Image, error) {
	var out *C.fc_image_t
	st := C.fc_image_create(C.uint32_t(width), C.uint32_t(height), C.fc_pixel_format_t(format), &out)
	if err := statusErr(st); err != nil {
		return nil, err
	}
	return wrapImage(out), nil
}

// Close frees the underlying C image. It is idempotent.
func (im *Image) Close() error {
	if im == nil || im.ptr == nil {
		return nil
	}
	runtime.SetFinalizer(im, nil)
	C.fc_image_destroy(im.ptr)
	im.ptr = nil
	return nil
}

func (im *Image) valid() error {
	if im == nil || im.ptr == nil {
		return StatusInvalidArg
	}
	return nil
}

// Width returns the image width in pixels, or 0 if closed/nil.
func (im *Image) Width() uint32 {
	if im == nil || im.ptr == nil {
		return 0
	}
	return uint32(im.ptr.width)
}

// Height returns the image height in pixels, or 0 if closed/nil.
func (im *Image) Height() uint32 {
	if im == nil || im.ptr == nil {
		return 0
	}
	return uint32(im.ptr.height)
}

// Format returns the pixel format, or FormatUnknown if closed/nil.
func (im *Image) Format() Format {
	if im == nil || im.ptr == nil {
		return FormatUnknown
	}
	return Format(im.ptr.format)
}

// Pixel returns the pixel at (x, y) as r, g, b, a.
func (im *Image) Pixel(x, y uint32) (r, g, b, a uint8, err error) {
	if err := im.valid(); err != nil {
		return 0, 0, 0, 0, err
	}
	var px C.fc_pixel_t
	st := C.fc_image_get_pixel(im.ptr, C.uint32_t(x), C.uint32_t(y), &px)
	if err := statusErr(st); err != nil {
		return 0, 0, 0, 0, err
	}
	return uint8(px.r), uint8(px.g), uint8(px.b), uint8(px.a), nil
}

// SetPixel sets the pixel at (x, y).
func (im *Image) SetPixel(x, y uint32, r, g, b, a uint8) error {
	if err := im.valid(); err != nil {
		return err
	}
	px := C.fc_pixel_t{r: C.uint8_t(r), g: C.uint8_t(g), b: C.uint8_t(b), a: C.uint8_t(a)}
	return statusErr(C.fc_image_set_pixel(im.ptr, C.uint32_t(x), C.uint32_t(y), px))
}

// Fill fills the image with a solid color.
func (im *Image) Fill(r, g, b, a uint8) error {
	if err := im.valid(); err != nil {
		return err
	}
	px := C.fc_pixel_t{r: C.uint8_t(r), g: C.uint8_t(g), b: C.uint8_t(b), a: C.uint8_t(a)}
	return statusErr(C.fc_image_fill(im.ptr, px))
}

// Clone returns a deep copy of the image.
func (im *Image) Clone() (*Image, error) {
	if err := im.valid(); err != nil {
		return nil, err
	}
	var out *C.fc_image_t
	if err := statusErr(C.fc_image_clone(im.ptr, &out)); err != nil {
		return nil, err
	}
	return wrapImage(out), nil
}

// Convert returns a copy of the image in the given format.
func (im *Image) Convert(format Format) (*Image, error) {
	if err := im.valid(); err != nil {
		return nil, err
	}
	var out *C.fc_image_t
	if err := statusErr(C.fc_image_convert(im.ptr, C.fc_pixel_format_t(format), &out)); err != nil {
		return nil, err
	}
	return wrapImage(out), nil
}

func (im *Image) encodePNG() ([]byte, error) {
	var buf C.fc_buffer_t
	C.fc_buffer_init(&buf)
	defer C.fc_buffer_free(&buf)
	if err := statusErr(C.fc_png_encode(im.ptr, &buf)); err != nil {
		return nil, err
	}
	if buf.len == 0 {
		return []byte{}, nil
	}
	return C.GoBytes(unsafe.Pointer(buf.data), C.int(buf.len)), nil
}

// EncodePNG encodes the image as PNG.
func (im *Image) EncodePNG() ([]byte, error) {
	if err := im.valid(); err != nil {
		return nil, err
	}
	return im.encodePNG()
}

// EncodeJPEG encodes the image as baseline JPEG at the given quality (1..100).
// Alpha is dropped by the C encoder.
func (im *Image) EncodeJPEG(quality int) ([]byte, error) {
	if err := im.valid(); err != nil {
		return nil, err
	}
	var buf C.fc_buffer_t
	C.fc_buffer_init(&buf)
	defer C.fc_buffer_free(&buf)
	if err := statusErr(C.fc_jpeg_encode(im.ptr, &buf, C.int(quality))); err != nil {
		return nil, err
	}
	if buf.len == 0 {
		return []byte{}, nil
	}
	return C.GoBytes(unsafe.Pointer(buf.data), C.int(buf.len)), nil
}

// DecodePNG decodes PNG data into an Image.
func DecodePNG(data []byte) (*Image, error) {
	if len(data) == 0 {
		return nil, StatusInvalidArg
	}
	var out *C.fc_image_t
	st := C.fc_png_decode((*C.uint8_t)(unsafe.Pointer(&data[0])), C.size_t(len(data)), &out)
	if err := statusErr(st); err != nil {
		return nil, err
	}
	return wrapImage(out), nil
}

// DecodeJPEG decodes baseline JPEG data into an Image.
func DecodeJPEG(data []byte) (*Image, error) {
	if len(data) == 0 {
		return nil, StatusInvalidArg
	}
	var out *C.fc_image_t
	st := C.fc_jpeg_decode((*C.uint8_t)(unsafe.Pointer(&data[0])), C.size_t(len(data)), &out)
	if err := statusErr(st); err != nil {
		return nil, err
	}
	return wrapImage(out), nil
}

// AudioBuffer wraps a C fc_audio_buffer_t. Call Close when done; a finalizer
// is also registered as a safety net. Not safe for concurrent use.
type AudioBuffer struct {
	ptr *C.fc_audio_buffer_t
}

func wrapAudio(p *C.fc_audio_buffer_t) *AudioBuffer {
	buf := &AudioBuffer{ptr: p}
	runtime.SetFinalizer(buf, func(ab *AudioBuffer) {
		if ab.ptr != nil {
			C.fc_audio_destroy(ab.ptr)
			ab.ptr = nil
		}
	})
	return buf
}

// NewAudioBuffer creates an audio buffer with the given properties.
func NewAudioBuffer(sampleRate, channels uint32, format AudioFormat, frames uint64) (*AudioBuffer, error) {
	var out *C.fc_audio_buffer_t
	st := C.fc_audio_create(C.uint32_t(sampleRate), C.uint32_t(channels),
		C.fc_audio_format_t(format), C.uint64_t(frames), &out)
	if err := statusErr(st); err != nil {
		return nil, err
	}
	return wrapAudio(out), nil
}

// Close frees the underlying C buffer. It is idempotent.
func (ab *AudioBuffer) Close() error {
	if ab == nil || ab.ptr == nil {
		return nil
	}
	runtime.SetFinalizer(ab, nil)
	C.fc_audio_destroy(ab.ptr)
	ab.ptr = nil
	return nil
}

func (ab *AudioBuffer) valid() error {
	if ab == nil || ab.ptr == nil {
		return StatusInvalidArg
	}
	return nil
}

// Frames returns the number of frames (samples per channel), or 0 if closed/nil.
func (ab *AudioBuffer) Frames() uint64 {
	if ab == nil || ab.ptr == nil {
		return 0
	}
	return uint64(ab.ptr.frames)
}

// Channels returns the channel count, or 0 if closed/nil.
func (ab *AudioBuffer) Channels() uint32 {
	if ab == nil || ab.ptr == nil {
		return 0
	}
	return uint32(ab.ptr.channels)
}

// SampleRate returns the sample rate in Hz, or 0 if closed/nil.
func (ab *AudioBuffer) SampleRate() uint32 {
	if ab == nil || ab.ptr == nil {
		return 0
	}
	return uint32(ab.ptr.sample_rate)
}

// Format returns the sample format, or AudioFormatUnknown if closed/nil.
func (ab *AudioBuffer) Format() AudioFormat {
	if ab == nil || ab.ptr == nil {
		return AudioFormatUnknown
	}
	return AudioFormat(ab.ptr.format)
}

// SetSampleF32 sets a sample (clamped to [-1, 1] by the C library).
func (ab *AudioBuffer) SetSampleF32(frame uint64, channel uint32, value float32) error {
	if err := ab.valid(); err != nil {
		return err
	}
	return statusErr(C.fc_audio_set_sample_f32(ab.ptr, C.uint64_t(frame), C.uint32_t(channel), C.float(value)))
}

// GetSampleF32 returns a sample in [-1, 1] range semantics.
func (ab *AudioBuffer) GetSampleF32(frame uint64, channel uint32) (float32, error) {
	if err := ab.valid(); err != nil {
		return 0, err
	}
	var v C.float
	if err := statusErr(C.fc_audio_get_sample_f32(ab.ptr, C.uint64_t(frame), C.uint32_t(channel), &v)); err != nil {
		return 0, err
	}
	return float32(v), nil
}

// Convert returns a copy of the buffer in the given sample format.
func (ab *AudioBuffer) Convert(format AudioFormat) (*AudioBuffer, error) {
	if err := ab.valid(); err != nil {
		return nil, err
	}
	var out *C.fc_audio_buffer_t
	if err := statusErr(C.fc_audio_convert(ab.ptr, C.fc_audio_format_t(format), &out)); err != nil {
		return nil, err
	}
	return wrapAudio(out), nil
}

// EncodeWAV encodes the buffer as WAV.
func (ab *AudioBuffer) EncodeWAV() ([]byte, error) {
	if err := ab.valid(); err != nil {
		return nil, err
	}
	var buf C.fc_buffer_t
	C.fc_buffer_init(&buf)
	defer C.fc_buffer_free(&buf)
	if err := statusErr(C.fc_wav_encode(ab.ptr, &buf)); err != nil {
		return nil, err
	}
	if buf.len == 0 {
		return []byte{}, nil
	}
	return C.GoBytes(unsafe.Pointer(buf.data), C.int(buf.len)), nil
}

// DecodeWAV decodes WAV data into an AudioBuffer.
func DecodeWAV(data []byte) (*AudioBuffer, error) {
	if len(data) == 0 {
		return nil, StatusInvalidArg
	}
	var out *C.fc_audio_buffer_t
	st := C.fc_wav_decode((*C.uint8_t)(unsafe.Pointer(&data[0])), C.size_t(len(data)), &out)
	if err := statusErr(st); err != nil {
		return nil, err
	}
	return wrapAudio(out), nil
}
