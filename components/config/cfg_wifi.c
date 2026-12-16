/* Wi-Fi station bring-up; see include/cfg_wifi.h. */

#include "cfg_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

#include "cfg_console.h"
#include "cfg_settings.h"
#include "cfg_wifi_pin.h"
#include "cfg_wifi_trial.h"

static const char *TAG = "cfg_wifi";

#define RETRY_FIRST_MS   1000
#define RETRY_MAX_MS     60000
/* Delay between dropping the old association and connecting with new
 * credentials, so the disconnect event of the old link arrives first. */
#define RECONFIG_DELAY_MS 500

/* With Bluetooth under software coexistence the radio is time-shared and
 * Wi-Fi must use modem sleep; switching power save off is not done then. */
#if CONFIG_BT_ENABLED && CONFIG_ESP_COEX_SW_COEXIST_ENABLE
#define PS_OFF_ALLOWED 0
#else
#define PS_OFF_ALLOWED 1
#endif

typedef struct {
    wifi_state_cb_t cb;
    void *ctx;
} state_cb_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static state_cb_t s_cbs[WIFI_MAX_STATE_CBS];

static bool s_started;              /* wifi_start_sta() done */
static volatile bool s_sta_started; /* WIFI_EVENT_STA_START seen */
static volatile bool s_configured;  /* an SSID is applied to the driver */
static volatile bool s_ready;
static volatile bool s_high_perf;
static volatile wifi_ps_type_t s_ps = WIFI_PS_MIN_MODEM;
static volatile uint32_t s_ip;      /* network byte order */
static volatile uint32_t s_disconnects;
static volatile uint8_t s_last_reason;
static uint32_t s_next_delay_ms = RETRY_FIRST_MS;

static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry_timer;

/* Channel pin (setting wifi_ch, cfg_wifi_pin.h): a scan of that channel
 * before each connection attempt picks the access point to join. */
#define PIN_SCAN_RECORDS 8
static cfg_wifi_pin_t s_pin;
static volatile bool s_pin_scanning;
static char s_scan_ssid[33];

#if CONFIG_BRIDGE_SETUP_AP
static esp_netif_t *s_ap_netif;
static volatile bool s_ap_on;
static volatile bool s_ap_open;
static volatile uint8_t s_ap_clients;
#endif

/* Trial of new credentials (cfg_wifi_trial.h). The state is under s_mux;
 * the credentials tried are kept only while the trial runs and are wiped
 * after the store or the return. Actions run on the task the kick wakes
 * (wifi_trial_run()), since the store writes NVS. */
#define TRIAL_TICK_MS  1000
#define TRIAL_START_MS 1500   /* the request that asked for it is answered before the station drops */
static cfg_wifi_trial_t s_trial;
static char s_tr_ssid[CFG_SSID_MAX];
static char s_tr_pass[CFG_PASSWORD_MAX];
static volatile cfg_wt_act_t s_tr_act;
static volatile bool s_tr_committing;   /* the store of the trial: the driver already holds it */
static volatile bool s_tr_loaded;       /* the driver holds the trial's network: its events count */
static volatile bool s_tr_load_due;
static void (*s_tr_kick)(void);
static esp_timer_handle_t s_tr_timer;

static bool trial_running(void)
{
    portENTER_CRITICAL(&s_mux);
    const bool r = cfg_wifi_trial_running(&s_trial);
    portEXIT_CRITICAL(&s_mux);
    return r && s_tr_loaded;
}

static void trial_pending(cfg_wt_act_t a)
{
    if (a == CFG_WT_ACT_NONE) {
        return;
    }
    s_tr_act = a;
    if (s_tr_kick != NULL) {
        s_tr_kick();
    }
}

/* ------------------------------------------------------------------------ */

static void notify(bool up)
{
    state_cb_t copy[WIFI_MAX_STATE_CBS];
    taskENTER_CRITICAL(&s_mux);
    memcpy(copy, s_cbs, sizeof(copy));
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < WIFI_MAX_STATE_CBS; ++i) {
        if (copy[i].cb) {
            copy[i].cb(up, copy[i].ctx);
        }
    }
}

