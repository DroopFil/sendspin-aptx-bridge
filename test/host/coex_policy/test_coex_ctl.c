/*
 * Host tests of the state machine of the coexistence policy: every
 * transition from every state, settle and the decision it ends in, the
 * check of the decision against the measured burst shape, the hold and
 * its end, the record of the sink, the proven table of a high-rate link,
 * the classification of the player's signals, and synthetic traces of the
 * classes the experiments showed. Actions are executed by the fake radio of sim.h, which also
 * checks after every call that an own table is in force exactly in state
 * window.
 *
 *   test_coex_ctl <case>
 */

#include "sim.h"

/* Link capacity that leaves room to move the window: 240 exchanges per
 * second, HQ needs 78 %; the decision is N = 2 at 18 % with floor 14. */
#define C10_ROOM 2400u

static cxp_record_t rec_window(uint16_t c10, uint8_t period)
{
    cxp_record_t r;
    cxp_record_clear(&r);
    r.c10 = c10;
    r.c_exact = 1;
    r.level = 0;
    r.mode = COEX_WINDOW;
    r.period = period;
    r.rate_hz = 48000;
    return r;
}

/* A stream at HQ with an own table: the record confirms it, settle is
 * short. */
static void start_window(sim_t *m, uint16_t c10, uint8_t period)
{
    cxp_cfg_t c = sim_cfg();
    sim_init(m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(c10, period);
    sim_start(m, &l, &r);
    sim_run_healthy(m, 3);
    CHECK_EQ(m->p.st, CXP_ST_WINDOW);
    sim_clear_log(m);
}

/* --- Settle ------------------------------------------------------------------- */

static void test_settle_no_record(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    sim_start(&m, &l, NULL);
    /* At the start: the level the stock table carries, reason settle. */
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    CHECK_LOG(&m, "L1(settle) ");
    sim_run_healthy(&m, CXP_SETTLE_S - 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, 1);
    /* No record is no evidence against the decision: HQ with an own
     * table, the table first, then the level. */
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.p.settle_plan, CXP_PLAN_DECIDED);
    CHECK_EQ(m.p.last_rule, CXP_RULE_SETTLE);
    CHECK_LOG(&m, "L1(settle) I3/13 L0 ");
}

