/*
 * Pure logic of the coexistence policy; see coex_policy_logic.h. Integer arithmetic throughout: times in
 * microseconds, shares in hundredths of a percent (bp), capacity in tenths
 * of exchanges per second.
 *
 * This file: the once-per-second tick (cxp_tick), the settling of a new
 * stream, the check of the decision against the measured burst shape, the
 * end of a hold, and the valve, tight state and drop guard of the proven
 * table. The
 * rest of the logic, listed in coex_policy_logic.cmake:
 *   coex_policy_names.c   names of the enumerations
 *   coex_policy_decide.c  budget arithmetic and the decision per stream
 *   coex_policy_est.c     link-capacity and source-rate estimates
 *   coex_policy_check.c   table image, self-check, behaviour check, watch
 *   coex_policy_tap.c     receive tap and TCP tracker (per received frame)
 *   coex_policy_class.c   once-per-second sample and its classification
 *   coex_policy_sm.c      record, state machine, events, level and table
 * coex_policy_logic_int.h carries what these files share.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

static bool moved(uint32_t a, uint32_t b)
{
    uint32_t d = a > b ? a - b : b - a;
    return (uint64_t)d * 100u > (uint64_t)b * CXP_SHAPE_MOVED_PCT;
}

/*
 * The decision at the end of settle took the burst shape's defaults, since
 * only an own table's windows measure it. Once they have, and it moved from
 * what the decision used, the period in force is checked once with it; if
 * it no longer passes, the decision is taken again from the level in force
 * (another period, or a lower level). Never a better level. Within the
 * level gap, tried again the next second.
 */
static cxp_rule_t shape_check(cxp_t *p, uint32_t now, cxp_acts_t *a)
{
    if (p->shape_checked || p->t_first_us == 0 || !p->table_on || p->n < CXP_N_MIN || p->n > CXP_N_MAX) {
        return CXP_RULE_NONE;
    }
    cxp_env_t e;
    cxp_env(p, &e);
    if (!moved(e.g_fps, p->used_g) && !moved(e.t_first_us, p->used_tf)) {
        p->shape_checked = true;
        return CXP_RULE_NONE;
    }
    cxp_level_eval_t ev;
    cxp_eval_level(&e, p->link.packet_us[p->link.codec_has_levels ? p->level : 0], &ev);
    if (ev.cand[p->n - 1u].fail == CXP_CAND_OK) {
        p->shape_checked = true;
        return CXP_RULE_NONE;
    }
    if (p->level_set && !elapsed_ms(now, p->level_ms, CXP_LEVEL_GAP_S * 1000u)) {
        return CXP_RULE_NONE;
    }
    p->shape_checked = true;
    coex_decision_t d;
    cxl_decide(p, p->level, &d);
    if (d.reason == COEX_R_NONE && d.level_limit > best_level(p)) {
        d.reason = COEX_R_WIFI;
    }
    uint8_t level = p->level;
    cxl_apply_decision(p, now, &d, a);
    return d.level_limit != level ? CXP_RULE_LEVEL_DOWN : CXP_RULE_NEXT_PERIOD;
}

/*
 * The best level a new decision may take: while the drop guard holds the
 * level down (coex_policy_dropg.h), one below the link's best, so that only
 * the guard's own return goes back up; otherwise the link's best.
 */
static uint8_t dropg_floor(const cxp_t *p)
{
    const uint8_t best = best_level(p);
    if (p->dropg_on && p->dropg.down && best + 1u <= p->link.level_worst) {
        return (uint8_t)(best + 1u);
    }
    return best;
}

