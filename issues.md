# Issues

Open bugs and gaps. Each entry names where it is, what happens, and how it was
found. The commit that fixes an entry removes it.

Commit hashes in entries written before 6eb1590 refer to the private development
history and do not resolve in this repository.

Entries below were carried over from the retired v3 plan, its parity inventory,
and the retired issue queue, and each was re-checked against the source at
`81c8fa8`. The released Swift app in `Marquee/` is the behavior oracle for
appearance and interaction; a "released" comparison below means that source.
"Not run on a display" means the finding comes from reading the source and the
headless CTest suites, not from the theater host.

## libmpv core is still owned by the render item
Where: `src/playback/MpvVideoItem.cpp` (`mpv_create`, hwdec, play/seek commands), `src/playback/PlayerController.*`.
What happens: the render item owns the libmpv handle and every playback command; `PlayerController` holds session state only. `docs/ARCHITECTURE_V3.md` (Player-facing API and spike ownership) puts the core behind `PlayerController` once the spike is proven, and HUD features (Restart) already drive playback through the item.
Found: retired issue-closeout constraints and surfaces, re-checked against source at 81c8fa8.

## No sound subsystem
Where: `src/settings/SettingsStore.*`, `qml/screens/SettingsScreen.qml`.
What happens: Interface Sounds, Launch Ident, and Sound Pack persist and say
"Saved", but no code plays a cue.
Found: source read at 81c8fa8; no audio module is linked in `CMakeLists.txt`.

## TMDB metadata is stored but Details and search do not show it yet
Where: `qml/screens/DetailsScreen.qml`, `qml/screens/ShowDetailScreen.qml`,
`src/search/SearchSession.cpp`.
What happens: after a scan Marquee fetches TMDB details and artwork when a key
exists (`src/metadata/`, catalog migration 6) and the models expose the fields
as roles. The Movies and TV routes order and group by it, and a Kids profile
reads the stored certification, but Details has no overview, director, cast,
rating or certification section; scoped and genre search find nothing from
TMDB. TMDB's similar and recommended movie ids are stored as TMDB ids and are
not resolved to library titles; no released browse code reads them
(`movieEdges` is stored and never consulted). A movie backdrop is only ever TMDB's,
because the scanner reads no movie `fanart` or `backdrop` sidecar, so with no
key a movie has no backdrop.
Found: the TMDB enrichment commits; `git grep -n "metadata->" src` outside
`src/models/`, `src/profiles/ContentPolicy.cpp` and `src/catalog/` is empty.

## Character avatars are not fetched
Where: `src/` (no counterpart of `Marquee/Services/Metadata/AvatarService.swift`).
What happens: the released profile picker fetches character avatars from TMDB
when Online Metadata is on; v3 has no avatar fetch, so profile avatars are the
built-in icons only. Episode frame thumbnails generated from the video
(`EpisodeFrameCache.swift`) are not ported either, so an episode with no still
sidecar and no TMDB still draws its show backdrop.
Found: the TMDB enrichment task, comparing `Marquee/Services/` with `src/`.

