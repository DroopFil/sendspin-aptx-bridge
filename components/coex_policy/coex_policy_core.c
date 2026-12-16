/*
 * Glue core of the coexistence policy; see coex_policy_core.h. Pure C on
 * top of the logic (coex_policy_logic.h) and the radio part's interface
 * (coex_policy_radio.h): no task, no clock, no event loop.
 */

#include <string.h>

#include "coex_policy_core.h"

#define EXEC_DEPTH_MAX 3

/* The trace's records: compiled out of a firmware built without the trace
 * or with no records for it (CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS 0).
 * The host tests always have it. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#if defined(CONFIG_BRIDGE_COEX_POLICY_TRACE) && CONFIG_BRIDGE_COEX_POLICY_TRACE_RECORDS > 0
#define CXG_TRACE 1
#else
#define CXG_TRACE 0
#endif
#else
#define CXG_TRACE 1
#endif

/* --- Notes and guards --------------------------------------------------------- */

static void note(cxg_t *g, cxg_note_id_t id, uint8_t a, uint8_t b, uint8_t c, uint32_t v0, uint32_t v1, uint32_t v2)
{
    if (g->note == NULL) {
        return;
    }
    cxg_note_t n = { .id = (uint8_t)id, .a = a, .b = b, .c = c, .v = { v0, v1, v2 } };
    g->note(&n, g->note_ctx);
}

static void set_guard(cxg_t *g, cxg_guard_kind_t kind, unsigned code)
{
    g->guard.kind = (uint8_t)kind;
    g->guard.code = (uint8_t)code;
}

/* Why the radio part is not in this build: the configuration, or archives
 * that are not the verified ones. */
static uint8_t absent_code(void)
{
    const char *why = cxr_absent_reason();
    return why != NULL && strcmp(why, "libs") == 0 ? CXG_ABSENT_LIBS : CXG_ABSENT_CONFIG;
}

/* A part of the self-check failed: what it disables, noted; the guard
 * named when the own table goes. */
static void check_failed(cxg_t *g, const cxp_check_result_t *r)
{
    if (r->disable & CXP_DIS_TABLE) {
        set_guard(g, CXG_GUARD_CHECK, r->failed);
        g->guard_events++;
    }
    note(g, CXG_NOTE_SELFCHECK_FAIL, (uint8_t)r->failed, r->disable, 0, 0, 0, 0);
}

/* --- Trace (records of CXE / CXT, the input of tools/coex_replay.py) ---------- */

/* A new record of the trace, or NULL while it is off. */
static cxt_rec_t *trace_put(cxg_t *g, cxt_kind_t kind)
{
    if (!CXG_TRACE || !g->trace) {
        return NULL;
    }
    return cxt_ring_put(g->ring, kind, g->now_ms);
}

static void trace_cfg(cxg_t *g)
{
    cxt_rec_t *r = trace_put(g, CXT_REC_CFG);
    if (r == NULL) {
        return;
    }
    r->u.cfg.mss = g->p.cfg.mss;
    r->u.cfg.wnd = g->p.cfg.wnd;
    r->u.cfg.table = g->p.cfg.table_enabled ? 1u : 0u;
    r->u.cfg.lead = g->p.cfg.lead_enabled ? 1u : 0u;
    r->u.cfg.stock_w = g->p.cfg.stock_wifi_pct;
    r->u.cfg.stock_b = g->p.cfg.stock_bt_pct;
}

static void trace_link(cxg_t *g, cxt_kind_t kind, const coex_link_t *l, const cxp_record_t *rec, uint32_t src)
{
    cxt_rec_t *r = trace_put(g, kind);
    if (r != NULL) {
        cxt_fill_link(r, l, rec, src);
    }
}

static void trace_ev(cxg_t *g, cxt_kind_t kind)
{
    (void)trace_put(g, kind);
}

static void trace_wifi_up(cxg_t *g, uint32_t bi_us, uint8_t dtim)
{
    cxt_rec_t *r = trace_put(g, CXT_REC_WIFI_UP);
    if (r != NULL) {
        r->u.wifi.bi_us = bi_us;
        r->u.wifi.dtim = dtim;
    }
}

static void trace_hold(cxg_t *g, uint8_t n, uint8_t pct, uint32_t seconds, uint8_t level)
{
    cxt_rec_t *r = trace_put(g, CXT_REC_HOLD);
    if (r != NULL) {
        r->u.hold.n = n;
        r->u.hold.pct = pct;
        r->u.hold.s = seconds;
        r->u.hold.level = level;
    }
}

