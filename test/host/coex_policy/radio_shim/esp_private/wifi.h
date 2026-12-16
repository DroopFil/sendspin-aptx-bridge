/* Host shim of the parts of ESP-IDF's private Wi-Fi header that
 * coex_policy_radio.c uses. */
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef enum {
    WIFI_IF_STA = 0,
    WIFI_IF_AP = 1,
} wifi_interface_t;
typedef esp_err_t (*wifi_rxcb_t)(void *buffer, uint16_t len, void *eb);
void esp_wifi_internal_free_rx_buffer(void *buffer);
