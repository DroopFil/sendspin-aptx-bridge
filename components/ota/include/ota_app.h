/*
 * ota_app.h - the application's side of the update path, with
 * CONFIG_BRIDGE_OTA (every application image; the recovery image and
 * development applications build without it). Without it the update calls
 * below are empty inline functions, so callers need no conditionals. The
 * access key has no such stand-in: it guards the status page, which
 * therefore requires the option (components/web_ui/Kconfig).
 *
 * - ota_init(): first thing after NVS. Counts the start for the
 *   restart-loop guard, starts the health timer when the bootloader
 *   started this image as a fresh install (state PENDING_VERIFY), and
 *   registers the console command and the deliberate-restart guard
 *   (cfg_restart.h).
 * - ota_health_report(): Wi-Fi is reported by ota_app itself; the caller
 *   reports Bluetooth (stack up, endpoints registered) and the service
 *   (console and update entry points up).
 * - ota_request_recovery(): selects the recovery slot
 *   (esp_ota_set_boot_partition) and restarts through cfg_restart(). The
 *   flash work runs on the host task (ota_set_host()), or on the OTA
 *   worker before a host is named; safe from any stack.
 * - Confirmation: after the health checks, esp_ota_mark_app_valid_cancel_
 *   rollback(); when they fail in time, esp_ota_mark_app_invalid_rollback_
 *   and_reboot(), which returns to recovery. A restart before either does
 *   the same through the bootloader (state ABORTED).
 * - The network trigger (ota_trigger.h): a low-priority task on core 1
 *   listens on CONFIG_BRIDGE_OTA_TRIGGER_PORT (setting ota_port) for the
 *   authenticated restart into recovery and for a new recovery image, which
 *   is written into the recovery slot as it arrives (ota_stream.h) while
 *   this image stays selected. Its request buffer and its stack are in
 *   external RAM; a restart request takes no internal RAM of its own.
 *   Closed without a stored access key. ota_set_streaming() tells it
 *   whether a stream plays.
 * - ota_set_host(): names a task with an internal stack that exists anyway
 *   (the application's task) for the update's flash steps: the recovery
 *   image's check (it hashes the image on the caller's stack, about 3 KB
 *   deep), its selection and the restart. `post` wakes that task (false:
 *   not posted); the task then calls ota_host_run(), which runs the job
 *   waiting, if any. The host must not wait for an update request itself.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

#include "ota_access.h"
#include "ota_health.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool available;             /* layout B, running from the application slot */
    bool on_probation;          /* started as a fresh install, not decided yet */
    bool confirmed;             /* otadata state VALID */
    uint32_t health;            /* OTA_HEALTH_* bits so far */
    char running[32];           /* version of this image */
    char last[48];              /* result record ("ok <version>" or an error name) */
    uint32_t worker_stack_free; /* octets, 0 before the first job */
} ota_status_t;

#if CONFIG_BRIDGE_OTA

esp_err_t ota_init(void);
void      ota_health_report(ota_health_bit_t bit);
/* Whether an audio stream plays: the network trigger refuses to restart
 * then unless the request says force. */
void      ota_set_streaming(bool on);
esp_err_t ota_request_recovery(void);
void      ota_get_status(ota_status_t *out);
/* The access key without NVS, on any task: whether a valid one is stored,
 * and whether given is it (a salted digest kept in RAM is compared). */
bool      ota_key_is_set(void);
bool      ota_key_matches(const char *given);
/* Stores a new access key (8..63 printable ASCII), as the console's
 * "ota key" does. Writes NVS: only on a task whose stack is in internal RAM. */
esp_err_t ota_set_key(const char *key);
/* An update job runs: on the update worker, on the host task, or on the
 * task that writes a new recovery image. */
bool      ota_busy(void);

typedef bool (*ota_host_post_t)(void);
void      ota_set_host(void *task, ota_host_post_t post);   /* task: its TaskHandle_t */
void      ota_host_run(void);

#else

static inline esp_err_t ota_init(void) { return ESP_OK; }
static inline void ota_health_report(ota_health_bit_t bit) { (void)bit; }
static inline void ota_set_streaming(bool on) { (void)on; }
static inline esp_err_t ota_request_recovery(void) { return ESP_ERR_NOT_SUPPORTED; }
static inline bool ota_busy(void) { return false; }
typedef bool (*ota_host_post_t)(void);
static inline void ota_set_host(void *task, ota_host_post_t post) { (void)task; (void)post; }
static inline void ota_host_run(void) { }

#endif

#ifdef __cplusplus
}
#endif