/* --- Executing the logic's actions ------------------------------------------ */

static void exec(cxg_t *g, const cxp_acts_t *a, unsigned from, int depth);

/* A guard failed: the own table off for the stream or the boot. */
static void guard(cxg_t *g, bool boot, cxg_guard_kind_t kind, unsigned code, int depth)
{
    set_guard(g, kind, code);
    g->guard_events++;
    note(g, CXG_NOTE_GUARD_OFF, boot ? 1u : 0u, (uint8_t)kind, (uint8_t)code, 0, 0, 0);
    if (boot) {
        cxr_disable(CXP_DIS_TABLE);
    } else {
        cxr_remove();
    }
    g->pend = false;
    g->behav = false;
    cxp_acts_t b;
    cxp_guard_failed(&g->p, g->now_ms, boot, &b);
    exec(g, &b, 0, depth + 1);
}

static bool batch_has_level(const cxp_acts_t *a)
{
    for (unsigned i = 0; i < a->n; i++) {
        if (a->a[i].kind == CXP_ACT_LEVEL) {
            return true;
        }
    }
    return false;
}

/* The behaviour check of an installation that just went in. A level
 * change in the same step changes the packet rate itself: the seconds
 * before are then no reference for the Bluetooth part. */
static void behav_arm(cxg_t *g, bool level_changes)
{
    g->behav = true;
    g->behav_period_ok = false;
    g->behav_ms = g->now_ms;
    g->behav_ticks = 0;
    g->behav_bt_secs = 0;
    g->behav_bt_pkts = 0;
    g->behav_restarts = 0;
    g->behav_before_m = 0;
    if (!level_changes && g->pps_n > 0) {
        uint32_t sum = 0;
        for (unsigned i = 0; i < g->pps_n; i++) {
            sum += g->pps_hist[i];
        }
        g->behav_before_m = (uint32_t)((uint64_t)sum * 1000u / g->pps_n);
    }
}

static void lead_lost(cxg_t *g, int depth)
{
    if (!g->p.lead_ok) {
        return;
    }
    note(g, CXG_NOTE_LEAD_OFF, 0, 0, 0, 0, 0, 0);
    cxp_acts_t b;
    cxp_disable(&g->p, g->now_ms, CXP_DIS_LEAD, &b);
    exec(g, &b, 0, depth + 1);
}

static void exec(cxg_t *g, const cxp_acts_t *a, unsigned from, int depth)
{
    if (depth > EXEC_DEPTH_MAX) {
        return;
    }
    for (unsigned i = from; i < a->n; i++) {
        const cxp_act_t *x = &a->a[i];
        switch (x->kind) {
        case CXP_ACT_REMOVE:
            cxr_remove();
            g->pend = false;
            g->behav = false;
            break;
        case CXP_ACT_INSTALL: {
            bool lead_applied = false;
            cxr_err_t e = x->share_only ? cxr_install_share(x->n, x->pct, x->lead_us, &lead_applied)
                                        : cxr_install(x->n, x->pct, x->lead_us, &lead_applied);
            if (e == CXR_OK) {
                g->pend = false;
                if (!x->share_only || !g->behav_period_ok) {
                    behav_arm(g, batch_has_level(a));
                }
                if (x->lead_us != 0 && !lead_applied) {
                    lead_lost(g, depth);
                }
                break;
            }
            if (e == CXR_E_BUSY || e == CXR_E_LOCK) {
                /* Not installed now; this and the actions after it again
                 * in the next second. */
                if (!g->pend) {
                    g->pend_s = 0;
                }
                g->pend = true;
                g->pend_acts = *a;
                g->pend_i = (uint8_t)i;
                return;
            }
            guard(g, e != CXR_E_ARG, CXG_GUARD_INSTALL, e, depth);
            return;
        }
        case CXP_ACT_LEVEL:
            if (g->io.apply_level_limit != NULL) {
                g->io.apply_level_limit(x->level, x->reason, g->io.ctx);
            }
            break;
        }
    }
}

/* --- Start ------------------------------------------------------------------ */

