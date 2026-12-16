/*
 * The proven table's valve (coex_policy_valve.c): start phase, steady
 * state, fallback, thresholds and hysteresis; and its use by the policy
 * (coex_policy_logic.c) on the fake radio of sim.h.
 */
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "coex_policy_logic.h"
#include "coex_policy_valve.h"
#include "sim.h"

static const cxv_cfg_t CFG = CXV_CFG_DEFAULT;

typedef struct {
    cxv_t v;
    cxv_in_t in;
    unsigned t;
} vsim_t;

static void vs_init(vsim_t *s)
{
    memset(s, 0, sizeof(*s));
    cxv_init(&s->v, &CFG);
    s->in.stream = true;
    s->in.playing = true;
    s->in.lead_valid = true;
}

/* One second with this lead; the clock is fed every feed_every seconds (0: never). */
static void vs_step(vsim_t *s, int32_t lead_ms, unsigned feed_every)
{
    s->t++;
    s->in.lead_ms = lead_ms;
    if (feed_every && s->t % feed_every == 0) {
        s->in.fed++;
    }
    cxv_step(&s->v, &CFG, &s->in);
    s->in.restart = false;
}

/* A start: the lead grows from 300 ms by rate ms per second up to top,
 * then stays there. Returns the second the valve went up; 0 if not within
 * limit seconds. */
static unsigned vs_fill(vsim_t *s, int32_t rate, int32_t top, unsigned feed_every, unsigned limit)
{
    int32_t lead = 300;
    for (unsigned i = 1; i <= limit; i++) {
        vs_step(s, lead, feed_every);
        if (s->v.st == CXV_STEADY) {
            return i;
        }
        lead = lead + rate > top ? top : lead + rate;
    }
    return 0;
}

static void test_first_start(void)
{
    vsim_t s;
    vs_init(&s);
    CHECK_EQ(s.v.st, CXV_IDLE);
    vs_step(&s, 300, 9);
    CHECK_EQ(s.v.st, CXV_START);
    CHECK(cxv_wide(&s.v));
    CHECK_EQ(s.v.starts, 1);
    /* 700 ms more audio per second up to 5 s: 7 s of fill, then the hold
     * of 5 s on the plateau (the first plateau second counts). */
    unsigned up = vs_fill(&s, 700, 5000, 3, 60);
    CHECK(up >= 12 && up <= 14);
    CHECK_EQ(s.v.st, CXV_STEADY);
    CHECK(!cxv_wide(&s.v));
    CHECK_EQ(s.v.ups, 1);
    CHECK_EQ(s.v.falls, 0);
    CHECK_EQ(s.v.last_up_s, up + 1);
    /* Steady with the jitter of a stream that keeps up. */
    for (int i = 0; i < 300; i++) {
        vs_step(&s, 5000 + (i % 3) * 300 - 300, 9);
    }
    CHECK_EQ(s.v.st, CXV_STEADY);
    CHECK_EQ(s.v.falls, 0);
}

/* The plateau alone is not enough: the clock must have been measured again. */
static void test_needs_clock(void)
{
    vsim_t s;
    vs_init(&s);
    vs_step(&s, 5000, 0);
    for (int i = 0; i < 30; i++) {
        vs_step(&s, 5000, 0);
    }
    CHECK_EQ(s.v.st, CXV_START);
    s.in.fed++;
    vs_step(&s, 5000, 0);
    CHECK_EQ(s.v.st, CXV_STEADY);
}

/* Below the up mark the valve stays wide, however flat the lead. */
static void test_below_up_mark(void)
{
    vsim_t s;
    vs_init(&s);
    for (int i = 0; i < 60; i++) {
        vs_step(&s, CFG.up_ms - 100, 2);
    }
    CHECK_EQ(s.v.st, CXV_START);
    CHECK_EQ(s.v.ups, 0);
}

/* A lead still rising fast is not settled, even above the up mark. */
static void test_rising(void)
{
    vsim_t s;
    vs_init(&s);
    int32_t lead = 3000;
    for (int i = 0; i < 20; i++) {
        vs_step(&s, lead, 2);
        lead += 200; /* 1000 ms over the hold: above rise_ms */
    }
    CHECK_EQ(s.v.st, CXV_START);
    /* Slower growth is a plateau. */
    for (int i = 0; i < 8; i++) {
        vs_step(&s, lead, 2);
        lead += 50;
    }
    CHECK_EQ(s.v.st, CXV_STEADY);
}

