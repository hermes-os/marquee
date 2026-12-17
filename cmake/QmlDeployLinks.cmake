# Run at install time by the macOS deploy script (cmake/Packaging.cmake),
# between Qt's QML import deployment and macdeployqt.
#
# qt_deploy_qml_imports() copies each QML module's qmldir into
# Marquee.app/Contents/Resources/qml/<module> and its plugin into
# Marquee.app/Contents/PlugIns with file(INSTALL), which copies a symlink as a
# symlink. Homebrew's Qt keeps every file under share/qt/qml as a relative link
# into the formula that owns it (QtQuick/qmldir ->
# ../../../../Cellar/qtdeclarative/<version>/share/qt/qml/QtQuick/qmldir), so
# every copy pointed nowhere inside the bundle: macdeployqt could not open the
# plugins and the packed app had none of Qt's QML modules. A Qt made of plain
# files, as the Qt installer's is, leaves no such link and nothing to do here.

# Replaces every link in `bundle`'s PlugIns and Resources/qml that does not
# lead to a file inside the bundle with the file it stands for. `qml_source` is
# the Qt QML directory the modules were copied from: a module's files are found
# there at the path the module has under Resources/qml. Links Qt makes inside
# the bundle (some Qt versions link a plugin next to its qmldir to the one in
# PlugIns) stay links.
function(marquee_replace_copied_qml_links bundle qml_source)
    file(REAL_PATH "${bundle}" bundle_real)
    set(qml_copy "${bundle}/Contents/Resources/qml")
    file(GLOB_RECURSE copied LIST_DIRECTORIES false "${qml_copy}/*")
    set(module_dirs "")
    foreach(path IN LISTS copied)
        file(RELATIVE_PATH relative "${qml_copy}" "${path}")
        get_filename_component(relative_dir "${relative}" DIRECTORY)
        list(APPEND module_dirs "${qml_source}/${relative_dir}")
    endforeach()
    list(REMOVE_DUPLICATES module_dirs)

    # The plugins first, which a link beside a qmldir may lead to. They lie
    # side by side in PlugIns; each came from its module's directory.
    file(GLOB plugins LIST_DIRECTORIES false "${bundle}/Contents/PlugIns/*")
    foreach(path IN LISTS plugins)
        _marquee_leads_inside("${path}" "${bundle_real}" inside)
        if(inside)
            continue()
        endif()
        get_filename_component(name "${path}" NAME)
        set(source "")
        foreach(dir IN LISTS module_dirs)
            if(EXISTS "${dir}/${name}")
                set(source "${dir}/${name}")
                break()
            endif()
        endforeach()
        if(source STREQUAL "")
            file(READ_SYMLINK "${path}" target)
            message(FATAL_ERROR
                "${path} is a link to ${target}, and no QML module directory under "
                "${qml_source} holds ${name}")
        endif()
        _marquee_replace_link("${path}" "${source}")
    endforeach()

    foreach(path IN LISTS copied)
        _marquee_leads_inside("${path}" "${bundle_real}" inside)
        if(NOT inside)
            file(RELATIVE_PATH relative "${qml_copy}" "${path}")
            _marquee_replace_link("${path}" "${qml_source}/${relative}")
        endif()
    endforeach()
endfunction()

# Sets `out` to whether `path` is a plain file, or a link that leads to one
# inside the bundle whose real path is `bundle_real`.
function(_marquee_leads_inside path bundle_real out)
    set(inside TRUE)
    if(IS_SYMLINK "${path}")
        if(EXISTS "${path}")
            file(REAL_PATH "${path}" real)
            string(FIND "${real}" "${bundle_real}/" at)
            if(NOT at EQUAL 0)
                set(inside FALSE)
            endif()
        else()
            set(inside FALSE)
        endif()
    endif()
    set(${out} ${inside} PARENT_SCOPE)
endfunction()

# Puts a writable copy of the file a link stands for where the link is: the
# file it leads to if it leads to one, else `source`.
function(_marquee_replace_link link source)
    if(EXISTS "${link}")
        file(REAL_PATH "${link}" real)
    else()
        file(REAL_PATH "${source}" real)
    endif()
    if(NOT EXISTS "${real}" OR IS_DIRECTORY "${real}")
        file(READ_SYMLINK "${link}" target)
        message(FATAL_ERROR "${link} is a link to ${target}, and ${source} is not a file")
    endif()
    file(REMOVE "${link}")
    file(COPY_FILE "${real}" "${link}")
    # Homebrew's files are read-only, and macdeployqt rewrites the plugins'
    # library references in place.
    if(link MATCHES "\\.(dylib|so)$")
        set(mode OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
    else()
        set(mode OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ)
    endif()
    file(CHMOD "${link}" PERMISSIONS ${mode})
endfunction()
