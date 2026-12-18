#!/usr/bin/env bash
# scripts/check-app-bundle.sh against a Marquee.app made of captured otool
# output (lib.sh): it passes the bundle as macdeployqt and
# cmake/BundleRunPaths.cmake leave it, with libbrotlicommon's Homebrew install
# name that the macOS Package step of run 50130026334 took for a load, and
# fails on each way a bundle can load from, or search, outside itself.
set -euo pipefail
source "$(dirname "$0")/lib.sh"

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
make_tools "$work/bin"
export OTOOL=$work/bin/otool
check=$repository/scripts/check-app-bundle.sh

# A fresh copy of the good bundle in <dir>; prints the app's path.
bundle() {
    rm -rf "$work/$1"
    make_bundle "$work/$1"
    echo "$work/$1/Marquee.app"
}

app=$(bundle good)
expect pass "a bundle that loads only from itself and the system" "$check" "$app"

# What the run tripped on: otool -L prints a dylib's own install name first,
# and macdeployqt leaves Homebrew's on a library it reached through @rpath.
app=$(bundle install-name)
grep -q "name /opt/homebrew/opt/brotli/lib/libbrotlicommon.1.dylib" \
    "$app/Contents/Frameworks/libbrotlicommon.1.dylib"
expect pass "a Homebrew install name (LC_ID_DYLIB) is a name, not a load" "$check" "$app"

# A Qt plugin is a Mach-O bundle with no install name: its first entry in
# otool -L is a real load, which skipping a first line would let through.
app=$(bundle plugin-first-load)
plugin=$app/Contents/PlugIns/platforms/libqcocoa.dylib
sed 's#/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation#/opt/homebrew/opt/qtbase/lib/QtGui.framework/Versions/A/QtGui#' \
    "$packaging_tests/otool/libqcocoa.dylib.txt" >"$work/libqcocoa.txt"
macho "$work/libqcocoa.txt" "$plugin"
expect fail "a plugin whose first load is Homebrew's QtGui" \
    "libqcocoa.dylib loads /opt/homebrew/opt/qtbase/lib/QtGui" "$check" "$app"

app=$(bundle dylib-load)
append_command "$app/Contents/Frameworks/libbrotlicommon.1.dylib" LC_LOAD_DYLIB \
    /opt/homebrew/opt/zstd/lib/libzstd.1.dylib
expect fail "a dylib that loads a Homebrew library after its install name" \
    "libbrotlicommon.1.dylib loads /opt/homebrew/opt/zstd/lib/libzstd.1.dylib, from outside" "$check" "$app"

app=$(bundle weak-load)
append_command "$app/Contents/Frameworks/QtCore.framework/Versions/A/QtCore" LC_LOAD_WEAK_DYLIB \
    /usr/local/lib/libicuuc.79.dylib
expect fail "a framework (not executable, no .dylib name) with a weak load from /usr/local" \
    "QtCore loads /usr/local/lib/libicuuc.79.dylib, from outside" "$check" "$app"

app=$(bundle reexport)
append_command "$app/Contents/Frameworks/libjpeg.8.dylib" LC_REEXPORT_DYLIB \
    /Users/runner/work/marquee/marquee/build/ci/libextra.dylib
expect fail "a re-exported library from the build tree" "libjpeg.8.dylib loads /Users/runner" "$check" "$app"

app=$(bundle executable-load)
append_command "$app/Contents/MacOS/Marquee" LC_LOAD_DYLIB /opt/homebrew/opt/mpv/lib/libmpv.2.dylib
expect fail "the executable loading Homebrew's libmpv" "MacOS/Marquee loads /opt/homebrew/opt/mpv" "$check" "$app"

app=$(bundle system-climb)
append_command "$app/Contents/Frameworks/libmpv.2.dylib" LC_LOAD_DYLIB /usr/lib/../../opt/homebrew/lib/libass.9.dylib
expect fail "a load that starts in /usr/lib and climbs out of it" \
    "libmpv.2.dylib loads /usr/lib/../../opt/homebrew/lib/libass.9.dylib, from outside" "$check" "$app"

# /System/Volumes/Data is the firmlink to the writable volume, Homebrew's too.
app=$(bundle data-volume)
append_command "$app/Contents/Frameworks/libmpv.2.dylib" LC_LOAD_DYLIB \
    /System/Volumes/Data/opt/homebrew/lib/libass.9.dylib
expect fail "a load from Homebrew through the data volume's firmlink" \
    "libmpv.2.dylib loads /System/Volumes/Data/opt/homebrew/lib/libass.9.dylib, from outside" "$check" "$app"

