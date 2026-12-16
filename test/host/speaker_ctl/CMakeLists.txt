# Tests for components/speaker_ctl: the parts without ESP-IDF dependencies.
# The transport, the service and the console are target-only. Frames are
# synthetic (fixtures.h), built from docs/SPEAKER_PROTOCOL.md.
#   test_spk_util           hex output, UUID input
#   test_spk_frame_mcl      request building with and without a payload,
#                           frame parsing, stream reassembly, markers from
#                           the parameters
#   test_spk_drv_soundcore  the first driver: replies to the uniform state,
#                           values out of range, unknown fields, unrequested
#                           frames, a request-reply transcript, the write
#                           rows byte-exact, their bounds and confirmation
#   test_spk_drv_soundcore_earbuds  the earbuds driver: the request with its
#                           sum, both device-information layouts, battery
#                           cells and charging, the recognition probes rely
#                           on, its place in the real list
#   test_spk_link           the sending layer; the gate_* tests prove that
#                           only rows of a driver's own table are sent, a
#                           write only from a value inside the row's bounds;
#                           uniform_interface drives two differently shaped
#                           equalisers through the same calls
#   test_spk_link_ro        the same tests in a build without write rows
#   test_spk_set            the sequence of one write with a fake channel:
#                           nothing sent without the state before, and a
#                           setting whose write restarts the speaker with
#                           the channel closing or falling silent
#   test_spk_set_ro         the same in a build without write rows
#   test_spk_registry       driver choice from the speaker's identity, probe
#                           candidates and the bounded read-only probe
#   test_spk_ident          the identification of one link against a fake
#                           speaker: a read without a reply then a
#                           recognised one, an unrecognised reply, the
#                           bounded retries, an exact rule whose first read
#                           times out; the schedule of the automatic queries
#   test_source_rules.py    brand words only in drivers/, one sender, one
#                           caller of the stack's write

foreach(exe spk_util spk_frame_mcl spk_drv_soundcore spk_drv_soundcore_earbuds spk_drv_soundcore_boom spk_link spk_set spk_registry
            spk_ident)
    add_executable(test_${exe} test_${exe}.c)
    target_link_libraries(test_${exe} PRIVATE speaker_ctl_host)
    target_compile_options(test_${exe} PRIVATE -Wall -Wextra -Werror)
endforeach()
add_executable(test_spk_link_ro test_spk_link.c)
target_link_libraries(test_spk_link_ro PRIVATE speaker_ctl_host_ro)
target_compile_options(test_spk_link_ro PRIVATE -Wall -Wextra -Werror)
add_executable(test_spk_set_ro test_spk_set.c)
target_link_libraries(test_spk_set_ro PRIVATE speaker_ctl_host_ro)
target_compile_options(test_spk_set_ro PRIVATE -Wall -Wextra -Werror)

foreach(t hex parse_uuid)
    add_test(NAME speaker_ctl.${t} COMMAND test_spk_util ${t})
endforeach()

foreach(t build_requests checksum truncated bad_header unknown_frame
          rx_split_and_joined rx_bad_csum_and_overflow markers_from_params)
    add_test(NAME speaker_ctl.${t} COMMAND test_spk_frame_mcl ${t})
endforeach()

foreach(t parse_device_info short_payload decode_out_of_range eq_helpers explain
          ignores_unrequested transcript encode_writes write_bounds presets_described
          confirm_by_readback sum_variant_reads_only ldac_optional)
    add_test(NAME speaker_ctl.${t} COMMAND test_spk_drv_soundcore ${t})
endforeach()

foreach(t build_request full_state ldac_read ldac_write ldac_blocked noise_write layout_offset4 layout_offset6 layout_rejected bad_sum notifications cells_uniform
          match_real_list)
    add_test(NAME speaker_ctl.earbuds_${t} COMMAND test_spk_drv_soundcore_earbuds ${t})
endforeach()

foreach(t build_request state layout_rejected notifications writes match_real_list)
    add_test(NAME speaker_ctl.boom_${t} COMMAND test_spk_drv_soundcore_boom ${t})
endforeach()

foreach(t gate_table_rows gate_forged_rows gate_out_of_range driver_without_writes plan caps optional_reads
          send_errors setting_check_and_compare uniform_interface)
    add_test(NAME speaker_ctl.${t} COMMAND test_spk_link ${t})
    add_test(NAME speaker_ctl.readonly.${t} COMMAND test_spk_link_ro ${t})
endforeach()

foreach(t plain bounds nothing_sent_without_state restart_at_write restart_at_readback refused
          without_confirming_read ack_restarts blocked names readonly)
    add_test(NAME speaker_ctl.set_${t} COMMAND test_spk_set ${t})
    add_test(NAME speaker_ctl.readonly.set_${t} COMMAND test_spk_set_ro ${t})
endforeach()

foreach(t match_uuid match_did match_name_prefix all_criteria_must_hold first_match_wins
          empty_rule_never_matches unknown_gives_none by_name real_list mask_and_candidates
          probe_sequence real_probe_rules)
    add_test(NAME speaker_ctl.${t} COMMAND test_spk_registry ${t})
endforeach()

foreach(t timeout_then_success unrecognised_no_control retries_bounded exact_rule_first_timeout)
    add_test(NAME speaker_ctl.ident_${t} COMMAND test_spk_ident ${t})
endforeach()

# Source rules: brand words only in the driver directory, the transport's
# send only in the gate, the stack's write only in the transport.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME speaker_ctl.source_rules
         COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/test_source_rules.py" "${FIRMWARE_ROOT}")