static void reach_steady(vsim_t *s)
{
    vs_init(s);
    CHECK(vs_fill(s, 1000, 5000, 2, 60) != 0);
    /* past the quick span, so that a fall does not double the hold */
    for (int i = 0; i < (int)CFG.quick_s; i++) {
        vs_step(s, 5000, 9);
    }
    CHECK_EQ(s->v.st, CXV_STEADY);
}

/* A track change: the new track's first chunk is held for little time. */
static void test_fall_low(void)
{
    vsim_t s;
    reach_steady(&s);
    vs_step(&s, 5000 - CFG.drop_ms + 100, 9); /* a smaller step: no fall */
    CHECK_EQ(s.v.st, CXV_STEADY);
    vs_step(&s, 400, 9);
    CHECK_EQ(s.v.st, CXV_FALL);
    CHECK(cxv_wide(&s.v));
    CHECK_EQ(s.v.falls, 1);
    CHECK_EQ(s.v.hold_s, CFG.hold_s);
    /* and back up by the same rule */
    unsigned up = vs_fill(&s, 1000, 5000, 3, 60);
    CHECK(up != 0);
    CHECK_EQ(s.v.ups, 2);
}

/* Intake behind real time: the lead drains a second per second; the fall
 * comes before the low mark. */
static void test_fall_behind(void)
{
    vsim_t s;
    reach_steady(&s);
    int32_t lead = 5000;
    unsigned fell = 0;
    for (unsigned i = 1; i <= 10 && !fell; i++) {
        lead -= 800;
        vs_step(&s, lead, 9);
        if (s.v.st == CXV_FALL) {
            fell = i;
        }
    }
    CHECK(fell >= 2 && fell <= CFG.drop_s);
    CHECK(lead > CFG.low_ms);
}

/* A slow decline within the normal range is not behind. */
static void test_no_fall_slow(void)
{
    vsim_t s;
    reach_steady(&s);
    int32_t lead = 5000;
    for (int i = 0; i < 20; i++) {
        lead -= 100;
        vs_step(&s, lead, 9);
    }
    CHECK_EQ(s.v.st, CXV_STEADY);
    /* One second without a valid lead changes nothing. */
    s.in.lead_valid = false;
    vs_step(&s, -10000, 9);
    CHECK_EQ(s.v.st, CXV_STEADY);
}

/* A fall soon after going up doubles the hold, up to its bound; a long
 * steady phase returns it. */
static void test_hysteresis(void)
{
    vsim_t s;
    reach_steady(&s);
    vs_step(&s, 400, 9); /* fall after a long steady phase: hold unchanged */
    CHECK_EQ(s.v.hold_s, CFG.hold_s);
    unsigned expect = CFG.hold_s;
    for (int k = 0; k < 6; k++) {
        unsigned up = vs_fill(&s, 1000, 5000, 1, 120);
        CHECK(up != 0);
        /* the hold in force: the plateau must last that long */
        CHECK(up >= 5u + expect);
        vs_step(&s, 5000, 1);
        vs_step(&s, 400, 1); /* quick fall */
        CHECK_EQ(s.v.st, CXV_FALL);
        expect = expect * 2u > CFG.hold_max_s ? CFG.hold_max_s : expect * 2u;
        CHECK_EQ(s.v.hold_s, expect);
    }
    CHECK_EQ(s.v.hold_s, CFG.hold_max_s);
    CHECK(vs_fill(&s, 1000, 5000, 1, 120) != 0);
    for (int i = 0; i < (int)CFG.quick_s; i++) {
        vs_step(&s, 5000, 9);
    }
    CHECK_EQ(s.v.hold_s, CFG.hold_s);
    /* a new stream also returns it */
    vs_step(&s, 400, 1);
    CHECK_EQ(s.v.hold_s, CFG.hold_s);
    CHECK(vs_fill(&s, 1000, 5000, 1, 120) != 0);
    vs_step(&s, 400, 1);
    CHECK_EQ(s.v.hold_s, 2u * CFG.hold_s);
    s.in.restart = true;
    vs_step(&s, 400, 1);
    CHECK_EQ(s.v.st, CXV_START);
    CHECK_EQ(s.v.hold_s, CFG.hold_s);
}

/* A restart (pause and play, a rate change) enters the start phase from any
 * state; the end of the stream goes idle. */
