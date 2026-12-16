/*
 * cfg_settings: persistent settings of the bridge, stored in NVS.
 *
 * Storage: NVS namespace "bridge_cfg" in the default NVS partition; nothing
 * else is written there, so a factory reset of the settings leaves other
 * components' data (for example Sendspin identity and pairings) alone.
 * cfg_init() loads every value once into a RAM cache; getters read the cache,
 * setters validate, write and commit to NVS immediately, then update the
 * cache. A value that fails validation on load (or cannot be read) falls back
 * to its default, with a warning in the log.
 *
 * Threading: every getter and setter may be called from any task after
 * cfg_init(). A setter that does not change the stored value returns ESP_OK
 * without writing flash, so callers need not compare first.
 *
 * Change notification: listeners registered with cfg_on_change() are called
 * after a successful change, in the task that called the setter (usually
 * the console task), outside the settings lock, so a listener may call
 * getters (and even setters). Listeners must return quickly; anything slow
 * belongs in the listener's own task.
 *
 * Secrets: the Wi-Fi password and the access point key are returned only by
 * cfg_get_wifi() and cfg_get_ap_key(); the formatted outputs of this module
 * (cfg_get_by_key, cfg_format_all) show "<set>" or "<none>" in their place.
 *
 * Defaults:
 *   wifi_ssid / wifi_password  empty (no network; Wi-Fi stays idle)
 *   name           "aptx-bridge-xxxx" from the station MAC; also the host name
 *   speaker_addr   none
 *   speaker_name   empty (none)
 *   codec          auto (LDAC, aptX HD, aptX, SBC); ldac (the same ranking)
 *                  is stored in every image and ranks as aptxhd in an
 *                  image without LDAC
 *   delay          200 ms (Sendspin output delay: the speaker's own latency)
 *   ring           200 ms (PCM ring depth)
 *   volume         50
 *   transport      auto (FLAC preferred, PCM offered as well)
 *   rate           sampling rate of the whole chain (Sendspin, pipe,
 *                  Bluetooth), 44100 | 48000; default 48000
 *   bits           sample width taken from Sendspin and carried to the
 *                  encoder, 16 | 24; default 24. 24 bits reach the codec
 *                  only with aptX HD; SBC and classic aptX carry 16 (the
 *                  bridge then asks Sendspin for 16 bits).
 *   sendspin_buf   0 (automatic: the Sendspin library's default audio
 *                  buffer, a larger one when a rate above 48 kHz is
 *                  offered; sendspin_player/ss_buf_auto.h)
 *   sendspin_guest off (only paired servers may play; see sendspin_player.h)
 *   bt_afh         auto (keep Bluetooth off the connected Wi-Fi channel) | off
 *   bt_role        master (ask for the piconet master role on the audio
 *                  link; in an image with the link policy also drop and
 *                  page again a link the speaker keeps slave) | ask (ask
 *                  for the master role only) | any (accept the role the
 *                  speaker sets); default master. Without the link policy
 *                  ask behaves as master.
 *   ldac_q         LDAC quality: auto | hq | sq | mq; default hq. Stored in
 *                  every image; only an image with LDAC applies it. With the
 *                  coexistence policy it is the best level wanted ("up to"):
 *                  the policy may play a lower one and says why.
 *   coex           coexistence policy: auto (an own scheme table for the
 *                  streams that need one) | stock (always the coexistence
 *                  library's own scheme; the LDAC level follows what it
 *                  carries); default auto. Stored in every image; only an
 *                  image with the policy (CONFIG_BRIDGE_COEX_POLICY) applies
 *                  it.
 *   aac_br         AAC bit rate wanted: auto (320 kbit/s where the link
 *                  carries it, else the highest rate one baseband packet
 *                  per frame carries) | 96..320 (kbit/s); default auto.
 *                  Stored in every image; only an image with AAC applies
 *                  it, to links planned after the change.
 *   sbc            SBC link settings: MODE[,ALLOC][,BP] with MODE joint |
 *                  stereo | dual, ALLOC loudness | snr, BP auto | 2..53
 *                  (upper bitpool limit); default joint,loudness,auto (the
 *                  stack's own choice). Applied to the running link by a
 *                  reconfiguration, within what the speaker lists.
 *   rate_max       highest rate offered to Sendspin: 48000 | 96000 | auto
 *                  (the highest the link can run, 96000 today); default
 *                  96000. Above 48 kHz only on an LDAC link whose speaker
 *                  has the rate, at 24 bits and LDAC quality auto, hq or sq;
 *                  every other link, and every image without LDAC, is
 *                  offered 48 kHz at most whatever the setting.
 *   rate_mode      fixed (one rate; the server converts to it: the base
 *                  rate when the cap is 48000 and the link runs it, else
 *                  the highest link rate under the cap) | follow (every
 *                  link rate under the cap; the link changes rate with the
 *                  stream); default fixed. With rate_max 48000 and
 *                  rate_mode fixed the bridge offers the base rate alone.
 *                  Both are stored in
 *                  every image; an image without LDAC has no codec above
 *                  48 kHz and ignores them.
 *   netcon_port    TCP port of the network console (components/netcon):
 *                  0 (the build's CONFIG_NETCON_PORT) or 1..65535; default
 *                  0. Stored in every image; only an image with the network
 *                  console uses it.
 *   wifi_ch        Wi-Fi channel the station may join: 0 (any, the
 *                  default) or 1..13. With a channel set only access
 *                  points of the network on it are joined; after a few
 *                  scans without one the station joins on any channel
 *                  (cfg_wifi_pin.h).
 *   serial         The serial console: on, off or default (the build's
 *                  choice, CONFIG_CFG_SERIAL_CONSOLE_DEFAULT_ON). Only an
 *                  image with the network console honours off; images
 *                  without it, and the recovery image, always start the
 *                  serial console.
 *   netcon         The network console: on, off or default (on); only
 *                  an image with it (CONFIG_NETCON) uses it. Both take
 *                  effect at the next start; a console that is off is not
 *                  created at all. netcon = off is honoured only while the
 *                  serial console is on (cfg_console_plan.h).
 *   ota_port       TCP port of the update trigger (components/ota, with
 *                  CONFIG_BRIDGE_OTA): 0 (the build's
 *                  CONFIG_BRIDGE_OTA_TRIGGER_PORT) or 1..65535; default 0.
 *                  Stored in every image; only an image with update support
 *                  uses it.
 *   ap             set-up access point: auto (up only while no Wi-Fi
 *                  credentials are stored, or the stored network gives no
 *                  address for a while) | on (always up, also next to a
 *                  playing stream); default auto. Used by every image with
 *                  an access point (cfg_ap.h).
 *   ap_key         key of that access point: empty (open, the state of a new
 *                  module) or 8..63 printable characters (WPA2); default
 *                  empty. Shown as <set> or <none>.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "cfg_console_plan.h"
#include "cfg_nvs_keys.h"
#include "cfg_values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* CFG_NVS_NAMESPACE and the key names: cfg_nvs_keys.h. */