esp_err_t wifi_register_state_cb(wifi_state_cb_t cb, void *ctx)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < WIFI_MAX_STATE_CBS; ++i) {
        if (s_cbs[i].cb == NULL) {
            s_cbs[i].cb = cb;
            s_cbs[i].ctx = ctx;
            err = ESP_OK;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return err;
}

static void apply_ps(void)
{
    wifi_ps_type_t ps = WIFI_PS_MIN_MODEM;
#if PS_OFF_ALLOWED
    if (s_high_perf) {
        ps = WIFI_PS_NONE;
    }
#endif
    esp_err_t err = esp_wifi_set_ps(ps);
    if (err == ESP_OK) {
        s_ps = ps;
    } else {
        ESP_LOGW(TAG, "set power save %d: %s", (int)ps, esp_err_to_name(err));
    }
}

esp_err_t wifi_set_high_performance(bool on)
{
    s_high_perf = on;
    if (!s_started) {
        return ESP_OK;
    }
    apply_ps();
    return ESP_OK;
}

bool wifi_is_ready(void)
{
    return s_ready;
}

/* Arms the reconnect timer unless it is already armed. */
static void schedule_connect(uint32_t delay_ms)
{
    if (!s_configured || esp_timer_is_active(s_retry_timer)) {
        return;
    }
    esp_timer_start_once(s_retry_timer, (uint64_t)delay_ms * 1000);
}

static void schedule_retry(void)
{
    uint32_t delay = s_next_delay_ms;
    s_next_delay_ms = delay * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : delay * 2;
#if CONFIG_BRIDGE_SETUP_AP
    if (s_ap_on && !trial_running()) {   /* a trial runs against its bound */
        delay = WIFI_AP_STA_RETRY_MS;
    }
#endif
    if (s_configured && !esp_timer_is_active(s_retry_timer)) {
        ESP_LOGI(TAG, "reconnecting in %lu ms", (unsigned long)delay);
    }
    schedule_connect(delay);
}

/* Sets the access point the next connection goes to (NULL: whichever the
 * driver's own scan picks), keeping the stored credentials in the driver. */
static void set_target(const uint8_t *bssid, uint8_t channel)
{
    wifi_config_t wc;
    if (esp_wifi_get_config(WIFI_IF_STA, &wc) != ESP_OK) {
        return;
    }
    wc.sta.bssid_set = bssid != NULL;
    if (bssid != NULL) {
        memcpy(wc.sta.bssid, bssid, sizeof(wc.sta.bssid));
    } else {
        memset(wc.sta.bssid, 0, sizeof(wc.sta.bssid));
    }
    wc.sta.channel = channel;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "set target: %s", esp_err_to_name(err));
    }
}

/* With a channel pinned, scans that channel for the network; the
 * connection follows when the scan is done. false: no pin in force, or the
 * scan could not start. */
static bool pin_scan_start(void)
{
    uint8_t ch = (uint8_t)cfg_get_wifi_ch();
    if (!cfg_wifi_pin_active(&s_pin, ch)) {
        return false;
    }
    char pass[CFG_PASSWORD_MAX];
    char ssid[CFG_SSID_MAX];
    cfg_get_wifi(ssid, pass);
    memset(pass, 0, sizeof(pass));
    snprintf(s_scan_ssid, sizeof(s_scan_ssid), "%s", ssid);
    wifi_scan_config_t sc;
    memset(&sc, 0, sizeof(sc));
    sc.ssid = (uint8_t *)s_scan_ssid;
    sc.channel = ch;
    s_pin_scanning = true;
    esp_err_t err = esp_wifi_scan_start(&sc, false);
    if (err != ESP_OK) {
        s_pin_scanning = false;
        ESP_LOGW(TAG, "scan of channel %u: %s", ch, esp_err_to_name(err));
        return false;
    }
    return true;
}

