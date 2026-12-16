# Tests for components/panic_note: the network part of the lock-up watch
# (core/net_watch.c), driven by scripted counters. The timer, Wi-Fi and
# abort part is target-only.

add_executable(test_net_watch test_net_watch.c "${FIRMWARE_COMPONENTS_DIR}/panic_note/core/net_watch.c")
target_include_directories(test_net_watch PRIVATE "${FIRMWARE_COMPONENTS_DIR}/panic_note/core")
target_compile_options(test_net_watch PRIVATE ${HOST_COMPONENT_WARNINGS})

foreach(t healthy down_at_boot lost_mid_stream ap_away_for_hours flapping quiet_link held unconfigured backoff)
    add_test(NAME panic_note.net_watch.${t} COMMAND test_net_watch ${t})
endforeach()
