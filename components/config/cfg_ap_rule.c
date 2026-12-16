/* cfg_ap_rule.c - the access point rule of cfg_ap.h; pure, host-tested. */

#include "cfg_ap.h"

#include <stdio.h>
#include <string.h>

void cfg_ap_init(cfg_ap_state_t *st)
{
    memset(st, 0, sizeof(*st));
}

static uint32_t add(uint32_t a, uint32_t b)
{
    return a > UINT32_MAX - b ? UINT32_MAX : a + b;
}

cfg_ap_action_t cfg_ap_step(cfg_ap_state_t *st, const cfg_ap_in_t *in, uint32_t dt_ms, cfg_ap_why_t *why)
{
    cfg_ap_why_t w = CFG_AP_WHY_NONE;
    cfg_ap_action_t a = CFG_AP_KEEP;

    if (in->sta_ready || !in->configured) {
        st->down_ms = 0;
    } else {
        st->down_ms = add(st->down_ms, dt_ms);
    }
    if (in->sta_ready && in->ap_on) {
        st->up_ms = add(st->up_ms, dt_ms);
    } else {
        st->up_ms = 0;
    }

    if (in->forced) {
        if (!in->ap_on) {
            a = CFG_AP_START;
            w = CFG_AP_WHY_FORCED;
        }
    } else if (!in->configured) {
        if (!in->ap_on) {
            a = CFG_AP_START;
            w = CFG_AP_WHY_UNCONFIGURED;
        }
    } else if (in->ap_on && in->streaming) {
        a = CFG_AP_STOP;
        w = CFG_AP_WHY_STREAMING;
    } else if (in->sta_ready) {
        if (in->ap_on && (in->clients == 0 || st->up_ms >= CFG_AP_LINGER_MS)) {
            a = CFG_AP_STOP;
            w = CFG_AP_WHY_STATION_UP;
        }
    } else if (!in->ap_on && !in->streaming && st->down_ms >= CFG_AP_AFTER_MS) {
        a = CFG_AP_START;
        w = CFG_AP_WHY_NO_ADDRESS;
    }
    if (why) {
        *why = w;
    }
    return a;
}

const char *cfg_ap_why_text(cfg_ap_why_t why)
{
    switch (why) {
    case CFG_AP_WHY_FORCED: return "ap=on";
    case CFG_AP_WHY_UNCONFIGURED: return "no network stored";
    case CFG_AP_WHY_NO_ADDRESS: return "no address from the stored network";
    case CFG_AP_WHY_STATION_UP: return "station has an address";
    case CFG_AP_WHY_STREAMING: return "a stream plays";
    case CFG_AP_WHY_SETTINGS: return "settings changed";
    case CFG_AP_WHY_NONE: break;
    }
    return "";
}

void cfg_ap_ssid(const char *hostname, char out[33])
{
    const int room = 32 - (int)strlen(CFG_AP_SUFFIX);
    snprintf(out, 33, "%.*s%s", room, hostname ? hostname : "", CFG_AP_SUFFIX);
}
