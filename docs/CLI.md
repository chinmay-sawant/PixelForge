# fcimg command line reference

`fcimg` is the command line tool built from `tools/fcimg.c`. It is built by
default when CMake option `FC_BUILD_TOOLS` is on.

The tool works on files only. It never reads an image from stdin and never
writes an image to stdout. A file named `-` is treated as a literal path,
not as a stdin or stdout marker. The only commands that write to stdout are
`info`, `version`, `--help`, `-h` and `help`, and they write text, not image
data. Successful `convert` and transform commands print nothing.

## Usage

```text
Usage: fcimg <command> [arguments]
       fcimg --help | -h | help
       fcimg version

Commands:
  info <file>
  convert <in> <out>
  resize <in> <out> <w> <h> [nearest|bilinear|bicubic|lanczos]
  flip-h <in> <out>
  flip-v <in> <out>
  rotate90 <in> <out>    clockwise
  rotate-90 <in> <out>   counter-clockwise
  rotate180 <in> <out>
  grayscale <in> <out>
  blur <in> <out> <radius>
  gaussian <in> <out> <sigma>
  edge <in> <out>
  resample <in> <out.wav> <rate> [linear|sinc]
  gain <in> <out.wav> <gain>
  frame <in> <out.png> <timestamp_us>
  transcode <in> <out.avi>
  version
  --help | -h | help

resize filter defaults to bilinear when omitted.
resample method defaults to linear when omitted.
Output format is chosen by the output extension:
  .png .jpg .jpeg .bmp .ppm .pgm
Audio input (.wav .flac .mp3 .aac) is detected by magic bytes
first, then by extension. Audio output is .wav only:
  convert <audio-in> <out.wav>
  resample <audio-in> <out.wav> <rate> [linear|sinc]
  gain <audio-in> <out.wav> <gain>
Video input is detected by magic bytes first:
  ftyp->mp4/mov, EBML->mkv/webm, RIFF AVI->avi
  frame <video-in> <out.png> <timestamp_us>
  transcode <video-in> <out.avi>

Exit status: 0 success, 1 runtime failure (message on stderr),
             2 usage error (usage on stderr)
```

Command names are case sensitive and must be given exactly as shown. The
resize filter name and file extensions are matched without regard to case.

## Commands

### info

```text
fcimg info <file>
```

Decode `<file>` and print one line to stdout.

```text
<width>x<height> <format> pixels=<count>
```

`<format>` is one of `GRAY8`, `GRAY_ALPHA8`, `RGB24`, `BGR24`, `RGBA32`,
`BGRA32` or `UNKNOWN`.

### convert

```text
fcimg convert <in> <out>
```

Decode `<in>` and encode it to `<out>`. The output format follows the
extension of `<out>`. JPEG output uses quality 90. There is no quality
option.

### resize

```text
fcimg resize <in> <out> <w> <h> [filter]
```

Decode `<in>`, resize it to `<w>` by `<h>` pixels, and encode it to `<out>`.
`<w>` and `<h>` are unsigned decimal numbers. `[filter]` is one of
`nearest`, `bilinear`, `bicubic` or `lanczos`. When `[filter]` is omitted
the filter is `bilinear`.

### flip-h and flip-v

```text
fcimg flip-h <in> <out>
fcimg flip-v <in> <out>
```

Flip the decoded image horizontally or vertically and encode the result to
`<out>`.

### rotate90, rotate-90 and rotate180

```text
fcimg rotate90 <in> <out>
fcimg rotate-90 <in> <out>
fcimg rotate180 <in> <out>
```

Rotate the decoded image 90 degrees clockwise, 90 degrees
counter-clockwise, or 180 degrees, and encode the result to `<out>`.

### grayscale

```text
fcimg grayscale <in> <out>
```

Convert the decoded image to grayscale and encode the result to `<out>`.

### blur

```text
fcimg blur <in> <out> <radius>
```

Apply a box blur with the given `<radius>` to the decoded image and encode
the result to `<out>`. `<radius>` is an unsigned decimal number.

### gaussian

```text
fcimg gaussian <in> <out> <sigma>
```

Apply a Gaussian blur with the given `<sigma>` to the decoded image and
encode the result to `<out>`. `<sigma>` must be a positive number.

### edge

```text
fcimg edge <in> <out>
```

Run edge detection on the decoded image and encode the result to `<out>`.

### version

```text
fcimg version
```

Print `fcimg 0.1.0` to stdout and exit 0. Takes no arguments. The version
string is defined in `tools/fcimg.c` and is kept in sync with the CMake
project version by hand.

### help

```text
fcimg --help
fcimg -h
fcimg help
```

Print the usage text shown above to stdout and exit 0. Takes no other
arguments.

