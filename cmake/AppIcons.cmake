# Marquee's app icons for the web app, Linux and Windows are made from the
# master artwork, `Marquee-app-icon.png`, by `marquee-app-icons`
# (tools/app-icons/AppIcons.hpp says how) and committed. After changing the
# master:
#
#   cmake --build build/v3-debug --target app-icons
#
# and commit what it writes. `tst_app_icons` fails while a committed icon
# differs from what the master makes. The macOS bundle's icon is made from the
# same master at build time (cmake/Packaging.cmake).

qt_add_library(marquee_app_icons STATIC
    tools/app-icons/AppIcons.hpp
    tools/app-icons/AppIcons.cpp
)
target_include_directories(marquee_app_icons PUBLIC tools/app-icons)
target_link_libraries(marquee_app_icons PUBLIC Qt6::Gui)
marquee_set_project_warnings(marquee_app_icons)
marquee_enable_sanitizers(marquee_app_icons)

qt_add_executable(marquee-app-icons EXCLUDE_FROM_ALL
    tools/app-icons/main.cpp
)
target_link_libraries(marquee-app-icons PRIVATE marquee_app_icons)
set_target_properties(marquee-app-icons PROPERTIES
    WIN32_EXECUTABLE FALSE
    MACOSX_BUNDLE FALSE)
marquee_set_project_warnings(marquee-app-icons)
marquee_enable_sanitizers(marquee-app-icons)

add_custom_target(app-icons
    COMMAND marquee-app-icons "${CMAKE_CURRENT_SOURCE_DIR}/Marquee-app-icon.png" "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Making the app icons from Marquee-app-icon.png"
    VERBATIM
)
