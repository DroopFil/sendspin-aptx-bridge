/*
 * rcv_update.h - the recovery image's actions on the application slot, with
 * the stock update calls (ota_stream.h for the order and the checks):
 * write an uploaded image and select it, start the installed application
 * again, and try an application that did not confirm itself once more
 * after a quiet while (rcv_start.h).
 */

#ifndef RCV_UPDATE_H
#define RCV_UPDATE_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"
#include "esp_partition.h"

#include "rcv_start.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The application slot (ota_0); NULL in another layout. */
const esp_partition_t *rcv_app_partition(void);

/* Reads req's body into the application slot. On success the reply is
 * sent and the device restarts into the new image (state NEW: it confirms
 * itself or the bootloader returns here). On failure an error reply is
 * sent, the result is stored as "last", and recovery keeps serving. */
esp_err_t rcv_update_upload(httpd_req_t *req, bool has_sha, const uint8_t sha256[32]);

/* Selects the installed application (it starts on probation) and restarts.
 * ESP_ERR_INVALID_STATE while an update runs, ESP_ERR_NOT_FOUND without a
 * valid application, ESP_ERR_NO_MEM or ESP_ERR_TIMEOUT when the check or
 * the selection could not run (nothing is known about the application). */
esp_err_t rcv_update_boot_app(void);

bool rcv_update_busy(void);

/* A page or API client was here (delays the retry). */
void rcv_update_touch(void);

/* Starts the retry timer of rcv_retry_due(). */
void rcv_update_start_retry(rcv_reason_t reason, bool app_valid);

#ifdef __cplusplus
}
#endif

#endif /* RCV_UPDATE_H */
