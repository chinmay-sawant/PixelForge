#![allow(non_camel_case_types, dead_code)]
//! Rust bindings for the FrameCore C multimedia library.
//!
//! This crate exposes a small, safe subset of the C API: image creation and
//! pixel access, PNG/JPEG encode/decode via in-memory buffers, and audio
//! buffers with WAV encode/decode. Ownership follows the C side: creating
//! or decoding a value hands the Rust wrapper a heap pointer owned by
//! `fc_image_t`/`fc_audio_buffer_t`, and `Drop` calls the matching C
//! `fc_*_destroy` function exactly once.

use std::ffi::{c_int, c_void};
use std::fmt;
use std::ptr::NonNull;

// ---------------------------------------------------------------------------
// Status
// ---------------------------------------------------------------------------

/// Mirror of C `fc_status_t` (an `int`-sized enum). `FC_OK` (0) is success;
/// every negative value is an error.
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub struct Status(pub c_int);

impl fmt::Debug for Status {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let name = match self.0 {
            0 => "FC_OK",
            -1 => "FC_ERR_INVALID_ARG",
            -2 => "FC_ERR_OOM",
            -3 => "FC_ERR_IO",
            -4 => "FC_ERR_INVALID_FORMAT",
            -5 => "FC_ERR_TRUNCATED",
            -6 => "FC_ERR_UNSUPPORTED",
            -7 => "FC_ERR_OVERFLOW",
            -8 => "FC_ERR_BOUNDS",
            -9 => "FC_ERR_NOT_FOUND",
            -10 => "FC_ERR_INTERNAL",
            -11 => "FC_ERR_CANCELED",
            _ => return write!(f, "Status({})", self.0),
        };
        f.write_str(name)
    }
}

impl fmt::Display for Status {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        // Display via Debug, per the binding design.
        write!(f, "{:?}", self)
    }
}

impl std::error::Error for Status {}

pub const FC_OK: Status = Status(0);
pub const FC_ERR_INVALID_ARG: Status = Status(-1);
pub const FC_ERR_OOM: Status = Status(-2);
pub const FC_ERR_IO: Status = Status(-3);
pub const FC_ERR_INVALID_FORMAT: Status = Status(-4);
pub const FC_ERR_TRUNCATED: Status = Status(-5);
pub const FC_ERR_UNSUPPORTED: Status = Status(-6);
pub const FC_ERR_OVERFLOW: Status = Status(-7);
pub const FC_ERR_BOUNDS: Status = Status(-8);
pub const FC_ERR_NOT_FOUND: Status = Status(-9);
pub const FC_ERR_INTERNAL: Status = Status(-10);
pub const FC_ERR_CANCELED: Status = Status(-11);

pub type fc_status_t = c_int;

fn check(status: fc_status_t) -> Result<(), Status> {
    let s = Status(status);
    if s == FC_OK {
        Ok(())
    } else {
        Err(s)
    }
}

// ---------------------------------------------------------------------------
// Pixel / audio format constants (mirror the C enums, verified against
// include/framecore/fc_image.h and fc_audio.h)
// ---------------------------------------------------------------------------

pub type fc_pixel_format_t = c_int;
pub const FC_PIXFMT_UNKNOWN: fc_pixel_format_t = 0;
pub const FC_PIXFMT_GRAY8: fc_pixel_format_t = 1;
pub const FC_PIXFMT_GRAY_ALPHA8: fc_pixel_format_t = 2;
pub const FC_PIXFMT_RGB24: fc_pixel_format_t = 3;
pub const FC_PIXFMT_BGR24: fc_pixel_format_t = 4;
pub const FC_PIXFMT_RGBA32: fc_pixel_format_t = 5;
pub const FC_PIXFMT_BGRA32: fc_pixel_format_t = 6;

pub type fc_audio_format_t = c_int;
pub const FC_AUDIO_FMT_UNKNOWN: fc_audio_format_t = 0;
pub const FC_AUDIO_FMT_U8: fc_audio_format_t = 1;
pub const FC_AUDIO_FMT_S16: fc_audio_format_t = 2;
pub const FC_AUDIO_FMT_S24: fc_audio_format_t = 3;
pub const FC_AUDIO_FMT_S32: fc_audio_format_t = 4;
pub const FC_AUDIO_FMT_F32: fc_audio_format_t = 5;