static void test_settle_record(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(2220, 3);
    sim_start(&m, &l, &r);
    sim_run_healthy(&m, CXP_SETTLE_KNOWN_S - 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_LOG(&m, "L1(settle) I3/13 L0 ");

    /* A record of another decision: the normal settle time, and it does
     * confirm the level (HQ held before). */
    sim_init(&m, &c);
    r = rec_window(2220, 2);
    sim_start(&m, &l, &r);
    sim_run_healthy(&m, CXP_SETTLE_KNOWN_S);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, CXP_SETTLE_S - CXP_SETTLE_KNOWN_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
}

/* The server's catch-up burst: settle waits until the rate is back below
 * 1.3 R for two seconds, at most 15 s. */
static void test_settle_catchup(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(2220, 3);
    sim_start(&m, &l, &r);
    for (int i = 0; i < 6; i++) {
        traffic_t t = sim_healthy(&m);
        t.oct = 600000; /* 4.8 Mbit/s */
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    /* The rate measured during the catch-up is dropped. */
    CHECK_EQ(cxp_rate_bps(&m.p.rate), sim_src_bps());

    /* A catch-up that never ends: at most 15 s. */
    sim_init(&m, &c);
    sim_start(&m, &l, &r);
    for (unsigned i = 0; i < CXP_SETTLE_MAX_S - 1; i++) {
        traffic_t t = sim_healthy(&m);
        t.oct = 600000;
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    traffic_t t = sim_healthy(&m);
    t.oct = 600000;
    sim_step(&m, &t);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
}

/* No own table within 3 s after the station has an address. */
static void test_settle_assoc_wait(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(2220, 3);
    cxp_wifi_up(&m.p, m.now, BI_US, 2);
    cxp_acts_t a;
    cxp_stream_started(&m.p, m.now, &l, &r, sim_src_bps(), &a);
    sim_exec(&m, &a);
    /* Within the wait the stream is suspended (reason busy). */
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    CHECK_EQ(m.why, COEX_R_BUSY);
    sim_run_healthy(&m, CXP_ASSOC_WAIT_S - 1);
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, CXP_SETTLE_KNOWN_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK(m.now - m.p.assoc_ms >= CXP_ASSOC_WAIT_S * 1000u);
}

/* --- Transitions from every state ----------------------------------------------- */

typedef enum {
    EV_STOP = 0,
    EV_LINK_DOWN,
    EV_WIFI_LOST,
    EV_ACL,
    EV_OTHER_TABLE,
    EV_ROLE_SLAVE,
    EV_GUARD,
    EV_SETTING_STOCK,
    EV_PLAN_OWN,
    EV_PLAN_USER,
    EV_PAUSE,
    EV_COUNT,
} ev_t;

static const char *ev_name[EV_COUNT] = {
    "stop", "link-down", "wifi-lost", "acl", "other-table", "role-slave", "guard", "setting-stock",
    "plan-own", "plan-user", "pause",
};

/* Brings a fresh simulation into a state. */
static void bring_to(sim_t *m, cxp_state_t st)
{
    cxp_cfg_t c = sim_cfg();
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(2220, 3);
    cxp_acts_t a;
    sim_init(m, &c);
    switch (st) {
    case CXP_ST_IDLE:
        cxp_wifi_up(&m->p, m->now, BI_US, 2);
        sim_run_healthy(m, 4);
        break;
    case CXP_ST_OFF:
        sim_start(m, &l, &r);
        cxp_set_stock(&m->p, m->now, true, &a);
        sim_exec(m, &a);
        break;
    case CXP_ST_SETTLE:
        sim_start(m, &l, &r);
        break;
    case CXP_ST_STOCK:
        /* SQ at best: the stock table carries it. */
        l.level_best = 1;
        sim_start(m, &l, NULL);
        sim_run_healthy(m, CXP_SETTLE_S);
        break;
    case CXP_ST_WINDOW:
        sim_start(m, &l, &r);
        sim_run_healthy(m, CXP_SETTLE_KNOWN_S);
        break;
    case CXP_ST_HOLD:
        sim_start(m, &l, &r);
        sim_run_healthy(m, CXP_SETTLE_KNOWN_S + 4);
        cxp_behaviour_failed(&m->p, m->now, true, &a);
        sim_exec(m, &a);
        break;
    case CXP_ST_SUSPEND:
        sim_start(m, &l, &r);
        sim_run_healthy(m, CXP_SETTLE_KNOWN_S);
        cxp_wifi_lost(&m->p, m->now, &a);
        sim_exec(m, &a);
        break;
    }
    CHECK_EQ(m->p.st, st);
    sim_check(m);
    sim_clear_log(m);
}

static void apply_event(sim_t *m, ev_t ev)
{
    cxp_acts_t a;
    a.n = 0;
    coex_link_t l = m->p.link;
    switch (ev) {
    case EV_STOP:
        cxp_stream_stopped(&m->p, m->now, &a);
        break;
    case EV_LINK_DOWN:
        cxp_link_down(&m->p, m->now, &a);
        break;
    case EV_WIFI_LOST:
        cxp_wifi_lost(&m->p, m->now, &a);
        break;
    case EV_ACL: {
        traffic_t t = sim_healthy(m);
        t.acl = 2;
        sim_step(m, &t);
        return;
    }
    case EV_OTHER_TABLE:
        for (unsigned i = 0; i <= CXP_OTHER_TABLE_S; i++) {
            traffic_t t = sim_healthy(m);
            t.other = true;
            sim_step(m, &t);
        }
        return;
    case EV_ROLE_SLAVE:
        l.role = COEX_ROLE_SLAVE;
        cxp_plan_changed(&m->p, m->now, &l, &a);
        break;
    case EV_GUARD:
        cxp_guard_failed(&m->p, m->now, false, &a);
        break;
    case EV_SETTING_STOCK:
        cxp_set_stock(&m->p, m->now, true, &a);
        break;
    case EV_PLAN_OWN:
        l.level = m->p.level;
        cxp_plan_changed(&m->p, m->now, &l, &a);
        break;
    case EV_PLAN_USER:
        l.level_best = 1;
        cxp_plan_changed(&m->p, m->now, &l, &a);
        break;
    case EV_PAUSE:
        for (int i = 0; i < 5; i++) {
            traffic_t t = sim_healthy(m);
            t.oct = 0;
            t.win = 0;
            sim_step(m, &t);
        }
        return;
    default:
        break;
    }
    sim_exec(m, &a);
    sim_check(m);
}

/* Expected state after each event, per starting state. */
static const cxp_state_t expect_after[7][EV_COUNT] = {
    /*            stop          link-down     wifi-lost       acl             other-table     role-slave     guard         setting-stock plan-own      plan-user      pause */
    [CXP_ST_OFF] = { CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF,
                     CXP_ST_OFF, CXP_ST_OFF, CXP_ST_OFF },
    [CXP_ST_IDLE] = { CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_IDLE,
                      CXP_ST_OFF, CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_IDLE },
    [CXP_ST_SETTLE] = { CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SETTLE,
                        CXP_ST_OFF, CXP_ST_OFF, CXP_ST_SETTLE, CXP_ST_SETTLE, CXP_ST_SETTLE },
    [CXP_ST_STOCK] = { CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_STOCK,
                       CXP_ST_OFF, CXP_ST_OFF, CXP_ST_STOCK, CXP_ST_STOCK, CXP_ST_STOCK },
    [CXP_ST_WINDOW] = { CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_STOCK,
                        CXP_ST_OFF, CXP_ST_OFF, CXP_ST_WINDOW, CXP_ST_STOCK, CXP_ST_WINDOW },
    [CXP_ST_HOLD] = { CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_HOLD,
                      CXP_ST_OFF, CXP_ST_OFF, CXP_ST_HOLD, CXP_ST_HOLD, CXP_ST_HOLD },
    [CXP_ST_SUSPEND] = { CXP_ST_IDLE, CXP_ST_IDLE, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND,
                         CXP_ST_OFF, CXP_ST_OFF, CXP_ST_SUSPEND, CXP_ST_SUSPEND, CXP_ST_SUSPEND },
};

static void test_transitions(void)
{
    for (int st = CXP_ST_OFF; st <= CXP_ST_SUSPEND; st++) {
        for (int ev = 0; ev < EV_COUNT; ev++) {
            sim_t m;
            bring_to(&m, (cxp_state_t)st);
            bool had_table = m.own;
            unsigned removes = m.removes;
            apply_event(&m, (ev_t)ev);
            cxp_state_t want = expect_after[st][ev];
            if (m.p.st != want) {
                fprintf(stderr, "from %s on %s: state %s, expected %s (actions %s)\n",
                        cxp_state_name((cxp_state_t)st), ev_name[ev], cxp_state_name(m.p.st), cxp_state_name(want),
                        m.log);
                check_failures++;
            }
            /* Leaving window removes the table in the same call. */
            if (had_table && m.p.st != CXP_ST_WINDOW) {
                CHECK_EQ(m.removes, removes + 1);
            }
            /* The plan following the policy's own limit changes nothing. */
            if (ev == EV_PLAN_OWN) {
                CHECK_LOG(&m, "");
            }
        }
    }
}

/* Details of single rows: reasons, recovery from suspend and off. */
static void test_transition_details(void)
{
    sim_t m;
    cxp_acts_t a;

    /* Wi-Fi lost in window: the level first (reason busy), then the table;
     * back after the station has an address and 3 s; the burst shape of the
     * old association is forgotten. */
    bring_to(&m, CXP_ST_WINDOW);
    m.p.g_fps = 1800;
    cxp_wifi_lost(&m.p, m.now, &a);
    sim_exec(&m, &a);
    CHECK_LOG(&m, "L1(busy) R ");
    CHECK_EQ(m.p.g_fps, 0);
    sim_run_healthy(&m, 10);
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    cxp_wifi_up(&m.p, m.now, BI_US, 2);
    sim_run_healthy(&m, CXP_ASSOC_WAIT_S - 1);
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, CXP_SETTLE_KNOWN_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);

    /* A second ACL link: suspended until 5 s after it is gone. */
    bring_to(&m, CXP_ST_WINDOW);
    traffic_t t = sim_healthy(&m);
    t.acl = 2;
    for (int i = 0; i < 10; i++) {
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    sim_run_healthy(&m, CXP_ACL_WAIT_S - 1);
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);

    /* The library's other table: 2 s is tolerated, more is not. */
    bring_to(&m, CXP_ST_WINDOW);
    for (unsigned i = 0; i < CXP_OTHER_TABLE_S; i++) {
        t = sim_healthy(&m);
        t.other = true;
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    sim_step(&m, &t);
    CHECK_EQ(m.p.st, CXP_ST_SUSPEND);
    sim_run_healthy(&m, 1);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);

    /* Role slave: stock, SQ, reason role, for as long as it lasts. */
    bring_to(&m, CXP_ST_WINDOW);
    coex_link_t l = m.p.link;
    l.role = COEX_ROLE_SLAVE;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    CHECK_LOG(&m, "L1(role) R ");
    sim_run_healthy(&m, 240);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.p.level, 1);
    /* Master again: decided anew. */
    l.role = COEX_ROLE_MASTER;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);

    /* Guard failure for the stream: off with reason guard, back at the
     * next stream. For the boot: off for every later stream too. */
    bring_to(&m, CXP_ST_WINDOW);
    cxp_guard_failed(&m.p, m.now, false, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    CHECK_EQ(m.why, COEX_R_GUARD);
    char buf[32];
    cxp_status_text(&m.p, buf, sizeof(buf));
    CHECK(strcmp(buf, "off(guard)") == 0);
    cxp_stream_stopped(&m.p, m.now, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_IDLE);
    l = sim_link();
    cxp_stream_started(&m.p, m.now, &l, NULL, sim_src_bps(), &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    cxp_guard_failed(&m.p, m.now, true, &a);
    sim_exec(&m, &a);
    cxp_stream_stopped(&m.p, m.now, &a);
    sim_exec(&m, &a);
    cxp_stream_started(&m.p, m.now, &l, NULL, sim_src_bps(), &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    sim_run_healthy(&m, 300);
    CHECK_EQ(m.installs, 1); /* none after the guards */
    CHECK_EQ(m.p.st, CXP_ST_OFF);

    /* Setting stock, then auto: decided again. */
    bring_to(&m, CXP_ST_WINDOW);
    cxp_set_stock(&m.p, m.now, true, &a);
    sim_exec(&m, &a);
    CHECK_LOG(&m, "R L1(off) ");
    cxp_set_stock(&m.p, m.now, false, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
    sim_run_healthy(&m, CXP_SETTLE_KNOWN_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);

    /* Plan changed by the user: SQ at best is stock. */
    bring_to(&m, CXP_ST_WINDOW);
    l = m.p.link;
    l.level_best = 1;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    CHECK_LOG(&m, "L1 R ");

    /* Pause within the linger: the state is kept, nothing changes, timers
     * stand still; the first burst after the resume is not judged. */
    bring_to(&m, CXP_ST_HOLD);
    uint32_t hold = m.p.hold_left_s;
    for (int i = 0; i < 100; i++) {
        t = sim_healthy(&m);
        t.oct = 1000;
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.st, CXP_ST_HOLD);
    CHECK_EQ(m.p.hold_left_s, hold);
    CHECK_LOG(&m, "");
    t = sim_healthy(&m);
    sim_step(&m, &t);
    CHECK(m.p.cls.grace_burst);

    /* Behaviour failures: hold; the third in a boot disables the table. */
    bring_to(&m, CXP_ST_WINDOW);
    for (int i = 0; i < 3; i++) {
        sim_run_healthy(&m, 70);
        CHECK_EQ(m.p.st, CXP_ST_WINDOW);
        cxp_behaviour_failed(&m.p, m.now, true, &a);
        sim_exec(&m, &a);
    }
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    CHECK(m.p.guard_boot);

    /* Self-check: a failed table check disables the table for the boot; a
     * failed Wi-Fi check only the lead (the window has no lead then). */
    bring_to(&m, CXP_ST_WINDOW);
    cxp_disable(&m.p, m.now, CXP_DIS_LEAD | CXP_DIS_DTIM, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.dtim, 0);
    cxp_stream_stopped(&m.p, m.now, &a);
    sim_exec(&m, &a);
    cxp_wifi_up(&m.p, m.now, BI_US, 2);
    CHECK_EQ(m.p.dtim, 0);
    sim_run_healthy(&m, 5);
    cxp_record_t r = rec_window(2220, 3);
    l = sim_link();
    cxp_stream_started(&m.p, m.now, &l, &r, sim_src_bps(), &a);
    sim_exec(&m, &a);
    sim_run_healthy(&m, CXP_SETTLE_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.lead, 0);
    cxp_disable(&m.p, m.now, CXP_DIS_TABLE, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    CHECK_EQ(m.why, COEX_R_GUARD);
}

/* A Bluetooth failure of the behaviour check counts within the stream:
 * the first holds, the second ends the own table for the stream, and none
 * counts toward disabling it for the boot, which a wrong period does. */
static void test_behaviour_bt(void)
{
    sim_t m;
    cxp_acts_t a;
    start_window(&m, 2220, 3);
    for (int stream = 0; stream < 3; stream++) {
        cxp_behaviour_failed(&m.p, m.now, false, &a);
        sim_exec(&m, &a);
        CHECK_EQ(m.p.st, CXP_ST_HOLD);
        CHECK(!m.p.guard_boot);
        CHECK(!m.p.guard_stream);
        sim_run_healthy(&m, CXP_HOLD_S + 15);
        CHECK_EQ(m.p.st, CXP_ST_WINDOW);
        cxp_behaviour_failed(&m.p, m.now, false, &a);
        sim_exec(&m, &a);
        CHECK_EQ(m.p.st, CXP_ST_OFF);
        CHECK(m.p.guard_stream);
        CHECK(!m.p.guard_boot);
        CHECK_EQ(m.p.behav_fails, 0);
        /* The next stream starts with the own table again. */
        cxp_stream_stopped(&m.p, m.now, &a);
        sim_exec(&m, &a);
        coex_link_t l = sim_link();
        cxp_record_t r = rec_window(2220, 3);
        sim_start(&m, &l, &r);
        sim_run_healthy(&m, 3);
        CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    }
    /* A wrong period counts for the boot. */
    for (int i = 0; i < (int)CXP_BEHAV_FAILS_MAX; i++) {
        CHECK(!m.p.guard_boot);
        cxp_behaviour_failed(&m.p, m.now, true, &a);
        sim_exec(&m, &a);
        sim_run_healthy(&m, CXP_HOLD_S + 15);
    }
    CHECK(m.p.guard_boot);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
}

/* A build without the table part: decisions, only stock, reason guard. */
static void test_no_table_build(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    c.table_enabled = false;
    sim_init(&m, &c);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    coex_link_t l = sim_link();
    sim_start(&m, &l, NULL);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    CHECK_LOG(&m, "L1(guard) ");
    sim_run_healthy(&m, 600);
    CHECK_EQ(m.installs, 0);
    /* aptX HD-like stream without levels: no limit at all. */
    sim_init(&m, &c);
    coex_link_t a;
    memset(&a, 0, sizeof(a));
    a.role = COEX_ROLE_MASTER;
    a.packet_us[0] = 9195;
    a.slots = 6;
    a.rate_hz = 48000;
    sim_start(&m, &a, NULL);
    sim_run_healthy(&m, 30);
    CHECK_EQ(m.installs, 0);
    CHECK_EQ(m.level, 0);
}

/* Streams the stock table carries are never touched. */
static void test_stock_streams(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t a;
    memset(&a, 0, sizeof(a));
    a.role = COEX_ROLE_MASTER;
    a.packet_us[0] = 9195; /* aptX HD */
    a.slots = 6;
    a.rate_hz = 48000;
    sim_start(&m, &a, NULL);
    sim_run_healthy(&m, 600);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.installs, 0);
    /* LDAC with SQ at best. */
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, 600);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.installs, 0);
    CHECK_EQ(m.level, 1);
    CHECK_EQ(m.why, COEX_R_NONE);
}

/* --- Classification of the player's signals ------------------------------------- */

/* One second; false when it was classified Wi-Fi failing. */
static bool step_not_failing(sim_t *m, const traffic_t *t)
{
    sim_step(m, t);
    return m->p.last_class.wifi != CXP_WIFI_FAILING;
}

static bool healthy_not_failing(sim_t *m, unsigned secs)
{
    bool ok = true;
    for (unsigned i = 0; i < secs; i++) {
        traffic_t t = sim_healthy(m);
        ok &= step_not_failing(m, &t);
    }
    return ok;
}

/* A track change restarts the player's stream inside the running audio
 * stream: the pipe is flushed and runs empty for a moment, the new
 * stream's catch-up brings TCP repairs, the time-sync burst after the
 * restart has unanswered messages. None of it is Wi-Fi failing, and the
 * table stays as it is. Once in two seconds of
 * the same window with the stream gone for one of them, once within one
 * second (only the player's count of streams shows it). Underruns
 * without a restart still fail. */
static void test_stream_restart(void)
{
    sim_t m;
    start_window(&m, C10_ROOM, 2);
    sim_run_healthy(&m, 20);
    uint8_t n = m.p.n, pct = m.p.pct;
    for (int pass = 0; pass < 2; pass++) {
        sim_clear_log(&m);
        traffic_t t = sim_healthy(&m);
        t.under = 1; /* the old stream's end: the pipe drains */
        if (pass == 0) {
            t.stream = false;
            t.oct = 0;
            sim_step(&m, &t);
            t = sim_healthy(&m);
            t.under = 1;
        }
        t.starts = 1;
        t.oct = 600000; /* the new stream's catch-up */
        t.rep = 10;
        t.min_fill = 20;
        sim_step(&m, &t);
        t = sim_healthy(&m);
        t.under = 1; /* refilled late once more */
        t.rep = 21;
        sim_step(&m, &t);
        t = sim_healthy(&m);
        t.unans = 3;
        t.burst = true; /* the burst after the restart */
        sim_step(&m, &t);
        for (int i = 0; i < 10; i++) {
            CHECK(m.p.last_class.wifi != CXP_WIFI_FAILING);
            sim_run_healthy(&m, 1);
        }
        CHECK_EQ(m.p.st, CXP_ST_WINDOW);
        CHECK_EQ(m.p.n, n);
        CHECK_EQ(m.p.pct, pct);
        CHECK_LOG(&m, "");
    }
    /* The catch-up is not the stream's rate. */
    CHECK(cxp_rate_bps(&m.p.rate) < 2400000u);
    /* Underruns in two seconds of five without a restart: failing. */
    traffic_t t = sim_healthy(&m);
    t.under = 1;
    sim_step(&m, &t);
    sim_step(&m, &t);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_FAILING);
}

/* Restarts of the player's stream that keep coming, with the pipe running
 * short in every second: a link that keeps losing the stream. Track
 * changes in quick succession (as many as the span allows) still get the
 * grace; the restart after them is judged, and the underruns are Wi-Fi
 * failing within the classification window, whatever the restart
 * spacing. */
static void test_stream_restart_repeated(void)
{
    static const unsigned every[] = { 1, 3, 5, 6 };
    for (unsigned v = 0; v < sizeof(every) / sizeof(every[0]); v++) {
        sim_t m;
        start_window(&m, C10_ROOM, 2);
        sim_run_healthy(&m, 20);
        unsigned left = 0;
        for (unsigned i = 0; i < 120 && left == 0; i++) {
            traffic_t t = sim_healthy(&m);
            t.under = 1;
            t.min_fill = 10;
            t.starts = i % every[v] == 0;
            sim_step(&m, &t);
            if (m.p.last_class.wifi == CXP_WIFI_FAILING) {
                left = i + 1;
            }
        }
        CHECK(left != 0);
        CHECK(left <= every[v] * CXP_RESTART_GRACED_MAX + CXP_RESTART_GRACE_S + CXP_CLASS_S);
    }
    /* As many track changes as the span allows, each with its flush and
     * refill, a few seconds apart: no failure. The stream's own start
     * counts in the span it opens; past it. */
    sim_t m;
    start_window(&m, C10_ROOM, 2);
    sim_run_healthy(&m, CXP_RESTART_SPAN_S);
    bool ok = true;
    for (unsigned k = 0; k < CXP_RESTART_GRACED_MAX; k++) {
        traffic_t t = sim_healthy(&m);
        t.under = 1;
        t.starts = 1;
        t.rep = 10;
        t.min_fill = 20;
        ok &= step_not_failing(&m, &t);
        t = sim_healthy(&m);
        t.under = 1;
        ok &= step_not_failing(&m, &t);
        ok &= healthy_not_failing(&m, 4);
    }
    ok &= healthy_not_failing(&m, 10);
    CHECK(ok);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    /* After the span the count starts again. */
    sim_run_healthy(&m, CXP_RESTART_SPAN_S);
    traffic_t t = sim_healthy(&m);
    t.under = 1;
    t.starts = 1;
    ok &= step_not_failing(&m, &t);
    t = sim_healthy(&m);
    t.under = 1;
    ok &= step_not_failing(&m, &t);
    ok &= healthy_not_failing(&m, 10);
    CHECK(ok);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
}

/* Wi-Fi failing: sync lost in two consecutive seconds, or reported by the
 * library. Bursts with many late replies, even in a row, are stress, not
 * failing: the player's own signals say whether the audio suffers. The
 * decision in force stays either way. */
static void test_failing_signals(void)
{
    sim_t m;
    start_window(&m, 2220, 3);
    traffic_t t = sim_healthy(&m);
    t.synced = false;
    bool ok = step_not_failing(&m, &t);
    ok &= healthy_not_failing(&m, 1);
    ok &= step_not_failing(&m, &t);
    ok &= healthy_not_failing(&m, 1);
    CHECK(ok);
    sim_step(&m, &t);
    sim_step(&m, &t);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_FAILING);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);

    start_window(&m, 2220, 3);
    sim_run_healthy(&m, 10); /* past the grace burst of the installation */
    t = sim_healthy(&m);
    t.burst = true;
    t.unans = 6;
    ok = true;
    for (int i = 0; i < 4; i++) {
        ok &= step_not_failing(&m, &t);
    }
    CHECK(ok);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_STRESSED);
    t = sim_healthy(&m);
    t.lost = 1;
    sim_step(&m, &t);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_FAILING);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK_LOG(&m, "");
}

