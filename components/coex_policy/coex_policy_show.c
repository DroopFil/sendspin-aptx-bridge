/*
 * Text of the coexistence policy's glue core; see coex_policy_show.h. Only
 * the readers call these, on numbers the core handed over.
 */

#include "coex_policy_show.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "coex_policy_text.h"

static size_t clamp(int n, size_t len)
{
    return n < 0 ? 0 : (size_t)n >= len ? len - 1 : (size_t)n;
}

const char *cxg_level_name(uint8_t level)
{
    static const char *const names[] = { "HQ", "SQ", "Q0", "Q1", "MQ" };
    return level < sizeof(names) / sizeof(names[0]) ? names[level] : "-";
}

/* --- Guards and notes ------------------------------------------------------------ */

size_t cxg_guard_text(const cxg_guard_t *gd, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    int n;
    switch ((cxg_guard_kind_t)gd->kind) {
    case CXG_GUARD_ABSENT:
        n = snprintf(buf, len, "%s", gd->code == CXG_ABSENT_LIBS ? "libs" : "config");
        break;
    case CXG_GUARD_CHECK:
        n = snprintf(buf, len, "check:%s", cxp_check_name((cxp_check_t)gd->code));
        break;
    case CXG_GUARD_INSTALL:
        n = snprintf(buf, len, "install:%s", cxr_err_name((cxr_err_t)gd->code));
        break;
    case CXG_GUARD_BEHAVIOUR:
        n = snprintf(buf, len, "behaviour:%s", cxp_behav_name((cxp_behav_t)gd->code));
        break;
    case CXG_GUARD_WATCH:
        n = snprintf(buf, len, "watch:%s", cxp_ptr_name((cxp_ptr_t)gd->code));
        break;
    default:
        buf[0] = 0;
        return 0;
    }
    return clamp(n, len);
}

bool cxg_note_warn(const cxg_note_t *n)
{
    return n->id != CXG_NOTE_NOT_IN_BUILD && n->id != CXG_NOTE_SELFCHECK_PASS;
}

size_t cxg_note_text(const cxg_note_t *nt, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    int n;
    switch ((cxg_note_id_t)nt->id) {
    case CXG_NOTE_GUARD_OFF: {
        cxg_guard_t gd = { .kind = nt->b, .code = nt->c };
        char what[32];
        cxg_guard_text(&gd, what, sizeof(what));
        n = snprintf(buf, len, "own table off for this %s: %s", nt->a ? "boot" : "stream", what);
        break;
    }
    case CXG_NOTE_LEAD_OFF:
        n = snprintf(buf, len, "lead write off for this boot: its guard refused it");
        break;
    case CXG_NOTE_NOT_IN_BUILD:
        n = snprintf(buf, len, "own table not in this build (%s): the library's scheme, the level it carries",
                     nt->a == CXG_ABSENT_LIBS ? "libs" : "config");
        break;
    case CXG_NOTE_SELFCHECK_PASS:
        n = snprintf(buf, len, "self-check of the scheme table passed; library table %u/%u", nt->a, nt->b);
        break;
    case CXG_NOTE_SELFCHECK_FAIL:
        n = snprintf(buf, len, "self-check failed (check:%s): disabled%s%s%s", cxp_check_name((cxp_check_t)nt->a),
                     (nt->b & CXP_DIS_TABLE) ? " table" : "", (nt->b & CXP_DIS_LEAD) ? " lead" : "",
                     (nt->b & CXP_DIS_DTIM) ? " dtim" : "");
        break;
    case CXG_NOTE_RECHECK_FAIL:
        n = snprintf(buf, len, "self-check failed (check:%s)", cxp_check_name((cxp_check_t)nt->a));
        break;
    case CXG_NOTE_HOOKS_FAIL:
        n = snprintf(buf, len, "self-check failed (check:%s): the policy would be blind, own table off",
                     cxp_check_name((cxp_check_t)nt->a));
        break;
    case CXG_NOTE_BEHAV_PERIOD:
        n = snprintf(buf, len, "behaviour check failed (%s, median of %" PRIu32 " distances %" PRIu32
                               " us): own table removed",
                     cxp_behav_name((cxp_behav_t)nt->a), nt->v[0], nt->v[1]);
        break;
    case CXG_NOTE_BEHAV_BT:
        n = snprintf(buf, len, "behaviour check failed (%s, packets %" PRIu32 "/s over %u s, %" PRIu32
                               "/s expected, %" PRIu32 "/s before): own table removed, counted for this stream only",
                     cxp_behav_name(CXP_BEHAV_BT), nt->v[0], nt->a, nt->v[1], nt->v[2]);
        break;
    default:
        n = snprintf(buf, len, "note %u", nt->id);
        break;
    }
    return clamp(n, len);
}

