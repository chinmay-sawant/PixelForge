#!/usr/bin/env bash
# Build and test FrameCore under several sanitizer configurations.
# Each configuration builds in its own build-san-<name> directory.
set -euo pipefail

cd "$(dirname "$0")/.."

run_build() {
    local dir="$1"
    local cc="${2:-}"
    shift 2 || true
    local extra=("$@")

    echo "=== $dir (CC=${cc:-default}) ==="
    if [ -n "$cc" ]; then
        CC="$cc" CXX="${cc%clang}clang++" \
            cmake -S . -B "$dir" -DCMAKE_BUILD_TYPE=Debug "${extra[@]}"
    else
        cmake -S . -B "$dir" -DCMAKE_BUILD_TYPE=Debug "${extra[@]}"
    fi
    cmake --build "$dir"
    ctest --test-dir "$dir" --output-on-failure
}

run_clang_build() {
    local name="$1"
    local sanitizers="$2"
    if ! command -v clang >/dev/null 2>&1; then
        echo "skipping build-san-$name: clang not found"
        return 0
    fi
    run_build "build-san-$name" "clang" "-DFC_SANITIZERS=$sanitizers"
}

# (1) Plain Debug build (honors CC/CXX from the environment).
run_build "build-san-plain" ""

# (2) AddressSanitizer + UndefinedBehaviorSanitizer with clang.
run_clang_build "asan-ubsan" "address,undefined"

# (3) ThreadSanitizer with clang.
run_clang_build "tsan" "thread"

# (4) MemorySanitizer with clang (needs an instrumented libc to be
#     meaningful; skipped when clang is absent).
run_clang_build "msan" "memory"

echo "=== all sanitizer builds finished ==="
