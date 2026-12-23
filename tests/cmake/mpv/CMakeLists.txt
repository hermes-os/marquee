# A project that only includes cmake/Mpv.cmake, for tests/cmake/MpvProbe.cmake.
# It writes what `marquee::mpv` links and the folders it puts on the include
# path to MPV_REPORT, as a `links=` line and an `includes=` line.
cmake_minimum_required(VERSION 3.24)
project(MpvProbe LANGUAGES NONE)

# No compiler is needed to resolve the target, and the probe's dummy library
# is a static archive on every system.
set(CMAKE_FIND_LIBRARY_PREFIXES lib "")
set(CMAKE_FIND_LIBRARY_SUFFIXES .a)

include("${MARQUEE_SOURCE_DIR}/cmake/Mpv.cmake")

get_target_property(direct marquee_mpv INTERFACE_LINK_LIBRARIES)
set(libraries "")
set(includes "")
get_target_property(own marquee_mpv INTERFACE_INCLUDE_DIRECTORIES)
if(own)
    list(APPEND includes ${own})
endif()
foreach(library IN LISTS direct)
    if(TARGET "${library}")
        get_target_property(inner "${library}" INTERFACE_LINK_LIBRARIES)
        if(inner)
            list(APPEND libraries ${inner})
        endif()
        get_target_property(inner "${library}" INTERFACE_INCLUDE_DIRECTORIES)
        if(inner)
            list(APPEND includes ${inner})
        endif()
    else()
        list(APPEND libraries "${library}")
    endif()
endforeach()
file(WRITE "${MPV_REPORT}" "links=${libraries}\nincludes=${includes}\n")