size_t cxg_hold_text(cxg_hold_res_t r, const cxg_snap_t *s, uint8_t level, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    int n;
    switch (r) {
    case CXG_HOLD_OK:
        buf[0] = 0;
        return 0;
    case CXG_HOLD_NOT_STARTED:
        n = snprintf(buf, len, "the scheme has not started yet");
        break;
    case CXG_HOLD_NO_STREAM:
        n = snprintf(buf, len, "no stream");
        break;
    case CXG_HOLD_GUARD:
        if (s->guard.kind != CXG_GUARD_NONE) {
            return cxg_guard_text(&s->guard, buf, len);
        }
        n = snprintf(buf, len, "own table disabled");
        break;
    case CXG_HOLD_SETTING_STOCK:
        n = snprintf(buf, len, "setting coex=stock");
        break;
    case CXG_HOLD_LEVEL_ABOVE:
        n = snprintf(buf, len, "%s is above what the ldac setting and the link allow (%s); raise the setting first",
                     cxg_level_name(level), cxg_level_name(s->link_level_best));
        break;
    case CXG_HOLD_RANGE:
    default:
        n = snprintf(buf, len, "out of range");
        break;
    }
    return clamp(n, len);
}

/* --- Status and CX line ------------------------------------------------------------ */

size_t cxg_status_text(const cxg_snap_t *s, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    int n;
    if (s->st == CXP_ST_OFF && s->off_reason == COEX_R_GUARD && s->guard.kind != CXG_GUARD_NONE) {
        char what[32];
        cxg_guard_text(&s->guard, what, sizeof(what));
        n = snprintf(buf, len, "off(guard:%s)", what);
    } else {
        char st[32];
        cxp_state_text((cxp_state_t)s->st, s->n, s->pct, s->hold_left_s, (coex_reason_t)s->off_reason, st,
                       sizeof(st));
        n = snprintf(buf, len, "%s", st);
    }
    size_t o = clamp(n, len);
    if (s->stream && s->codec_has_levels && o < len - 1) {
        coex_reason_t why = s->level_set ? (coex_reason_t)s->level_reason : COEX_R_NONE;
        if (why != COEX_R_NONE) {
            n = snprintf(buf + o, len - o, " ldac=%s(%s)", cxg_level_name(s->link_level), cxp_reason_name(why));
        } else {
            n = snprintf(buf + o, len - o, " ldac=%s", cxg_level_name(s->link_level));
        }
        if (n > 0) {
            o += (size_t)n < len - o ? (size_t)n : len - o - 1;
        }
    }
    return o;
}

/* x.y of a value in thousandths. */
static void milli(char *buf, size_t len, uint32_t v)
{
    snprintf(buf, len, "%" PRIu32 ".%" PRIu32, v / 1000u, (v % 1000u) / 100u);
}