static void test_restart_and_idle(void)
{
    vsim_t s;
    reach_steady(&s);
    s.in.restart = true;
    vs_step(&s, 5000, 9);
    CHECK_EQ(s.v.st, CXV_START);
    CHECK_EQ(s.v.starts, 2);
    s.in.stream = false;
    vs_step(&s, 0, 9);
    CHECK_EQ(s.v.st, CXV_IDLE);
    CHECK(!cxv_wide(&s.v));
    s.in.stream = true;
    vs_step(&s, 300, 9);
    CHECK_EQ(s.v.st, CXV_START);
    CHECK_EQ(s.v.starts, 3);
    /* the clock count of the new phase starts from here */
    for (int i = 0; i < 20; i++) {
        vs_step(&s, 5000, 0);
    }
    CHECK_EQ(s.v.st, CXV_START);
}

/* A start with a long enough start lead: HEAVY while the first play time is
 * ahead, then straight to STEADY, never wide. */
static void test_heavy_direct(void)
{
    vsim_t s;
    vs_init(&s);
    s.in.to_play_valid = true;
    int32_t to_play = 3000, lead = 3000;
    unsigned steady_at = 0;
    for (unsigned i = 1; i <= 10 && !steady_at; i++) {
        s.in.to_play_ms = to_play;
        vs_step(&s, lead, 0);
        if (to_play > CFG.switch_ms) {
            CHECK_EQ(s.v.st, CXV_HEAVY);
            CHECK(!cxv_wide(&s.v));
        }
        if (s.v.st == CXV_STEADY) {
            steady_at = i;
        }
        to_play -= 1000;
        lead += 1500; /* intake at 2.5x real time */
    }
    CHECK(steady_at != 0);
    CHECK_EQ(s.v.heavies, 1);
    CHECK_EQ(s.v.direct, 1);
    CHECK_EQ(s.v.shorts, 0);
    CHECK_EQ(s.v.starts, 0);
    CHECK(s.v.last_switch_lead_ms >= CFG.up_ms);
}

/* A start lead too short for the fill: HEAVY, then the wide start phase. */
static void test_heavy_short(void)
{
    vsim_t s;
    vs_init(&s);
    s.in.to_play_valid = true;
    s.in.to_play_ms = 1500;
    vs_step(&s, 900, 0);
    CHECK_EQ(s.v.st, CXV_HEAVY);
    s.in.to_play_ms = 500;
    vs_step(&s, 1400, 0);
    CHECK_EQ(s.v.st, CXV_START);
    CHECK(cxv_wide(&s.v));
    CHECK_EQ(s.v.shorts, 1);
    CHECK_EQ(s.v.starts, 1);
    /* the first play time passed: no HEAVY again in this start */
    s.in.to_play_ms = -500;
    vs_step(&s, 1800, 0);
    CHECK_EQ(s.v.st, CXV_START);
}

/* A pause (the player has no stream, the link carries silence) is HEAVY;
 * a track change in the stream (the first play time of the new track
 * ahead) as well, from STEADY. With switch_ms 0 there is no HEAVY. */
static void test_heavy_pause_and_skip(void)
{
    vsim_t s;
    reach_steady(&s);
    s.in.playing = false;
    vs_step(&s, 400, 0);
    CHECK_EQ(s.v.st, CXV_HEAVY);
    s.in.playing = true;
    s.in.restart = true;
    s.in.to_play_valid = true;
    s.in.to_play_ms = 2500;
    vs_step(&s, 2800, 0);
    CHECK_EQ(s.v.st, CXV_HEAVY);
    s.in.to_play_ms = 1100;
    vs_step(&s, 3500, 0);
    CHECK_EQ(s.v.st, CXV_STEADY);
    /* a skip inside the stream: the new track's first chunk ahead */
    for (int i = 0; i < 10; i++) {
        s.in.to_play_ms = -1000 * (i + 1);
        vs_step(&s, 3000, 0);
    }
    CHECK_EQ(s.v.st, CXV_STEADY);
    s.in.to_play_ms = 1900;
    vs_step(&s, 2300, 0);
    CHECK_EQ(s.v.st, CXV_HEAVY);
    CHECK_EQ(s.v.heavies, 2); /* the pause and the start after it are one phase */

    cxv_cfg_t off = CFG;
    off.switch_ms = 0;
    cxv_t v;
    cxv_init(&v, &off);
    cxv_in_t in = { .stream = true, .playing = true, .to_play_valid = true, .to_play_ms = 3000,
                    .lead_valid = true, .lead_ms = 500 };
    cxv_step(&v, &off, &in);
    CHECK_EQ(v.st, CXV_START);
    in.playing = false;
    cxv_step(&v, &off, &in);
    CHECK_EQ(v.st, CXV_IDLE);
}

