# libmpv as the target `marquee::mpv`, on every desktop system.
#
# pkg-config finds it on Linux, on macOS (Homebrew's `mpv`) and in MSYS2
# (`mingw-w64-ucrt-x86_64-mpv`). Without pkg-config, or for a hand-unpacked
# libmpv development archive on Windows, set MPV_ROOT to the folder that
# holds `include/mpv/client.h` and the import library.
#
# pkg-config can know mpv and still be unable to give its flags: Homebrew's
# mpv.pc requires keg-only formulas such as libarchive, which are not on the
# default search path, and every `--libs` or `--cflags` query then fails. The
# module can still come back with no link libraries at all, and the build
# would then fail only at link time with libmpv's symbols missing. So the
# answer is used only when it names libmpv; otherwise this says why and looks
# for the library and header directly, first where pkg-config says mpv lives.

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(MPV QUIET IMPORTED_TARGET mpv)
    if(NOT MPV_FOUND)
        # Still read where an unusable mpv.pc points, for the search below.
        pkg_get_variable(MPV_PREFIX mpv prefix)
        pkg_get_variable(MPV_LIBDIR mpv libdir)
        pkg_get_variable(MPV_INCLUDEDIR mpv includedir)
    endif()
endif()

add_library(marquee_mpv INTERFACE)
add_library(marquee::mpv ALIAS marquee_mpv)

set(MARQUEE_MPV_FROM_PKG_CONFIG FALSE)
if(TARGET PkgConfig::MPV AND "${MPV_LINK_LIBRARIES}" MATCHES "mpv")
    set(MARQUEE_MPV_FROM_PKG_CONFIG TRUE)
elseif(PkgConfig_FOUND AND MPV_PREFIX)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --print-errors --cflags --libs mpv
        OUTPUT_VARIABLE _marquee_mpv_libs
        ERROR_VARIABLE _marquee_mpv_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    message(WARNING
        "pkg-config knows mpv at ${MPV_PREFIX} but gives no library to link "
        "(`pkg-config --cflags --libs mpv`: \"${_marquee_mpv_libs}\" ${_marquee_mpv_error}). "
        "Add the folders of the packages it names to PKG_CONFIG_PATH. Until then "
        "libmpv is looked for directly.")
endif()

if(MARQUEE_MPV_FROM_PKG_CONFIG)
    target_link_libraries(marquee_mpv INTERFACE PkgConfig::MPV)
    # Where the runtime libraries live, for packaging on Windows.
    set(MARQUEE_MPV_PREFIX "${MPV_PREFIX}")
    message(STATUS "libmpv ${MPV_VERSION} through pkg-config")
else()
    find_path(MPV_INCLUDE_DIR mpv/client.h
        HINTS ${MPV_ROOT} ENV MPV_ROOT ${MPV_INCLUDEDIR} ${MPV_PREFIX}
        PATH_SUFFIXES include)
    find_library(MPV_LIBRARY
        NAMES mpv libmpv mpv-2 libmpv-2 libmpv.dll
        HINTS ${MPV_ROOT} ENV MPV_ROOT ${MPV_LIBDIR} ${MPV_PREFIX}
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
