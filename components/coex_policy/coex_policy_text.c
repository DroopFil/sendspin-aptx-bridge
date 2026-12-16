/*
 * Text of the coexistence policy's logic (coex_policy_text.h): the state
 * text and the CXT trace line. Only readers call these (the console, the
 * statistics printer, the host tools and tests); the logic itself formats
 * nothing.
 */

#include "coex_policy_text.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- State --------------------------------------------------------------------- */

size_t cxp_state_text(cxp_state_t st, uint8_t n, uint8_t pct, uint32_t hold_left_s, coex_reason_t off_reason,
                      char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    int k;
    switch (st) {
    case CXP_ST_WINDOW:
        k = snprintf(buf, len, "window/%u/%u", (unsigned)n, (unsigned)pct);
        break;
    case CXP_ST_HOLD:
        k = snprintf(buf, len, "hold/%lus", (unsigned long)hold_left_s);
        break;
    case CXP_ST_OFF:
        k = snprintf(buf, len, "off(%s)", cxp_reason_name(off_reason));
        break;
    default:
        k = snprintf(buf, len, "%s", cxp_state_name(st));
        break;
    }
    return k < 0 ? 0 : (size_t)k >= len ? len - 1 : (size_t)k;
}

size_t cxp_status_text(const cxp_t *p, char *buf, size_t len)
{
    return cxp_state_text(p->st, p->n, p->pct, p->hold_left_s, p->off_reason, buf, len);
}

/* --- Trace line (CXT) ----------------------------------------------------------- */

/* The inputs and actions of a tick record: " in=w:...,sat:...,..." and
 * " act=..."; nothing when the step took no rule and no action. */
static size_t inputs_text(const cxt_rec_t *r, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    buf[0] = 0;
    if (!(r->flags & CXT_F_INPUTS)) {
        return 0;
    }
    const cxt_tick_t *k = &r->u.tick;
    char sat[8];
    if (k->sat_pct == 0xffu) {
        snprintf(sat, sizeof(sat), "-");
    } else {
        snprintf(sat, sizeof(sat), "%u", (unsigned)k->sat_pct);
    }
    static const char kinds[] = { '~', '^', 'x' };
    int n = snprintf(buf, len, " in=w:%s,sat:%s,bt:%u,ref:%lu,c:%lu%c,cu:%lu,sf:%u",
                     cxp_wifi_class_name((cxp_wifi_class_t)k->wifi), sat, (r->flags & CXT_F_BT_SHORT) ? 1u : 0u,
                     (unsigned long)k->refused, (unsigned long)k->c10,
                     k->cap_kind < sizeof(kinds) ? kinds[k->cap_kind] : '?', (unsigned long)k->used_c,
                     (unsigned)k->sf);
    if (n >= 0 && (size_t)n < len && k->rule == CXP_RULE_SETTLE) {
        static const char *const plans[] = { "decided", "record" };
        int m = snprintf(buf + n, len - (size_t)n, ",plan:%s,tf:%u", k->plan < 2u ? plans[k->plan] : "?",
                         (unsigned)k->tf);
        n = m < 0 ? n : n + m;
    }
    if (n < 0 || (size_t)n >= len) {
        return n < 0 ? 0 : len - 1u;
    }
    size_t o = (size_t)n;
    for (unsigned i = 0; i < k->n_acts && o + 1u < len; i++) {
        const cxt_act_t *x = &k->acts[i];
        const char *sep = i == 0 ? " act=" : ",";
        int m = 0;
        switch ((cxp_act_kind_t)x->kind) {
        case CXP_ACT_LEVEL:
            m = snprintf(buf + o, len - o, "%sL%u(%s)", sep, (unsigned)x->a, cxp_reason_name((coex_reason_t)x->b));
            break;
        case CXP_ACT_INSTALL:
            m = snprintf(buf + o, len - o, "%sI%u/%u", sep, (unsigned)x->a, (unsigned)x->b);
            break;
        case CXP_ACT_REMOVE:
            m = snprintf(buf + o, len - o, "%sR", sep);
            break;
        }
        if (m < 0) {
            break;
        }
        o += (size_t)m;
        if (o >= len) {
            o = len - 1u;
            break;
        }
    }
    return o;
}

size_t cxp_fmt_inputs(const cxp_t *p, const cxp_acts_t *a, char *buf, size_t len)
{
    cxt_rec_t r;
    memset(&r, 0, sizeof(r));
    coex_sample_t s;
    memset(&s, 0, sizeof(s));
    cxt_fill_tick(&r, &s, p, a);
    return inputs_text(&r, buf, len);
}

