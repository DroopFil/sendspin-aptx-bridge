/* cfg_restart.c - see cfg_restart.h. The only place that calls
 * esp_restart() on purpose. */

#include "cfg_restart.h"

#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "cfg_restart";

#define MAX_GUARDS 2

static cfg_restart_guard_t s_guards[MAX_GUARDS];

esp_err_t cfg_restart_add_guard(cfg_restart_guard_t guard)
{
    for (int i = 0; i < MAX_GUARDS; i++) {
        if (s_guards[i] == guard) {
            return ESP_OK;
        }
        if (s_guards[i] == NULL) {
            s_guards[i] = guard;
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

esp_err_t cfg_restart(bool force)
{
    for (int i = 0; i < MAX_GUARDS && s_guards[i]; i++) {
        esp_err_t err = s_guards[i](force);
        if (err != ESP_OK && !force) {
            return err;
        }
    }
    ESP_LOGI(TAG, "restarting%s", force ? " (forced)" : "");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return ESP_OK;
}