/* --- Long streams ------------------------------------------------------------------ */

/* One second of a dense, bursty Wi-Fi stream: saturated windows in about
 * a fifth of the seconds, a stressed spell of 20 s every ten minutes,
 * late time-sync replies now and then, a second with refused packets
 * about every 90 s (a Wi-Fi burst taking more than its phase), and a
 * track change every four minutes (the source pauses for two seconds and
 * catches up). Deterministic. */
static traffic_t long_second(sim_t *m, uint32_t *rnd, unsigned i)
{
    traffic_t t = sim_healthy(m);
    *rnd = *rnd * 1103515245u + 12345u;
    uint32_t r = (*rnd >> 8) % 100u;
    if (r < 20u) {
        t.sat = t.win * (50u + r * 2u) / 100u;
    }
    if (i % 600u >= 300u && i % 600u < 320u) {
        t.sat = t.win;
        t.unans = (i % 3u) == 0;
    }
    if (r == 50u || r == 51u) {
        t.unans = 1;
    }
    if (i % 90u == 45u) {
        uint32_t k = t.pkts / 12u;
        t.refused += k;
        t.pkts -= k;
    }
    unsigned tr = i % 240u;
    if (tr == 120u) {
        t.starts = 1;
    }
    if (tr == 120u || tr == 121u) {
        t.pkts = t.pkts * 3u / 10u;
        t.refused = 0;
        t.oct /= 4u;
    } else if (tr == 122u || tr == 123u) {
        t.oct *= 2u;
    }
    return t;
}

