#!/usr/bin/env bash
# cmake/BundleRunPaths.cmake against a Marquee.app made of captured otool
# output (lib.sh), given the kinds of run path macdeployqt leaves in it (read
# from the bundle it makes of Homebrew's bottles): it removes the ones that lead out of
# the bundle and keeps the rest, signs each changed file again with the app's
# executable last, and scripts/check-app-bundle.sh fails on the bundle before
# and passes it after.
#
#   tests/packaging/bundle-run-paths-test.sh <cmake>
set -euo pipefail
source "$(dirname "$0")/lib.sh"
cmake=${1:?usage: $0 <cmake>}

work=$(cd "$(mktemp -d)" && pwd -P)
trap 'rm -rf "$work"' EXIT
make_tools "$work/bin"
export OTOOL=$work/bin/otool
check=$repository/scripts/check-app-bundle.sh
log=$work/bin/log

make_bundle "$work"
app=$work/Marquee.app
frameworks=$app/Contents/Frameworks
plugin=$app/Contents/PlugIns/platforms/libqcocoa.dylib
xcode_swift=/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/lib/swift/macosx
append_command "$plugin" LC_RPATH @loader_path/../../../../lib
append_command "$frameworks/libjpeg.8.dylib" LC_RPATH /opt/homebrew/Cellar/jpeg-turbo/3.2.1/lib
# Homebrew's lib again, through the firmlink /System holds to the data volume.
append_command "$frameworks/libjpeg.8.dylib" LC_RPATH /System/Volumes/Data/opt/homebrew/lib
append_command "$frameworks/libmpv.2.dylib" LC_RPATH "$xcode_swift"
append_command "$frameworks/libmpv.2.dylib" LC_RPATH /usr/lib/swift/../../../opt/homebrew/lib
append_command "$frameworks/libbrotlicommon.1.dylib" LC_RPATH @loader_path/../../../../../lib
# The executable has no run path as CMake installs it; one here proves it is
# cleaned too, and still signed last.
append_command "$app/Contents/MacOS/Marquee" LC_RPATH /opt/homebrew/lib

expect fail "the bundle as macdeployqt leaves it fails the check" "searches /opt/homebrew/Cellar/jpeg-turbo" \
    "$check" "$app"

remove() {
    "$cmake" -DBUNDLE="$app" -DSOURCE_DIR="$repository" \
        -DMARQUEE_OTOOL="$work/bin/otool" \
        -DMARQUEE_INSTALL_NAME_TOOL="$work/bin/install_name_tool" \
        -DMARQUEE_CODESIGN="$work/bin/codesign" \
        -P "$packaging_tests/remove-outside-rpaths.cmake"
}
expect pass "the run paths that lead out are removed" remove

expected="install_name_tool -delete_rpath @loader_path/../../../../../lib $frameworks/libbrotlicommon.1.dylib
install_name_tool -delete_rpath /opt/homebrew/Cellar/jpeg-turbo/3.2.1/lib $frameworks/libjpeg.8.dylib
install_name_tool -delete_rpath /System/Volumes/Data/opt/homebrew/lib $frameworks/libjpeg.8.dylib
install_name_tool -delete_rpath $xcode_swift $frameworks/libmpv.2.dylib
install_name_tool -delete_rpath /usr/lib/swift/../../../opt/homebrew/lib $frameworks/libmpv.2.dylib
install_name_tool -delete_rpath /opt/homebrew/lib $app/Contents/MacOS/Marquee
install_name_tool -delete_rpath @loader_path/../../../../lib $plugin
codesign --preserve-metadata=identifier,entitlements --force -s - $frameworks/libbrotlicommon.1.dylib
codesign --preserve-metadata=identifier,entitlements --force -s - $frameworks/libjpeg.8.dylib
codesign --preserve-metadata=identifier,entitlements --force -s - $frameworks/libmpv.2.dylib
codesign --preserve-metadata=identifier,entitlements --force -s - $plugin
codesign --preserve-metadata=identifier,entitlements --force -s - $app/Contents/MacOS/Marquee"
expect pass "exactly those, each changed file signed again, the executable last" \
    diff <(echo "$expected") "$log"

# The run paths that stay inside the bundle or in the system stay.
for kept in "@loader_path/../lib|$frameworks/libbrotlidec.1.dylib" \
    "@loader_path/../lib|$frameworks/libbrotlicommon.1.dylib" \
    "@loader_path/../../../|$frameworks/QtCore.framework/Versions/A/QtCore" \
    "/usr/lib/swift|$frameworks/libmpv.2.dylib"; do
    expect pass "${kept%%|*} stays in $(basename "${kept#*|}")" \
        grep -q "path ${kept%%|*} (offset" "${kept#*|}"
done

expect pass "the cleaned bundle passes the check" "$check" "$app"

rm "$log"
expect pass "a second run changes nothing" remove
expect pass "and signs nothing" test ! -e "$log"

finish
