# Tests for the time-sync counters of components/sendspin_player: the
# recogniser of the library's log lines and the burst tracker
# (ss_sync_track.c), built as sendspin_sync_host in the top-level file. The
# log tap and the player glue are target-only.

add_executable(test_ss_sync_track test_ss_sync_track.c)
target_link_libraries(test_ss_sync_track PRIVATE sendspin_sync_host)
target_compile_options(test_ss_sync_track PRIVATE -Wall -Wextra -Werror)

foreach(t classify_lines classify_other counters schedule exact_burst
          stream_request burst_done_only same_burst unanswered_first
          unanswered_last unanswered_exact stale_open on_schedule
          reset_timing)
    add_test(NAME sendspin_player.${t} COMMAND test_ss_sync_track ${t})
endforeach()

# Word-wise WebSocket unmasking (ss_ws_unmask.h, header only); the receive
# wrapper that uses it is target-only.
add_executable(test_ss_ws_unmask test_ss_ws_unmask.c)
target_include_directories(test_ss_ws_unmask PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_ws_unmask PRIVATE -Wall -Wextra -Werror)
foreach(t all_shapes long)
    add_test(NAME sendspin_player.ws_unmask_${t} COMMAND test_ss_ws_unmask ${t})
endforeach()

# The audio buffer asked for when none is set (ss_buf_auto.h, header only).
add_executable(test_ss_buf_auto test_ss_buf_auto.c)
target_include_directories(test_ss_buf_auto PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_buf_auto PRIVATE -Wall -Wextra -Werror)
foreach(t base_rates high_rates steps_end)
    add_test(NAME sendspin_player.buf_auto_${t} COMMAND test_ss_buf_auto ${t})
endforeach()

# The TCP pacing decisions (ss_tcp_pace.h, header only); the lwIP wrappers
# that apply them are target-only.
add_executable(test_ss_tcp_pace test_ss_tcp_pace.c)
target_include_directories(test_ss_tcp_pace PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_tcp_pace PRIVATE -Wall -Wextra -Werror)
foreach(t every_nth off never_held low_window window_update ranges)
    add_test(NAME sendspin_player.tcp_pace_${t} COMMAND test_ss_tcp_pace ${t})
endforeach()

# Which connection is the audio connection (ss_audio_peer.h, header only):
# the peer compared by address and port, and the hand-over between sessions;
# the lwIP glue is target-only.
add_executable(test_ss_audio_peer test_ss_audio_peer.c)
target_include_directories(test_ss_audio_peer PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_audio_peer PRIVATE -Wall -Wextra -Werror)
foreach(t match handover many)
    add_test(NAME sendspin_player.audio_peer_${t} COMMAND test_ss_audio_peer ${t})
endforeach()
