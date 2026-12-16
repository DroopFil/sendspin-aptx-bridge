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