static bool settle_step(cxp_t *p, uint32_t now, const cxp_sec_t *sec, cxp_acts_t *a)
{
    p->settle_s++;
    cxp_env_t e;
    cxp_env(p, &e);
    bool calm = e.r_bps == 0 ||
                (uint64_t)sec->oct * 8u * CXP_CATCHUP_DEN < (uint64_t)e.r_bps * CXP_CATCHUP_NUM;
    p->catchup_s = calm ? (uint8_t)(p->catchup_s < 255 ? p->catchup_s + 1 : 255) : 0;

    coex_decision_t d;
    cxl_decide(p, best_level(p), &d);
    bool rec_held = p->have_rec && p->rec.level == d.level_limit && p->rec.mode == (uint8_t)d.mode &&
                    p->rec.period == d.period && p->rec.rate_hz == p->link.rate_hz;
    p->settle_need_s = rec_held ? CXP_SETTLE_KNOWN_S : CXP_SETTLE_S;
    bool over = (p->settle_s >= p->settle_need_s && p->catchup_s >= CXP_CATCHUP_S) || p->settle_s >= CXP_SETTLE_MAX_S;
    if (!over || (p->assoc && !elapsed_ms(now, p->assoc_ms, CXP_ASSOC_WAIT_S * 1000u))) {
        return false;
    }
    /* The catch-up burst is not the stream's rate. */
    cxp_rate_init(&p->rate, p->rate.announced_bps);
    cxl_decide(p, best_level(p), &d);
    /* The stream starts at the decided level and keeps it. */
    p->settle_plan = rec_held ? CXP_PLAN_RECORD : CXP_PLAN_DECIDED;
    cxl_apply_decision(p, now, &d, a);
    /* A stream that starts on the stock table needed no own table at this
     * level: a later estimate does not give it one (hysteresis). */
    if (d.mode == COEX_STOCK && d.fits && p->link.role == COEX_ROLE_MASTER) {
        uint32_t pkt_us = p->link.packet_us[p->link.codec_has_levels ? d.level_limit : 0];
        uint32_t pps_m = pkt_us ? 1000000000u / pkt_us : 0;
        if (pps_m > p->stock_pps_m) {
            p->stock_pps_m = pps_m;
        }
    }
    return true;
}

