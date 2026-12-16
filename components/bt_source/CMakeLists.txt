# Bluetooth A2DP source (every codec of the build), AVRCP and connection manager; see
# include/bt_source.h. The bt_source task is bt_source.c and the bt_src_*.c
# files beside it (their shared state in bt_source_int.h; the list of files
# is in bt_source.c's head comment).

set(bt_source_srcs
    "bt_source.c"
    "bt_src_api.c"
    "bt_src_avrc.c"
    "bt_src_codec.c"
    "bt_src_disc.c"
    "bt_src_enc.c"
    "bt_stream.c"
    "bt_source_nvs.c"
    "bt_logtap.c"
    "bt_link.c"
    "bt_console.c")
# bt_console.c, the Bluetooth part of the console's "bt" command, answers
# through the console of components/config and stores the speaker address
# and the link settings there.
# The link policy (role reconnect, page limits, radio facts, the speaker's
# record) exists only with the coexistence policy.
if(CONFIG_BT_SOURCE_LINK_POLICY)
    list(APPEND bt_source_srcs "bt_conn_policy.c" "bt_src_lp.c")
endif()

idf_component_register(
    SRCS ${bt_source_srcs}
    INCLUDE_DIRS
        "include"
    REQUIRES
        audio_pipe
        bt
    PRIV_REQUIRES
        esp_coex
        codec
        config
        nvs_flash
        esp_timer
        freertos
        log
        heap)

# Master role on the audio link. Bluedroid's role table (bta_dm_cfg.c) only
# prefers the master role for A2DP when several links exist; with one
# speaker the speaker decides, and many speakers make themselves master.
# Then the speaker schedules the piconet and the AFH channel map without
# knowing when Wi-Fi/Bluetooth coexistence has taken this device's radio
# away: its polls and packets in those moments are lost, every loss costs
# a retransmission, and the audio link loses the air time it needs (the
# stack's transmit queue overflows and audio packets are dropped). As
# master, the controller schedules the link around the coexistence slices.
# "Master only" makes the stack request the role switch itself, in its own
# task, when the link opens and at each stream start; bt_link.c retries a
# few times when the link still stays slave.
idf_component_get_property(bt_lib bt COMPONENT_LIB)
target_compile_definitions(${bt_lib} PRIVATE BTA_AV_ROLE=BTA_MASTER_ROLE_ONLY)

# bt_stream.c: the stack's data path taking a packet from its audio queue
# (called from another object of the stack) wakes a sender task that holds
# a refused packet.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=btc_a2dp_source_audio_readbuf")