## The hero is not fully as released
Where: `src/models/HeroSpotlight.cpp`, `qml/` (the carousel).
What happens: the hero ranks and de-duplicates as the released builder does
(rating, taste boost, content profiles, the library's similarity index) except
for two things. Two shows are judged near-duplicates by their franchise alone,
because `browse::SimilarityIndex` ranks movies only (`rankedShowNames`,
BrowseSnapshotStore.swift:750-753, :2373). A show has no season backdrop in
the catalog, so a show with no show-folder backdrop draws its cached TMDB one
or none. The released first-paint placeholder (HomeDetailView.swift:513-600)
and the spring's overshoot (response 0.5, damping 0.82) are not reproduced;
the slide is a 500 ms ease.
Found: the join of the hero and rows lanes, comparing `Marquee/` with `src/`.

## Home remembers the selected card only while its row survives
Where: `src/models/HomeRowsModel.cpp` (`recompose` keeps the focus on the
focused row id and card), `qml/Main.qml` (the route `Loader` recreates the
screen on every route change).
What happens: the focus lives in the controller's `HomeRowsModel`, so it is not
reset when Home is recreated after details or the player, and it follows its
card when a recomposition adds or removes rows. When the card's row is gone
(its title finished Continue Watching, or the profile changed), the remote goes
to the first card of the first row; nothing stores the title itself to find it
in another row, and nothing restores the page's scroll position apart from
placing the focused row.
Found: source read at 81c8fa8, re-read after the row-id focus fix.

## Poster tap target is larger than its hover target
Where: `qml/components/PosterCard.qml` (`TapHandler` on the whole delegate,
`HoverHandler` on the poster and caption), `qml/components/MediaItemRow.qml`
(delegate includes halo strips).
What happens: clicking the empty halo strip above or below a card activates it,
but hovering there does nothing. The released button has one rectangular hit
shape for both.
Found: retired plan's P3 note, re-checked against source at 81c8fa8.

## Sidebar has no pointer-hover ink and the profile editor has no character avatars
Where: `qml/components/Sidebar.qml`, `qml/components/ProfileEditor.qml`.
What happens: sidebar rows have no hover state (the released rows have a fourth
ink for hover); the profile editor offers only symbol avatars, not the released
character avatars.
Found: source comments and `git grep HoverHandler` at 81c8fa8.

## Released springs, SF Symbols, and shadows are approximated
Where: `qml/Theme.qml` (`motionNormal` 250 ms, `motionPage` 350 ms), sidebar,
poster card, Home header, `qml/components/MarqueeSymbol.qml`,
`qml/screens/HomeScreen.qml`.
What happens: the released response/damping springs (including the header's 0.6
damping bounce) are replaced by OutCubic eases; SF Symbols (the focus chevron,
the sidebar and profile symbols) are hand-drawn paths; the scanning logo's two
depth shadows are not drawn; the scanning spinner is a reconstruction. Poster
text metrics also ignore any accessibility text-size setting. Perceptual
fidelity was never judged on a display.
Found: parity inventory in the retired plan, re-checked at 81c8fa8.

## Kids palette is applied on some screens only
Where: `qml/screens/HomeScreen.qml`, `MoviesScreen.qml`, `ShowsScreen.qml`,
`SettingsScreen.qml`, `PlayerScreen.qml`, `ProfilePickerScreen.qml` (no
`kidsMode` reference); `DetailsScreen.qml`, `ShowDetailScreen.qml`,
`SearchScreen.qml`, `Sidebar.qml`, `EpisodeRow.qml`, `DetailCapsuleButton.qml`
(use it).
What happens: under a Kids profile the details, show, search, and sidebar
surfaces switch palette and copy; Home, Movies, TV Shows, Settings, and the
player do not. The released app applies the kids theme from the shell.
Found: `git grep -c kidsMode -- qml` at 81c8fa8. Not run on a display.

## No drop-to-play overlay and no post-play handoff card
Where: `qml/Main.qml`, `qml/screens/PlayerScreen.qml`.
What happens: dragging a file onto the window does nothing, and the released
"pairs well with" card after playback does not exist. `git grep DropArea` is empty.
Found: source read at 81c8fa8.

## Error toast never dismisses itself
Where: `src/app/ApplicationController.cpp` (`raiseError`),
`qml/components/ErrorToast.qml`.
What happens: a raised error stays on screen until the viewer clicks its close
button; there is no timer. The released toast dismisses after 5 seconds. The
toast also uses fixed 18 and 16 px type and a text glyph, where the released
toast scales 13/18 and 12/16 and draws a gold triangle.
Found: source read at 81c8fa8; compared with `Marquee/AppState.swift` `showError`.

## Search covers movies only
Where: `src/search/SearchSession.*` (built on `LibraryModel`, which holds movies
only), `qml/screens/SearchScreen.qml`.
What happens: shows and episodes are never searched, yet the landing hint says
"Titles, shows, episodes, cast, directors, genres, years, and filenames". Buffered
typing before the Search route appears is not carried over. The released pending
state never shows because evaluation is synchronous.
Found: source read at 81c8fa8; `ApplicationController` filters the library model
to movies before `replaceItems`.

## A partially readable library root is only logged
Where: `src/catalog/CatalogStore.cpp` (`applyScan`, `Incomplete`),
`src/catalog/CatalogWorker.cpp`, `src/catalog/LibraryScanner.cpp` (`collectInto`).
What happens: when a folder in a root cannot be read, what did scan is stored,
its existing rows are kept and no row is removed, and a warning goes to the log.
A file that is listed but cannot be stat'ed is skipped and logged the same way,
but keeps its row and does not stop the removal of deleted files. The viewer is
told nothing in either case, unlike an unavailable root.
Found: source read at 81c8fa8.

## A listing entry with no type that fails stat is dropped, and a Complete walk deletes its row
Where: `src/catalog/LibraryScanner.cpp` (`collectInto`, the `QDir::entryInfoList` listing), `src/catalog/CatalogStore.cpp` (`applyScan`, `Complete`).
What happens: when a filesystem driver gives no entry type in the directory listing and the stat then fails, Qt's listing drops the entry outright, so the scanner never sees it and cannot report it in `unreadableIds`. A `Complete` walk then deletes the entry's row, or every row under it when it is a folder. This was already true on 95952b7.
Found: review of the scan fix (75238b5..97a4b89), by reading Qt's directory listing code, not by a run.

## Sorting and search order use code-point collation when the process has no UTF-8 locale
Where: `QCollator` default-constructed in `src/models/PlaySomething.cpp` (`browsesBefore`), `src/models/LibraryModel.cpp`, `src/models/HomeRowsModel.cpp`, `src/models/ShowsModel.cpp` (`caseInsensitiveBefore`) and `src/search/SearchSession.cpp` (`localizedCollator`); `src/main.cpp` sets only `LC_NUMERIC`.
What happens: a `QCollator` takes the process locale. With no `LANG`, or `LANG=C`, `C.UTF-8` or `POSIX` (a bare ssh session, a service unit), the locale is C and titles collate by code point, not as the released `localizedCaseInsensitiveCompare` does: "\u00C6on Flux" sorts after "Zebra", and "Alien\u00B3" after "Aliens". Movies, Home rows, Shows, Play Something order and Search order differ from the same library under `en_US.UTF-8`. The app does not set a locale of its own.
Found: `tst_play_something` and `tst_search_session` failed 3 cases under `env -u LANG -u LC_ALL` and passed with `LANG=en_US.UTF-8`; a probe `QCollator` gave Æ after Zebra under C and before it under en_US. The tests now pin en_US; the app was not changed.

## Hardware decoding shows black frames for H.264 on an AMD Radeon HD 6770M
Where: `src/playback/MpvVideoItem.cpp` (`mpv_set_option_string(core, "hwdec", ...)`, default `hwdec=auto-safe`); `src/settings/SettingsStore.cpp` (default `playback/hardwareDecoding=true`).
What happens: on an AMD Radeon HD 6770M (TeraScale 2, Mesa r600 VA-API) the default `auto-safe` picks VA-API and decodes H.264 to black frames: sound and clock run, the picture is black. HEVC 10-bit falls back to software on that machine and shows.
Found: standalone mpv on that machine, not the app: a frame from `--hwdec=vaapi-copy` had mean brightness 0, and the same frame from `--hwdec=no` showed the picture.

## A library scan stats each file more than once
Where: `src/catalog/LibraryScanner.cpp` (`collectInto`, `folderArtworkIn`).
What happens: each media file is stat'ed afresh by path once; a season folder
also re-lists its own and its show folder's directory for artwork, so the show
folder's files are listed again for every season. The cost is linear and mostly
served from the kernel cache, but on a network mount a large library pays for
the extra round trips.
Found: review of aa0533e.

## A moved library is treated as a new library
Where: `src/catalog/CatalogStore.*` (root identity keyed on the configured path),
`qml/screens/SettingsScreen.qml`.
What happens: pointing a library at a new path creates new rows and drops watch
state and resume points for the old ones; nothing can relink a root. This is
deliberate while no UI states the move explicitly.
Found: comment in `CatalogStore.hpp`, re-read at 81c8fa8.

## Product text and code comments point at the removed plan
Where: `qml/screens/SettingsScreen.qml:568` (user-visible string "…arrive with
the player and sound milestones named in the plan"), comments at
`qml/screens/SettingsScreen.qml:610`, `:634`, `:705`, `:726`,
`qml/screens/DetailsScreen.qml:410`, `tests/details/tst_media_details.cpp:1696`.
What happens: the Settings screen tells the viewer to look in a plan that no
longer exists, and the comments cite "plan section 5" and "the plan's Settings
gaps".
Found: `git grep -n "plan"` over `src qml tests` after the plan was retired.

## Settings diagnostics export omits crash reports and does not reveal the file
Where: `src/settings/SettingsSession.cpp` (`writeDiagnosticsSnapshot`),
`qml/screens/SettingsScreen.qml`.
What happens: the export writes the app version, OS, kernel, CPU, library roots,
and catalog and settings paths to a JSON file in the data directory and shows its
path. It includes no crash reports and
does not open or select the file; the image-cache summary shows the disk size
only because Qt keeps no hit counters; the released QA sound-pack hook is not
carried.
Found: source read at 81c8fa8, against the released settings page.

## Player teardown stress test loses a frame under a software-rendered compositor
Where: `tests/playback/tst_playback.cpp` (`repeatedPlayerTeardownKeepsPlaybackHealthy`).
What happens: at a doubled device pixel ratio on a Wayland compositor that
renders in software (Mesa llvmpipe), the complete playback binary intermittently
fails to see the third decoded frame in this case, while the neighbouring
fallback rows pass. Whether it is the test's timing or a real teardown race is
unknown. On a headless run the case skips.
Found: recorded in the retired plan's detail-surface repair notes; not
reproduced at 81c8fa8 because the host runs the suite without an OpenGL display.

## Several regressions were never run against the unfixed code
Where: `tests/browse/tst_library_browse.cpp`
(`movieFallbackNamesTheFormatBadge`,
`libraryModelProjectsTheFormatBadgeAsTheDetailsSurfaceDoes`,
`paintedBackdropUsesPhysicalPixelsWhateverTheSourceTag`,
`theFallbackSymbolSurvivesRepaintsAndModeChanges`),
`tests/playback/tst_watch_progress.cpp`
(`aDelayedEchoOfAnOlderRowCannotMoveATitleBackwards`,
`theSurfaceReportsALengthThatArrivesAfterTheFirstRow`).
What happens: they pass, but no record shows they fail without their fix, so a
test that cannot fail would go unnoticed.
Found: retired plan listed the reverted-source red runs as owed; re-checked that
the tests exist at 81c8fa8.

## Theater-host proof covers only everyday use
Where: `tests/playback/tst_playback.cpp` (its render cases skip without an
OpenGL scene graph; nine at ab91a38), `src/ui/FocusRing.cpp` (OpenGL branch), `src/playback/MpvVideoItem.cpp`,
`tests/browse/tst_library_browse.cpp` (lean-back boundary cases skip as an
unsupported fixture when the compositor grants a wider window).
What happens: the owner runs Marquee on the theater host and watches from it,
so launch, browsing, focus and playback work on a display; the headless gate
skips the render cases and proves none of it. What no record shows: 4K and
HEVC decode, which decoder libmpv picks (the app never logs it, so hardware
decoding cannot be confirmed from its output), PipeWire routing, repeated
fullscreen, whether HUD animation is paced by the film's frame rate
(`MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME`), the focus-ring blend on the GPU,
a two-minute SDR playback with the HUD cycling for a picture-brightness
shift, the empty, loading and failure states on a display, and a
physical-remote pass naming its input path, so whether the theater remote
needs more than keyboard and media-key events is not known.
`docs/RUNTIME_SMOKE_TEST.md` is the checklist for a recorded run.
Found: `ctest` skip counts and source read at 81c8fa8; the owner's account of
daily use, 2026-12-22.

## Playback under host memory pressure is unmeasured on v3
Where: `src/playback/MpvVideoItem.cpp`, `qml/screens/PlayerScreen.qml`;
`tests/playback/tst_playback.cpp` has no resource-pressure case.
What happens: a v2 incident showed laggy playback while the host swapped heavily
(8 GB host, about 2.9 GB swap growing 12 MB/s, 4.8 GB free disk). Whether v3 shows
it is unknown. Comparing v3 against standalone mpv cannot separate host
provisioning from a shared libmpv defect, because both drive libmpv.
Found: retired ISSUE-002, carried over unchanged in substance.

## No sanitizer run, install smoke test, or crash collection
Where: `CMakeLists.txt`, `cmake/Packaging.cmake`, `scripts/`.
What happens: `MARQUEE_ENABLE_SANITIZERS` exists but no script or CI job runs
it, and there is no install, upgrade, or migration smoke test of an installed
package. Nothing collects crash logs.
Found: `git ls-files` and `git grep sanitiz` at 81c8fa8; re-checked when the
packages were added.

## Swift and Xcode build tooling still ships beside the v3 gate
Where: `scripts/quality-gate.sh`, `scripts/toolchain-quality-gate.sh`,
`scripts/build-qa-app.sh`, `scripts/build-local.sh`, `scripts/diagnose-build.sh`,
`scripts/release.sh`, `scripts/perf-trace.sh`, `scripts/verify-*.sh`,
`scripts/test-quality-gate-legacy-import.sh`, `scripts/hammerspoon/`,
`Marquee.xcodeproj`, `Package.swift`, `MarqueePatches/`.
What happens: these still run Xcode, SwiftPM, `xcrun`, and the DEBUG harness
gate. The documentation now treats `Marquee/` as a frozen read-only reference
that is never built, but nothing stops a run of `quality-gate.sh`, and the
scripts' own headers still describe Mac builds and releases.
Found: `ls scripts` and the script headers at 81c8fa8, while retiring the Mac gate
from the docs.

## Kids loose-file check stalls the GUI thread when a library root is offline
Where: `ApplicationController::isRefusedLooseFile` and `playLocalFile` in `src/app/ApplicationController.cpp`.
What happens: on a restricted profile every loose-file request resolves and stats every hidden catalog title on the GUI thread (`canonicalFilePath` and `stat`). When a root is an offline network mount or a missing USB disk those calls can block, so each request freezes the UI until they time out, not only the first one. The request is refused afterwards, but only after the stall. Adult profiles and sessions with no profile do not run the check. Since aa1b5e1 the titles of a root the latest scan found unavailable are refused without being read; a root that dies after that scan is still read (see the Play Something entry below for the same limit).
Found: review of 5a5d848; the code comment already notes the GUI-thread cost. No file-open path calls it yet (`--play` runs before a profile is chosen), so it is not reachable from the UI today.

## Kids loose-file check can read the wrong file after a library root moves
- Where: `src/app/ApplicationController.cpp` around line 660 (`isRefusedLooseFile`).
- What happens: the check reads the identity at the kept canonical path first. If that old path still reads but the catalog path now resolves to another disk (a root symlink re-pointed while the old disk stays mounted), the hidden title is checked against the wrong file.
- Found: round 2 review of c322b38.

## A deleted profile's watch progress can stay in the catalog with no owner
Where: `src/app/ApplicationController.cpp` (the `profileDeleted` connection, made only after the catalog worker starts), `src/catalog/CatalogWorker.cpp:126`.
What happens: deleting a profile removes its rows only if the worker is connected and the delete succeeds. A profile deleted before the worker starts is never connected, and a failed delete only logs, so the rows stay in `watch_progress` under an id no profile has. A profile later created with the same id would not collide (ids are UUIDs), but the rows are never reclaimed.
Found: review of 120327a..e264cec.

## Watch progress set aside after an unreadable profiles.json is never read back
Where: catalog migration 5 (`src/catalog/`, table `watch_progress_v4_unowned`), `src/profiles/ProfileStore.*`.
What happens: when `profiles.json` cannot be read at the upgrade, migration 5 renames the old `watch_progress` to `watch_progress_v4_unowned` and nothing ever reads that table. Once `profiles.json` is readable again, the viewer's earlier resume points and watched marks stay orphaned and no profile receives them.
Found: report of fix commit 1fe4413.

## Sidecar subtitle "Cars 2.en.srt" is listed for "Cars.mkv"
Where: `src/playback/SubtitleDiscovery.*` (in the other clone).
What happens: discovery follows the released rule, in which a space counts as a separator after the video's base name. So "Cars 2.en.srt" is listed in the subtitle menu for "Cars.mkv" (not auto-selected), though it belongs to another film.
Found: report of the tracks fix 72bfea2.

## A 6-minute title stopped from 2:00 on is marked watched
Where: `src/playback/PlayerController.cpp:70-71` (`watchedToTheEnd`).
What happens: the "last 5 minutes" half of the watched rule still applies to short titles, so a title of 6 minutes counts as watched once the viewer stops anywhere from 2:00 on, the point where a resume point starts to count. The viewer who stops a short film part-way through gets it marked watched and no resume point instead. Before the two-minute floor the same title was marked from about 1:00.
Found: review of 276354c..8f819a2.

## A resume row written before the length is known is never withdrawn if the title is under 5 minutes
Where: `src/playback/PlayerController.cpp:135-137` with `:198` (`isResumePoint` and `recordProgress`).
What happens: an unknown length does not block a resume point, so a row can be written before libmpv reports the length. When the length then arrives and turns out under 5 minutes, `recordProgress` runs again, finds the title is not a resume point and returns without writing, so the earlier row is left in the catalog and the title can show as "Continue Watching" although titles under 5 minutes are not meant to have a resume point.
Found: review of 276354c..8f819a2.

## FocusNavigator remembers columns by row number, so a row inserted above shifts them
Where: `src/navigation/FocusNavigator.cpp:49-54` (`m_rememberedColumns`).
What happens: the remembered column of each row is stored at the row's index. When a row is inserted above (a new Continue Watching row, for example), the remembered columns stay at their old indexes, so Up from a row lands on the next row up at the column that belonged to a different row.
Found: Home rows review.

## tst_profile_picker fails 3 of 9 cases under xvfb
Where: `tests/profiles/tst_profile_picker.cpp:133`, `:185`, `:257` (`theRemoteWalksTheTopRowAndTheManageControl`, `selectingAProfileFadesThePickerThenShowsTheShell`, `managementModeExposesTheActionsAndBackLeavesIt`).
What happens: under `xvfb-run -s "-screen 0 1920x1080x24"` the focused profile id is empty and the focus kind is "add" where the test expects "manage"; 3 of 3 runs, the same on the build from before the shadow change. It passes offscreen under ctest.
Found: gate run for the first-frame freeze fix.

## everyHudControlWorksWithAPointer fails when tst_player_hud runs directly offscreen
Where: `tests/playback/tst_player_hud.cpp:1057` (the window is still fullscreen).
What happens: 3 of 3 runs fail when the binary runs directly with `QT_QPA_PLATFORM=offscreen`; the case passes under ctest.
Found: review of a41f841.

## MediaItemRow logs a TypeError when a row is torn down with a placement queued
Where: `qml/components/MediaItemRow.qml` (`reconcilePlacement`, queued with
`Qt.callLater` from `onWidthChanged`, `onCardStrideChanged`, and
`onHaloPaddingChanged`).
What happens: if the row is destroyed before the queued call runs, Qt logs
"Property 'scrollToFocusedCard' of object MediaItemRow ... is not a function"
once per row, beside `QQmlVMEMetaObject: Internal error - attempted to evaluate
a function in an invalid context`. Nothing visible breaks, but it hides real
warnings. It shows in `tst_media_details` (More Like This) and in
`tst_home_screen` when a profile switch replaces Home's rows. It also shows at
window (or app) teardown on Home, Details and More Like This rows, 3-4 per test
under xcb in `tst_media_details` and `tst_home_screen`; the count is the same
before and after 14c9132.
Found: `tst_home_screen` at the Home rows commit; teardown count from
`tst_media_details` under xvfb with `QT_QPA_PLATFORM=xcb`.

## The GUI thread still touches files of a root that goes away between refreshes
Where: `ApplicationController::playSomething`, `playMediaId` and `playNextEpisode` in `src/app/ApplicationController.cpp` (`m_unavailableRootIds`), `MpvVideoItem::addSidecarSubtitles` in `src/playback/MpvVideoItem.cpp`, and every `Image` of library artwork in `qml/`.
What happens: titles of a root the latest finished refresh found unreachable are withheld from every surface and never touched (aa1b5e1). A network mount or drive that dies after that refresh is still read on the GUI thread. Play Something stats up to five titles per press, and `QFileInfo::isFile` on a dead hard NFS mount may never return (a minute or more on soft NFS or CIFS). Playing a title stats its file, and starting playback lists its folder for sidecar subtitles. Qt Quick stats every artwork file it loads on the GUI thread even with `asynchronous: true`: six calls per image (a `statx` for each of the five `QFileSelector` candidates `+Fusion`, `+en_US`, `+unix`, `+linux`, `+omarchy`, and one `access`), so each card or hero slide that scrolls in blocks for the device timeout six times. Refreshes run on startup and on settings changes, not on a timer, so nothing marks the root unavailable until one runs.
Found: review of 0ef4e95..ff928d9; the fix for the first round stops at what the catalog worker already knows. Facts about images and playback: `tst_unavailable_root` with an LD_PRELOAD shim that sleeps on a plugged drive's paths, at aa1b5e1.

## A hanging root delays the first projection of every root
Where: `CatalogWorker::refresh` in `src/catalog/CatalogWorker.cpp`, `LibraryScanner::scan` in `src/catalog/LibraryScanner.cpp`.
What happens: roots are scanned one after another and the projection is published after the last, so a root whose mount takes its device timeout per call (an automount with `x-systemd.device-timeout=10`) holds back the titles of every readable root by that long: about 8 s on a laptop with one missing drive and one local folder, longer with two missing drives. The interface stays responsive and Home shows its scanning state meanwhile, but no title appears until the hanging root's scan ends.
Found: an LD_PRELOAD shim that sleeps 3 s per call on a missing drive's paths, at aa1b5e1: the worker's four calls on two missing roots held the first projection about 12 s.

## Home's missing-folder notice stays until a scan runs
Where: `ApplicationController` (`unavailableLibraryRoots`), `src/settings/SettingsSession.cpp` (`rescanLibrary`).
What happens: nothing watches for a drive coming back. After the drive is plugged in, Home keeps its notice and the drive's titles stay withheld until a scan runs: the viewer presses Rescan in Settings, changes a library folder, or restarts. The notice says to rescan in Settings.
Found: design of the notice at aa1b5e1.

## tst_player_hud hangs on window teardown and once aborted before any output
Where: `tests/playback/tst_player_hud.cpp`, `~QQuickWindow` on teardown.
What happens: two runs on 2026-10-16, both under load on the shared host. One hung in `~QQuickWindow` when a case's window was torn down and never finished. The other aborted with a core dump before printing any output; the rerun passed 23/23. The cause is not known and neither run was reproduced.
Found: the next-episode flow review runs (3b445ef..4da0105), running `tst_player_hud` under xvfb.

## A large shadow still blocks the GUI thread for seconds on the software scene graph
Where: `qml/components/SoftShadow.qml` (the Canvas path, used when `GraphicsInfo.api` is Software), `qml/components/SoftShadowCache.js`.
What happens: Qt's Canvas `shadowBlur` is three passes of a (2r+1)x(2r+1) box per pixel (`qt_image_boxblur` in qtdeclarative), on the GUI thread. A hidden shadow no longer paints, and a shadow already blurred at one device pixel per point is copied (on Arch, Home's first frame in `tst_remote_shell` fell from 2.3 s to 0.3 s; in the replica the whole suite from 43 s to 18 s), but each new shadow is still blurred in full: on Qt 6.8.3 in the Ubuntu replica a focused episode row's lift (1490x307, blur 22) took 1.8 s and its glow 2.2 s, and Home's hero glow (1277x620, blur 26) about 3.4 s on Arch. At any other ratio nothing is copied: `tst_library_browse_hidpi` (`QT_SCALE_FACTOR=2`) took 720 s of its 900 s ctest limit at `-j2` in the replica. The window ignores the remote meanwhile. The GPU scene graph uses `MultiEffect` and is not affected. Suggested fix: draw the software shadow in C++ with the same three box passes as running sums (constant work per pixel), which also lifts the one-ratio limit of the copy.
Found: review of 0e91322..ba2fc10; measured again with `qt.scenegraph.time.renderloop` while fixing the Linux CI run (a polish of 6,634 ms after a profile switch).

## A track query can block the GUI thread on libmpv's audio teardown
Where: `src/playback/MpvVideoItem.cpp:946` (`applyDefaultTracks`).
What happens: `applyDefaultTracks` called `mpv_get_property` on the GUI thread, which blocked until the 300 s test watchdog fired while libmpv's core thread waited in `pw_thread_loop_stop`. Seen under xvfb with an empty `XDG_RUNTIME_DIR` on the base build.
Also: `seekAbsolute` and `seekRelative` (`src/playback/MpvVideoItem.cpp`) call `mpv_command` synchronously on the GUI thread, so a Left or Right tap, a progress-bar click or Restart waits for libmpv's core thread the same way. They predate the scrub work. Found: review of 2cf77ff..2db00b3.

## playerRouteRendersDecodedVideoRightSideUp fails about 1 run in 10 under xvfb
Where: `tests/playback/tst_playback.cpp:831` ("No decoded video reached the Qt Quick scene").
What happens: about 1 in 10 full `tst_playback` runs under xvfb/xcb fail this case. It fails the same way on the 4da0105 source, so 9cc342b did not introduce it. 15 of 16 targeted reruns of the case passed.
Found: round 3 review of 4da0105..9cc342b.

## tst_player_window crashes now and then when a process builds a second engine and window (Qt text node, predates the player work)
Where: `tests/playback/tst_player_window.cpp` (every case builds and tears down its own `QQmlApplicationEngine` and window); `tests/CMakeLists.txt` runs it with `QSG_RENDER_LOOP=basic`.
What happens: `QSG_RENDER_LOOP=basic` removed the render-thread crash in the glyph cache but not the heap corruption: 1 of 3 `ctest --repeat until-fail:15` runs went 10 passes then "corrupted double-linked list" in `~Env` (`QV4::MemoryManager::~MemoryManager`) after `theTitleBlockMatchesTheReleasedSpacingAndShadow`, and the watchdog's stack dump then hung the process until the 300 s limit. A sanitizer build (address, basic loop, xvfb) segfaulted in 1 of 3 runs on the GUI thread in `QRawFont::pixelSize()` <- `QSGInternalTextNode::addGlyphs` <- `QQuickText::updatePaintNode` during `load()` of `thePointerHidesWithTheHudAndReturnsOnMovement`, a read of a garbage pointer, not a reported use-after-free. It is not specific to the player: a shell-only probe that builds a new engine and window per iteration and never opens the player segfaults in the same `QRawFont::pixelSize()` <- `QQuickText::updatePaintNode` frame on 95952b7 (ASan, 2 of 6 runs) and on f1519ea (3 of 6). 820 player open/close cycles in one window (ASan and debug, both render loops) did not crash. The shipped app builds one engine and one window per process. The cause inside Qt is not known.
Found: round 3 fix run on e57c731, `--repeat until-fail:15` under xvfb after the basic-loop change.

## A source can stay in startup after a reload of the same file
Where: `src/playback/MpvVideoItem.cpp:306-308` with `:1195-1196`.
What happens: play A, call `setSource(B)` while B's loadfile is not issued (no render context) or is rejected, then call `setSource(A)` again. The second call returns early with `m_fileLoaded` already false, so A's positions are ignored and `startupPending` stays set until the surface comes back. Reachable only with a lost surface or a rejected loadfile.
Found: round 3 review of 4da0105..9cc342b.

## libmpv's lanczos scaler passes sometimes write NaN under Mesa's software GL
Where: libmpv 0.41's default `scale`/`cscale` (separable lanczos), reached through `MpvVideoItem`'s render context; `MpvVideoItem` has asked for bilinear since 13a940f, so Marquee no longer shows it.
What happens: with the lanczos defaults on llvmpipe (and on softpipe), about 1 render context in 3 draws a black or banded picture for its whole life. Reading mpv's offscreen textures back after the render shows NaN in alternate rows of the 80x120 chroma pass and in every 9th row of the 160x1080 luma pass, while the decoded frame (`screenshot-raw video`), the 2x256 weights texture (all 256 rows sum to 1) and the framebuffer state are intact. Not isolated: the cause inside mpv or Mesa is unknown. Facts: `mpv --vo=gpu` under the same xvfb never failed in 30 runs; `MALLOC_PERTURB_` set to 1, 85 or 128 made it vanish (36 of 36 phases fine against about 1 in 3); `dither-depth=no`, `LP_NUM_THREADS=0`, `hwdec=no` and an exposed window before the first grab did not help; scale and cscale both bilinear gave 0 of 45 phases. Any scaler that goes through the weights texture (spline36, ewa_lanczos) may show it if a later change selects one.
Found: investigation of the playbackSurvivesLosingAndRegainingItsRenderSurface flake, 2026-10-16.

## The macOS 2.0.2 license file lacks the Rust standard library's texts
Where: `THIRD_PARTY_LICENSES.md`, `Libdovi` section.
What happens: `Libdovi` is a Rust static library built with `-Zbuild-std`, so it contains the Rust standard library (archive members `std`, `core`, `alloc`, `compiler_builtins`, `hashbrown`, `gimli`, `addr2line`, `miniz_oxide`, `object`, `memchr`, `rustc_demangle` and others). libdovi-build does not record the nightly toolchain it used, so those crates' versions and license texts are not in the file; only the `dolby_vision` crate and its Cargo.lock dependencies are.
Found: listing the arm64 archive members of `Libdovi.xcframework` from libdovi-build release 3.3.2 while writing `THIRD_PARTY_LICENSES.md`.

## The player does not keep the screen awake
Where: `src/playback/MpvVideoItem.cpp`, `qml/screens/PlayerScreen.qml`.
What happens: nothing holds off the idle screen blanker while a film plays. The released app holds a display-sleep assertion while unpaused (`MPVPlayerService.swift:3486-3502`); libmpv's own `stop-screensaver` does nothing without a VO window under the render API.
Found: comparing the HUD with `PlayerControlsOverlay.swift` and `PlayerView.swift`; neither exists in `qml/` or `src/`.

## The player does not tell the viewer audio is unavailable
Where: `src/playback/MpvVideoItem.cpp`, `qml/screens/PlayerScreen.qml`.
What happens: when libmpv cannot open an audio output the film plays silently with no word to the viewer. The released HUD shows a "speaker.slash" badge top right with the notice (`PlayerView.swift:147-157`, `:549-570`, `MPVPlayerService.swift:1697`, `:1711`).
Found: comparing the HUD with `PlayerControlsOverlay.swift` and `PlayerView.swift`; neither exists in `qml/` or `src/`.

## The player HUD has a status-and-hint row the released app does not
Where: `qml/screens/PlayerScreen.qml` (the `playbackStatus` row in the controls column under the progress bar).
What happens: under the progress bar the Linux HUD shows a "Playing"/"Paused" label and a line of key hints. The released bar has neither (`PlayerControlsOverlay.swift:261-267`); the space under its bar is the 8 (14 in lean-back) padding (`:301`). The row adds height to the controls and the gradient.
Found: review of 95952b7..4efbbe8, comparing the HUD with the released overlay.

## A finished title replayed part-way leaves the profile's taste
Where: `src/models/TasteModel.cpp` (`build` reads `MediaItem::watched`),
`src/catalog/CatalogStore.cpp` (`recordWatchProgress` overwrites `completed`).
What happens: the released app keeps a per-profile ledger of every title ever
finished (`WatchProgressStore.completedTitlePaths`, never cleared by a later
viewing). v3 stores one `completed` flag per title and profile, so a title
finished once and later played part-way is no longer watched: it can come back
in Play Something and Because You Watched and stops shaping that profile's taste.
Found: Home taste rows task, reading `LibraryState.currentTasteProfile` against `CatalogStore`.

## Without metadata a file's length is known only for titles the profile has started
Where: `src/models/HomeTasteRows.cpp:36` (`runtimeSeconds`), `src/catalog/CatalogStore.cpp:377` (`COALESCE(w.duration_ms, 0)`), `src/models/SeasonalRows.cpp` (`heroScore`).
What happens: with no metadata a movie's `durationSeconds` comes only from the profile's own `watch_progress` row, so Short Tonight and the hero's length terms see only titles that profile has started. The released app probes the length of every file.
Found: review of the Home taste-rows lane (fa1f0c5..7143233).

## tst_catalog_bootstrap concurrentBootstrapsMigrateTheCatalogOnce fails with "database is locked" under host load
Where: `tests/catalog/tst_catalog_bootstrap.cpp` (`concurrentBootstrapsMigrateTheCatalogOnce`), `CatalogDatabase::migrate` in `src/catalog/CatalogDatabase.cpp` (`BEGIN IMMEDIATE`).
What happens: four threads open and migrate one catalog at once, and the case fails with "SQL failed: database is locked ... BEGIN IMMEDIATE" when the host is busy (a load average of 5 to 25 on 4 cores; 4 of 4 isolated runs at load 12, the same on a scratch build of c024e28 before the change). It passed alone in 3.7 s on a quiet host and the target passed once at load 4. It failed the same way in the Ubuntu 24.04 runner replica with ctest at `-j2` on 2 cores (the suite took 222 s beside two software-shadow suites), and then passed 3 of 3 runs on its own there (about 105 s each). It does not touch library roots. Each connection already waits up to 5 s (`PRAGMA busy_timeout = 5000` in the constructor), and each migration takes the lock in its own `BEGIN IMMEDIATE`, so a loaded host can keep an opener waiting past that. Suggested fix: retry `BEGIN IMMEDIATE` in `migrate` until a longer deadline, or take the lock once for the whole run of migrations, so a second opener waits for the first.
Found: the gate runs for the missing-root work on a shared host.

## Several QML tests wait a fixed 5 s for a projection and fail on a busy host
Where: `tests/browse/tst_movies_route.cpp` (`theMoviesRouteShowsTheLibraryRatherThanTheRewriteStatusScreen`, `reduceMotionPlacesTheRowWithoutRunningItsSpring`), `tests/details/tst_media_details.cpp` (`backOnTheDetailsSurfaceReturnsToTheLibrary`), `tests/browse/tst_home_screen.cpp` (`aTappedCardOpensThatCardRatherThanTheFocusedOne`, `contentY > 0`), `tests/browse/tst_library_browse.cpp` (`leftAtTheFirstColumnReturnsFocusToTheSidebar`, `rowCount() == 16` at :4188).
What happens: with the host at a load average of 17 to 25 on 4 cores, QTest reports "the requested timeout (5000 ms) was too short, 12200 ms would have been sufficient" and the Home case sees no scroll yet. Each passes alone and in a later run at load under 6. The library case failed once at a load of 3 to 7 ("6350 ms would have been sufficient") and the Home case again at a similar load, each in a run of 10 or more cases, and each passed alone at once. Suggested fix: use `QTRY_*_WITH_TIMEOUT` with 30 s for waits that follow a catalog projection, as `tst_kids_content` now does.
Found: the full gate run for the missing-root work, load average above 17; the library case and the second Home failure in the gate run of the missing-root review fixes.

## A story place can open the single-path cut of Bandersnatch past its end
Where: `StorySession::begin` and `ApplicationController::storyStartFor` (`src/story/StorySession.cpp`, `src/app/ApplicationController.cpp`).
What happens: a title named as *Black Mirror: Bandersnatch* (2018) opens where the profile's story stands (the start of its segment on the 5:12:14 master), because libmpv only says whether the file is the master once it reports the length. If a profile has a story place from the master and the file is later put back to the 93-minute cut, that place can lie past the cut's end; the cut then reaches its end at once and is marked watched instead of resuming at its own resume point. A place inside the cut's length works: the session seeks to the film's resume point once the length is known (`theSinglePathCutPlaysAsAFilmFromItsResumePoint`). The card's facts have the master replacing the cut, so this needs the file swapped back. Suggested fix: keep the length of the file a story place was made on with the place, or have the scanner probe file lengths, and open a candidate at its story place only when the file's length is known to match.
Found: reading the candidate path while finishing the branching-film work; not reproduced on a display.

## A tst_playback case fails in the worker container on 6a8c6a5 as well
Where: `tst_playback` (`theClockNeverShowsAPreviewTimeAfterRelease`: "the clock showed 9.67 after a release landing at 9.33").
What happens: it fails the same way on the branching-film branch and on a clean build of 6a8c6a5 in an Arch container on 2 cores at a load average of 5 to 10, under Xvfb (Mesa llvmpipe) with `DISPLAY` set for the tests that do not pin a platform. Every other test passes there. Whether this is a load, software-GL or locale effect is not known; it was not run on the theater host. It passes under ctest's offscreen platform in an Ubuntu 24.04 container with Qt 6.8.3. The other three cases this entry listed were fixed: a collator cached before the test set its locale, a test that pressed Back once where a starting player first hides its HUD, and a Home test that read the missing-folder notice's height before its column had laid out the folder lines.
Found: the gate runs for the branching-film work, re-run on a separate build of 6a8c6a5.

## The web app has not run on a real phone or tablet
Where: `web/`, `src/server/`.
What happens: everything the web app does is checked in headless Chromium on Linux with phone and tablet viewports, touch input and emulated safe areas (`tests/web/browser.mjs`). Nothing was run on iOS Safari, iPadOS, or Android Chrome. Unchecked there: converted playback through Managed Media Source on iPhone (iOS 17.1 and later) and Safari's native HLS on older iPhones, Safari's full-screen video (`webkitEnterFullscreen`), installing to the home screen, which needs the server behind HTTPS (or `localhost`), lock-screen controls, and storage eviction of an installed app. The server speaks plain HTTP, and browsers allow a service worker only on HTTPS or `localhost`: a phone that opens the server by its LAN address keeps the catalog and progress while the page is open but cannot reload the app offline or install it. An HTTPS front (`tailscale serve`, a tunnel or a reverse proxy) gives the full app.
Found: the media server and web app work, which had only the container's Chromium.

## The server's HLS playlist is live to Chromium's own HLS player
Where: `MediaTools::startHls` (`src/server/MediaTools.cpp`), `GET /api/v1/stream/{id}/hls/…`.
What happens: the encoder writes an EVENT playlist that grows while it works, much faster than real time when the video is copied, and has no end tag until it is done. Chromium's native HLS (Chromium 158 in the container) treats any playlist without an end as live: it jumps to the newest segment on its first reload, then fails with `DEMUXER_ERROR_COULD_NOT_PARSE` after about five seconds. The web app does not use HLS where Media Source Extensions exist (every Chromium and Firefox, Safari on iPad and on iPhone since iOS 17.1); it plays the fragmented MP4 (`/stream/{id}/fmp4`), which the browser suite checks for continuous play, long pauses and seeks. HLS remains for Safari on older iPhones and for TV clients. The playlist carries `#EXT-X-START:TIME-OFFSET=0`, which Apple's players honour, but none of those players were run here. A TV client built on Chromium's or a similar player's live handling would hit the same jump. Suggested fix: a VOD playlist with every segment listed up front, which needs segment boundaries known before encoding (always re-encode with fixed keyframes, or read the file's keyframe index), and a server that starts the encoder at whichever segment is asked for.
Found: the first review of the media server, reproduced again while fixing it.

## The macOS and Windows test steps have no green run yet
Where: `.github/workflows/v3-desktop.yml` (the Windows `Test` step is `continue-on-error`; the macOS one gates since the fixes below, unproven on a runner), `cmake/Packaging.cmake`, `src/main.cpp` (the macOS GL format), `src/support/FileIdentity.cpp` (Windows), `src/server/server_main.cpp` (Windows).
What happens: the workflow's first run (49836520370, on f945d05) failed on Linux and macOS, and on Windows it built and packed but 15 of 52 suites failed. The causes read from that run's logs and from the code are fixed, but the fixes were run only in Linux containers: Arch with Qt 6.12 and libmpv 0.42, and Ubuntu 24.04 with Qt 6.8.3, libmpv 0.37 and Node 22, as on the Linux runners. Not yet seen on a runner:
- macOS: run 50130026334 (on 92ca2e4) failed `tst_player_tracks` `aRelativeSeekMovesFromWhereTheFileIs` (the null audio output's 0.2 s buffer held libmpv's clock before a paused seek's target; fixed with a 20 ms buffer) and its Package step's own check, which took the Homebrew install name macdeployqt leaves on `libbrotlicommon` for a load (fixed: `scripts/check-app-bundle.sh` reads load commands). Run 50216602290 (on 93ecc8a) passed every gating macOS step: the Package step found nothing in the `.dmg`'s app that leads out of it, started the app from it (`main window loaded`, every image dyld reported from the bundle or the system) and `codesign --verify --deep` held. Its Test step, then still `continue-on-error`, passed 57 of 60 (`web_browser` skips), `tst_player_tracks` among them, and failed two, both fixed since and the step now gates:
  - `script_check_app_starts` failed every stand-in app. The runner's dyld honours `DYLD_PRINT_LIBRARIES` in the system's own programs, which a Mac with System Integrity Protection on does not, so it reported the stand-in's shell and tools, `/usr/bin/env`, `/bin/bash`, `/usr/bin/dirname` and `/bin/sleep`, and the check counted only `/usr/lib` and `/System` as the system's. Its notes on the images it sets aside (`move loaded to delayed: XPCSupport`, about 520 per program) name no path and were not read as images; they are now left out of the log shown. The packed app passed in Package because it starts no program: dyld's 200 notes there all came from its one process. The check now counts `/usr`, `/bin`, `/sbin` and `/System` as the system's, less `/usr/local` and `/System/Volumes/Data` (`scripts/lib/macos-system-paths.sh`), and its test replays the runner's dyld output (`tests/packaging/dyld/`) on any system.
  - `tst_remote_servers` failed the four cases that give a server its token right after adding it, each left `unpaired` after Qt's 5 s wait and the 10 s more QTest waits before it reports (60 s of the suite's 107 s), well past the cases' 1.5 s request timeout. The answer to the check made without the token arrived after the answer to the check made with it, and was taken for the server's state (fixed in `RemoteServers::testConnection`: only a server's latest check counts; `aLateAnswerIsNotTheState` holds the first answer back and failed before the fix). The other 47 s against about 4 s on Linux are not explained by the log; the next run's time for the suite will show whether they remain.
  Not yet seen: a run whose macOS Test step passes, now that it gates.
- Windows: `tst_home_screen` and `tst_player_hud` crashed with 0xc0000005 inside Qt's `QSystemLocale::query`, reached from `QLocale::uiLanguages` <- `QTranslator::load` <- `QQmlApplicationEngine::loadFromModule`. No Marquee code touches the locale off the GUI thread. MSYS2 builds Qt with C++/WinRT, so `uiLanguages` goes through WinRT's `GlobalizationPreferences` first, and the frame names may be the nearest exported symbols rather than the crash site. The shipped app loads through the same path. A gdb backtrace on the runner is the next step.
- Windows: `tst_library_browse` (and `_hidpi`), `tst_profile_picker`, `tst_remote_servers` and `tst_remote_shell` failed with no QTest output, and reading the code found no Windows-specific cause. They may have hit the same crash. The test programs are now console programs, so the next run prints their output.
- Linux: run 49972232607 (on 28502e9) passed all 59 tests on ARM64 and 58 on x86_64. The one failure, `tst_media_details`, looked for a row's fade only inside a 1.9 s window that a multi-second software-shadow frame can outlast; the case now holds the fade for ten minutes. All 60 tests (with `cmake_qml_deploy_links`) then passed in an Ubuntu 24.04 container set up as the runner is (Qt 6.8.3 from the Qt installer, libmpv 0.37, ffmpeg, Node 22, Google Chrome, `LANG=C.UTF-8`, offscreen), with ctest at `-j2` on 2 cores; there `tst_library_browse_hidpi` took 261 s of its 900 s limit (the software-shadow entry above). The runner runs one test at a time on 4 cores.
- Windows: the cases that stage symlinks (`QFile::link` writes a `.lnk` shortcut there) or POSIX permissions (NTFS ignores the mode bits) skip, so the scanner's symlink and unreadable-folder rules are not checked on Windows.
Also unproven, as before the run: that Homebrew's and MSYS2's libmpv render through Qt Quick's GL context (a 4.1 core profile on macOS; the start check uses the software scene graph and plays nothing), that the Qt deploy step and the runtime-dependency set gather every library libmpv needs, and the Windows installer. Neither app is signed with a developer identity.
Suggested next step: run the workflow, fix what it shows, then drop `continue-on-error` from the Windows `Test` step once it passes.
Found: the all-OS desktop work, which had only a Linux container; run 49836520370 and its fix.

## The macOS .dmg carries a marquee-server that needs Homebrew
Where: `cmake/MarqueeServer.cmake` (`install(TARGETS marquee-server)`), `cmake/Packaging.cmake` (the macOS deploy covers `Marquee.app` only).
What happens: the `.dmg` holds `bin/marquee-server` beside the app, installed without any deploy step, so it loads Qt from Homebrew's paths and runs only on a Mac that has Homebrew's Qt. Suggested fix: either deploy the server's Qt or leave the server out of the macOS package; whether the `.dmg` should carry the server at all is Hermes's call.
Found: reading the install rules; not seen on a Mac. (The plugins this entry also listed, which need QtPdf and QtVirtualKeyboard, load now: run 50130026334's macdeployqt reported nothing unresolved, and the same macdeployqt over Homebrew's bottles copies both frameworks into the bundle.)

## The desktop client has not met a remote network
Where: `src/remote/`, `tests/remote/MockMediaApi.hpp`.
What happens: the client's tests run against an in-process server that speaks Marquee's and Tape Machine's spellings of `/api/v1` as read from `tape-machined`'s routes and `tape-machine-api` at 583ba88, and against `marquee-server`'s contract (`docs/MEDIA_API_V1.md`). The first review ran it against a running `marquee-server` and `tape-machined` (583ba88, scripted worker): pairing, catalog, artwork, subtitles, watch state and a movie request. The show flow (show, season, `kind=tv` search, request, ingest) was run against the same `tape-machined` with its scripted worker. Nothing was run over Tailscale or a tunnel with real latency; a dead tunnel, a cut or stalled transfer and a sign-in page were simulated on loopback. The desktop always direct-plays `/api/v1/stream/{id}` (libmpv plays any container), so the HLS route is not used by it.
Found: the media-server client work.

## The Roku channel plays a title on a server's offline drive, and the Android TV client was not checked
Where: `marquee-roku` `components/lib/Remote.brs` (`rmCatalog`, `rmWatchIn`, `rmMergeWatch`) at 7083fe0; `marquee-android-tv`.
What happens: the channel parses `available` and `library_available` without trouble, but reads them only to mark the whole server "partial" ("Part of <server> is offline", `components/scene/Scene.brs`). Each title keeps its stream path, so a title with `available: false`, or every title of a Tape Machine with `library_available: false`, is listed as playable and fails in the player on the stream's 503. A cleared watch history reaches it: it takes the newer entry at position 0, not watched, as no progress. It keeps times in whole seconds and a tie keeps its own record, so a record of the TV's made in the same second as the clear outlives the clear there. The Android TV client was not on the host that checked this, so nothing is known of how it reads either field or a cleared entry.
Suggested fix: in the channel, keep `available` and `library_available` on each entry and refuse Play on such a title with a notice, as the desktop does; read the Android TV client against `docs/MEDIA_API_V1.md`.
Found: the review that brought the offline-drive and history-clear work to main.

## A Tape Machine drive that goes away after the last sync fails in the player without the offline-drive notice
Where: `ApplicationController::playRemote` (`src/app/ApplicationController.cpp`); Tape Machine's `subtitle_list` and `stream` routes.
What happens: the desktop closes the player with "is on a drive … cannot read right now" when the subtitle list answers `503 source_unavailable`, which is what `marquee-server` answers for a title of an offline root. Tape Machine answers the subtitle list from its catalog (200) and the stream with `503 library_unavailable`, which libmpv reads as a failed open, so the player shows its generic failure. The next sync reads `library_available: false` and Play then refuses its titles with the notice.
Suggested fix: when a remote title's stream fails to open, sync that server before reporting, and show the offline-drive notice if the title or its library reads as unavailable then; or read `503 library_unavailable` from a light request (the title's subtitle file or `/api/v1/library/health`) as `source_unavailable` is read.
Found: reading Tape Machine's routes at 583ba88 during the same review.

## Progress from a device whose clock runs behind can be taken for progress from before a clear
Where: `CatalogStore::mergeWatchProgress` (`src/catalog/CatalogStore.cpp`), `MediaServer::mergeWatchState` (`src/server/MediaServer.cpp`), `progressEntry` (`web/js/library.js`).
What happens: every writer stamps `updated_at` with its own clock, and the server only pulls a time in the future back to now. After a clear, progress stamped at or before the clear's time is stored as the clear, so a phone or TV whose clock is minutes behind the desktop's, played in those minutes after the clear, loses that progress on the next sync. The same skew already decides any two writes that are close in time.
Suggested fix: have the server stamp what it stores with its own receive time when the writer's time is behind it by more than a small margin, or send the writer's clock with each batch so the server can correct it.
Found: the same review, testing that a clear keeps the progress made after it.

## A watch-state pull with `since` misses progress a device sends late
Where: `MediaServer::watchState` (`src/server/MediaServer.cpp`), `docs/MEDIA_API_V1.md`.
What happens: `since` compares each entry's `updated_at`, which is the time its writer recorded, not the time the server stored it. A device that was offline sends progress stamped before a `since` that another client has already used, so that client's later pulls with `since` never return it. The desktop app and the web app always pull the whole state, so neither misses it; a client that pulls only with `since` does. Suggested fix: keep the server's own write time beside each row and compare `since` with that.
Found: the review of the change that clears a server's watch history.

## A cleared watch history leaves the web app's place in a branching film
Where: `ApplicationController::clearWatchHistory`, `StoryStore`, `web/js/store.js`.
What happens: clearing watch history removes this machine's story places, but a story place is not part of `/api/v1` watch state, and the web app keeps its own in IndexedDB. A phone that played Bandersnatch still resumes it where it stood. Suggested fix: carry story places in the watch state, or clear the web app's place when the title's progress arrives as cleared.
Found: the review of the change that clears a server's watch history.

## Artwork that cannot be fetched fails every sync
Where: `RemoteSync::fetchArtwork` (`src/remote/RemoteSync.cpp`), `CatalogStore::remoteArtworkNeeds`.
What happens: each sync asks a media server for every poster, fanart and still it has not cached, up to 400, in the same order. An answer over 20 MB, or one that times out on a slow link, ends the sync as unreachable, and the next sync asks for the same image first. While that lasts, the server reads as unreachable, so Play refuses all its titles, progress stops syncing with it, and the rest of its artwork never comes. An image the server answers with an error is asked for again at every sync. Suggested fix: treat images as story maps are treated: mark one that did not come on its title's row (as `remote_titles.story_missed` does) and ask for it again when the server lists the title again; after a network error, ask for the server's capabilities, as a story map's network error does, and end the sync only if they do not come, so a server still there goes on to watch state and the next sync's 400 go to images not yet asked for.
Found: reading the code while making story maps catch up after a stopped sync.

## A failed clear of watch history still removes story places and reads as a failed scan
Where: `ApplicationController::clearWatchHistory`, `CatalogWorker::clearWatchHistory`.
What happens: the profile's story places are removed before the catalog is cleared, and a catalog error during the clear is reported through `scanFailed`. The viewer then sees a scan failure, keeps their progress, and has lost their story places. Suggested fix: remove story places once the catalog reports the clear, and report a failed clear as itself.
Found: reading the code while making the clear reach media servers.

## Home names no media server that answers with an error, and Play says it cannot be reached
Where: `RemoteServers::unreachableNames`, `ApplicationController::updateServersWithOfflineDrives` and `ApplicationController::playRemote`.
What happens: a server whose last sync or test ended in an answer that is not the server's (a redirect, a 4xx or 5xx) reads as an error in Settings, and one that refused this device reads as unpaired. Play refuses their titles with "cannot be reached right now … plays when it answers again", which never comes true for an address that keeps redirecting (`http://` sent to `https://`) or a device the server dropped, and Home lists neither: its notice names only unreachable servers, and the offline-drive line only reachable ones. A tunnel that serves its sign-in page with a 200 instead of a redirect is named on Home as unreachable after a sync, though a test reads the same page as an error, so whether Home explains the situation depends on how the tunnel answers and on which check ran last.
Suggested fix: name such servers on Home with what Settings says of them, and have Play's refusal say the same (pair again; check the address in Settings); have a test and a sync read the same answer the same way. Cover it with `tst_remote_shell` cases for a redirect and a 401.
Found: the review of the change that reads a redirect from a media server as an error.

## A redirect on a stream gives the media server's token to the redirect's host
Where: `MpvVideoItem::applyHttpHeaders` and the remote `sub-add` in `MpvVideoItem` (`src/playback/MpvVideoItem.cpp`), `ApplicationController::playRemote`.
What happens: the player hands libmpv the server's token as an `Authorization` header (`http-header-fields`), and libmpv's FFmpeg follows up to eight redirects (`max_redirects`), sending the header to every host on the way. A stream or subtitle request that a tunnel's sign-in, a captive portal or a proxy answers with a redirect to another host gives that host the token, which works as this device's pairing until it is revoked. The API client follows no redirect for this reason (`src/remote/ApiClient.hpp`), and a sync whose capabilities, catalog or profile list are answered with one reads as an error, so Play is refused; a redirect that starts after the last sync, that comes while the server is still being checked (from start-up until this session's first sync ends, and during a test: Play is let through then), or that only streams, subtitles, artwork, story maps or watch state get, still reaches the player. With mpv 0.42.0 and FFmpeg 9.1, a 302 from one local address to another delivered `Authorization: Bearer …` to the second; with `--stream-lavf-o=max_redirects=0` the second got no request and the open failed.
Suggested fix: set `stream-lavf-o` to `max_redirects=0` when the core is made, once a real Tape Machine shows that its streams and subtitles never redirect on purpose (`marquee-server`'s do not); or, where the server offers one, give libmpv a stream ticket (`POST /api/v1/stream/{id}/ticket`) in the URL in place of the token, so a redirect can carry at most one title's six-hour ticket. Test with an offscreen audio-only remote stream (`playAudioOnlyForTest`) answered with a 302 to a second local server, which must get no request.
Found: the review of the change that reads a redirect from a media server as an error.
