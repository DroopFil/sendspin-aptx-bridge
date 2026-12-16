# Tests for components/coex_policy: the pure logic (the files listed in
# coex_policy_logic.cmake), built as coex_policy_host in the top-level file.
#   coex_policy.<case>      test_coex_logic: decision tables of the budget
#                           arithmetic, table image, self-check evaluation,
#                           capacity and rate estimates, receive tap, TCP
#                           parser and tracker, classification, trace line
#   coex_policy.ctl.<case>  test_coex_ctl: state machine with a fake radio
#                           (sim.h): transitions of every state, settle and
#                           its decision, the shape check, hold, record,
#                           proven table, classification, synthetic traces
#   coex_policy.valve.<case> test_coex_valve: the proven table's valve
#                           (coex_policy_valve.c): start, steady, fallback,
#                           thresholds, hysteresis; its use by the policy;
#                           the drop guard and the tight state
#   coex_policy.tt.<case>   test_coex_tt: tick-tock's decisions
#                           (coex_policy_ttl.c) and the network task's
#                           priority rule
#   coex_policy.replay_*    coex_replay, the binary tools/coex_replay.py
#                           drives, on a short synthetic input

add_executable(test_coex_logic test_coex_logic.c)
target_link_libraries(test_coex_logic PRIVATE coex_policy_host)
target_compile_options(test_coex_logic PRIVATE -Wall -Wextra -Werror)

foreach(t decide_worked_example decide_reasons decide_rounding decide_unknown
          decide_bi decide_cover decide_levels decide_proven image selfcheck cap cap_rules cap_fresh
          rate tap tcp_parse tcp_track tcp_named_peer tcp_named_late classify trace behaviour watch)
    add_test(NAME coex_policy.${t} COMMAND test_coex_logic ${t})
endforeach()

add_executable(test_coex_ctl test_coex_ctl.c)
target_link_libraries(test_coex_ctl PRIVATE coex_policy_host)
target_compile_options(test_coex_ctl PRIVATE -Wall -Wextra -Werror)

foreach(t settle_no_record settle_record settle_catchup settle_assoc_wait
          transitions transition_details behaviour_bt no_table_build stock_streams
          failing_signals stream_restart stream_restart_repeated long_capable
          diag_hold decision_kept record record_top_fails cap_disturbed cap_disturbed_long record_below_carried
          record_cap stock_carries setting_back diag_hold_level diag_hold_plan burst_estimate burst_own_only
          shape_check proven_settle proven_low_cap proven_not_allowed proven_shape proven_behaviour_bt burst_long
          shape_check_gap rule_labels trace_healthy trace_start_resume)
    add_test(NAME coex_policy.ctl.${t} COMMAND test_coex_ctl ${t})
endforeach()

add_executable(test_coex_valve test_coex_valve.c)
target_link_libraries(test_coex_valve PRIVATE coex_policy_host)
target_compile_options(test_coex_valve PRIVATE -Wall -Wextra -Werror)

foreach(t first_start needs_clock below_up_mark rising fall_low fall_behind no_fall_slow hysteresis
          restart_and_idle heavy_direct heavy_short heavy_pause_and_skip policy_valve policy_heavy policy_heavy_link
          policy_untouched dropg_clean dropg_sustained dropg_start dropg_return_hold dropg_off policy_dropg
          policy_dropg_held tight_enter_leave tight_bounded tight_yield policy_tight policy_tight_dropg)
    add_test(NAME coex_policy.valve.${t} COMMAND test_coex_valve ${t})
endforeach()

add_executable(test_coex_tt test_coex_tt.c)
target_link_libraries(test_coex_tt PRIVATE coex_policy_host)
target_compile_options(test_coex_tt PRIVATE -Wall -Wextra -Werror)

foreach(t tcpip_prio tt_prefill tt_phase tt_lowwater tt_want)
    add_test(NAME coex_policy.tt.${t} COMMAND test_coex_tt ${t})
endforeach()

add_executable(coex_replay coex_replay.c)
target_link_libraries(coex_replay PRIVATE coex_policy_host)
target_compile_options(coex_replay PRIVATE -Wall -Wextra -Werror)

# A stream that settles into the own table, then seconds with underruns
# in two of five: the replay must show the installation, the table kept,
# and its removal at the stop.
add_test(NAME coex_policy.replay_smoke
         COMMAND ${CMAKE_COMMAND}
                 -DREPLAY=$<TARGET_FILE:coex_replay>
                 -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/replay_smoke.cxt
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_replay.cmake)

