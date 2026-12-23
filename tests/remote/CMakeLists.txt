find_package(Qt6 6.8 REQUIRED COMPONENTS Network)

# Media servers from the desktop client's side, against a real HTTP server in
# the test process (MockMediaApi.hpp) speaking both dialects of /api/v1.

# The catalog side: migration 9, parsing, RemoteSync. No window.
marquee_add_test(tst_remote_sync
    tst_remote_sync.cpp
    MockMediaApi.hpp
)
target_link_libraries(tst_remote_sync PRIVATE marquee_server Qt6::Network)

# Settings' server list and the cloud library. No window.
marquee_add_test(tst_remote_servers
    tst_remote_servers.cpp
    MockMediaApi.hpp
)
target_link_libraries(tst_remote_servers PRIVATE marquee_server Qt6::Network)

# The shipped shell with a server beside a local folder.
marquee_add_test(tst_remote_shell
    tst_remote_shell.cpp
    MockMediaApi.hpp
)
target_link_libraries(tst_remote_shell PRIVATE marquee_server Qt6::Network)
set_tests_properties(tst_remote_shell PROPERTIES TIMEOUT 300)

# A server's stream and subtitles through libmpv: the granted token reaches
# the server only, and a redirect is not followed. Audio only; no window.
marquee_add_test(tst_remote_stream
    tst_remote_stream.cpp
    MockMediaApi.hpp
)
target_link_libraries(tst_remote_stream PRIVATE marquee_server Qt6::Network)

# Settings' Media Servers section, driven by keys.
marquee_add_test(tst_remote_settings
    tst_remote_settings.cpp
    MockMediaApi.hpp
)
target_link_libraries(tst_remote_settings PRIVATE marquee_server Qt6::Network)
