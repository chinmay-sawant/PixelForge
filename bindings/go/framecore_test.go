package framecore

import (
	"math"
	"testing"
)

func mustImage(t *testing.T, w, h uint32, format Format) *Image {
	t.Helper()
	img, err := NewImage(w, h, format)
	if err != nil {
		t.Fatalf("NewImage(%d,%d): %v", w, h, err)
	}
	t.Cleanup(func() { img.Close() })
	return img
}

func TestImageRoundtripPNG(t *testing.T) {
	img := mustImage(t, 4, 3, FormatRGBA32)
	want := [4][3][4]uint8{}
	for y := uint32(0); y < 3; y++ {
		for x := uint32(0); x < 4; x++ {
			r := uint8(10 + x*40 + y*7)
			g := uint8(20 + y*60 + x*3)
			b := uint8(30 + x*11 + y*13)
			a := uint8(200 + x + y)
			want[x][y] = [4]uint8{r, g, b, a}
			if err := img.SetPixel(x, y, r, g, b, a); err != nil {
				t.Fatalf("SetPixel(%d,%d): %v", x, y, err)
			}
		}
	}
	enc, err := img.EncodePNG()
	if err != nil {
		t.Fatalf("EncodePNG: %v", err)
	}
	if len(enc) == 0 {
		t.Fatal("EncodePNG produced empty output")
	}
	dec, err := DecodePNG(enc)
	if err != nil {
		t.Fatalf("DecodePNG: %v", err)
	}
	defer dec.Close()
	if dec.Width() != 4 || dec.Height() != 3 {
		t.Fatalf("decoded size = %dx%d, want 4x3", dec.Width(), dec.Height())
	}
	for y := uint32(0); y < 3; y++ {
		for x := uint32(0); x < 4; x++ {
			r, g, b, a, err := dec.Pixel(x, y)
			if err != nil {
				t.Fatalf("Pixel(%d,%d): %v", x, y, err)
			}
			w := want[x][y]
			if r != w[0] || g != w[1] || b != w[2] || a != w[3] {
				t.Errorf("pixel (%d,%d) = (%d,%d,%d,%d), want (%d,%d,%d,%d)",
					x, y, r, g, b, a, w[0], w[1], w[2], w[3])
			}
		}
	}
}

func TestConvertGray(t *testing.T) {
	img := mustImage(t, 1, 1, FormatRGBA32)
	if err := img.SetPixel(0, 0, 255, 0, 0, 255); err != nil {
		t.Fatalf("SetPixel: %v", err)
	}
	gray, err := img.Convert(FormatGray8)
	if err != nil {
		t.Fatalf("Convert(Gray8): %v", err)
	}
	defer gray.Close()
	if gray.Format() != FormatGray8 {
		t.Fatalf("format = %v, want Gray8", gray.Format())
	}
	r, _, _, _, err := gray.Pixel(0, 0)
	if err != nil {
		t.Fatalf("Pixel: %v", err)
	}
	// ITU-R BT.601 luma of pure red (255,0,0) is 76.
	if r != 76 {
		t.Errorf("gray of red = %d, want 76", r)
	}
}

func TestJPEG(t *testing.T) {
	const w, h = 16, 16
	img := mustImage(t, w, h, FormatRGB24)
	want := [w][h][3]int{}
	for y := uint32(0); y < h; y++ {
		for x := uint32(0); x < w; x++ {
			r := int(x * 16)
			g := int(y * 16)
			b := int((x + y) * 8)
			want[x][y] = [3]int{r, g, b}
			if err := img.SetPixel(x, y, uint8(r), uint8(g), uint8(b), 255); err != nil {
				t.Fatalf("SetPixel(%d,%d): %v", x, y, err)
			}
		}
	}
	enc, err := img.EncodeJPEG(90)
	if err != nil {
		t.Fatalf("EncodeJPEG: %v", err)
	}
	dec, err := DecodeJPEG(enc)
	if err != nil {
		t.Fatalf("DecodeJPEG: %v", err)
	}
	defer dec.Close()
	if dec.Width() != w || dec.Height() != h {
		t.Fatalf("decoded size = %dx%d, want %dx%d", dec.Width(), dec.Height(), w, h)
	}
	maxErr := 0
	for y := uint32(0); y < h; y++ {
		for x := uint32(0); x < w; x++ {
			r, g, b, _, err := dec.Pixel(x, y)
			if err != nil {
				t.Fatalf("Pixel(%d,%d): %v", x, y, err)
			}
			w0 := want[x][y]
			for _, d := range []int{int(r) - w0[0], int(g) - w0[1], int(b) - w0[2]} {
				if d < 0 {
					d = -d
				}
				if d > maxErr {
					maxErr = d
				}
			}
		}
	}
	if maxErr > 12 {
		t.Errorf("JPEG roundtrip max channel error = %d, want <= 12", maxErr)
	}
}

func TestAudioWAV(t *testing.T) {
	const frames = 4
	buf, err := NewAudioBuffer(8000, 2, AudioFormatF32, frames)
	if err != nil {
		t.Fatalf("NewAudioBuffer: %v", err)
	}
	defer buf.Close()

	want := [frames][2]float32{
		{0, -1},
		{0.5, -0.5},
		{1, 0.25},
		{-0.25, 0.75},
	}
	for f := uint64(0); f < frames; f++ {
		for ch := uint32(0); ch < 2; ch++ {
			if err := buf.SetSampleF32(f, ch, want[f][ch]); err != nil {
				t.Fatalf("SetSampleF32(%d,%d): %v", f, ch, err)
			}
		}
	}
	enc, err := buf.EncodeWAV()
	if err != nil {
		t.Fatalf("EncodeWAV: %v", err)
	}
	dec, err := DecodeWAV(enc)
	if err != nil {
		t.Fatalf("DecodeWAV: %v", err)
	}
	defer dec.Close()
	if dec.Frames() != frames {
		t.Fatalf("decoded frames = %d, want %d", dec.Frames(), frames)
	}
	if dec.Channels() != 2 {
		t.Errorf("decoded channels = %d, want 2", dec.Channels())
	}
	for f := uint64(0); f < frames; f++ {
		for ch := uint32(0); ch < 2; ch++ {
			got, err := dec.GetSampleF32(f, ch)
			if err != nil {
				t.Fatalf("GetSampleF32(%d,%d): %v", f, ch, err)
			}
			if math.Abs(float64(got-want[f][ch])) > 1e-6 {
				t.Errorf("sample (%d,%d) = %v, want %v", f, ch, got, want[f][ch])
			}
		}
	}
}