void cxg_init(cxg_t *g, const cxg_cfg_t *cfg, const coex_policy_io_t *io, cxg_note_cb_t note_cb, void *note_ctx,
              cxt_ring_t *ring)
{
    memset(g, 0, sizeof(*g));
    g->cfg = *cfg;
    if (io != NULL) {
        g->io = *io;
    }
    g->note = note_cb;
    g->note_ctx = note_ctx;
    g->ring = ring;
    g->lead_user = true;
    g->restart_ago = 255u;
    g->trace = cfg->trace;
    cxp_cfg_t c = {
        .mss = cfg->mss,
        .wnd = cfg->wnd,
        .table_enabled = cfg->table_cfg && cxr_present(),
        .lead_enabled = cfg->lead_cfg && cfg->table_cfg && cxr_present(),
        .stock_wifi_pct = cxp_stock_image_pinned[2],
        .stock_bt_pct = cxp_stock_image_pinned[6],
    };
    cxp_init(&g->p, &c);
    if (cfg->stock) {
        /* No stream and no table yet: nothing to execute. */
        cxp_acts_t a;
        cxp_set_stock(&g->p, 0, true, &a);
    }
    if (!c.table_enabled) {
        set_guard(g, CXG_GUARD_ABSENT, absent_code());
    }
    /* Trace from the start: the configuration first, as `coex trace on`
     * prints it, so a capture of the whole run replays from a known state. */
    trace_cfg(g);
}

static void stream_into_logic(cxg_t *g)
{
    cxp_record_t rec;
    cxp_record_clear(&rec);
    bool have = g->io.load_record != NULL && g->io.load_record(g->link.sink, &rec, g->io.ctx) &&
                rec.version == CXP_RECORD_VERSION;
    coex_sample_t s;
    memset(&s, 0, sizeof(s));
    if (g->io.sample != NULL) {
        g->io.sample(&s, g->io.ctx);
    }
    uint32_t src = s.src_codec != COEX_SRC_NONE ? cxp_rate_announced(s.src_codec, s.src_bits, s.src_rate_hz, 2) : 0;
    cxp_acts_t a;
    cxp_stream_started(&g->p, g->now_ms, &g->link, have ? &rec : NULL, src, &a);
    trace_link(g, CXT_REC_START, &g->link, have ? &rec : NULL, src);
    exec(g, &a, 0, 0);
}

/* The table part of the self-check; false while the scheme has no table. */
static void try_table_check(cxg_t *g)
{
    if (g->ready) {
        return;
    }
    cxp_check_result_t r = { CXP_CHK_OK, 0 };
    uint8_t img[CXP_IMAGE_LEN];
    if (!cxr_selfcheck_table(&r, img)) {
        return;
    }
    g->ready = true;
    uint8_t w = 0, b = 0;
    cxr_stock_shares(&w, &b);
    if (w == 0 || b == 0 || w + b != 100u) {
        /* Not read (no radio part, or its check failed): the shares of the
         * table the libraries are known to carry, for the level the stock
         * table carries. */
        w = cxp_stock_image_pinned[2];
        b = cxp_stock_image_pinned[6];
    }
    g->p.cfg.stock_wifi_pct = w;
    g->p.cfg.stock_bt_pct = b;
    if (!cxr_present() || !g->cfg.table_cfg) {
        note(g, CXG_NOTE_NOT_IN_BUILD, absent_code(), 0, 0, 0, 0, 0);
    } else if (r.failed != CXP_CHK_OK) {
        check_failed(g, &r);
        cxp_acts_t a;
        cxp_disable(&g->p, g->now_ms, r.disable, &a);
        exec(g, &a, 0, 0);
    } else {
        note(g, CXG_NOTE_SELFCHECK_PASS, w, b, 0, 0, 0, 0);
    }
    trace_cfg(g);
    if (g->stream) {
        stream_into_logic(g);
    }
}

void cxg_start(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    cxr_init();
    try_table_check(g);
}

/* --- Stream and link events ------------------------------------------------- */

static void store_record(cxg_t *g)
{
    if (g->io.store_record == NULL || !g->p.stream) {
        return;
    }
    cxp_record_t rec = g->p.rec;
    if (!g->p.have_rec) {
        cxp_record_clear(&rec);
    }
    if (cxp_record_update(&g->p, &rec)) {
        g->io.store_record(g->link.sink, &rec, g->io.ctx);
    }
}

