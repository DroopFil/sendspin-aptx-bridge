/*
 * The scheme tables of the closed coexistence library (libcoexist.a,
 * object coexist_scheme.o): every global object named coex_schm_<name>,
 * as the symbol table lists them at the ESP-IDF commit of
 * tools/ci/idf-version. The start-up self-check (coex_policy_radio.c)
 * accepts a scheme pointer only when it shows one of these or an own
 * buffer. Included by coex_policy_radio.c only; on a pin move the list is
 * read again from the new library ("Moving the ESP-IDF pin" in the
 * component's README), and a name that is gone fails the link of that file, which the identity
 * check of the archives has already replaced by coex_policy_radio_none.c.
 */

#pragma once

/* clang-format off */
#define CXR_LIB_TABLES(X) \
    X(all_default) \
    X(ble_default_bt_a2dp_wifi_conn) \
    X(ble_default_bt_a2dp_wifi_connecting) \
    X(ble_default_bt_a2dp_wifi_default) \
    X(ble_default_bt_a2dp_wifi_scan) \
    X(ble_default_bt_default_wifi_conn) \
    X(ble_default_bt_default_wifi_connecting) \
    X(ble_default_bt_default_wifi_scan) \
    X(ble_default_bt_idle_wifi_conn) \
    X(ble_default_bt_idle_wifi_connecting) \
    X(ble_default_bt_idle_wifi_default) \
    X(ble_default_bt_idle_wifi_scan) \
    X(ble_idle_bt_idle_wifi_default) \
    X(ble_mesh_config_bt_a2dp_paused_wifi_conn) \
    X(ble_mesh_config_bt_a2dp_paused_wifi_connecting) \
    X(ble_mesh_config_bt_a2dp_paused_wifi_scan) \
    X(ble_mesh_config_bt_a2dp_wifi_conn) \
    X(ble_mesh_config_bt_a2dp_wifi_connecting) \
    X(ble_mesh_config_bt_a2dp_wifi_scan) \
    X(ble_mesh_config_bt_conn_wifi_conn) \
    X(ble_mesh_config_bt_conn_wifi_connecting) \
    X(ble_mesh_config_bt_conn_wifi_scan) \
    X(ble_mesh_config_bt_default_wifi_conn) \
    X(ble_mesh_config_bt_default_wifi_connecting) \
    X(ble_mesh_config_bt_default_wifi_scan) \
    X(ble_mesh_config_bt_piscan_wifi_conn) \
    X(ble_mesh_config_bt_piscan_wifi_connecting) \
    X(ble_mesh_config_bt_piscan_wifi_scan) \
    X(ble_mesh_config_bt_sniff_sco_wifi_conn) \
    X(ble_mesh_config_bt_sniff_sco_wifi_connecting) \
    X(ble_mesh_config_bt_sniff_sco_wifi_scan) \
    X(ble_mesh_config_wifi_conn) \
    X(ble_mesh_config_wifi_connecting) \
    X(ble_mesh_config_wifi_scan) \
    X(ble_mesh_standby_bt_a2dp_paused_wifi_conn) \
    X(ble_mesh_standby_bt_a2dp_paused_wifi_connecting) \
    X(ble_mesh_standby_bt_a2dp_paused_wifi_scan) \
    X(ble_mesh_standby_bt_a2dp_wifi_conn) \
    X(ble_mesh_standby_bt_a2dp_wifi_connecting) \
    X(ble_mesh_standby_bt_a2dp_wifi_scan) \
    X(ble_mesh_standby_bt_conn_wifi_conn) \
    X(ble_mesh_standby_bt_conn_wifi_connecting) \
    X(ble_mesh_standby_bt_conn_wifi_scan) \
    X(ble_mesh_standby_bt_default_wifi_conn) \
    X(ble_mesh_standby_bt_default_wifi_connecting) \
    X(ble_mesh_standby_bt_default_wifi_scan) \
    X(ble_mesh_standby_bt_piscan_wifi_conn) \
    X(ble_mesh_standby_bt_piscan_wifi_connecting) \
    X(ble_mesh_standby_bt_piscan_wifi_scan) \
    X(ble_mesh_standby_bt_sniff_sco_wifi_conn) \
    X(ble_mesh_standby_bt_sniff_sco_wifi_connecting) \
    X(ble_mesh_standby_bt_sniff_sco_wifi_scan) \
    X(ble_mesh_standby_wifi_conn) \
    X(ble_mesh_standby_wifi_connecting) \
    X(ble_mesh_standby_wifi_scan) \
    X(ble_mesh_traffic_bt_a2dp_paused_wifi_conn) \
    X(ble_mesh_traffic_bt_a2dp_paused_wifi_connecting) \
    X(ble_mesh_traffic_bt_a2dp_paused_wifi_scan) \
    X(ble_mesh_traffic_bt_a2dp_wifi_conn) \
    X(ble_mesh_traffic_bt_a2dp_wifi_connecting) \
    X(ble_mesh_traffic_bt_a2dp_wifi_scan) \
    X(ble_mesh_traffic_bt_conn_wifi_conn) \
    X(ble_mesh_traffic_bt_conn_wifi_connecting) \
    X(ble_mesh_traffic_bt_conn_wifi_scan) \
    X(ble_mesh_traffic_bt_default_wifi_conn) \
    X(ble_mesh_traffic_bt_default_wifi_connecting) \
    X(ble_mesh_traffic_bt_default_wifi_scan) \
    X(ble_mesh_traffic_bt_piscan_wifi_conn) \
    X(ble_mesh_traffic_bt_piscan_wifi_connecting) \
    X(ble_mesh_traffic_bt_piscan_wifi_scan) \
    X(ble_mesh_traffic_bt_sniff_sco_wifi_conn) \
    X(ble_mesh_traffic_bt_sniff_sco_wifi_connecting) \
    X(ble_mesh_traffic_bt_sniff_sco_wifi_scan) \
    X(ble_mesh_traffic_wifi_conn) \
    X(ble_mesh_traffic_wifi_connecting) \
    X(ble_mesh_traffic_wifi_scan) \
    X(bt_a2dp_paused_wifi_conn) \
    X(bt_a2dp_paused_wifi_connecting) \
    X(bt_a2dp_paused_wifi_scan) \
    X(bt_a2dp_wifi_conn) \
    X(bt_a2dp_wifi_connecting) \
    X(bt_a2dp_wifi_scan) \
    X(bt_conn_wifi_conn) \
    X(bt_conn_wifi_connecting) \
    X(bt_conn_wifi_scan) \
    X(bt_default_wifi_conn) \
    X(bt_default_wifi_connecting) \
    X(bt_default_wifi_scan) \
    X(bt_idle_wifi_conn) \
    X(bt_idle_wifi_connecting) \
    X(bt_idle_wifi_scan) \
    X(bt_inq_wifi_conn) \
    X(bt_inq_wifi_connecting) \
    X(bt_inq_wifi_scan) \
    X(bt_page_wifi_conn) \
    X(bt_page_wifi_connecting) \
    X(bt_page_wifi_scan) \
    X(bt_piscan_wifi_conn) \
    X(bt_piscan_wifi_connecting) \
    X(bt_piscan_wifi_scan) \
    X(bt_sniff_sco_wifi_conn) \
    X(bt_sniff_sco_wifi_connecting) \
    X(bt_sniff_sco_wifi_scan)
/* clang-format on */
