/*
 * cfg_nvs_keys: where the settings live in NVS.
 *
 * The application and the recovery image read the same settings from the
 * same NVS partition. Both build cfg_settings.c, which uses these names; an
 * image that has to read or write one key without the settings module (the
 * recovery image's access-point key) takes the name from here, so the two
 * images cannot drift apart.
 *
 * Stored names are part of the on-flash format: never rename one, only add.
 * NVS limits a namespace and a key name to 15 characters.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Namespace of the settings (cfg_settings.h). Besides the settings module
 * only the recovery image writes there, and only CFG_NVS_KEY_OTA_KEY. */
#define CFG_NVS_NAMESPACE "bridge_cfg"

/* Keys of cfg_settings.c, in the namespace above. */
#define CFG_NVS_KEY_SSID      "wifi_ssid"
#define CFG_NVS_KEY_PASS      "wifi_pass"
#define CFG_NVS_KEY_NAME      "name"
#define CFG_NVS_KEY_SPK_ADDR  "spk_addr"
#define CFG_NVS_KEY_SPK_NAME  "spk_name"
#define CFG_NVS_KEY_CODEC     "codec"
#define CFG_NVS_KEY_DELAY     "delay_ms"
#define CFG_NVS_KEY_RING      "ring_ms"
#define CFG_NVS_KEY_VOLUME    "volume"
#define CFG_NVS_KEY_TRANSPORT "transport"
#define CFG_NVS_KEY_SS_BUF    "ss_buf_kb"
#define CFG_NVS_KEY_SS_GUEST  "ss_guest"
#define CFG_NVS_KEY_BT_AFH    "bt_afh"
#define CFG_NVS_KEY_BT_MASTER "bt_master"
#define CFG_NVS_KEY_BT_ASK    "bt_ask"
#define CFG_NVS_KEY_RATE      "rate_hz"
#define CFG_NVS_KEY_BITS      "bits"
#define CFG_NVS_KEY_LDAC_Q    "ldac_q"
#define CFG_NVS_KEY_COEX      "coex"
#define CFG_NVS_KEY_RATE_MAX  "rate_max"
#define CFG_NVS_KEY_RATE_MODE "rate_mode"
#define CFG_NVS_KEY_NETCON_PORT "netcon_port"
#define CFG_NVS_KEY_OTA_PORT "ota_port"
#define CFG_NVS_KEY_WIFI_CH  "wifi_ch"
#define CFG_NVS_KEY_SERIAL   "serial"
#define CFG_NVS_KEY_NETCON   "netcon"
#define CFG_NVS_KEY_AP       "ap_on"
#define CFG_NVS_KEY_AP_KEY   "ap_key"
#define CFG_NVS_KEY_AAC_BR   "aac_br"
#define CFG_NVS_KEY_SBC      "sbc"

/* The speakers the bridge has had a link with (cfg_known.h): one blob. Not a
 * setting of the text interface; the single target stays in spk_addr and
 * spk_name. */
#define CFG_NVS_KEY_SPK_KNOWN "spk_known"

/* Access key of the application's page, its update port and recovery's
 * write requests: string, 8..63 printable characters. Absent until set
 * (page or "ota key <key>"). */
#define CFG_NVS_KEY_OTA_KEY   "ota_key"

#ifdef __cplusplus
}
#endif
