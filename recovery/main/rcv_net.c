/* rcv_net.c - see rcv_net.h. */

#include "rcv_net.h"

#include "esp_log.h"
#include "esp_netif.h"

#include "cfg_ap.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "rcv_status.h"

static const char *TAG = "rcv_net";

static void on_wifi(bool up, void *ctx)
{
    (void)ctx;
    if (up) {
        wifi_link_info_t li;
        wifi_get_link_info(&li);
        esp_ip4_addr_t ip = { .addr = li.ip };
        ESP_LOGI(TAG, "station: http://" IPSTR "/", IP2STR(&ip));
    }
}

esp_err_t rcv_net_start(void)
{
    esp_err_t err = wifi_start_sta();
    if (err != ESP_OK) {
        return err;
    }
    /* No Bluetooth here: power save off answers the page without the
     * delay of the access point's beacon interval. */
    wifi_set_high_performance(true);
    wifi_register_state_cb(on_wifi, NULL);

    char host[CFG_HOSTNAME_MAX], ssid[33];
    cfg_get_hostname(host);
    cfg_ap_ssid(host, ssid);
    rcv_status_set_ap_ssid(ssid);
    return cfg_ap_start();
}