/* --- In the policy, on the fake radio ------------------------------------------ */

static coex_link_t link_96k(void)
{
    coex_link_t l = sim_link();
    l.rate_hz = 96000;
    return l;
}

static void p_step(sim_t *m, int32_t lead_ms, bool valid)
{
    traffic_t t = sim_healthy(m);
    if (++m->burst_phase >= 9) {
        m->burst_phase = 0;
        t.burst = true;
        m->s.ss_clock_fed++;
    }
    m->s.ss_lead_valid = valid;
    m->s.ss_lead_ms = lead_ms;
    sim_step(m, &t);
}

/* The proven table goes wide at SQ while the lead builds up, then back to
 * 12 % at HQ; a drop of the lead in the stream goes wide again. The share
 * moves within the period, the level goes down before the share widens
 * and up after it narrows. */
static void test_policy_valve(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S; i++) {
        p_step(&m, 300 + (int32_t)i * 300, true);
    }
    CHECK(cxp_proven_in_force(&m.p));
    CHECK(sim_log_has(&m, "I3/12 L0 L1(settle) I3/18 "));
    CHECK_EQ(m.pct, 18);
    CHECK_EQ(m.level, 1);
    CHECK_EQ(m.p.last_rule, CXP_RULE_VALVE_WIDE);
    sim_clear_log(&m);
    int32_t lead = 300 + (int32_t)CXP_SETTLE_S * 300;
    unsigned up = 0;
    for (unsigned i = 1; i <= 60 && !up; i++) {
        lead = lead + 500 > 5000 ? 5000 : lead + 500;
        p_step(&m, lead, true);
        if (m.pct == 12) {
            up = i;
        }
    }
    CHECK(up != 0);
    CHECK_LOG(&m, "I3/12 L0 ");
    CHECK_EQ(m.level, 0);
    CHECK_EQ(m.p.last_rule, CXP_RULE_VALVE_NARROW);
    CHECK(cxp_proven_in_force(&m.p)); /* the share move keeps the proven table, and tick-tock */
    sim_clear_log(&m);
    for (int i = 0; i < 120; i++) {
        p_step(&m, 5000, true);
    }
    CHECK_LOG(&m, "");
    /* a track change */
    p_step(&m, 400, true);
    CHECK_LOG(&m, "L1(settle) I3/18 ");
    CHECK_EQ(m.p.valve.falls, 1);
    /* switched off: back to the proven table at once */
    sim_clear_log(&m);
    cxp_valve_set(&m.p, false, 0);
    p_step(&m, 400, true);
    CHECK_LOG(&m, "I3/12 L0 ");
    cxp_valve_set(&m.p, true, 20);
    p_step(&m, 400, true);
    CHECK_EQ(m.pct, 20);
}

/* No audio due: 80 % at the lowest level; then straight to 12 % at HQ. */
static void test_policy_heavy(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 30; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    sim_clear_log(&m);
    m.s.ss_start_valid = true;
    m.s.ss_to_play_ms = 2500;
    p_step(&m, 2600, true);
    CHECK_LOG(&m, "L4(settle) I3/80 ");
    CHECK_EQ(m.p.last_rule, CXP_RULE_VALVE_HEAVY);
    CHECK(cxp_proven_in_force(&m.p));
    sim_clear_log(&m);
    m.s.ss_to_play_ms = 1000;
    p_step(&m, 3200, true);
    CHECK_LOG(&m, "I3/12 L0 ");
    CHECK_EQ(m.p.valve.direct, 1);
    CHECK(!sim_log_has(&m, "L1"));
}

/* Nothing of the valve acts before the link streams, so connection set-up
 * keeps the stock table; the heavy share set at run time is used. */
static void test_policy_heavy_link(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    m.p.valve_heavy_pct = 60;
    m.s.ss_start_valid = true;
    m.s.ss_to_play_ms = 2500;
    for (unsigned i = 0; i < 10; i++) {
        p_step(&m, 0, false);
    }
    CHECK(!sim_log_has(&m, "I3/60"));
    CHECK_EQ(m.p.valve.heavies, 0);
    coex_link_t l = link_96k();
    m.s.ss_start_valid = false;
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 30; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    sim_clear_log(&m);
    m.s.ss_start_valid = true;
    m.s.ss_to_play_ms = 2500;
    p_step(&m, 2600, true);
    CHECK_LOG(&m, "L4(settle) I3/60 ");
    sim_clear_log(&m);
    m.s.ss_to_play_ms = 1000;
    p_step(&m, 3200, true);
    CHECK_LOG(&m, "I3/12 L0 ");
}

