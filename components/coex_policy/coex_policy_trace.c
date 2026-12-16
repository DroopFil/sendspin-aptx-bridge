/*
 * Trace records of the coexistence policy; see coex_policy_trace.h.
 */

#include "coex_policy_trace.h"

#include <string.h>

void cxt_ring_init(cxt_ring_t *r, cxt_rec_t *storage, unsigned n)
{
    memset(r, 0, sizeof(*r));
    r->rec = storage;
    r->cap = storage != NULL ? (uint16_t)(n > UINT16_MAX ? UINT16_MAX : n) : 0;
}

cxt_rec_t *cxt_ring_put(cxt_ring_t *r, cxt_kind_t kind, uint32_t t)
{
    if (r == NULL || r->cap == 0) {
        return NULL;
    }
    if (r->count == r->cap) {
        r->head = (uint16_t)((r->head + 1u) % r->cap);
        r->count--;
        r->lost++;
    }
    cxt_rec_t *x = &r->rec[(r->head + r->count) % r->cap];
    r->count++;
    memset(x, 0, sizeof(*x));
    x->kind = (uint8_t)kind;
    x->t = t;
    return x;
}

bool cxt_ring_take(cxt_ring_t *r, cxt_rec_t *out, uint32_t *lost)
{
    if (lost != NULL) {
        *lost = r->lost;
    }
    r->lost = 0;
    if (r->count == 0) {
        return false;
    }
    *out = r->rec[r->head];
    r->head = (uint16_t)((r->head + 1u) % r->cap);
    r->count--;
    return true;
}

void cxt_fill_tick(cxt_rec_t *r, const coex_sample_t *s, const cxp_t *p, const cxp_acts_t *a)
{
    cxt_tick_t *k = &r->u.tick;
    uint32_t *v = k->v;
    v[CXT_PK] = s->bt_packets;
    v[CXT_SF] = s->bt_send_full;
    v[CXT_TQ] = s->bt_txq_overflow;
    v[CXT_MD] = s->bt_media_drop;
    v[CXT_PMIN] = s->pipe_min_fill_ms;
    v[CXT_PNOM] = s->pipe_nominal_ms;
    v[CXT_PU] = s->pipe_underruns;
    v[CXT_BU] = s->ss_bursts;
    v[CXT_UN] = s->ss_unanswered;
    v[CXT_LS] = s->ss_lost_sync;
    v[CXT_SST] = s->ss_starts;
    v[CXT_SR] = s->src_rate_hz;
    v[CXT_WIN] = s->rx_windows;
    v[CXT_SAT] = s->rx_sat;
    v[CXT_OCT] = s->rx_octets;
    v[CXT_REP] = s->tcp_repairs;
    v[CXT_BN] = s->burst_n;
    v[CXT_BF] = s->burst_first_us;
    v[CXT_BFR] = s->burst_frames;
    v[CXT_BUS] = s->burst_us;
    v[CXT_RST] = s->restarts;
    k->sc = s->src_codec;
    k->sb = s->src_bits;
    k->acl = s->acl_links;
    r->flags = (uint8_t)((s->ss_stream ? CXT_F_SS : 0u) | (s->ss_synced ? CXT_F_SY : 0u) |
                         (s->lib_other_table ? CXT_F_LOT : 0u));

    k->st = (uint8_t)p->st;
    k->rule = (uint8_t)p->last_rule;
    if (p->last_rule != CXP_RULE_NONE && !p->last_rule_applied) {
        r->flags |= CXT_F_PROPOSED;
    }
    if (p->last_rule == CXP_RULE_NONE && (a == NULL || a->n == 0)) {
        return;
    }
    r->flags |= CXT_F_INPUTS;
    const cxp_class_t *c = &p->last_class;
    k->wifi = (uint8_t)c->wifi;
    k->sat_pct = c->sat_pct;
    if (c->bt_short) {
        r->flags |= CXT_F_BT_SHORT;
    }
    k->refused = p->cls.last_refused;
    k->c10 = p->cap.c10;
    k->cap_kind = (uint8_t)p->cap.kind;
    k->used_c = p->used_c;
    k->sf = p->short_floor_s;
    k->plan = p->settle_plan;
    k->tf = p->rec.top_fails;
    for (unsigned i = 0; a != NULL && i < a->n && i < CXP_ACTS_MAX; i++) {
        const cxp_act_t *x = &a->a[i];
        cxt_act_t *y = &k->acts[k->n_acts++];
        y->kind = (uint8_t)x->kind;
        if (x->kind == CXP_ACT_INSTALL) {
            y->a = x->n;
            y->b = x->pct;
        } else if (x->kind == CXP_ACT_LEVEL) {
            y->a = x->level;
            y->b = (uint8_t)x->reason;
        }
    }
}

void cxt_tick_sample(const cxt_rec_t *r, coex_sample_t *s)
{
    const cxt_tick_t *k = &r->u.tick;
    const uint32_t *v = k->v;
    memset(s, 0, sizeof(*s));
    s->bt_packets = v[CXT_PK];
    s->bt_send_full = v[CXT_SF];
    s->bt_txq_overflow = v[CXT_TQ];
    s->bt_media_drop = v[CXT_MD];
    s->pipe_min_fill_ms = v[CXT_PMIN];
    s->pipe_nominal_ms = v[CXT_PNOM];
    s->pipe_underruns = v[CXT_PU];
    s->ss_bursts = v[CXT_BU];
    s->ss_unanswered = v[CXT_UN];
    s->ss_lost_sync = v[CXT_LS];
    s->ss_starts = v[CXT_SST];
    s->src_rate_hz = v[CXT_SR];
    s->rx_windows = v[CXT_WIN];
    s->rx_sat = v[CXT_SAT];
    s->rx_octets = v[CXT_OCT];
    s->tcp_repairs = v[CXT_REP];
    s->burst_n = v[CXT_BN];
    s->burst_first_us = v[CXT_BF];
    s->burst_frames = v[CXT_BFR];
    s->burst_us = v[CXT_BUS];
    s->restarts = v[CXT_RST];
    s->src_codec = k->sc;
    s->src_bits = k->sb;
    s->acl_links = k->acl;
    s->ss_stream = (r->flags & CXT_F_SS) != 0;
    s->ss_synced = (r->flags & CXT_F_SY) != 0;
    s->lib_other_table = (r->flags & CXT_F_LOT) != 0;
}

void cxt_fill_link(cxt_rec_t *r, const coex_link_t *l, const cxp_record_t *rec, uint32_t src_bps)
{
    cxt_link_t *k = &r->u.link;
    k->role = l->role;
    k->levels = l->codec_has_levels;
    k->best = l->level_best;
    k->worst = l->level_worst;
    k->slots = l->slots;
    k->oct = l->packet_octets;
    memcpy(k->pus, l->packet_us, sizeof(k->pus));
    k->rate_hz = l->rate_hz;
    k->src_bps = src_bps;
    if (rec != NULL) {
        k->have_rec = true;
        k->rec_c10 = rec->c10;
        k->rec_exact = rec->c_exact;
        k->rec_level = rec->level;
        k->rec_mode = rec->mode;
        k->rec_n = rec->period;
        k->rec_rate = rec->rate_hz;
        k->rec_tf = rec->top_fails;
    }
}
