/*
 * ota_dev.h - device parts shared by the application and the recovery
 * image: the OTA worker, the SHA-256 operations for the image checks, the
 * result record in NVS, and the running chip's revision.
 *
 * Task-context rule: flash operations run only on
 * tasks with an internal stack. Callers on any stack, an external-RAM
 * stack included, hand them to the worker and may wait for the result;
 * the worker also takes the calls that verify a whole image
 * (esp_ota_end, esp_ota_set_boot_partition), which hash on the caller's
 * stack. The streaming writers (the update port's task, recovery's HTTP
 * server) have internal stacks and call esp_ota_write() themselves.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "ota_image.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Worker -------------------------------------------------------------------------- */

#define OTA_WORKER_STACK     8192   /* esp_image_verify() hashes on it; see ota_worker_stack_free() */
#define OTA_WORKER_IDLE_MS   5000   /* deleted after this long with an empty queue */

typedef esp_err_t (*ota_job_fn_t)(void *arg);

/*
 * Runs fn(arg) on the worker, creating it when it is not running. wait:
 * block until the job ran and return its result (safe from any stack);
 * otherwise return ESP_OK once queued. ESP_ERR_NO_MEM when the worker or
 * the queue cannot be created, ESP_ERR_TIMEOUT when the queue stays full.
 */
esp_err_t ota_worker_run(ota_job_fn_t fn, void *arg, bool wait);

/* Lowest free stack of the worker in octets since start (0 before the first job). */
uint32_t ota_worker_stack_free(void);

/* True while a job runs or waits. */
bool ota_worker_busy(void);

/* Keep the worker alive (do not delete it when idle), for example while a
 * confirmation verdict is outstanding. */
void ota_worker_keep(bool keep);

/* --- SHA-256 (PSA, hardware accelerated where ESP-IDF provides it) ---------------------- */

/* Operations for ota_image_check_full(); one user at a time (the worker). */
const ota_sha256_ops_t *ota_dev_sha256(void);

/* --- Result of the last update (shared by both images) -------------------------------- */

/* The namespace keeps its name so that modules already running keep their
 * record of the last update. */
#define OTA_NVS_NAMESPACE  "ota_req"
#define OTA_NVS_LAST       "last"      /* string, "ok <version>" or an error name */
#define OTA_LAST_MAX       48

esp_err_t ota_dev_last_store(const char *text);
void      ota_dev_last_load(char *out, size_t len);    /* "" when none */

/* --- Chip ------------------------------------------------------------------------------ */

/* Revision of the running chip, major * 100 + minor. */
unsigned ota_dev_chip_rev(void);

#ifdef __cplusplus
}
#endif
