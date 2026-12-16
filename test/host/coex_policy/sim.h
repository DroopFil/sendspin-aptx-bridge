/*
 * Simulation harness for the policy tests: a fake radio that executes
 * the policy's actions, a one-second traffic generator that builds the
 * cumulative sample, and the invariants every step must keep. Set
 * CXP_VERBOSE=1 in the environment to print every action.
 */

#ifndef COEX_SIM_H
#define COEX_SIM_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "coex_policy_logic.h"
#include "coex_policy_text.h"

#define PKT_HQ 5333u
#define PKT_SQ 8000u
#define BI_US  102400u

typedef struct {
    cxp_t p;
    uint32_t now;
    coex_sample_t s;
    /* fake radio and link */
    bool own;
    uint8_t n, pct;
    uint16_t lead;
    uint8_t level;
    coex_reason_t why;
    unsigned installs, removes, levels;
    /* actions of the run as text, newest last */
    char log[8192];
    size_t log_len;
    /* Capacity of the simulated link, tenths of exchanges per second; 0:
     * every packet is accepted. Otherwise the healthy second carries at
     * most this times the Bluetooth share of the table in force, and the
     * rest of the plan's packets is refused. */
    uint32_t true_c10;
    unsigned t_s;          /* seconds since the start of the simulation */
    unsigned burst_phase;  /* seconds until the next time-sync burst */
    bool verbose;
    bool trace_inputs;     /* check the trace's inputs of every change */
} sim_t;

/* One second of traffic. */
typedef struct {
    uint32_t win, sat, oct, rep, under, pkts, refused, unans, lost;
    uint32_t starts;       /* the player's stream (re)started in this second */
    uint32_t drops;        /* media packets the stack dropped after accepting them */
    bool burst;            /* a time-sync burst completes in this second */
    bool synced, stream;
    uint32_t min_fill, nominal;
    uint8_t acl;
    bool other;
} traffic_t;

static inline void sim_log(sim_t *m, const char *fmt, unsigned a, unsigned b, unsigned c)
{
    char tmp[64];
    int k = snprintf(tmp, sizeof(tmp), fmt, a, b, c);
    if (k < 0) {
        return;
    }
    if (m->log_len + (size_t)k + 2 < sizeof(m->log)) {
        memcpy(m->log + m->log_len, tmp, (size_t)k);
        m->log_len += (size_t)k;
        m->log[m->log_len++] = ' ';
        m->log[m->log_len] = 0;
    }
    if (m->verbose) {
        printf("  t=%u %s  [%s]\n", m->t_s, tmp, cxp_state_name(m->p.st));
    }
}

static inline void sim_clear_log(sim_t *m)
{
    m->log_len = 0;
    m->log[0] = 0;
}

/* Executes the actions in order, as the radio file and the application do. */
static inline void sim_exec(sim_t *m, const cxp_acts_t *a)
{
    for (unsigned i = 0; i < a->n; i++) {
        const cxp_act_t *x = &a->a[i];
        switch (x->kind) {
        case CXP_ACT_REMOVE:
            CHECK(m->own); /* only a table in force is removed */
            m->own = false;
            m->removes++;
            sim_log(m, "R", 0, 0, 0);
            break;
        case CXP_ACT_INSTALL:
            CHECK(x->n >= CXP_N_MIN && x->n <= CXP_N_MAX);
            CHECK(x->pct >= CXP_PCT_MIN && x->pct <= CXP_IMAGE_PCT_MAX);
            m->own = true;
            m->n = x->n;
            m->pct = x->pct;
            m->lead = x->lead_us;
            m->installs++;
            sim_log(m, "I%u/%u", x->n, x->pct, 0);
            break;
        case CXP_ACT_LEVEL:
            m->level = x->level;
            m->why = x->reason;
            m->levels++;
            if (x->reason == COEX_R_NONE) {
                sim_log(m, "L%u", x->level, 0, 0);
            } else {
                char tmp[32];
                snprintf(tmp, sizeof(tmp), "L%%u(%s)", cxp_reason_name(x->reason));
                sim_log(m, tmp, x->level, 0, 0);
            }
            break;
        }
    }
}

/* What must hold after every call. */
static inline void sim_check(sim_t *m)
{
    /* An own table exactly in state window, and the radio agrees. */
    CHECK_EQ(m->own, m->p.table_on);
    if (m->p.st != CXP_ST_WINDOW) {
        CHECK(!m->own);
    }
    if (m->own) {
        CHECK_EQ(m->n, m->p.n);
        CHECK_EQ(m->pct, m->p.pct);
    }
    if (m->p.stream && m->p.level_set) {
        CHECK_EQ(m->level, m->p.level);
    }
}

static inline cxp_cfg_t sim_cfg(void)
{
    cxp_cfg_t c;
    memset(&c, 0, sizeof(c));
    c.mss = 1440;
    c.wnd = 98304;
    c.table_enabled = true;
    c.lead_enabled = true;
    c.stock_wifi_pct = 40;
    c.stock_bt_pct = 60;
    return c;
}

static inline coex_link_t sim_link(void)
{
    coex_link_t l;
    memset(&l, 0, sizeof(l));
    l.role = COEX_ROLE_MASTER;
    l.codec_has_levels = 1;
    l.level_best = 0;
    l.level_worst = 4;
    l.packet_us[0] = PKT_HQ;
    l.packet_us[1] = PKT_SQ;
    l.packet_us[2] = 10667;
    l.packet_us[3] = 13333;
    l.packet_us[4] = 16000;
    l.packet_octets = 671;
    l.slots = 6;
    l.rate_hz = 48000;
    return l;
}