/* Without a lead (a replay of an older trace, a build without the
 * measure) and at 48 kHz the valve does nothing. */
static void test_policy_untouched(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 60; i++) {
        p_step(&m, 0, false);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.level, 0);
    CHECK(!sim_log_has(&m, "I3/18"));

    sim_init(&m, &c);
    l = sim_link();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 60; i++) {
        p_step(&m, 300, true);
    }
    CHECK(!cxp_proven_in_force(&m.p));
    CHECK(!sim_log_has(&m, "I3/18"));
}


/* --- The drop guard (coex_policy_dropg.h) -------------------------------------- */

static const cxd_cfg_t DCFG = CXD_CFG_DEFAULT;

/* One second at the top level, steady, with this many drops; returns the action. */
static cxd_act_t dg_sec(cxd_t *d, uint32_t drops, bool top)
{
    cxd_in_t in = { .on = true, .top = top, .steady = true, .drops = drops };
    return cxd_step(d, &DCFG, &in);
}

static void dg_start(cxd_t *d)
{
    cxd_init(d, &DCFG);
    cxd_in_t in = { .on = true, .restart = true, .top = true, .steady = true };
    cxd_step(d, &DCFG, &in);
    for (unsigned i = 0; i < DCFG.start_s; i++) {
        dg_sec(d, 0, true);
    }
}

/* A clean link: a few scattered drops in five minutes, at most a handful in one second, never acts. */
static void test_dropg_clean(void)
{
    cxd_t d;
    dg_start(&d);
    for (unsigned t = 0; t < 300; t++) {
        uint32_t drops = (t == 40) ? 5 : (t == 41 || t == 120 || t == 121 || t == 250) ? 1 : (t == 200) ? 3 : 0;
        CHECK_EQ(dg_sec(&d, drops, true), CXD_NONE);
    }
    CHECK_EQ(d.falls, 0);
    CHECK_EQ(d.drops_top, 12);
}

/* Drops in every second: one fall after secs seconds, and none more while down. */
static void test_dropg_sustained(void)
{
    cxd_t d;
    dg_start(&d);
    CHECK_EQ(dg_sec(&d, 9, true), CXD_NONE);
    CHECK_EQ(dg_sec(&d, 9, true), CXD_FALL);
    CHECK(d.down);
    for (unsigned t = 0; t < 120; t++) {
        CHECK_EQ(dg_sec(&d, 9, false), CXD_NONE); /* still dropping below: held, never lower */
    }
    CHECK_EQ(d.falls, 1);
    CHECK_EQ(d.drops_low, 120u * 9u);
}

/* Drops in the first seconds of a stream are the start's: no fall. */
static void test_dropg_start(void)
{
    cxd_t d;
    cxd_init(&d, &DCFG);
    cxd_in_t in = { .on = true, .restart = true, .top = true, .steady = true, .drops = 20 };
    CHECK_EQ(cxd_step(&d, &DCFG, &in), CXD_NONE);
    in.restart = false;
    for (unsigned i = 1; i < DCFG.start_s; i++) {
        CHECK_EQ(cxd_step(&d, &DCFG, &in), CXD_NONE);
    }
    CHECK_EQ(d.falls, 0);
    /* not steady (the valve is wide): no fall either */
    in.steady = false;
    for (unsigned i = 0; i < 10; i++) {
        CHECK_EQ(cxd_step(&d, &DCFG, &in), CXD_NONE);
    }
    CHECK_EQ(d.falls, 0);
}

/* Back after the hold and a quiet stretch; a quick fall again doubles the
 * hold up to its bound; a long clean stretch at the top resets it. */
