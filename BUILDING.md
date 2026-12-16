# Building Marquee

Marquee v3 builds with CMake and Ninja on Linux (Omarchy/Arch first, x86_64 and
ARM64), macOS and Windows. The Swift/Xcode tree is a frozen reference and is not
built.

## Dependencies

Qt 6.8 or newer, CMake 3.24 or newer, a C++23 compiler, Ninja, `pkg-config`, and
libmpv. The configured Qt components are Concurrent, Core, Gui, Network, OpenGL,
Qml, Quick, QuickControls2, ShaderTools, and Sql. Tests add Qt Test. No
dependency is vendored.

Arch and Omarchy:

```bash
sudo pacman -S --needed \
  base-devel cmake ninja pkgconf \
  qt6-base qt6-declarative qt6-shadertools qt6-wayland \
  mpv sqlite
```

The Arch `mpv` package provides the libmpv headers, library, and `mpv.pc`.
`cmake/Mpv.cmake` finds libmpv through `pkg-config` on every system; without
one, set `MPV_ROOT` to a folder holding `include/mpv/client.h` and the library.

Other systems (what `.github/workflows/v3-desktop.yml` installs):

| System | Packages |
| --- | --- |
| Debian, Ubuntu | `ninja-build cmake pkg-config libmpv-dev libgl1-mesa-dev libxkbcommon-dev`, and Qt 6.8 or newer (the distribution's, or the Qt online installer's) |
| macOS 13 or newer | `brew install qt mpv ninja pkgconf`; configure with `-DCMAKE_PREFIX_PATH="$(brew --prefix qt)"` |
| Windows 10 or newer | MSYS2 UCRT64: `mingw-w64-ucrt-x86_64-{toolchain,cmake,ninja,pkgconf,qt6-base,qt6-declarative,qt6-shadertools,qt6-tools,mpv}`, and `nsis` for the installer |

`ffmpeg` is optional at build time; `marquee-server` uses it to convert streams,
and some tests make clips with it (they skip without it).

## Configure, build, test

```bash
./scripts/configure-v3-debug.sh          # build/v3-debug, Ninja, Debug, tests ON
cmake --build build/v3-debug
ctest --test-dir build/v3-debug --output-on-failure
```

Extra arguments to `configure-v3-debug.sh` pass through to `cmake`. Configure
again after CMake changes. `build/` is ignored by Git.

CMake options:

| Option | Default | Effect |
| --- | --- | --- |
| `MARQUEE_BUILD_TESTS` | ON | Builds the Qt Test targets under `tests/`. |
| `MARQUEE_ENABLE_SANITIZERS` | OFF | Adds address and undefined-behavior sanitizers to every target. |
| `MARQUEE_WARNINGS_AS_ERRORS` | OFF | Adds `-Werror` to the strict warning set. |
| `MARQUEE_DEPLOY_QT` | ON on macOS and Windows | `cmake --install` also copies Qt (Qt's deploy script, `macdeployqt` or `windeployqt`) and libmpv's libraries into the installed app. |

Run one heavy build or test run at a time. Exit 137 means the host ran out of
memory; it is not a product result. Which suites to run for a change, and what a
skip means, is in [`docs/QUALITY_GATES.md`](docs/QUALITY_GATES.md).

## Run

```bash
./scripts/run-v3-debug.sh --windowed --library /path/to/Movies
```

The script rebuilds `build/v3-debug`, turns on the `marquee.*` logging
categories, and runs the binary with your arguments. Options:

| Option | Meaning |
| --- | --- |
| `-f`, `--fullscreen` / `--windowed` | Override the saved start mode. |
| `--library <path>` | Add a movie root for this run only. |
| `--tv-library <path>` | Add a TV Shows root for this run only. |
| `--play <path>` | Play a local file immediately; it records no watch progress. |
| `--test-mode` | Use Qt test paths instead of the user's data paths. |

Point manual runs at a disposable library. Never point automated work at the
live theater library.

## Local data

Paths come from `QStandardPaths` through `src/app/AppPaths.cpp`, so each system
uses its own per-user folders (`~/.config` and `~/.local/share` on Linux,
`~/Library` on macOS, `%APPDATA%` and `%LOCALAPPDATA%` on Windows): settings
(`marquee.ini`), `servers.json` and `server-tokens.json` under the config
location, `catalog.sqlite` and `profiles.json` under the data location, and the
artwork caches (a media server's artwork among them) under the cache location.
Library roots and media servers are kept there and edited on the Settings
screen. Tests redirect the whole tree with `AppPaths::setRuntimeRoot`.

Credentials stay outside the repository and out of logs, settings dumps, the
catalog, and diagnostics. A media server's device token is kept only in
`server-tokens.json`, written atomically and readable by its owner alone on
Linux and macOS (on Windows the per-user folder is what keeps it private),
sent only in the `Authorization` header, and never put in a URL, the catalog,
QML or a command line.

## Media servers

Settings, Media Servers, Add Media Server takes an address such as
`media.example.com:8420`, `http://192.0.2.10:8420` (LAN or Tailscale) or
`https://media.example.com` (a tunnel or reverse proxy), then a pairing code:
`marquee-server` prints one on its console, and Tape Machine's console makes
one under Devices. A token made on the server works too (Token). The server's
titles join the library beside local folders and play by streaming; with the
server unreachable they stay listed, Home says so, and progress is kept and
sent when it answers. A Tape Machine that reports `cloud_library` adds a Cloud
Library route (search, request, the download queue) for profiles that are not
Kids. The contract is `docs/MEDIA_API_V1.md`.

## Display-backed runs

The libmpv render path needs an OpenGL scene graph. Under the offscreen platform
`tst_playback` skips its render cases, and a skip is not render proof. To run
them, start the test with a live Wayland or X11 session (or a nested Wayland
compositor) so `WAYLAND_DISPLAY` or `DISPLAY` is set. With no monitor,
`scripts/headless-wayland-run.sh <test>` runs it inside a headless Weston with
its GL renderer.

## Packaging

`cmake/Packaging.cmake` installs and packs the app with CPack:

| System | Command | Result |
| --- | --- | --- |
| Arch, Omarchy | `scripts/package-arch.sh` (add `-si` to install) | an Arch package of `HEAD` from `packaging/arch/PKGBUILD`, in `build/arch` |
| Any | `scripts/package-v3.sh` | a Release build in `build/v3-release` packed for this system in `build/v3-release/packages` |
| Linux | `cpack -G TGZ` (or `DEB`, `RPM`) | `bin/marquee`, `bin/marquee-server`, the desktop entry, the icon and the AppStream file |
| macOS | `cpack -G DragNDrop` | a `.dmg` holding `Marquee.app` with Qt and libmpv inside it |
| Windows | `cpack -G "NSIS;ZIP"` | an installer and a portable folder: `Marquee.exe` with Qt's and libmpv's DLLs beside it |

The macOS app is not signed or notarized, and the Windows installer is not
signed. Packages are built in CI to prove they can be; publishing one is a
release decision and binary publication stays disabled, see
[`docs/operations/source-publication.md`](docs/operations/source-publication.md).
`THIRD_PARTY_NOTICES.md` lists the notice obligations for a binary.