static void tick_main(cxp_t *p, uint32_t now_ms, const coex_sample_t *s, cxp_acts_t *a)
{
    a->n = 0;
    p->last_rule = CXP_RULE_NONE;
    p->last_rule_applied = false;
    if (!p->have_prev) {
        p->prev = *s;
        p->have_prev = true;
        return;
    }
    cxp_sec_t sec;
    cxp_sample_delta(&p->prev, s, &sec);
    /* Changes made before this sample fell into its second; the actions of
     * this tick mark the next one. */
    bool mixed = p->cap_mixed;
    p->cap_mixed = false;
    bool fmt_changed = s->src_codec != p->prev.src_codec || s->src_bits != p->prev.src_bits ||
                       s->src_rate_hz != p->prev.src_rate_hz;

    /* Burst shape on this association: g and t_first replace the defaults
     * once enough windows with a burst were seen. Only seconds wholly on
     * an own table count: the arithmetic is about its windows, each of
     * which drains a period's backlog. A window of the library's table is
     * short and refilled while it runs, so its last frame comes at the
     * stream's own pace (g too low) and its first later; at a stream's
     * start or restart the catch-up shapes the windows as well. */
    bool own_second = p->table_on && p->st == CXP_ST_WINDOW && !mixed && !sec.restart && p->cls.restart_s == 0;
    if (p->assoc && own_second) {
        p->burst_n += s->burst_n - p->prev.burst_n;
        p->burst_first_us += s->burst_first_us - p->prev.burst_first_us;
        p->burst_frames += s->burst_frames - p->prev.burst_frames;
        p->burst_us += s->burst_us - p->prev.burst_us;
        if (p->burst_n >= CXP_BURST_SUM_MAX) {
            p->burst_n /= 2u;
            p->burst_first_us /= 2u;
            p->burst_frames /= 2u;
            p->burst_us /= 2u;
        }
        if (p->burst_n >= CXP_BURST_MIN && p->burst_us > 0 && p->burst_frames > p->burst_n) {
            uint64_t g = (uint64_t)(p->burst_frames - p->burst_n) * 1000000u / p->burst_us;
            if (g >= CXP_G_MIN_FPS && g <= CXP_G_MAX_FPS) {
                p->g_fps = (uint32_t)g;
            }
            p->t_first_us = p->burst_first_us / p->burst_n;
        }
    }
    p->prev = *s;
    if ((p->susp & CXP_SUSP_WIFI) && p->assoc && elapsed_ms(now_ms, p->assoc_ms, CXP_ASSOC_WAIT_S * 1000u)) {
        p->susp &= (uint8_t)~CXP_SUSP_WIFI;
    }
    if (!p->stream) {
        return;
    }
    if (fmt_changed && s->src_codec != COEX_SRC_NONE) {
        p->rate.announced_bps = cxp_rate_announced(s->src_codec, s->src_bits, s->src_rate_hz, 2);
    }

    /* Second ACL link. */
    cxp_rule_t pre = CXP_RULE_NONE; /* the rule of a change before the classification */
    if (s->acl_links > 1) {
        p->acl_gone_s = 0;
        if (!(p->susp & CXP_SUSP_ACL)) {
            cxl_enter_suspend(p, now_ms, CXP_SUSP_ACL, a);
            pre = a->n > 0 ? CXP_RULE_SUSPEND : pre;
        }
    } else if (p->susp & CXP_SUSP_ACL) {
        if (++p->acl_gone_s >= CXP_ACL_WAIT_S) {
            p->susp &= (uint8_t)~CXP_SUSP_ACL;
        }
    }
    /* The library selected another table (paging, inquiry). */
    if (s->lib_other_table) {
        if (++p->other_s > CXP_OTHER_TABLE_S && !(p->susp & CXP_SUSP_OTHER) && p->st != CXP_ST_IDLE &&
            p->st != CXP_ST_OFF) {
            cxl_enter_suspend(p, now_ms, CXP_SUSP_OTHER, a);
            pre = a->n > 0 ? CXP_RULE_SUSPEND : pre;
        }
    } else {
        p->other_s = 0;
        p->susp &= (uint8_t)~CXP_SUSP_OTHER;
    }
    if (p->st == CXP_ST_SUSPEND && p->susp == 0) {
        cxl_enter_settle(p, now_ms, a);
        pre = CXP_RULE_RESUME;
    }
    p->last_rule = pre;
    p->last_rule_applied = pre != CXP_RULE_NONE;

    cxp_env_t e;
    cxp_env(p, &e);
    if (sec.restart && cxp_class_graces_restart(&p->cls)) {
        /* A track change restarts the player's stream inside the audio
         * stream: the grace of a table change. */
        p->dwell_until = p->active_s + CXP_DWELL_S;
    }
    bool dwell = p->active_s < p->dwell_until;
    if (p->idle && !cxp_sec_idle(&sec, e.r_bps)) {
        p->cls.grace_burst = true; /* resume: its burst may complete in this second */
    }
    cxp_classify(&p->cls, &sec, e.r_bps, dwell, &p->last_class);
    bool idle = p->last_class.wifi == CXP_WIFI_IDLE;
    p->idle = idle;
    if (idle) {
        return; /* no change, timers stopped */
    }
    /* Only seconds with the stream flowing go into its rate, and not the
     * server's catch-up while settling or after a restart of its stream. */
    if (p->st != CXP_ST_SETTLE && p->cls.restart_s == 0) {
        cxp_rate_second(&p->rate, sec.oct);
    }
    p->active_s++;

    /* The link's capacity from this second, with the share of the
     * table that was in force for all of it: the one before this tick's
     * actions, and not a second in which the table or the level changed. */
    if (p->link.role == COEX_ROLE_MASTER && p->st != CXP_ST_SUSPEND && p->st != CXP_ST_OFF) {
        if (mixed || s->lib_other_table || s->acl_links > 1) {
            cxp_cap_skip(&p->cap);
        } else {
            if (p->st == CXP_ST_SETTLE || p->cls.restart_s > 0) {
                /* Settle and the grace of a restart: the catch-up and the
                 * encoder's restart shape the refusals, not the link. What
                 * a clean second carried still counts. */
                cxp_cap_hold(&p->cap);
            }
            uint32_t share = p->table_on ? BP_ALL - p->pct * 100u : p->cfg.stock_bt_pct * 100u;
            uint32_t pkt_us = p->link.packet_us[p->link.codec_has_levels && p->level_set ? p->level : 0];
            uint32_t pps_m = pkt_us ? 1000000000u / pkt_us : 0;
            cxp_cap_second(&p->cap, sec.pkts, sec.refused, share, pps_m);
        }
    }

    bool bad = p->last_class.wifi == CXP_WIFI_FAILING || p->last_class.wifi == CXP_WIFI_STRESSED;

    /* What the stock table carries in this stream: the level in force ran
     * on it for CXP_STOCK_HELD_S without a fault. Kept for the stream, so
     * that a later estimate does not give that level an own table. */
    if (!p->table_on && p->level_set && p->link.role == COEX_ROLE_MASTER &&
        (p->st == CXP_ST_SETTLE || p->st == CXP_ST_STOCK || p->st == CXP_ST_HOLD)) {
        uint32_t pkt_us = p->link.packet_us[p->link.codec_has_levels ? p->level : 0];
        uint32_t pps_m = pkt_us ? 1000000000u / pkt_us : 0;
        if (mixed || pps_m != p->stock_try_pps_m || p->last_class.bt_short || bad) {
            p->stock_ok_s = 0;
            p->stock_try_pps_m = pps_m;
        } else if (p->stock_ok_s < 0xffffu && ++p->stock_ok_s >= CXP_STOCK_HELD_S && pps_m > p->stock_pps_m) {
            p->stock_pps_m = pps_m;
        }
    } else {
        p->stock_ok_s = 0;
    }
    cxp_rule_t r = CXP_RULE_NONE;
    switch (p->st) {
    case CXP_ST_SETTLE:
        if (bad) {
            p->wifi_bad_stock++;
            r = CXP_RULE_STOCK_BAD;
        }
        if (settle_step(p, now_ms, &sec, a)) {
            r = CXP_RULE_SETTLE;
        }
        break;
    case CXP_ST_HOLD:
        if (bad) {
            p->wifi_bad_stock++;
            r = CXP_RULE_STOCK_BAD;
        }
        if (p->hold_left_s > 0) {
            p->hold_left_s--;
        }
        if (p->hold_left_s == 0 && !bad) {
            /* The decision again (not above a level the drop guard holds). */
            coex_decision_t d;
            cxl_decide(p, dropg_floor(p), &d);
            cxl_apply_decision(p, now_ms, &d, a);
            r = CXP_RULE_HOLD_END;
        }
        break;
    case CXP_ST_STOCK:
        if (bad) {
            p->wifi_bad_stock++;
            r = CXP_RULE_STOCK_BAD;
        }
        p->short_floor_s = p->last_class.bt_short ? (uint8_t)(p->short_floor_s < 255u ? p->short_floor_s + 1u : 255u) : 0;
        if (p->short_floor_s >= CXP_AT_LIMIT_S) {
            /* Short on the stock table: it does not carry this level after
             * all. */
            p->stock_pps_m = 0;
        }
        break;
    case CXP_ST_WINDOW:
        if (p->diag_hold) {
            if (p->diag_left_s > 0 && --p->diag_left_s == 0) {
                p->diag_hold = false;
                cxl_enter_settle(p, now_ms, a);
                p->last_rule = CXP_RULE_HOLD_END;
                p->last_rule_applied = true;
                return;
            }
            p->last_rule = CXP_RULE_NONE;
            return;
        }
        r = shape_check(p, now_ms, a);
        break;
    default:
        break;
    }

    if (p->st == CXP_ST_STOCK || p->st == CXP_ST_WINDOW) {
        p->held_level_s++;
        if (p->held_level_s >= CXP_RECORD_HELD_S && (p->best_held == 0xffu || p->level < p->best_held)) {
            p->best_held = p->level;
        }
    }
    if (r == CXP_RULE_NONE && pre != CXP_RULE_NONE) {
        return; /* the suspend or resume of this tick stays the rule shown */
    }
    p->last_rule = r;
    p->last_rule_applied = r != CXP_RULE_NONE && r != CXP_RULE_STOCK_BAD;
}