/* A link that carries the top level, a 40-minute stream: after the start
 * no level change at all, and few table changes. */
static void test_long_capable(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    m.true_c10 = 2220;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 1);
    CHECK_EQ(m.p.level, 0);
    unsigned levels0 = m.levels, tables0 = m.installs + m.removes;
    uint32_t rnd = 1;
    for (unsigned i = 0; i < 2400u; i++) {
        traffic_t t = long_second(&m, &rnd, i);
        sim_step(&m, &t);
    }
    unsigned lv = m.levels - levels0, tb = m.installs + m.removes - tables0;
    if (lv != 0 || tb > 8u) {
        fprintf(stderr, "long capable: %u level changes, %u table changes\n", lv, tb);
    }
    CHECK_EQ(lv, 0u);
    CHECK(tb <= 8u);
    CHECK_EQ(m.p.level, 0);
}

/* --- Diagnostics: coex hold ------------------------------------------------------ */

static void test_diag_hold(void)
{
    sim_t m;
    start_window(&m, 2220, 3);
    cxp_acts_t a;
    cxp_diag_hold(&m.p, m.now, 2, 12, 60, CXP_HOLD_LEVEL_KEEP, &a);
    sim_exec(&m, &a);
    CHECK_LOG(&m, "I2/12 ");
    /* Stressed: nothing changes. */
    sim_run_healthy(&m, 5);
    traffic_t t = sim_healthy(&m);
    t.win = 5;
    t.sat = 4;
    for (int i = 0; i < 10; i++) {
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.last_rule, CXP_RULE_NONE);
    CHECK_LOG(&m, "I2/12 ");
    /* Runs out: decided again through settle. */
    sim_run_healthy(&m, 60);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK(!m.p.diag_hold);
    CHECK(sim_log_has(&m, "I3/13"));
    /* Out of range: refused. */
    cxp_diag_hold(&m.p, m.now, 5, 12, 60, CXP_HOLD_LEVEL_KEEP, &a);
    CHECK_EQ(a.n, 0);
    /* Ended by hand. */
    cxp_diag_hold(&m.p, m.now, 4, 10, 60, CXP_HOLD_LEVEL_KEEP, &a);
    sim_exec(&m, &a);
    cxp_diag_hold(&m.p, m.now, 0, 0, 0, CXP_HOLD_LEVEL_KEEP, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_SETTLE);
}

/*
 * The decision of settle is put in force as decided, also without a
 * record, and kept for the stream: stress and failing seconds change
 * nothing; a behaviour failure holds and then ends in the same decision;
 * the events still remove the table.
 */
static void test_decision_kept(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    sim_start(&m, &l, NULL);
    CHECK_LOG(&m, "L1(settle) ");
    sim_run_healthy(&m, CXP_SETTLE_S);
    /* Without a record, still the decided level: HQ on the own table. */
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.n, 3);
    CHECK(strncmp(m.log, "L1(settle) I3/", 14) == 0);
    uint8_t pct = m.pct;
    sim_clear_log(&m);

    /* Stressed: the window does not move. */
    sim_run_healthy(&m, CXP_DWELL_S + 5);
    for (int i = 0; i < 40; i++) {
        traffic_t t = sim_healthy(&m);
        t.sat = t.win;
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_STRESSED);
    CHECK_EQ(m.pct, pct);
    /* Failing: nothing changes either. */
    for (int i = 0; i < 3; i++) {
        traffic_t t = sim_healthy(&m);
        t.under = 1;
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_FAILING);
    CHECK_EQ(m.p.last_rule, CXP_RULE_NONE);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.log_len, 0u);

    /* A guard's behaviour failure: hold, then the same decision again. */
    cxp_acts_t a;
    cxp_behaviour_failed(&m.p, m.now, true, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_HOLD);
    CHECK_LOG(&m, "L1(hold) R ");
    sim_clear_log(&m);
    sim_run_healthy(&m, CXP_HOLD_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK(strncmp(m.log, "I3/", 3) == 0);

    /* Stream stop removes the table. */
    cxp_stream_stopped(&m.p, m.now, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_IDLE);
    CHECK(!m.own);

    /* A link that settles on the stock table at a lower level stays there,
     * however long it is quiet. */
    sim_init(&m, &c);
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 600);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.p.level, 1);
    CHECK_EQ(m.installs, 0u);
}

/* --- Capacity, record ------------------------------------------------------------- */

static void test_record(void)
{
    sim_t m;
    start_window(&m, 2220, 3);
    sim_run_healthy(&m, CXP_RECORD_HELD_S + 10);
    /* Updated from the record the stream started with (as the core does):
     * the level is new, the capacity is the record's, not measured. */
    cxp_record_t r = m.p.rec;
    r.level = 0xff;
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.level, 0);
    CHECK_EQ(r.mode, COEX_WINDOW);
    CHECK_EQ(r.period, 3);
    CHECK_EQ(r.rate_hz, 48000);
    CHECK_EQ(r.c10, 2220);
    CHECK_EQ(r.c_exact, 1);
    CHECK(!cxp_record_update(&m.p, &r));

    /* A short stream records nothing of its level. */
    start_window(&m, 2220, 3);
    sim_run_healthy(&m, 60);
    cxp_record_clear(&r);
    cxp_record_update(&m.p, &r);
    CHECK_EQ(r.level, 0xff);

    /* The capacity a prior stream measured on a saturated link. */
    sim_t n;
    cxp_cfg_t c = sim_cfg();
    sim_init(&n, &c);
    coex_link_t l = sim_link();
    l.level_best = 1; /* SQ on the stock table */
    sim_start(&n, &l, NULL);
    sim_run_healthy(&n, CXP_SETTLE_S);
    traffic_t t = sim_healthy(&n);
    t.pkts = 130;
    t.refused = 3;
    /* Not within CXP_CAP_HOLD_S of the change at the end of settle. */
    for (unsigned i = 0; i < CXP_CAP_HOLD_S; i++) {
        sim_step(&n, &t);
    }
    CHECK_EQ(n.p.cap.kind, CXP_CAP_PRIOR);
    for (int i = 0; i < 8; i++) {
        sim_step(&n, &t);
    }
    CHECK_EQ(n.p.cap.kind, CXP_CAP_EXACT);
    CHECK_EQ(n.p.cap.c10, 2166);
    cxp_record_clear(&r);
    CHECK(cxp_record_update(&n.p, &r));
    CHECK_EQ(r.c10, 2166);
    CHECK_EQ(r.c_exact, 1);
}

