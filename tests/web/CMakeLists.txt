# The web client's pure modules under node's own test runner, and the whole
# client in headless Chromium against a real marquee-server. Both need node;
# the browser suite also needs chromium and ffmpeg and reports a skip without
# them. Its screenshots land in .local/shots for review.
find_program(MARQUEE_NODE node)
find_program(MARQUEE_CHROMIUM NAMES chromium chromium-browser google-chrome-stable google-chrome)

if(MARQUEE_NODE)
    add_test(NAME web_unit
        COMMAND ${MARQUEE_NODE} --test ${CMAKE_CURRENT_SOURCE_DIR}/unit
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