// ---------------------------------------------------------------------------
// #[repr(C)] mirrors of the C structs. Field order/types are copied from
// the headers; on LP64 these layouts (and therefore sizes) match C exactly.
// ---------------------------------------------------------------------------

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct fc_pixel_t {
    pub r: u8,
    pub g: u8,
    pub b: u8,
    pub a: u8,
}

impl fc_pixel_t {
    pub const fn new(r: u8, g: u8, b: u8, a: u8) -> Self {
        fc_pixel_t { r, g, b, a }
    }
    pub const fn rgb(r: u8, g: u8, b: u8) -> Self {
        fc_pixel_t { r, g, b, a: 255 }
    }
}

#[repr(C)]
pub struct fc_image_t {
    pub width: u32,
    pub height: u32,
    pub format: fc_pixel_format_t,
    pub data: *mut u8,
    pub stride: usize,
    pub data_size: usize,
}

#[repr(C)]
pub struct fc_audio_buffer_t {
    pub sample_rate: u32,
    pub channels: u32,
    pub frames: u64,
    pub format: fc_audio_format_t,
    pub data: *mut u8,
    pub data_size: usize,
}

#[repr(C)]
pub struct fc_buffer_t {
    pub data: *mut u8,
    pub len: usize,
    pub cap: usize,
}

// ---------------------------------------------------------------------------
// Raw FFI declarations (subset of the C API used by the safe wrappers)
// ---------------------------------------------------------------------------

extern "C" {
    fn fc_image_num_channels(format: fc_pixel_format_t) -> c_int;
    fn fc_image_create(
        width: u32,
        height: u32,
        format: fc_pixel_format_t,
        out: *mut *mut fc_image_t,
    ) -> fc_status_t;
    fn fc_image_destroy(image: *mut fc_image_t);
    fn fc_image_clone(src: *const fc_image_t, out: *mut *mut fc_image_t) -> fc_status_t;
    fn fc_image_fill(image: *const fc_image_t, color: fc_pixel_t) -> fc_status_t;
    fn fc_image_get_pixel(
        image: *const fc_image_t,
        x: u32,
        y: u32,
        out: *mut fc_pixel_t,
    ) -> fc_status_t;
    fn fc_image_set_pixel(
        image: *mut fc_image_t,
        x: u32,
        y: u32,
        color: fc_pixel_t,
    ) -> fc_status_t;
    fn fc_image_convert(
        src: *const fc_image_t,
        format: fc_pixel_format_t,
        out: *mut *mut fc_image_t,
    ) -> fc_status_t;

    fn fc_png_encode(image: *const fc_image_t, out: *mut fc_buffer_t) -> fc_status_t;
    fn fc_png_decode(data: *const u8, len: usize, out: *mut *mut fc_image_t) -> fc_status_t;
    fn fc_jpeg_encode(
        image: *const fc_image_t,
        out: *mut fc_buffer_t,
        quality: c_int,
    ) -> fc_status_t;
    fn fc_jpeg_decode(data: *const u8, len: usize, out: *mut *mut fc_image_t) -> fc_status_t;

    fn fc_audio_create(
        sample_rate: u32,
        channels: u32,
        format: fc_audio_format_t,
        frames: u64,
        out: *mut *mut fc_audio_buffer_t,
    ) -> fc_status_t;
    fn fc_audio_destroy(buf: *mut fc_audio_buffer_t);
    fn fc_audio_convert(
        src: *const fc_audio_buffer_t,
        format: fc_audio_format_t,
        out: *mut *mut fc_audio_buffer_t,
    ) -> fc_status_t;
    fn fc_audio_get_sample_f32(
        buf: *const fc_audio_buffer_t,
        frame: u64,
        channel: u32,
        out: *mut f32,
    ) -> fc_status_t;
    fn fc_audio_set_sample_f32(
        buf: *mut fc_audio_buffer_t,
        frame: u64,
        channel: u32,
        value: f32,
    ) -> fc_status_t;

    fn fc_wav_encode(buf: *const fc_audio_buffer_t, out: *mut fc_buffer_t) -> fc_status_t;
    fn fc_wav_decode(
        data: *const u8,
        len: usize,
        out: *mut *mut fc_audio_buffer_t,
    ) -> fc_status_t;

    fn fc_buffer_init(buf: *mut fc_buffer_t);
    fn fc_buffer_free(buf: *mut fc_buffer_t);
    #[allow(dead_code)]
    fn fc_buffer_append(buf: *mut fc_buffer_t, data: *const c_void, len: usize) -> fc_status_t;
}