Note on a behavior change. Help used to print usage to stderr and exit 2.
It now prints usage to stdout and exits 0. `version` is new.

## Input formats

The input file is read in full, then identified by its first bytes.

- PNG signature for PNG.
- `FF D8` for JPEG.
- `BM` for BMP.
- `P` followed by a digit from `1` to `6` for PPM and PGM.

If none of those signatures match, the input extension is used instead.
Accepted extensions are `.png`, `.jpg`, `.jpeg`, `.bmp`, `.ppm` and `.pgm`,
matched without regard to case. An empty file, or a file that matches
neither by signature nor by extension, fails with an invalid format error.

So a PNG file named `photo.dat` still decodes, because the signature wins.
A file with no recognisable signature and an unknown extension does not.

## Output formats

The output format is chosen only by the extension of `<out>`. Supported
extensions are `.png`, `.jpg`, `.jpeg`, `.bmp`, `.ppm` and `.pgm`, matched
without regard to case. `.ppm` and `.pgm` use the same PPM encoder.

If `<out>` has no extension, or an extension outside that list, the command
prints a message naming the supported extensions, then a status message,
both to stderr, and exits 1. That is a runtime failure, not a usage error.

An existing output file is overwritten.

## Exit codes

| Code | Meaning |
| --- | --- |
| 0 | Success. Also used for `--help`, `-h`, `help` and `version`. |
| 1 | Runtime failure. A status message is printed to stderr. |
| 2 | Usage error. Usage is printed to stderr. |

Exit 2 covers these cases.

- No command given.
- An unknown command. A line naming the command is printed before the
  usage text.
- The wrong number of arguments for a command, including extra arguments
  to `help` or `version`.
- A non-numeric or out of range resize width or height.
- An unknown resize filter.
- A non-numeric or out of range blur radius.
- A gaussian sigma that is not a positive number, or that is too large.
- A frame timestamp that is not a signed decimal integer, or is out of range.

Exit 1 covers everything that goes wrong after the arguments parse. That
includes a missing or unreadable input file, an unrecognized or truncated
image, a codec error, and an output file that cannot be written. Decode and
processing failures name the input path. Encode failures name the output
path. The message ends with the status string for the error, for example
`fcimg: missing.png: i/o error` or `fcimg: encode 'out.png': i/o error`.

## Examples

```sh
fcimg info photo.ppm
fcimg convert photo.ppm photo.png
fcimg resize photo.png photo_small.png 128 128 bilinear
fcimg grayscale photo.jpg photo_gray.png
fcimg --help
fcimg version
```

## Limits that affect the CLI

The library limits apply here too. Progressive JPEG and Adam7 interlaced
PNG inputs fail with an unsupported status message and exit 1. PNG output
uses stored DEFLATE blocks, so PNG files are larger than they would be with
a real compressor. See `plans/README.md` for the current limits.

## Audio

Audio input is detected by magic bytes first, then by extension, alongside
the image formats above. Image magic wins first. The magic bytes are
`RIFF`+`WAVE` for WAV, `fLaC` for FLAC, an `ID3` header or an MPEG frame
sync for MP3, and an ADTS sync (12-bit sync, layer bits zero) for AAC. The
extension fallback accepts `.wav`, `.flac`, `.mp3` and `.aac`, matched
without regard to case. Audio output is `.wav` only: converting audio to
any other extension fails with exit 1 and the message
`.wav only for audio output; FLAC/MP3/AAC encoders are not implemented`.

```text
fcimg resample <in> <out.wav> <rate> [linear|sinc]
fcimg gain <in> <out.wav> <gain>
```

These are the audio lines from `--help`, exactly as printed:

```text
  resample <in> <out.wav> <rate> [linear|sinc]
  gain <in> <out.wav> <gain>
Audio input (.wav .flac .mp3 .aac) is detected by magic bytes
first, then by extension. Audio output is .wav only:
  convert <audio-in> <out.wav>
  resample <audio-in> <out.wav> <rate> [linear|sinc]
  gain <audio-in> <out.wav> <gain>
```

### info (audio)

```text
fcimg info <audio>
```

Decode the audio file and print one line to stdout.

```text
<rate> Hz <channels>ch <format> (<codec>) frames=<frames> duration=<seconds>s
```

For example: `44100 Hz 2ch S16 (FLAC) frames=22050 duration=0.500s`.
`<format>` is one of `U8`, `S16`, `S24`, `S32`, `F32` or `UNKNOWN`, and
`<codec>` is one of `WAV`, `FLAC`, `MP3` or `AAC`. When metadata probing
finds nonempty values, extra lines follow, one per field:
`title=<title>`, `artist=<artist>`, `album=<album>` and `year=<year>`
(the year line appears only when the year is nonzero). Probing failures
are ignored.