static size_t clamp(int n, size_t len)
{
    return n < 0 ? 0 : (size_t)n >= len ? len - 1 : (size_t)n;
}

static size_t tick_text(const cxt_rec_t *r, char *buf, size_t len)
{
    int n = snprintf(buf, len, "CXT ");
    size_t o = clamp(n, len);
    coex_sample_t s;
    cxt_tick_sample(r, &s);
    o += cxp_fmt_sample(buf + o, len - o, r->t, &s);
    const cxt_tick_t *k = &r->u.tick;
    n = snprintf(buf + o, len - o, " st=%s rule=%s%s", cxp_state_name((cxp_state_t)k->st),
                 cxp_rule_name((cxp_rule_t)k->rule), (r->flags & CXT_F_PROPOSED) ? "*" : "");
    if (n > 0 && o + (size_t)n < len) {
        o += (size_t)n;
        o += inputs_text(r, buf + o, len - o);
    } else {
        o = len - 1u;
    }
    return o;
}

static size_t link_text(const cxt_rec_t *r, const char *ev, char *buf, size_t len)
{
    const cxt_link_t *l = &r->u.link;
    char rec[112] = "";
    if (l->have_rec) {
        snprintf(rec, sizeof(rec), " rec_c10=%u rec_exact=%u rec_level=%u rec_mode=%u rec_n=%u rec_rate=%lu rec_tf=%u",
                 l->rec_c10, l->rec_exact, l->rec_level, l->rec_mode, l->rec_n, (unsigned long)l->rec_rate, l->rec_tf);
    }
    int n = snprintf(buf, len,
                     "CXE t=%lu ev=%s role=%u levels=%u best=%u worst=%u pus=%lu,%lu,%lu,%lu,%lu slots=%u oct=%u "
                     "rate=%lu src=%lu%s",
                     (unsigned long)r->t, ev, l->role, l->levels, l->best, l->worst, (unsigned long)l->pus[0],
                     (unsigned long)l->pus[1], (unsigned long)l->pus[2], (unsigned long)l->pus[3],
                     (unsigned long)l->pus[4], l->slots, l->oct, (unsigned long)l->rate_hz, (unsigned long)l->src_bps,
                     rec);
    return clamp(n, len);
}

size_t cxt_rec_text(const cxt_rec_t *r, char *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    unsigned long t = r->t;
    int n;
    switch ((cxt_kind_t)r->kind) {
    case CXT_REC_TICK:
        return tick_text(r, buf, len);
    case CXT_REC_CFG: {
        const cxt_cfg_t *c = &r->u.cfg;
        n = snprintf(buf, len, "CXE t=%lu ev=cfg mss=%lu wnd=%lu table=%d lead=%d stock=%u/%u", t,
                     (unsigned long)c->mss, (unsigned long)c->wnd, c->table, c->lead, c->stock_w, c->stock_b);
        break;
    }
    case CXT_REC_START:
        return link_text(r, "start", buf, len);
    case CXT_REC_PLAN:
        return link_text(r, "plan", buf, len);
    case CXT_REC_STOP:
        n = snprintf(buf, len, "CXE t=%lu ev=stop", t);
        break;
    case CXT_REC_WIFI_LOST:
        n = snprintf(buf, len, "CXE t=%lu ev=wifi_lost", t);
        break;
    case CXT_REC_WIFI_UP:
        n = snprintf(buf, len, "CXE t=%lu ev=wifi_up bi=%lu dtim=%u", t, (unsigned long)r->u.wifi.bi_us,
                     r->u.wifi.dtim);
        break;
    case CXT_REC_STOCK:
        n = snprintf(buf, len, "CXE t=%lu ev=stock v=%s", t, r->u.stock_on ? "on" : "off");
        break;
    case CXT_REC_HOLD:
        if (r->u.hold.n == 0) {
            n = snprintf(buf, len, "CXE t=%lu ev=hold n=0", t);
        } else if (r->u.hold.level != CXP_HOLD_LEVEL_KEEP) {
            n = snprintf(buf, len, "CXE t=%lu ev=hold n=%u pct=%u s=%lu level=%u", t, r->u.hold.n, r->u.hold.pct,
                         (unsigned long)r->u.hold.s, r->u.hold.level);
        } else {
            n = snprintf(buf, len, "CXE t=%lu ev=hold n=%u pct=%u s=%lu", t, r->u.hold.n, r->u.hold.pct,
                         (unsigned long)r->u.hold.s);
        }
        break;
    default:
        n = snprintf(buf, len, "CXE t=%lu ev=?", t);
        break;
    }
    return clamp(n, len);
}

