# cmake/Mpv.cmake against made-up libmpv installs, run as `cmake -P`.
#
# Each case writes an mpv.pc and a dummy libmpv under WORK, configures
# tests/cmake/mpv with pkg-config reading only that folder and CMake's own
# system paths off, and checks what `marquee::mpv` ended up linking and
# including and whether pkg-config's answer was taken. The case it exists for
# is an mpv.pc whose Requires.private names a package pkg-config cannot see,
# as Homebrew's names keg-only formulas: every `--cflags` and `--static` query
# then fails, and what else answers depends on the pkg-config and the CMake.
#
# Inputs: SOURCE_DIR (the repository), WORK (a scratch folder), GENERATOR and
# MAKE_PROGRAM (the outer build's, since the probe's own search is cut off
# from the system paths that would find a build tool).

foreach(required SOURCE_DIR WORK GENERATOR MAKE_PROGRAM)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "MpvProbe.cmake needs -D${required}=...")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
find_program(PKG_CONFIG_EXECUTABLE NAMES pkgconf pkg-config REQUIRED)

function(write_install name requires with_library)
    set(prefix "${WORK}/${name}")
    file(MAKE_DIRECTORY "${prefix}/lib/pkgconfig" "${prefix}/include/mpv")
    file(WRITE "${prefix}/include/mpv/client.h" "/* probe */\n")
    if(with_library)
        file(WRITE "${prefix}/lib/libmpv.a" "")
    endif()
    file(WRITE "${prefix}/lib/pkgconfig/mpv.pc"
        "prefix=${prefix}\n"
        "libdir=\${prefix}/lib\n"
        "includedir=\${prefix}/include\n"
        "\n"
        "Name: mpv\n"
        "Description: probe\n"
        "Version: 2.6.0\n"
        "Requires.private: ${requires}\n"
        "Libs: -L\${libdir} -lmpv\n"
        "Cflags: -I\${includedir}\n")
endfunction()

# Configures the probe against install `install`, in that install's build
# folder; sets <label>_RESULT, _OUTPUT, _LIBRARIES and _INCLUDES in the caller.
function(configure_probe label install)
    set(build "${WORK}/${install}-build")
    set(report "${WORK}/${label}-report.txt")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "PKG_CONFIG_LIBDIR=${WORK}/${install}/lib/pkgconfig"
            "PKG_CONFIG_PATH="
            --unset=MPV_ROOT
            "${CMAKE_COMMAND}" -S "${SOURCE_DIR}/tests/cmake/mpv" -B "${build}"
            -G "${GENERATOR}" "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
            "-DMARQUEE_SOURCE_DIR=${SOURCE_DIR}"
            "-DMPV_REPORT=${report}"
            "-DPKG_CONFIG_EXECUTABLE=${PKG_CONFIG_EXECUTABLE}"
            -DPKG_CONFIG_USE_CMAKE_PREFIX_PATH=OFF
            -DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF
            -DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF
            -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF
            -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output)
    set(libraries "")
    set(includes "")
    if(result EQUAL 0 AND EXISTS "${report}")
        file(READ "${report}" written)
        if(written MATCHES "links=([^\n]*)")
            set(libraries "${CMAKE_MATCH_1}")
        endif()
        if(written MATCHES "includes=([^\n]*)")
            set(includes "${CMAKE_MATCH_1}")
        endif()
    endif()
    set(${label}_RESULT "${result}" PARENT_SCOPE)
    set(${label}_OUTPUT "${output}" PARENT_SCOPE)
    set(${label}_LIBRARIES "${libraries}" PARENT_SCOPE)
    set(${label}_INCLUDES "${includes}" PARENT_SCOPE)
endfunction()

# Sets `out` in the caller to Mpv.cmake's warning that pkg-config cannot read
# all of mpv.pc, and what follows it in `output`; empty when there is none.
# pkg-config's own errors from FindPkgConfig's queries are not it.
function(mpv_warning out output)
    string(FIND "${output}" "pkg-config knows mpv" at)
    set(warning "")
    if(NOT at EQUAL -1)
        string(SUBSTRING "${output}" ${at} -1 warning)
    endif()
    set(${out} "${warning}" PARENT_SCOPE)
