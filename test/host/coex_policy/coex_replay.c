/*
 * Replays a recorded sequence of one-second samples through the policy with
 * a fake radio that accepts every action, and prints per second what the
 * policy saw and did. Input on stdin, one record per line (anything
 * before "CXT " or "CXE " is ignored, so console captures can be piped in):
 *
 *   CXE t=<ms> ev=cfg mss=1440 wnd=98304 table=1 lead=1 stock=40/60
 *   CXE t=<ms> ev=wifi_up bi=102400 dtim=2
 *   CXE t=<ms> ev=wifi_lost
 *   CXE t=<ms> ev=start role=0 levels=1 best=0 worst=4 pus=5333,8000,... slots=6 rate=48000 src=<bit/s>
 *               [rec_c10= rec_exact= rec_level= rec_mode= rec_n= rec_rate= rec_tf=]
 *   CXE t=<ms> ev=plan  (fields as start)
 *   CXE t=<ms> ev=stop
 *   CXE t=<ms> ev=hold n=3 pct=12 s=600 [level=L]  own table held in place
 *                                           of the decision, with the level
 *                                           forced
 *   CXE t=<ms> ev=hold n=0                  end of the held table
 *   CXE t=<ms> ev=stock on|off              setting "coex"
 *   CXE t=<ms> ev=assume st=<state> n= pct= fl= mx= level= reason= c10= capk=0|1|2 (link fields as start)
 *                                           a capture that begins inside a
 *                                           running stream: the stream is
 *                                           started and put into the state
 *                                           its first status line (CX)
 *                                           shows, as if it had settled there
 *   CXT t=<ms> <sample fields of cxp_fmt_sample()>
 *
 * A sample more than 2.5 s after the one before (two captures of the same
 * run with a gap between them) is taken as a new base: the differences
 * across the gap are not one second's.
 *
 * Output, one line per sample:
 *
 *   t=<ms> st=<state> tbl=<n>/<pct>|stock lvl=<level> wifi=<class> bt=<ok|short> sat=<pct|-> lossy=<0|1>
 *          rule=<rule>[*] acts=<actions>
 *
 * "*" marks a rule that was counted but changed nothing (stock-bad). Tools: tools/coex_replay.py builds this input from the
 * diag build's captures and summarises the output.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coex_policy_logic.h"
#include "coex_policy_text.h"

static const char *find_kv(const char *line, const char *key, char *val, size_t len)
{
    size_t kl = strlen(key);
    const char *p = line;
    while ((p = strstr(p, key)) != NULL) {
        if ((p == line || p[-1] == ' ') && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t n = strcspn(v, " \t\r\n");
            if (n >= len) {
                n = len - 1;
            }
            memcpy(val, v, n);
            val[n] = 0;
            return val;
        }
        p += kl;
    }
    return NULL;
}

static unsigned long kv_ul(const char *line, const char *key, unsigned long dflt)
{
    char v[64];
    return find_kv(line, key, v, sizeof(v)) ? strtoul(v, NULL, 10) : dflt;
}

static void parse_link(const char *line, coex_link_t *l, cxp_record_t *rec, bool *have_rec, uint32_t *src)
{
    memset(l, 0, sizeof(*l));
    l->role = (uint8_t)kv_ul(line, "role", COEX_ROLE_MASTER);
    l->codec_has_levels = (uint8_t)kv_ul(line, "levels", 1);
    l->level_best = (uint8_t)kv_ul(line, "best", 0);
    l->level_worst = (uint8_t)kv_ul(line, "worst", 4);
    l->level = l->level_best;
    l->slots = (uint8_t)kv_ul(line, "slots", 6);
    l->rate_hz = (uint32_t)kv_ul(line, "rate", 48000);
    l->packet_octets = (uint16_t)kv_ul(line, "oct", 671);
    char v[128];
    if (find_kv(line, "pus", v, sizeof(v))) {
        char *p = v;
        for (unsigned i = 0; i < COEX_LEVELS_MAX && *p; i++) {
            l->packet_us[i] = (uint32_t)strtoul(p, &p, 10);
            if (*p == ',') {
                p++;
            }
        }
    }
    *src = (uint32_t)kv_ul(line, "src", 0);
    cxp_record_clear(rec);
    *have_rec = find_kv(line, "rec_c10", v, sizeof(v)) != NULL || find_kv(line, "rec_level", v, sizeof(v)) != NULL;
    rec->c10 = (uint16_t)kv_ul(line, "rec_c10", 0);
    rec->c_exact = (uint8_t)kv_ul(line, "rec_exact", 0);
    rec->level = (uint8_t)kv_ul(line, "rec_level", 0xff);
    rec->top_fails = (uint8_t)kv_ul(line, "rec_tf", 0);
    rec->mode = (uint8_t)kv_ul(line, "rec_mode", 0);
    rec->period = (uint8_t)kv_ul(line, "rec_n", 0);
    rec->rate_hz = (uint32_t)kv_ul(line, "rec_rate", l->rate_hz);
}

static cxp_state_t state_of(const char *name)
{
    for (int i = CXP_ST_OFF; i <= CXP_ST_SUSPEND; i++) {
        if (strcmp(cxp_state_name((cxp_state_t)i), name) == 0) {
            return (cxp_state_t)i;
        }
    }
    return CXP_ST_IDLE;
}

/*
 * A stream already running when the capture began: started now, then put
 * into the state the capture's first status line shows, as if its settle
 * had ended there. What the stream measured before (capacity seconds, the
 * source rate, the periods tried, the timers) is not known and starts
 * empty; the capacity and its kind are taken from the status line.
 */
