find_package(Qt6 6.8 REQUIRED COMPONENTS Network)

# The media server over real HTTP against a synthetic library built with
# ffmpeg; no window, no display.
marquee_add_test(tst_media_server
    tst_media_server.cpp
)
target_link_libraries(tst_media_server PRIVATE marquee_server Qt6::Network)
set_tests_properties(tst_media_server PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=none"
    TIMEOUT 300
)
