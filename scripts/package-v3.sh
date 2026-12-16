#!/usr/bin/env bash
# Builds a Release of the desktop app and server for this system and packs it
# with CPack: a .tar.gz on Linux, a .dmg on macOS, an NSIS installer and a
# .zip on Windows (MSYS2). Packages land in build/v3-release/packages.
# Extra arguments pass through to the CMake configure step.
set -euo pipefail

build="build/v3-release"
cmake -S . -B "${build}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMARQUEE_BUILD_TESTS=OFF \
  "$@"
cmake --build "${build}"
(cd "${build}" && cpack -B packages)
ls -l "${build}/packages"