size_t cxg_cx_text(const cxg_snap_t *s, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    uint32_t w_ms = s->table_on && s->bi_us ? (uint32_t)((uint64_t)s->pct * s->n * s->bi_us / 100000u) : 0u;
    char ts[32];
    if (s->ts_counting) {
        snprintf(ts, sizeof(ts), "%" PRIu32 "/%" PRIu32, s->unans, s->bursts);
    } else {
        snprintf(ts, sizeof(ts), "off");
    }
    char g_s[16], tf_s[16];
    milli(g_s, sizeof(g_s), s->g_fps);        /* frames per ms */
    milli(tf_s, sizeof(tf_s), s->t_first_us); /* ms */
    char cap = s->cap_kind == CXP_CAP_EXACT ? 'x' : s->cap_kind == CXP_CAP_LOWER ? '^' : '~';
    char dtim[8];
    if (s->dtim) {
        snprintf(dtim, sizeof(dtim), "%u", s->dtim);
    } else {
        snprintf(dtim, sizeof(dtim), "?");
    }
    char guard[32];
    if (s->guard.kind == CXG_GUARD_NONE) {
        snprintf(guard, sizeof(guard), "ok");
    } else {
        cxg_guard_text(&s->guard, guard, sizeof(guard));
    }
    int n = snprintf(
        buf, len,
        "st=%s n=%u w=%u/%" PRIu32 "ms fl=%u mx=%u lead=%" PRIu32 " sat=%" PRIu32 "/%" PRIu32 " ts=%s lost=%" PRIu32
        " loss=%" PRIu32 " cap=%" PRIu32 "%c need=%" PRIu32 " src=%" PRIu32 " g=%s tf=%s bi=%" PRIu32 "%s dtim=%s"
        " lim=%s/%s chg=%" PRIu32 " fail=%u inst=%" PRIu32 " guard=%s rule=%s%s",
        cxp_state_name((cxp_state_t)s->st), s->table_on ? s->n : 0u, s->table_on ? s->pct : 0u, w_ms, s->floor_pct,
        s->max_pct, s->lead_us, s->sat, s->win, ts, s->lost, s->repairs, s->cap_c10 / 10u, cap, s->need_bt_bp / 100u,
        s->r_bps / 1000u, g_s, tf_s, s->bi_us, s->bi_guessed ? "?" : "", dtim,
        s->level_set ? cxg_level_name(s->level) : "-",
        s->level_set && s->level_reason != COEX_R_NONE ? cxp_reason_name((coex_reason_t)s->level_reason) : "-",
        s->table_changes, (unsigned)s->fails, s->installs, guard, cxp_rule_name((cxp_rule_t)s->last_rule),
        s->last_rule != CXP_RULE_NONE && !s->last_rule_applied ? "*" : "");
    {
        /* The proven table's valve: state, wide share, audio held on the
         * device; entries into the start phase, ways up, falls back; seconds
         * wide; length of the last and the longest wide phase that went up;
         * entries into HEAVY, of them ended straight at the proven share and
         * level, ended short of the mark, seconds in it; the lead when the
         * last one ended. */
        size_t o0 = clamp(n, len);
        char held[16];
        if (s->held_valid) {
            snprintf(held, sizeof(held), "%" PRId32, s->held_ms);
        } else {
            snprintf(held, sizeof(held), "-");
        }
        n = snprintf(buf + o0, len - o0,
                     " vlv=%s%s/%u held=%s vst=%" PRIu32 "/%" PRIu32 "/%" PRIu32 " wide=%" PRIu32 "s tup=%" PRIu32
                     "/%" PRIu32 "s hvy=%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32 "s sw=%" PRId32,
                     cxv_state_name((cxv_state_t)s->valve_st), s->valve_on ? "" : "(off)", s->valve_pct, held,
                     s->valve_starts, s->valve_ups, s->valve_falls, s->valve_wide_s, s->valve_last_up_s,
                     s->valve_max_up_s, s->valve_heavies, s->valve_direct, s->valve_shorts, s->valve_heavy_s,
                     s->valve_switch_lead_ms == INT32_MIN ? -1 : s->valve_switch_lead_ms);
        n = (int)(o0 + clamp(n, len - o0));
    }
    {
        /* The drop guard: state, falls and returns, the hold in force,
         * packets dropped by the sender at the top level and below it. */
        size_t o1 = clamp(n, len);
        n = snprintf(buf + o1, len - o1, " dg=%s%s/%" PRIu32 "/%" PRIu32 "/%us drops=%" PRIu32 "/%" PRIu32,
                     s->dg_down ? "down" : "top", s->dg_on ? "" : "(off)", s->dg_falls, s->dg_returns,
                     (unsigned)s->dg_hold, s->dg_drops_top, s->dg_drops_low);
        n = (int)(o1 + clamp(n, len - o1));
    }
    {
        /* The tight state: state, entries, seconds in it, bounded runs, yields to the valve. */
        size_t o2 = clamp(n, len);
        n = snprintf(buf + o2, len - o2, " tgt=%s%s/%" PRIu32 "/%" PRIu32 "s/%" PRIu32 "/%" PRIu32,
                     cxk_state_name((cxk_state_t)s->tk_st), s->tk_on ? "" : "(off)", s->tk_entries, s->tk_secs,
                     s->tk_bounded, s->tk_yields);
        n = (int)(o2 + clamp(n, len - o2));
    }
    return clamp(n, len);
}

/* --- Details of the decision in force ------------------------------------------------- */

static const char *level_label(const cxg_detail_t *d, uint8_t level)
{
    return d->codec_has_levels ? cxg_level_name(level) : "-";
}

/* Best level the setting and the link allow (0 without levels). */
static uint8_t best_allowed(const cxg_detail_t *d)
{
    return d->codec_has_levels ? d->level_best : 0;
}

static size_t fmt_cand(const cxp_cand_t *c, const char *lvl, unsigned i, char *buf, size_t len)
{
    int n = snprintf(buf, len,
                     "cand %s N=%u %s fl=%u mx=%u st=%u%s slack=%" PRId32 " wneed=%" PRIu32 "us frames=%" PRIu32
                     ".%03" PRIu32 " cover=%u/%u",
                     lvl, (unsigned)(i + 1u), c->fail == CXP_CAND_OK ? "ok" : cxp_cand_fail_name(c->fail),
                     c->floor_pct, c->max_pct, c->start_pct, c->tight ? "(tight)" : "", c->slack_bp, c->w_need_us,
                     c->frames_m / 1000u, c->frames_m % 1000u, c->cover_gcd, (unsigned)(i + 1u));
    return clamp(n, len);
}

