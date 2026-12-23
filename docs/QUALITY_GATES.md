---
summary: The Marquee v3 verification gate - CMake/Ninja/CTest commands, focused tests per area, display-dependent limits, and evidence rules.
read_when:
  - Choosing checks for a change or deciding whether a result proves anything.
  - Adding or modifying a Qt Test target, a CMake test property, or a QML behavior test.
---

# Quality Gates

Marquee v3 (C++23, Qt 6/QML, libmpv, SQLite) is verified with CMake, Ninja, and
CTest on Linux. The Swift/Xcode tree is a frozen read-only reference and has no
gate: do not build, test, or fix it.

## The gate

```bash
# Configure the Debug build with tests (once, or after CMake changes)
./scripts/configure-v3-debug.sh

# Build and run every deterministic test
cmake --build build/v3-debug
ctest --test-dir build/v3-debug --output-on-failure
```

A source change is done when the full build and the full CTest run pass. Run one
heavy build or test run at a time and check memory and disk headroom first. An
exit caused by host starvation (exit 137) is neither a product pass nor a
product failure: restore headroom and rerun.

A docs-only change runs only the whitespace check, not a rebuild:

```bash
git diff --check HEAD
```

Run `git diff --check HEAD` before committing, or `git diff --check origin/main`
over a finished range; plain `git diff --check` skips staged changes. Before
each commit, check your own change for secrets, private paths, live-library
data, generated artifacts, and unrelated work. The independent review reads the
commits afterwards.

## Focused tests while iterating

Run one target with `ctest --test-dir build/v3-debug -R '<regex>'
--output-on-failure`. Targets are registered in `tests/CMakeLists.txt`.

