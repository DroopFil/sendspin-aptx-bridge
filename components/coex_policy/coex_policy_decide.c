/*
 * Coexistence policy's pure logic: the budget arithmetic of the candidate
 * periods and windows, and the decision of the level and the table per
 * stream; see coex_policy_logic.h.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

/* --- Budget and decision ---------------------------------------------------- */

static uint32_t gcd_u(uint32_t a, uint32_t b)
{
    while (b != 0) {
        uint32_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static uint32_t div_ceil64(uint64_t a, uint64_t b)
{
    return b ? (uint32_t)((a + b - 1) / b) : UINT32_MAX;
}

/* F(N) = N x BI x R / (8 x S), in thousandths of frames. */
static uint32_t frames_m(const cxp_env_t *env, uint32_t n)
{
    if (env->mss == 0) {
        return UINT32_MAX;
    }
    uint64_t f = (uint64_t)n * env->bi_us * env->r_bps / (8ull * env->mss * 1000ull);
    return f > UINT32_MAX ? UINT32_MAX : (uint32_t)f;
}

static void eval_cand(const cxp_env_t *env, uint32_t need_bp, uint32_t bt_min_bp, uint8_t n, cxp_cand_t *c)
{
    memset(c, 0, sizeof(*c));
    c->n = n;
    uint32_t period = n * env->bi_us;
    c->frames_m = frames_m(env, n);
    c->w_need_us = w_need_us(env, c->frames_m, env->lead_own_us);
    uint32_t floor_pct = div_ceil64((uint64_t)c->w_need_us * 100u, period);
    if (floor_pct < CXP_PCT_MIN) {
        floor_pct = CXP_PCT_MIN;
    }
    uint32_t max_pct = bt_min_bp >= BP_ALL ? 0 : (BP_ALL - bt_min_bp) / 100u;
    uint32_t gap_pct = (uint32_t)((uint64_t)env->gap_max_us * 100u / period);
    if (max_pct > gap_pct) {
        max_pct = gap_pct;
    }
    if (max_pct > CXP_PCT_MAX) {
        max_pct = CXP_PCT_MAX;
    }
    c->cover_gcd = (uint8_t)gcd_u(n, env->dtim ? env->dtim : 1u);
    c->slack_bp = (int32_t)(max_pct * 100u) - (int32_t)(floor_pct * (100u + CXP_R_W_PCT));

    if ((uint64_t)c->frames_m * env->mss * 100u > (uint64_t)env->wnd * CXP_WND_USE_PCT * 1000u) {
        c->fail = CXP_CAND_WND;
    } else if (c->frames_m > CXP_F_AP * 1000u) {
        c->fail = CXP_CAND_BACKLOG;
    } else if ((uint64_t)period * floor_pct > (uint64_t)env->gap_max_us * 100u) {
        c->fail = CXP_CAND_GAP;
    } else if (floor_pct > CXP_PCT_MAX || floor_pct * 100u + need_bp > BP_ALL) {
        /* W_need / (N x BI) <= 1 - need_bt, on the whole percent the table
         * carries. */
        c->fail = CXP_CAND_BUDGET;
    } else if ((uint32_t)c->cover_gcd * CXP_COVER_MIN_DEN < CXP_COVER_MIN_NUM * n) {
        c->fail = CXP_CAND_COVER;
    }

    c->floor_pct = (uint8_t)(floor_pct > 255u ? 255u : floor_pct);
    if (max_pct * 100u >= floor_pct * (100u + CXP_R_W_PCT)) {
        c->start_pct = (uint8_t)max_pct;
        c->max_pct = (uint8_t)max_pct;
    } else if (floor_pct <= max_pct) {
        c->start_pct = (uint8_t)max_pct;
        c->max_pct = (uint8_t)max_pct;
        c->tight = true;
    } else {
        /* The reserve r_bt is given up: the window starts and stays at its
         * floor. */
        c->start_pct = c->floor_pct;
        c->max_pct = c->floor_pct;
        c->tight = true;
    }
}

_Static_assert(CXP_PROVEN_N >= CXP_N_MIN && CXP_PROVEN_N <= CXP_N_MAX, "proven period out of range");
_Static_assert(CXP_PROVEN_PCT >= CXP_PCT_MIN && CXP_PROVEN_PCT <= CXP_PCT_MAX, "proven window out of range");

/* The proven table's candidate (coex_policy_params.h): period and window
 * fixed, admitted when the level's Bluetooth need fits what the window
 * leaves. The reserve r_bt is not part of the admission, as in every own
 * table's budget check; a need that leaves no room for it is marked tight. */
static void proven_cand(const cxp_env_t *env, uint32_t need_bp, uint32_t bt_min_bp, cxp_cand_t *c)
{
    memset(c, 0, sizeof(*c));
    c->n = CXP_PROVEN_N;
    c->frames_m = frames_m(env, CXP_PROVEN_N);
    c->w_need_us = w_need_us(env, c->frames_m, env->lead_own_us);
    c->floor_pct = c->max_pct = c->start_pct = CXP_PROVEN_PCT;
    c->cover_gcd = (uint8_t)gcd_u(CXP_PROVEN_N, env->dtim ? env->dtim : 1u);
    c->slack_bp = (int32_t)(CXP_PROVEN_PCT * 100u) - (int32_t)(CXP_PROVEN_PCT * (100u + CXP_R_W_PCT));
    c->tight = bt_min_bp + CXP_PROVEN_PCT * 100u > BP_ALL;
    c->fail = need_bp + CXP_PROVEN_PCT * 100u > BP_ALL ? CXP_CAND_BUDGET : CXP_CAND_OK;
}

bool cxp_cand_better(const cxp_cand_t *a, const cxp_cand_t *b)
{
    if (a->slack_bp != b->slack_bp) {
        return a->slack_bp > b->slack_bp;
    }
    /* cover a = ga / na against gb / nb */
    uint32_t ca = (uint32_t)a->cover_gcd * b->n, cb = (uint32_t)b->cover_gcd * a->n;
    if (ca != cb) {
        return ca > cb;
    }
    return a->n < b->n;
}

void cxp_eval_level(const cxp_env_t *env, uint32_t packet_us, cxp_level_eval_t *out)
{
    memset(out, 0, sizeof(*out));
    out->fit = CXP_FIT_NONE;
    out->reason = COEX_R_LINK;
    if (packet_us == 0 || env->c10 == 0 || env->bi_us == 0) {
        out->need_bt_bp = BP_ALL + 1u;
        out->bt_min_bp = out->need_bt_bp + CXP_R_BT_BP;
        return;
    }
    uint64_t need = 100000000000ull / ((uint64_t)packet_us * env->c10);
    out->need_bt_bp = need > 0xffffffull ? 0xffffffu : (uint32_t)need;
    out->bt_min_bp = out->need_bt_bp + CXP_R_BT_BP;

    uint32_t min_fixed_bp = UINT32_MAX;
    for (uint8_t n = CXP_N_MIN; n <= CXP_N_MAX; n++) {
        eval_cand(env, out->need_bt_bp, out->bt_min_bp, n, &out->cand[n - 1]);
        uint32_t fixed = div_ceil64((uint64_t)(env->t_first_us + env->lead_own_us) * BP_ALL, (uint64_t)n * env->bi_us);
        if (fixed < min_fixed_bp) {
            min_fixed_bp = fixed;
        }
    }

    /* A high-rate link with an own table allowed: the proven table. */
    bool proven = env->high_rate && env->table_allowed;

    /* 1. Stock: the reserve fits its Bluetooth share, one beacon interval's
     * frames its Wi-Fi phase; or the stream has run this rate on the stock
     * table already, which is the better evidence. On the proven table's
     * branch only that evidence counts: the arithmetic fit does not hold
     * under such a stream's Wi-Fi traffic. */
    uint32_t w1 = w_need_us(env, frames_m(env, 1), env->lead_lib_us);
    uint32_t pps_m = (uint32_t)(1000000000ull / packet_us);
    if ((env->stock_pps_m != 0 && pps_m <= env->stock_pps_m) ||
        (!proven && env->stock_bt_pct > 0 && out->bt_min_bp <= env->stock_bt_pct * 100u &&
         (uint64_t)w1 * 100u <= (uint64_t)env->bi_us * env->stock_wifi_pct)) {
        out->fit = CXP_FIT_STOCK;
        out->reason = COEX_R_NONE;
        return;
    }
    if (proven) {
        /* Only the proven period is offered; the others keep their figures
         * for display. Not admitted: the link does not carry this level
         * beside the proven window, the next level is tried. */
        for (unsigned i = 0; i < CXP_N_MAX; i++) {
            if (i + 1u != CXP_PROVEN_N) {
                out->cand[i].fail = CXP_CAND_PROVEN;
            }
        }
        cxp_cand_t *c = &out->cand[CXP_PROVEN_N - 1u];
        proven_cand(env, out->need_bt_bp, out->bt_min_bp, c);
        if (c->fail == CXP_CAND_OK) {
            out->fit = CXP_FIT_WINDOW;
            out->chosen = (uint8_t)(CXP_PROVEN_N - 1u);
            out->proven = true;
            out->reason = COEX_R_NONE;
        } else {
            out->reason = COEX_R_LINK;
        }
        return;
    }
    /* 2. Own table: the best candidate. */
    if (env->table_allowed) {
        int best = -1;
        for (unsigned i = 0; i < CXP_N_MAX; i++) {
            if (out->cand[i].fail == CXP_CAND_OK && (best < 0 || cxp_cand_better(&out->cand[i], &out->cand[best]))) {
                best = (int)i;
            }
        }
        if (best >= 0) {
            out->fit = CXP_FIT_WINDOW;
            out->chosen = (uint8_t)best;
            out->reason = COEX_R_NONE;
            return;
        }
    }
    /* Neither: the link alone, or the Wi-Fi need. */
    out->reason = out->need_bt_bp + min_fixed_bp > BP_ALL ? COEX_R_LINK : COEX_R_WIFI;
}

static void set_from_eval(const cxp_env_t *env, const cxp_level_eval_t *e, uint8_t level, coex_decision_t *out)
{
    out->level_limit = level;
    out->need_bt_bp = e->need_bt_bp;
    out->fits = true;
    if (e->fit == CXP_FIT_WINDOW) {
        const cxp_cand_t *c = &e->cand[e->chosen];
        out->mode = COEX_WINDOW;
        out->period = c->n;
        out->wifi_pct = c->start_pct;
        out->floor_pct = c->floor_pct;
        out->max_pct = c->max_pct;
        out->tight = c->tight;
        out->proven = e->proven;
        out->lead_us = env->lead_own_us != env->lead_lib_us ? (uint16_t)env->lead_own_us : 0;
    } else {
        out->mode = COEX_STOCK;
        out->period = 0;
        out->wifi_pct = out->floor_pct = out->max_pct = 0;
        out->tight = false;
        out->proven = false;
        out->lead_us = 0;
    }
}

void cxp_eval_src_set(cxp_eval_src_t *s, const cxp_env_t *env, uint32_t packet_us)
{
    s->env = *env;
    s->packet_us = packet_us;
    s->set = true;
}

void cxp_eval_from(const cxp_eval_src_t *s, cxp_level_eval_t *out)
{
    if (!s->set) {
        memset(out, 0, sizeof(*out));
        return;
    }
    cxp_eval_level(&s->env, s->packet_us, out);
}

void cxp_decide(const cxp_env_t *env, const coex_link_t *link, uint8_t from, coex_decision_t *out,
                cxp_level_eval_t *evals)
{
    memset(out, 0, sizeof(*out));
    uint8_t worst = worst_of(link);
    uint8_t best = link->codec_has_levels ? link->level_best : 0;
    if (!link->codec_has_levels) {
        from = 0;
    }
    if (from < best) {
        from = best;
    }
    if (from > worst) {
        from = worst;
    }
    out->mode = COEX_STOCK;
    out->level_limit = from;
    out->fits = true;
    out->reason = from > best ? COEX_R_WIFI : COEX_R_NONE;
    if (env->bi_us == 0) {
        return;
    }
    if (link->role != COEX_ROLE_MASTER) {
        uint8_t l = link->codec_has_levels && from < CXP_ROLE_LEVEL ? CXP_ROLE_LEVEL : from;
        out->level_limit = l > worst ? worst : l;
        out->reason = out->level_limit > best ? COEX_R_ROLE : COEX_R_NONE;
        return;
    }
    coex_reason_t first_fail = COEX_R_NONE;
    cxp_level_eval_t e;
    for (unsigned l = from; l <= worst; l++) {
        cxp_eval_level(env, link->packet_us[l], &e);
        if (evals) {
            evals[l] = e;
        }
        if (e.fit != CXP_FIT_NONE) {
            set_from_eval(env, &e, (uint8_t)l, out);
            if (l > best) {
                out->reason = first_fail != COEX_R_NONE ? first_fail : COEX_R_WIFI;
            } else {
                out->reason = COEX_R_NONE;
            }
            return;
        }
        if (first_fail == COEX_R_NONE) {
            first_fail = e.reason;
        }
    }
    out->mode = COEX_STOCK;
    out->level_limit = worst;
    out->need_bt_bp = e.need_bt_bp;
    out->fits = false;
    out->reason = worst > best ? first_fail : COEX_R_NONE;
}

uint8_t cxp_stock_level(const cxp_env_t *env, const coex_link_t *link, uint8_t from)
{
    uint8_t worst = worst_of(link);
    if (!link->codec_has_levels) {
        return 0;
    }
    if (from < link->level_best) {
        from = link->level_best;
    }
    if (env->bi_us == 0) {
        return from > worst ? worst : from;
    }
    if (link->role != COEX_ROLE_MASTER && from < CXP_ROLE_LEVEL) {
        from = CXP_ROLE_LEVEL;
    }
    cxp_env_t e2 = *env;
    e2.table_allowed = false;
    cxp_level_eval_t e;
    for (unsigned l = from; l <= worst; l++) {
        cxp_eval_level(&e2, link->packet_us[l], &e);
        if (e.fit == CXP_FIT_STOCK) {
            return (uint8_t)l;
        }
    }
    return worst;
}
