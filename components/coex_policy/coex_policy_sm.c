/*
 * Coexistence policy's pure logic: the stream's record, the state machine
 * and its events, and the shared steps that set the level and the table;
 * see coex_policy_logic.h. The once-per-second tick is in
 * coex_policy_logic.c.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

/* --- Record ------------------------------------------------------------------- */

void cxp_record_clear(cxp_record_t *r)
{
    memset(r, 0, sizeof(*r));
    r->version = CXP_RECORD_VERSION;
    r->level = 0xffu;
}

/* --- Policy ------------------------------------------------------------------- */

void cxp_eval(const cxp_t *p, cxp_level_eval_t *out)
{
    cxp_eval_from(&p->eval, out);
}

void cxp_init(cxp_t *p, const cxp_cfg_t *cfg)
{
    memset(p, 0, sizeof(*p));
    p->cfg = *cfg;
    p->st = CXP_ST_IDLE;
    p->lead_ok = cfg->lead_enabled;
    p->best_held = 0xffu;
    p->valve_on = true;
    p->valve_pct = CXP_VALVE_PCT;
    p->valve_heavy_pct = CXP_VALVE_HEAVY_PCT;
    p->valve_level = 0xffu;
    p->valve_cfg = (cxv_cfg_t)CXV_CFG_DEFAULT;
    cxv_init(&p->valve, &p->valve_cfg);
    p->dropg_on = true;
    p->dropg_cfg = (cxd_cfg_t)CXD_CFG_DEFAULT;
    cxd_init(&p->dropg, &p->dropg_cfg);
    p->tight_on = true;
    p->tight_cfg = (cxk_cfg_t)CXK_CFG_DEFAULT;
    cxk_init(&p->tight);
    cxp_record_clear(&p->rec);
    if (!cfg->table_enabled) {
        /* Built without the table part, or the libraries are not the
         * verified ones: decisions are taken, only stock can result. */
        p->off_reason = COEX_R_GUARD;
        p->st = CXP_ST_OFF;
    }
}

void cxp_env(const cxp_t *p, cxp_env_t *e)
{
    memset(e, 0, sizeof(*e));
    e->bi_us = p->assoc ? p->bi_us : 0;
    e->dtim = p->dtim;
    e->c10 = p->cap.c10;
    e->r_bps = cxp_rate_bps(&p->rate);
    e->g_fps = p->g_fps ? p->g_fps : CXP_G_DEFAULT_FPS;
    e->t_first_us = p->t_first_us ? p->t_first_us : CXP_T_FIRST_DEFAULT_US;
    e->lead_lib_us = CXP_LEAD_LIB_US;
    e->lead_own_us = p->lead_ok ? CXP_LEAD_SHORT_US : CXP_LEAD_LIB_US;
    e->mss = p->cfg.mss;
    e->wnd = p->cfg.wnd;
    e->gap_max_us = p->have_rec && p->rec.gap_max_us > CXP_GAP_MAX_US ? p->rec.gap_max_us : CXP_GAP_MAX_US;
    e->stock_wifi_pct = p->cfg.stock_wifi_pct;
    e->stock_bt_pct = p->cfg.stock_bt_pct;
    e->table_allowed = table_allowed(p);
    e->stock_pps_m = p->stock_pps_m;
    e->high_rate = p->link.codec_has_levels && p->link.rate_hz > CXP_PROVEN_ABOVE_HZ;
}

/* The level the stock table carries; while the station reassociates, for
 * the beacon interval it had. */
static uint8_t stock_level(const cxp_t *p)
{
    cxp_env_t e;
    cxp_env(p, &e);
    if (e.bi_us == 0 && p->bi_us != 0) {
        e.bi_us = p->bi_us;
    }
    return cxp_stock_level(&e, &p->link, best_level(p));
}