| Changed area | Targets |
| --- | --- |
| Routes, history, keys, startup | `^tst_navigation_controller$`, `^tst_navigation_keyboard$`, `^tst_startup_smoke$` |
| Logical focus (row/column) | `^tst_focus_navigator$` |
| Sidebar | `^tst_sidebar_navigation` (also runs `_hidpi`) |
| Settings, Reduce Motion | `^tst_settings_store$`, `^tst_settings_screen$` |
| Catalog schema, repository, scanner | `^tst_catalog_bootstrap$`, `^tst_library_scanner$`, `^tst_tv_scanner$` |
| Home poster cards and header | `^tst_library_browse` (also runs `_hidpi`) |
| Soft shadows on the software scene graph (a hidden one paints nothing; a repeat is copied, to the pixel) | `^tst_soft_shadow$` |
| Home rows (rules, then the screen) | `^tst_home_rows$`, `^tst_home_taste_rows$`, `^tst_home_screen$` |
| Home hero (selection and carousel, then the screen) | `^tst_hero_spotlight$`, `^tst_home_screen$`, `^tst_library_scanner$` |
| Play Something (the pick, then the controls) | `^tst_play_something$`, `^tst_home_rows$`, `^tst_home_screen$`, `^tst_sidebar_navigation` |
| Movies and TV routes (order, genre rows, holiday) | `^tst_browse_order$`, `^tst_movies_route` (also runs `_hidpi`), `^tst_tv_route$` |
| Details | `^tst_media_details$` |
| Library roots that go missing (withheld titles, Home's notice and empty state, no GUI-thread file call on a missing root's paths) | `^tst_unavailable_root$`, `^tst_kids_content$`, `^tst_library_scanner$`, `^tst_home_screen$` |
| Player, HUD, watch progress | `^tst_playback$`, `^tst_playback_fullscreen$`, `^tst_player_window$`, `^tst_player_hud$`, `^tst_next_episode$`, `^tst_next_episode_flow$`, `^tst_player_tracks$`, `^tst_subtitle_discovery$`, `^tst_track_selection$`, `^tst_watch_progress$`, `^tst_watch_progress_process$` |
| Branching films (map, story rules, session, choice overlay, story places) | `^tst_story_engine$`, `^tst_story_playback$`, `^tst_playback$` |
| Profiles and Kids content filtering | `^tst_profile_store$`, `^tst_profile_picker$`, `^tst_kids_content$` |
| Search | `^tst_search_session$`, `^tst_search_screen$` |
| Media server (`/api/v1`: pairing and unpairing beside a running server, catalog, Range, fragmented MP4 and HLS encoders, subtitles, story, watch state, Kids scope) | `^tst_media_server$` |
| Web app (pure modules, then the whole app in headless Chromium against `marquee-server`; screenshots in `.local/shots/`) | `^web_unit$`, `^web_browser$` |
| App icons (web, Linux, Windows) against what `Marquee-app-icon.png` makes, the maskable safe zone, the opaque iOS icon, and the web app's references to them (`cmake/AppIcons.cmake`) | `^tst_app_icons$` |
| Build system: finding libmpv (`cmake/Mpv.cmake`, including an `mpv.pc` pkg-config cannot fully read, as on Homebrew) | `^cmake_mpv_probe$` |
| Packaging: the macOS bundle's QML modules copied from a Qt whose files are links, as Homebrew's are (`cmake/QmlDeployLinks.cmake`); the run paths that lead out of the bundle removed (`cmake/BundleRunPaths.cmake`); the Package step's checks that nothing in the bundle loads or searches outside it (`scripts/check-app-bundle.sh`) and that dyld loads nothing from outside while it starts (`scripts/check-app-starts.sh --bundle`), over captured `otool` output, dyld output captured on GitHub's macOS runner (`tests/packaging/dyld/`) and stand-in tools; the packed app itself starts only in CI (the macOS `Package` step) | `^cmake_qml_deploy_links$`, `^cmake_bundle_run_paths$`, `^script_check_app_bundle$`, `^script_check_app_starts$` |
| Desktop media-server client (catalog migration 9, both `/api/v1` dialects, sync and watch state, pairing, the cloud library, Settings' Media Servers, the shell with a server beside a folder, streaming through libmpv with the token reaching the server only) | `^tst_remote_sync$`, `^tst_remote_servers$`, `^tst_remote_settings$`, `^tst_remote_shell$`, `^tst_remote_stream$`, `^tst_catalog_bootstrap$` |

Change-specific additions:

- Playback, backend, or process changes also need the player HUD and watch
  progress targets, and proof that no `mpv`, `ffmpeg`, `ffprobe`, or `marquee`
  process is left behind after teardown.
- Focus, scroll, or browse-placement changes also need the browse suites at both
  device pixel ratios and a physical-remote pass on the affected surfaces.
- Visual or artwork changes need the browse and details suites at both ratios and
  a display-backed run (below); painted-pixel assertions retry until the scene
  has painted rather than sleep.
- Catalog schema changes add a forward-only migration with rollback coverage on
  a temporary database. Never edit a shipped migration.
- Motion changes need a QML test for each affected animation, with Reduce Motion
  on and off reaching the same focus-derived final target.

## What the suites can and cannot prove

- Every test links `marquee_core` and its shipped `Marquee` QML module. A QML
  behavior test must load that module; an inline replica scene proves nothing
  about the product QML.
- Tests choose their Qt platform in `tests/CMakeLists.txt` (`offscreen` or
  `minimal`). The `_hidpi` entries rerun a binary at `QT_SCALE_FACTOR=2`
  because painted chrome is judged in captured device pixels.
- The offscreen platform runs Qt Quick on the software backend, where
  `QQuickFramebufferObject` never renders. `tst_playback` therefore builds a
  platform fallback chain from the live session's display variables and skips
  its render cases when nothing connects. A skip is not a pass and is not render
  proof. The OpenGL branch of `FocusRing` and the libmpv render path are only
  exercised on a display-backed OpenGL session. `tst_player_window` builds the
  same chain so its title-shadow case, which needs the OpenGL scene graph, runs
  under an X display (xvfb) and skips on a headless offscreen run.
- `tests/remote/` runs the desktop client against `MockMediaApi.hpp`, a real
  HTTP server in the test process (the HTTP server `marquee-server` uses) that
  answers in Marquee's or Tape Machine's spelling of `/api/v1`. It proves
  requests, headers, sync, recovery and the screens; it says nothing about a
  real Tape Machine. `tst_remote_shell`'s streaming case
  (`aRemoteTitleStreamsThroughLibmpv`) needs the OpenGL scene graph and skips
  offscreen. `scripts/headless-wayland-run.sh <test>` runs a test inside a
  headless Weston with its GL renderer, which works where xvfb's X plugin
  aborts (a libxkbcommon assertion in the worker container); set
  `MARQUEE_REMOTE_SHOTS=.local/shots/desktop` to save the screens it reaches.
- Browse fixtures that need a window narrower than the compositor grants skip as
  an unsupported fixture rather than passing. Count skips; do not call a run
  with skips acceptance.
- `web_browser` drives Chromium on Linux with phone and tablet viewports, touch
  events and emulated safe areas, against a real `marquee-server` and a
  synthetic library. It reports a skip without Chromium or ffmpeg, and fails
  at once with a browser that cannot decode H.264 and AAC (Google's own
  Chromium snapshots); CMake prefers Google Chrome where both are installed,
  and `-DMARQUEE_CHROMIUM=` picks another. It proves
  layout, flows, playback in Chromium's own decoders and offline behavior; it
  says nothing about Safari, iOS full-screen video or a real lock screen.
- `tests/support/GuiThreadIoProbe.hpp` counts the file system calls the GUI
  thread makes under a path, by defining the C library's `stat`, `open`,
  `opendir` and the like in the test executable, so Qt's own calls (Qt Quick
  image loading stats artwork on the GUI thread) are seen as well as ours. It
  needs a dynamically linked Qt, and `tst_unavailable_root` first proves the
  probe sees a stat of a watched path, so a quiet probe is not read as a pass.
  It counts calls; it cannot measure how long a real hung mount blocks.
- Logical focus and navigation policy can be asserted deterministically.
  Perceived motion, physical-remote reachability, Wayland and OpenGL/EGL
  behavior, hardware decode, PipeWire routing, fullscreen transitions, and
  sustained picture stability need the theater host and
  `docs/RUNTIME_SMOKE_TEST.md`.
- Source inspection proves that a control, owner, or test is absent. It cannot
  prove runtime causality or target-host behavior.

## Isolated data

Automated runs use Qt test paths, `AppPaths::setRuntimeRoot`, temporary
databases, and synthetic legal media. They never open the live catalog or the
theater library, and never write to the user's real config, data, or cache
directories. `--test-mode` makes the application use Qt test paths. Credentials,
private inventories, and live paths do not appear in source, fixtures, or logs.

## Reporting

State each command, its exit status, and its pass, fail, and skip counts. Say
which checks you could not run. Never describe a skipped or unrun check as
passing.