static void on_pin_scan_done(void)
{
    s_pin_scanning = false;
    uint8_t ch = (uint8_t)cfg_get_wifi_ch();
    uint16_t n = PIN_SCAN_RECORDS;
    wifi_ap_record_t *r = malloc(n * sizeof(*r));
    const esp_err_t rerr = r == NULL ? ESP_ERR_NO_MEM : esp_wifi_scan_get_ap_records(&n, r);
    if (rerr != ESP_OK) {
        /* Counted as a scan without the network, so that the fall-back to
         * any channel still comes; the log names the real cause. */
        ESP_LOGW(TAG, "scan of channel %u: results not read: %s", ch, esp_err_to_name(rerr));
        (void)esp_wifi_clear_ap_list();
        n = 0;
    }
    uint8_t chans[PIN_SCAN_RECORDS];
    int8_t rssi[PIN_SCAN_RECORDS];
    for (uint16_t i = 0; i < n; i++) {
        bool same = strncmp((const char *)r[i].ssid, s_scan_ssid, sizeof(r[i].ssid)) == 0;
        chans[i] = same ? r[i].primary : 0;   /* another network: never on the pinned channel */
        rssi[i] = r[i].rssi;
    }
    int k = cfg_wifi_pin_pick(chans, rssi, n, ch);
    esp_err_t err = ESP_OK;
    if (k >= 0) {
        ESP_LOGI(TAG, "channel %u: joining the access point at rssi %d", ch, r[k].rssi);
        set_target(r[k].bssid, r[k].primary);
        err = esp_wifi_connect();
    } else if (cfg_wifi_pin_miss(&s_pin)) {
        ESP_LOGW(TAG, "no access point of the network on channel %u after %u scans: joining on any channel", ch,
                 (unsigned)CFG_WIFI_PIN_SCANS);
        set_target(NULL, 0);
        err = esp_wifi_connect();
    } else {
        ESP_LOGI(TAG, "no access point of the network on channel %u (scan %u of %u)", ch, (unsigned)s_pin.misses,
                 (unsigned)CFG_WIFI_PIN_SCANS);
        schedule_retry();
    }
    free(r);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
        schedule_retry();
    }
}

static void on_retry_timer(void *arg)
{
    if (!s_configured) {
        return;
    }
    /* A trial was asked for by the user, who was told that the page and an
     * access point client lose their link meanwhile; it ignores the channel
     * pin (that applies to the stored network). */
    const bool trial = trial_running();
#if CONFIG_BRIDGE_SETUP_AP
    /* A connection attempt scans every channel; an AP client would lose
     * its link meanwhile. Try again later instead. */
    if (!trial && s_ap_on && s_ap_clients > 0) {
        esp_timer_start_once(s_retry_timer, (uint64_t)WIFI_AP_STA_RETRY_MS * 1000);
        return;
    }
#endif
    if (!trial && pin_scan_start()) {
        return;
    }
    if (cfg_get_wifi_ch() != 0) {
        set_target(NULL, 0);   /* the pin gave way: any channel */
    }
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) {
        /* No disconnect event follows a refused request: keep retrying. */
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
        schedule_retry();
    }
}

static void apply_hostname(void)
{
    char host[CFG_HOSTNAME_MAX];
    cfg_get_hostname(host);
    esp_err_t err = esp_netif_set_hostname(s_netif, host);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "hostname '%s': %s", host, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "hostname %s", host);
    }
}

/* Loads credentials into the driver (configured: an SSID is given). With
 * reconnect set, drops the current association and connects with them. */
static void load_credentials(const char *ssid, char pass[CFG_PASSWORD_MAX], bool configured, bool reconnect);

/* Loads the stored credentials into the driver. */
static void apply_credentials(bool reconnect)
{
    char ssid[CFG_SSID_MAX];
    char pass[CFG_PASSWORD_MAX];
    bool configured = cfg_get_wifi(ssid, pass);
    load_credentials(ssid, pass, configured, reconnect);
}