static void assume(cxp_t *p, uint32_t now, const char *line, cxp_acts_t *a)
{
    coex_link_t l;
    cxp_record_t rec;
    bool have_rec;
    uint32_t src;
    parse_link(line, &l, &rec, &have_rec, &src);
    if (src == 0) {
        src = cxp_rate_announced(COEX_SRC_LOSSLESS, 24, l.rate_hz ? l.rate_hz : 48000u, 2);
    }
    cxp_stream_started(p, now, &l, have_rec ? &rec : NULL, src, a);
    a->n = 0; /* the radio of the capture already has the state below */
    char v[32];
    cxp_state_t st = find_kv(line, "st", v, sizeof(v)) ? state_of(v) : CXP_ST_STOCK;
    if (st == CXP_ST_IDLE || st == CXP_ST_SETTLE) {
        return; /* nothing settled yet: the replay settles by itself */
    }
    uint8_t level = (uint8_t)kv_ul(line, "level", l.level_best);
    p->level = level;
    p->level_set = true;
    p->level_reason = (coex_reason_t)kv_ul(line, "reason", COEX_R_NONE);
    p->level_ms = now;
    p->link.level = level;
    uint32_t c10 = (uint32_t)kv_ul(line, "c10", 0);
    if (c10 != 0) {
        p->cap.c10 = c10;
        p->cap.kind = (cxp_cap_kind_t)kv_ul(line, "capk", CXP_CAP_PRIOR);
        if (p->cap.kind == CXP_CAP_EXACT && p->cap.n_meas == 0) {
            p->cap.n_meas = 1;
        }
    }
    cxp_env_t e;
    cxp_env(p, &e);
    cxp_eval_src_set(&p->eval, &e, l.packet_us[l.codec_has_levels ? level : 0]);
    cxp_level_eval_t ev;
    cxp_eval(p, &ev);
    memset(&p->dec, 0, sizeof(p->dec));
    p->dec.level_limit = level;
    p->dec.reason = p->level_reason;
    p->dec.need_bt_bp = ev.need_bt_bp;
    p->dec.fits = true;
    uint8_t n = (uint8_t)kv_ul(line, "n", 0);
    if (st == CXP_ST_WINDOW && n >= CXP_N_MIN && n <= CXP_N_MAX) {
        p->table_on = true;
        p->n = n;
        p->pct = (uint8_t)kv_ul(line, "pct", ev.cand[n - 1].start_pct);
        p->dec.mode = COEX_WINDOW;
        p->dec.period = n;
        p->dec.wifi_pct = p->pct;
        p->dec.floor_pct = (uint8_t)kv_ul(line, "fl", ev.cand[n - 1].floor_pct);
        p->dec.max_pct = (uint8_t)kv_ul(line, "mx", ev.cand[n - 1].max_pct);
        p->dec.lead_us = p->lead_ok ? CXP_LEAD_SHORT_US : 0;
    } else {
        p->dec.mode = COEX_STOCK;
        if (st == CXP_ST_WINDOW) {
            st = CXP_ST_STOCK;
        }
        if (st == CXP_ST_STOCK && l.packet_us[l.codec_has_levels ? level : 0] != 0) {
            /* The stream ran this level on the stock table. */
            p->stock_pps_m = 1000000000u / l.packet_us[l.codec_has_levels ? level : 0];
        }
    }
    p->st = st;
    p->used_r = e.r_bps;
    p->used_g = e.g_fps;
    p->used_tf = e.t_first_us;
    p->used_c = e.c10;
}

