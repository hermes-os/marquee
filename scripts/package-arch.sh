#!/usr/bin/env bash
# Builds the Arch package of the checked-out HEAD: archives it beside
# packaging/arch/PKGBUILD and runs makepkg there. Extra arguments go to
# makepkg (for example -si to install it).
set -euo pipefail

root="$(git rev-parse --show-toplevel)"
version="$(sed -n 's/^pkgver=//p' "${root}/packaging/arch/PKGBUILD")"
work="${root}/build/arch"
rm -rf "${work}"
mkdir -p "${work}"
cp "${root}/packaging/arch/PKGBUILD" "${work}/"
git -C "${root}" archive --format=tar.gz --prefix="marquee-${version}/" \
  -o "${work}/marquee-${version}.tar.gz" HEAD
cd "${work}"
makepkg --cleanbuild --force "$@"