static void load_credentials(const char *ssid, char pass[CFG_PASSWORD_MAX], bool configured, bool reconnect)
{
    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));

    memcpy(wc.sta.ssid, ssid, strlen(ssid));
    memcpy(wc.sta.password, pass, strlen(pass));
    /* WPA2 or better when a password is set; WPA3-SAE with either PWE
     * method. Scan timing stays at its defaults, which the coexistence
     * scheduler expects while Bluetooth is active.
     *
     * Where several access points carry the network, connect to the
     * strongest: the default fast scan takes the first one it finds on the
     * lowest channel, which may be far weaker. A weak link transmits at a
     * low rate and retries often, so the same audio stream takes many times
     * the air time, which the Bluetooth audio link sharing the radio loses.
     * The full scan runs only when (re)connecting. */
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wc.sta.pmf_cfg.required = false;
    memset(pass, 0, CFG_PASSWORD_MAX);

    esp_timer_stop(s_retry_timer);
    s_next_delay_ms = RETRY_FIRST_MS;
    s_configured = false;
    if (reconnect && s_sta_started) {
        esp_wifi_disconnect();
    }
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set config: %s", esp_err_to_name(err));
        return;
    }
    s_configured = configured;
    if (!configured) {
        ESP_LOGW(TAG, "no Wi-Fi credentials stored; set them on the console: wifi <ssid> <password>");
        return;
    }
    ESP_LOGI(TAG, "network \"%s\"", ssid);
    if (reconnect && s_sta_started) {
        schedule_connect(RECONFIG_DELAY_MS);
    }
}

static void on_cfg_change(cfg_key_t key, void *ctx)
{
    if (key == CFG_KEY_WIFI_CH) {
        cfg_wifi_pin_reset(&s_pin);
    }
    if (key == CFG_KEY_WIFI && s_tr_committing) {
        return;   /* the trial's store: the driver holds these credentials and has an address */
    }
    if (key == CFG_KEY_WIFI || key == CFG_KEY_WIFI_CH || key == CFG_KEY_ALL) {
        apply_credentials(true);
    }
    if (key == CFG_KEY_PLAYER_NAME || key == CFG_KEY_ALL) {
        apply_hostname();
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    switch (id) {
    case WIFI_EVENT_STA_START:
        s_sta_started = true;
        apply_ps();
        if (s_configured) {
            on_retry_timer(NULL);
        }
        break;
    case WIFI_EVENT_SCAN_DONE:
        if (s_pin_scanning) {
            on_pin_scan_done();
        }
        break;
    case WIFI_EVENT_STA_STOP:
        s_sta_started = false;
        break;
    case WIFI_EVENT_STA_CONNECTED: {
        const wifi_event_sta_connected_t *e = data;
        ESP_LOGI(TAG, "associated, channel %u", e->channel);
        if (e->channel == cfg_get_wifi_ch()) {
            cfg_wifi_pin_reset(&s_pin);
        }
        break;
    }
#if CONFIG_BRIDGE_SETUP_AP
    case WIFI_EVENT_AP_STACONNECTED:
        if (s_ap_clients < UINT8_MAX) {
            s_ap_clients++;
        }
        ESP_LOGI(TAG, "access point: client joined (%u)", s_ap_clients);
        break;
    case WIFI_EVENT_AP_STADISCONNECTED:
        if (s_ap_clients > 0) {
            s_ap_clients--;
        }
        ESP_LOGI(TAG, "access point: client left (%u)", s_ap_clients);
        break;
#endif
    case WIFI_EVENT_STA_DISCONNECTED: {
        const wifi_event_sta_disconnected_t *e = data;
        bool was_ready = s_ready;
        s_ready = false;
        s_ip = 0;
        s_disconnects++;
        s_last_reason = e->reason;
        ESP_LOGW(TAG, "disconnected, reason %u, rssi %d", e->reason, e->rssi);
        if (was_ready) {
            notify(false);
        }
        if (s_tr_loaded) {
            portENTER_CRITICAL(&s_mux);
            const cfg_wt_act_t a = cfg_wifi_trial_disconnected(&s_trial, e->reason);
            portEXIT_CRITICAL(&s_mux);
            trial_pending(a);
        }
        schedule_retry();
        break;
    }
    default:
        break;
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        s_ip = e->ip_info.ip.addr;
        s_next_delay_ms = RETRY_FIRST_MS;
        s_ready = true;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&e->ip_info.ip));
        if (s_tr_loaded) {
            portENTER_CRITICAL(&s_mux);
            const cfg_wt_act_t a = cfg_wifi_trial_got_ip(&s_trial, e->ip_info.ip.addr);
            portEXIT_CRITICAL(&s_mux);
            trial_pending(a);
        }
        notify(true);
    } else if (id == IP_EVENT_STA_LOST_IP) {
        bool was_ready = s_ready;
        s_ready = false;
        s_ip = 0;
        if (was_ready) {
            notify(false);
        }
    }
}

