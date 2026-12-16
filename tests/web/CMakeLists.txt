# The web client's pure modules under node's own test runner, and the whole
# client in headless Chromium against a real marquee-server. Both need node;
# the browser suite also needs chromium and ffmpeg and reports a skip without
# them. Its screenshots land in .local/shots for review.
find_program(MARQUEE_NODE node)
# The browser suite plays H.264 and AAC, which Google Chrome and distribution
# builds of Chromium (Arch's, Debian's) decode and Google's own Chromium
# snapshots do not. Where both are installed, as on GitHub's Ubuntu runners,
# Chrome comes first. Set MARQUEE_CHROMIUM to choose another browser.
find_program(MARQUEE_CHROMIUM NAMES google-chrome-stable google-chrome chromium chromium-browser)

if(MARQUEE_NODE)
    # Each test file is named: before Node 23, `node --test` takes a folder
    # argument for a module to run rather than a place to look for tests.
    file(GLOB MARQUEE_WEB_UNIT_TESTS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/unit/*.test.mjs")
    add_test(NAME web_unit
        COMMAND ${MARQUEE_NODE} --test ${MARQUEE_WEB_UNIT_TESTS}
    )
    set_tests_properties(web_unit PROPERTIES TIMEOUT 120)

    add_test(NAME web_browser
        COMMAND ${MARQUEE_NODE} ${CMAKE_CURRENT_SOURCE_DIR}/browser.mjs
            --server $<TARGET_FILE:marquee-server>
            --chromium ${MARQUEE_CHROMIUM}
            --work ${CMAKE_CURRENT_BINARY_DIR}/web-browser
            --shots ${PROJECT_SOURCE_DIR}/.local/shots
    )
    set_tests_properties(web_browser PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
endif()
