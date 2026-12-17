# cmake/QmlDeployLinks.cmake against a made-up Homebrew Qt, run as `cmake -P`.
#
# Lays out a Qt QML directory the way Homebrew links one: real directories,
# each file a relative link into the read-only folder of the formula that owns
# it, reached through the `qt` formula's link to the whole share/qt. Copies
# modules into a bundle as qt_deploy_qml_imports() does, with file(INSTALL),
# checks the copies are the links that point nowhere (what macdeployqt could
# not open on the macOS runner), then that marquee_replace_copied_qml_links()
# leaves writable files holding the formula's bytes and keeps a link that
# leads to a file inside the bundle.
#
# Inputs: SOURCE_DIR (the repository), WORK (a scratch folder).

foreach(required SOURCE_DIR WORK)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "QmlDeployLinks.cmake needs -D${required}=...")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
set(cellar "${WORK}/Cellar/qtdeclarative/6.12.1/share/qt/qml")
set(linked "${WORK}/homebrew/share/qt/qml")
set(qml_source "${WORK}/opt/qt/share/qt/qml")
set(bundle "${WORK}/install/Marquee.app")

# Module path under qml/, then the plugin file in it.
set(modules
    "QtQuick|libqtquick2plugin.dylib"
    "QtQuick/Controls/Basic|libqtquickcontrols2basicstyleplugin.dylib"
    "Qt/labs/folderlistmodel|libqmlfolderlistmodelplugin.dylib")

foreach(module IN LISTS modules)
    string(REPLACE "|" ";" parts "${module}")
    list(GET parts 0 path)
    list(GET parts 1 plugin)
    file(MAKE_DIRECTORY "${cellar}/${path}" "${linked}/${path}")
    foreach(name qmldir "${plugin}")
        file(WRITE "${cellar}/${path}/${name}" "${path}/${name} from the formula\n")
        file(CHMOD "${cellar}/${path}/${name}" PERMISSIONS OWNER_READ GROUP_READ WORLD_READ)
        file(RELATIVE_PATH target "${linked}/${path}" "${cellar}/${path}/${name}")
        file(CREATE_LINK "${target}" "${linked}/${path}/${name}" SYMBOLIC)
    endforeach()
endforeach()
file(MAKE_DIRECTORY "${WORK}/opt/qt/share")
file(CREATE_LINK "${WORK}/homebrew/share/qt" "${WORK}/opt/qt/share/qt" SYMBOLIC)

# The app's own module, a plain file from the build tree.
file(WRITE "${WORK}/build/qml/Marquee/qmldir" "module Marquee\n")

# What qt_deploy_qml_imports() does for a bundle.
foreach(module IN LISTS modules)
    string(REPLACE "|" ";" parts "${module}")
    list(GET parts 0 path)
    list(GET parts 1 plugin)
    file(INSTALL "${qml_source}/${path}/qmldir"
        DESTINATION "${bundle}/Contents/Resources/qml/${path}")
    file(INSTALL "${qml_source}/${path}/${plugin}"
        DESTINATION "${bundle}/Contents/PlugIns" USE_SOURCE_PERMISSIONS)
    foreach(copy "${bundle}/Contents/Resources/qml/${path}/qmldir"
                 "${bundle}/Contents/PlugIns/${plugin}")
        if(NOT IS_SYMLINK "${copy}" OR EXISTS "${copy}")
            message(FATAL_ERROR "the made-up Qt did not reproduce a dangling copy: ${copy}")
        endif()
    endforeach()
endforeach()
file(INSTALL "${WORK}/build/qml/Marquee/qmldir"
    DESTINATION "${bundle}/Contents/Resources/qml/Marquee")
# Qt 6.8 also links each plugin beside its qmldir to the copy in PlugIns: a
# link inside the bundle, which must stay one.
set(beside "${bundle}/Contents/Resources/qml/QtQuick/libqtquick2plugin.dylib")
file(CREATE_LINK "../../../PlugIns/libqtquick2plugin.dylib" "${beside}" SYMBOLIC)
# A link that resolves, but to a file outside the bundle, is no better.
set(outward "${bundle}/Contents/Resources/qml/QtQuick/Controls/Basic/qmldir")
file(REMOVE "${outward}")
file(CREATE_LINK "${cellar}/QtQuick/Controls/Basic/qmldir" "${outward}" SYMBOLIC)

include("${SOURCE_DIR}/cmake/QmlDeployLinks.cmake")
marquee_replace_copied_qml_links("${bundle}" "${qml_source}")

set(failures "")
foreach(module IN LISTS modules)
    string(REPLACE "|" ";" parts "${module}")
    list(GET parts 0 path)
    list(GET parts 1 plugin)
    foreach(pair "${bundle}/Contents/Resources/qml/${path}/qmldir|${cellar}/${path}/qmldir"
                 "${bundle}/Contents/PlugIns/${plugin}|${cellar}/${path}/${plugin}")
        string(REPLACE "|" ";" ends "${pair}")
        list(GET ends 0 copy)
        list(GET ends 1 original)
        if(IS_SYMLINK "${copy}" OR NOT EXISTS "${copy}")
            list(APPEND failures "${copy} is still a link")
            continue()
        endif()
        file(READ "${copy}" copied)
        file(READ "${original}" expected)
        if(NOT copied STREQUAL expected)
            list(APPEND failures "${copy} holds '${copied}'")
        endif()
        # macdeployqt rewrites the plugins in place.
        file(APPEND "${copy}" "")
    endforeach()
endforeach()
if(NOT IS_SYMLINK "${beside}" OR NOT EXISTS "${beside}")
    list(APPEND failures "${beside} is no longer a link to the plugin in PlugIns")
endif()
file(READ "${bundle}/Contents/Resources/qml/Marquee/qmldir" own)
if(NOT own STREQUAL "module Marquee\n")
    list(APPEND failures "the app's own qmldir changed: '${own}'")
endif()

if(failures)
    list(JOIN failures "\n  " report)
    message(FATAL_ERROR "marquee_replace_copied_qml_links:\n  ${report}")
endif()
message(STATUS "every copied link is now the file it named")
