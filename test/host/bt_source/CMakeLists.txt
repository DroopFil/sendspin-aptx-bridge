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