void cxg_stream_started(cxg_t *g, uint32_t now_ms, const coex_link_t *link)
{
    g->now_ms = now_ms;
    if (g->stream && g->ready) {
        /* A start without a stop between: the old stream ends first. */
        cxg_stream_stopped(g, now_ms);
    }
    g->stream = true;
    g->link = *link;
    if (g->ready) {
        stream_into_logic(g);
    }
}

void cxg_plan_changed(cxg_t *g, uint32_t now_ms, const coex_link_t *link)
{
    g->now_ms = now_ms;
    g->link = *link;
    if (!g->ready || !g->stream) {
        return;
    }
    cxp_acts_t a;
    cxp_plan_changed(&g->p, now_ms, link, &a);
    if (a.n > 0) {
        trace_link(g, CXT_REC_PLAN, link, NULL, 0);
    }
    exec(g, &a, 0, 0);
}

void cxg_stream_stopped(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    if (g->ready && g->stream) {
        store_record(g);
        cxp_acts_t a;
        cxp_stream_stopped(&g->p, now_ms, &a);
        trace_ev(g, CXT_REC_STOP);
        exec(g, &a, 0, 0);
    }
    g->stream = false;
}

void cxg_link_down(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    if (g->ready && g->stream) {
        store_record(g);
        cxp_acts_t a;
        cxp_link_down(&g->p, now_ms, &a);
        trace_ev(g, CXT_REC_STOP);
        exec(g, &a, 0, 0);
    } else {
        /* No stream: still nothing of an own table may stay. */
        cxr_remove();
        g->pend = false;
        g->behav = false;
    }
    g->stream = false;
}

/* --- Wi-Fi events ------------------------------------------------------------- */

void cxg_wifi_lost(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    g->have_ip = false;
    cxp_acts_t a;
    cxp_wifi_lost(&g->p, now_ms, &a);
    trace_ev(g, CXT_REC_WIFI_LOST);
    exec(g, &a, 0, 0);
    /* Whatever the logic held: no own table across an association. */
    cxr_remove();
    g->pend = false;
    g->behav = false;
}

void cxg_wifi_assoc(cxg_t *g, uint32_t now_ms)
{
    cxg_wifi_lost(g, now_ms);
    cxr_assoc_mark();
}

static void wifi_check(cxg_t *g)
{
    cxp_check_result_t r = { CXP_CHK_OK, 0 };
    cxr_selfcheck_wifi(&r);
    if (r.failed == CXP_CHK_OK) {
        return;
    }
    check_failed(g, &r);
    cxp_acts_t a;
    cxp_disable(&g->p, g->now_ms, r.disable, &a);
    exec(g, &a, 0, 0);
}

void cxg_wifi_ip(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    g->have_ip = true;
    bool radio = cxr_present() && g->cfg.table_cfg;
    if (radio && !g->wifi_checked) {
        g->wifi_checked = true;
        wifi_check(g);
        g->hooks_pending = true;
        g->hooks_at_ms = now_ms + CXG_HOOKS_S * 1000u;
    }
    uint32_t bi = 0;
    uint8_t dtim = 0;
    cxr_read_assoc(&bi, &dtim);
    g->bi_guessed = bi < CXG_BI_MIN_US || bi > CXG_BI_MAX_US;
    if (g->bi_guessed) {
        bi = CXG_BI_FALLBACK_US;
    }
    cxp_wifi_up(&g->p, now_ms, bi, dtim);
    trace_wifi_up(g, bi, dtim);
}

/* --- Settings and diagnostics -------------------------------------------------- */

void cxg_set_stock(cxg_t *g, uint32_t now_ms, bool stock)
{
    g->now_ms = now_ms;
    g->cfg.stock = stock;
    if (!g->ready) {
        g->p.setting_stock = stock;
        return;
    }
    cxp_acts_t a;
    cxp_set_stock(&g->p, now_ms, stock, &a);
    cxt_rec_t *r = trace_put(g, CXT_REC_STOCK);
    if (r != NULL) {
        r->u.stock_on = stock;
    }
    exec(g, &a, 0, 0);
}

