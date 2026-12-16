/* net_watch.c - see net_watch.h. */

#include "net_watch.h"

#include <stddef.h>

uint32_t nw_backoff_s(uint32_t n)
{
    uint32_t s = NW_BACKOFF_BASE_S;
    while (n-- > 0 && s < NW_BACKOFF_MAX_S) {
        s *= 2;
    }
    return s > NW_BACKOFF_MAX_S ? NW_BACKOFF_MAX_S : s;
}

void nw_init(nw_watch_t *w, uint32_t uptime_s)
{
    *w = (nw_watch_t){ 0 };
    w->rx_seen_s = uptime_s;
    w->net_since_s = UINT32_MAX;
}

nw_action_t nw_step(nw_watch_t *w, const nw_in_t *in, uint32_t *restarts_in_row)
{
    const uint32_t now = in->uptime_s;

    if (!w->primed) {
        w->rx = in->rx;
        w->tx_fail = in->tx_fail;
        w->primed = true;
    }
    const bool got_rx = in->rx != w->rx;
    if (in->tx_fail != w->tx_fail) {
        w->tx_fail_s = now;
    }
    w->rx = in->rx;
    w->tx_fail = in->tx_fail;

    if (!in->configured) {   /* nothing to watch: no station network */
        w->st = NW_ST_OK;
        w->cause = NW_CAUSE_NONE;
        w->rx_seen_s = now;
        w->net_since_s = UINT32_MAX;
        return NW_ACT_NONE;
    }
    if (got_rx) {
        w->rx_seen_s = now;
    }

    /* Network: an address and frames coming in. */
    const bool net = in->has_addr && got_rx;
    if (net) {
        if (w->net_since_s == UINT32_MAX) {
            w->net_since_s = now;
        }
        if (now - w->net_since_s >= NW_STABLE_S) {
            *restarts_in_row = 0;
        }
        w->st = NW_ST_OK;
        w->cause = NW_CAUSE_NONE;
        return NW_ACT_NONE;
    }
    if (!in->has_addr) {
        w->net_since_s = UINT32_MAX;
    }

    if (w->st == NW_ST_RECOVERING && got_rx) {
        /* Frames again after the driver restart; the address follows. */
        w->st = NW_ST_OK;
        w->cause = NW_CAUSE_NONE;
        return NW_ACT_NONE;
    }

    if (w->st == NW_ST_OK) {
        const uint32_t quiet = now - w->rx_seen_s;
        nw_cause_t c = NW_CAUSE_NONE;
        if (!in->has_addr && quiet >= NW_NOADDR_LIMIT_S) {
            c = NW_CAUSE_NOADDR;
        } else if (in->has_addr && quiet >= NW_SILENT_LIMIT_S && w->tx_fail_s > w->rx_seen_s) {
            c = NW_CAUSE_SILENT;
        }
        if (c == NW_CAUSE_NONE) {
            return NW_ACT_NONE;
        }
        w->cause = c;
        w->st = NW_ST_WAITING;
        w->recover_s = 0;
    }

    /* A remedy is due. */
    if (in->ap_clients || in->update) {
        return NW_ACT_NONE;   /* held */
    }
    if (w->st == NW_ST_WAITING && w->recover_s == 0 && !in->ap_up) {
        w->st = NW_ST_RECOVERING;
        w->recover_s = now;
        w->wifi_restarts++;
        w->last_cause = w->cause;
        return NW_ACT_WIFI_RESTART;
    }
    if (w->st == NW_ST_RECOVERING && now - w->recover_s < NW_RECOVER_S) {
        return NW_ACT_NONE;
    }
    w->st = NW_ST_WAITING;
    if (w->recover_s == 0) {
        w->recover_s = now;   /* driver restart skipped (own access point up) */
    }
    if (now < nw_backoff_s(*restarts_in_row)) {
        return NW_ACT_NONE;   /* spaced */
    }
    w->last_cause = w->cause;
    return NW_ACT_RESTART;
}

const char *nw_state_name(nw_state_t s)
{
    switch (s) {
    case NW_ST_OK:         return "ok";
    case NW_ST_RECOVERING: return "recovering";
    case NW_ST_WAITING:    return "waiting";
    }
    return "?";
}

const char *nw_cause_name(nw_cause_t c)
{
    switch (c) {
    case NW_CAUSE_NONE:   return "-";
    case NW_CAUSE_NOADDR: return "noaddr";
    case NW_CAUSE_SILENT: return "silent";
    }
    return "?";
}
