/*
 * rcv_start.h - why the recovery image runs, and when it hands back to the
 * application by itself. Pure logic, tested on the host.
 *
 * The bootloader starts the recovery slot (ota_1) when otadata selects it
 * (the application asked for it, or recovery is selected after an install
 * that was cut before its select), when the application's entry is
 * ABORTED or INVALID (it did not confirm itself), or when the application
 * slot holds no valid image. Recovery serves its page in every case; it
 * never decides to install anything on its own.
 */

#ifndef RCV_START_H
#define RCV_START_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RCV_REASON_NO_APP = 0,       /* no valid image in the application slot */
    RCV_REASON_APP_ABORTED,      /* the application did not confirm itself (ABORTED or INVALID) */
    RCV_REASON_REQUESTED,        /* otadata selects recovery: asked for, or an install not selected yet */
} rcv_reason_t;

/* otadata state of the application slot (esp_ota_get_state_partition). */
typedef enum {
    RCV_APP_STATE_NONE = 0,      /* no entry for the slot */
    RCV_APP_STATE_NEW,
    RCV_APP_STATE_PENDING,
    RCV_APP_STATE_VALID,
    RCV_APP_STATE_INVALID,
    RCV_APP_STATE_ABORTED,
} rcv_app_state_t;

rcv_reason_t rcv_start_reason(bool app_valid, rcv_app_state_t st);

/* An application that did not confirm itself is tried again after
 * RCV_RETRY_IDLE_MS without a client of the page, at most RCV_RETRY_MAX
 * times between two power-ons: a cut during its probation must not leave
 * the device in recovery for good, and an image that keeps failing must
 * not restart the radios forever. */
#define RCV_RETRY_IDLE_MS (10u * 60u * 1000u)
#define RCV_RETRY_MAX     3u

/* Recovery that was asked for, with a valid application, starts the
 * application again after RCV_REQUESTED_IDLE_MS without a client: a request
 * whose upload never comes (the client went away, or cannot authenticate)
 * must not leave the device out of service until someone with the key or a
 * serial line returns. Such a return is not a failing image, so it does not
 * count against RCV_RETRY_MAX. Every page view, status poll and API request
 * is a client; an upload or a write in progress holds recovery regardless. */
#define RCV_REQUESTED_IDLE_MS (5u * 60u * 1000u)

bool rcv_retry_due(rcv_reason_t reason, bool app_valid, uint32_t idle_ms, uint32_t tries);

/* Whether a start by rcv_retry_due() counts against RCV_RETRY_MAX. */
bool rcv_retry_counts(rcv_reason_t reason);

#ifdef __cplusplus
}
#endif

#endif /* RCV_START_H */