void cxl_decide(cxp_t *p, uint8_t from, coex_decision_t *d)
{
    cxp_env_t e;
    cxp_env(p, &e);
    cxp_decide(&e, &p->link, from, d, NULL);
    /* Kept aside: a decision that is not applied must not change the
     * candidates of the level in force, which the status shows. */
    p->dec_eval_ok = d->level_limit < COEX_LEVELS_MAX && p->link.role == COEX_ROLE_MASTER && e.bi_us;
    if (p->dec_eval_ok) {
        cxp_eval_src_set(&p->dec_eval, &e, p->link.packet_us[d->level_limit]);
    }
    if (!p->cfg.table_enabled && d->reason != COEX_R_NONE && d->reason != COEX_R_ROLE) {
        d->reason = COEX_R_GUARD;
    }
}

/* The table or the level changed: what the seconds before showed was about
 * the plan before. */
static void note_change(cxp_t *p)
{
    p->cap_mixed = true;
    cxp_cap_hold(&p->cap);
    cxp_class_changed(&p->cls);
}

void cxl_set_level(cxp_t *p, uint32_t now, cxp_acts_t *a, uint8_t level, coex_reason_t why)
{
    if (!p->link.codec_has_levels) {
        level = 0;
    }
    if (level <= best_level(p)) {
        why = COEX_R_NONE;
    }
    if (p->level_set && level == p->level && why == p->level_reason) {
        return;
    }
    if (!p->level_set || level != p->level) {
        p->level_ms = now;
        p->held_level_s = 0;
    }
    if (!p->level_set || level != p->level) {
        note_change(p);
    }
    /* A level left downward on the stream's evidence. */
    if (p->level_set && level > p->level && p->level < 8u && (why == COEX_R_WIFI || why == COEX_R_LINK) &&
        p->st != CXP_ST_SETTLE) {
        p->failed_levels |= (uint8_t)(1u << p->level);
    }
    p->level = level;
    p->level_reason = why;
    p->level_set = true;
    cxp_act_t x = { .kind = CXP_ACT_LEVEL, .level = level, .reason = why };
    push(a, &x);
}

static void table_remove(cxp_t *p, cxp_acts_t *a)
{
    p->proven = false;
    if (!p->table_on) {
        return;
    }
    cxp_act_t x = { .kind = CXP_ACT_REMOVE };
    push(a, &x);
    note_change(p);
    p->table_on = false;
    p->n = p->pct = 0;
    p->table_changes++;
    p->dwell_until = p->active_s + CXP_DWELL_S;
}

static void table_install(cxp_t *p, cxp_acts_t *a, uint8_t n, uint8_t pct, uint16_t lead_us)
{
    if (p->table_on && p->n == n && p->pct == pct) {
        return;
    }
    cxp_act_t x = { .kind = CXP_ACT_INSTALL, .n = n, .pct = pct, .lead_us = lead_us };
    push(a, &x);
    note_change(p);
    p->table_on = true;
    p->n = n;
    p->pct = pct;
    p->installs++;
    p->table_changes++;
    p->dwell_until = p->active_s + CXP_DWELL_S;
    /* Every installation, a change of share too: the swap's own late
     * replies are not the table's verdict. */
    p->cls.grace_burst = true;
}

/* A share move within the period in force (the proven table's valve):
 * the table goes in without the dwell, the grace of
 * the swap's replies and the installation's checks; what is judged runs
 * on. */
void cxl_table_install_share(cxp_t *p, cxp_acts_t *a, uint8_t pct, uint16_t lead_us)
{
    if (!p->table_on) {
        return;
    }
    if (p->pct == pct) {
        return;
    }
    cxp_act_t x = { .kind = CXP_ACT_INSTALL, .n = p->n, .pct = pct, .lead_us = lead_us, .share_only = true };
    push(a, &x);
    note_change(p);
    p->pct = pct;
    p->installs++;
    p->table_changes++;
}

