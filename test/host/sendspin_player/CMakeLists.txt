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