cxg_hold_res_t cxg_hold(cxg_t *g, uint32_t now_ms, uint8_t n, uint8_t pct, uint32_t seconds, uint8_t level)
{
    g->now_ms = now_ms;
    if (!g->ready) {
        return CXG_HOLD_NOT_STARTED;
    }
    cxp_acts_t a;
    if (n == 0) {
        cxp_diag_hold(&g->p, now_ms, 0, 0, 0, CXP_HOLD_LEVEL_KEEP, &a);
        trace_hold(g, 0, 0, 0, CXP_HOLD_LEVEL_KEEP);
        exec(g, &a, 0, 0);
        return CXG_HOLD_OK;
    }
    if (!g->p.stream) {
        return CXG_HOLD_NO_STREAM;
    }
    if (!g->p.cfg.table_enabled || g->p.guard_boot || g->p.guard_stream) {
        return CXG_HOLD_GUARD;
    }
    if (g->p.setting_stock) {
        return CXG_HOLD_SETTING_STOCK;
    }
    if (level != CXP_HOLD_LEVEL_KEEP && g->p.link.codec_has_levels && level < g->p.link.level_best) {
        /* Not clamped in silence: a forced run at a level the setting does
         * not allow would show the allowed one instead. */
        return CXG_HOLD_LEVEL_ABOVE;
    }
    cxp_diag_hold(&g->p, now_ms, n, pct, seconds, level, &a);
    if (!g->p.diag_hold) {
        return CXG_HOLD_RANGE;
    }
    trace_hold(g, n, pct, seconds, level);
    exec(g, &a, 0, 0);
    return CXG_HOLD_OK;
}

/* The own table the logic holds, put in again through the same path as
 * the logic's own installations: a refusal for the moment goes to the
 * pending retry, a read-back failure to its guard, a refused lead to the
 * lead's guard. */
static void install_again(cxg_t *g)
{
    uint16_t lead = g->p.lead_ok ? CXP_LEAD_SHORT_US : 0;
    g->p.dec.lead_us = lead;
    if (g->pend) {
        /* An installation is waiting: it carries the lead from now on. */
        for (unsigned i = g->pend_i; i < g->pend_acts.n; i++) {
            if (g->pend_acts.a[i].kind == CXP_ACT_INSTALL) {
                g->pend_acts.a[i].lead_us = lead;
            }
        }
        return;
    }
    if (!g->p.table_on) {
        return;
    }
    cxp_acts_t a;
    memset(&a, 0, sizeof(a));
    a.a[0].kind = CXP_ACT_INSTALL;
    a.a[0].n = g->p.n;
    a.a[0].pct = g->p.pct;
    a.a[0].lead_us = lead;
    a.n = 1;
    exec(g, &a, 0, 0);
}

void cxg_set_lead(cxg_t *g, uint32_t now_ms, bool on)
{
    g->now_ms = now_ms;
    g->lead_user = on;
    g->p.lead_ok = on && g->p.cfg.lead_enabled && !(cxr_disabled() & CXP_DIS_LEAD);
    install_again(g);
}

void cxg_set_trace(cxg_t *g, bool on)
{
    g->trace = on;
    if (on) {
        trace_cfg(g);
        if (g->p.assoc) {
            trace_wifi_up(g, g->p.bi_us, g->p.dtim);
        }
    }
}

void cxg_recheck(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    if (!cxr_present()) {
        return;
    }
    /* The checks judge the library's own state: the pointer must show a
     * library table, and the station's idle timer is the one the library
     * computed for its table. An own table in force is taken out for the
     * checks and put in again after them if nothing was disabled. */
    bool own = g->p.table_on && !g->pend;
    if (own) {
        cxr_remove();
        g->behav = false;
    }
    cxp_check_result_t r = { CXP_CHK_OK, 0 };
    uint8_t img[CXP_IMAGE_LEN];
    if (cxr_selfcheck_table(&r, img) && r.failed != CXP_CHK_OK) {
        set_guard(g, CXG_GUARD_CHECK, r.failed);
        g->guard_events++;
        note(g, CXG_NOTE_RECHECK_FAIL, (uint8_t)r.failed, 0, 0, 0, 0, 0);
        cxp_acts_t a;
        cxp_disable(&g->p, now_ms, r.disable, &a);
        exec(g, &a, 0, 0);
    }
    if (g->have_ip) {
        wifi_check(g);
        g->hooks_pending = true;
        g->hooks_at_ms = now_ms;
    }
    if (own) {
        g->p.lead_ok = g->p.lead_ok && !(cxr_disabled() & CXP_DIS_LEAD);
        install_again(g);
    }
}

/* --- Once per second ------------------------------------------------------------- */