static void note_inputs(cxp_t *p)
{
    cxp_env_t e;
    cxp_env(p, &e);
    p->used_r = e.r_bps;
    p->used_g = e.g_fps;
    p->used_tf = e.t_first_us;
    p->used_c = e.c10;
}

/*
 * Puts a decision in force: going down the level first and the table after,
 * going up the table first and the level after its read-back.
 */
void cxl_apply_decision(cxp_t *p, uint32_t now, const coex_decision_t *d, cxp_acts_t *a)
{
    p->dec = *d;
    if (p->dec_eval_ok) {
        p->eval = p->dec_eval;
        p->dec_eval_ok = false;
    }
    bool down = !p->level_set || d->level_limit >= p->level;
    if (down) {
        cxl_set_level(p, now, a, d->level_limit, d->reason);
    }
    if (d->mode == COEX_WINDOW) {
        table_install(p, a, d->period, d->wifi_pct, d->lead_us);
        p->proven = d->proven;
        p->st = CXP_ST_WINDOW;
    } else {
        table_remove(p, a);
        p->st = CXP_ST_STOCK;
    }
    if (!down) {
        cxl_set_level(p, now, a, d->level_limit, d->reason);
    }
    p->short_floor_s = 0;
    note_inputs(p);
}

static void enter_idle(cxp_t *p, cxp_acts_t *a)
{
    table_remove(p, a);
    p->st = CXP_ST_IDLE;
}

static void enter_off(cxp_t *p, uint32_t now, coex_reason_t why, cxp_acts_t *a)
{
    table_remove(p, a);
    p->st = CXP_ST_OFF;
    p->off_reason = why;
    if (p->stream) {
        cxl_set_level(p, now, a, stock_level(p), why);
    }
}

void cxl_enter_settle(cxp_t *p, uint32_t now, cxp_acts_t *a)
{
    table_remove(p, a);
    p->st = CXP_ST_SETTLE;
    p->settle_s = 0;
    p->catchup_s = 0;
    cxl_set_level(p, now, a, stock_level(p), COEX_R_SETTLE);
}

void cxl_enter_suspend(cxp_t *p, uint32_t now, uint8_t cause, cxp_acts_t *a)
{
    p->susp |= cause;
    if (p->st == CXP_ST_OFF || p->st == CXP_ST_IDLE) {
        return;
    }
    uint8_t l = stock_level(p);
    /* Going down: the level first, then the table. */
    cxl_set_level(p, now, a, l, COEX_R_BUSY);
    table_remove(p, a);
    p->st = CXP_ST_SUSPEND;
}

static void enter_hold(cxp_t *p, uint32_t now, uint32_t secs, cxp_acts_t *a)
{
    cxl_set_level(p, now, a, stock_level(p), COEX_R_HOLD);
    table_remove(p, a);
    p->st = CXP_ST_HOLD;
    p->hold_left_s = secs;
}

static void reset_stream(cxp_t *p)
{
    p->active_s = 0;
    p->dwell_until = 0;
    p->hold_left_s = 0;
    p->short_floor_s = 0;
    p->best_held = 0xffu;
    p->failed_levels = 0;
    p->settle_plan = CXP_PLAN_DECIDED;
    p->held_level_s = 0;
    p->guard_stream = false;
    p->behav_bt_fails = 0;
    p->level_set = false;
    p->idle = false;
    p->diag_hold = false;
    p->diag_used = false;
    p->cap_mixed = true;
    p->stock_pps_m = 0;
    p->stock_try_pps_m = 0;
    p->stock_ok_s = 0;
    p->shape_checked = false;
    cxp_class_reset(&p->cls);
    p->cls.grace_burst = true;
}