#define CFG_DEFAULT_OUTPUT_DELAY_MS 200
#define CFG_DEFAULT_RING_MS         200
#define CFG_DEFAULT_VOLUME          50
#define CFG_DEFAULT_RATE            48000
#define CFG_DEFAULT_BITS            24
#define CFG_DEFAULT_LDAC_Q          CFG_LDAC_Q_HQ
#define CFG_DEFAULT_RATE_MAX        CFG_RATE_MAX_96K
#define CFG_DEFAULT_RATE_MODE       CFG_RATE_MODE_FIXED
#define CFG_NETCON_PORT_MAX         65535
#define CFG_OTA_PORT_MAX            65535
#define CFG_WIFI_CH_MAX             13

/* What changed, passed to change listeners. */
typedef enum {
    CFG_KEY_WIFI,          /* SSID and/or password */
    CFG_KEY_PLAYER_NAME,   /* player name (and so the host name) */
    CFG_KEY_SPEAKER,       /* speaker address and/or name */
    CFG_KEY_CODEC,
    CFG_KEY_OUTPUT_DELAY,
    CFG_KEY_RING,
    CFG_KEY_VOLUME,
    CFG_KEY_TRANSPORT,
    CFG_KEY_SENDSPIN_BUF,
    CFG_KEY_SENDSPIN_GUEST,
    CFG_KEY_BT_AFH,
    CFG_KEY_BT_ROLE,
    CFG_KEY_RATE,
    CFG_KEY_BITS,
    CFG_KEY_LDAC_Q,
    CFG_KEY_COEX,
    CFG_KEY_RATE_MAX,
    CFG_KEY_RATE_MODE,
    CFG_KEY_NETCON_PORT,
    CFG_KEY_OTA_PORT,
    CFG_KEY_WIFI_CH,
    CFG_KEY_SERIAL,
    CFG_KEY_NETCON,
    CFG_KEY_AP,            /* ap and/or ap_key */
    CFG_KEY_AAC_BR,
    CFG_KEY_SBC,
    CFG_KEY_ALL,           /* factory reset: every value is back at its default */
} cfg_key_t;