# Run paths: what macdeployqt leaves (read from the deployed bundle).
app=$(bundle absolute-rpath)
append_command "$app/Contents/Frameworks/libjpeg.8.dylib" LC_RPATH /opt/homebrew/Cellar/jpeg-turbo/3.2.1/lib
expect fail "a run path into Homebrew's Cellar" \
    "libjpeg.8.dylib searches /opt/homebrew/Cellar/jpeg-turbo/3.2.1/lib for libraries, outside the bundle" \
    "$check" "$app"

app=$(bundle xcode-rpath)
append_command "$app/Contents/Frameworks/libmpv.2.dylib" LC_RPATH \
    /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/macosx
expect fail "libmpv's run path into Xcode's Swift libraries" "libmpv.2.dylib searches /Applications/Xcode.app" \
    "$check" "$app"

app=$(bundle system-rpath-climb)
append_command "$app/Contents/Frameworks/libmpv.2.dylib" LC_RPATH /usr/lib/swift/../../../opt/homebrew/lib
expect fail "a run path that starts in /usr/lib and climbs out of it" \
    "libmpv.2.dylib searches /usr/lib/swift/../../../opt/homebrew/lib" "$check" "$app"

app=$(bundle plugin-rpath)
append_command "$app/Contents/PlugIns/platforms/libqcocoa.dylib" LC_RPATH @loader_path/../../../../lib
expect fail "a plugin's run path to its formula's lib, beside the bundle" \
    "libqcocoa.dylib has the run path @loader_path/../../../../lib, which leads out of the bundle" \
    "$check" "$app"

app=$(bundle existing-outside-rpath)
mkdir -p "$work/existing-outside-rpath/lib"
append_command "$app/Contents/Frameworks/libbrotlidec.1.dylib" LC_RPATH @loader_path/../../../lib
expect fail "a run path that climbs out to a folder that is there" \
    "libbrotlidec.1.dylib has the run path @loader_path/../../../lib, which leads out of the bundle to" \
    "$check" "$app"

app=$(bundle dyld-environment)
append_command "$app/Contents/MacOS/Marquee" LC_DYLD_ENVIRONMENT DYLD_LIBRARY_PATH=/opt/homebrew/lib
expect fail "an executable that sets DYLD_LIBRARY_PATH for itself" \
    "MacOS/Marquee sets dyld's DYLD_LIBRARY_PATH=/opt/homebrew/lib" "$check" "$app"

# Libraries that are not in the bundle, or that a relative path leads out to.
app=$(bundle missing-rpath-library)
rm "$app/Contents/Frameworks/libbrotlicommon.1.dylib"
expect fail "an @rpath library missing from the bundle" \
    "libbrotlidec.1.dylib loads @rpath/libbrotlicommon.1.dylib, which no run path in the bundle leads to" \
    "$check" "$app"

app=$(bundle missing-framework)
rm -r "$app/Contents/Frameworks/QtGui.framework"
expect fail "a framework missing from the bundle" \
    "libqcocoa.dylib loads @loader_path/../../Frameworks/QtGui.framework/Versions/A/QtGui, which is not in the bundle" \
    "$check" "$app"

app=$(bundle loader-path-out)
echo library >"$work/loader-path-out/libz.1.dylib"
append_command "$app/Contents/MacOS/Marquee" LC_LOAD_DYLIB @executable_path/../../../libz.1.dylib
expect fail "an @executable_path load that climbs out of the bundle" \
    "loads @executable_path/../../../libz.1.dylib, which leads out of the bundle" "$check" "$app"

# Links.
app=$(bundle link-out)
ln -s /opt/homebrew/share/qt/qml/QtQuick/qmldir "$app/Contents/Resources/qml/QtQuick/qmldir.homebrew"
expect fail "a link into Homebrew" "qmldir.homebrew -> /opt/homebrew/share/qt/qml/QtQuick/qmldir dangles or leads out" \
    "$check" "$app"

app=$(bundle link-dangles)
ln -s ../../../../Cellar/qtdeclarative/6.12.1/share/qt/qml/QtQuick/libqtquick2plugin.dylib \
    "$app/Contents/Resources/qml/QtQuick/libqtquick2plugin.dylib"
expect fail "a link that points nowhere" "libqtquick2plugin.dylib -> .* dangles or leads out" "$check" "$app"

app=$(bundle link-to-outside-file)
echo text >"$work/link-to-outside-file/outside.txt"
ln -s ../../../../outside.txt "$app/Contents/Resources/qml/outside.txt"
expect fail "a relative link that leads to a file beside the bundle" "outside.txt -> ../../../../outside.txt" \
    "$check" "$app"

finish