func TestStatusCanceledSynced(t *testing.T) {
	// fc_error.h gained FC_ERR_CANCELED = -11 in wave 5.
	if StatusCanceled != Status(-11) {
		t.Errorf("StatusCanceled = %d, want -11", StatusCanceled)
	}
	if got := StatusCanceled.Error(); got == "" || got == "unknown error" {
		t.Errorf("StatusCanceled.Error() = %q, want a specific message", got)
	}
}

func TestAfterCloseAndNilGuards(t *testing.T) {
	img := mustImage(t, 2, 2, FormatRGBA32)
	if err := img.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	if err := img.Close(); err != nil {
		t.Errorf("second Close = %v, want nil (idempotent)", err)
	}
	if _, _, _, _, err := img.Pixel(0, 0); err == nil {
		t.Error("Pixel after Close: no error")
	}
	if err := img.SetPixel(0, 0, 1, 2, 3, 4); err == nil {
		t.Error("SetPixel after Close: no error")
	}
	if _, err := img.EncodePNG(); err == nil {
		t.Error("EncodePNG after Close: no error")
	}
	if _, err := img.EncodeJPEG(90); err == nil {
		t.Error("EncodeJPEG after Close: no error")
	}
	if _, err := img.Clone(); err == nil {
		t.Error("Clone after Close: no error")
	}
	if _, err := img.Convert(FormatGray8); err == nil {
		t.Error("Convert after Close: no error")
	}
	if img.Width() != 0 || img.Height() != 0 || img.Format() != FormatUnknown {
		t.Error("accessors after Close should report zero values")
	}

	ab, err := NewAudioBuffer(8000, 1, AudioFormatS16, 4)
	if err != nil {
		t.Fatalf("NewAudioBuffer: %v", err)
	}
	if err := ab.Close(); err != nil {
		t.Fatalf("audio Close: %v", err)
	}
	if err := ab.Close(); err != nil {
		t.Errorf("second audio Close = %v, want nil", err)
	}
	if _, err := ab.GetSampleF32(0, 0); err == nil {
		t.Error("GetSampleF32 after Close: no error")
	}
	if err := ab.SetSampleF32(0, 0, 0.5); err == nil {
		t.Error("SetSampleF32 after Close: no error")
	}
	if _, err := ab.EncodeWAV(); err == nil {
		t.Error("EncodeWAV after Close: no error")
	}
	if _, err := ab.Convert(AudioFormatF32); err == nil {
		t.Error("Convert after Close: no error")
	}

	var nilImg *Image
	if nilImg.Width() != 0 || nilImg.Height() != 0 {
		t.Error("nil Image accessors should report 0")
	}
	if _, _, _, _, err := nilImg.Pixel(0, 0); err == nil {
		t.Error("nil Pixel: no error")
	}
	if err := nilImg.Close(); err != nil {
		t.Errorf("nil Close = %v, want nil", err)
	}

	var nilAudio *AudioBuffer
	if _, err := nilAudio.GetSampleF32(0, 0); err == nil {
		t.Error("nil GetSampleF32: no error")
	}
	if _, err := nilAudio.EncodeWAV(); err == nil {
		t.Error("nil EncodeWAV: no error")
	}
}

func TestEmptyDecodeIsError(t *testing.T) {
	if _, err := DecodePNG(nil); err == nil {
		t.Error("DecodePNG(nil): no error")
	}
	if _, err := DecodePNG([]byte{}); err == nil {
		t.Error("DecodePNG(empty): no error")
	}
	if _, err := DecodeJPEG(nil); err == nil {
		t.Error("DecodeJPEG(nil): no error")
	}
	if _, err := DecodeWAV(nil); err == nil {
		t.Error("DecodeWAV(nil): no error")
	}
	// A zero-frame buffer must encode/decode cleanly, not crash.
	ab, err := NewAudioBuffer(8000, 1, AudioFormatS16, 0)
	if err != nil {
		t.Fatalf("NewAudioBuffer(frames=0): %v", err)
	}
	defer ab.Close()
	wav, err := ab.EncodeWAV()
	if err != nil {
		t.Fatalf("EncodeWAV(frames=0): %v", err)
	}
	dec, err := DecodeWAV(wav)
	if err != nil {
		t.Fatalf("DecodeWAV(frames=0): %v", err)
	}
	defer dec.Close()
	if dec.Frames() != 0 {
		t.Errorf("decoded frames = %d, want 0", dec.Frames())
	}
}

func TestStatusErrorString(t *testing.T) {
	if got := Status(-999).Error(); got != "unknown error" {
		t.Errorf("Status(-999).Error() = %q, want %q", got, "unknown error")
	}
	// Sanity: a known status must not collapse to the unknown string.
	if got := StatusInvalidArg.Error(); got == "" || got == "unknown error" {
		t.Errorf("StatusInvalidArg.Error() = %q, want a specific message", got)
	}
}
