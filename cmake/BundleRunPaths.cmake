# Run at install time by the macOS deploy script (cmake/Packaging.cmake), after
# macdeployqt has copied Qt, libmpv and their libraries into Marquee.app and
# signed it.
#
# macdeployqt rewrites where each copied library is loaded from, but leaves
# the run paths (LC_RPATH) the libraries were built with. Homebrew's carry
# paths that lead out of the bundle: a Qt plugin's @loader_path/../../../../lib
# (its formula's lib folder, beside the app in the bundle), libjpeg's and
# libdbus's /opt/homebrew/Cellar/<formula>/<version>/lib, libmpv's Xcode
# toolchain Swift folder (read from Homebrew's Qt 6.12.1, jpeg-turbo, dbus and
# mpv bottles, deployed by Qt 6.12.1's macdeployqt). dyld searches a run path
# for every @rpath library of the image and of the images it loads, so on a
# Mac that has something there (the runner, a Mac with Homebrew or Xcode) the
# app could load it instead of the bundle's copy. Nothing in the bundle is
# found through them: they are removed, and each changed file is signed again
# ad hoc as macdeployqt signed it, with the app's own executable last so the
# bundle's seal covers the new signatures.
#
# The tools are otool, install_name_tool and codesign unless MARQUEE_OTOOL,
# MARQUEE_INSTALL_NAME_TOOL or MARQUEE_CODESIGN name others (the test does).

# Removes from every Mach-O file in `bundle` each run path that leads out of
# it, and signs the changed files again.
function(marquee_remove_outside_rpaths bundle)
    foreach(tool OTOOL INSTALL_NAME_TOOL CODESIGN)
        if(NOT MARQUEE_${tool})
            string(TOLOWER "${tool}" name)
            set(MARQUEE_${tool} "${name}")
        endif()
    endforeach()
    file(REAL_PATH "${bundle}" bundle)
    get_filename_component(app_name "${bundle}" NAME_WE)
    set(executable "${bundle}/Contents/MacOS/${app_name}")

    file(GLOB_RECURSE files LIST_DIRECTORIES false "${bundle}/*")
    list(SORT files)
    set(changed "")
    set(any_removed FALSE)
    foreach(file IN LISTS files)
        if(IS_SYMLINK "${file}")
            continue()
        endif()
        file(READ "${file}" magic LIMIT 4 HEX)
        if(NOT magic MATCHES "^(cffaedfe|cefaedfe|feedfacf|feedface|cafebabe|bebafeca)$")
            continue()
        endif()
        _marquee_run_paths("${file}" run_paths)
        get_filename_component(loader_dir "${file}" DIRECTORY)
        set(removed FALSE)
        foreach(run_path IN LISTS run_paths)
            _marquee_run_path_leads_out("${run_path}" "${loader_dir}" "${bundle}" leads_out)
            if(leads_out)
                message(STATUS "Removing the run path ${run_path} from ${file}")
                execute_process(
                    COMMAND "${MARQUEE_INSTALL_NAME_TOOL}" -delete_rpath "${run_path}" "${file}"
                    RESULT_VARIABLE result)
                if(result)
                    message(FATAL_ERROR "install_name_tool could not remove ${run_path} from ${file}")
                endif()
                set(removed TRUE)
                set(any_removed TRUE)
            endif()
        endforeach()
        if(removed AND NOT file STREQUAL executable)
            list(APPEND changed "${file}")
        endif()
    endforeach()

    if(NOT any_removed)
        return()
    endif()
    # As macdeployqt signs (codesignFile in its shared.cpp): ad hoc, keeping
    # what the old signature said the code is, the app's executable last.
    foreach(file IN LISTS changed ITEMS "${executable}")
        execute_process(
            COMMAND "${MARQUEE_CODESIGN}" --preserve-metadata=identifier,entitlements
                --force -s - "${file}"
            RESULT_VARIABLE result)
        if(result)
            message(FATAL_ERROR "codesign could not sign ${file} again")
        endif()
    endforeach()
endfunction()

# Sets `out` to the run paths (LC_RPATH) of the Mach-O `file`, once each in
# the order otool lists them; a universal file lists each architecture's.
function(_marquee_run_paths file out)
    execute_process(
        COMMAND "${MARQUEE_OTOOL}" -l "${file}"
        OUTPUT_VARIABLE listing
        RESULT_VARIABLE result)
    if(result)
        message(FATAL_ERROR "otool could not read ${file}")
    endif()
    string(REPLACE ";" "\\;" listing "${listing}")
    string(REPLACE "\n" ";" lines "${listing}")
    set(paths "")
    set(in_rpath FALSE)
    foreach(line IN LISTS lines)
        if(line MATCHES "^ *cmd ([A-Z_0-9]+)$")
            set(in_rpath FALSE)
            if(CMAKE_MATCH_1 STREQUAL "LC_RPATH")
                set(in_rpath TRUE)
            endif()
        elseif(in_rpath AND line MATCHES "^ *path (.*) \\(offset [0-9]+\\)$")
            list(APPEND paths "${CMAKE_MATCH_1}")
            set(in_rpath FALSE)
        endif()
    endforeach()
    list(REMOVE_DUPLICATES paths)
    set(${out} "${paths}" PARENT_SCOPE)
endfunction()

# Sets `out` to whether `run_path`, of a file in `loader_dir`, leads out of
# `bundle`: an absolute path outside the system's /usr and /System, as
# scripts/lib/macos-system-paths.sh has them (a bundle cannot know where it
# will be), an @loader_path or @executable_path path that climbs out of it,
# or anything else, which dyld cannot expand into the bundle
# (scripts/check-app-bundle.sh fails on the same run paths).
function(_marquee_run_path_leads_out run_path loader_dir bundle out)
    get_filename_component(app_name "${bundle}" NAME_WE)
    if(run_path MATCHES "^@loader_path(/.*)?$")
        set(path "${loader_dir}${CMAKE_MATCH_1}")
    elseif(run_path MATCHES "^@executable_path(/.*)?$")
        set(path "${bundle}/Contents/MacOS${CMAKE_MATCH_1}")
    elseif(run_path MATCHES "^/")
        set(path "${run_path}")
        cmake_path(NORMAL_PATH path)
        if(path MATCHES "^/(usr/local|System/Volumes/Data)(/|$)")
            set(${out} TRUE PARENT_SCOPE)
        elseif(path MATCHES "^/(usr|System|bin|sbin)/")
            set(${out} FALSE PARENT_SCOPE)
        else()
            set(${out} TRUE PARENT_SCOPE)
        endif()
        return()
    else()
        # A relative path is relative to the working directory, wherever that
        # is; @rpath is nothing dyld can expand in a run path.
        set(${out} TRUE PARENT_SCOPE)
        return()
    endif()
    cmake_path(NORMAL_PATH path)
    cmake_path(IS_PREFIX bundle "${path}" NORMALIZE inside)
    if(inside)
        set(${out} FALSE PARENT_SCOPE)
    else()
        set(${out} TRUE PARENT_SCOPE)
    endif()
endfunction()