void wifi_get_link_info(wifi_link_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->ready = s_ready;
    out->configured = s_configured;
    out->ip = s_ip;
    out->reconnects = s_disconnects;
    out->last_reason = s_last_reason;
    if (s_ready) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out->rssi = ap.rssi;
            out->channel = ap.primary;
        }
    }
}

void wifi_get_link_flags(bool *configured, bool *ready)
{
    *configured = s_configured;
    *ready = s_ready;
}

static void status_fn(char *buf, size_t len, void *ctx)
{
    wifi_link_info_t li;
    wifi_get_link_info(&li);
    const char *ps = s_ps == WIFI_PS_NONE ? "none" : s_ps == WIFI_PS_MAX_MODEM ? "max_modem" : "min_modem";
    int n;
    if (!li.configured) {
        n = snprintf(buf, len, "wifi=unconfigured");
    } else if (li.ready) {
        esp_ip4_addr_t ip = { .addr = li.ip };
        uint32_t pin = cfg_get_wifi_ch();
        n = snprintf(buf, len, "wifi=up ip=" IPSTR " rssi=%d ch=%u wifi_ch=%lu%s ps=%s disconnects=%lu",
                     IP2STR(&ip), li.rssi, li.channel, (unsigned long)pin, pin && s_pin.gave_way ? "(any)" : "",
                     ps, (unsigned long)li.reconnects);
    } else {
        n = snprintf(buf, len, "wifi=down last_reason=%u disconnects=%lu",
                     li.last_reason, (unsigned long)li.reconnects);
    }
#if CONFIG_BRIDGE_SETUP_AP
    if (s_ap_on && n >= 0 && (size_t)n < len) {
        snprintf(buf + n, len - (size_t)n, " ap=on ap_auth=%s ap_clients=%u", s_ap_open ? "open" : "wpa2",
                 s_ap_clients);
    }
#else
    (void)n;
#endif
}

esp_err_t wifi_start_sta(void)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "netif init: %s", esp_err_to_name(err));
        return err;
    }
    s_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (s_netif == NULL) {
        s_netif = esp_netif_create_default_wifi_sta();
    }
    if (s_netif == NULL) {
        return ESP_FAIL;
    }

    wifi_init_config_t wic = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wic);
    bool reused = err == ESP_ERR_INVALID_STATE;
    if (reused) {
        ESP_LOGW(TAG, "Wi-Fi driver already initialised, reusing it");
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi init: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi setup: %s", esp_err_to_name(err));
        return err;
    }

    const esp_timer_create_args_t targs = {
        .callback = on_retry_timer,
        .name = "wifi_retry",
    };
    err = esp_timer_create(&targs, &s_retry_timer);
    if (err == ESP_OK) {
        err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip_event, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_ip_event, NULL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "event setup: %s", esp_err_to_name(err));
        return err;
    }

    apply_hostname();
    apply_credentials(false);
    cfg_on_change(on_cfg_change, NULL);
    cfg_status_register(status_fn, NULL);
    s_started = true;

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi start: %s", esp_err_to_name(err));
        return err;
    }
    if (reused && !s_sta_started) {
        /* A driver started earlier sends no second STA_START. */
        s_sta_started = true;
        if (s_configured) {
            on_retry_timer(NULL);
        }
    }
    /* Also applied at STA_START; set here so the mode is right from the
     * first association even if the driver was started before. */
    apply_ps();