static void test_dropg_return_hold(void)
{
    cxd_t d;
    dg_start(&d);
    dg_sec(&d, 9, true);
    CHECK_EQ(dg_sec(&d, 9, true), CXD_FALL);
    unsigned t = 0;
    while (dg_sec(&d, 0, false) != CXD_RETURN) {
        t++;
    }
    CHECK_EQ(t + 1, DCFG.hold_s);
    uint16_t expect[] = { 60, 120, 240, 240 };
    for (unsigned k = 0; k < 4; k++) {
        dg_sec(&d, 0, true);
        dg_sec(&d, 9, true);
        CHECK_EQ(dg_sec(&d, 9, true), CXD_FALL);
        CHECK_EQ(d.hold, expect[k]);
        /* drops below keep it down past the hold until quiet_s quiet seconds */
        unsigned n = 0;
        for (; n < d.hold + 5u; n++) {
            dg_sec(&d, 2, false);
        }
        unsigned q = 0;
        while (dg_sec(&d, 0, false) != CXD_RETURN) {
            q++;
        }
        CHECK_EQ(q + 1, DCFG.quiet_s);
    }
    CHECK_EQ(d.returns, 5);
    for (unsigned i = 0; i < DCFG.quick_s; i++) {
        dg_sec(&d, 0, true);
    }
    CHECK_EQ(d.hold, DCFG.hold_s);
}

/* Off: never acts; switched off while down, it returns at once. */
static void test_dropg_off(void)
{
    cxd_t d;
    dg_start(&d);
    cxd_in_t in = { .on = false, .top = true, .steady = true, .drops = 20 };
    for (unsigned i = 0; i < 30; i++) {
        CHECK_EQ(cxd_step(&d, &DCFG, &in), CXD_NONE);
    }
    CHECK_EQ(d.falls, 0);
    dg_sec(&d, 9, true);
    CHECK_EQ(dg_sec(&d, 9, true), CXD_FALL);
    CHECK_EQ(cxd_step(&d, &DCFG, &in), CXD_RETURN);
    CHECK(!d.down);
}

/* In the policy: steady at HQ, the sender drops packets: one level down
 * with the rule shown, held, then back to HQ; never below one level. */
static void test_policy_dropg(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 30; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.level, 0);
    sim_clear_log(&m);
    for (unsigned i = 0; i < 2; i++) {
        m.s.bt_send_full += 9;
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.level, 1);
    CHECK_EQ(m.p.last_rule, CXP_RULE_DROP_FALL);
    CHECK_EQ(m.p.dropg.falls, 1);
    /* the status says why, and the top level does not count as failed */
    CHECK_EQ(m.why, COEX_R_DROPS);
    CHECK_EQ(m.p.level_reason, COEX_R_DROPS);
    CHECK(sim_log_has(&m, "L1(drops)"));
    CHECK_EQ(m.p.failed_levels, 0);
    for (unsigned i = 0; i < 20; i++) {
        m.s.bt_send_full += 9;
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.level, 1);
    CHECK(!sim_log_has(&m, "L2"));
    unsigned back = 0;
    for (unsigned i = 1; i <= 120 && !back; i++) {
        p_step(&m, 3000, true);
        if (m.level == 0) {
            back = i;
        }
    }
    CHECK(back != 0);
    CHECK_EQ(m.p.last_rule, CXP_RULE_DROP_RETURN);
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.p.level_reason, COEX_R_NONE);
    CHECK_EQ(m.p.failed_levels, 0);
    cxp_record_t rec = { .level = 0xffu };
    (void)cxp_record_update(&m.p, &rec);
    CHECK_EQ(rec.top_fails, 0);
    /* off: drops change nothing */
    cxp_dropg_set(&m.p, false);
    for (unsigned i = 0; i < 20; i++) {
        m.s.bt_send_full += 9;
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.level, 0);
}

/*
 * While the drop guard holds the lower level, nothing else raises it: the
 * level stays one below the best until the guard returns it, also with a
 * long hold.
 */
static void test_policy_dropg_held(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    m.p.dropg_cfg.hold_s = 200;
    m.p.dropg_cfg.hold_max_s = 400;
    cxd_init(&m.p.dropg, &m.p.dropg_cfg);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 30; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.level, 0);
    for (unsigned i = 0; i < 2; i++) {
        m.s.bt_send_full += 9;
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.level, 1);
    CHECK(m.p.dropg.down);
    sim_clear_log(&m);
    unsigned up_while_down = 0, steps = 0;
    while (m.p.dropg.down && steps < 600) {
        p_step(&m, 3000, true);
        steps++;
        if (m.p.dropg.down && m.level != 1) {
            up_while_down++;
        }
    }
    CHECK_EQ(up_while_down, 0);
    /* No level change while held: only the guard's return. */
    CHECK_LOG(&m, "L0 ");
    CHECK(!m.p.dropg.down);
    CHECK_EQ(m.level, 0);
    CHECK_EQ(m.p.last_rule, CXP_RULE_DROP_RETURN);
}

/* --- The tight state (coex_policy_tight.h) ------------------------------------- */