// ---------------------------------------------------------------------------
// Safe image wrapper
// ---------------------------------------------------------------------------

/// Owned framecore image. Destroyed via `fc_image_destroy` on drop.
pub struct Image {
    ptr: NonNull<fc_image_t>,
}

impl Image {
    fn from_ptr(ptr: *mut fc_image_t) -> Result<Image, Status> {
        NonNull::new(ptr)
            .map(|ptr| Image { ptr })
            .ok_or(FC_ERR_INTERNAL)
    }

    fn as_ptr(&self) -> *const fc_image_t {
        self.ptr.as_ptr()
    }

    fn as_mut_ptr(&self) -> *mut fc_image_t {
        self.ptr.as_ptr()
    }

    /// Allocate a zero-initialized image. Zero dimensions, an unknown
    /// format, or over-limit sizes return an error from C.
    pub fn create(
        width: u32,
        height: u32,
        format: fc_pixel_format_t,
    ) -> Result<Image, Status> {
        let mut out: *mut fc_image_t = std::ptr::null_mut();
        check(unsafe { fc_image_create(width, height, format, &mut out) })?;
        Image::from_ptr(out)
    }

    pub fn decode_png(bytes: &[u8]) -> Result<Image, Status> {
        let mut out: *mut fc_image_t = std::ptr::null_mut();
        check(unsafe { fc_png_decode(bytes.as_ptr(), bytes.len(), &mut out) })?;
        Image::from_ptr(out)
    }

    pub fn decode_jpeg(bytes: &[u8]) -> Result<Image, Status> {
        let mut out: *mut fc_image_t = std::ptr::null_mut();
        check(unsafe { fc_jpeg_decode(bytes.as_ptr(), bytes.len(), &mut out) })?;
        Image::from_ptr(out)
    }

    pub fn width(&self) -> u32 {
        unsafe { (*self.as_ptr()).width }
    }

    pub fn height(&self) -> u32 {
        unsafe { (*self.as_ptr()).height }
    }

    pub fn format(&self) -> fc_pixel_format_t {
        unsafe { (*self.as_ptr()).format }
    }

    pub fn num_channels(&self) -> c_int {
        unsafe { fc_image_num_channels(self.format()) }
    }

    pub fn get_pixel(&self, x: u32, y: u32) -> Result<fc_pixel_t, Status> {
        let mut px = fc_pixel_t::default();
        check(unsafe { fc_image_get_pixel(self.as_ptr(), x, y, &mut px) })?;
        Ok(px)
    }

    pub fn set_pixel(&mut self, x: u32, y: u32, color: fc_pixel_t) -> Result<(), Status> {
        check(unsafe { fc_image_set_pixel(self.as_mut_ptr(), x, y, color) })
    }

    pub fn fill(&mut self, color: fc_pixel_t) -> Result<(), Status> {
        check(unsafe { fc_image_fill(self.as_ptr(), color) })
    }

    pub fn clone_image(&self) -> Result<Image, Status> {
        let mut out: *mut fc_image_t = std::ptr::null_mut();
        check(unsafe { fc_image_clone(self.as_ptr(), &mut out) })?;
        Image::from_ptr(out)
    }

    pub fn convert(&self, format: fc_pixel_format_t) -> Result<Image, Status> {
        let mut out: *mut fc_image_t = std::ptr::null_mut();
        check(unsafe { fc_image_convert(self.as_ptr(), format, &mut out) })?;
        Image::from_ptr(out)
    }

    pub fn encode_png(&self) -> Result<Vec<u8>, Status> {
        encode_via_buffer(|buf| unsafe { fc_png_encode(self.as_ptr(), buf) })
    }

    /// `quality` is 1..=100 per the C encoder.
    pub fn encode_jpeg(&self, quality: c_int) -> Result<Vec<u8>, Status> {
        encode_via_buffer(|buf| unsafe { fc_jpeg_encode(self.as_ptr(), buf, quality) })
    }
}