/* The record's level and the top level's failures: a stream that
 * held a worse level after a short bad spell at the top does not lower a
 * record of the top level unless the top level failed in it; the failure
 * count rises by one per stream in which the check of the burst shape left
 * the top level, and falls by one per stream that held it. */
static void test_record_top_fails(void)
{
    sim_t m;
    /* Held the top level: count down from two, level stays HQ. */
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r0 = rec_window(2220, 3);
    r0.top_fails = 2;
    sim_start(&m, &l, &r0);
    sim_run_healthy(&m, CXP_SETTLE_S + CXP_RECORD_HELD_S + 20);
    CHECK_EQ(m.p.level, 0);
    cxp_record_t r = m.p.rec;
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.top_fails, 1);
    CHECK_EQ(r.level, 0);
    /* The same stream updated twice gives the same count. */
    CHECK(!cxp_record_update(&m.p, &r));
    CHECK_EQ(r.top_fails, 1);

    /* The top level left for Wi-Fi (here set by hand; shape_check shows
     * the check that does it), then SQ held: one failure more, and the
     * record's level becomes SQ. */
    start_window(&m, 2220, 3);
    m.p.rec.top_fails = 1;
    m.p.failed_levels = 1u;
    m.p.best_held = 1;
    m.p.active_s = CXP_RECORD_HELD_S + 1u;
    r = m.p.rec;
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.top_fails, 2);
    CHECK_EQ(r.level, 1);
    /* Capped. */
    m.p.rec.top_fails = CXP_TOP_FAILS_MAX;
    r = m.p.rec;
    cxp_record_update(&m.p, &r);
    CHECK_EQ(r.top_fails, CXP_TOP_FAILS_MAX);

    /* A stream that held only SQ, the top level not failed in it (here
     * set by hand: the level the stream was given, not left by a rule):
     * the record's HQ stays. */
    start_window(&m, 2220, 3);
    m.p.failed_levels = 0;
    m.p.best_held = 1;
    m.p.active_s = CXP_RECORD_HELD_S + 1u;
    r = m.p.rec;
    cxp_record_update(&m.p, &r);
    CHECK_EQ(r.level, 0);
    CHECK_EQ(r.top_fails, 0);
}

/* A stream at SQ on the stock table, whose rate the table carries with a
 * little room, then seconds in which Wi-Fi bursts take more than their
 * phase: the link refuses packets in every one of them. Those seconds
 * measure the disturbance, not the link: the stream carried more at the
 * same share a moment before. The capacity must not become an exact value
 * below that, and the level the user raises afterwards must be decided
 * with the capacity the link has shown. */
static void test_cap_disturbed(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 1);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.p.level, 1);
    /* Clean, with a refused packet now and then. */
    for (int i = 0; i < 30; i++) {
        traffic_t t = sim_healthy(&m);
        if (i % 5 == 0) {
            t.refused = 1;
            t.pkts -= 1;
        }
        sim_step(&m, &t);
    }
    /* Disturbed: a tenth of the packets refused, every second. */
    for (int i = 0; i < 15; i++) {
        traffic_t t = sim_healthy(&m);
        t.pkts = 113;
        t.refused = 12;
        sim_step(&m, &t);
    }
    sim_run_healthy(&m, 10);
    /* 125 per second at a Bluetooth share of 60 % held: at least 208. */
    CHECK(m.p.cap.c10 >= 2083);
    CHECK(m.p.cap.kind != CXP_CAP_EXACT);
    /* The user raises the setting to HQ: the decision with that capacity
     * is HQ with an own table. */
    sim_clear_log(&m);
    l.level_best = 0;
    cxp_acts_t a;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.p.level_reason, COEX_R_NONE);
    /* The second in which the table and the level changed counts for
     * nothing, whatever it shows. */
    traffic_t t = sim_healthy(&m);
    t.refused = 30;
    sim_step(&m, &t);
    CHECK_EQ(m.p.cap.run_s, 0);
}

/* The same disturbance for longer than what the stream carried is kept
 * (CXP_CAP_CARRIED_S): within the stream its seconds may then become an
 * exact value, as a link that weakened for good would, but the sink's
 * record never stores an exact value below what the stream carried, which
 * would limit every later stream. The stream stays on the stock table,
 * whose clean seconds afterwards disprove the value. */
static void test_cap_disturbed_long(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 30);
    CHECK(m.p.cap.lb_c10 >= 2083);
    for (unsigned i = 0; i < CXP_CAP_CARRIED_S + 10u; i++) {
        traffic_t t = sim_healthy(&m);
        uint32_t all = t.pkts + t.refused;
        t.pkts = all * 90u / 100u;
        t.refused = all - t.pkts;
        sim_step(&m, &t);
    }
    sim_run_healthy(&m, 30);
    CHECK(m.p.cap.c10 >= 2083);
    CHECK(m.p.cap.kind != CXP_CAP_EXACT);
    cxp_record_t r;
    cxp_record_clear(&r);
    cxp_record_update(&m.p, &r);
    CHECK(!r.c_exact || r.c10 >= m.p.cap.lb_c10);
    /* The next stream starts from no less than the prior. */
    cxp_cap_t c2;
    cxp_cap_init(&c2, 6, r.c10, r.c_exact);
    CHECK(c2.c10 >= 2213);
}

/* An exact value of the stream below what the stream carried is never
 * written to the record as exact: the bound is stored instead. */
static void test_record_below_carried(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 30);
    m.p.cap.c10 = 1890;
    m.p.cap.kind = CXP_CAP_EXACT;
    m.p.cap.n_meas = 1;
    m.p.cap.lb_c10 = 2083;
    cxp_record_t r;
    cxp_record_clear(&r);
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.c_exact, 0);
    CHECK_EQ(r.c10, 2083);
}

/* The record of the sink takes a capacity only from a measurement, and a
 * stored value the stream disproves is not kept. */
static void test_record_cap(void)
{
    /* The stream of cap_disturbed: stock at SQ, seconds of Wi-Fi bursts.
     * Nothing it saw measured the link: no exact value is stored. */
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 30);
    for (int i = 0; i < 15; i++) {
        traffic_t t = sim_healthy(&m);
        t.pkts = 113;
        t.refused = 12;
        sim_step(&m, &t);
    }
    sim_run_healthy(&m, 10);
    cxp_record_t r;
    cxp_record_clear(&r);
    cxp_record_update(&m.p, &r);
    CHECK(!r.c_exact || r.c10 >= 2083);

    /* A record whose exact value is below what this stream carried: the
     * record no longer says it, it keeps the bound instead. */
    cxp_record_clear(&r);
    r.c10 = 1890;
    r.c_exact = 1;
    m.p.rec = r;
    m.p.have_rec = true;
    cxp_cap_init(&m.p.cap, 6, r.c10, true);
    CHECK_EQ(m.p.cap.kind, CXP_CAP_EXACT);
    for (int i = 0; i < 5; i++) {
        cxp_cap_second(&m.p.cap, 125, 0, 6000, 125000);
    }
    CHECK(m.p.cap.kind != CXP_CAP_EXACT);
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.c_exact, 0);
    CHECK_EQ(r.c10, 2083);
    /* The next stream starts from the prior again (the bound is below it). */
    cxp_cap_t c2;
    cxp_cap_init(&c2, 6, r.c10, r.c_exact);
    CHECK_EQ(c2.c10, 2213);

    /* A record's exact value without a measurement in this stream is not
     * written again; a later measurement replaces it, up or down. */
    cxp_record_clear(&r);
    r.c10 = 2000;
    r.c_exact = 1;
    m.p.rec = r;
    cxp_cap_init(&m.p.cap, 6, r.c10, true);
    CHECK(!cxp_record_update(&m.p, &r));
    for (int i = 0; i < 7; i++) {
        cxp_cap_second(&m.p.cap, 190, 5, 8700, 187500);
    }
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.c_exact, 1);
    CHECK_EQ(r.c10, 2183);
}

