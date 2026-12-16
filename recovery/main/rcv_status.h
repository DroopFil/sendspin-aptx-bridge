/*
 * rcv_status.h - what the recovery image reports about itself: why it is
 * running, the application it found, the network it serves on, the last
 * update result. One source for the page, GET /api/status, the console
 * status line and "ota status".
 */

#ifndef RCV_STATUS_H
#define RCV_STATUS_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_partition.h"

#include "rcv_start.h"

#ifdef __cplusplus
extern "C" {
#endif

/* rcv_reason_t: rcv_start.h. */

/* Progress of an upload: receiving the head, writing, the image check of
 * esp_ota_end(), the select, done (restarting). */
typedef enum {
    RCV_PHASE_IDLE = 0,
    RCV_PHASE_RECEIVE,
    RCV_PHASE_WRITE,
    RCV_PHASE_CHECK,
    RCV_PHASE_SELECT,
    RCV_PHASE_DONE,
} rcv_phase_t;

const char *rcv_phase_name(rcv_phase_t p);

/* Reads the application's description (when app_valid) and the last update
 * result from NVS (when NVS is usable). Call once before anything reports. */
void rcv_status_init(rcv_reason_t reason, const esp_partition_t *app, bool app_valid);

/* Short machine name ("no_app", ...) and a sentence for people. */
const char *rcv_reason_name(rcv_reason_t reason);
const char *rcv_reason_text(rcv_reason_t reason);

typedef struct {
    rcv_reason_t reason;
    const char *recovery_version;
    bool app_valid;
    char app_version[32];        /* empty when there is no valid application */
    char last[48];               /* last update result, empty when none is recorded */
    /* Network, read at the moment of the call. */
    bool sta_up;
    bool sta_configured;
    char sta_ip[16];             /* empty when the station has no address */
    bool ap_on;
    unsigned ap_clients;
    char ap_ip[16];              /* empty when the access point is off */
    char ap_ssid[33];
    /* Update in progress. */
    rcv_phase_t phase;
    uint32_t done, total;
} rcv_status_t;

/* Progress of the running update; read by GET /api/status at any time. */
void rcv_status_progress(rcv_phase_t phase, uint32_t done, uint32_t total);

/* A failed install changed the application slot: no valid image now. */
void rcv_status_app_gone(void);

/* The result record changed (shown as "last"). */
void rcv_status_set_last(const char *text);

void rcv_status_get(rcv_status_t *out);

/* Network mode as one word: "station", "access-point", "both" or "none". */
const char *rcv_status_mode(const rcv_status_t *st);

/* GET /api/status body: one JSON object, NUL-terminated. Returns the
 * length, or 0 when len is too small. */
size_t rcv_status_json(char *buf, size_t len);

/* The access point's SSID, set by the network part when it is known. */
void rcv_status_set_ap_ssid(const char *ssid);

#ifdef __cplusplus
}
#endif

#endif /* RCV_STATUS_H */
