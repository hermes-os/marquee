#!/usr/bin/env bash
# Starts a built or packed Marquee and passes once its main window has loaded
# and the first screen has had time to load after it: the check that a package
# holds an app that can start at all (the macOS Package step in
# .github/workflows/v3-desktop.yml).
#
#   scripts/check-app-starts.sh [--bundle <App.app>] <marquee executable> [seconds to wait for the load]
#
# The app runs with --test-mode, so it reads and writes Qt's test locations and
# never the user's data, and is stopped once the check is done. It fails when
# the app exits early, never logs the load, or logs that it could not load a QML
# module, a plugin or a component. Qt's platform plugin and scene graph come
# from the environment (QT_QPA_PLATFORM, QT_QUICK_BACKEND).
#
# With --bundle (macOS), dyld reports every image the app loads
# (DYLD_PRINT_LIBRARIES), and the check also fails when one came from outside
# the bundle and the system's /usr and /System (scripts/lib/macos-system-paths.sh):
# on the runner, Homebrew's copy of a library can stand in for one the bundle
# lacks, and the app would start there and not on another Mac. Where dyld
# honours the variable in the system's own programs (GitHub's macOS runners,
# whose System Integrity Protection lets DYLD_ variables through), it also
# reports their images, each program its own executable first: a process the
# app starts is checked as the app is.
set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/lib/macos-system-paths.sh"

usage() {
    echo "usage: $0 [--bundle <App.app>] <marquee executable> [seconds]" >&2
    exit 2
}
bundle=""
if [[ ${1:-} == --bundle ]]; then
    [[ $# -ge 2 ]] || usage
    bundle=$(cd "$2" && pwd -P)
    shift 2
fi
if [[ $# -lt 1 || $# -gt 2 ]]; then
    usage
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
if [[ -n $bundle ]]; then
    DYLD_PRINT_LIBRARIES=1 QT_FORCE_STDERR_LOGGING=1 "$app" --test-mode --windowed >"$log" 2>&1 &
else
    QT_FORCE_STDERR_LOGGING=1 "$app" --test-mode --windowed >"$log" 2>&1 &
fi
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

# dyld reports an image as "dyld[<pid>]: <path>", with the image's UUID in
# angle brackets before the path on recent macOS. macOS 15's dyld also notes,
# by file name only, each image it sets aside until first use and each it
# takes up again ("move loaded to delayed: <name>", "move delayed to loaded:
# <name>"; about a thousand for one shell): every one names an image already
# reported with its path, so the notes are left out of the check and of the
# log shown. Its errors ("dyld[<pid>]: Library not loaded: ...") are neither
# and stay in the log shown.
image_pattern='^dyld\[[0-9]+\]: (<[^>]*> )?/'
note_pattern='^dyld\[[0-9]+\]: move (loaded to delayed|delayed to loaded): '
images=0
from_bundle=0
outside=""
if [[ -n $bundle ]]; then
    while IFS= read -r line; do
        path=${line#*]: }
        path=/${path#*/}
        images=$((images + 1))
        if system_path "$path"; then
            continue
        fi
        real=$(realpath "$path" 2>/dev/null || normalize "$path")
        if [[ $real == "$bundle"/* ]]; then
            from_bundle=$((from_bundle + 1))
        else
            outside="$outside$path"$'\n'
        fi
    done < <(grep -E "$image_pattern" "$log" || true)
fi

echo "--- $app"
grep -Ev -e "$image_pattern" -e "$note_pattern" "$log" || true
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
if [[ -n $bundle ]]; then
    if [[ -n $outside ]]; then
        echo "FAIL: the app loaded images from outside $bundle:" >&2
        printf '%s' "$outside" >&2
        exit 1
    fi
    # No report from the bundle means dyld never saw DYLD_PRINT_LIBRARIES,
    # and the check above proved nothing.
    if ((from_bundle == 0)); then
        echo "FAIL: dyld reported no image loaded from $bundle ($images reported in all)" >&2
        exit 1
    fi
    echo "dyld loaded $images images: $from_bundle from the bundle, the rest from the system"
fi
echo "PASS: the main window loaded and the app was still running ${settle} s later"