typedef void (*cfg_change_cb_t)(cfg_key_t key, void *ctx);

/* Maximum number of change listeners. */
#define CFG_MAX_LISTENERS 8

/*
 * Opens the namespace and loads all values. nvs_flash_init() must have run
 * (main owns it). Calling it again after success is a no-op returning ESP_OK.
 * If NVS cannot be opened the defaults are used in RAM, setters return the
 * NVS error, and the error is returned here as well; the device stays
 * usable.
 */
esp_err_t cfg_init(void);

/* Registers a listener. ESP_ERR_NO_MEM when CFG_MAX_LISTENERS are taken. */
esp_err_t cfg_on_change(cfg_change_cb_t cb, void *ctx);

/* --- Getters (copies; buffers sized with the CFG_*_MAX constants) -------- */

/* ssid / password may be NULL when not wanted. Returns true when an SSID is
 * configured. */
bool cfg_get_wifi(char ssid[CFG_SSID_MAX], char password[CFG_PASSWORD_MAX]);
void cfg_get_player_name(char out[CFG_PLAYER_NAME_MAX]);
void cfg_get_hostname(char out[CFG_HOSTNAME_MAX]);
/* Returns true and fills addr when an address is stored. */
bool cfg_get_speaker_addr(uint8_t addr[6]);
/* Empty string when none. */
void cfg_get_speaker_name(char out[CFG_SPEAKER_NAME_MAX]);
cfg_codec_t cfg_get_codec(void);
uint32_t cfg_get_output_delay_ms(void);
uint32_t cfg_get_ring_ms(void);
uint32_t cfg_get_volume(void);
cfg_transport_t cfg_get_transport(void);
/* KiB; 0 = the Sendspin library's default. */
uint32_t cfg_get_sendspin_buf_kb(void);
/* Whether servers without a pairing record may play (unpaired access). */
bool cfg_get_sendspin_guest(void);
/* Bluetooth hop set follows the Wi-Fi channel (bt_afh=auto). */
bool cfg_get_bt_afh_auto(void);
/* Ask for the master role on the audio link (bt_role=master or ask). */
bool cfg_get_bt_master(void);
cfg_bt_role_t cfg_get_bt_role(void);
/* "master", "ask", "any". */
const char *cfg_bt_role_name(cfg_bt_role_t role);
/* Sampling rate, 44100 or 48000. */
uint32_t cfg_get_rate(void);
/* Sample width, 16 or 24. */
uint32_t cfg_get_bits(void);
/* LDAC quality. */
cfg_ldac_q_t cfg_get_ldac_q(void);
/* Coexistence policy kept to the library's own scheme (coex=stock). */
bool cfg_get_coex_stock(void);
/* Highest rate offered to Sendspin. */
cfg_rate_max_t cfg_get_rate_max(void);
/* One rate offered, or every link rate. */
cfg_rate_mode_t cfg_get_rate_mode(void);
/* TCP port of the network console; 0 means the build's default. */
uint32_t cfg_get_netcon_port(void);
/* TCP port of the update trigger (components/ota); 0 means the build's default. */
uint32_t cfg_get_ota_port(void);
/* Wi-Fi channel the station may join; 0 means any. */
uint32_t cfg_get_wifi_ch(void);
/* The stored console settings (see "serial" and "netcon" above):
 * CFG_CONSOLE_OFF, CFG_CONSOLE_ON or CFG_CONSOLE_DEFAULT. */
