/*
 * Recovery image, in the recovery slot (ota_1) of layout B. The bootloader
 * starts it when otadata selects it (the application asked for it), when
 * the application did not confirm itself after an install (its entry
 * ABORTED or INVALID, the stock rollback), or when the application slot
 * holds no valid image (rcv_start.h).
 *
 * Start-up: confirm itself first (esp_ota_mark_app_valid_cancel_rollback):
 * its own otadata entry must never turn ABORTED, or an application that
 * later fails to confirm would have nothing to fall back to. Then NVS
 * (never erased here), the reason, and serving: settings from NVS, station
 * or access point (rcv_net.h), the page with the upload form (rcv_http.h),
 * and the serial console with the prompt "recovery>".
 *
 * Boot line, read by tests: "recovery: app <valid|invalid> state <state>
 * -> serve (<reason>)".
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_flash_partitions.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "cfg_console.h"
#include "cfg_settings.h"
#include "ota_dev.h"
#include "rcv_http.h"
#include "rcv_key.h"
#include "rcv_net.h"
#include "rcv_start.h"
#include "rcv_status.h"
#include "rcv_update.h"

static const char *TAG = "recovery";

static const char *state_name(esp_err_t err, esp_ota_img_states_t st)
{
    if (err == ESP_ERR_NOT_FOUND) {
        return "blank";
    }
    if (err != ESP_OK) {
        return esp_err_to_name(err);
    }
    switch (st) {
    case ESP_OTA_IMG_NEW: return "NEW";
    case ESP_OTA_IMG_PENDING_VERIFY: return "PENDING_VERIFY";
    case ESP_OTA_IMG_VALID: return "VALID";
    case ESP_OTA_IMG_INVALID: return "INVALID";
    case ESP_OTA_IMG_ABORTED: return "ABORTED";
    case ESP_OTA_IMG_UNDEFINED: return "UNDEFINED";
    default: return "?";
    }
}

/* --- Console ---------------------------------------------------------------------------- */

static void recovery_status(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    rcv_status_t st;
    rcv_status_get(&st);
    snprintf(buf, len, "recovery=%s reason=%s app=%s", st.recovery_version, rcv_reason_name(st.reason),
             st.app_valid ? (st.app_version[0] ? st.app_version : "valid") : "none");
}

static int cmd_ota(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "status") == 0) {
        rcv_status_t st;
        rcv_status_get(&st);
        cfg_console_reply(true, "image=recovery recovery=%s app=%s reason=%s mode=%s ip=%s ap_ip=%s last=%s "
                          "phase=%s done=%u total=%u",
                          st.recovery_version,
                          st.app_valid ? (st.app_version[0] ? st.app_version : "valid") : "none",
                          rcv_reason_name(st.reason), rcv_status_mode(&st), st.sta_ip[0] ? st.sta_ip : "-",
                          st.ap_ip[0] ? st.ap_ip : "-", st.last[0] ? st.last : "-", rcv_phase_name(st.phase),
                          (unsigned)st.done, (unsigned)st.total);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "key") == 0) {
        /* Whether one is stored, never the key itself. */
        cfg_console_reply(true, "ota_key=%s",
                          rcv_key_get() ? "<set>" : "<none> (set it in the application: its page or \"ota key <key>\")");
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "boot-app") == 0) {
        esp_err_t err = rcv_update_boot_app();
        cfg_console_reply(err == ESP_OK, err == ESP_OK                ? "starting the application"
                                         : err == ESP_ERR_NOT_FOUND ? "no valid application installed"
                                         : err == ESP_ERR_NO_MEM    ? "no memory to start the application now; try again"
                                                                    : "busy");
        return 0;
    }
    cfg_console_reply(false, "usage: ota status|key|boot-app");
    return 0;
}

static const esp_console_cmd_t s_ota_cmd = {
    .command = "ota",
    .help = "Recovery state, whether the access key of the page is set, start the application",
    .hint = "status|key|boot-app",
    .func = cmd_ota,
};

/* --- Serving ---------------------------------------------------------------------------- */

static void serve(rcv_reason_t reason, const esp_partition_t *app, bool app_valid)
{
    rcv_status_init(reason, app, app_valid);
    char last[OTA_LAST_MAX];
    ota_dev_last_load(last, sizeof(last));
    if (last[0]) {
        rcv_status_set_last(last);
    }
    ESP_LOGI(TAG, "serving: %s", rcv_reason_text(reason));

    esp_err_t err = rcv_net_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "network: %s", esp_err_to_name(err));
    }
    err = rcv_http_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "http: %s", esp_err_to_name(err));
    }
    cfg_console_register(&s_ota_cmd);
    cfg_status_register(recovery_status, NULL);
    /* The serial console is the way in when the network is not: never switched off here. */
    cfg_console_serial_always();
    err = cfg_console_start("recovery>");
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console: %s", esp_err_to_name(err));
    }
    rcv_update_start_retry(reason, app_valid);
}

static rcv_app_state_t app_state(esp_err_t err, esp_ota_img_states_t st)
{
    if (err != ESP_OK) {
        return RCV_APP_STATE_NONE;
    }
    switch (st) {
    case ESP_OTA_IMG_NEW: return RCV_APP_STATE_NEW;
    case ESP_OTA_IMG_PENDING_VERIFY: return RCV_APP_STATE_PENDING;
    case ESP_OTA_IMG_VALID: return RCV_APP_STATE_VALID;
    case ESP_OTA_IMG_INVALID: return RCV_APP_STATE_INVALID;
    case ESP_OTA_IMG_ABORTED: return RCV_APP_STATE_ABORTED;
    default: return RCV_APP_STATE_NONE;
    }
}

static esp_err_t job_check_app(void *arg)
{
    const esp_partition_t *app = arg;
    const esp_partition_pos_t pos = { .offset = app->address, .size = app->size };
    esp_image_metadata_t meta;
    return esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &meta);
}

void app_main(void)
{
#if CONFIG_LOG_DEFAULT_LEVEL < 3
    /* With a lower log level ESP-IDF's info lines are compiled out; this
     * image's own components keep theirs (tools/cmake/log_level.cmake), and
     * this lets them through. */
    esp_log_level_set("*", ESP_LOG_INFO);
#endif
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "recovery %s (%s)", desc->version, desc->project_name);

    /* Confirm this image before anything else (see the top of this file).
     * Only when its own entry is the one waiting: the stock call marks the
     * active entry, which is the application's when the bootloader came
     * here only because the application slot did not validate. */
    esp_ota_img_states_t own = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &own) == ESP_OK &&
        own == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t verr = esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "recovery slot confirmed: %s", esp_err_to_name(verr));
    }

    /* NVS is never erased here: it holds the settings and the bond of the
     * application. If it cannot be used, recovery runs with defaults, which
     * means no stored network and so the access point. */
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS: %s; running with default settings", esp_err_to_name(err));
    }
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    err = cfg_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "settings: %s", esp_err_to_name(err));
    }

    const esp_partition_t *app = rcv_app_partition();
    bool app_valid = app && ota_worker_run(job_check_app, (void *)app, true) == ESP_OK;
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_err_t st_err = app ? esp_ota_get_state_partition(app, &st) : ESP_ERR_NOT_FOUND;
    rcv_reason_t reason = rcv_start_reason(app_valid, app_state(st_err, st));
    ESP_LOGI(TAG, "recovery: app %s state %s -> serve (%s)", app_valid ? "valid" : "invalid",
             state_name(st_err, st), rcv_reason_name(reason));
    serve(reason, app, app_valid);
}