static void hooks_check(cxg_t *g)
{
    if (!g->hooks_pending || (int32_t)(g->now_ms - g->hooks_at_ms) < 0) {
        return;
    }
    g->hooks_pending = false;
    cxp_check_result_t r = { CXP_CHK_OK, 0 };
    cxr_selfcheck_hooks(g->have_ip, &r);
    if (r.failed == CXP_CHK_OK) {
        return;
    }
    set_guard(g, CXG_GUARD_CHECK, r.failed);
    g->guard_events++;
    note(g, CXG_NOTE_HOOKS_FAIL, (uint8_t)r.failed, 0, 0, 0, 0, 0);
    cxp_acts_t a;
    cxp_disable(&g->p, g->now_ms, r.disable, &a);
    exec(g, &a, 0, 0);
}

static void pending_retry(cxg_t *g)
{
    if (!g->pend) {
        return;
    }
    if (!g->p.table_on) {
        g->pend = false;
        return;
    }
    cxp_acts_t c = g->pend_acts;
    exec(g, &c, g->pend_i, 0);
    if (g->pend && ++g->pend_s >= CXG_PENDING_MAX_S) {
        g->pend = false;
        guard(g, false, CXG_GUARD_INSTALL, CXR_E_BUSY, 0);
    }
}

/* Called with the note of the failure already given. */
static void behaviour_failed(cxg_t *g, cxp_behav_t r)
{
    g->behav = false;
    g->behav_fails++;
    set_guard(g, CXG_GUARD_BEHAVIOUR, r);
    g->guard_events++;
    cxr_remove();
    cxp_acts_t a;
    cxp_behaviour_failed(&g->p, g->now_ms, r == CXP_BEHAV_PERIOD, &a);
    exec(g, &a, 0, 0);
}

/* Period part; true when it failed (and the failure was handled). */
static bool behaviour_period(cxg_t *g)
{
    uint32_t el = g->now_ms - g->behav_ms;
    if (g->behav_period_ok || el < CXP_BEHAV_S * 1000u) {
        return false;
    }
    uint32_t d[CXP_BEHAV_DIST_MAX];
    unsigned n = cxr_restart_dists(d, CXP_BEHAV_DIST_MAX);
    bool final = el >= (CXP_BEHAV_S + CXG_BEHAV_EXTRA_S) * 1000u;
    cxp_behav_t r = cxp_behaviour_eval(d, n, g->p.n, g->p.bi_us, final);
    if (r == CXP_BEHAV_PERIOD) {
        note(g, CXG_NOTE_BEHAV_PERIOD, (uint8_t)r, 0, 0, n, cxp_median_u32(d, n), 0);
        behaviour_failed(g, r);
        return true;
    }
    g->behav_period_ok = r == CXP_BEHAV_OK;
    return false;
}

/* Bluetooth part, one second; true when it failed. */
static bool behaviour_bt(cxg_t *g)
{
    if (g->behav_ticks < 255) {
        g->behav_ticks++;
    }
    if (g->behav_ticks <= CXP_BEHAV_BT_SKIP_S || g->behav_bt_secs >= CXP_BEHAV_BT_S) {
        return false;
    }
    if (g->p.idle || !g->p.level_set || (g->behav_bt_secs > 0 && g->p.level != g->behav_level)) {
        /* No reference any more: not judged. */
        g->behav_bt_secs = CXP_BEHAV_BT_S;
        return false;
    }
    if (g->restart_ago < CXP_RESTART_GRACE_S) {
        /* The player's stream restarted (a track change, a seek): the
         * source pauses and catches up, and the seconds around it say
         * nothing about the table. The span starts again after them; a
         * stream that keeps restarting is not judged. */
        if (g->restart_ago == 0 && g->behav_bt_secs > 0 && ++g->behav_restarts > CXG_BEHAV_RESTARTS_MAX) {
            g->behav_bt_secs = CXP_BEHAV_BT_S;
            return false;
        }
        g->behav_bt_secs = 0;
        g->behav_bt_pkts = 0;
        return false;
    }
    if (g->behav_bt_secs == 0) {
        g->behav_level = g->p.level;
    }
    g->behav_bt_pkts += g->last_pps;
    g->behav_bt_secs++;
    if (g->behav_bt_secs < CXP_BEHAV_BT_S) {
        return false;
    }
    uint32_t expect = cxp_behaviour_expect_pps_m(&g->p);
    if (cxp_behaviour_bt(g->behav_bt_pkts, g->behav_bt_secs, expect, g->behav_before_m) != CXP_BEHAV_BT) {
        return false;
    }
    note(g, CXG_NOTE_BEHAV_BT, g->behav_bt_secs, 0, 0, g->behav_bt_pkts / g->behav_bt_secs, expect / 1000u,
         g->behav_before_m / 1000u);
    behaviour_failed(g, CXP_BEHAV_BT);
    return true;
}

