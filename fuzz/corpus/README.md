# Fuzz corpus seeds

Small valid files plus two truncated cuts of each, made with ffmpeg 7.0.2
on 2026-12-28. Total size is about 35 KB for 36 files. The truncated cuts
are `head -c <half>` (`*_trunc`) and `head -c 20` (`*_trunc20`) copies of
the valid file next to them.

## Valid seeds and how they were made

All commands ran in a scratch directory with `-y -v error`.

| File | Made with |
| --- | --- |
| `png8.png` | `ffmpeg -f lavfi -i "testsrc=size=8x8:rate=1" -frames:v 1 png8.png` |
| `png16.png` | `ffmpeg -f lavfi -i "smptebars=size=16x16:rate=1" -frames:v 1 png16.png` |
| `jpeg8.jpg` | `ffmpeg -f lavfi -i "testsrc=size=8x8:rate=1" -frames:v 1 -q:v 5 jpeg8.jpg` |
| `jpeg16.jpg` | `ffmpeg -f lavfi -i "gradients=size=16x16:rate=1" -frames:v 1 -q:v 8 jpeg16.jpg` |
| `bmp8.bmp` | `ffmpeg -f lavfi -i "testsrc=size=8x8:rate=1" -frames:v 1 bmp8.bmp` |
| `bmp13.bmp` | `ffmpeg -f lavfi -i "smptebars=size=13x7:rate=1" -frames:v 1 bmp13.bmp` |
| `ppm8.ppm` | `ffmpeg -f lavfi -i "testsrc=size=8x8:rate=1" -frames:v 1 ppm8.ppm` |
| `wav_sine.wav` | `ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=8000" -t 0.2 -c:a pcm_s16le wav_sine.wav` |
| `flac_sine.flac` | `ffmpeg -f lavfi -i "sine=frequency=220:sample_rate=22050" -t 0.2 -c:a flac flac_sine.flac` |
| `mp3_sine.mp3` | `ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=22050" -t 0.2 -c:a libmp3lame -b:a 32k mp3_sine.mp3` |
| `aac_sine.aac` | `ffmpeg -f lavfi -i "sine=frequency=440:sample_rate=22050" -t 0.2 -c:a aac -b:a 32k aac_sine.aac` |
| `mp4_tiny.mp4` | `ffmpeg -f lavfi -i "testsrc=size=160x120:rate=10" -frames:v 3 -c:v libx264 -crf 40 -preset ultrafast -pix_fmt yuv420p -movflags +faststart mp4_tiny.mp4` |

The `+faststart` flag puts the MP4 `moov` box before `mdat`, so even the
half cut still starts with a parseable header. The MP3 seed is about
1.3 KB and the MP4 seed about 3.3 KB.

## Which target eats which seed

There are two targets in `fuzz/`.

- `fuzz_decoders` tries the PNG, JPEG, BMP and PPM decoders on every
  input (`fuzz/fuzz_decoders.c`, `run_corpus`).
- `fuzz_audio` tries the WAV, FLAC, MP3 and AAC decoders and probes
  (`fuzz/fuzz_audio.c`, `run_corpus`).

No current target feeds the MP4 seed to a decoder. It is kept here for
`fc_video_probe` and the container parsers, and for a future MP4 target.

## Running libFuzzer over this corpus

```sh
cmake -S . -B build-fuzz -DCMAKE_C_COMPILER=clang -DFC_BUILD_FUZZ=ON
cmake --build build-fuzz --target fc_fuzz_decoders fc_fuzz_audio
./build-fuzz/fc_fuzz_decoders fuzz/corpus -max_total_time=60
./build-fuzz/fc_fuzz_audio fuzz/corpus -max_total_time=60
```

LibFuzzer writes new corpus entries and crash inputs to the corpus
directory, so point it at a copy if you want these seeds unchanged.

## Standalone mode

Both targets have a standalone `main` under `#ifdef FC_FUZZ_STANDALONE`
that reads one file (or stdin) and runs the same `run_corpus` once.
CMake does not build that variant. Compile it by hand against a built
library, for example:

```sh
clang -DFC_FUZZ_STANDALONE -Iinclude fuzz/fuzz_decoders.c \
  -Lbuild -lframecore -lm -pthread \
  -o /tmp/fc_fuzz_decoders_standalone
/tmp/fc_fuzz_decoders_standalone fuzz/corpus/png8.png
for f in fuzz/corpus/*; do /tmp/fc_fuzz_decoders_standalone "$f" || echo "failed: $f"; done
```

A decoder error on a truncated seed is expected and the standalone
binary still exits 0. A crash, a sanitizer report, or a hang is the
failure to chase.