uint32_t cfg_get_serial(void);
uint32_t cfg_get_netcon(void);
/* The consoles this start runs, from the two settings and the build. */
cfg_console_plan_t cfg_console_plan_now(void);
/* Before cfg_console_start(): this image starts the serial console whatever is stored (recovery). */
void cfg_console_serial_always(void);
/* ap = on (false: auto). */
bool cfg_get_ap_on(void);
/* The access point key into key (empty: open); returns true when one is set.
 * key may be NULL to ask only whether one is set. */
bool cfg_get_ap_key(char key[CFG_AP_KEY_MAX]);
/* AAC bit rate wanted in kbit/s; 0: auto. */
uint32_t cfg_get_aac_br_kbps(void);
/* SBC settings, packed (CFG_SBC_MODE(), CFG_SBC_SNR(), CFG_SBC_BP()). */
uint32_t cfg_get_sbc(void);

/* --- Setters: validate, write + commit, update cache, notify -----------
 * ESP_ERR_INVALID_ARG for a value that fails validation (nothing written),
 * an NVS error code if the write fails (cache unchanged). */

/* Sets both at once (one notification). password may be "" (open network). */
esp_err_t cfg_set_wifi(const char *ssid, const char *password);
/* Clears both. */
esp_err_t cfg_clear_wifi(void);
/* NULL or "" reverts to the MAC-derived default. */
esp_err_t cfg_set_player_name(const char *name);
/* NULL clears the stored address. */
esp_err_t cfg_set_speaker_addr(const uint8_t addr[6]);
/* NULL or "" clears the name. */
esp_err_t cfg_set_speaker_name(const char *name);
/* Sets address and name together (one notification); NULL / "" clear. The
 * console uses it so that choosing a speaker by name drops a stored address
 * of a previous speaker. */
esp_err_t cfg_set_speaker(const uint8_t addr[6], const char *name);
esp_err_t cfg_set_codec(cfg_codec_t codec);
esp_err_t cfg_set_output_delay_ms(uint32_t ms);
esp_err_t cfg_set_ring_ms(uint32_t ms);
/* Each change is a flash write: callers that follow a volume knob should
 * store the value once it has settled, not on every step. */
esp_err_t cfg_set_volume(uint32_t volume);
esp_err_t cfg_set_transport(cfg_transport_t transport);
/* 0, or CFG_SENDSPIN_BUF_MIN_KB..CFG_SENDSPIN_BUF_MAX_KB. */
esp_err_t cfg_set_sendspin_buf_kb(uint32_t kb);
esp_err_t cfg_set_sendspin_guest(bool on);
esp_err_t cfg_set_bt_afh_auto(bool on);
esp_err_t cfg_set_bt_role(cfg_bt_role_t role);
/* on: master, off: any. */
esp_err_t cfg_set_bt_master(bool on);
/* 44100 or 48000. A change restarts the Sendspin client and, on a live
 * Bluetooth link, reconnects it with endpoints at the new rate. */
esp_err_t cfg_set_rate(uint32_t hz);
/* 16 or 24. A change restarts the Sendspin client; the Bluetooth stream
 * restarts without renegotiation. */
esp_err_t cfg_set_bits(uint32_t bits);
/* Applies to a running LDAC stream without a reconnect. */
esp_err_t cfg_set_ldac_q(cfg_ldac_q_t q);
/* Applies at once in an image with the coexistence policy. */
esp_err_t cfg_set_coex_stock(bool stock);
/* A change of either renews the offer to Sendspin (a client restart when the
 * list changes) and the LDAC endpoint at the next Bluetooth disconnect. */
esp_err_t cfg_set_rate_max(cfg_rate_max_t m);
esp_err_t cfg_set_rate_mode(cfg_rate_mode_t m);
/* 0 (the build's default) or 1..65535. A change moves a running listener
 * to the new port and drops its client. */