#if !PS_OFF_ALLOWED
    ESP_LOGI(TAG, "power save: modem sleep (required with Bluetooth coexistence)");
#endif
    return ESP_OK;
}

/* ------------------------------------------------------------------------ */
/* Trial of new credentials */

static void on_trial_tick(void *arg)
{
    (void)arg;
    if (!s_tr_loaded) {
        s_tr_load_due = true;   /* time to load the trial's network; asked again until it is */
        if (s_tr_kick != NULL) {
            s_tr_kick();
        }
        return;
    }
    portENTER_CRITICAL(&s_mux);
    const cfg_wt_act_t a = cfg_wifi_trial_tick(&s_trial, TRIAL_TICK_MS);
    portEXIT_CRITICAL(&s_mux);
    if (a != CFG_WT_ACT_NONE) {
        trial_pending(a);
    } else if (s_tr_act != CFG_WT_ACT_NONE && s_tr_kick != NULL) {
        s_tr_kick();   /* an earlier request may have found the task's queue full */
    }
}

static void trial_wipe(void)
{
    if (s_tr_timer != NULL) {
        esp_timer_stop(s_tr_timer);
    }
    s_tr_loaded = false;
    s_tr_load_due = false;
    memset(s_tr_ssid, 0, sizeof(s_tr_ssid));
    memset(s_tr_pass, 0, sizeof(s_tr_pass));
}

void wifi_trial_set_kick(void (*kick)(void))
{
    s_tr_kick = kick;
}

esp_err_t wifi_trial_start(const char *ssid, const char *password)
{
    if (password == NULL) {
        password = "";
    }
    if (!cfg_ssid_valid(ssid) || !cfg_password_valid(password)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started || s_tr_kick == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_tr_timer == NULL) {
        const esp_timer_create_args_t a = { .callback = on_trial_tick, .name = "wifi_trial" };
        if (esp_timer_create(&a, &s_tr_timer) != ESP_OK) {
            return ESP_ERR_NO_MEM;
        }
    }
    portENTER_CRITICAL(&s_mux);
    const bool ok = cfg_wifi_trial_begin(&s_trial, ssid);
    portEXIT_CRITICAL(&s_mux);
    if (!ok) {
        return ESP_ERR_INVALID_STATE;
    }
    s_tr_act = CFG_WT_ACT_NONE;
    s_tr_loaded = false;
    s_tr_load_due = false;
    snprintf(s_tr_ssid, sizeof(s_tr_ssid), "%s", ssid);
    snprintf(s_tr_pass, sizeof(s_tr_pass), "%s", password);
    esp_timer_stop(s_tr_timer);
    esp_timer_start_periodic(s_tr_timer, (uint64_t)TRIAL_START_MS * 1000);
    return ESP_OK;
}

