/*
 * cfg_ap: the set-up access point, the same in the application and the
 * recovery image, so that one device never shows two networks.
 *
 * Name: "<host name>-setup" (cfg_ap_ssid()). Key: the setting ap_key; empty
 * means an open access point (the state of a new module), otherwise WPA2.
 * The setting ap = on keeps it up at all times; ap = auto (default) applies
 * the rule of cfg_ap_step():
 *
 *   - up while no Wi-Fi credentials are stored: a new module, or one whose
 *     settings were reset, is set up through it (the status page in the
 *     application, the recovery page in recovery);
 *   - up when the stored network has given no address for CFG_AP_AFTER_MS,
 *     so wrong credentials or a moved router can be corrected without a
 *     cable; the station keeps retrying meanwhile (cfg_wifi.h);
 *   - down once the station has an address and no client is on the access
 *     point, or CFG_AP_LINGER_MS after the station got its address: a
 *     client that just entered the credentials sees the result (the new
 *     address) on the access point before it goes, and no client keeps it
 *     up for long;
 *   - down while a stream plays (cfg_ap_set_streaming()): the access point
 *     shares the radio with the stream and Bluetooth, so it stays only when
 *     ap = on asks for it.
 *
 * Address 192.168.4.1. Costs nothing while down (the driver's soft-AP part
 * is idle); while up the soft-AP interface, its DHCP server and the beacons
 * take internal RAM and air time.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_AP_SUFFIX     "-setup"
#define CFG_AP_AFTER_MS   60000u
#define CFG_AP_LINGER_MS  120000u
#define CFG_AP_TICK_MS    1000u

/* --- Rule (pure, host-tested) ------------------------------------------------------------- */

typedef struct {
    bool forced;        /* ap = on */
    bool configured;    /* Wi-Fi credentials stored */
    bool sta_ready;     /* the station has an address */
    bool streaming;     /* a stream plays */
    bool ap_on;
    uint8_t clients;    /* clients on the access point */
} cfg_ap_in_t;

typedef struct {
    uint32_t down_ms;   /* configured station without an address, for this long */
    uint32_t up_ms;     /* station with an address while the access point is up */
} cfg_ap_state_t;

typedef enum {
    CFG_AP_KEEP = 0,
    CFG_AP_START,
    CFG_AP_STOP,
} cfg_ap_action_t;

typedef enum {
    CFG_AP_WHY_NONE = 0,
    CFG_AP_WHY_FORCED,          /* ap = on */
    CFG_AP_WHY_UNCONFIGURED,    /* no credentials stored */
    CFG_AP_WHY_NO_ADDRESS,      /* stored network gives no address */
    CFG_AP_WHY_STATION_UP,      /* station has an address */
    CFG_AP_WHY_STREAMING,       /* a stream plays */
    CFG_AP_WHY_SETTINGS,        /* ap, ap_key or name changed */
} cfg_ap_why_t;

void cfg_ap_init(cfg_ap_state_t *st);

/* One step of dt_ms; *why says why the action is taken. */
cfg_ap_action_t cfg_ap_step(cfg_ap_state_t *st, const cfg_ap_in_t *in, uint32_t dt_ms, cfg_ap_why_t *why);

const char *cfg_ap_why_text(cfg_ap_why_t why);

/* "<host name>-setup", cut so that it fits 32 bytes. */
void cfg_ap_ssid(const char *hostname, char out[33]);

/* --- Device ---------------------------------------------------------------------------------- */

/* Starts the periodic check. Requires wifi_start_sta(). Applies changes of
 * ap and ap_key at once. ESP_ERR_NOT_SUPPORTED in an image without soft-AP
 * support. */
esp_err_t cfg_ap_start(void);

/* A stream starts or stops playing (the application). */
void cfg_ap_set_streaming(bool on);

/* The access point runs (false in an image without soft-AP support). */
bool cfg_ap_running(void);

/* Whether it runs with a key (WPA2) rather than open. */
bool cfg_ap_protected(void);

#ifdef __cplusplus
}
#endif