esp_err_t cfg_set_netcon_port(uint32_t port);
/* 0 (any) or 1..13; the station reconnects under the new rule. */
esp_err_t cfg_set_wifi_ch(uint32_t ch);
esp_err_t cfg_set_serial(uint32_t v);
esp_err_t cfg_set_netcon(uint32_t v);
/* 0 (the build's default) or 1..65535; applied by the trigger's listener
 * when it next opens its port. */
esp_err_t cfg_set_ota_port(uint32_t port);
esp_err_t cfg_set_ap_on(bool on);
/* "" or NULL: open; otherwise cfg_ap_key_valid(). */
esp_err_t cfg_set_ap_key(const char *key);
/* 0 (auto) or CFG_AAC_BR_MIN_KBPS..CFG_AAC_BR_MAX_KBPS. */
esp_err_t cfg_set_aac_br_kbps(uint32_t kbps);
/* Packed with CFG_SBC_PACK(): mode 0..CFG_SBC_MODE_MAX, bitpool limit 0 or
 * CFG_SBC_BP_MIN..CFG_SBC_BP_MAX. */
esp_err_t cfg_set_sbc(uint32_t packed);
/* "MODE,ALLOC,BP" of a packed value, e.g. "dual,loudness,45". */
const char *cfg_sbc_text(uint32_t packed, char *out, size_t len);
/* Parses comma- or space-separated words (joint|stereo|dual, loudness|snr,
 * auto|2..53) over base: words not given keep base's value. */
bool cfg_sbc_parse(const char *text, uint32_t base, uint32_t *out);

/* Erases the namespace, reverts every value to its default, notifies
 * CFG_KEY_ALL. */
esp_err_t cfg_factory_reset(void);

/* --- Text interface used by the console ---------------------------------
 * Keys: wifi_ssid wifi_password name speaker_addr speaker_name codec delay
 * ring volume transport sendspin_buf sendspin_guest bt_afh bt_role rate bits
 * ldac_q coex rate_max rate_mode netcon_port ota_port ap ap_key aac_br sbc wifi_ch serial netcon (read-only: hostname). */

/* Space-separated list of the keys above, for help texts. */
const char *cfg_key_list(void);

/* What a failed store is, for a message: "no memory" when the store found
 * none (ESP_ERR_NO_MEM: nothing is wrong with the flash, and a later try
 * may succeed), "storage error" for any other failure. */
const char *cfg_store_fail_text(esp_err_t err);

/*
 * Sets one key from its text form. Empty values clear (wifi_ssid,
 * wifi_password, speaker_addr, speaker_name) or revert to the default
 * (name). On failure msg receives a one-line reason without a trailing
 * newline; on success msg receives the new value as "key=value" (the
 * password shown as <set>/<none>).
 * ESP_ERR_NOT_FOUND for an unknown key, ESP_ERR_INVALID_ARG for a bad
 * value, or the NVS error.
 */
esp_err_t cfg_set_by_key(const char *key, const char *value, char *msg, size_t msglen);

/* Formats one key as "key=value" (strings quoted with cfg_quote, the
 * password as <set>/<none>). ESP_ERR_NOT_FOUND for an unknown key. */
esp_err_t cfg_get_by_key(const char *key, char *out, size_t outlen);

/* All keys, "key=value" separated by single spaces, on one line. */
void cfg_format_all(char *out, size_t outlen);

/* --- Settings the page may change -----------------------------------------
 * From the same rows as the text interface; none of these reads or writes
 * the store. */

/* The key's own name when the page may change it, else NULL; *free_text:
 * the value is free text (it may hold any character the setting allows). */
const char *cfg_web_key(const char *key, bool *free_text);

/* Checks value as cfg_set_by_key would, without storing it, and writes its
 * canonical spelling into out. False when the key is unknown, the value is
 * refused, or the canonical text does not fit into cap bytes. */
bool cfg_canon_by_key(const char *key, const char *value, char *out, size_t cap);

/* The i-th word a key with a fixed set of words accepts, in value order;
 * NULL past the last one or for a key without words. */
const char *cfg_choice_by_key(const char *key, unsigned i);

#ifdef __cplusplus
}
#endif