void cxp_stream_started(cxp_t *p, uint32_t now_ms, const coex_link_t *link, const cxp_record_t *rec,
                        uint32_t src_bps, cxp_acts_t *a)
{
    a->n = 0;
    p->stream = true;
    p->link = *link;
    p->have_rec = rec != NULL && rec->version == CXP_RECORD_VERSION;
    if (p->have_rec) {
        p->rec = *rec;
    } else {
        cxp_record_clear(&p->rec);
    }
    p->stream_ms = now_ms;
    /* An exact value in the record decides the start only when the top
     * level failed in recent streams. It may come from seconds in which
     * Wi-Fi, not the link, kept Bluetooth short; taken as it is, it would
     * start every stream below the top level, and a stream that never
     * runs the top level never repairs the record. Otherwise it counts as
     * a bound only where it says more than the prior. */
    bool rec_exact = p->have_rec && p->rec.c_exact && p->rec.top_fails >= 1u;
    cxp_cap_init(&p->cap, link->slots, p->have_rec ? p->rec.c10 : 0, rec_exact);
    cxp_cap_hold(&p->cap);
    cxp_rate_init(&p->rate, src_bps);
    reset_stream(p);
    if (p->guard_boot || p->setting_stock || !p->cfg.table_enabled) {
        enter_off(p, now_ms, p->setting_stock ? COEX_R_OFF : COEX_R_GUARD, a);
        return;
    }
    if (p->susp != 0) {
        p->st = CXP_ST_SETTLE; /* so that suspend applies */
        cxl_enter_suspend(p, now_ms, 0, a);
        return;
    }
    cxl_enter_settle(p, now_ms, a);
}

static bool link_differs(const coex_link_t *a, const coex_link_t *b)
{
    return a->role != b->role || a->level_best != b->level_best || a->level_worst != b->level_worst ||
           a->codec_has_levels != b->codec_has_levels || a->slots != b->slots ||
           a->packet_octets != b->packet_octets || memcmp(a->packet_us, b->packet_us, sizeof(a->packet_us)) != 0;
}

void cxp_plan_changed(cxp_t *p, uint32_t now_ms, const coex_link_t *link, cxp_acts_t *a)
{
    a->n = 0;
    bool sig = link_differs(&p->link, link);
    /* The packet rate of the level in force, as the link had it. */
    uint32_t cur_us = p->link.packet_us[p->link.codec_has_levels && p->level_set ? p->level : 0];
    uint32_t cur_pps_m = cur_us && p->link.role == COEX_ROLE_MASTER ? 1000000000u / cur_us : 0;
    p->link = *link;
    if (!p->stream || !sig) {
        /* Not streaming, or the link only followed the limit the policy
         * set itself. */
        return;
    }
    p->cap_mixed = true;
    cxp_cap_hold(&p->cap);
    if (p->st == CXP_ST_STOCK && !p->table_on && p->level_set && !p->last_class.bt_short) {
        /* The level in force runs on the stock table without Bluetooth
         * short: it carries that level, even before CXP_STOCK_HELD_S.
         * Otherwise a setting raised now and lowered again would give the
         * level the stream was on an own table from an estimate that moved
         * meanwhile. */
        if (cur_pps_m > p->stock_pps_m) {
            p->stock_pps_m = cur_pps_m;
        }
    }
    switch (p->st) {
    case CXP_ST_STOCK:
    case CXP_ST_WINDOW: {
        /* A hold (`coex hold`) ends here: the decision replaces its table
         * and level, and a hold still counted as active would show the
         * decided state as the held one. */
        p->diag_hold = false;
        p->diag_left_s = 0;
        coex_decision_t d;
        cxl_decide(p, best_level(p), &d);
        cxl_apply_decision(p, now_ms, &d, a);
        break;
    }
    case CXP_ST_SETTLE:
        cxl_set_level(p, now_ms, a, stock_level(p), COEX_R_SETTLE);
        break;
    case CXP_ST_HOLD:
        cxl_set_level(p, now_ms, a, stock_level(p), COEX_R_HOLD);
        break;
    case CXP_ST_SUSPEND:
        cxl_set_level(p, now_ms, a, stock_level(p), COEX_R_BUSY);
        break;
    case CXP_ST_OFF:
        cxl_set_level(p, now_ms, a, stock_level(p), p->off_reason);
        break;
    case CXP_ST_IDLE:
        break;
    }
}

