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

# The thread layout rule (ss_threads.h, header only); the wrappers that
# apply it are target-only.
add_executable(test_ss_threads test_ss_threads.c)
target_include_directories(test_ss_threads PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_threads PRIVATE -Wall -Wextra -Werror)
foreach(t defaults_keep by_name httpd_apply other_threads ranges)
    add_test(NAME sendspin_player.threads_${t} COMMAND test_ss_threads ${t})
endforeach()

# The placement rule of the FLAC decoder's working memory (ss_decmem.h,
# header only); the allocator hooks that apply it are target-only.
add_executable(test_ss_decmem test_ss_decmem.c)
target_include_directories(test_ss_decmem PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_decmem PRIVATE -Wall -Wextra -Werror)
foreach(t block_2048_fits large_blocks_external reserve fragmented block_first stream_decoder_no_block off
          encoder_reserve encoder_block release_stream_end release_header_only
          release_side_and_regrow release_client_restart)
    add_test(NAME sendspin_player.decmem_${t} COMMAND test_ss_decmem ${t})
endforeach()

# Word-wise WebSocket unmasking (ss_ws_unmask.h, header only); the receive
# wrapper that uses it is target-only.
add_executable(test_ss_ws_unmask test_ss_ws_unmask.c)
target_include_directories(test_ss_ws_unmask PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_ws_unmask PRIVATE -Wall -Wextra -Werror)
foreach(t all_shapes long)
    add_test(NAME sendspin_player.ws_unmask_${t} COMMAND test_ss_ws_unmask ${t})
endforeach()

# The silence pieces of the sync task (ss_silence.h, header only); the sync
# task that writes them is target-only.
add_executable(test_ss_silence test_ss_silence.c)
target_include_directories(test_ss_silence PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_silence PRIVATE -Wall -Wextra -Werror)
foreach(t whole_frames last_piece call_quota edges)
    add_test(NAME sendspin_player.silence_${t} COMMAND test_ss_silence ${t})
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

# The clock gate and slew (ss_clock_gate.h, header only), alone and in
# front of the Sendspin library's clock filter, built from the library's
# own source; the wrappers that apply them are target-only.
enable_language(CXX)
set(SENDSPIN_LIB_SRC "${FIRMWARE_ROOT}/managed_components/sendspin__sendspin-cpp/src")
if(EXISTS "${SENDSPIN_LIB_SRC}/time_filter.cpp")
    add_executable(test_ss_clock_gate test_ss_clock_gate.cpp "${SENDSPIN_LIB_SRC}/time_filter.cpp")
    set_target_properties(test_ss_clock_gate PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_include_directories(test_ss_clock_gate PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player"
        "${SENDSPIN_LIB_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_ss_clock_gate PRIVATE -Wall -Wextra -Werror)
    foreach(t first_passes judge floor_ages history_bound slew late_no_step drift_tracked
              standard_rate path_change clock_set off_is_stock switch start_up first_two
              backlog_second clean_second slow_path_second clock_set_second)
        add_test(NAME sendspin_player.clock_gate_${t} COMMAND test_ss_clock_gate ${t})
    endforeach()

    # The time-sync exchange inside the Wi-Fi window (ss_time_window.h,
    # header only), alone and in front of the library's clock filter.
    add_executable(test_ss_time_window test_ss_time_window.cpp "${SENDSPIN_LIB_SRC}/time_filter.cpp")
    set_target_properties(test_ss_time_window PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_include_directories(test_ss_time_window PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player"
        "${SENDSPIN_LIB_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_ss_time_window PRIVATE -Wall -Wextra -Werror)
    foreach(t off_is_stock opens_at_window defer_bounded accept_bound class filter_holds uplink uplink_filter envelope)
        add_test(NAME sendspin_player.time_window_${t} COMMAND test_ss_time_window ${t})
    endforeach()

    # The late-stream recovery (ss_late.h, header only) on timelines of a
    # model of the sending side, the player's clock from the library's
    # filter; the sync-task hook and the restart are target-only.
    add_executable(test_ss_late test_ss_late.cpp "${SENDSPIN_LIB_SRC}/time_filter.cpp")
    set_target_properties(test_ss_late PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_include_directories(test_ss_late PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player"
        "${SENDSPIN_LIB_SRC}" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_ss_late PRIVATE -Wall -Wextra -Werror)
    foreach(t short_stall long_stall long_backlog repeated_bursts backoff_resets wrong_clock
              wrong_clock_lead sent_normal no_lead_stamp recovers_first cfg)
        add_test(NAME sendspin_player.late_${t} COMMAND test_ss_late ${t})
    endforeach()
else()
    host_test_left_out("sendspin_player clock gate, time window and late-stream cases"
        "no sendspin-cpp at ${SENDSPIN_LIB_SRC} (build the firmware once)")
endif()

# Which connection is the audio connection (ss_audio_peer.h, header only):
# the peer compared by address and port, and the hand-over between sessions;
# the lwIP glue is target-only.
add_executable(test_ss_audio_peer test_ss_audio_peer.c)
target_include_directories(test_ss_audio_peer PRIVATE "${FIRMWARE_COMPONENTS_DIR}/sendspin_player")
target_compile_options(test_ss_audio_peer PRIVATE -Wall -Wextra -Werror)
foreach(t match handover many)
    add_test(NAME sendspin_player.audio_peer_${t} COMMAND test_ss_audio_peer ${t})
endforeach()
