# Tests for the link policy of components/bt_source (bt_conn_policy.c),
# built as bt_conn_policy_host in the top-level file: the role decisions
# and the page schedule, the slots of a media packet and the speaker's
# record. The glue in bt_src_lp.c is
# target-only.

add_executable(test_bt_conn_policy test_bt_conn_policy.c)
target_link_libraries(test_bt_conn_policy PRIVATE bt_conn_policy_host)
target_compile_options(test_bt_conn_policy PRIVATE -Wall -Wextra -Werror)

foreach(t short_seconds short_share role_master_releases role_slave_reconnects
          role_unknown_releases role_not_allowed role_outgoing role_quota
          role_streaming role_outcome role_page_failed role_record role_page_wait role_link_master role_link_master_interleaved page_length page_backoff
          page_gate page_scan slots record)
    add_test(NAME bt_source.${t} COMMAND test_bt_conn_policy ${t})
endforeach()

# The stream's memory need at a link rate (bt_enc_mem.h, header only).
add_executable(test_bt_enc_mem test_bt_enc_mem.c)
target_include_directories(test_bt_enc_mem PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_enc_mem PRIVATE -Wall -Wextra -Werror)
foreach(t up_to_96 same_rate first_stream down rounding other closed_for_switch)
    add_test(NAME bt_source.enc_mem_${t} COMMAND test_bt_enc_mem ${t})
endforeach()

# The PCM buffer's size at a stream start and the place of a growth (bt_pcm_place.h, header only).
add_executable(test_bt_pcm_place test_bt_pcm_place.c)
target_include_directories(test_bt_pcm_place PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_pcm_place PRIVATE -Wall -Wextra -Werror)
foreach(t start_max start_in_force start_fragmented start_fixed start_low_level grow_inside grow_short grow_no_block edges)
    add_test(NAME bt_source.pcm_place_${t} COMMAND test_bt_pcm_place ${t})
endforeach()

# The wait before a refused stream suspend is asked for again (bt_media_retry.h, header only).
add_executable(test_bt_media_retry test_bt_media_retry.c)
target_include_directories(test_bt_media_retry PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_media_retry PRIVATE -Wall -Wextra -Werror)
foreach(t first_waits backoff bounded)
    add_test(NAME bt_source.media_retry_${t} COMMAND test_bt_media_retry ${t})
endforeach()

# Where in the coexistence period the controller completes packets: the
# completion record of development images (bt_ackwin_logic.c).
add_executable(test_bt_ackwin test_bt_ackwin.c "${FIRMWARE_COMPONENTS_DIR}/bt_source/bt_ackwin_logic.c")
target_include_directories(test_bt_ackwin PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_ackwin PRIVATE -Wall -Wextra -Werror)
foreach(t where edge_vs_mid fifo_and_handles per_window end_gap_backlog stale by_length clear_forget)
    add_test(NAME bt_source.ackwin_${t} COMMAND test_bt_ackwin ${t})
endforeach()

# When the sender stops holding a refused packet (bt_tx_hold.h, header only).
add_executable(test_bt_tx_hold test_bt_tx_hold.c)
target_include_directories(test_bt_tx_hold PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_tx_hold PRIVATE -Wall -Wextra -Werror)
foreach(t holds ends stop_releases)
    add_test(NAME bt_source.tx_hold_${t} COMMAND test_bt_tx_hold ${t})
endforeach()

# The capability probe's pure part (bt_capdec.c): text of raw codec
# elements, usability, endpoint sets, identity profiles, the sweep plan.
add_executable(test_bt_capdec test_bt_capdec.c "${FIRMWARE_COMPONENTS_DIR}/bt_source/bt_capdec.c")
target_include_directories(test_bt_capdec PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_capdec PRIVATE -Wall -Wextra -Werror)
foreach(t kinds sbc_text aac_text vendor_text protect_psc rate_ok choose sets ident plan)
    add_test(NAME bt_source.capdec_${t} COMMAND test_bt_capdec ${t})
endforeach()

# Who may free the stream's PCM buffer (bt_pcm_own.h, header only).
add_executable(test_bt_pcm_own test_bt_pcm_own.c)
target_include_directories(test_bt_pcm_own PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source")
target_compile_options(test_bt_pcm_own PRIVATE -Wall -Wextra -Werror)
foreach(t interleavings release_refused)
    add_test(NAME bt_source.pcm_own_${t} COMMAND test_bt_pcm_own ${t})
endforeach()

# The result list and states of the device search for display (bt_disc_list.h, header only).
add_executable(test_bt_disc_list test_bt_disc_list.c)
target_include_directories(test_bt_disc_list PRIVATE "${FIRMWARE_COMPONENTS_DIR}/bt_source/include")
target_compile_options(test_bt_disc_list PRIVATE -Wall -Wextra -Werror)
foreach(t dedup overflow names states cod)
    add_test(NAME bt_source.disc_list_${t} COMMAND test_bt_disc_list ${t})
endforeach()
