# Marquee's standalone media server (`marquee-server`) and the web client it
# serves. The server reuses the desktop's catalog, profiles and content policy
# from `marquee_core`; the web client is plain files under `web/`, built into
# the binary so one executable serves both.

qt_add_library(marquee_server STATIC
    src/server/DeviceAuth.hpp
    src/server/DeviceAuth.cpp
    src/server/HttpServer.hpp
    src/server/HttpServer.cpp
    src/server/MediaLibrary.hpp
    src/server/MediaLibrary.cpp
    src/server/MediaServer.hpp
    src/server/MediaServer.cpp
    src/server/MediaTools.hpp
    src/server/MediaTools.cpp
    src/server/ServerLog.hpp
)

target_link_libraries(marquee_server PUBLIC marquee_core)
marquee_set_project_warnings(marquee_server)
marquee_enable_sanitizers(marquee_server)

file(GLOB_RECURSE MARQUEE_WEB_FILES
    RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/web/*")
qt_add_resources(marquee_server "marquee_web"
    PREFIX "/"
    FILES ${MARQUEE_WEB_FILES}
)

qt_add_executable(marquee-server
    src/server/server_main.cpp
)

target_link_libraries(marquee-server PRIVATE
    marquee_server
    marquee_core
    marquee_coreplugin
)

marquee_set_project_warnings(marquee-server)
marquee_enable_sanitizers(marquee-server)
# A service that logs to its terminal: a console program on Windows and a
# plain binary, not an application bundle, on macOS.
set_target_properties(marquee-server PROPERTIES
    WIN32_EXECUTABLE FALSE
    MACOSX_BUNDLE FALSE)

install(TARGETS marquee-server
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
