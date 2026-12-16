/*
 * cfg_wifi: Wi-Fi station bring-up from the stored settings.
 *
 * Ownership of the shared ESP-IDF singletons:
 *   main          nvs_flash_init() (with erase-and-retry on a full or
 *                 version-changed partition) and esp_event_loop_create_default()
 *   this module   esp_netif_init(), the default station netif,
 *                 esp_wifi_init(), Wi-Fi mode, configuration and start
 * wifi_start_sta() tolerates esp_netif/esp_wifi having been initialised
 * already (it reuses the existing default station netif), so a boot path
 * that set them up earlier does not make it fail.
 *
 * Behaviour:
 * - Credentials live in the settings store (NVS namespace of cfg_settings),
 *   not in the Wi-Fi driver's own NVS copy: the driver runs with
 *   WIFI_STORAGE_RAM.
 * - No SSID stored: the driver is started but stays idle; a log line names
 *   the console command that sets credentials.
 * - Disconnects are followed by reconnect attempts forever, with an
 *   exponential back-off from 1 s up to 60 s; the back-off restarts after a
 *   connection got an address.
 * - New credentials (cfg_set_wifi / console "wifi") are applied without a
 *   reboot: the station disconnects and connects with the new ones.
 * - Host name = cfg_get_hostname() (derived from the player name). A name
 *   change is applied to the netif at once; DHCP carries it from the next
 *   connection on.
 * - Power save: modem sleep (WIFI_PS_MIN_MODEM) by default. With Bluetooth
 *   and software coexistence compiled in it is never switched off, because
 *   the coexistence scheduler needs Wi-Fi to sleep outside its time slice;
 *   see wifi_set_high_performance().
 * - Registers a status provider ("wifi=..." fields) and a settings listener.
 * - Optional soft-AP next to the station (wifi_start_ap), only in images
 *   built with CONFIG_BRIDGE_SETUP_AP (the default of the application and
 *   of the recovery image); when it runs, and on which rule, is decided by
 *   cfg_ap.h.
 *
 * Events are delivered on the default event loop task.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Moving to another network as a trial (cfg_wifi_trial.h): the station
 * tries ssid/password, held in RAM only; they are stored when the network
 * gives an address within the bound, otherwise the station returns to the
 * stored network. kick is called from any task when an action is due and
 * must make a task with an internal stack call wifi_trial_run() soon (the
 * store writes NVS); set it before the first trial. wifi_trial_start():
 * ESP_ERR_INVALID_ARG for credentials the settings refuse,
 * ESP_ERR_INVALID_STATE while a trial runs or before wifi_start_sta().
 * wifi_trial_get() never holds a password.
 */
#include "cfg_wifi_trial.h"
void      wifi_trial_set_kick(void (*kick)(void));
esp_err_t wifi_trial_start(const char *ssid, const char *password);
void      wifi_trial_run(void);
void      wifi_trial_get(cfg_wifi_trial_t *out);

/* Brings the station up. Requires cfg_init() and the default event loop.
 * Call once; a second call returns ESP_ERR_INVALID_STATE. */
esp_err_t wifi_start_sta(void);

/* True while the station is associated and has an IPv4 address. */
bool wifi_is_ready(void);

/*
 * Selects the power-save mode for streaming (true) or idle (false).
 * Without Bluetooth coexistence, true turns power save off (WIFI_PS_NONE)
 * for the lowest receive latency. With Bluetooth and software coexistence
 * compiled in (this project) the mode stays WIFI_PS_MIN_MODEM in both
 * cases: coexistence requires modem sleep, and Wi-Fi does not receive
 * outside its coexistence time slice even with power save off. The call is
 * cheap and may be made at every stream start and stop; it is remembered
 * and applied when the station starts.
 */
esp_err_t wifi_set_high_performance(bool on);

/* Up = got an IPv4 address; down = lost it or disconnected. */
typedef void (*wifi_state_cb_t)(bool up, void *ctx);

#define WIFI_MAX_STATE_CBS 4

/* Registers a callback (ESP_ERR_NO_MEM when WIFI_MAX_STATE_CBS are taken).
 * May be called before wifi_start_sta(). */
esp_err_t wifi_register_state_cb(wifi_state_cb_t cb, void *ctx);

typedef struct {
    bool ready;            /* associated with an IPv4 address */
    bool configured;       /* an SSID is stored */
    int8_t rssi;           /* dBm, 0 when not associated */
    uint8_t channel;       /* primary channel, 0 when not associated */
    uint32_t ip;           /* IPv4 in network byte order, 0 when none */
    uint32_t reconnects;   /* disconnect events since start */
    uint8_t last_reason;   /* last wifi_err_reason_t, 0 if none yet */
} wifi_link_info_t;

/* Snapshot for status lines; reads RSSI from the driver when associated. */
void wifi_get_link_info(wifi_link_info_t *out);
/* The station's configured and address flags only: no driver or interface
 * query, for callers that must not wait (a timer callback). */
void wifi_get_link_flags(bool *configured, bool *ready);

#if CONFIG_BRIDGE_SETUP_AP
/*
 * Soft-AP next to the station (WIFI_MODE_APSTA): WPA2-PSK, or open with an
 * empty password, channel 1 while
 * the station is not associated (the driver moves it to the station's
 * channel otherwise), at most WIFI_AP_MAX_CLIENTS clients, address
 * 192.168.4.1 with the DHCP server of the default AP interface
 * (CONFIG_LWIP_DHCPS).
 *
 * While the AP runs the station keeps trying the stored network, but only
 * every WIFI_AP_STA_RETRY_MS and only while no client is associated with
 * the AP: a connection attempt scans every channel, and an AP client loses
 * its link while the radio is away from the AP's channel.
 *
 * ssid: 1..32 bytes; password: empty (open) or 8..63 printable characters
 * (WPA2 passphrase). Requires wifi_start_sta(). Calling it again while the AP
 * runs applies the new configuration. ESP_ERR_INVALID_ARG for a bad SSID
 * or password, ESP_ERR_INVALID_STATE before wifi_start_sta().
 */
#define WIFI_AP_MAX_CLIENTS   2
#define WIFI_AP_CHANNEL       1
#define WIFI_AP_STA_RETRY_MS  120000
esp_err_t wifi_start_ap(const char *ssid, const char *password);

/* Stops the AP (back to WIFI_MODE_STA); station retries return to their
 * normal back-off. ESP_OK when the AP was not running. */
esp_err_t wifi_stop_ap(void);

typedef struct {
    bool on;               /* the AP is running */
    uint8_t clients;       /* associated clients */
    uint32_t ip;           /* address of the AP interface, network byte order */
} wifi_ap_info_t;

void wifi_get_ap_info(wifi_ap_info_t *out);
/* The access point's on flag and client count only: no interface query. */
void wifi_get_ap_flags(bool *on, unsigned *clients);
#endif /* CONFIG_BRIDGE_SETUP_AP */

#ifdef __cplusplus
}
#endif