impl Drop for Image {
    fn drop(&mut self) {
        unsafe { fc_image_destroy(self.ptr.as_ptr()) }
    }
}

// ---------------------------------------------------------------------------
// Safe audio wrapper
// ---------------------------------------------------------------------------

/// Owned framecore audio buffer. Destroyed via `fc_audio_destroy` on drop.
pub struct AudioBuffer {
    ptr: NonNull<fc_audio_buffer_t>,
}

impl AudioBuffer {
    fn from_ptr(ptr: *mut fc_audio_buffer_t) -> Result<AudioBuffer, Status> {
        NonNull::new(ptr)
            .map(|ptr| AudioBuffer { ptr })
            .ok_or(FC_ERR_INTERNAL)
    }

    fn as_ptr(&self) -> *const fc_audio_buffer_t {
        self.ptr.as_ptr()
    }

    fn as_mut_ptr(&self) -> *mut fc_audio_buffer_t {
        self.ptr.as_ptr()
    }

    /// Allocate a zero-initialized audio buffer.
    pub fn create(
        sample_rate: u32,
        channels: u32,
        format: fc_audio_format_t,
        frames: u64,
    ) -> Result<AudioBuffer, Status> {
        let mut out: *mut fc_audio_buffer_t = std::ptr::null_mut();
        check(unsafe {
            fc_audio_create(sample_rate, channels, format, frames, &mut out)
        })?;
        AudioBuffer::from_ptr(out)
    }

    pub fn decode_wav(bytes: &[u8]) -> Result<AudioBuffer, Status> {
        let mut out: *mut fc_audio_buffer_t = std::ptr::null_mut();
        check(unsafe { fc_wav_decode(bytes.as_ptr(), bytes.len(), &mut out) })?;
        AudioBuffer::from_ptr(out)
    }

    pub fn sample_rate(&self) -> u32 {
        unsafe { (*self.as_ptr()).sample_rate }
    }

    pub fn channels(&self) -> u32 {
        unsafe { (*self.as_ptr()).channels }
    }

    pub fn frames(&self) -> u64 {
        unsafe { (*self.as_ptr()).frames }
    }

    pub fn format(&self) -> fc_audio_format_t {
        unsafe { (*self.as_ptr()).format }
    }

    pub fn get_sample_f32(&self, frame: u64, channel: u32) -> Result<f32, Status> {
        let mut v: f32 = 0.0;
        check(unsafe {
            fc_audio_get_sample_f32(self.as_ptr(), frame, channel, &mut v)
        })?;
        Ok(v)
    }

    pub fn set_sample_f32(
        &mut self,
        frame: u64,
        channel: u32,
        value: f32,
    ) -> Result<(), Status> {
        check(unsafe {
            fc_audio_set_sample_f32(self.as_mut_ptr(), frame, channel, value)
        })
    }

    pub fn convert(&self, format: fc_audio_format_t) -> Result<AudioBuffer, Status> {
        let mut out: *mut fc_audio_buffer_t = std::ptr::null_mut();
        check(unsafe { fc_audio_convert(self.as_ptr(), format, &mut out) })?;
        AudioBuffer::from_ptr(out)
    }

    pub fn encode_wav(&self) -> Result<Vec<u8>, Status> {
        encode_via_buffer(|buf| unsafe { fc_wav_encode(self.as_ptr(), buf) })
    }
}

impl Drop for AudioBuffer {
    fn drop(&mut self) {
        unsafe { fc_audio_destroy(self.ptr.as_ptr()) }
    }
}

// ---------------------------------------------------------------------------
// Shared encode helper: run a C encoder into an fc_buffer_t, copy the bytes
// out, and always free the C buffer.
// ---------------------------------------------------------------------------

