/*
 * Coexistence policy's pure logic: the difference of two once-per-second
 * samples and their classification; see coex_policy_logic.h.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

/* --- Classification ----------------------------------------------------------- */

void cxp_sample_delta(const coex_sample_t *p, const coex_sample_t *c, cxp_sec_t *o)
{
    memset(o, 0, sizeof(*o));
    o->win = c->rx_windows - p->rx_windows;
    o->sat = c->rx_sat - p->rx_sat;
    o->oct = c->rx_octets - p->rx_octets;
    o->rep = c->tcp_repairs - p->tcp_repairs;
    o->under = c->pipe_underruns - p->pipe_underruns;
    o->refused = (c->bt_send_full - p->bt_send_full) + (c->bt_txq_overflow - p->bt_txq_overflow);
    o->drops = c->bt_media_drop - p->bt_media_drop;
    o->pkts = c->bt_packets - p->bt_packets;
    o->bursts = c->ss_bursts - p->ss_bursts;
    o->unans = c->ss_unanswered - p->ss_unanswered;
    o->lost = c->ss_lost_sync - p->ss_lost_sync;
    o->min_fill_ms = c->pipe_min_fill_ms;
    o->nominal_ms = c->pipe_nominal_ms;
    o->synced = c->ss_synced;
    o->stream = c->ss_stream;
    o->restart = c->ss_starts != p->ss_starts || (c->ss_stream && !p->ss_stream);
}

bool cxp_sec_idle(const cxp_sec_t *sec, uint32_t r_bps)
{
    return !sec->stream || (r_bps > 0 ? (uint64_t)sec->oct * 8u * CXP_IDLE_DIV < r_bps : sec->oct == 0);
}

void cxp_class_reset(cxp_classifier_t *k)
{
    memset(k, 0, sizeof(*k));
}

bool cxp_class_graces_restart(const cxp_classifier_t *k)
{
    return k->restart_span_s <= 1u || k->restarts_graced < CXP_RESTART_GRACED_MAX;
}

void cxp_class_changed(cxp_classifier_t *k)
{
    k->bt_n = 0;
    k->bt_head = 0;
}