void cxp_stream_stopped(cxp_t *p, uint32_t now_ms, cxp_acts_t *a)
{
    (void)now_ms;
    a->n = 0;
    table_remove(p, a);
    p->stream = false;
    p->guard_stream = false;
    p->diag_hold = false;
    if (p->guard_boot || p->setting_stock || !p->cfg.table_enabled) {
        p->st = CXP_ST_OFF;
        return;
    }
    enter_idle(p, a);
}

void cxp_link_down(cxp_t *p, uint32_t now_ms, cxp_acts_t *a)
{
    cxp_stream_stopped(p, now_ms, a);
}

static void forget_association(cxp_t *p)
{
    p->g_fps = 0;
    p->t_first_us = 0;
    p->burst_n = p->burst_first_us = p->burst_frames = p->burst_us = 0;
}

void cxp_wifi_lost(cxp_t *p, uint32_t now_ms, cxp_acts_t *a)
{
    a->n = 0;
    p->assoc = false;
    forget_association(p);
    if (p->stream && p->st != CXP_ST_OFF) {
        cxl_enter_suspend(p, now_ms, CXP_SUSP_WIFI, a);
    } else {
        table_remove(p, a);
        p->susp |= CXP_SUSP_WIFI;
    }
}

void cxp_wifi_up(cxp_t *p, uint32_t now_ms, uint32_t bi_us, uint8_t dtim)
{
    if (p->assoc && p->bi_us != bi_us) {
        forget_association(p);
    }
    p->assoc = true;
    p->bi_us = bi_us;
    p->dtim = p->dtim_disabled ? 0 : dtim;
    p->assoc_ms = now_ms;
    p->susp |= CXP_SUSP_WIFI; /* cleared CXP_ASSOC_WAIT_S later */
}

void cxp_set_stock(cxp_t *p, uint32_t now_ms, bool stock, cxp_acts_t *a)
{
    a->n = 0;
    p->setting_stock = stock;
    if (stock) {
        if (p->st != CXP_ST_OFF || p->off_reason != COEX_R_GUARD) {
            enter_off(p, now_ms, COEX_R_OFF, a);
        }
        return;
    }
    if (p->st == CXP_ST_OFF && p->off_reason == COEX_R_OFF && !p->guard_boot && p->cfg.table_enabled) {
        if (p->stream) {
            if (p->susp) {
                p->st = CXP_ST_SETTLE;
                cxl_enter_suspend(p, now_ms, 0, a);
            } else {
                cxl_enter_settle(p, now_ms, a);
            }
        } else {
            enter_idle(p, a);
        }
    }
}

void cxp_guard_failed(cxp_t *p, uint32_t now_ms, bool boot, cxp_acts_t *a)
{
    a->n = 0;
    if (boot) {
        p->guard_boot = true;
    } else if (p->stream) {
        p->guard_stream = true;
    } else {
        /* No stream to end it for: the table goes, nothing else. */
        table_remove(p, a);
        return;
    }
    enter_off(p, now_ms, COEX_R_GUARD, a);
}

void cxp_behaviour_failed(cxp_t *p, uint32_t now_ms, bool period, cxp_acts_t *a)
{
    a->n = 0;
    if (period) {
        if (++p->behav_fails >= CXP_BEHAV_FAILS_MAX) {
            cxp_guard_failed(p, now_ms, true, a);
            return;
        }
    } else if (p->stream && ++p->behav_bt_fails >= CXP_BEHAV_BT_STREAM_MAX) {
        cxp_guard_failed(p, now_ms, false, a);
        return;
    }
    if (p->stream && p->st != CXP_ST_OFF) {
        enter_hold(p, now_ms, CXP_HOLD_S, a);
    } else {
        table_remove(p, a);
    }
}

