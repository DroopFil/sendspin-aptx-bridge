/* cfg_ap.c - the device side of cfg_ap.h: a 1 s check in the esp_timer task. */

#include "cfg_ap.h"

#include <string.h>

#include "sdkconfig.h"

#if CONFIG_BRIDGE_SETUP_AP

#include "esp_log.h"
#include "esp_timer.h"

#include "cfg_settings.h"
#include "cfg_wifi.h"

static const char *TAG = "ap";

static esp_timer_handle_t s_tick;
static cfg_ap_state_t s_st;
static volatile bool s_streaming;
static volatile bool s_reapply;     /* ap or ap_key changed */
static volatile bool s_protected;

static esp_err_t start_ap(cfg_ap_why_t why)
{
    char host[CFG_HOSTNAME_MAX], ssid[33], key[CFG_AP_KEY_MAX];
    cfg_get_hostname(host);
    cfg_ap_ssid(host, ssid);
    const bool prot = cfg_get_ap_key(key);
    esp_err_t err = wifi_start_ap(ssid, key);
    memset(key, 0, sizeof(key));
    if (err == ESP_OK) {
        s_protected = prot;
        ESP_LOGI(TAG, "up (%s): \"%s\", %s, address 192.168.4.1", cfg_ap_why_text(why), ssid,
                 prot ? "WPA2 (ap_key)" : "open (ap_key not set)");
    } else {
        ESP_LOGE(TAG, "cannot start: %s", esp_err_to_name(err));
    }
    return err;
}

static void on_tick(void *arg)
{
    (void)arg;
    wifi_link_info_t li;
    wifi_ap_info_t ai;
    wifi_get_link_info(&li);
    wifi_get_ap_info(&ai);
    cfg_ap_in_t in = {
        .forced = cfg_get_ap_on(), .configured = li.configured, .sta_ready = li.ready,
        .streaming = s_streaming, .ap_on = ai.on, .clients = ai.clients,
    };
    const bool reapply = s_reapply;
    s_reapply = false;
    cfg_ap_why_t why;
    switch (cfg_ap_step(&s_st, &in, CFG_AP_TICK_MS, &why)) {
    case CFG_AP_START:
        (void)start_ap(why);
        break;
    case CFG_AP_STOP:
        if (wifi_stop_ap() == ESP_OK) {
            ESP_LOGI(TAG, "down (%s)", cfg_ap_why_text(why));
        }
        break;
    case CFG_AP_KEEP:
        /* A new key or name takes effect at once, but only on an access
         * point that stays up: restarting one that the same change takes
         * down would only drop its clients twice. */
        if (reapply && ai.on) {
            (void)start_ap(CFG_AP_WHY_SETTINGS);
        }
        break;
    }
}

static void on_cfg(cfg_key_t key, void *ctx)
{
    (void)ctx;
    if (key == CFG_KEY_AP || key == CFG_KEY_PLAYER_NAME || key == CFG_KEY_ALL) {
        s_reapply = true;
    }
}

esp_err_t cfg_ap_start(void)
{
    if (s_tick != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    cfg_ap_init(&s_st);
    cfg_on_change(on_cfg, NULL);
    const esp_timer_create_args_t args = { .callback = on_tick, .name = "cfg_ap" };
    esp_err_t err = esp_timer_create(&args, &s_tick);
    if (err == ESP_OK) {
        err = esp_timer_start_periodic(s_tick, (uint64_t)CFG_AP_TICK_MS * 1000);
    }
    return err;
}

void cfg_ap_set_streaming(bool on)
{
    s_streaming = on;
}

bool cfg_ap_running(void)
{
    bool on;
    unsigned clients;
    wifi_get_ap_flags(&on, &clients);   /* no interface query: also polled by the player's main loop */
    return on;
}

bool cfg_ap_protected(void)
{
    return cfg_ap_running() && s_protected;
}

#else /* no soft-AP support in this image */

esp_err_t cfg_ap_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

void cfg_ap_set_streaming(bool on)
{
    (void)on;
}

bool cfg_ap_running(void)
{
    return false;
}

bool cfg_ap_protected(void)
{
    return false;
}

#endif