/*
 * After an installation: the period (the scheme restarts once per N beacon
 * intervals) from CXP_BEHAV_S on; Bluetooth over CXP_BEHAV_BT_S whole
 * seconds after skipping CXP_BEHAV_BT_SKIP_S, the mean accepted against
 * what the new table should carry; seconds within CXP_RESTART_GRACE_S of
 * a restart of the player's stream start the span again. One second against the one before
 * would judge the stream's own variation. The Bluetooth part is dropped
 * (passed) when the level changes or the stream goes idle meanwhile: its
 * reference is gone.
 */
static void behaviour_check(cxg_t *g)
{
    if (!g->behav || !g->p.table_on || g->pend || g->p.bi_us == 0) {
        return;
    }
    if (behaviour_period(g) || behaviour_bt(g)) {
        return;
    }
    if (g->behav_period_ok && g->behav_bt_secs >= CXP_BEHAV_BT_S) {
        g->behav = false;
    }
}

static void watch(cxg_t *g)
{
    if (!cxr_present() || (cxr_disabled() & CXP_DIS_TABLE)) {
        return;
    }
    cxp_ptr_t ptr = cxr_pointer();
    switch (cxp_watch_step(&g->watch, g->p.table_on && !g->pend, ptr)) {
    case CXP_WATCH_OK:
        break;
    case CXP_WATCH_REINSTALL:
        cxr_reinstall();
        break;
    case CXP_WATCH_FAIL:
        guard(g, true, CXG_GUARD_WATCH, ptr, 0);
        break;
    }
}

void cxg_tick(cxg_t *g, uint32_t now_ms)
{
    g->now_ms = now_ms;
    try_table_check(g);
    hooks_check(g);
    cxr_tick();
    coex_sample_t s;
    memset(&s, 0, sizeof(s));
    if (g->io.sample != NULL) {
        g->io.sample(&s, g->io.ctx);
    }
    cxr_fill_sample(&s);
    g->last_pps = g->have_last ? s.bt_packets - g->last.bt_packets : 0u;
    if (g->have_last && s.ss_starts != g->last.ss_starts) {
        g->restart_ago = 0;
    } else if (g->restart_ago < 255u) {
        g->restart_ago++;
    }
    if (g->have_last) {
        g->pps_hist[g->pps_head] = g->last_pps;
        g->pps_head = (uint8_t)((g->pps_head + 1u) % CXP_BEHAV_BT_S);
        if (g->pps_n < CXP_BEHAV_BT_S) {
            g->pps_n++;
        }
    }
    g->last = s;
    g->have_last = true;
    if (!g->cx_have) {
        g->cx_prev = s;
        g->cx_have = true;
    }
    if (!g->ready) {
        return;
    }
    /* An installation still pending: the table the logic counts with was
     * not in force for the second, which then measures nothing. */
    if (g->pend) {
        g->p.cap_mixed = true;
    }
    pending_retry(g);
    cxp_acts_t a;
    cxp_tick(&g->p, now_ms, &s, &a);
    cxt_rec_t *r = trace_put(g, CXT_REC_TICK);
    if (r != NULL) {
        cxt_fill_tick(r, &s, &g->p, &a);
    }
    exec(g, &a, 0, 0);
    behaviour_check(g);
    watch(g);
}

/* --- Output: numbers for the readers ------------------------------------------------ */

bool cxg_own_in_force(const cxg_t *g)
{
    return g->ready && g->p.table_on && !g->pend;
}

