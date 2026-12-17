#!/usr/bin/env bash
# Starts a built or packed Marquee and passes once its main window has loaded
# and the first screen has had time to load after it: the check that a package
# holds an app that can start at all (the macOS Package step in
# .github/workflows/v3-desktop.yml).
#
#   scripts/check-app-starts.sh <marquee executable> [seconds to wait for the load]
#
# The app runs with --test-mode, so it reads and writes Qt's test locations and
# never the user's data, and is stopped once the check is done. It fails when
# the app exits early, never logs the load, or logs that it could not load a QML
# module, a plugin or a component. Qt's platform plugin and scene graph come
# from the environment (QT_QPA_PLATFORM, QT_QUICK_BACKEND).
set -euo pipefail

if [[ $# -lt 1 || $# -gt 2 ]]; then
    echo "usage: $0 <marquee executable> [seconds]" >&2
    exit 2
fi
app=$1
deadline=${2:-90}
settle=5

log=$(mktemp)
pid=""
cleanup() {
    if [[ -n $pid ]] && kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    rm -f "$log"
}
trap cleanup EXIT

# Qt logs to the system log instead of stderr when stderr is not a terminal on
# some systems (macOS), so ask for stderr.
QT_FORCE_STDERR_LOGGING=1 "$app" --test-mode --windowed >"$log" 2>&1 &
pid=$!

verdict=""
start=$SECONDS
while [[ -z $verdict ]]; do
    if grep -q "main window loaded" "$log"; then
        verdict=loaded
    elif ! kill -0 "$pid" 2>/dev/null; then
        verdict=exited
    elif ((SECONDS - start >= deadline)); then
        verdict=timeout
    else
        sleep 0.5
    fi
done
if [[ $verdict == loaded ]]; then
    # The first screen loads after the window; let it, and let it fail.
    for ((i = 0; i < settle * 2; i++)); do
        kill -0 "$pid" 2>/dev/null || { verdict=exited; break; }
        sleep 0.5
    done
fi

failures=$(grep -E "is not installed|plugin cannot be loaded|Cannot load library|Component is not ready|failed to load component|module \"[^\"]+\" plugin \"[^\"]+\" not found" "$log" || true)

echo "--- $app"
cat "$log"
echo "---"
if [[ $verdict == exited ]]; then
    status=0
    wait "$pid" || status=$?
    pid=""
    echo "FAIL: the app exited (status $status) before it had run ${settle} s with its window loaded" >&2
    exit 1
fi
if [[ $verdict == timeout ]]; then
    echo "FAIL: the app did not log its main window loading within ${deadline} s" >&2
    exit 1
fi
if [[ -n $failures ]]; then
    echo "FAIL: the app could not load part of its interface:" >&2
    echo "$failures" >&2
    exit 1
fi
echo "PASS: the main window loaded and the app was still running ${settle} s later"