fn encode_via_buffer<F>(encode: F) -> Result<Vec<u8>, Status>
where
    F: FnOnce(*mut fc_buffer_t) -> fc_status_t,
{
    let mut buf = fc_buffer_t {
        data: std::ptr::null_mut(),
        len: 0,
        cap: 0,
    };
    unsafe { fc_buffer_init(&mut buf) };
    let status = encode(&mut buf);
    let result = check(status).map(|()| {
        if buf.len == 0 || buf.data.is_null() {
            Vec::new()
        } else {
            // SAFETY: the C encoder owns `buf.data` with `buf.len` bytes
            // valid for the lifetime of `buf`, freed just below.
            unsafe { std::slice::from_raw_parts(buf.data, buf.len) }.to_vec()
        }
    });
    unsafe { fc_buffer_free(&mut buf) };
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    // Layout sanity: on 64-bit targets the #[repr(C)] mirrors above must
    // match the C structs byte-for-byte (4+4+4 pad + 8+8+8 = 40, etc.).
    // There is no FFI size query in C, so identical field layout on LP64
    // is the guarantee; these asserts pin the Rust side down.
    #[cfg(target_pointer_width = "64")]
    #[test]
    fn struct_sizes_match_c_on_lp64() {
        assert_eq!(std::mem::size_of::<fc_pixel_t>(), 4);
        assert_eq!(std::mem::size_of::<fc_image_t>(), 40);
        assert_eq!(std::mem::size_of::<fc_audio_buffer_t>(), 40);
        assert_eq!(std::mem::size_of::<fc_buffer_t>(), 24);
    }

    #[test]
    fn canceled_status_synced_with_fc_error_h() {
        // fc_error.h gained FC_ERR_CANCELED = -11 in wave 5; the binding
        // constants and Debug names must not lag behind it.
        assert_eq!(FC_ERR_CANCELED, Status(-11));
        assert_eq!(format!("{:?}", FC_ERR_CANCELED), "FC_ERR_CANCELED");
    }

    #[test]
    fn empty_decode_is_error_not_ub() {
        assert!(Image::decode_png(b"").is_err());
        assert!(Image::decode_jpeg(b"").is_err());
        assert!(AudioBuffer::decode_wav(b"").is_err());
    }

    #[test]
    fn wav_zero_frames_roundtrip() {
        let buf = AudioBuffer::create(8000, 1, FC_AUDIO_FMT_S16, 0).unwrap();
        assert_eq!(buf.frames(), 0);
        let encoded = buf.encode_wav().unwrap();
        assert!(!encoded.is_empty());
        let decoded = AudioBuffer::decode_wav(&encoded).unwrap();
        assert_eq!(decoded.frames(), 0);
    }

    #[test]
    fn image_create_set_get_fill_convert() {
        let mut img = Image::create(4, 3, FC_PIXFMT_RGBA32).unwrap();
        assert_eq!(img.width(), 4);
        assert_eq!(img.height(), 3);
        assert_eq!(img.format(), FC_PIXFMT_RGBA32);
        assert_eq!(img.num_channels(), 4);

        let px = fc_pixel_t::new(10, 20, 30, 40);
        img.set_pixel(1, 2, px).unwrap();
        assert_eq!(img.get_pixel(1, 2).unwrap(), px);

        let red = fc_pixel_t::new(255, 0, 0, 255);
        img.fill(red).unwrap();
        assert_eq!(img.get_pixel(0, 0).unwrap(), red);
        assert_eq!(img.get_pixel(3, 2).unwrap(), red);

        // BT.601 luma of pure red: (299*255 + 500) / 1000 = 76.
        let gray = img.convert(FC_PIXFMT_GRAY8).unwrap();
        assert_eq!(gray.format(), FC_PIXFMT_GRAY8);
        let g = gray.get_pixel(0, 0).unwrap();
        assert_eq!(g.r, 76, "red luma should be 76, got {g:?}");
        assert_eq!(g.g, 76);
        assert_eq!(g.b, 76);
        assert_eq!(g.a, 255);

        // Clone is independent storage with identical pixels.
        let mut clone = img.clone_image().unwrap();
        clone.set_pixel(0, 0, fc_pixel_t::new(1, 2, 3, 4)).unwrap();
        assert_eq!(img.get_pixel(0, 0).unwrap(), red);
        assert_eq!(clone.get_pixel(0, 0).unwrap(), fc_pixel_t::new(1, 2, 3, 4));

        // Out-of-bounds access is an error, not UB.
        assert_eq!(img.get_pixel(4, 0), Err(FC_ERR_BOUNDS));
        assert!(img.set_pixel(0, 3, red).is_err());
    }

    #[test]
    fn png_encode_decode_exact() {
        let mut img = Image::create(4, 3, FC_PIXFMT_RGBA32).unwrap();
        for y in 0..3u32 {
            for x in 0..4u32 {
                let px = fc_pixel_t::new(
                    (x * 60) as u8,
                    (y * 100) as u8,
                    ((x + y) * 30) as u8,
                    (x * 40 + y * 70) as u8,
                );
                img.set_pixel(x, y, px).unwrap();
            }
        }
        let encoded = img.encode_png().unwrap();
        assert!(!encoded.is_empty());
        let decoded = Image::decode_png(&encoded).unwrap();
        assert_eq!(decoded.width(), 4);
        assert_eq!(decoded.height(), 3);
        for y in 0..3u32 {
            for x in 0..4u32 {
                assert_eq!(decoded.get_pixel(x, y).unwrap(), img.get_pixel(x, y).unwrap());
            }
        }
    }

    #[test]
    fn jpeg_encode_decode_within_tolerance() {
        let mut img = Image::create(16, 16, FC_PIXFMT_RGB24).unwrap();
        for y in 0..16u32 {
            for x in 0..16u32 {
                let px = fc_pixel_t::rgb((x * 8) as u8, (y * 8) as u8, 100);
                img.set_pixel(x, y, px).unwrap();
            }
        }
        let encoded = img.encode_jpeg(90).unwrap();
        assert!(!encoded.is_empty());
        let decoded = Image::decode_jpeg(&encoded).unwrap();
        assert_eq!(decoded.width(), 16);
        assert_eq!(decoded.height(), 16);
        let mut max_err: i32 = 0;
        for y in 0..16u32 {
            for x in 0..16u32 {
                let want = img.get_pixel(x, y).unwrap();
                let got = decoded.get_pixel(x, y).unwrap();
                for (w, g) in [(want.r, got.r), (want.g, got.g), (want.b, got.b)] {
                    max_err = max_err.max((w as i32 - g as i32).abs());
                }
            }
        }
        assert!(max_err <= 12, "jpeg round-trip max channel error {max_err} > 12");
    }

    #[test]
    fn audio_buffer_set_get_f32() {
        let mut buf = AudioBuffer::create(44100, 2, FC_AUDIO_FMT_F32, 4).unwrap();
        assert_eq!(buf.sample_rate(), 44100);
        assert_eq!(buf.channels(), 2);
        assert_eq!(buf.frames(), 4);
        assert_eq!(buf.format(), FC_AUDIO_FMT_F32);

        buf.set_sample_f32(2, 1, 0.5).unwrap();
        assert_eq!(buf.get_sample_f32(2, 1).unwrap(), 0.5);
        assert_eq!(buf.get_sample_f32(0, 0).unwrap(), 0.0);
        assert_eq!(buf.get_sample_f32(4, 0), Err(FC_ERR_BOUNDS));

        // F32 -> S16 conversion keeps the sample close to 0.5.
        let s16 = buf.convert(FC_AUDIO_FMT_S16).unwrap();
        assert_eq!(s16.format(), FC_AUDIO_FMT_S16);
        let v = s16.get_sample_f32(2, 1).unwrap();
        assert!((v - 0.5).abs() < 0.001, "converted sample {v}");
    }

    #[test]
    fn wav_encode_decode_s16() {
        let mut buf = AudioBuffer::create(22050, 1, FC_AUDIO_FMT_S16, 4).unwrap();
        let samples = [0.5f32, -0.5, 0.25, 0.0];
        for (i, &s) in samples.iter().enumerate() {
            buf.set_sample_f32(i as u64, 0, s).unwrap();
        }
        let encoded = buf.encode_wav().unwrap();
        assert!(!encoded.is_empty());
        let decoded = AudioBuffer::decode_wav(&encoded).unwrap();
        assert_eq!(decoded.frames(), 4);
        assert_eq!(decoded.sample_rate(), 22050);
        assert_eq!(decoded.channels(), 1);
        assert_eq!(decoded.format(), FC_AUDIO_FMT_S16);
        for (i, &want) in samples.iter().enumerate() {
            let got = decoded.get_sample_f32(i as u64, 0).unwrap();
            assert!((got - want).abs() < 0.001, "frame {i}: got {got}, want {want}");
        }
    }
}