void cxp_classify(cxp_classifier_t *k, const cxp_sec_t *sec, uint32_t r_bps, bool dwell, cxp_class_t *out)
{
    memset(out, 0, sizeof(*out));
    k->last_refused = sec->refused;
    if (k->restart_span_s > 0) {
        k->restart_span_s--;
    }
    if (k->restart_span_s == 0) {
        k->restarts_graced = 0;
    }
    if (sec->restart && k->restarts_graced < CXP_RESTART_GRACED_MAX) {
        /* The old stream's end and the gap emptied the pipe: not the
         * radio's verdict. Not without limit: a link that keeps losing
         * the player's stream restarts it again and again, and a grace
         * for every restart would hide its underruns for good. */
        if (k->restarts_graced++ == 0) {
            k->restart_span_s = CXP_RESTART_SPAN_S;
        }
        k->under_mask = 0;
        k->rep_mask = 0;
        k->loss_run = 0;
        k->unans_acc = 0;
        k->grace_burst = true;
        k->restart_s = CXP_RESTART_GRACE_S;
    }
    cxp_sec_t cur = *sec;
    bool graced = k->restart_s > 0;
    if (graced) {
        k->restart_s--;
        cur.under = 0;
        cur.rep = 0;
        cur.lost = 0;
        cur.synced = true;
        cur.min_fill_ms = cur.nominal_ms;
    }
    sec = &cur;
    _Static_assert(CXP_CLASS_S <= 8u, "a bit per second of the window in rep_mask and under_mask");
    uint8_t bit = (uint8_t)(1u << k->head);
    k->win[k->head] = sec->win;
    k->sat[k->head] = sec->sat;
    k->rep_mask = (uint8_t)(sec->rep > 0 ? k->rep_mask | bit : k->rep_mask & ~bit);
    k->under_mask = (uint8_t)(sec->under > 0 ? k->under_mask | bit : k->under_mask & ~bit);
    k->head = (uint8_t)((k->head + 1u) % CXP_CLASS_S);
    if (k->n < CXP_CLASS_S) {
        k->n++;
    }

    k->desync_run = (sec->stream && !sec->synced) ? (uint8_t)(k->desync_run < 255 ? k->desync_run + 1 : 255) : 0;
    k->loss_run = sec->rep > CXP_LOSS_RATE ? (uint8_t)(k->loss_run < 255 ? k->loss_run + 1 : 255) : 0;

    /* Bursts: the unanswered messages since the last completed burst belong
     * to the one that completed now. */
    k->unans_acc += sec->unans;
    int32_t judged = -1;
    if (sec->bursts > 0) {
        uint32_t u = k->unans_acc;
        k->unans_acc = 0;
        if (k->grace_burst) {
            k->grace_burst = false;
        } else {
            judged = (int32_t)u;
        }
    }

    uint32_t win5 = 0, sat5 = 0;
    for (unsigned i = 0; i < k->n; i++) {
        win5 += k->win[i];
        sat5 += k->sat[i];
    }
    bool rep5 = k->rep_mask != 0;
    unsigned under_secs = popcount32(k->under_mask);
    out->sat_pct = win5 >= CXP_CLASS_MIN_WINDOWS ? (uint8_t)(sat5 * 100u / win5) : 0xffu;
    out->lossy = k->loss_run >= CXP_LOSS_S;

    bool idle = cxp_sec_idle(sec, r_bps);
    bool failing = k->desync_run >= 2 || sec->lost > 0 || under_secs >= CXP_UNDERRUN_SECONDS;
    if (idle && !(sec->stream && sec->lost > 0)) {
        out->wifi = CXP_WIFI_IDLE;
        out->lossy = false;
        return;
    }

    /* Bluetooth: the span of judged seconds, without the dwell after a
     * change and the grace of a restart (the encoder's restart shows as a
     * dip in the packets sent, not as the link). */
    if (!dwell && !graced) {
        k->bt_ref[k->bt_head] = (uint16_t)(sec->refused > 0xffffu ? 0xffffu : sec->refused);
        uint32_t off = sec->pkts + sec->refused;
        k->bt_off[k->bt_head] = (uint16_t)(off > 0xffffu ? 0xffffu : off);
        k->bt_head = (uint8_t)((k->bt_head + 1u) % CXP_BT_SPAN_S);
        if (k->bt_n < CXP_BT_SPAN_S) {
            k->bt_n++;
        }
        out->bt_hard = sec->drops > 0;
    }
    uint32_t ref = 0, off = 0;
    unsigned ref_secs = 0;
    for (unsigned i = 0; i < k->bt_n; i++) {
        unsigned idx = (k->bt_head + CXP_BT_SPAN_S - 1u - i) % CXP_BT_SPAN_S;
        ref += k->bt_ref[idx];
        off += k->bt_off[idx];
        ref_secs += k->bt_ref[idx] > 0;
    }
    out->bt_ref_secs = (uint8_t)ref_secs;
    out->bt_short = out->bt_hard ||
                    (ref_secs >= CXP_BT_SHORT_SECONDS && (uint64_t)ref * 100u >= (uint64_t)off * CXP_BT_SHORT_PCT) ||
                    (ref_secs >= CXP_BT_HEAVY_SECONDS && (uint64_t)ref * 100u >= (uint64_t)off * CXP_BT_HEAVY_PCT);

    if (failing) {
        out->wifi = CXP_WIFI_FAILING;
        return;
    }
    if (dwell) {
        out->wifi = CXP_WIFI_NOJ;
        out->lossy = false;
        out->bt_short = out->bt_hard;
        return;
    }
    bool sat_known = out->sat_pct != 0xffu;
    bool stressed = (sat_known && out->sat_pct >= CXP_SAT_BAD_PCT) || judged >= (int32_t)CXP_BURST_STRESS ||
                    (sec->nominal_ms > 0 && sec->min_fill_ms * 2u < sec->nominal_ms) ||
                    (sat_known && out->sat_pct >= CXP_SAT_OK_PCT && rep5);
    if (stressed) {
        out->wifi = CXP_WIFI_STRESSED;
    } else if (sat_known && out->sat_pct < CXP_SAT_OK_PCT) {
        out->wifi = CXP_WIFI_OK;
    } else {
        out->wifi = CXP_WIFI_NOJ;
    }
}