typedef enum { F_U32, F_U8, F_BOOL } fkind_t;

typedef struct {
    const char *key;
    size_t off;
    fkind_t kind;
} sfield_t;

#define SF(k, f, t) { k, offsetof(coex_sample_t, f), t }
static const sfield_t s_fields[] = {
    SF("pk", bt_packets, F_U32),       SF("sf", bt_send_full, F_U32),   SF("tq", bt_txq_overflow, F_U32),
    SF("md", bt_media_drop, F_U32),    SF("pmin", pipe_min_fill_ms, F_U32), SF("pnom", pipe_nominal_ms, F_U32),
    SF("pu", pipe_underruns, F_U32),   SF("ss", ss_stream, F_BOOL),     SF("sy", ss_synced, F_BOOL),
    SF("bu", ss_bursts, F_U32),        SF("un", ss_unanswered, F_U32),  SF("ls", ss_lost_sync, F_U32),
    SF("sst", ss_starts, F_U32),
    SF("sc", src_codec, F_U8),         SF("sb", src_bits, F_U8),        SF("sr", src_rate_hz, F_U32),
    SF("acl", acl_links, F_U8),        SF("win", rx_windows, F_U32),    SF("sat", rx_sat, F_U32),
    SF("oct", rx_octets, F_U32),       SF("rep", tcp_repairs, F_U32),   SF("bn", burst_n, F_U32),
    SF("bf", burst_first_us, F_U32),   SF("bfr", burst_frames, F_U32),  SF("bus", burst_us, F_U32),
    SF("rst", restarts, F_U32),        SF("lot", lib_other_table, F_BOOL),
};
#define N_FIELDS (sizeof(s_fields) / sizeof(s_fields[0]))

size_t cxp_fmt_sample(char *buf, size_t len, uint32_t now_ms, const coex_sample_t *s)
{
    if (len == 0) {
        return 0;
    }
    size_t o = 0;
    int n = snprintf(buf, len, "t=%lu", (unsigned long)now_ms);
    if (n < 0) {
        buf[0] = 0;
        return 0;
    }
    o = (size_t)n < len ? (size_t)n : len - 1;
    for (unsigned i = 0; i < N_FIELDS && o < len - 1; i++) {
        const uint8_t *base = (const uint8_t *)s + s_fields[i].off;
        unsigned long v;
        switch (s_fields[i].kind) {
        case F_U32: {
            uint32_t x;
            memcpy(&x, base, sizeof(x));
            v = x;
            break;
        }
        case F_U8:
            v = *base;
            break;
        default: {
            bool b;
            memcpy(&b, base, sizeof(b));
            v = b ? 1u : 0u;
            break;
        }
        }
        n = snprintf(buf + o, len - o, " %s=%lu", s_fields[i].key, v);
        if (n < 0) {
            break;
        }
        o += (size_t)n < len - o ? (size_t)n : len - o - 1;
    }
    return o;
}

bool cxp_parse_sample(const char *line, uint32_t *now_ms, coex_sample_t *s)
{
    memset(s, 0, sizeof(*s));
    bool have_t = false;
    const char *p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        const char *k = p;
        while (*p && *p != '=' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            p++;
        }
        if (*p != '=') {
            while (*p && *p != ' ' && *p != '\t') {
                p++;
            }
            continue;
        }
        size_t kl = (size_t)(p - k);
        p++;
        char *end;
        unsigned long v = strtoul(p, &end, 10);
        p = end;
        while (*p && *p != ' ' && *p != '\t') {
            p++;
        }
        if (kl == 1 && k[0] == 't') {
            *now_ms = (uint32_t)v;
            have_t = true;
            continue;
        }
        for (unsigned i = 0; i < N_FIELDS; i++) {
            if (strlen(s_fields[i].key) == kl && memcmp(s_fields[i].key, k, kl) == 0) {
                uint8_t *base = (uint8_t *)s + s_fields[i].off;
                if (s_fields[i].kind == F_U32) {
                    uint32_t x = (uint32_t)v;
                    memcpy(base, &x, sizeof(x));
                } else if (s_fields[i].kind == F_U8) {
                    *base = (uint8_t)v;
                } else {
                    bool b = v != 0;
                    memcpy(base, &b, sizeof(b));
                }
                break;
            }
        }
    }
    return have_t;
}
