#!/usr/bin/env bash
# Build the two thread pool tests in plain Debug and run each one under
# helgrind. A small pthread program runs under helgrind first. If that
# mini gate does not finish clean, this script exits 2 and never runs
# the real binaries, so a broken host cannot produce false results.
# See docs/HELGRIND.md for the host requirements behind the gate.
set -euo pipefail

cd "$(dirname "$0")/.."

BUILD_DIR="${HELGRIND_BUILD:-build-helgrind}"
SKIP_BUILD=0
MINI_DIR=""

cleanup() {
    if [ -n "$MINI_DIR" ] && [ -d "$MINI_DIR" ]; then
        rm -rf "$MINI_DIR"
    fi
}
trap cleanup EXIT

usage() {
    cat <<'EOF'
Usage: scripts/run_helgrind.sh [--skip-build]

Builds fc_thread_pool and fc_thread_pool_pipeline (Debug, no
sanitizers) into ${HELGRIND_BUILD:-build-helgrind} and runs each one
under helgrind, one at a time.

Options:
  --skip-build   Reuse the existing build directory. Both test
                 binaries must already be present there.

Environment:
  HELGRIND_BUILD Build directory (default: build-helgrind).
  CC             Compiler for the mini gate program (default: cc).

Exit codes:
  0  Both binaries ran clean. Each log ends with
     "ERROR SUMMARY: 0 errors from 0 contexts".
  1  A binary was missing, helgrind exited nonzero, or a log did not
     show a clean ERROR SUMMARY.
  2  Mini gate failed. The host valgrind/glibc pairing cannot run
     helgrind to completion, so no real binary was run.
EOF
}

for arg in "$@"; do
    case "$arg" in
        --skip-build)
            SKIP_BUILD=1
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown argument: $arg" >&2
            usage >&2
            exit 1
            ;;
    esac
done

summary_line() {
    local log_file="$1"
    local line=""
    if [ -f "$log_file" ]; then
        line="$(grep 'ERROR SUMMARY:' "$log_file" | tail -n 1 || true)"
    fi
    printf '%s\n' "$line"
}

is_clean_summary() {
    local summary="$1"
    case "$summary" in
        "ERROR SUMMARY: 0 errors from 0 contexts"*)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

run_mini_gate() {
    local rc=0
    local summary=""

    MINI_DIR="$(mktemp -d)"

    cat > "$MINI_DIR/mini_pthread.c" <<'EOF'
#include <pthread.h>
#include <stdio.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static int counter;

static void *worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < 1000; i++) {
        pthread_mutex_lock(&mutex);
        counter++;
        pthread_mutex_unlock(&mutex);
    }
    return NULL;
}

int main(void)
{
    for (int round = 0; round < 4; round++) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, worker, NULL) != 0) {
            return 1;
        }
        if (pthread_join(thread, NULL) != 0) {
            return 1;
        }
    }
    printf("counter=%d\n", counter);
    return counter == 4000 ? 0 : 1;
}
EOF

    if ! "${CC:-cc}" -g -O0 -pthread -o "$MINI_DIR/mini_pthread" \
            "$MINI_DIR/mini_pthread.c"; then
        echo "helgrind environment not viable (mini gate failed) — run on native Linux with matched glibc/valgrind, see docs/HELGRIND.md" >&2
        echo "mini gate: could not compile the mini reproducer" >&2
        exit 2
    fi

    valgrind --tool=helgrind --error-exitcode=99 \
        --log-file="$MINI_DIR/mini.log" "$MINI_DIR/mini_pthread" || rc=$?

    summary="$(summary_line "$MINI_DIR/mini.log")"

    if [ "$rc" -ne 0 ] || ! is_clean_summary "$summary"; then
        echo "helgrind environment not viable (mini gate failed) — run on native Linux with matched glibc/valgrind, see docs/HELGRIND.md" >&2
        if [ -n "$summary" ]; then
            echo "mini gate: exit=$rc $summary" >&2
        else
            echo "mini gate: exit=$rc, no ERROR SUMMARY in log" >&2
        fi
        if [ -f "$MINI_DIR/mini.log" ]; then
            echo "--- mini log (last 20 lines) ---" >&2
            tail -n 20 "$MINI_DIR/mini.log" >&2 || true
            echo "--- end mini log ---" >&2
        fi
        exit 2
    fi

    echo "mini gate passed: exit=$rc $summary"
}

run_binary() {
    local target="$1"
    local binary="$BUILD_DIR/$target"
    local log_file="$BUILD_DIR/helgrind-${target}.log"
    local rc=0
    local summary=""

    if [ ! -x "$binary" ]; then
        echo "error: $binary not found or not executable" >&2
        echo "build without --skip-build first" >&2
        return 1
    fi

    echo "=== helgrind $target ==="
    valgrind --tool=helgrind --error-exitcode=99 \
        --log-file="$log_file" "$binary" || rc=$?

    summary="$(summary_line "$log_file")"
    if [ -n "$summary" ]; then
        echo "$target: $summary"
    else
        echo "$target: no ERROR SUMMARY in $log_file" >&2
    fi
    echo "$target: exit=$rc log=$log_file"

    if [ "$rc" -ne 0 ]; then
        return 1
    fi
    is_clean_summary "$summary"
}

if ! command -v valgrind >/dev/null 2>&1; then
    echo "error: valgrind not found in PATH" >&2
    echo "install the distro valgrind and matching libc6-dbg pair, see docs/HELGRIND.md" >&2
    exit 1
fi
echo "valgrind: $(valgrind --version)"

run_mini_gate

if [ "$SKIP_BUILD" -ne 1 ]; then
    echo "=== build $BUILD_DIR (Debug, no sanitizers) ==="
    cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug \
        -DFC_SANITIZERS= -DFC_BUILD_TESTS=ON
    cmake --build "$BUILD_DIR" -j2 --target fc_thread_pool fc_thread_pool_pipeline
else
    echo "=== skip build, using existing $BUILD_DIR ==="
fi

status=0
run_binary fc_thread_pool || status=1
run_binary fc_thread_pool_pipeline || status=1

if [ "$status" -ne 0 ]; then
    echo "helgrind run failed or reported errors. Logs: $BUILD_DIR/helgrind-*.log" >&2
    exit 1
fi

echo "helgrind clean: both binaries finished with ERROR SUMMARY: 0 errors from 0 contexts"
