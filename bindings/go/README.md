# FrameCore Go bindings

cgo bindings for a subset of FrameCore: images, PNG/JPEG codecs, format
conversion, and audio buffers with WAV encode/decode. Standard library only
on the Go side; all codec work happens in the C library.

## Prerequisites

- Go 1.21 or newer (`go.mod` targets 1.21)
- A C compiler (gcc or clang) — cgo requires `CGO_ENABLED=1`
- CMake 3.16+ to build `libframecore.a`

## Build the C library first

The package links statically against `libframecore.a` in the
repository-root `build/` directory (gitignored). The cgo directives in
`framecore.go` are:

```go
// #cgo CFLAGS: -I${SRCDIR}/../../include
// #cgo LDFLAGS: -L${SRCDIR}/../../build -lframecore -lm -lpthread
```

`${SRCDIR}` is this package's directory (`bindings/go/`), so
`${SRCDIR}/../../build` is `<repo>/build`. Build the library there:

```sh
# from the repository root
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
# produces build/libframecore.a
```

If you build elsewhere, adjust the `-L` path in `framecore.go` (cgo
`LDFLAGS` cannot read an environment variable for the `-L` directory).

## Use

```go
package main

import (
	"fmt"
	"log"

	framecore "framecore.local/framecore"
)

func main() {
	img, err := framecore.NewImage(4, 3, framecore.FormatRGBA32)
	if err != nil {
		log.Fatal(err)
	}
	defer img.Close()

	if err := img.SetPixel(0, 0, 255, 0, 0, 255); err != nil {
		log.Fatal(err)
	}
	png, err := img.EncodePNG()
	if err != nil {
		log.Fatal(err)
	}

	dec, err := framecore.DecodePNG(png)
	if err != nil {
		log.Fatal(err)
	}
	defer dec.Close()
	r, g, b, a, _ := dec.Pixel(0, 0)
	fmt.Printf("%dx%d pixel(0,0)=(%d,%d,%d,%d)\n", dec.Width(), dec.Height(), r, g, b, a)

	audio, err := framecore.NewAudioBuffer(44100, 2, framecore.AudioFormatF32, 1024)
	if err != nil {
		log.Fatal(err)
	}
	defer audio.Close()
	if err := audio.SetSampleF32(0, 0, 0.5); err != nil {
		log.Fatal(err)
	}
	wav, err := audio.EncodeWAV()
	if err != nil {
		log.Fatal(err)
	}
	_ = wav
}
```

Run the tests (library built as above):

```sh
cd bindings/go
CGO_ENABLED=1 go test ./...
```

Errors are returned as `framecore.Status` values, which implement the
`error` interface using the C `fc_status_str` string.

## Scope and limits

- Subset only: image create/clone/convert, pixel/fill access, PNG and
  JPEG encode/decode, and audio buffer create/convert, F32 sample access,
  and WAV encode/decode. No file I/O helpers, video, metadata, GPU, or
  threading APIs are exposed. JPEG quality is the only codec knob;
  there is no PNG compression-level control.
- Static linking: the package expects `build/libframecore.a` from a
  CMake build of this repository. It does not search system copies.
- `CGO_ENABLED=1` is required; with cgo disabled the package will not
  build.
- `Close` is idempotent; a finalizer also frees the C object if `Close`
  is forgotten. Do not use an `Image`/`AudioBuffer` concurrently from
  multiple goroutines, and do not use it after `Close`.