uint32_t cxp_behaviour_expect_pps_m(const cxp_t *p)
{
    uint32_t pkt_us = p->link.packet_us[p->link.codec_has_levels && p->level_set ? p->level : 0];
    if (pkt_us == 0) {
        return 0;
    }
    uint32_t plan_m = (uint32_t)(1000000000ull / pkt_us);
    if (!p->table_on || p->link.role != COEX_ROLE_MASTER || p->cap.c10 == 0) {
        return plan_m;
    }
    /* c10 tenths of exchanges per second x share in hundredths of a
     * percent: thousandths of packets per second. */
    uint64_t cap_m = (uint64_t)p->cap.c10 * (BP_ALL - p->pct * 100u) / 100u;
    return cap_m < plan_m ? (uint32_t)cap_m : plan_m;
}

void cxp_disable(cxp_t *p, uint32_t now_ms, uint8_t dis, cxp_acts_t *a)
{
    a->n = 0;
    if (dis & CXP_DIS_LEAD) {
        p->lead_ok = false;
    }
    if (dis & CXP_DIS_DTIM) {
        p->dtim = 0;
        p->dtim_disabled = true;
    }
    if (dis & CXP_DIS_TABLE) {
        p->guard_boot = true;
        enter_off(p, now_ms, COEX_R_GUARD, a);
    }
}

void cxp_diag_hold(cxp_t *p, uint32_t now_ms, uint8_t n, uint8_t pct, uint32_t seconds, uint8_t level,
                   cxp_acts_t *a)
{
    a->n = 0;
    p->proven = false;
    if (n == 0) {
        if (p->diag_hold) {
            p->diag_hold = false;
            if (p->stream && p->st != CXP_ST_OFF) {
                cxl_enter_settle(p, now_ms, a);
            } else {
                table_remove(p, a);
            }
        }
        return;
    }
    if (!table_allowed(p) || n < CXP_N_MIN || n > CXP_N_MAX || pct < CXP_PCT_MIN || pct > CXP_PCT_MAX) {
        return;
    }
    p->diag_hold = true;
    p->diag_used = true;
    p->diag_left_s = seconds;
    p->st = CXP_ST_WINDOW;
    bool force = level != CXP_HOLD_LEVEL_KEEP && p->stream && p->link.codec_has_levels;
    if (force) {
        if (level < best_level(p)) {
            level = best_level(p);
        }
        if (level > worst_of(&p->link)) {
            level = worst_of(&p->link);
        }
    }
    /* The safe order: going down the level first, going up the table first,
     * so that the link never carries a level the table in force does not
     * leave room for. */
    bool up = force && p->level_set && level < p->level;
    if (force && !up) {
        cxl_set_level(p, now_ms, a, level, COEX_R_HOLD);
    }
    table_install(p, a, n, pct, p->lead_ok ? CXP_LEAD_SHORT_US : 0);
    if (up) {
        cxl_set_level(p, now_ms, a, level, COEX_R_HOLD);
    }
    /* The limits of this period, for the status. */
    cxp_env_t e;
    cxp_env(p, &e);
    if (p->stream && p->link.codec_has_levels) {
        cxp_eval_src_set(&p->eval, &e, p->link.packet_us[p->level_set ? p->level : best_level(p)]);
    } else {
        cxp_eval_src_set(&p->eval, &e, p->link.packet_us[0]);
    }
    cxp_level_eval_t ev;
    cxp_eval(p, &ev);
    const cxp_cand_t *c = &ev.cand[n - 1];
    p->dec.mode = COEX_WINDOW;
    p->dec.period = n;
    p->dec.wifi_pct = pct;
    p->dec.floor_pct = c->floor_pct < pct ? c->floor_pct : pct;
    p->dec.max_pct = c->max_pct > pct ? c->max_pct : pct;
}