size_t cxg_cand_line(const cxg_detail_t *d, unsigned i, char *buf, size_t len)
{
    if (i >= CXP_N_MAX || len == 0) {
        return 0;
    }
    uint8_t lvl = d->level_set ? d->level : (d->codec_has_levels ? d->level_best : 0);
    return fmt_cand(&d->eval.cand[i], level_label(d, lvl), i, buf, len);
}

unsigned cxg_refused_levels(const cxg_detail_t *d)
{
    if (!d->stream || !d->level_set || !d->codec_has_levels || d->level <= best_allowed(d)) {
        return 0;
    }
    return (unsigned)(d->level - best_allowed(d));
}

/* A level evaluated with the inputs the decision in force was taken with. */
static bool level_eval(const cxg_detail_t *d, uint8_t level, cxp_level_eval_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!d->env_ok || level >= COEX_LEVELS_MAX || (!d->codec_has_levels && level != 0) || d->packet_us[level] == 0) {
        return false;
    }
    cxp_eval_level(&d->env_used, d->packet_us[level], out);
    return true;
}

size_t cxg_level_line(const cxg_detail_t *d, unsigned k, int cand, char *buf, size_t len)
{
    if (len == 0 || cand >= (int)CXP_N_MAX) {
        return 0;
    }
    unsigned refused = cxg_refused_levels(d);
    if (k > refused) {
        return 0;
    }
    uint8_t lvl = (uint8_t)(best_allowed(d) + k);
    if (k == refused) {
        /* The level in force, as the rules read it. */
        if (cand >= 0) {
            return cxg_cand_line(d, (unsigned)cand, buf, len);
        }
        if (!d->level_set) {
            lvl = best_allowed(d);
        }
        const char *mode = d->table_on ? "window" : "stock";
        bool why = d->level_set && d->level_reason != COEX_R_NONE;
        int n = snprintf(buf, len, "level %s %s in force%s%s", level_label(d, lvl), mode, why ? ", reason " : "",
                         why ? cxp_reason_name((coex_reason_t)d->level_reason) : "");
        return clamp(n, len);
    }
    cxp_level_eval_t ev;
    if (!level_eval(d, lvl, &ev)) {
        int n = cand < 0 ? snprintf(buf, len, "level %s not evaluated (no master link or no association)",
                                    level_label(d, lvl))
                         : 0;
        return n <= 0 ? 0 : clamp(n, len);
    }
    if (cand >= 0) {
        return fmt_cand(&ev.cand[cand], level_label(d, lvl), (unsigned)cand, buf, len);
    }
    char fit[24];
    if (ev.fit == CXP_FIT_WINDOW) {
        snprintf(fit, sizeof(fit), "window N=%u", (unsigned)ev.cand[ev.chosen].n);
    } else if (ev.fit == CXP_FIT_STOCK) {
        snprintf(fit, sizeof(fit), "stock");
    } else {
        snprintf(fit, sizeof(fit), "none(%s)", cxp_reason_name(ev.reason));
    }
    char g_s[16], tf_s[16];
    milli(g_s, sizeof(g_s), d->used_g);
    milli(tf_s, sizeof(tf_s), d->used_tf);
    int n = snprintf(buf, len, "level %s %s need=%" PRIu32 " r=%" PRIu32 " g=%s tf=%s c=%" PRIu32, level_label(d, lvl),
                     fit, ev.need_bt_bp / 100u, d->used_r / 1000u, g_s, tf_s, d->used_c / 10u);
    return clamp(n, len);
}

size_t cxg_record_line(const cxg_detail_t *d, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    const cxp_record_t *r = &d->rec;
    int n;
    if (!d->have_rec) {
        n = snprintf(buf, len, "rec none");
    } else {
        n = snprintf(buf, len,
                     "rec cap=%u%c level=%s mode=%s n=%u rate=%" PRIu32 " gap=%" PRIu32 "us role=%s", r->c10 / 10u,
                     r->c_exact ? 'x' : '^', cxg_level_name(r->level), r->mode == COEX_WINDOW ? "window" : "stock",
                     r->period, r->rate_hz, r->gap_max_us,
                     r->role_outcome == 1 ? "master" : r->role_outcome == 2 ? "no" : "untried");
    }
    return clamp(n, len);
}