static const cxk_cfg_t KCFG = CXK_CFG_DEFAULT;

/* One second with this many send-queue refusals; returns whether the share changed. */
static bool tk_sec(cxk_t *k, uint32_t ovf, bool steady)
{
    cxk_in_t in = { .on = true, .steady = steady, .ovf = ovf };
    return cxk_step(k, &KCFG, &in);
}

/* Clean seconds never enter; one refusal enters at once; it leaves after
 * clear_s clean seconds, a gap shorter than that keeps it. */
static void test_tight_enter_leave(void)
{
    cxk_t k;
    cxk_init(&k);
    for (unsigned i = 0; i < 300; i++) {
        CHECK(!tk_sec(&k, 0, true));
    }
    CHECK_EQ(k.entries, 0);
    CHECK(tk_sec(&k, 3, true));
    CHECK(cxk_tight(&k));
    CHECK_EQ(k.entries, 1);
    for (unsigned i = 0; i + 1u < KCFG.clear_s; i++) {
        CHECK(!tk_sec(&k, 0, true));
    }
    CHECK(!tk_sec(&k, 9, true)); /* behind again before the clear time: stays */
    for (unsigned i = 0; i + 1u < KCFG.clear_s; i++) {
        CHECK(!tk_sec(&k, 0, true));
    }
    CHECK(cxk_tight(&k));
    CHECK(tk_sec(&k, 0, true));
    CHECK(!cxk_tight(&k));
    CHECK_EQ(k.st, CXK_OUT);
    CHECK_EQ(k.last_in_s, 2u * KCFG.clear_s);
    CHECK(tk_sec(&k, 1, true));
    CHECK_EQ(k.entries, 2);
    CHECK_EQ(k.ovf, 13u);
}

/* Behind the whole time: at most max_s in a row, then rest_s at the
 * proven share whatever the refusals say, then in again. */
static void test_tight_bounded(void)
{
    cxk_t k;
    cxk_init(&k);
    unsigned in = 0, run = 0, run_max = 0, rest_run = 0, rest_min = 1000, entries_seen = 0;
    bool prev = false;
    for (unsigned i = 0; i < 600; i++) {
        tk_sec(&k, 5, true);
        bool t = cxk_tight(&k);
        if (t) {
            in++;
            run = prev ? run + 1u : 1u;
            run_max = run > run_max ? run : run_max;
            if (!prev && i > 0) {
                rest_min = rest_run < rest_min ? rest_run : rest_min;
                entries_seen++;
            }
            rest_run = 0;
        } else {
            rest_run++;
        }
        prev = t;
    }
    CHECK(run_max <= KCFG.max_s);
    CHECK(run_max >= KCFG.max_s - 1u);
    CHECK(entries_seen > 0);
    CHECK(rest_min >= KCFG.rest_s);
    CHECK(in <= 600u / 2u + KCFG.max_s);
    CHECK(k.bounded >= 9);
    /* short runs with clear gaps add up to the bound too */
    cxk_init(&k);
    unsigned longest = 0;
    run = 0;
    for (unsigned i = 0; i < 400; i++) {
        bool b = (i % 12) < 9;
        tk_sec(&k, b ? 2u : 0u, true);
        run = cxk_tight(&k) ? run + 1u : 0u;
        longest = run > longest ? run : longest;
    }
    CHECK(k.bounded >= 1);
    CHECK(longest <= KCFG.max_s);
}

/* The receive side comes first: the valve not steady leaves at once and
 * blocks entry; a restart ends it; switched off it never enters. */
static void test_tight_yield(void)
{
    cxk_t k;
    cxk_init(&k);
    CHECK(tk_sec(&k, 2, true));
    CHECK(tk_sec(&k, 2, false));
    CHECK(!cxk_tight(&k));
    CHECK_EQ(k.yields, 1);
    for (unsigned i = 0; i < 20; i++) {
        CHECK(!tk_sec(&k, 2, false));
    }
    CHECK(tk_sec(&k, 2, true));
    cxk_in_t r = { .on = true, .restart = true, .steady = false, .ovf = 2 };
    CHECK(cxk_step(&k, &KCFG, &r));
    CHECK(!cxk_tight(&k));
    CHECK_EQ(k.credit, 0);
    cxk_in_t off = { .on = false, .steady = true, .ovf = 50 };
    for (unsigned i = 0; i < 20; i++) {
        CHECK(!cxk_step(&k, &KCFG, &off));
    }
    CHECK_EQ(k.entries, 2);
}