void cxg_snapshot(cxg_t *g, cxg_snap_t *o, bool period)
{
    memset(o, 0, sizeof(*o));
    const cxp_t *q = &g->p;
    o->st = (uint8_t)q->st;
    o->off_reason = (uint8_t)q->off_reason;
    o->table_on = q->table_on;
    o->n = q->n;
    o->pct = q->pct;
    o->hold_left_s = q->hold_left_s;
    o->stream = g->stream;
    o->codec_has_levels = g->link.codec_has_levels != 0;
    o->link_level = g->link.level;
    o->link_level_best = q->link.level_best;
    o->level_set = q->level_set;
    o->level = q->level;
    o->level_reason = (uint8_t)q->level_reason;
    o->guard = g->guard;

    const coex_sample_t *c = &g->last;
    const coex_sample_t *p = g->cx_have ? &g->cx_prev : c;
    cxr_counters_t rc;
    cxr_counters(&rc);
    cxp_env_t e;
    cxp_env(q, &e);
    o->floor_pct = q->dec.floor_pct;
    o->max_pct = q->dec.max_pct;
    o->lead_us = rc.lead_written ? rc.lead_us : (uint32_t)CXP_LEAD_LIB_US;
    o->sat = c->rx_sat - p->rx_sat;
    o->win = c->rx_windows - p->rx_windows;
    o->ts_counting = c->ss_counting;
    o->unans = c->ss_unanswered - p->ss_unanswered;
    o->bursts = c->ss_bursts - p->ss_bursts;
    o->lost = c->ss_lost_sync - p->ss_lost_sync;
    o->repairs = c->tcp_repairs - p->tcp_repairs;
    o->cap_c10 = q->cap.c10;
    o->cap_kind = (uint8_t)q->cap.kind;
    o->need_bt_bp = q->dec.need_bt_bp;
    o->r_bps = e.r_bps;
    o->g_fps = e.g_fps;
    o->t_first_us = e.t_first_us;
    o->bi_us = q->bi_us;
    o->bi_guessed = g->bi_guessed;
    o->dtim = q->dtim;
    o->table_changes = q->table_changes;
    o->fails = g->behav_fails;
    o->installs = rc.installs + rc.reinstalls;
    o->last_rule = (uint8_t)q->last_rule;
    o->last_rule_applied = q->last_rule_applied;
    o->valve_on = q->valve_on;
    o->valve_st = (uint8_t)q->valve.st;
    o->valve_pct = q->valve_pct;
    o->held_valid = q->prev.ss_lead_valid;
    o->held_ms = q->prev.ss_lead_ms;
    o->valve_starts = q->valve.starts;
    o->valve_ups = q->valve.ups;
    o->valve_falls = q->valve.falls;
    o->valve_wide_s = q->valve.wide_s;
    o->valve_last_up_s = q->valve.last_up_s;
    o->valve_max_up_s = q->valve.max_up_s;
    o->valve_heavies = q->valve.heavies;
    o->valve_direct = q->valve.direct;
    o->valve_shorts = q->valve.shorts;
    o->valve_heavy_s = q->valve.heavy_s;
    o->valve_switch_lead_ms = q->valve.last_switch_lead_ms;
    o->dg_on = q->dropg_on;
    o->dg_down = q->dropg.down;
    o->dg_hold = q->dropg.hold;
    o->dg_falls = q->dropg.falls;
    o->dg_returns = q->dropg.returns;
    o->dg_drops_top = q->dropg.drops_top;
    o->dg_drops_low = q->dropg.drops_low;
    o->tk_on = q->tight_on;
    o->tk_st = q->tight.st;
    o->tk_entries = q->tight.entries;
    o->tk_secs = q->tight.secs;
    o->tk_bounded = q->tight.bounded;
    o->tk_yields = q->tight.yields;
    if (period) {
        g->cx_prev = *c;
        g->cx_have = true;
    }
}

void cxg_detail(const cxg_t *g, cxg_detail_t *o)
{
    memset(o, 0, sizeof(*o));
    const cxp_t *q = &g->p;
    o->stream = q->stream;
    o->level_set = q->level_set;
    o->table_on = q->table_on;
    o->level = q->level;
    o->level_reason = (uint8_t)q->level_reason;
    o->codec_has_levels = q->link.codec_has_levels != 0;
    o->level_best = q->link.level_best;
    memcpy(o->packet_us, q->link.packet_us, sizeof(o->packet_us));
    o->env_ok = cxp_env_used(q, &o->env_used);
    o->used_r = q->used_r;
    o->used_g = q->used_g;
    o->used_tf = q->used_tf;
    o->used_c = q->used_c;
    cxp_eval(q, &o->eval);
    o->have_rec = q->have_rec;
    o->rec = q->rec;
}