/* A level the stock table has carried in this stream is not given an own
 * table later because an estimate moved: the stock table carries it. */
static void test_stock_carries(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 20);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.p.level, 1);
    /* A capacity measured meanwhile by which SQ no longer fits the stock
     * table's share with its reserve (58 % + 3 > 60 %). */
    m.p.cap.c10 = 2150;
    m.p.cap.kind = CXP_CAP_EXACT;
    sim_clear_log(&m);
    /* The user asks for HQ: it does not fit; SQ stays on the stock table
     * with the reason of HQ, no own table. */
    l.level_best = 0;
    cxp_acts_t a;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    CHECK_EQ(m.p.level, 1);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.installs, 0u);
    CHECK(m.p.level_reason == COEX_R_LINK || m.p.level_reason == COEX_R_WIFI);
    /* The decision itself says so. */
    cxp_env_t e;
    cxp_env(&m.p, &e);
    coex_decision_t d;
    cxp_decide(&e, &m.p.link, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(cxp_stock_level(&e, &m.p.link, 0), 1);

    /* Not for a level the stock table has not carried: Q0 carried, SQ
     * decided by the arithmetic. */
    cxp_env_t e2 = e;
    e2.stock_pps_m = 1000000000u / l.packet_us[2];
    cxp_decide(&e2, &m.p.link, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.level_limit, 1);
}

/* The level setting raised and lowered again: the stream that started on
 * the stock table at SQ returns to it, even when an estimate moved in
 * between and before SQ has run long on the stock table (no own table
 * from a momentary estimate for a stream that needed none). */
static void test_setting_back(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    l.level_best = 1;
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 1);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.p.level, 1);
    m.p.cap.c10 = 2150;
    m.p.cap.kind = CXP_CAP_EXACT;
    sim_clear_log(&m);
    cxp_acts_t a;
    l.level_best = 0;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    sim_run_healthy(&m, 3);
    l.level_best = 1;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    CHECK_EQ(m.p.st, CXP_ST_STOCK);
    CHECK_EQ(m.p.level, 1);
    CHECK_EQ(m.p.level_reason, COEX_R_NONE);
    CHECK(!m.own);
    CHECK_EQ(m.installs, 0u);
}

/* `coex hold N PCT LEVEL` (test builds): the table and the level forced
 * together, so that a forced run can show a level the decision refuses;
 * the stream that had one never writes the sink's record. */
static void test_diag_hold_level(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    /* A record by which HQ does not fit: SQ with reason link. */
    cxp_record_t r;
    cxp_record_clear(&r);
    r.c10 = 1890;
    r.c_exact = 1;
    r.top_fails = 1; /* the exact value counts after a failure */
    sim_start(&m, &l, &r);
    sim_run_healthy(&m, CXP_SETTLE_S + 1);
    CHECK(m.p.level >= 1);
    CHECK(m.p.level_reason == COEX_R_LINK || m.p.level_reason == COEX_R_WIFI);
    sim_clear_log(&m);
    /* Going up: the table first, the level after it. */
    cxp_acts_t a;
    cxp_diag_hold(&m.p, m.now, 3, 12, 60, 0, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    CHECK_LOG(&m, "I3/12 L0 ");
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.p.level_reason, COEX_R_NONE);
    sim_run_healthy(&m, 20);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.p.n, 3);
    /* Going down: the level first. */
    sim_clear_log(&m);
    cxp_diag_hold(&m.p, m.now, 1, 30, 60, 2, &a);
    sim_exec(&m, &a);
    CHECK_LOG(&m, "L2(hold) I1/30 ");
    /* Not above what the user's setting and the link allow. */
    m.p.link.level_best = 1;
    cxp_diag_hold(&m.p, m.now, 3, 12, 60, 0, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.level, 1);
    m.p.link.level_best = 0;
    /* Without a level the level in force stays. */
    cxp_diag_hold(&m.p, m.now, 2, 14, 60, CXP_HOLD_LEVEL_KEEP, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.level, 1);
    /* A long stream with a hold writes no record, whatever it held. */
    sim_run_healthy(&m, 60);
    sim_run_healthy(&m, CXP_RECORD_HELD_S + 10);
    cxp_record_t out = m.p.rec;
    CHECK(!cxp_record_update(&m.p, &out));
    CHECK_EQ(out.c10, 1890);
    CHECK_EQ(out.level, 0xff);
}

/* A plan change from outside during a hold (the user's setting, the link
 * ceiling) ends the hold: the decision replaces the held table and level,
 * and the state is no longer shown as held. The stream still writes no
 * record. */
static void test_diag_hold_plan(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 1);
    cxp_acts_t a;
    cxp_diag_hold(&m.p, m.now, 1, 30, 120, 2, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    CHECK(m.p.diag_hold);
    CHECK_EQ(m.p.level_reason, COEX_R_HOLD);
    sim_run_healthy(&m, 5);
    sim_clear_log(&m);
    l.level_best = 1;
    cxp_plan_changed(&m.p, m.now, &l, &a);
    sim_exec(&m, &a);
    sim_check(&m);
    CHECK(!m.p.diag_hold);
    CHECK(m.p.level_reason != COEX_R_HOLD);
    CHECK(m.p.level >= 1);
    sim_run_healthy(&m, 10);
    CHECK(!m.p.diag_hold);
    CHECK(m.p.level_reason != COEX_R_HOLD);
    cxp_record_t out;
    cxp_record_clear(&out);
    CHECK(!cxp_record_update(&m.p, &out));
}

/* The burst shape of the association replaces the defaults. */
static void test_burst_estimate(void)
{
    sim_t m;
    start_window(&m, 2220, 3);
    for (int i = 0; i < 30; i++) {
        traffic_t t = sim_healthy(&m);
        m.s.burst_n += 3;
        m.s.burst_first_us += 3 * 2500;
        m.s.burst_frames += 3 * 51;
        m.s.burst_us += 3 * 28000; /* 50 gaps in 28 ms: 1786 frames per s */
        sim_step(&m, &t);
    }
    CHECK_EQ(m.p.g_fps, 1785);
    CHECK_EQ(m.p.t_first_us, 2500);
    cxp_env_t e;
    cxp_env(&m.p, &e);
    CHECK_EQ(e.g_fps, 1785);
}

/* One second of healthy traffic with the window shapes of the table in
 * force: on the library's table ten short windows refilled at the
 * stream's pace (few frames, a late first frame), on an own table one
 * window per period draining its backlog fast. */
static void step_shaped(sim_t *m, uint32_t stock_first_us, uint32_t stock_g, uint32_t own_first_us, uint32_t own_g)
{
    traffic_t t = sim_healthy(m);
    uint32_t win = t.win;
    uint32_t frames = m->own ? 50u : 6u;
    uint32_t first = m->own ? own_first_us : stock_first_us;
    uint32_t g = m->own ? own_g : stock_g;
    m->s.burst_n += win;
    m->s.burst_first_us += win * first;
    m->s.burst_frames += win * frames;
    m->s.burst_us += win * (uint32_t)((uint64_t)(frames - 1u) * 1000000u / g);
    if (++m->burst_phase >= 9) {
        m->burst_phase = 0;
        t.burst = true;
    }
    sim_step(m, &t);
}

/* A fresh start with the top level allowed and no record. The windows of
 * the library's table during settle measure a slow, late burst; taken for
 * the own table's windows they put the period of three beacon intervals
 * just over gap_max and the top level was refused. The burst shape is
 * measured on own-table windows only: the decision at the end of settle
 * uses the defaults and takes the top level, and the shape the own
 * windows show replaces them afterwards. */
static void test_burst_own_only(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_wifi_up(&m.p, m.now, BI_US, 2);
    for (int i = 0; i < 5; i++) {
        step_shaped(&m, 6950, 1527, 4500, 1900);
    }
    cxp_acts_t a;
    cxp_stream_started(&m.p, m.now, &l, NULL, sim_src_bps(), &a);
    sim_exec(&m, &a);
    for (int i = 0; i < (int)CXP_SETTLE_S + 2; i++) {
        step_shaped(&m, 6950, 1527, 4500, 1900);
    }
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.n, 3);
    CHECK_EQ(m.p.g_fps, 0); /* the defaults: nothing measured on an own table yet */
    for (int i = 0; i < 30; i++) {
        step_shaped(&m, 6950, 1527, 4500, 1900);
    }
    CHECK(m.p.g_fps >= 1890 && m.p.g_fps <= 1910);
    CHECK_EQ(m.p.t_first_us, 4500);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
}