endfunction()

set(failures 0)
# expect(<message> <condition>...)
macro(expect message)
    if(${ARGN})
        message(STATUS "ok: ${message}")
    else()
        message(SEND_ERROR "FAIL: ${message}")
        math(EXPR failures "${failures} + 1")
    endif()
endmacro()

# A whole install: pkg-config's answer is used, and it names the library.
write_install(whole "" TRUE)
configure_probe(whole whole)
expect("a whole install configures" whole_RESULT EQUAL 0)
string(FIND "${whole_OUTPUT}" "through pkg-config" at)
expect("it takes pkg-config's answer" NOT at EQUAL -1)
string(FIND "${whole_LIBRARIES}" "${WORK}/whole/lib/libmpv.a" at)
expect("a whole install links its libmpv (links: ${whole_LIBRARIES})" NOT at EQUAL -1)
string(FIND "${whole_INCLUDES}" "${WORK}/whole/include" at)
expect("and has its include folder (includes: ${whole_INCLUDES})" NOT at EQUAL -1)

# Homebrew's case: a private requirement pkg-config cannot find. The library
# is still linked, found where mpv.pc says it lives, and the configure says why.
write_install(brew "libarchive-not-on-the-path >= 3.4.0" TRUE)
configure_probe(brew brew)
expect("an mpv.pc with a missing private requirement configures" brew_RESULT EQUAL 0)
string(FIND "${brew_LIBRARIES}" "${WORK}/brew/lib/libmpv.a" at)
expect("it links libmpv from mpv.pc's prefix (links: ${brew_LIBRARIES})" NOT at EQUAL -1)
string(FIND "${brew_INCLUDES}" "${WORK}/brew/include" at)
expect("and has the include folder there (includes: ${brew_INCLUDES})" NOT at EQUAL -1)
mpv_warning(warning "${brew_OUTPUT}")
string(FIND "${warning}" "libarchive-not-on-the-path" at)
expect("the warning names the package pkg-config could not find" NOT at EQUAL -1)

# The same with no library anywhere: the configure stops instead of making an
# empty `marquee::mpv` that fails only at link time.
write_install(empty "libarchive-not-on-the-path >= 3.4.0" FALSE)
configure_probe(empty empty)
expect("no libmpv to link stops the configure (links: ${empty_LIBRARIES})" NOT empty_RESULT EQUAL 0)
string(FIND "${empty_OUTPUT}" "libmpv was not found" at)
expect("and says libmpv was not found" NOT at EQUAL -1)

# The missing package installed after a configure: the next configure of the
# same build asks pkg-config again and takes its answer, as the warning says.
write_install(later "laterdep" TRUE)
configure_probe(later later)
mpv_warning(warning "${later_OUTPUT}")
string(LENGTH "${warning}" warned)
expect("before the package is there, the configure warns" warned GREATER 0)
file(WRITE "${WORK}/later/lib/pkgconfig/laterdep.pc"
    "Name: laterdep\n"
    "Description: probe\n"
    "Version: 1.0\n"
    "Libs: -llaterdep\n")
configure_probe(again later)
expect("once it is there, the same build configures again" again_RESULT EQUAL 0)
mpv_warning(warning "${again_OUTPUT}")
string(LENGTH "${warning}" warned)
string(FIND "${again_OUTPUT}" "through pkg-config" at)
expect("and takes pkg-config's answer, with no warning" NOT at EQUAL -1 AND warned EQUAL 0)
string(FIND "${again_INCLUDES}" "${WORK}/later/include" at)
expect("and has the include folder (includes: ${again_INCLUDES})" NOT at EQUAL -1)

if(failures GREATER 0)
    message(STATUS "whole install:\n${whole_OUTPUT}")
    message(STATUS "missing private requirement:\n${brew_OUTPUT}")
    message(STATUS "missing private requirement, no library:\n${empty_OUTPUT}")
    message(STATUS "missing private requirement, before it is installed:\n${later_OUTPUT}")
    message(STATUS "configured again once the requirement is there:\n${again_OUTPUT}")
    message(FATAL_ERROR "${failures} Mpv.cmake check(s) failed")
endif()