# Decision reference: the policy's output per second on the trace
# excerpts of replay/ (converted by tools/coex_replay.py into reference/
# *.in) and on generated inputs (reference/gen_input.py with fixed seeds),
# compared with the output the code gave before a change that must not
# change a decision (reference/*.out, *.changes, *.sha256). A change that
# is meant to change decisions writes the reference anew and says so.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(COEX_REF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/reference")
foreach(r after_climb stress_at_limit stress_hold top_bt_blip track_change)
    add_test(NAME coex_policy.reference.${r}
             COMMAND ${CMAKE_COMMAND}
                     -DREPLAY=$<TARGET_FILE:coex_replay>
                     -DINPUT=${COEX_REF_DIR}/${r}.in
                     -DEXPECT=${COEX_REF_DIR}/${r}.out
                     -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/reference
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/check_reference.cmake)
endforeach()
add_test(NAME coex_policy.reference.replay_smoke
         COMMAND ${CMAKE_COMMAND}
                 -DREPLAY=$<TARGET_FILE:coex_replay>
                 -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/replay_smoke.cxt
                 -DEXPECT=${COEX_REF_DIR}/replay_smoke.out
                 -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/reference
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_reference.cmake)
foreach(seed 2 3 6 7 10 11)
    add_test(NAME coex_policy.reference.gen${seed}
             COMMAND ${CMAKE_COMMAND}
                     -DREPLAY=$<TARGET_FILE:coex_replay>
                     -DPYTHON=${Python3_EXECUTABLE}
                     -DGEN=${COEX_REF_DIR}/gen_input.py
                     -DSEED=${seed}
                     -DSECONDS=3000
                     -DEXPECT=${COEX_REF_DIR}/gen${seed}.changes
                     -DEXPECT_SHA=${COEX_REF_DIR}/gen${seed}.sha256
                     -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/reference
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/check_reference.cmake)
endforeach()

# --- Radio part (coex_policy_radio.c) against stub symbols ------------------------
#   coex_policy.radio.<case>          test_coex_radio: self-check, installation
#                                     with read-back, lead guards, removal, the
#                                     wrappers, pointer, restart distances,
#                                     receive tap, observer
#   coex_policy.radio.force_<name>    one forced guard failure each (the test
#                                     switch), ending on the
#                                     library's table
#   coex_policy.radio_none            coex_policy_radio_none.c
# radio_shim/ stands in for the ESP-IDF headers the file includes;
# radio_stubs.c for the closed libraries, the __real_ functions behind the
# wrappers and the clock.

add_executable(test_coex_radio
    test_coex_radio.c
    radio_stubs.c
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_radio.c")
target_include_directories(test_coex_radio PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/radio_shim"
    "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(test_coex_radio PRIVATE "COEX_POLICY_LIB_VERSION=\"2.0.0\"")
target_link_libraries(test_coex_radio PRIVATE coex_policy_host)
target_compile_options(test_coex_radio PRIVATE -Wall -Wextra -Werror)

foreach(t presence selfcheck_table selfcheck_table_real selfcheck_wifi
          selfcheck_hooks hook_rx_dead install install_busy lock_priority lead_follows_table lock_fail readback
          reinstall pointer dists lead_pm_closed lead_cfg lead_running
          lead_restore_foreign tap observer force_api)
    add_test(NAME coex_policy.radio.${t} COMMAND test_coex_radio ${t})
endforeach()
foreach(f version image pointer getters interval pm idle lead dtim
          hook-restart hook-rx readback behaviour watch)
    add_test(NAME coex_policy.radio.force_${f} COMMAND test_coex_radio force_${f})
endforeach()

add_executable(test_coex_radio_none
    test_coex_radio_none.c
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_radio_none.c")
target_link_libraries(test_coex_radio_none PRIVATE coex_policy_host)
target_compile_options(test_coex_radio_none PRIVATE -Wall -Wextra -Werror)
add_test(NAME coex_policy.radio_none COMMAND test_coex_radio_none)

# --- Glue core (coex_policy_core.c) with the radio part and a fake clock -------
#   coex_policy.core.<case>   test_coex_core: the order of the start-up
#                             self-check and the stream events, a stream's
#                             life cycle on the radio, the removal at every
#                             event that ends an own table, an installation the library
#                             refuses for a moment, the read-back, behaviour,
#                             watch and hook guards, `coex hold` and the lead
#                             switch, the speaker's record, the trace and CX
#                             lines
#   coex_policy.core.none     test_coex_core_none: the same core against
#                             coex_policy_radio_none.c

add_executable(test_coex_core
    test_coex_core.c
    radio_stubs.c
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_core.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_show.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_radio.c")
target_include_directories(test_coex_core PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/radio_shim"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/include")
target_compile_definitions(test_coex_core PRIVATE "COEX_POLICY_LIB_VERSION=\"2.0.0\"")
target_link_libraries(test_coex_core PRIVATE coex_policy_host)
target_compile_options(test_coex_core PRIVATE -Wall -Wextra -Werror)

foreach(t start_order window_cycle events_remove busy_retry readback_guard
          behaviour behaviour_bt_jitter behaviour_bt_restart watch own_in_force hold hold_level lead_busy recheck_own record selfcheck_fail hooks_dead trace trace_boot trace_ring cx_line cand_levels hq_large_packets
          record_top_failed)
    add_test(NAME coex_policy.core.${t} COMMAND test_coex_core ${t})
endforeach()

add_executable(test_coex_core_none
    test_coex_core.c
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_core.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_show.c"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/coex_policy_radio_none.c")
target_include_directories(test_coex_core_none PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/radio_shim"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${FIRMWARE_COMPONENTS_DIR}/coex_policy/include")
target_compile_definitions(test_coex_core_none PRIVATE CORE_NONE=1)
target_link_libraries(test_coex_core_none PRIVATE coex_policy_host)
target_compile_options(test_coex_core_none PRIVATE -Wall -Wextra -Werror)
add_test(NAME coex_policy.core.none COMMAND test_coex_core_none none)
