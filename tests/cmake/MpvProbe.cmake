# cmake/Mpv.cmake against made-up libmpv installs, run as `cmake -P`.
#
# Each case writes an mpv.pc and a dummy libmpv under WORK, configures
# tests/cmake/mpv with pkg-config reading only that folder and CMake's own
# system paths off, and checks what `marquee::mpv` ended up linking. The case
# it exists for is Homebrew's: an mpv.pc whose Requires.private names a
# package pkg-config cannot see, so every flag query fails.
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

# Configures the probe against install `name`; sets <name>_RESULT, _OUTPUT
# and _LIBRARIES in the caller.
function(configure_probe name)
    set(build "${WORK}/${name}-build")
    set(report "${WORK}/${name}-report.txt")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env
            "PKG_CONFIG_LIBDIR=${WORK}/${name}/lib/pkgconfig"
            "PKG_CONFIG_PATH="
            --unset=MPV_ROOT
            "${CMAKE_COMMAND}" -S "${SOURCE_DIR}/tests/cmake/mpv" -B "${build}"
            -G "${GENERATOR}" "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}"
            "-DMARQUEE_SOURCE_DIR=${SOURCE_DIR}"
            "-DMPV_REPORT=${report}"
            "-DPKG_CONFIG_EXECUTABLE=${PKG_CONFIG_EXECUTABLE}"
            -DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF
            -DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF
            -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF
            -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE output)
    set(libraries "")
    if(result EQUAL 0 AND EXISTS "${report}")
        file(READ "${report}" libraries)
    endif()
    set(${name}_RESULT "${result}" PARENT_SCOPE)
    set(${name}_OUTPUT "${output}" PARENT_SCOPE)
    set(${name}_LIBRARIES "${libraries}" PARENT_SCOPE)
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
configure_probe(whole)
expect("a whole install configures" whole_RESULT EQUAL 0)
string(FIND "${whole_LIBRARIES}" "${WORK}/whole/lib/libmpv.a" at)
expect("a whole install links its libmpv (links: ${whole_LIBRARIES})" NOT at EQUAL -1)

# Homebrew's case: a private requirement pkg-config cannot find. The library
# is still linked, found where mpv.pc says it lives, and the configure says why.
write_install(brew "libarchive-not-on-the-path >= 3.4.0" TRUE)
configure_probe(brew)
expect("an mpv.pc with a missing private requirement configures" brew_RESULT EQUAL 0)
string(FIND "${brew_LIBRARIES}" "${WORK}/brew/lib/libmpv.a" at)
expect("it links libmpv from mpv.pc's prefix (links: ${brew_LIBRARIES})" NOT at EQUAL -1)
string(FIND "${brew_OUTPUT}" "libarchive-not-on-the-path" at)
expect("the configure names the package pkg-config could not find" NOT at EQUAL -1)

# The same with no library anywhere: the configure stops instead of making an
# empty `marquee::mpv` that fails only at link time.
write_install(empty "libarchive-not-on-the-path >= 3.4.0" FALSE)
configure_probe(empty)
expect("no libmpv to link stops the configure (links: ${empty_LIBRARIES})" NOT empty_RESULT EQUAL 0)
string(FIND "${empty_OUTPUT}" "libmpv was not found" at)
expect("and says libmpv was not found" NOT at EQUAL -1)

if(failures GREATER 0)
    message(STATUS "whole install:\n${whole_OUTPUT}")
    message(STATUS "missing private requirement:\n${brew_OUTPUT}")
    message(STATUS "missing private requirement, no library:\n${empty_OUTPUT}")
    message(FATAL_ERROR "${failures} Mpv.cmake check(s) failed")
endif()
