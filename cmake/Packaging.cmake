# Installing and packaging the desktop app on each system.
#
#   Linux    `cmake --install` lays out bin/, the desktop entry, the icon and
#            the AppStream file; `cpack -G TGZ` or `DEB` packs that. Qt and
#            libmpv come from the distribution (packaging/arch/PKGBUILD for
#            Arch and Omarchy).
#   macOS    Marquee.app, with Qt deployed into it by macdeployqt (which also
#            copies libmpv and its dependencies); `cpack -G DragNDrop` makes
#            the .dmg.
#   Windows  Marquee.exe with windeployqt's Qt files and every DLL libmpv
#            needs beside it; `cpack -G NSIS` makes the installer, `ZIP` a
#            portable folder.
#
# Packages are built and checked in CI; publishing them is a release
# decision (docs/operations/source-publication.md).

option(MARQUEE_DEPLOY_QT "Copy Qt and libmpv into the installed app (macOS, Windows)" ${CMAKE_HOST_WIN32})
if(APPLE)
    set(MARQUEE_DEPLOY_QT ON CACHE BOOL "" FORCE)
endif()

if(APPLE)
    # The bundle icon, made from the app icon when the tools are there.
    find_program(MARQUEE_SIPS sips)
    find_program(MARQUEE_ICONUTIL iconutil)
    if(MARQUEE_SIPS AND MARQUEE_ICONUTIL)
        set(iconset "${CMAKE_CURRENT_BINARY_DIR}/Marquee.iconset")
        set(icns "${CMAKE_CURRENT_BINARY_DIR}/Marquee.icns")
        set(icon_commands)
        foreach(size 16 32 128 256 512)
            math(EXPR double "${size} * 2")
            list(APPEND icon_commands
                COMMAND ${MARQUEE_SIPS} -z ${size} ${size} "${CMAKE_CURRENT_SOURCE_DIR}/Marquee-app-icon.png"
                    --out "${iconset}/icon_${size}x${size}.png"
                COMMAND ${MARQUEE_SIPS} -z ${double} ${double} "${CMAKE_CURRENT_SOURCE_DIR}/Marquee-app-icon.png"
                    --out "${iconset}/icon_${size}x${size}@2x.png")
        endforeach()
        add_custom_command(OUTPUT "${icns}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${iconset}"
            ${icon_commands}
            COMMAND ${MARQUEE_ICONUTIL} -c icns "${iconset}" -o "${icns}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Marquee-app-icon.png"
            VERBATIM)
        target_sources(marquee PRIVATE "${icns}")
        set_source_files_properties("${icns}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()
endif()

if(WIN32)
    install(TARGETS marquee
        RUNTIME_DEPENDENCY_SET marquee_runtime
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    # libmpv's own DLLs (FFmpeg, libass and the rest) beside the executable.
    # Windows' system DLLs and Qt's (windeployqt's job) are left out.
    install(RUNTIME_DEPENDENCY_SET marquee_runtime
        DESTINATION ${CMAKE_INSTALL_BINDIR}
        PRE_EXCLUDE_REGEXES "^api-ms-" "^ext-ms-" "^Qt6" "^qt6"
        POST_EXCLUDE_REGEXES "[Ss]ystem32/" "[Ss]ys[Ww][Oo][Ww]64/" "/[Ww]indows/"
        DIRECTORIES "${MARQUEE_MPV_PREFIX}/bin" "${MARQUEE_MPV_PREFIX}/lib"
    )
else()
    install(TARGETS marquee
        BUNDLE DESTINATION .
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()

if(UNIX AND NOT APPLE)
    install(FILES packaging/linux/marquee.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    # The app icon at each of the hicolor theme's sizes (cmake/AppIcons.cmake).
    foreach(size 16 24 32 48 64 128 256 512)
        install(FILES packaging/linux/icons/marquee-${size}.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
            RENAME marquee.png)
    endforeach()
    install(FILES packaging/linux/marquee.metainfo.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
endif()

if(MARQUEE_DEPLOY_QT AND APPLE)
    # What qt_generate_deploy_qml_app_script() writes for a bundle, with the
    # QML modules' copied links replaced by files before macdeployqt reads
    # them (cmake/QmlDeployLinks.cmake says why), and the run paths that lead
    # out of the bundle taken from what macdeployqt copied
    # (cmake/BundleRunPaths.cmake). The qt6_ function, not the qt_ macro,
    # which would expand the script's own variables here.
    qt6_generate_deploy_script(
        TARGET marquee
        OUTPUT_SCRIPT marquee_deploy_script
        CONTENT "
include(\"${CMAKE_CURRENT_SOURCE_DIR}/cmake/QmlDeployLinks.cmake\")
include(\"${CMAKE_CURRENT_SOURCE_DIR}/cmake/BundleRunPaths.cmake\")
qt_deploy_qml_imports(TARGET marquee PLUGINS_FOUND plugins_found)
marquee_replace_copied_qml_links(
    \"\${QT_DEPLOY_PREFIX}/$<TARGET_FILE_NAME:marquee>.app\"
    \"${QT6_INSTALL_PREFIX}/${QT6_INSTALL_QML}\")
qt_deploy_runtime_dependencies(
    EXECUTABLE \"$<TARGET_FILE_NAME:marquee>.app\"
    ADDITIONAL_MODULES \${plugins_found}
    NO_TRANSLATIONS
)
marquee_remove_outside_rpaths(\"\${QT_DEPLOY_PREFIX}/$<TARGET_FILE_NAME:marquee>.app\")
")
    install(SCRIPT ${marquee_deploy_script})

    # macdeployqt copies Qt's SVG image plugin only into an app that links
    # Qt Svg, and Home's scan logo is an SVG.
    find_package(Qt6 REQUIRED COMPONENTS Svg)
    target_link_libraries(marquee PRIVATE Qt6::Svg)
elseif(MARQUEE_DEPLOY_QT AND WIN32)
    qt_generate_deploy_qml_app_script(
        TARGET marquee
        OUTPUT_SCRIPT marquee_deploy_script
        NO_TRANSLATIONS
    )
    install(SCRIPT ${marquee_deploy_script})
endif()

install(FILES LICENSE THIRD_PARTY_NOTICES.md THIRD_PARTY_LICENSES.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/marquee)

set(CPACK_PACKAGE_NAME "Marquee")
set(CPACK_PACKAGE_VENDOR "Marquee")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/hermes-os/marquee")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Marquee")
set(CPACK_PACKAGE_EXECUTABLES "Marquee;Marquee")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_STRIP_FILES ON)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(marquee_arch "arm64")
else()
    set(marquee_arch "x86_64")
endif()
set(CPACK_PACKAGE_FILE_NAME "Marquee-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${marquee_arch}")

if(APPLE)
    set(CPACK_GENERATOR "DragNDrop")
    set(CPACK_DMG_VOLUME_NAME "Marquee ${PROJECT_VERSION}")
elseif(WIN32)
    set(CPACK_GENERATOR "NSIS;ZIP")
    set(CPACK_NSIS_PACKAGE_NAME "Marquee")
    set(CPACK_NSIS_DISPLAY_NAME "Marquee")
    set(CPACK_NSIS_MUI_ICON "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/marquee.ico")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\Marquee.exe")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_CREATE_ICONS_EXTRA
        "CreateShortCut '$SMPROGRAMS\\\\$STARTMENU_FOLDER\\\\Marquee.lnk' '$INSTDIR\\\\bin\\\\Marquee.exe'")
    set(CPACK_NSIS_DELETE_ICONS_EXTRA "Delete '$SMPROGRAMS\\\\$START_MENU\\\\Marquee.lnk'")
else()
    set(CPACK_GENERATOR "TGZ")
    set(CPACK_DEBIAN_PACKAGE_NAME "marquee")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Marquee")
    set(CPACK_DEBIAN_PACKAGE_SECTION "video")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_RPM_PACKAGE_NAME "marquee")
    set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-only")
endif()

include(CPack)
