#!/usr/bin/env bash
# scripts/check-app-starts.sh --bundle against stand-in apps that log as the
# packed Marquee does and, when DYLD_PRINT_LIBRARIES is set, report images as
# dyld does ("dyld[<pid>]: <UUID> <path>"): it passes an app that loads only
# from its bundle and the system, and fails one that loads a library from
# Homebrew, one whose dyld reports nothing, and one dyld stops at a missing
# library. Without --bundle, where the app's libraries come from is not
# checked (a Linux build loads the system's Qt).
set -euo pipefail
source "$(dirname "$0")/lib.sh"

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
check=$repository/scripts/check-app-starts.sh

# A Marquee.app in <dir> whose executable reports the given images (paths
# relative to the bundle for its own, absolute for the rest) when dyld is
# asked to, then logs the window and stays up. With "missing" it reports
# what dyld prints when a library is not there and exits as dyld does.
stand_in() {
    local dir=$1
    shift
    local app=$work/$dir/Marquee.app image reports=""
    mkdir -p "$app/Contents/MacOS" "$app/Contents/Frameworks/QtCore.framework/Versions/A"
    : >"$app/Contents/Frameworks/QtCore.framework/Versions/A/QtCore"
    : >"$app/Contents/Frameworks/libmpv.2.dylib"
    for image in "$@"; do
        [[ $image == /* || $image == missing ]] || image=$app/$image
        reports="$reports$image"$'\n'
    done
    printf '%s' "$reports" >"$app/Contents/MacOS/images"
    cat >"$app/Contents/MacOS/Marquee" <<'EOF'
#!/usr/bin/env bash
here=$(dirname "$0")
# macOS drops DYLD_ variables on the way into /usr/bin/env and bash, which
# run this stand-in there; on other systems it reports only when asked.
if [[ ${DYLD_PRINT_LIBRARIES:-} == 1 || $(uname) == Darwin ]]; then
    while IFS= read -r image; do
        if [[ $image == missing ]]; then
            echo "dyld[$$]: Library not loaded: @rpath/libbrotlicommon.1.dylib" >&2
            exit 134
        fi
        echo "dyld[$$]: <4C4C44F6-5555-3144-A1E1-5E5BC5AB4A9F> $image" >&2
    done <"$here/images"
fi
echo "qt.qpa.backingstore: a line from Qt" >&2
echo "marquee.app: main window loaded" >&2
exec sleep 60
EOF
    chmod +x "$app/Contents/MacOS/Marquee"
    echo "$app"
}

app=$(stand_in good Contents/MacOS/Marquee /usr/lib/dyld /usr/lib/libSystem.B.dylib \
    Contents/Frameworks/QtCore.framework/Versions/A/QtCore \
    "Contents/MacOS/../Frameworks/libmpv.2.dylib" \
    /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit)
expect pass "an app that loads from its bundle and the system" \
    "$check" --bundle "$app" "$app/Contents/MacOS/Marquee" 20

app=$(stand_in homebrew Contents/MacOS/Marquee Contents/Frameworks/libmpv.2.dylib \
    /opt/homebrew/Cellar/brotli/1.2.1/lib/libbrotlicommon.1.dylib /usr/lib/libSystem.B.dylib)
expect fail "an app that loads a library from Homebrew" \
    "^/opt/homebrew/Cellar/brotli/1.2.1/lib/libbrotlicommon.1.dylib$" \
    "$check" --bundle "$app" "$app/Contents/MacOS/Marquee" 20

app=$(stand_in climbs-out Contents/MacOS/Marquee "Contents/Frameworks/../../../libz.1.dylib")
echo library >"$work/climbs-out/libz.1.dylib"
expect fail "an image whose path climbs out of the bundle" "loaded images from outside" \
    "$check" --bundle "$app" "$app/Contents/MacOS/Marquee" 20

app=$(stand_in silent)
expect fail "an app whose dyld reports nothing" "dyld reported no image loaded from" \
    "$check" --bundle "$app" "$app/Contents/MacOS/Marquee" 20

app=$(stand_in missing Contents/MacOS/Marquee missing)
expect fail "an app dyld stops at a missing library, with dyld's words shown" \
    "Library not loaded: @rpath/libbrotlicommon.1.dylib" \
    "$check" --bundle "$app" "$app/Contents/MacOS/Marquee" 20

app=$(stand_in no-bundle-option /opt/homebrew/lib/libmpv.2.dylib)
expect pass "without --bundle, where libraries come from is not checked" \
    "$check" "$app/Contents/MacOS/Marquee" 20

finish
