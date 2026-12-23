# libmpv as the target `marquee::mpv`, on every desktop system.
#
# pkg-config finds it on Linux, on macOS (Homebrew's `mpv`) and in MSYS2
# (`mingw-w64-ucrt-x86_64-mpv`). Without pkg-config, or for a hand-unpacked
# libmpv development archive on Windows, set MPV_ROOT to the folder that
# holds `include/mpv/client.h` and the import library.
#
# pkg-config can know mpv and still be unable to give all of it: when mpv.pc
# names a private requirement pkg-config cannot see (Homebrew's names keg-only
# formulas such as libarchive), every pkg-config fails `--cflags` and every
# `--static` query. pkg-config 0.29 and pkgconf before 2.4 still answer
# `--libs`, and pkgconf 2.1 to 2.3 also pass `--exists`. CMake 4.4 and earlier
# check a module with `--exists`, CMake 4.5 with `--modversion`, so
# FindPkgConfig can find mpv with libmpv and no include folder, or with no
# library at all. The answer is used only when it names libmpv and its static
# libraries came: `--static` needs every private requirement, and an empty
# include folder tells nothing, since under CMake before 3.28 pkg-config
# leaves out the system's own.
# Otherwise this says why, drops the answer so that the next configure asks
# again (FindPkgConfig keeps a module it found), and looks for the library and
# header directly, first where pkg-config says mpv lives.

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
if(TARGET PkgConfig::MPV AND MPV_STATIC_LIBRARIES AND "${MPV_LINK_LIBRARIES}" MATCHES "mpv")
    set(MARQUEE_MPV_FROM_PKG_CONFIG TRUE)
elseif(PkgConfig_FOUND AND MPV_PREFIX)
    execute_process(
        COMMAND "${PKG_CONFIG_EXECUTABLE}" --print-errors --cflags --static --libs mpv
        OUTPUT_VARIABLE _marquee_mpv_libs
        ERROR_VARIABLE _marquee_mpv_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE)
    message(WARNING
        "pkg-config knows mpv at ${MPV_PREFIX} but cannot read all of mpv.pc "
        "(`pkg-config --cflags --static --libs mpv`: \"${_marquee_mpv_libs}\" ${_marquee_mpv_error}). "
        "Add the folders of the packages it names to PKG_CONFIG_PATH. Until then "
        "libmpv is looked for directly.")
endif()
if(NOT MARQUEE_MPV_FROM_PKG_CONFIG AND MPV_FOUND)
    unset(MPV_FOUND CACHE)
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
