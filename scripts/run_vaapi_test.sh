#!/usr/bin/env bash
# Turnkey VA-API hardware test for fc_gpu_vaapi_decode_frame().
#
# Checks for a render node, builds the GPU-enabled test binary and
# fcimg (Release) unless --skip-build is given, runs the fc_gpu_vaapi
# test (its embedded x264 IDR fixture takes the full decode branch
# when /dev/dri/renderD128 exists), optionally generates a fresh
# 128x96 baseline x264 fixture with ffmpeg and extracts a frame with
# fcimg, and prints backend_used evidence lines from the test output.
#
# Exit codes: 0 = VA-API fixture decode passed, 1 = build/test
# failure, 2 = no render node or bad usage.
set -euo pipefail

cd "$(dirname "$0")/.."

BUILD_DIR="${VAAPI_BUILD:-build-vaapi}"
SKIP_BUILD=0

usage() {
    echo "usage: scripts/run_vaapi_test.sh [--skip-build]"
    echo "  VAAPI_BUILD=<dir>  build directory (default: build-vaapi)"
    echo "  --skip-build       reuse binaries already in VAAPI_BUILD"
}

for arg in "$@"; do
    case "$arg" in
        --skip-build)
            SKIP_BUILD=1
            ;;
        -h | --help)
            usage
            exit 0
            ;;
        *)
            echo "run_vaapi_test.sh: unknown argument: $arg" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [ ! -e /dev/dri/renderD128 ]; then
    echo "run_vaapi_test.sh: /dev/dri/renderD128 not found (exit 2)" >&2
    echo "VA-API hardware testing needs:" >&2
    echo "  - a host/VM with a GPU render node (/dev/dri/renderD128)," >&2
    echo "  - a working VA-API driver (intel-media-va-driver / iris / radeonsi)" >&2
    echo "    and libva (libva.so.2, libva-drm.so.2) installed," >&2
    echo "  - read/write access to the render node (usually the render/video group)." >&2
    echo "Re-run this script on such a host; there is nothing to test without it." >&2
    exit 2
fi
echo "info: /dev/dri/renderD128 present"

if [ "$SKIP_BUILD" -ne 1 ]; then
    echo "=== building Release GPU-ON into $BUILD_DIR ==="
    cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release \
        -DFC_ENABLE_GPU=ON -DFC_BUILD_TESTS=ON -DFC_BUILD_TOOLS=ON
    cmake --build "$BUILD_DIR" --parallel 2 --target fc_gpu_vaapi fcimg
fi

TEST_BIN="$BUILD_DIR/fc_gpu_vaapi"
FCIMG_BIN="$BUILD_DIR/fcimg"
if [ ! -x "$TEST_BIN" ]; then
    echo "run_vaapi_test.sh: $TEST_BIN missing or not executable" >&2
    echo "Build without --skip-build, or point VAAPI_BUILD at the build tree." >&2
    exit 1
fi

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
LOG="$WORK_DIR/fc_gpu_vaapi.log"

echo "=== running fc_gpu_vaapi ==="
"$TEST_BIN" 2>&1 | tee "$LOG"

echo "=== backend_used evidence ==="
grep -E "render node|vaapi available|x264 fixture status" "$LOG" || true
if grep -Fq "PASS: x264 IDR fixture -> FC_OK" "$LOG"; then
    echo "backend_used=vaapi (fc_gpu_vaapi x264 IDR fixture decoded via VAAPI)"
else
    echo "backend_used=none (no VAAPI FC_OK line in fc_gpu_vaapi output above)" >&2
    exit 1
fi

if command -v ffmpeg >/dev/null 2>&1; then
    echo "=== fcimg frame extraction on a generated x264 fixture ==="
    FIXTURE="$WORK_DIR/fixture.mp4"
    FRAME="$WORK_DIR/frame.png"
    if ffmpeg -y -loglevel error -f lavfi -i color=c=red:s=128x96:d=1:r=1 \
        -c:v libx264 -profile:v baseline -pix_fmt yuv420p -frames:v 1 "$FIXTURE" \
        && [ -x "$FCIMG_BIN" ] \
        && "$FCIMG_BIN" frame "$FIXTURE" "$FRAME" 0; then
        echo "fcimg_frame=ok ($FRAME, $(wc -c < "$FRAME") bytes)"
        echo "backend_used=vaapi evidence above; fcimg frame path is the container smoke test"
    else
        echo "fcimg smoke skipped/failed (ffmpeg x264 or fcimg frame unavailable); VAAPI result above stands" >&2
    fi
else
    echo "ffmpeg not found: skipping generated-fixture fcimg frame extraction"
fi

echo "PASS: run_vaapi_test (VA-API hardware decode verified)"