/* The same fresh start, but the own table's windows show a burst shape
 * under which the period in force no longer carries the top level. Once
 * the shape is measured, the decision is checked against it once and
 * taken again from the level in force, here a lower level; it is never
 * re-taken and never goes back up. The sink's record counts the top
 * level's failure and keeps the level held. */
static void test_shape_check(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_wifi_up(&m.p, m.now, BI_US, 2);
    for (int i = 0; i < 5; i++) {
        step_shaped(&m, 6950, 1527, 6950, 1527);
    }
    cxp_acts_t a;
    cxp_stream_started(&m.p, m.now, &l, NULL, sim_src_bps(), &a);
    sim_exec(&m, &a);
    for (int i = 0; i < (int)CXP_SETTLE_S + 2; i++) {
        step_shaped(&m, 6950, 1527, 6950, 1527);
    }
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.n, 3);
    unsigned t0 = m.t_s, dropped = 0;
    uint32_t level_changes = 0;
    uint8_t last = m.p.level;
    for (int i = 0; i < 600; i++) {
        step_shaped(&m, 6950, 1527, 6950, 1527);
        if (m.p.level != last) {
            last = m.p.level;
            level_changes++;
            if (dropped == 0) {
                dropped = m.t_s - t0;
            }
        }
    }
    CHECK(m.p.t_first_us >= 6900 && m.p.t_first_us <= 7000);
    CHECK(dropped != 0);
    CHECK(dropped <= 30);
    CHECK_EQ(level_changes, 1);
    CHECK(m.p.level > 0);
    CHECK(m.p.shape_checked);
    CHECK_EQ(m.p.level_reason, COEX_R_WIFI);
    CHECK(m.p.failed_levels & 1u);
    /* What is in force passes with the measured shape. */
    if (m.p.table_on) {
        cxp_env_t e;
        CHECK(cxp_env_used(&m.p, &e));
        cxp_level_eval_t ev;
        cxp_eval_level(&e, m.p.link.packet_us[m.p.level], &ev);
        CHECK_EQ(ev.cand[m.p.n - 1u].fail, CXP_CAND_OK);
    }
    cxp_record_t r;
    cxp_record_clear(&r);
    CHECK(cxp_record_update(&m.p, &r));
    CHECK_EQ(r.top_fails, 1);
    CHECK_EQ(r.level, m.p.level);
}

/* --- Proven table of a high-rate link ------------------------------------------ */

static coex_link_t link_96k(void)
{
    coex_link_t l = sim_link();
    l.rate_hz = 96000;
    return l;
}

/* Settle on a 96 kHz link without a record: the proven table at HQ with the
 * prior capacity, the table first, then the level, with the short lead. */
static void test_proven_settle(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    CHECK_EQ(m.p.cap.c10, 2213);
    sim_run_healthy(&m, CXP_SETTLE_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.last_rule, CXP_RULE_SETTLE);
    CHECK_LOG(&m, "L1(settle) I3/12 L0 ");
    CHECK_EQ(m.n, 3);
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.lead, CXP_LEAD_SHORT_US);
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.p.dec.floor_pct, 12);
    CHECK_EQ(m.p.dec.max_pct, 12);
    CHECK(cxp_proven_in_force(&m.p));
    /* The window stays: healthy minutes, then Wi-Fi stressed at the
     * window's limit with harm to the audio. An own table in force is the
     * proven one. */
    sim_clear_log(&m);
    sim_run_healthy(&m, 300);
    CHECK_LOG(&m, "");
    traffic_t t = sim_healthy(&m);
    t.win = 4;
    t.sat = 3;
    t.min_fill = 90;
    for (int i = 0; i < 120; i++) {
        sim_step(&m, &t);
        if (m.own) {
            CHECK_EQ(m.n, 3);
            CHECK_EQ(m.pct, 12);
        }
    }
    CHECK(!sim_log_has(&m, "I3/13"));
    CHECK(!sim_log_has(&m, "I3/11"));

    /* The same link at 48 kHz: the decision of before (3/13 at HQ). */
    sim_init(&m, &c);
    l = sim_link();
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S);
    CHECK_LOG(&m, "L1(settle) I3/13 L0 ");
    CHECK(!cxp_proven_in_force(&m.p)); /* 48 kHz: not the proven table, no tick-tock */
}

/* A recorded capacity by which HQ does not fit beside the proven window:
 * SQ on the same table. */
static void test_proven_low_cap(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    cxp_record_t r;
    cxp_record_clear(&r);
    r.c10 = 2000;
    r.c_exact = 1;
    r.top_fails = 1;
    r.rate_hz = 96000;
    sim_start(&m, &l, &r);
    CHECK_EQ(m.p.cap.c10, 2000);
    sim_run_healthy(&m, CXP_SETTLE_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.n, 3);
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.p.level, 1);
    CHECK_EQ(m.p.level_reason, COEX_R_LINK);
}

/* No own table allowed (setting stock): the stock table, as before. */
static void test_proven_not_allowed(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    cxp_acts_t a;
    cxp_set_stock(&m.p, m.now, true, &a);
    sim_exec(&m, &a);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S + 5);
    CHECK_EQ(m.installs, 0u);
    CHECK(!m.own);
    CHECK_EQ(m.p.level, 1);
    CHECK(!cxp_proven_in_force(&m.p));
}

/* The measured burst shape moves the inputs, the check of the period in
 * force finds the proven table admitted and neither reinstalls nor leaves
 * it. */
static void test_proven_shape(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    cxp_wifi_up(&m.p, m.now, BI_US, 2);
    for (int i = 0; i < 5; i++) {
        step_shaped(&m, 6950, 1527, 6950, 1527);
    }
    cxp_acts_t a;
    cxp_stream_started(&m.p, m.now, &l, NULL, sim_src_bps(), &a);
    sim_exec(&m, &a);
    for (int i = 0; i < (int)CXP_SETTLE_S + 2; i++) {
        step_shaped(&m, 6950, 1527, 6950, 1527);
    }
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.n, 3);
    CHECK_EQ(m.pct, 12);
    CHECK_EQ(m.p.level, 0);
    sim_clear_log(&m);
    for (int i = 0; i < 600; i++) {
        step_shaped(&m, 6950, 1527, 6950, 1527);
    }
    CHECK(m.p.t_first_us >= 6900 && m.p.t_first_us <= 7000);
    CHECK(m.p.shape_checked);
    CHECK_LOG(&m, "");
    CHECK_EQ(m.p.level, 0);
    CHECK_EQ(m.n, 3);
    CHECK_EQ(m.pct, 12);
    CHECK(cxp_proven_in_force(&m.p));
}

/* Two Bluetooth failures of the behaviour check: the first holds and the
 * proven table returns, the second ends the own table for the stream. */
static void test_proven_behaviour_bt(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = link_96k();
    sim_start(&m, &l, NULL);
    sim_run_healthy(&m, CXP_SETTLE_S);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    cxp_acts_t a;
    cxp_behaviour_failed(&m.p, m.now, false, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_HOLD);
    CHECK(!m.own);
    sim_run_healthy(&m, CXP_HOLD_S + 15);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.n, 3);
    CHECK_EQ(m.pct, 12);
    cxp_behaviour_failed(&m.p, m.now, false, &a);
    sim_exec(&m, &a);
    CHECK_EQ(m.p.st, CXP_ST_OFF);
    CHECK(m.p.guard_stream);
    CHECK(!m.own);
    sim_clear_log(&m);
    sim_run_healthy(&m, 120);
    CHECK(!m.own);
    CHECK_EQ(m.installs, 2u);
}

/* A long association: the sums behind g and t_first stay bounded (no
 * wrap of the burst time), and follow a change of the burst shape. */