static void print_acts(const cxp_acts_t *a, char *buf, size_t len)
{
    size_t o = 0;
    buf[0] = 0;
    for (unsigned i = 0; i < a->n && o + 24 < len; i++) {
        const cxp_act_t *x = &a->a[i];
        int k = 0;
        switch (x->kind) {
        case CXP_ACT_REMOVE:
            k = snprintf(buf + o, len - o, "%sremove", o ? "," : "");
            break;
        case CXP_ACT_INSTALL:
            k = snprintf(buf + o, len - o, "%sinstall:%u/%u", o ? "," : "", x->n, x->pct);
            break;
        case CXP_ACT_LEVEL:
            k = snprintf(buf + o, len - o, "%slevel:%u(%s)", o ? "," : "", x->level, cxp_reason_name(x->reason));
            break;
        }
        if (k > 0) {
            o += (size_t)k;
        }
    }
    if (o == 0) {
        snprintf(buf, len, "-");
    }
}

int main(int argc, char **argv)
{
    bool only_changes = argc > 1 && strcmp(argv[1], "--changes") == 0;
    cxp_cfg_t cfg = { .mss = 1440, .wnd = 98304, .table_enabled = true, .lead_enabled = true,
                      .stock_wifi_pct = 40, .stock_bt_pct = 60 };
    static cxp_t p;
    bool inited = false;
    char line[2048];
    cxp_acts_t a;
    char acts[256];
    unsigned long samples = 0, actions = 0;
    uint32_t last_t = 0;
    bool have_t = false;

    while (fgets(line, sizeof(line), stdin)) {
        char *cxe = strstr(line, "CXE ");
        char *cxt = strstr(line, "CXT ");
        if (cxe == NULL && cxt == NULL) {
            continue;
        }
        if (!inited && (cxt != NULL || (cxe && !strstr(cxe, "ev=cfg")))) {
            cxp_init(&p, &cfg);
            inited = true;
        }
        if (cxe != NULL) {
            char ev[32];
            if (!find_kv(cxe, "ev", ev, sizeof(ev))) {
                continue;
            }
            uint32_t now = (uint32_t)kv_ul(cxe, "t", 0);
            a.n = 0;
            if (strcmp(ev, "cfg") == 0) {
                cxp_cfg_t was = cfg;
                cfg.mss = (uint32_t)kv_ul(cxe, "mss", cfg.mss);
                cfg.wnd = (uint32_t)kv_ul(cxe, "wnd", cfg.wnd);
                cfg.table_enabled = kv_ul(cxe, "table", 1) != 0;
                cfg.lead_enabled = kv_ul(cxe, "lead", 1) != 0;
                if (!inited || cfg.mss != was.mss || cfg.wnd != was.wnd || cfg.table_enabled != was.table_enabled ||
                    cfg.lead_enabled != was.lead_enabled) {
                    cxp_init(&p, &cfg);
                    inited = true;
                }
            } else if (strcmp(ev, "wifi_up") == 0) {
                cxp_wifi_up(&p, now, (uint32_t)kv_ul(cxe, "bi", 102400), (uint8_t)kv_ul(cxe, "dtim", 1));
            } else if (strcmp(ev, "wifi_lost") == 0) {
                cxp_wifi_lost(&p, now, &a);
            } else if (strcmp(ev, "start") == 0 || strcmp(ev, "plan") == 0) {
                coex_link_t l;
                cxp_record_t rec;
                bool have_rec;
                uint32_t src;
                parse_link(cxe, &l, &rec, &have_rec, &src);
                if (ev[0] == 's') {
                    cxp_stream_started(&p, now, &l, have_rec ? &rec : NULL, src, &a);
                } else {
                    cxp_plan_changed(&p, now, &l, &a);
                }
            } else if (strcmp(ev, "assume") == 0) {
                assume(&p, now, cxe, &a);
            } else if (strcmp(ev, "stop") == 0) {
                cxp_stream_stopped(&p, now, &a);
            } else if (strcmp(ev, "hold") == 0) {
                cxp_diag_hold(&p, now, (uint8_t)kv_ul(cxe, "n", 0), (uint8_t)kv_ul(cxe, "pct", 0),
                              (uint32_t)kv_ul(cxe, "s", 600), (uint8_t)kv_ul(cxe, "level", CXP_HOLD_LEVEL_KEEP), &a);
            } else if (strcmp(ev, "stock") == 0) {
                char v[8];
                cxp_set_stock(&p, now, find_kv(cxe, "v", v, sizeof(v)) ? strcmp(v, "on") == 0 : true, &a);
            } else {
                fprintf(stderr, "coex_replay: unknown event %s\n", ev);
                continue;
            }
            print_acts(&a, acts, sizeof(acts));
            actions += a.n;
            printf("t=%lu ev=%s st=%s acts=%s\n", (unsigned long)now, ev, cxp_state_name(p.st), acts);
            continue;
        }
        coex_sample_t s;
        uint32_t now;
        if (!cxp_parse_sample(cxt + 4, &now, &s)) {
            continue;
        }
        if (have_t && (uint32_t)(now - last_t) > 2500u) {
            /* A gap between two captures: this sample is a new base. */
            printf("t=%lu gap=%lus\n", (unsigned long)now, (unsigned long)((uint32_t)(now - last_t) / 1000u));
            p.have_prev = false;
        }
        last_t = now;
        have_t = true;
        cxp_tick(&p, now, &s, &a);
        samples++;
        actions += a.n;
        if (only_changes && a.n == 0 && p.last_rule == CXP_RULE_NONE) {
            continue;
        }
        print_acts(&a, acts, sizeof(acts));
        char tbl[16];
        if (p.table_on) {
            snprintf(tbl, sizeof(tbl), "%u/%u", p.n, p.pct);
        } else {
            snprintf(tbl, sizeof(tbl), "stock");
        }
        char sat[8];
        if (p.last_class.sat_pct == 0xff) {
            snprintf(sat, sizeof(sat), "-");
        } else {
            snprintf(sat, sizeof(sat), "%u", p.last_class.sat_pct);
        }
        printf("t=%lu st=%s tbl=%s lvl=%u wifi=%s bt=%s sat=%s lossy=%d rule=%s%s acts=%s\n", (unsigned long)now,
               cxp_state_name(p.st), tbl, p.level, cxp_wifi_class_name(p.last_class.wifi),
               p.last_class.bt_short ? "short" : "ok", sat, p.last_class.lossy ? 1 : 0, cxp_rule_name(p.last_rule),
               (p.last_rule != CXP_RULE_NONE && !p.last_rule_applied) ? "*" : "", acts);
    }
    fprintf(stderr, "coex_replay: %lu samples, %lu actions\n", samples, actions);
    return 0;
}
