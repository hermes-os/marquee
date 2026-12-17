# Shared by the packaging tests: a Marquee.app made of the captured otool
# output in otool/, and stand-ins for the macOS tools that read and change it.
#
# The texts in otool/ are excerpts of `otool -l` of the bundle that Qt 6.12.1's
# macdeployqt makes from Homebrew's arm64 Sequoia bottles (Qt 6.12.1, mpv
# 0.42.0, brotli 1.2.1, jpeg-turbo 3.2.1), each load command as otool prints
# it, after cmake/BundleRunPaths.cmake has removed the run paths that lead out
# of the bundle. A "Mach-O file" here is the four bytes of the 64-bit Mach-O
# magic followed by that text; the stand-in otool prints the text back.

packaging_tests=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
repository=$(cd "$packaging_tests/../.." && pwd -P)

# Writes `text` (a file in otool/ or any file) as the Mach-O file `dest`.
macho() {
    mkdir -p "$(dirname "$2")"
    { printf '\317\372\355\376'; cat "$1"; } >"$2"
}

# Lays out <dir>/Marquee.app: the executable, two Qt frameworks with their
# version links, the libraries libmpv and brotli bring, the cocoa platform
# plugin (a Mach-O bundle, with no install name of its own) and a qmldir.
make_bundle() {
    local app=$1/Marquee.app fixtures=$packaging_tests/otool framework lib
    macho "$fixtures/Marquee.txt" "$app/Contents/MacOS/Marquee"
    for framework in QtCore QtGui; do
        macho "$fixtures/$framework.txt" \
            "$app/Contents/Frameworks/$framework.framework/Versions/A/$framework"
        ln -s A "$app/Contents/Frameworks/$framework.framework/Versions/Current"
        ln -s "Versions/Current/$framework" "$app/Contents/Frameworks/$framework.framework/$framework"
    done
    for lib in libbrotlidec.1.dylib libbrotlicommon.1.dylib libmpv.2.dylib libjpeg.8.dylib; do
        macho "$fixtures/$lib.txt" "$app/Contents/Frameworks/$lib"
    done
    macho "$fixtures/libqcocoa.dylib.txt" "$app/Contents/PlugIns/platforms/libqcocoa.dylib"
    mkdir -p "$app/Contents/Resources/qml/QtQuick"
    printf 'module QtQuick\nplugin qtquick2plugin\n' >"$app/Contents/Resources/qml/QtQuick/qmldir"
    printf '<?xml version="1.0"?>\n<plist version="1.0"><dict/></plist>\n' >"$app/Contents/Info.plist"
}

# Appends a load command to the Mach-O file `file`: `append_command <file>
# LC_RPATH <path>`, `append_command <file> LC_DYLD_ENVIRONMENT <var=value>` or
# `append_command <file> LC_LOAD_DYLIB <name>` (any command that names a
# library).
append_command() {
    local file=$1 cmd=$2 value=$3
    if [[ $cmd == LC_RPATH ]]; then
        printf 'Load command 90\n          cmd LC_RPATH\n      cmdsize 48\n         path %s (offset 12)\n' \
            "$value" >>"$file"
    elif [[ $cmd == LC_DYLD_ENVIRONMENT ]]; then
        printf 'Load command 92\n          cmd LC_DYLD_ENVIRONMENT\n      cmdsize 48\n         name %s (offset 12)\n' \
            "$value" >>"$file"
    else
        printf 'Load command 91\n          cmd %s\n      cmdsize 88\n         name %s (offset 24)\n   time stamp 2 Thu Jan  1 00:00:02 1970\n      current version 1.0.0\ncompatibility version 1.0.0\n' \
            "$cmd" "$value" >>"$file"
    fi
}

# Writes the stand-in tools into <dir>: otool (-l only), install_name_tool
# (-delete_rpath only, which fails as Apple's does when the file has no such
# run path) and codesign; the last two log their arguments to <dir>/log.
make_tools() {
    local dir=$1
    mkdir -p "$dir"
    cat >"$dir/otool" <<'EOF'
#!/bin/sh
[ "$1" = -l ] && [ -f "$2" ] || exit 1
printf '%s:\n' "$2"
tail -c +5 "$2"
EOF
    cat >"$dir/install_name_tool" <<'EOF'
#!/bin/sh
[ "$1" = -delete_rpath ] && [ $# -eq 3 ] || exit 1
echo "install_name_tool $*" >>"$(dirname "$0")/log"
tail -c +5 "$3" | awk -v target="$2" '
    function flush() {
        if (block != "" && !(is_rpath && path == target)) printf "%s", block
        else if (block != "") removed++
        block = ""; is_rpath = 0; path = ""
    }
    /^Load command / { flush() }
    { block = block $0 "\n" }
    /^ *cmd LC_RPATH$/ { is_rpath = 1 }
    /^ *path / { path = $0; sub(/^ *path /, "", path); sub(/ \(offset [0-9]+\)$/, "", path) }
    END { flush(); exit removed ? 0 : 1 }' >"$3.text" || { rm -f "$3.text"; exit 1; }
{ printf '\317\372\355\376'; cat "$3.text"; } >"$3"
rm -f "$3.text"
EOF
    cat >"$dir/codesign" <<'EOF'
#!/bin/sh
echo "codesign $*" >>"$(dirname "$0")/log"
EOF
    chmod +x "$dir/otool" "$dir/install_name_tool" "$dir/codesign"
}

failures=0
# Runs `command...` and expects it to pass (`expect pass <what> command...`)
# or fail with output matching a pattern (`expect fail <what> <pattern>
# command...`).
expect() {
    local outcome=$1 what=$2 pattern="" output status=0
    shift 2
    if [[ $outcome == fail ]]; then
        pattern=$1
        shift
    fi
    output=$("$@" 2>&1) || status=$?
    if [[ $outcome == pass && $status -ne 0 ]]; then
        echo "FAIL: $what: expected a pass, got status $status:"
        echo "$output"
        failures=$((failures + 1))
    elif [[ $outcome == fail && $status -eq 0 ]]; then
        echo "FAIL: $what: expected a failure, got a pass:"
        echo "$output"
        failures=$((failures + 1))
    elif [[ $outcome == fail ]] && ! grep -Eq -- "$pattern" <<<"$output"; then
        echo "FAIL: $what: failed, but without /$pattern/:"
        echo "$output"
        failures=$((failures + 1))
    else
        echo "PASS: $what"
    fi
}

finish() {
    if [[ $failures -ne 0 ]]; then
        echo "$failures case(s) failed"
        exit 1
    fi
    echo "all cases passed"
}