bool cxp_env_used(const cxp_t *p, cxp_env_t *e)
{
    memset(e, 0, sizeof(*e));
    if (!p->stream || p->link.role != COEX_ROLE_MASTER) {
        return false;
    }
    cxp_env(p, e);
    if (e->bi_us == 0) {
        return false;
    }
    if (p->used_r != 0) {
        e->r_bps = p->used_r;
    }
    if (p->used_g != 0) {
        e->g_fps = p->used_g;
    }
    if (p->used_tf != 0) {
        e->t_first_us = p->used_tf;
    }
    if (p->used_c != 0) {
        e->c10 = p->used_c;
    }
    return true;
}

bool cxp_record_update(const cxp_t *p, cxp_record_t *rec)
{
    if (p->diag_used) {
        /* A forced table or level says nothing the next stream may start
         * from. */
        return false;
    }
    bool ch = false;
    if (rec->version != CXP_RECORD_VERSION) {
        cxp_record_clear(rec);
        ch = true;
    }
    if (p->link.role == COEX_ROLE_MASTER) {
        const cxp_cap_t *c = &p->cap;
        if (c->kind == CXP_CAP_EXACT && c->n_meas > 0 && c->c10 >= c->lb_c10) {
            /* Only a measurement of this stream is stored as exact; it may
             * be above or below the record's value, never below what the
             * stream carried (that would limit every later stream). */
            if (rec->c10 != c->c10 || !rec->c_exact) {
                rec->c10 = (uint16_t)(c->c10 > 0xffffu ? 0xffffu : c->c10);
                rec->c_exact = 1;
                ch = true;
            }
        } else if (c->lb_c10 > rec->c10 && (rec->c_exact || c->kind != CXP_CAP_PRIOR)) {
            /* The stream carried more than the record says: an exact value
             * there (or this stream's, below what it carried) was wrong and
             * becomes the bound; a lower bound rises (above the prior, where
             * it says something). */
            rec->c10 = (uint16_t)(c->lb_c10 > 0xffffu ? 0xffffu : c->lb_c10);
            rec->c_exact = 0;
            ch = true;
        }
    }
    /* The top level's failures: one more for a stream that left it on its
     * evidence, one less for a stream that held it. Counted from the record the
     * stream started with, so that a second update of the same stream
     * gives the same count. */
    uint8_t top = best_level(p);
    uint8_t f0 = p->have_rec && p->rec.rate_hz == p->link.rate_hz ? p->rec.top_fails : 0;
    uint8_t f = f0;
    if (top < 8u && (p->failed_levels & (1u << top))) {
        f = f0 < CXP_TOP_FAILS_MAX ? (uint8_t)(f0 + 1u) : (uint8_t)CXP_TOP_FAILS_MAX;
    } else if (p->best_held == top && f0 > 0) {
        f = (uint8_t)(f0 - 1u);
    }
    if (rec->top_fails != f) {
        rec->top_fails = f;
        ch = true;
    }
    /* The best level held cleanly; a record of a better level is lowered
     * only when that level failed in this stream. */
    bool lower_ok = rec->level == 0xffu || p->best_held < rec->level || rec->rate_hz != p->link.rate_hz ||
                    (rec->level < 8u && (p->failed_levels & (1u << rec->level)));
    if (p->best_held != 0xffu && p->active_s >= CXP_RECORD_HELD_S && lower_ok &&
        (rec->level != p->best_held || rec->rate_hz != p->link.rate_hz)) {
        rec->level = p->best_held;
        rec->mode = (uint8_t)(p->table_on && p->level == p->best_held ? COEX_WINDOW : COEX_STOCK);
        rec->period = p->table_on && p->level == p->best_held ? p->n : 0;
        rec->rate_hz = p->link.rate_hz;
        ch = true;
    }
    return ch;
}

bool cxp_tcpip_raise(bool option, bool own_in_force, int core)
{
    return option && own_in_force && core == 0;
}
