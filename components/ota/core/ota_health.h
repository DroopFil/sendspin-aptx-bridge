/*
 * ota_health.h - when a freshly installed image confirms itself, what a
 * deliberate restart does while it is still on probation, and the
 * restart-loop guard. Pure logic: time and state are passed in, no ESP-IDF
 * dependency.
 *
 * The rule behind all of it: an image is kept only after it has shown that
 * it can receive the next update. A connected speaker or a first stream is
 * not required, because the speaker may simply be off and a good image must
 * not be thrown away for that.
 */

#ifndef OTA_HEALTH_H
#define OTA_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_HEALTH_WIFI    = 1,     /* Wi-Fi has an address */
    OTA_HEALTH_BT      = 2,     /* Bluetooth stack initialised, endpoints registered */
    OTA_HEALTH_SERVICE = 4,     /* console and the update entry points are up */
} ota_health_bit_t;

typedef enum { OTA_VERDICT_WAIT, OTA_VERDICT_CONFIRM, OTA_VERDICT_ROLLBACK } ota_verdict_t;

typedef struct {
    uint32_t have;              /* OTA_HEALTH_* bits reported so far */
    bool     wifi_configured;   /* false: no network stored, the Wi-Fi bit is not required */
} ota_health_t;

/* Earliest confirmation, and the time after which an image that has not
 * confirmed rolls itself back. */
#define OTA_HEALTH_CONFIRM_MIN_S 60u
#define OTA_HEALTH_ROLLBACK_S    300u

/*
 * Verdict for an image on probation at uptime_s: CONFIRM once every
 * required bit is set (Bluetooth, service, and Wi-Fi when a network is
 * configured) and OTA_HEALTH_CONFIRM_MIN_S have passed; ROLLBACK from
 * OTA_HEALTH_ROLLBACK_S on while a required bit is still missing; WAIT
 * otherwise. Confirmation wins when both would apply.
 */
ota_verdict_t ota_health_step(const ota_health_t *h, uint32_t uptime_s);

/*
 * A deliberate restart (console, page, a settings change) while the image
 * may be on probation. GO: not on probation. CONFIRM_THEN_GO: the BT and
 * SERVICE bits are set, so the image has shown it can take the next update;
 * confirm first, then restart. The Wi-Fi bit is not required, because a
 * restart is the usual way to apply new network settings. REFUSE: a bit is
 * missing; the caller reports "update not confirmed yet" and does not
 * restart (a forced restart is the caller's decision and rolls back).
 * h may be NULL when on_probation is false.
 */
typedef enum { OTA_RESTART_GO, OTA_RESTART_CONFIRM_THEN_GO, OTA_RESTART_REFUSE } ota_restart_t;
ota_restart_t ota_health_restart(const ota_health_t *h, bool on_probation);

/*
 * Restart-loop guard for an image that was confirmed earlier. The state
 * lives in RTC memory that is not initialised at start-up, so it survives
 * software and watchdog restarts; after a power cycle it holds arbitrary
 * data, which the magic value turns into a fresh start.
 *
 * ota_bootloop_enter() is called first thing at start-up and counts the
 * start; it returns true when this is the OTA_BOOTLOOP_LIMIT-th start in a
 * row without OTA_BOOTLOOP_STABLE_S of uptime in between (and at every
 * further start until then). ota_bootloop_stable() is called after
 * OTA_BOOTLOOP_STABLE_S of uptime and clears the count.
 */
#define OTA_BOOTLOOP_MAGIC    0x4C4F4F50u   /* "POOL" little-endian */
#define OTA_BOOTLOOP_LIMIT    5u
#define OTA_BOOTLOOP_STABLE_S 120u

typedef struct { uint32_t magic; uint32_t count; } ota_bootloop_t;   /* RTC no-init */
bool ota_bootloop_enter(ota_bootloop_t *s);
void ota_bootloop_stable(ota_bootloop_t *s);

#ifdef __cplusplus
}
#endif

#endif /* OTA_HEALTH_H */
