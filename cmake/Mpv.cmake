# libmpv as the target `marquee::mpv`, on every desktop system.
#
# pkg-config finds it on Linux, on macOS (Homebrew's `mpv`) and in MSYS2
# (`mingw-w64-ucrt-x86_64-mpv`). Without pkg-config, or for a hand-unpacked
# libmpv development archive on Windows, set MPV_ROOT to the folder that
# holds `include/mpv/client.h` and the import library.

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(MPV QUIET IMPORTED_TARGET mpv)
endif()

add_library(marquee_mpv INTERFACE)
add_library(marquee::mpv ALIAS marquee_mpv)

if(TARGET PkgConfig::MPV)
    target_link_libraries(marquee_mpv INTERFACE PkgConfig::MPV)
    # Where the runtime libraries live, for packaging on Windows.
    pkg_get_variable(MARQUEE_MPV_PREFIX mpv prefix)
    message(STATUS "libmpv ${MPV_VERSION} through pkg-config")
else()
    find_path(MPV_INCLUDE_DIR mpv/client.h
        HINTS ${MPV_ROOT} ENV MPV_ROOT
        PATH_SUFFIXES include)
    find_library(MPV_LIBRARY
        NAMES mpv libmpv mpv-2 libmpv-2 libmpv.dll
        HINTS ${MPV_ROOT} ENV MPV_ROOT
        PATH_SUFFIXES lib lib64)
    if(NOT MPV_INCLUDE_DIR OR NOT MPV_LIBRARY)
        message(FATAL_ERROR
            "libmpv was not found. Install your system's mpv development package "
            "(Arch: mpv; Debian/Ubuntu: libmpv-dev; Fedora: mpv-devel; macOS: brew install mpv; "
            "MSYS2: mingw-w64-ucrt-x86_64-mpv), or set MPV_ROOT to an unpacked libmpv.")
    endif()
    target_include_directories(marquee_mpv INTERFACE ${MPV_INCLUDE_DIR})
    target_link_libraries(marquee_mpv INTERFACE ${MPV_LIBRARY})
    get_filename_component(MARQUEE_MPV_PREFIX "${MPV_INCLUDE_DIR}" DIRECTORY)
    message(STATUS "libmpv at ${MPV_LIBRARY}")
endif()
