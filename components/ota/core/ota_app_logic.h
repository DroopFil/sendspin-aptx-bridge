/*
 * ota_app_logic.h - the decisions of the application's update side,
 * apart from the device calls: what the
 * application does at start-up, which update commands it accepts in which
 * state, and when an image on probation confirms itself or rolls back.
 * Pure logic without ESP-IDF; components/ota/ota_app.c feeds it.
 *
 * Start-up:
 *   - Updates are available only in layout B, with the application running
 *     from the application slot (ota_0). In the single-factory layout no
 *     other image can be started, so nothing is offered there.
 *   - The image is on probation only when the bootloader started it as a
 *     fresh install (otadata state PENDING_VERIFY). Every other state has
 *     nothing to confirm, and the health timer does not run.
 *   - The restart-loop guard (ota_bootloop_*, ota_health.h) sends a
 *     confirmed image that keeps restarting to recovery: it selects the
 *     recovery slot and restarts. On probation it does nothing: the bootloader already
 *     returns to recovery at the first unplanned restart.
 */

#ifndef OTA_APP_LOGIC_H
#define OTA_APP_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#include "ota_health.h"

#ifdef __cplusplus
extern "C" {
#endif

/* otadata state of the running image as esp_ota_get_state_partition()
 * reports it; NONE when there is no entry for it. */
typedef enum {
    OTA_RUN_NONE = 0,
    OTA_RUN_NEW,
    OTA_RUN_PENDING_VERIFY,
    OTA_RUN_VALID,
    OTA_RUN_INVALID,
    OTA_RUN_ABORTED,
    OTA_RUN_UNDEFINED,
} ota_run_state_t;

typedef struct {
    bool layout_b;           /* table with ota_0 (application), ota_1 (recovery) and otadata; running from ota_0 */
    ota_run_state_t state;
    bool bootloop_limit;     /* ota_bootloop_enter() returned true */
} ota_app_boot_in_t;

typedef struct {
    bool available;          /* the update commands may be offered */
    bool on_probation;       /* start the health timer */
    bool to_recovery;        /* restart-loop guard: select the recovery slot and restart */
} ota_app_boot_t;

void ota_app_boot_decide(const ota_app_boot_in_t *in, ota_app_boot_t *out);

/* Update commands of the application (console and update port). */
typedef enum { OTA_CMD_RECOVERY, OTA_CMD_RECOVERY_IMAGE } ota_app_cmd_t;

typedef enum {
    OTA_CMD_OK = 0,
    OTA_CMD_UNAVAILABLE,     /* not layout B: a one-time serial migration is needed */
    OTA_CMD_NO_RECOVERY,     /* the recovery partition holds no valid image */
    OTA_CMD_NOT_CONFIRMED,   /* "update not confirmed yet": no new update from an image on probation */
    OTA_CMD_BUSY,            /* a request is already being carried out */
    OTA_CMD_NO_MEMORY,       /* the recovery image could not be checked for want of memory */
} ota_app_cmd_verdict_t;

/*
 * A restart into recovery needs a valid recovery image and is allowed on
 * probation too: the owner asks for it because the new image does not do
 * what it should. A new recovery image is refused while the running image
 * is on probation (esp_ota_begin() refuses then as well); it does not need
 * the old recovery image to be valid.
 */
ota_app_cmd_verdict_t ota_app_cmd_check(ota_app_cmd_t cmd, bool available, bool recovery_valid,
                                        bool on_probation, bool busy);
const char *ota_app_cmd_verdict_text(ota_app_cmd_verdict_t v);

/* What a check of the recovery image found, including the checks that
 * could not run: those say nothing about the image. */
typedef enum {
    OTA_RCV_DAMAGED = 0,     /* checked: no valid image */
    OTA_RCV_VALID,           /* checked: valid */
    OTA_RCV_NO_MEMORY,       /* not checked: no memory for the check */
    OTA_RCV_BUSY,            /* not checked: the task that runs it did not take it up in time */
} ota_rcv_t;

/* ota_app_cmd_check() with the check's outcome: a check that could not run
 * gives OTA_CMD_NO_MEMORY or OTA_CMD_BUSY, never OTA_CMD_NO_RECOVERY. */
ota_app_cmd_verdict_t ota_app_cmd_check_rcv(ota_app_cmd_t cmd, bool available, ota_rcv_t rcv, bool on_probation,
                                            bool busy);

/*
 * Probation monitor around ota_health_step(): reports CONFIRM or ROLLBACK
 * exactly once, then WAIT for ever. Inactive (not on probation) it always
 * answers WAIT and deliberate restarts go ahead.
 */
typedef struct {
    bool active;             /* the image is on probation */
    bool decided;            /* confirmed or rolled back */
    ota_health_t health;
} ota_probation_t;

void ota_probation_start(ota_probation_t *p, bool on_probation, bool wifi_configured);
void ota_probation_report(ota_probation_t *p, uint32_t bits);
ota_verdict_t ota_probation_tick(ota_probation_t *p, uint32_t uptime_s);
/* What a deliberate restart does now (ota_health_restart()). */
ota_restart_t ota_probation_restart(const ota_probation_t *p);
/* The image was confirmed outside the timer (before a deliberate restart). */
void ota_probation_confirmed(ota_probation_t *p);
bool ota_probation_pending(const ota_probation_t *p);

#ifdef __cplusplus
}
#endif

#endif /* OTA_APP_LOGIC_H */
