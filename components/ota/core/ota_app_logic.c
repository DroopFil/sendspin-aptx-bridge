/* ota_app_logic.c - see ota_app_logic.h. */

#include "ota_app_logic.h"

#include <string.h>

void ota_app_boot_decide(const ota_app_boot_in_t *in, ota_app_boot_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!in->layout_b) {
        return;
    }
    out->available = true;
    out->on_probation = in->state == OTA_RUN_PENDING_VERIFY;
    out->to_recovery = in->bootloop_limit && !out->on_probation;
}

ota_app_cmd_verdict_t ota_app_cmd_check(ota_app_cmd_t cmd, bool available, bool recovery_valid,
                                        bool on_probation, bool busy)
{
    if (!available) {
        return OTA_CMD_UNAVAILABLE;
    }
    if (cmd == OTA_CMD_RECOVERY && !recovery_valid) {
        return OTA_CMD_NO_RECOVERY;
    }
    if (busy) {
        return OTA_CMD_BUSY;
    }
    /* esp_ota_begin() refuses while the running image waits for its
     * confirmation; the answer says why. */
    if (cmd == OTA_CMD_RECOVERY_IMAGE && on_probation) {
        return OTA_CMD_NOT_CONFIRMED;
    }
    return OTA_CMD_OK;
}

ota_app_cmd_verdict_t ota_app_cmd_check_rcv(ota_app_cmd_t cmd, bool available, ota_rcv_t rcv, bool on_probation,
                                            bool busy)
{
    if (available && cmd == OTA_CMD_RECOVERY) {
        if (rcv == OTA_RCV_NO_MEMORY) {
            return OTA_CMD_NO_MEMORY;
        }
        if (rcv == OTA_RCV_BUSY) {
            return OTA_CMD_BUSY;
        }
    }
    return ota_app_cmd_check(cmd, available, rcv == OTA_RCV_VALID, on_probation, busy);
}

const char *ota_app_cmd_verdict_text(ota_app_cmd_verdict_t v)
{
    switch (v) {
    case OTA_CMD_OK:            return "ok";
    case OTA_CMD_UNAVAILABLE:   return "updates unavailable in this flash layout (one serial migration needed)";
    case OTA_CMD_NO_RECOVERY:   return "recovery not installed";
    case OTA_CMD_NOT_CONFIRMED: return "update not confirmed yet";
    case OTA_CMD_BUSY:          return "a request is already running";
    case OTA_CMD_NO_MEMORY:     return "no memory to check the recovery image now; try again";
    }
    return "unknown";
}

void ota_probation_start(ota_probation_t *p, bool on_probation, bool wifi_configured)
{
    memset(p, 0, sizeof(*p));
    p->active = on_probation;
    p->health.wifi_configured = wifi_configured;
}

void ota_probation_report(ota_probation_t *p, uint32_t bits)
{
    p->health.have |= bits;
}

ota_verdict_t ota_probation_tick(ota_probation_t *p, uint32_t uptime_s)
{
    if (!p->active || p->decided) {
        return OTA_VERDICT_WAIT;
    }
    ota_verdict_t v = ota_health_step(&p->health, uptime_s);
    if (v != OTA_VERDICT_WAIT) {
        p->decided = true;
    }
    return v;
}

ota_restart_t ota_probation_restart(const ota_probation_t *p)
{
    return ota_health_restart(&p->health, ota_probation_pending(p));
}

void ota_probation_confirmed(ota_probation_t *p)
{
    p->decided = true;
}

bool ota_probation_pending(const ota_probation_t *p)
{
    return p->active && !p->decided;
}
