/*
 * ota_health.c - see ota_health.h.
 */

#include "ota_health.h"

#include <stddef.h>

#define RESTART_BITS (OTA_HEALTH_BT | OTA_HEALTH_SERVICE)

static uint32_t required_bits(const ota_health_t *h)
{
    return h->wifi_configured ? (RESTART_BITS | OTA_HEALTH_WIFI) : RESTART_BITS;
}

ota_verdict_t ota_health_step(const ota_health_t *h, uint32_t uptime_s)
{
    uint32_t need = required_bits(h);
    bool healthy = (h->have & need) == need;
    if (healthy && uptime_s >= OTA_HEALTH_CONFIRM_MIN_S) {
        return OTA_VERDICT_CONFIRM;
    }
    if (!healthy && uptime_s >= OTA_HEALTH_ROLLBACK_S) {
        return OTA_VERDICT_ROLLBACK;
    }
    return OTA_VERDICT_WAIT;
}

ota_restart_t ota_health_restart(const ota_health_t *h, bool on_probation)
{
    if (!on_probation) {
        return OTA_RESTART_GO;
    }
    if (h && (h->have & RESTART_BITS) == RESTART_BITS) {
        return OTA_RESTART_CONFIRM_THEN_GO;
    }
    return OTA_RESTART_REFUSE;
}

bool ota_bootloop_enter(ota_bootloop_t *s)
{
    /* A count above the limit cannot come from this code; it is arbitrary
     * memory content with a matching magic, and starts over like any other. */
    if (s->magic != OTA_BOOTLOOP_MAGIC || s->count > OTA_BOOTLOOP_LIMIT) {
        s->magic = OTA_BOOTLOOP_MAGIC;
        s->count = 0;
    }
    if (s->count < OTA_BOOTLOOP_LIMIT) {
        s->count++;
    }
    return s->count >= OTA_BOOTLOOP_LIMIT;
}

void ota_bootloop_stable(ota_bootloop_t *s)
{
    s->magic = OTA_BOOTLOOP_MAGIC;
    s->count = 0;
}
