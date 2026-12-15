find_package(Qt6 6.8 REQUIRED COMPONENTS Network)

# The media server over real HTTP against a synthetic library built with
# ffmpeg; no window, no display.
marquee_add_test(tst_media_server
    tst_media_server.cpp
)
target_link_libraries(tst_media_server PRIVATE marquee_server Qt6::Network)
# The device commands run as a second process beside the test's server.
target_compile_definitions(tst_media_server PRIVATE MARQUEE_SERVER_BINARY="$<TARGET_FILE:marquee-server>")
add_dependencies(tst_media_server marquee-server)
set_tests_properties(tst_media_server PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=none"
    TIMEOUT 300
)
