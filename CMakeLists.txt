cmake_minimum_required(VERSION 3.24)

project(Marquee
    VERSION 3.0.0
    DESCRIPTION "Native local home-theater library browser"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MARQUEE_BUILD_TESTS "Build Marquee tests" ON)
option(MARQUEE_ENABLE_SANITIZERS "Enable address and undefined-behavior sanitizers" OFF)
option(MARQUEE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

include(GNUInstallDirs)

if(MSVC)
    # Sources are UTF-8; Qt's headers expect a conforming __cplusplus.
    add_compile_options(/utf-8 /Zc:__cplusplus)
endif()
include(cmake/CompilerWarnings.cmake)
include(cmake/Sanitizers.cmake)

find_package(Qt6 6.8 REQUIRED COMPONENTS
    Concurrent
    Core
    Gui
    Network
    OpenGL
    Qml
    Quick
    QuickControls2
    ShaderTools
    Sql
)

include(cmake/Mpv.cmake)

qt_standard_project_setup(REQUIRES 6.8)

set_source_files_properties(qml/Theme.qml PROPERTIES
    QT_QML_SINGLETON_TYPE TRUE
)

# The QML module lives in a static library so tests link the shipped module
# instead of re-listing sources or reimplementing QML surfaces.
qt_add_library(marquee_core STATIC)

qt_add_qml_module(marquee_core
    URI Marquee
    VERSION 3.0

    # Keep the tooling copy of the module out of the app binary's directory:
    # the QML engine scans the executable's directory as an import path, and a
    # disk qmldir there conflicts with the statically linked registration.
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Marquee"

    QML_FILES
        qml/Main.qml
        qml/Theme.qml
        qml/components/ConfirmDialog.qml
        qml/components/DetailCapsuleButton.qml
        qml/components/EpisodeRow.qml
        qml/components/ErrorToast.qml
        qml/components/FocusFrame.qml
        qml/components/GradientWordmark.qml
        qml/components/HeroCarousel.qml
        qml/components/LibraryNotice.qml
        qml/components/MarqueeSymbol.qml
        qml/components/MediaItemRow.qml
        qml/components/PlayerCardButton.qml
        qml/components/PlayerHudButton.qml
        qml/components/PlayerTrackMenu.qml
        qml/components/PlayerVolumeSlider.qml
        qml/components/PosterArt.qml
        qml/components/PosterCard.qml
        qml/components/ProfileCard.qml
        qml/components/ProfileEditor.qml
        qml/components/ProfileManagementTile.qml
        qml/components/RemoteSearchKeyboard.qml
        qml/components/SettingsPicker.qml
        qml/components/SettingsFolderList.qml
        qml/components/SettingsSlider.qml
        qml/components/SettingsSwitch.qml
        qml/components/ServerEditor.qml
        qml/components/ShowCardRow.qml
        qml/components/Sidebar.qml
        qml/components/SoftShadow.qml
        qml/components/StoryChoiceOverlay.qml
        qml/components/TransitionLoading.qml
        qml/screens/CloudScreen.qml
        qml/screens/DetailsScreen.qml
        qml/screens/HomeScreen.qml
        qml/screens/MoviesScreen.qml
        qml/screens/PlayerScreen.qml
        qml/screens/ProfilePickerScreen.qml
        qml/screens/SearchScreen.qml
        qml/screens/SettingsScreen.qml
        qml/screens/ShowDetailScreen.qml
        qml/screens/ShowsScreen.qml
        qml/screens/WelcomeScreen.qml

    RESOURCES
        resources/icons/play-mark.svg
        resources/interactive/bandersnatch.json
        qml/components/SoftShadowCache.js
        qml/components/SymbolPaths.js

    SOURCES
        src/app/AppPaths.hpp
        src/app/AppPaths.cpp
        src/app/ApplicationController.hpp
        src/app/ApplicationController.cpp

        src/catalog/CatalogDatabase.hpp
        src/catalog/CatalogDatabase.cpp
        src/catalog/CatalogStore.hpp
        src/catalog/CatalogStore.cpp
        src/catalog/CatalogStoreRemote.cpp
        src/catalog/CatalogWorker.hpp
        src/catalog/CatalogWorker.cpp
        src/catalog/LibraryRoot.hpp
        src/catalog/LibraryScanner.hpp
        src/catalog/LibraryScanner.cpp
        src/catalog/MediaItem.hpp
        src/catalog/MetadataStore.hpp
        src/catalog/MetadataStore.cpp
        src/catalog/RemoteTitle.hpp
        src/catalog/TitleMetadata.hpp

        src/metadata/ArtworkCache.hpp
        src/metadata/ArtworkCache.cpp
        src/metadata/HttpTransport.hpp
        src/metadata/MetadataClient.hpp
        src/metadata/MetadataClient.cpp
        src/metadata/MetadataEnrichment.hpp
        src/metadata/MetadataEnrichment.cpp
        src/metadata/MetadataSwitch.hpp
        src/metadata/MetadataSwitch.cpp
        src/metadata/QtHttpTransport.hpp
        src/metadata/QtHttpTransport.cpp
        src/metadata/TmdbApiKey.hpp
        src/metadata/TmdbApiKey.cpp
        src/metadata/TmdbParsing.hpp
        src/metadata/TmdbParsing.cpp

        src/models/BrowseSemantics.hpp
        src/models/BrowseSemantics.cpp
        src/models/HeroSpotlight.hpp
        src/models/HeroSpotlight.cpp
        src/models/HomeLibraryRows.hpp
        src/models/HomeLibraryRows.cpp
        src/models/HomeRowIds.hpp
        src/models/HomeTasteRows.hpp
        src/models/HomeTasteRows.cpp
        src/models/HomeRowsModel.hpp
        src/models/HomeRowsModel.cpp
        src/models/LibraryModel.hpp
        src/models/LibraryModel.cpp
        src/models/MovieRowsModel.hpp
        src/models/MovieRowsModel.cpp
        src/models/PlaySomething.hpp
        src/models/PlaySomething.cpp
        src/models/SeasonalRows.hpp
        src/models/SeasonalRows.cpp
        src/models/ShowsModel.hpp
        src/models/ShowsModel.cpp
        src/models/SimilarityIndex.hpp
        src/models/SimilarityIndex.cpp
        src/models/StableRandom.hpp
        src/models/StableRandom.cpp
        src/models/TasteModel.hpp
        src/models/TasteModel.cpp
        src/models/TitleMetadataView.hpp
        src/models/TitleMetadataView.cpp

        src/navigation/FocusNavigator.hpp
        src/navigation/FocusNavigator.cpp
        src/navigation/NavigationController.hpp
        src/navigation/NavigationController.cpp

        src/playback/AutoPlayPolicy.hpp
        src/playback/AutoPlayPolicy.cpp
        src/playback/MpvVideoItem.hpp
        src/playback/MpvVideoItem.cpp
        src/playback/NextEpisodeCard.hpp
        src/playback/NextEpisodeCard.cpp
        src/playback/PlaybackFullscreen.hpp
        src/playback/PlaybackFullscreen.cpp
        src/playback/PlayerController.hpp
        src/playback/PlayerController.cpp
        src/playback/SeekScrubber.hpp
        src/playback/SeekScrubber.cpp
        src/playback/StreamAccess.hpp
        src/playback/StreamAccess.cpp
        src/playback/SubtitleDiscovery.hpp
        src/playback/SubtitleDiscovery.cpp
        src/playback/TrackSelection.hpp
        src/playback/TrackSelection.cpp

        src/profiles/ContentPolicy.hpp
        src/profiles/ContentPolicy.cpp
        src/profiles/ProfileStore.hpp
        src/profiles/ProfileStore.cpp

        src/remote/ApiClient.hpp
        src/remote/ApiClient.cpp
        src/remote/CloudLibrary.hpp
        src/remote/CloudLibrary.cpp
        src/remote/MediaApi.hpp
        src/remote/MediaApi.cpp
        src/remote/RemoteServers.hpp
        src/remote/RemoteServers.cpp
        src/remote/RemoteSync.hpp
        src/remote/RemoteSync.cpp
        src/remote/ServerStore.hpp
        src/remote/ServerStore.cpp

        src/search/SearchSession.hpp
        src/search/SearchSession.cpp

        src/settings/SettingsSession.hpp
        src/settings/SettingsSession.cpp
        src/settings/SettingsStore.hpp
        src/settings/SettingsStore.cpp

        src/story/BranchingFilm.hpp
        src/story/BranchingFilm.cpp
        src/story/StoryEngine.hpp
        src/story/StoryEngine.cpp
        src/story/StorySession.hpp
        src/story/StorySession.cpp
        src/story/StoryStore.hpp
        src/story/StoryStore.cpp

        src/support/AppError.hpp
        src/support/FileIdentity.hpp
        src/support/FileIdentity.cpp
        src/support/Logging.hpp
        src/support/Logging.cpp

        src/ui/FocusRing.hpp
        src/ui/FocusRing.cpp
        src/ui/WindowLiveness.hpp
        src/ui/WindowLiveness.cpp
)

qt_add_shaders(marquee_core "marquee_shaders"
    PREFIX "/qt/qml/Marquee"
    FILES qml/shaders/wordmarkgradient.frag
)

target_include_directories(marquee_core PUBLIC src)

# The generated qmltyperegistrations unit includes QML_ELEMENT headers by
# basename, so their directories must be resolvable on this target.
target_include_directories(marquee_core PRIVATE
    src/navigation
    src/playback
    src/profiles
    src/remote
    src/search
    src/settings
    src/ui
)

target_compile_definitions(marquee_core PUBLIC
    MARQUEE_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(marquee_core PUBLIC
    Qt6::Concurrent
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::OpenGL
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Sql
    marquee::mpv
)

marquee_set_project_warnings(marquee_core)
marquee_enable_sanitizers(marquee_core)

qt_add_executable(marquee
    src/main.cpp
)

target_link_libraries(marquee PRIVATE
    marquee_core
    marquee_coreplugin
)

marquee_set_project_warnings(marquee)
marquee_enable_sanitizers(marquee)

# The desktop app is a windowed program on Windows and an application bundle
# on macOS; on Linux it stays the `marquee` binary its desktop entry names.
set_target_properties(marquee PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "Marquee"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.hermes-os.marquee"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_ICON_FILE "Marquee.icns"
)
if(APPLE OR WIN32)
    set_target_properties(marquee PROPERTIES OUTPUT_NAME "Marquee")
endif()
if(WIN32)
    target_sources(marquee PRIVATE packaging/windows/marquee.rc)
endif()

include(cmake/AppIcons.cmake)

include(cmake/Packaging.cmake)

include(cmake/MarqueeServer.cmake)

if(MARQUEE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