/* The proven table's valve (coex_policy_valve.h): its state follows the
 * stream every second; while the proven table is in force, the wide state
 * puts the wide share and the valve's level in, the steady state the proven
 * share (the tight one while the tight state is in) and the level the
 * decision had. Going down, the level goes first and the share after;
 * going up, the share first. */
/* Lowers the level to `level` for the valve (reason COEX_R_SETTLE) or the
 * drop guard (COEX_R_DROPS), remembering the decision's. The guard's reason
 * is put in even when the level is already that low, so that the status
 * says why the level stays there. Neither reason marks the level left as
 * failed: a stream start and a short run of drops say nothing about what
 * the link carries once it has settled. */
static void valve_lower(cxp_t *p, uint32_t now_ms, cxp_acts_t *a, uint8_t level, coex_reason_t why)
{
    bool change = p->level != level || (why == COEX_R_DROPS && p->level_reason != why);
    if (p->level_set && change && level > best_level(p)) {
        if (p->valve_level == 0xffu) {
            p->valve_level = p->level;
            p->valve_reason = p->level_reason;
        }
        cxl_set_level(p, now_ms, a, level, why);
    }
}

static void valve_tick(cxp_t *p, uint32_t now_ms, const coex_sample_t *s, bool restart, uint32_t drops,
                       uint32_t ovf, cxp_acts_t *a)
{
    cxv_in_t in = {
        .stream = p->stream,
        .playing = s->ss_stream,
        .restart = restart,
        .to_play_valid = s->ss_start_valid,
        .to_play_ms = s->ss_to_play_ms,
        .lead_valid = s->ss_lead_valid,
        .lead_ms = s->ss_lead_ms,
        .fed = s->ss_clock_fed,
    };
    cxv_step(&p->valve, &p->valve_cfg, &in);
    /* The drop guard judges the send side while the valve is steady on the proven table. */
    const bool in_force = cxp_proven_in_force(p) && p->link.codec_has_levels;
    cxd_in_t din = {
        .on = p->dropg_on,
        .restart = restart,
        .top = p->level_set && p->level == best_level(p),
        .steady = in_force && p->valve.st == CXV_STEADY,
        .drops = drops,
    };
    const cxd_act_t dact = cxd_step(&p->dropg, &p->dropg_cfg, &din);
    /* The tight state judges the send side on the same condition, and
     * only while the player reports what it holds; otherwise it yields. */
    cxk_in_t kin = {
        .on = p->tight_on,
        .restart = restart,
        .steady = din.steady && (s->ss_lead_valid || s->ss_start_valid),
        .ovf = ovf,
    };
    const bool kchg = cxk_step(&p->tight, &p->tight_cfg, &kin);
    /* Without the player's figures (a replay of an older trace, a build
     * without the measure) nothing is applied. */
    if (!cxp_proven_in_force(p) || !p->link.codec_has_levels || !(s->ss_lead_valid || s->ss_start_valid)) {
        /* Whatever took the proven table away decided the level as well. */
        if (!cxp_proven_in_force(p)) {
            p->valve_level = 0xffu;
        }
        return;
    }
    uint8_t n0 = a->n;
    if (a->n + 2u > CXP_ACTS_MAX) {
        return; /* this tick's other actions first; the next tick compares again */
    }
    bool heavy = p->valve_on && cxv_heavy(&p->valve);
    bool wide = p->valve_on && cxv_wide(&p->valve);
    if (heavy) {
        /* No audio due: the lowest level of the link, Wi-Fi most of the air. */
        uint8_t lw = p->link.level_worst < COEX_LEVELS_MAX ? p->link.level_worst : CXP_VALVE_LEVEL;
        valve_lower(p, now_ms, a, lw > CXP_VALVE_LEVEL ? lw : CXP_VALVE_LEVEL, COEX_R_SETTLE);
        cxl_table_install_share(p, a, p->valve_heavy_pct, p->dec.lead_us);
    } else if (wide) {
        valve_lower(p, now_ms, a, CXP_VALVE_LEVEL, COEX_R_SETTLE);
        cxl_table_install_share(p, a, p->valve_pct, p->dec.lead_us);
    } else {
        cxl_table_install_share(p, a, cxk_tight(&p->tight) ? CXP_TIGHT_PCT : CXP_PROVEN_PCT, p->dec.lead_us);
        if (p->dropg.down) {
            /* one level below the link's best, never further */
            uint8_t lv = (uint8_t)(best_level(p) + 1u);
            if (lv <= p->link.level_worst) {
                valve_lower(p, now_ms, a, lv, COEX_R_DROPS);
            }
        } else if (p->valve_level != 0xffu) {
            cxl_set_level(p, now_ms, a, p->valve_level, p->valve_reason);
            p->valve_level = 0xffu;
        }
    }
    if (a->n != n0) {
        p->last_rule = heavy ? CXP_RULE_VALVE_HEAVY
                       : wide ? CXP_RULE_VALVE_WIDE
                       : kchg && dact == CXD_NONE ? (cxk_tight(&p->tight) ? CXP_RULE_TIGHT_IN : CXP_RULE_TIGHT_OUT)
                       : dact == CXD_FALL || p->dropg.down ? CXP_RULE_DROP_FALL
                       : dact == CXD_RETURN ? CXP_RULE_DROP_RETURN
                                            : CXP_RULE_VALVE_NARROW;
        p->last_rule_applied = true;
    }
}

