#!/usr/bin/env bash
# StrmQt fork: the Linux CI jobs, run the same way here as on GitHub
# (.github/workflows/tests.yml calls this script for its jobs).
#
#   scripts/ci-local.sh                 tests, ubsan, integration, app
#   scripts/ci-local.sh tests integration
#
# Jobs:
#   tests        the unit tests (strmlight-tests), with the fake StrmQt host
#   ubsan        the unit tests built with -fsanitize=undefined; any report fails
#   integration  the headless integration tests: the PipeWire sink, the
#                synced audio renderer and the video queue, against a
#                private PipeWire daemon (its own socket in a temporary
#                directory, a null sink, no session manager) that never
#                touches the desktop's PipeWire
#   app          the whole client, with PipeWire and then without it
#                (CONFIG+=disable-pipewire), against this system's libraries
#
# Not here: the AppImage and Windows jobs, which build their dependencies
# from source and install them system-wide.
#
# Builds go to build/ci/<job>, at nice 19 with -j3 (JOBS=n to change), after
# waiting for any other heavy build to finish. CLEAN=1 starts the app build
# afresh; the test builds always start afresh.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$ROOT/build/ci"
JOBS="${JOBS:-3}"
# The Qt the CI job installs (QT_ROOT_DIR), else this system's Qt 6.
if [ -z "${QMAKE:-}" ] && [ -n "${QT_ROOT_DIR:-}" ] && [ -x "$QT_ROOT_DIR/bin/qmake" ]; then
    QMAKE="$QT_ROOT_DIR/bin/qmake"
fi
QMAKE="${QMAKE:-$(command -v qmake6 || command -v qmake)}"

jobs=("$@")
if [ ${#jobs[@]} -eq 0 ]; then
    jobs=(tests ubsan integration app)
fi

waitForOtherBuilds() {
    local said=0
    while pgrep -x ninja >/dev/null || pgrep -x makepkg >/dev/null || pgrep -f '^(/usr/bin/)?cmake --build' >/dev/null; do
        if [ $said -eq 0 ]; then
            echo "ci-local: waiting for another build to finish"
            said=1
        fi
        sleep 10
    done
}

build() { # dir, .pro, extra qmake args...
    local dir="$1" pro="$2"
    shift 2
    mkdir -p "$dir" && cd "$dir" || return 1
    "$QMAKE" "$pro" "$@" >qmake.log 2>&1 || { tail -20 qmake.log; return 1; }
    waitForOtherBuilds
    nice -n 19 make -j"$JOBS" >make.log 2>&1 || { grep -E 'error|Error' make.log | head -30; return 1; }
}

job_tests() {
    "$ROOT/scripts/sync-vectors.sh" || return 1
    rm -rf "$BUILD/tests"
    build "$BUILD/tests" "$ROOT/tests/tests.pro" || return 1
    QT_QPA_PLATFORM=offscreen ./strmlight-tests
}

job_ubsan() {
    # The unit tests again with -fsanitize=undefined: the ported decoders read
    # bytes off the network, and Java's int wrap is undefined in C++.
    rm -rf "$BUILD/ubsan"
    build "$BUILD/ubsan" "$ROOT/tests/tests.pro" \
        "QMAKE_CXXFLAGS+=-fsanitize=undefined" "QMAKE_LFLAGS+=-fsanitize=undefined" || return 1
    QT_QPA_PLATFORM=offscreen ./strmlight-tests >run.log 2>&1
    local rc=$?
    grep -E "runtime error" run.log | sort | uniq -c
    [ $rc = 0 ] && ! grep -q "runtime error" run.log
}

job_integration() {
    rm -rf "$BUILD/integration"
    build "$BUILD/integration" "$ROOT/tests/integration/integration.pro" || return 1
    # A hang must not hold CI: the whole run takes about 15 s.
    # (Each host-sound test waits some 30 s for the ease onto D and the trim after it.)
    timeout 600 ./strmlight-integration-tests
}

job_app() {
    if [ "${CLEAN:-0}" = 1 ]; then
        rm -rf "$BUILD/app" "$BUILD/app-nopipewire"
    fi
    build "$BUILD/app" "$ROOT/moonlight-qt.pro" || return 1
    # The app's own Makefile says (qmake's message only shows when it is made).
    grep -q -- "-DHAVE_PIPEWIRE" "$BUILD/app/app/Makefile.Release" \
        || { echo "ci-local: the app was built without PipeWire"; return 1; }
    build "$BUILD/app-nopipewire" "$ROOT/moonlight-qt.pro" CONFIG+=disable-pipewire || return 1
}

declare -A result
failed=0
for job in "${jobs[@]}"; do
    if ! declare -F "job_$job" >/dev/null; then
        echo "ci-local: no job '$job' (tests, integration, app)"
        exit 2
    fi
    echo "=== $job"
    start=$SECONDS
    if (cd "$ROOT" && "job_$job"); then
        result[$job]="pass ($((SECONDS - start)) s)"
    else
        result[$job]="FAIL ($((SECONDS - start)) s)"
        failed=$((failed + 1))
    fi
done

echo
echo "=== ci-local ($QMAKE)"
for job in "${jobs[@]}"; do
    printf '  %-12s %s\n' "$job" "${result[$job]}"
done
exit $failed