void wifi_trial_run(void)
{
    if (s_tr_load_due && !s_tr_loaded) {
        s_tr_load_due = false;
        ESP_LOGI(TAG, "trying network \"%s\" for up to %u s; the stored one stays until it gives an address",
                 s_tr_ssid, (unsigned)(CFG_WIFI_TRIAL_MS / 1000));
        char pass[CFG_PASSWORD_MAX];
        memcpy(pass, s_tr_pass, sizeof(pass));
        s_tr_loaded = true;
        esp_timer_stop(s_tr_timer);
        load_credentials(s_tr_ssid, pass, true, true);   /* wipes pass */
        esp_timer_start_periodic(s_tr_timer, (uint64_t)TRIAL_TICK_MS * 1000);
    }
    const cfg_wt_act_t a = s_tr_act;
    s_tr_act = CFG_WT_ACT_NONE;
    if (a == CFG_WT_ACT_COMMIT) {
        s_tr_committing = true;
        const esp_err_t err = cfg_set_wifi(s_tr_ssid, s_tr_pass);
        s_tr_committing = false;
        portENTER_CRITICAL(&s_mux);
        const cfg_wt_act_t next = cfg_wifi_trial_stored(&s_trial, err == ESP_OK);
        portEXIT_CRITICAL(&s_mux);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "network \"%s\" stored as the one to use", s_tr_ssid);
        } else {
            ESP_LOGE(TAG, "network \"%s\" joined but not stored: %s", s_tr_ssid, esp_err_to_name(err));
        }
        trial_wipe();
        if (next == CFG_WT_ACT_RESTORE) {
            apply_credentials(true);
        }
    } else if (a == CFG_WT_ACT_RESTORE) {
        cfg_wifi_trial_t t;
        wifi_trial_get(&t);
        ESP_LOGW(TAG, "network \"%s\" not taken (%s); back to the stored network", s_tr_ssid,
                 cfg_wifi_trial_why_text(t.why));
        trial_wipe();
        apply_credentials(true);
    }
}

void wifi_trial_get(cfg_wifi_trial_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_trial;
    portEXIT_CRITICAL(&s_mux);
}

/* ------------------------------------------------------------------------ */
/* Soft-AP (recovery image only) */

#if CONFIG_BRIDGE_SETUP_AP

esp_err_t wifi_start_ap(const char *ssid, const char *password)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t ssid_len = ssid ? strlen(ssid) : 0;
    size_t pass_len = password ? strlen(password) : 0;
    if (ssid_len == 0 || ssid_len > 32 || (pass_len != 0 && (pass_len < 8 || pass_len > 63))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ap_netif == NULL) {
        s_ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    }
    if (s_ap_netif == NULL) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }
    if (s_ap_netif == NULL) {
        return ESP_FAIL;
    }

    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    memcpy(wc.ap.ssid, ssid, ssid_len);
    wc.ap.ssid_len = (uint8_t)ssid_len;
    memcpy(wc.ap.password, password, pass_len);
    wc.ap.channel = WIFI_AP_CHANNEL;
    wc.ap.authmode = pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.ap.max_connection = WIFI_AP_MAX_CLIENTS;
    wc.ap.pmf_cfg.required = false;

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    }
    memset(&wc, 0, sizeof(wc));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "access point: %s", esp_err_to_name(err));
        return err;
    }
    if (!s_ap_on) {
        s_ap_clients = 0;
    }
    s_ap_on = true;
    s_ap_open = pass_len == 0;
    ESP_LOGI(TAG, "access point \"%s\" on (%s)", ssid, s_ap_open ? "open" : "WPA2");
    return ESP_OK;
}

esp_err_t wifi_stop_ap(void)
{
    if (!s_ap_on) {
        return ESP_OK;
    }
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "access point off: %s", esp_err_to_name(err));
        return err;
    }
    s_ap_on = false;
    s_ap_clients = 0;
    ESP_LOGI(TAG, "access point off");
    /* Back to the normal back-off, starting short. */
    s_next_delay_ms = RETRY_FIRST_MS;
    if (s_configured && s_sta_started && !s_ready) {
        esp_timer_stop(s_retry_timer);
        schedule_connect(RETRY_FIRST_MS);
    }
    return ESP_OK;
}

void wifi_get_ap_flags(bool *on, unsigned *clients)
{
    *on = s_ap_on;
    *clients = (unsigned)s_ap_clients;
}

void wifi_get_ap_info(wifi_ap_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->on = s_ap_on;
    out->clients = s_ap_clients;
    esp_netif_ip_info_t ip;
    if (s_ap_on && s_ap_netif != NULL && esp_netif_get_ip_info(s_ap_netif, &ip) == ESP_OK) {
        out->ip = ip.ip.addr;
    }
}

#endif /* CONFIG_BRIDGE_SETUP_AP */