### convert (audio)

```text
fcimg convert <audio-in> <out.wav>
```

Decode any supported audio input and encode it as WAV. The output must
have a `.wav` extension; there are no FLAC, MP3 or AAC encoders. Image
inputs are unchanged and still use the image output extensions above.

### resample

```text
fcimg resample <in> <out.wav> <rate> [linear|sinc]
```

Decode `<in>`, resample it to `<rate>` Hz, and encode it to `<out.wav>`.
`[linear|sinc]` is the method; when omitted the method is `linear`. A
non-numeric rate, a rate of zero, or an unknown method is a usage error
(exit 2).

### gain

```text
fcimg gain <in> <out.wav> <gain>
```

Decode `<in>`, apply `<gain>` to every sample, and encode it to
`<out.wav>`. `<gain>` is parsed with `strtof`; a value that does not
parse, is not finite, or is negative is a usage error (exit 2). Gains
above 1.0 saturate (samples are clamped) rather than overflow.

## Video

Video input is detected by magic bytes first, in the `info` load dispatch
before any image extension fallback, as for audio. The magic bytes are
`ftyp` at offset 4 for MP4/MOV, the EBML magic (`1A 45 DF A3`) for
Matroska/WebM, and `RIFF`+`AVI ` for AVI. These lines are from `--help`,
exactly as printed:

```text
Video input is detected by magic bytes first:
  ftyp->mp4/mov, EBML->mkv/webm, RIFF AVI->avi
  frame <video-in> <out.png> <timestamp_us>
  transcode <video-in> <out.avi>
```

```text
  frame <in> <out.png> <timestamp_us>
  transcode <in> <out.avi>
```

Frame extraction decodes the first video stream (MJPEG, or an intra
H.264 keyframe) at or before `<timestamp_us>`; see
`include/framecore/fc_video.h` for the keyframe-only limits of
`fc_container_extract_frame`. Transcoding uses
`fc_video_transcode_mjpeg` at the source size (scale 0).

### info (video)

```text
fcimg info <video>
```

Print a container line, then one line per stream:

```text
container=<mp4|mkv|avi> streams=<count> duration_us=<us>
stream <index>: codec=<name> video <w>x<h> fps=<num>/<den> duration_us=<us>
stream <index>: codec=<name> audio <rate> Hz <channels>ch fps=<num>/<den> duration_us=<us>
```

`<name>` is one of `UNKNOWN`, `H264`, `H265`, `VP8`, `VP9`, `AV1`,
`MJPEG`, `MPEG4` or `OTHER`. Audio streams print their sample rate and
channel count instead of dimensions. A duration of `-1` means unknown.

### frame

```text
fcimg frame <in> <out.png> <timestamp_us>
```

Extract the frame at or before `<timestamp_us>` (a signed decimal
integer) from the first video stream. `<out.png>` must have a `.png`
extension; any other extension fails with exit 1 and the message
`.png only for frame output`. A timestamp that is not a signed decimal
integer, or is out of range, is a usage error (exit 2). The extracted
frame is encoded through the same image encoder as `convert`.

### transcode

```text
fcimg transcode <in> <out.avi>
```

Transcode `<in>` to MJPEG AVI at the source size. `<out.avi>` must have
an `.avi` extension; any other extension fails with exit 1 and the
message `.avi only for transcode output`. Only MJPEG and intra H.264
(keyframe) samples are decoded; other streams fail with the decoder's
status on stderr and exit 1.

## GPU

There is no `fcimg` GPU command. GPU support is a library probe interface
(`include/framecore/fc_device.h`, `fc_device_enumerate`), built only when
CMake option `FC_ENABLE_GPU` is on (off by default); the core library
stays dependency-free and falls back to CPU. See `docs/GPU_EVALUATION.md`
for the probe-only status: no accelerated compute or hardware
decode/encode kernels are implemented yet, and every accelerated backend
reports `supports_compute`/`supports_video_decode`/
`supports_video_encode` as 0.

```sh
cmake -S . -B build -DFC_ENABLE_GPU=ON
cmake --build build -j2
```

## Bindings

`fcimg` itself is C only. Language bindings live outside CMake and are
built with their own toolchains:

- C++: header-only `include/framecore/framecore.hpp` (C++17). The
  `tests/test_cpp_wrapper.cpp` test is wired into CTest as
  `fc_cpp_wrapper` when `FC_BUILD_TESTS` is on.
- Rust: `bindings/rust/` (`cargo test --offline`; see its README).
- Go: `bindings/go/` (cgo against `build/libframecore.a`; see its README).
- Python: `bindings/python/` (`ctypes` against a hand-built
  `libframecore.so`; see its README).

Rust, Go and Python are not wired into CMake.