static void test_burst_long(void)
{
    sim_t m;
    start_window(&m, 2220, 3);
    for (int i = 0; i < 16 * 3600; i++) {
        traffic_t t = sim_healthy(&m);
        m.s.burst_n += 3;
        m.s.burst_first_us += 3 * 2500;
        m.s.burst_frames += 3 * 54;
        m.s.burst_us += 3 * 33000; /* 53 gaps in 33 ms: 1606 frames per s */
        sim_step(&m, &t);
        if (i > 60 && (m.p.g_fps < 1600 || m.p.g_fps > 1610)) {
            break;
        }
    }
    CHECK(m.p.g_fps >= 1600 && m.p.g_fps <= 1610);
    CHECK_EQ(m.p.t_first_us, 2500);
    CHECK(m.p.burst_n < 2u * CXP_BURST_SUM_MAX);
    /* A denser source from now on: the estimate follows within minutes. */
    for (int i = 0; i < 1200; i++) {
        traffic_t t = sim_healthy(&m);
        m.s.burst_n += 3;
        m.s.burst_first_us += 3 * 2000;
        m.s.burst_frames += 3 * 51;
        m.s.burst_us += 3 * 25000; /* 50 gaps in 25 ms: 2000 frames per s */
        sim_step(&m, &t);
    }
    CHECK(m.p.g_fps >= 1990 && m.p.g_fps <= 2000);
    CHECK(m.p.t_first_us >= 2000 && m.p.t_first_us <= 2010);
}

/* A burst shape under which the period in force no longer passes its
 * checks (here the window in time above gap_max): the shape check leaves
 * it once, for a lower level, and never keeps a share beyond its limits. */
static void test_shape_check_gap(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r;
    cxp_record_clear(&r);
    r.c10 = 2220;
    r.c_exact = 1;
    r.level = 0;
    r.mode = COEX_WINDOW;
    r.period = 3;
    r.rate_hz = 48000;
    sim_start(&m, &l, &r);
    sim_run_healthy(&m, 3);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.n, 3);
    sim_clear_log(&m);
    /* The association's bursts: 1.2 frames per ms. */
    for (int i = 0; i < 40; i++) {
        traffic_t t = sim_healthy(&m);
        m.s.burst_n += 3;
        m.s.burst_first_us += 3 * 3000;
        m.s.burst_frames += 3 * 49;
        m.s.burst_us += 3 * 40000;
        sim_step(&m, &t);
        if (m.p.table_on) {
            CHECK((uint64_t)m.p.n * 102400u * m.p.pct <= (uint64_t)CXP_GAP_MAX_US * 100u);
        }
    }
    CHECK(m.p.g_fps < 1300);
    CHECK(m.p.shape_checked);
    CHECK(m.p.level > 0);
    CHECK_EQ(m.p.level_reason, COEX_R_WIFI);
    /* SQ fits the stock table: the level first, then the table off. */
    CHECK_LOG(&m, "L1(wifi) R ");
}

/* Every change carries its rule, with the inputs in the trace: the end of
 * settle is the rule settle. */
static void test_rule_labels(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    m.trace_inputs = true;
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(2220, 3);
    sim_start(&m, &l, &r);
    bool seen = false;
    for (int i = 0; i < (int)CXP_SETTLE_S && !seen; i++) {
        sim_run_healthy(&m, 1);
        if (m.p.last_rule == CXP_RULE_SETTLE) {
            seen = true;
            CHECK(m.p.last_rule_applied);
            char in[256];
            cxp_fmt_inputs(&m.p, NULL, in, sizeof(in));
            CHECK(strstr(in, " in=w:") != NULL && strstr(in, ",c:") != NULL);
        }
    }
    CHECK(seen);
    CHECK(strcmp(cxp_rule_name(CXP_RULE_SETTLE), "settle") == 0);
    CHECK(strcmp(cxp_rule_name(CXP_RULE_HOLD_END), "hold-end") == 0);
    CHECK(strcmp(cxp_rule_name(CXP_RULE_NEXT_PERIOD), "next-period") == 0);
    CHECK(strcmp(cxp_rule_name(CXP_RULE_LEVEL_DOWN), "level-down") == 0);
    CHECK(strcmp(cxp_rule_name(CXP_RULE_STOCK_BAD), "stock-bad") == 0);
}

/* --- Synthetic traces of the classes the experiments showed ------------------------ */

/* Healthy with moderate saturation: nothing to do for minutes. */
static void test_trace_healthy(void)
{
    sim_t m;
    start_window(&m, 2220, 3);
    for (int i = 0; i < 600; i++) {
        traffic_t t = sim_healthy(&m);
        t.win = 4;
        t.sat = (i % 5 == 0) ? 1 : 0; /* about 5 %, up to 20 % */
        t.rep = (i % 30 == 0) ? 1 : 0;
        t.burst = (i % 9 == 0);
        sim_step(&m, &t);
    }
    CHECK_LOG(&m, "");
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
}

/* Start and resume bursts: the first burst after a start, a resume, an installation or a
 * change of period is not judged. */
static void test_trace_start_resume(void)
{
    sim_t m;
    cxp_cfg_t c = sim_cfg();
    sim_init(&m, &c);
    coex_link_t l = sim_link();
    cxp_record_t r = rec_window(2220, 3);
    sim_start(&m, &l, &r);
    traffic_t plain = sim_healthy(&m);
    traffic_t late = plain;
    late.burst = true;
    late.unans = 8;
    /* The start's burst (during settle) is not judged; the installation's
     * neither. */
    sim_step(&m, &late);
    sim_step(&m, &plain);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    for (int i = 0; i < 4; i++) {
        sim_step(&m, &plain);
    }
    sim_step(&m, &late);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_OK);
    sim_clear_log(&m);
    /* Pause, then resume: the first burst is again not judged. */
    for (int i = 0; i < 20; i++) {
        traffic_t p = plain;
        p.oct = 0;
        p.win = 0;
        sim_step(&m, &p);
    }
    CHECK_LOG(&m, "");
    sim_step(&m, &late);
    CHECK(m.p.last_class.wifi != CXP_WIFI_STRESSED && m.p.last_class.wifi != CXP_WIFI_FAILING);
    for (int i = 0; i < 8; i++) {
        sim_step(&m, &plain);
    }
    /* The next is judged: stressed; a second one in a row as well, and
     * the level stays (late replies are not the audio's harm). */
    sim_step(&m, &late);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_STRESSED);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    for (int i = 0; i < 8; i++) {
        sim_step(&m, &plain);
    }
    sim_step(&m, &late);
    CHECK_EQ(m.p.last_class.wifi, CXP_WIFI_STRESSED);
    CHECK_EQ(m.p.st, CXP_ST_WINDOW);
    CHECK_EQ(m.p.level, 0);
}

typedef struct {
    const char *name;
    void (*fn)(void);
} tcase_t;

static const tcase_t cases[] = {
    { "settle_no_record", test_settle_no_record },
    { "settle_record", test_settle_record },
    { "settle_catchup", test_settle_catchup },
    { "settle_assoc_wait", test_settle_assoc_wait },
    { "transitions", test_transitions },
    { "transition_details", test_transition_details },
    { "behaviour_bt", test_behaviour_bt },
    { "no_table_build", test_no_table_build },
    { "stock_streams", test_stock_streams },
    { "failing_signals", test_failing_signals },
    { "stream_restart", test_stream_restart },
    { "stream_restart_repeated", test_stream_restart_repeated },
    { "long_capable", test_long_capable },
    { "diag_hold", test_diag_hold },
    { "decision_kept", test_decision_kept },
    { "record", test_record },
    { "record_top_fails", test_record_top_fails },
    { "cap_disturbed", test_cap_disturbed },
    { "cap_disturbed_long", test_cap_disturbed_long },
    { "record_below_carried", test_record_below_carried },
    { "record_cap", test_record_cap },
    { "stock_carries", test_stock_carries },
    { "setting_back", test_setting_back },
    { "diag_hold_level", test_diag_hold_level },
    { "diag_hold_plan", test_diag_hold_plan },
    { "burst_estimate", test_burst_estimate },
    { "burst_own_only", test_burst_own_only },
    { "shape_check", test_shape_check },
    { "proven_settle", test_proven_settle },
    { "proven_low_cap", test_proven_low_cap },
    { "proven_not_allowed", test_proven_not_allowed },
    { "proven_shape", test_proven_shape },
    { "proven_behaviour_bt", test_proven_behaviour_bt },
    { "burst_long", test_burst_long },
    { "shape_check_gap", test_shape_check_gap },
    { "rule_labels", test_rule_labels },
    { "trace_healthy", test_trace_healthy },
    { "trace_start_resume", test_trace_start_resume },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <case>\n", argv[0]);
        return 2;
    }
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (strcmp(argv[1], cases[i].name) == 0) {
            cases[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