/* In the policy: steady at HQ on the proven table; on by default, a
 * refusal of the send queue takes the share to the tight one within the
 * second, the level stays; clean seconds bring the proven share back; a
 * fall of the lead goes wide at once, the tight state yielding; switched
 * off, refusals change nothing. */
static void test_policy_tight(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    CHECK(m.p.tight_on);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 30; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.level, 0);
    CHECK_EQ(m.p.tight.entries, 0);
    sim_clear_log(&m);
    m.s.bt_txq_lines += 1;
    p_step(&m, 3000, true);
    CHECK_EQ(m.pct, (int)CXP_TIGHT_PCT);
    CHECK_EQ(m.level, 0);
    CHECK_EQ(m.p.last_rule, CXP_RULE_TIGHT_IN);
    CHECK_LOG(&m, "I3/10 ");
    CHECK(cxp_proven_in_force(&m.p)); /* tick-tock keeps running, on the window in force */
    for (unsigned i = 0; i < KCFG.clear_s; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.p.last_rule, CXP_RULE_TIGHT_OUT);
    /* in again, then the lead falls: wide at once */
    m.s.bt_txq_lines += 40;
    p_step(&m, 3000, true);
    CHECK_EQ(m.pct, (int)CXP_TIGHT_PCT);
    sim_clear_log(&m);
    m.s.bt_txq_lines += 40;
    p_step(&m, 400, true);
    CHECK_LOG(&m, "L1(settle) I3/18 ");
    CHECK(!cxk_tight(&m.p.tight));
    CHECK_EQ(m.p.tight.yields, 1);
    CHECK_EQ(m.p.last_rule, CXP_RULE_VALVE_WIDE);
    /* back to steady, then off: refusals change nothing */
    for (unsigned i = 0; i < 60; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.level, 0);
    cxp_tight_set(&m.p, false);
    uint32_t entries = m.p.tight.entries;
    for (unsigned i = 0; i < 5; i++) {
        m.s.bt_txq_lines += 40;
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.p.tight.entries, entries);
}

/* The drop guard and the tight state together (the sender's drops come
 * with the queue's refusals): the guard's fall keeps its level while the
 * tight share is in force; neither undoes the other. */
static void test_policy_tight_dropg(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    for (unsigned i = 0; i < CXP_SETTLE_S + 30; i++) {
        p_step(&m, 3000, true);
    }
    for (unsigned i = 0; i < 3; i++) {
        m.s.bt_send_full += 9;
        m.s.bt_txq_lines += 9;
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.level, 1);
    CHECK_EQ(m.pct, (int)CXP_TIGHT_PCT);
    for (unsigned i = 0; i < KCFG.clear_s; i++) {
        p_step(&m, 3000, true);
    }
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.level, 1);
    CHECK(m.p.dropg.down);
}

typedef struct {
    const char *name;
    void (*fn)(void);
} test_case_t;

static const test_case_t CASES[] = {
    { "first_start", test_first_start },
    { "needs_clock", test_needs_clock },
    { "below_up_mark", test_below_up_mark },
    { "rising", test_rising },
    { "fall_low", test_fall_low },
    { "fall_behind", test_fall_behind },
    { "no_fall_slow", test_no_fall_slow },
    { "hysteresis", test_hysteresis },
    { "restart_and_idle", test_restart_and_idle },
    { "heavy_direct", test_heavy_direct },
    { "heavy_short", test_heavy_short },
    { "heavy_pause_and_skip", test_heavy_pause_and_skip },
    { "policy_valve", test_policy_valve },
    { "policy_heavy", test_policy_heavy },
    { "policy_heavy_link", test_policy_heavy_link },
    { "policy_untouched", test_policy_untouched },
    { "dropg_clean", test_dropg_clean },
    { "dropg_sustained", test_dropg_sustained },
    { "dropg_start", test_dropg_start },
    { "dropg_return_hold", test_dropg_return_hold },
    { "dropg_off", test_dropg_off },
    { "policy_dropg", test_policy_dropg },
    { "policy_dropg_held", test_policy_dropg_held },
    { "tight_enter_leave", test_tight_enter_leave },
    { "tight_bounded", test_tight_bounded },
    { "tight_yield", test_tight_yield },
    { "policy_tight", test_policy_tight },
    { "policy_tight_dropg", test_policy_tight_dropg },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s CASE\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        if (strcmp(argv[1], CASES[i].name) == 0) {
            CASES[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