bool cxp_proven_in_force(const cxp_t *p)
{
    return p->proven && p->table_on && p->st == CXP_ST_WINDOW && !p->diag_hold;
}

void cxp_tick(cxp_t *p, uint32_t now_ms, const coex_sample_t *s, cxp_acts_t *a)
{
    bool had_prev = p->have_prev;
    bool restart = had_prev && (s->ss_starts != p->prev.ss_starts || (s->ss_stream && !p->prev.ss_stream) ||
                                s->src_rate_hz != p->prev.src_rate_hz);
    uint32_t drops = had_prev ? (s->bt_send_full - p->prev.bt_send_full) + (s->bt_txq_overflow - p->prev.bt_txq_overflow)
                              : 0u;
    uint32_t ovf = had_prev ? s->bt_txq_lines - p->prev.bt_txq_lines : 0u;
    tick_main(p, now_ms, s, a);
    if (had_prev) {
        valve_tick(p, now_ms, s, restart, drops, ovf, a);
    }
}

void cxp_dropg_set(cxp_t *p, bool on)
{
    p->dropg_on = on;
}

void cxp_tight_set(cxp_t *p, bool on)
{
    p->tight_on = on;
}

void cxp_valve_set(cxp_t *p, bool on, uint8_t pct)
{
    p->valve_on = on;
    if (pct >= CXP_PCT_MIN && pct <= CXP_PCT_MAX) {
        p->valve_pct = pct;
    }
}
