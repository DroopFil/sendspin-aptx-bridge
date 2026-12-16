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