static inline uint32_t sim_src_bps(void)
{
    return cxp_rate_announced(COEX_SRC_LOSSLESS, 24, 48000, 2);
}

/* Healthy traffic for the table in force: Wi-Fi windows per second from the
 * period, 240 KB per second, every packet of the level accepted. */
static inline traffic_t sim_healthy(const sim_t *m)
{
    traffic_t t;
    memset(&t, 0, sizeof(t));
    uint32_t period_us = m->own ? m->n * BI_US : BI_US;
    t.win = (1000000u + period_us / 2u) / period_us;
    t.oct = 240000;
    uint32_t pkt = m->p.link.packet_us[m->p.link.codec_has_levels ? m->level : 0];
    t.pkts = pkt ? 1000000u / pkt : 0;
    if (m->true_c10 != 0) {
        uint32_t share = m->own ? 100u - m->pct : m->p.cfg.stock_bt_pct;
        uint32_t carry = m->true_c10 * share / 1000u;
        if (carry < t.pkts) {
            t.refused = t.pkts - carry;
            t.pkts = carry;
        }
    }
    t.synced = true;
    t.stream = true;
    t.min_fill = 180;
    t.nominal = 200;
    t.acl = 1;
    return t;
}

/* One second: the traffic into the sample, a tick, the actions executed. */
static inline void sim_step(sim_t *m, const traffic_t *t)
{
    m->now += 1000;
    m->t_s++;
    coex_sample_t *s = &m->s;
    s->rx_windows += t->win;
    s->rx_sat += t->sat;
    s->rx_octets += t->oct;
    s->tcp_repairs += t->rep;
    s->pipe_underruns += t->under;
    s->bt_packets += t->pkts;
    s->bt_send_full += t->refused;
    s->bt_media_drop += t->drops;
    s->ss_unanswered += t->unans;
    s->ss_lost_sync += t->lost;
    s->ss_starts += t->starts;
    s->ss_stream = t->stream;
    s->ss_synced = t->synced;
    s->pipe_min_fill_ms = t->min_fill;
    s->pipe_nominal_ms = t->nominal;
    s->acl_links = t->acl;
    s->lib_other_table = t->other;
    s->src_codec = COEX_SRC_LOSSLESS;
    s->src_bits = 24;
    s->src_rate_hz = 48000;
    if (t->burst) {
        s->ss_bursts++;
    }
    cxp_acts_t a;
    cxp_tick(&m->p, m->now, s, &a);
    /* Every change of the table or the level carries the rule that took
     * it, applied. */
    if (a.n > 0 && (m->p.last_rule == CXP_RULE_NONE || !m->p.last_rule_applied)) {
        fprintf(stderr, "t=%u: actions without an applied rule (rule %s)\n", m->t_s, cxp_rule_name(m->p.last_rule));
        check_failures++;
    }
    if (m->trace_inputs) {
        char in[256];
        cxp_fmt_inputs(&m->p, &a, in, sizeof(in));
        if (a.n > 0 && strstr(in, " in=w:") == NULL) {
            fprintf(stderr, "t=%u: no inputs in the trace of a change\n", m->t_s);
            check_failures++;
        }
    }
    sim_exec(m, &a);
    sim_check(m);
}

/* n healthy seconds (a time-sync burst every nine seconds, all answered). */
static inline void sim_run_healthy(sim_t *m, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        traffic_t t = sim_healthy(m);
        if (++m->burst_phase >= 9) {
            m->burst_phase = 0;
            t.burst = true;
        }
        sim_step(m, &t);
    }
}

static inline void sim_init(sim_t *m, const cxp_cfg_t *cfg)
{
    memset(m, 0, sizeof(*m));
    const char *v = getenv("CXP_VERBOSE");
    m->verbose = v != NULL && v[0] == '1';
    cxp_init(&m->p, cfg);
    m->now = 100000;
    m->s.acl_links = 1;
    cxp_acts_t a;
    cxp_tick(&m->p, m->now, &m->s, &a); /* first sample: the base of the differences */
    sim_exec(m, &a);
}

/* Associated for a while, then the stream starts. */
static inline void sim_start(sim_t *m, const coex_link_t *link, const cxp_record_t *rec)
{
    cxp_wifi_up(&m->p, m->now, BI_US, 2);
    for (int i = 0; i < 5; i++) {
        traffic_t t = sim_healthy(m);
        t.oct = 0;
        t.stream = false;
        t.pkts = 0;
        sim_step(m, &t);
    }
    cxp_acts_t a;
    cxp_stream_started(&m->p, m->now, link, rec, sim_src_bps(), &a);
    sim_exec(m, &a);
    sim_check(m);
}

static inline bool sim_log_has(const sim_t *m, const char *s)
{
    return strstr(m->log, s) != NULL;
}

#define CHECK_LOG(m, want)                                                                        \
    do {                                                                                          \
        if (strcmp((m)->log, (want)) != 0) {                                                      \
            fprintf(stderr, "%s:%d: actions \"%s\", expected \"%s\"\n", __FILE__, __LINE__,       \
                    (m)->log, (want));                                                            \
            check_failures++;                                                                     \
        }                                                                                         \
    } while (0)

#endif
