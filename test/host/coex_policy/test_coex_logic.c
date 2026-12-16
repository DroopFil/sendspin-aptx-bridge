/*
 * Host tests of the pure parts of components/coex_policy: budget and
 * decision tables, table image, self-check evaluation, link capacity and
 * source rate estimates, receive tap counting, TCP parsing and tracking,
 * classification of one-second samples, trace line format.
 *
 *   test_coex_logic <case>
 */

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "coex_policy_logic.h"
#include "coex_policy_text.h"

/* Packet intervals of the LDAC plans the tests use: HQ two frames per
 * packet (187.5 per second), SQ three (125), then the lower levels. */
#define PKT_HQ 5333u
#define PKT_SQ 8000u

static cxp_env_t env_default(void)
{
    cxp_env_t e;
    memset(&e, 0, sizeof(e));
    e.bi_us = 102400;
    e.dtim = 2;
    e.c10 = 2220;
    e.r_bps = cxp_rate_announced(COEX_SRC_LOSSLESS, 24, 48000, 2);
    e.g_fps = CXP_G_DEFAULT_FPS;
    e.t_first_us = CXP_T_FIRST_DEFAULT_US;
    e.lead_own_us = CXP_LEAD_SHORT_US;
    e.lead_lib_us = CXP_LEAD_LIB_US;
    e.mss = 1440;
    e.wnd = 98304;
    e.gap_max_us = CXP_GAP_MAX_US;
    e.stock_wifi_pct = 40;
    e.stock_bt_pct = 60;
    e.table_allowed = true;
    return e;
}

static coex_link_t link_ldac(void)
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

/* --- Budget and decision -------------------------------------------------- */

/* A worked example of the budget arithmetic, with the default parameters
 * (capacity 222 per second, beacon interval 102.4 ms). */
static void test_decide_worked_example(void)
{
    cxp_env_t e = env_default();
    cxp_level_eval_t ev;

    /* aptX HD: 49 % of the air: stock. */
    cxp_eval_level(&e, 9195, &ev);
    CHECK_EQ(ev.need_bt_bp / 100, 48);
    CHECK_EQ(ev.fit, CXP_FIT_STOCK);

    /* LDAC SQ, three frames per packet: 56 %: stock. */
    cxp_eval_level(&e, PKT_SQ, &ev);
    CHECK_EQ(ev.need_bt_bp, 5630);
    CHECK_EQ(ev.fit, CXP_FIT_STOCK);

    /* LDAC HQ, two frames per packet: 84.5 %: own table at N = 3. N = 1
     * fails the budget; N = 4 does not fit the receive window (85 % of
     * 96 KB holds 58 frames, less than the backlog bound of 60, so the
     * window is the first check that fails). N = 2 passes the budget as
     * the candidate check defines it (W_need against 1 - need_bt) and loses on
     * slack. With g at its default the floor at N = 3 is 13 %, above
     * max_pct (12 %): the reserve is given up and the decision is tight. */
    cxp_eval_level(&e, PKT_HQ, &ev);
    CHECK_EQ(ev.need_bt_bp, 8446);
    CHECK_EQ(ev.fit, CXP_FIT_WINDOW);
    CHECK_EQ(ev.chosen + 1, 3);
    CHECK_EQ(ev.cand[0].fail, CXP_CAND_BUDGET);
    CHECK_EQ(ev.cand[1].fail, CXP_CAND_OK);
    CHECK_EQ(ev.cand[2].fail, CXP_CAND_OK);
    CHECK_EQ(ev.cand[3].fail, CXP_CAND_WND);
    CHECK_EQ(ev.cand[2].floor_pct, 13);
    CHECK_EQ(ev.cand[2].start_pct, 13);
    CHECK(ev.cand[2].tight);
    CHECK(ev.cand[2].slack_bp > ev.cand[1].slack_bp);

    /* The same with g = 1.7 frames per ms: N = 3 at 12 %, tight. */
    cxp_env_t e17 = e;
    e17.g_fps = 1700;
    cxp_eval_level(&e17, PKT_HQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_WINDOW);
    CHECK_EQ(ev.chosen + 1, 3);
    CHECK_EQ(ev.cand[2].start_pct, 12);
    CHECK(ev.cand[2].tight);

    /* With a receive window large enough, N = 4 fails on the access
     * point's backlog bound instead. */
    cxp_env_t ebig = e;
    ebig.wnd = 196608;
    cxp_eval_level(&ebig, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[3].fail, CXP_CAND_BACKLOG);
    CHECK_EQ(ev.chosen + 1, 3);

    /* LDAC HQ beside a source of twice the bit rate: no candidate (budget
     * at N = 1, the receive window from N = 2); the decision walks to SQ,
     * which the stock table carries. */
    cxp_env_t e2 = e;
    e2.r_bps *= 2;
    cxp_eval_level(&e2, PKT_HQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);
    CHECK_EQ(ev.reason, COEX_R_WIFI);
    CHECK_EQ(ev.cand[0].fail, CXP_CAND_BUDGET);
    CHECK_EQ(ev.cand[1].fail, CXP_CAND_WND);
    coex_link_t l = link_ldac();
    coex_decision_t d;
    cxp_decide(&e2, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(d.reason, COEX_R_WIFI);
    CHECK(d.fits);

    /* LDAC HQ, three frames per packet on a sink with 3 Mbit/s packets:
     * 125 packets per second, 56 %: stock, either source. */
    cxp_eval_level(&e, 8000, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_STOCK);
    cxp_eval_level(&e2, 8000, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_STOCK);

    /* The full decision for HQ: own table N = 3, lead shortened. */
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.period, 3);
    CHECK_EQ(d.wifi_pct, 13);
    CHECK_EQ(d.floor_pct, 13);
    CHECK_EQ(d.max_pct, 13);
    CHECK_EQ(d.level_limit, 0);
    CHECK_EQ(d.reason, COEX_R_NONE);
    CHECK_EQ(d.lead_us, CXP_LEAD_SHORT_US);
    CHECK(d.tight);
}

/* Each reason code of a candidate, and of a level. */
static void test_decide_reasons(void)
{
    cxp_env_t e = env_default();
    cxp_level_eval_t ev;

    /* wnd: the default receive window of 32 KB holds less than one period
     * of two beacon intervals. */
    cxp_env_t w = e;
    w.wnd = 32768;
    cxp_eval_level(&w, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[1].fail, CXP_CAND_WND);
    CHECK_EQ(ev.cand[2].fail, CXP_CAND_WND);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);
    CHECK_EQ(ev.reason, COEX_R_WIFI);

    /* backlog: a large window, a dense source. */
    cxp_env_t b = e;
    b.wnd = 1u << 20;
    b.r_bps = 3000000;
    cxp_eval_level(&b, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[2].fail, CXP_CAND_BACKLOG); /* 80 frames */

    /* gap: the sink plays through only short pauses. */
    cxp_env_t g = e;
    g.gap_max_us = 30000;
    cxp_eval_level(&g, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[2].fail, CXP_CAND_GAP); /* 13 % of 307 ms = 40 ms */
    CHECK_EQ(ev.cand[1].fail, CXP_CAND_OK);  /* 14 % of 205 ms = 28.7 ms */
    CHECK_EQ(ev.fit, CXP_FIT_WINDOW);
    CHECK_EQ(ev.chosen + 1, 2);
    /* max_pct is lowered until the window fits gap_max. */
    cxp_eval_level(&g, 7000, &ev);
    CHECK(ev.cand[1].max_pct * 2048u <= 30000u * 10u / 1u);

    /* budget, and a link that cannot carry the level at all: LINK. */
    cxp_env_t c = e;
    c.c10 = 1800; /* 104 % */
    cxp_eval_level(&c, PKT_HQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);
    CHECK_EQ(ev.reason, COEX_R_LINK);
    for (unsigned i = 0; i < CXP_N_MAX; i++) {
        CHECK(ev.cand[i].fail != CXP_CAND_OK);
    }
    /* need_bt 96 %: the budget fails at every N though the link would
     * leave room for an empty window at N = 4: LINK only when not even the
     * fixed part fits. */
    c.c10 = 1950;
    cxp_eval_level(&c, PKT_HQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);
    CHECK_EQ(ev.reason, COEX_R_WIFI);
    c.c10 = 1900;
    cxp_eval_level(&c, PKT_HQ, &ev);
    CHECK_EQ(ev.reason, COEX_R_LINK);

    /* Names. */
    CHECK(strcmp(cxp_cand_fail_name(CXP_CAND_BACKLOG), "backlog") == 0);
    CHECK(strcmp(cxp_reason_name(COEX_R_WIFI), "wifi") == 0);
}

/* Rounding at the percent boundaries: floor_pct is the ceiling of the
 * window's share, max_pct the floor of what Bluetooth leaves. */
static void test_decide_rounding(void)
{
    cxp_env_t e = env_default();
    cxp_level_eval_t ev;
    /* No stream: W_need = t_first + lead. At N = 1 a window of exactly
     * 20.00 % (20480 us) gives floor 20; one microsecond more gives 21. */
    e.r_bps = 0;
    e.t_first_us = 20480 - e.lead_own_us;
    e.stock_bt_pct = 0; /* no stock answer, so the candidates decide */
    cxp_eval_level(&e, 20000, &ev);
    CHECK_EQ(ev.cand[0].floor_pct, 20);
    e.t_first_us++;
    cxp_eval_level(&e, 20000, &ev);
    CHECK_EQ(ev.cand[0].floor_pct, 21);

    /* need_bt exactly 75.00 %: bt_min 78 %, max_pct 22; 75.01 %: 21. */
    e = env_default();
    e.stock_bt_pct = 0;
    e.c10 = 2000; /* 200 per second */
    /* (N = 1, where gap_max does not bound the window) */
    cxp_eval_level(&e, 6667, &ev); /* 149.99 per second: 74.99 % */
    CHECK_EQ(ev.need_bt_bp, 7499);
    CHECK_EQ(ev.cand[0].max_pct, 22);
    cxp_eval_level(&e, 6666, &ev); /* 150.02 per second: 75.00 % */
    CHECK_EQ(ev.need_bt_bp, 7500);
    CHECK_EQ(ev.cand[0].max_pct, 22);
    cxp_eval_level(&e, 6665, &ev);
    CHECK_EQ(ev.need_bt_bp, 7501);
    CHECK_EQ(ev.cand[0].max_pct, 21);
    /* At N = 2 the window in time bounds it: 45 ms of 204.8 ms. */
    CHECK_EQ(ev.cand[1].max_pct, 21);

    /* start_pct: max when it holds the floor plus r_w; max and tight below
     * that; floor and tight when max is below the floor. */
    e = env_default();
    e.stock_bt_pct = 0;
    e.c10 = 2400;
    cxp_eval_level(&e, PKT_HQ, &ev); /* need 78.1 %, max 18 */
    CHECK_EQ(ev.cand[1].max_pct, 18);
    CHECK_EQ(ev.cand[1].floor_pct, 14);
    CHECK_EQ(ev.cand[1].start_pct, 18); /* 18 >= 14 x 1.1 */
    CHECK(!ev.cand[1].tight);
    CHECK_EQ(ev.cand[2].floor_pct, 13);
    CHECK_EQ(ev.cand[2].max_pct, 14); /* lowered by gap_max: 45 / 307.2 */
    CHECK_EQ(ev.cand[2].start_pct, 14);
    CHECK(ev.cand[2].tight); /* 14 < 13 x 1.1 */
    CHECK_EQ(ev.cand[2].slack_bp, 1400 - 1430);
}

/* No association, unknown or slave role, unknown capacity. */
static void test_decide_unknown(void)
{
    cxp_env_t e = env_default();
    coex_link_t l = link_ldac();
    coex_decision_t d;

    cxp_env_t na = e;
    na.bi_us = 0;
    cxp_decide(&na, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 0);
    CHECK_EQ(d.reason, COEX_R_NONE);

    l.role = COEX_ROLE_SLAVE;
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, CXP_ROLE_LEVEL);
    CHECK_EQ(d.reason, COEX_R_ROLE);
    l.role = COEX_ROLE_UNKNOWN;
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.level_limit, CXP_ROLE_LEVEL);
    CHECK_EQ(d.reason, COEX_R_ROLE);
    /* The user's setting already below: no reason of the policy. */
    l.level_best = 2;
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.level_limit, 2);
    CHECK_EQ(d.reason, COEX_R_NONE);

    /* A codec without levels on a slave link: stock, no limit. */
    coex_link_t a;
    memset(&a, 0, sizeof(a));
    a.role = COEX_ROLE_SLAVE;
    a.packet_us[0] = 9195;
    cxp_decide(&e, &a, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 0);
    CHECK_EQ(d.reason, COEX_R_NONE);

    /* Capacity or packet interval unknown: nothing fits. */
    cxp_level_eval_t ev;
    cxp_env_t z = e;
    z.c10 = 0;
    cxp_eval_level(&z, PKT_HQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);
    CHECK_EQ(ev.reason, COEX_R_LINK);
    cxp_eval_level(&e, 0, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);

    /* DTIM unknown counts as 1. */
    cxp_env_t dt = e;
    dt.dtim = 0;
    cxp_eval_level(&dt, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[2].cover_gcd, 1);
}

/* Beacon intervals other than 100 TU. */
static void test_decide_bi(void)
{
    cxp_env_t e = env_default();
    cxp_level_eval_t ev;
    /* 200 TU: one beacon interval holds what N = 2 holds at 100 TU. */
    e.bi_us = 204800;
    cxp_eval_level(&e, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[0].frames_m, 35164);
    CHECK_EQ(ev.cand[0].floor_pct, 14);
    CHECK_EQ(ev.cand[2].fail, CXP_CAND_WND);
    /* Stock check at 200 TU: one beacon interval's frames in 40 % of it. */
    cxp_eval_level(&e, PKT_SQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_STOCK);
    /* 50 TU: the fixed part costs twice the share; N = 3 is a candidate
     * window of 154 ms. */
    e.bi_us = 51200;
    cxp_eval_level(&e, PKT_HQ, &ev);
    CHECK_EQ(ev.cand[0].fail, CXP_CAND_BUDGET);
    CHECK_EQ(ev.cand[0].frames_m, 8791);
    CHECK(ev.cand[3].floor_pct >= ev.cand[2].floor_pct - 1);
}

/* DTIM periods 1 to 4 against N 1 to 4: cover = gcd(N, D) / N, and the
 * tie-break by cover. */
static void test_decide_cover(void)
{
    static const uint8_t expect[4][4] = {
        /* N:  1  2  3  4 */
        { 1, 1, 1, 1 }, /* D = 1 */
        { 1, 2, 1, 2 }, /* D = 2 */
        { 1, 1, 3, 1 }, /* D = 3 */
        { 1, 2, 1, 4 }, /* D = 4 */
    };
    cxp_env_t e = env_default();
    cxp_level_eval_t ev;
    for (unsigned d = 1; d <= 4; d++) {
        e.dtim = (uint8_t)d;
        cxp_eval_level(&e, PKT_HQ, &ev);
        for (unsigned n = 1; n <= 4; n++) {
            CHECK_EQ(ev.cand[n - 1].cover_gcd, expect[d - 1][n - 1]);
            /* Every N up to 4 has cover >= 1/4. */
            CHECK(ev.cand[n - 1].fail != CXP_CAND_COVER);
        }
    }
    /* Equal slack: the larger cover wins, then the smaller N. */
    cxp_cand_t a = { .n = 2, .slack_bp = 100, .cover_gcd = 2 };
    cxp_cand_t b = { .n = 3, .slack_bp = 100, .cover_gcd = 1 };
    CHECK(cxp_cand_better(&a, &b));
    CHECK(!cxp_cand_better(&b, &a));
    cxp_cand_t c = { .n = 4, .slack_bp = 100, .cover_gcd = 2 }; /* 1/2 */
    cxp_cand_t d = { .n = 2, .slack_bp = 100, .cover_gcd = 1 }; /* 1/2 */
    CHECK(cxp_cand_better(&d, &c));
    cxp_cand_t s = { .n = 4, .slack_bp = 101, .cover_gcd = 1 };
    CHECK(cxp_cand_better(&s, &a));
}

/* The walk down the levels: the result carries the reason of the best
 * level that did not fit; the stock level; without an own table. */
static void test_decide_levels(void)
{
    cxp_env_t e = env_default();
    coex_link_t l = link_ldac();
    coex_decision_t d;
    cxp_level_eval_t ev[COEX_LEVELS_MAX];

    /* HQ and SQ beyond the link: Q0 with an own table, reason link (that
     * of HQ, the best level that did not fit). */
    e.c10 = 1300; /* HQ 144 %, SQ 96 %, Q0 72 % */
    cxp_decide(&e, &l, 0, &d, ev);
    CHECK_EQ(ev[0].reason, COEX_R_LINK);
    CHECK_EQ(ev[1].fit, CXP_FIT_NONE);
    CHECK_EQ(d.level_limit, 2);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.reason, COEX_R_LINK);
    CHECK(d.fits);
    /* SQ at 83 % fits an own table (N = 3 has the larger slack). */
    e.c10 = 1500;
    cxp_decide(&e, &l, 0, &d, ev);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.period, 3);
    CHECK_EQ(d.reason, COEX_R_LINK);

    /* Nothing fits at all: stock at the worst level, fits false. */
    e.c10 = 200;
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.level_limit, 4);
    CHECK(!d.fits);
    CHECK_EQ(d.reason, COEX_R_LINK);

    /* The walk starts at the user's best level. */
    e = env_default();
    l.level_best = 1;
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(d.reason, COEX_R_NONE);
    CHECK_EQ(d.mode, COEX_STOCK);
    /* A start below the best level (the controller's step) is a policy
     * limit: reason wifi. */
    l.level_best = 0;
    cxp_decide(&e, &l, 1, &d, NULL);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(d.reason, COEX_R_WIFI);

    /* Own table not allowed: stock only. */
    cxp_env_t nt = e;
    nt.table_allowed = false;
    cxp_decide(&nt, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 1);

    /* The stock level. */
    CHECK_EQ(cxp_stock_level(&e, &l, 0), 1);
    CHECK_EQ(cxp_stock_level(&e, &l, 2), 2);
    l.role = COEX_ROLE_SLAVE;
    CHECK_EQ(cxp_stock_level(&e, &l, 0), 1);
    cxp_env_t na = e;
    na.bi_us = 0;
    l.role = COEX_ROLE_MASTER;
    CHECK_EQ(cxp_stock_level(&na, &l, 0), 0);

    /* A codec without levels that does not fit: stock, fits false. */
    coex_link_t a;
    memset(&a, 0, sizeof(a));
    a.role = COEX_ROLE_MASTER;
    a.packet_us[0] = 4000; /* 250 per second */
    cxp_decide(&e, &a, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK(!d.fits);
    CHECK_EQ(d.level_limit, 0);
}

/* The proven table of a high-rate link: period 3 at 12 %, a level admitted
 * when need_bt <= 100 % - 12 %; no arithmetic stock fit; the stream's
 * stock evidence still decides; nothing changes without the flag. */
static void test_decide_proven(void)
{
    coex_link_t l = link_ldac();
    l.rate_hz = 96000;
    coex_decision_t d;
    cxp_level_eval_t ev;

    /* Without the flag (44.1 and 48 kHz): the decisions of the worked
     * example. */
    cxp_env_t e = env_default();
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.period, 3);
    CHECK_EQ(d.wifi_pct, 13);
    CHECK(!d.proven);
    cxp_eval_level(&e, PKT_SQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_STOCK);
    CHECK(!ev.proven);

    /* The flag, the prior capacity of a 6-slot link (221.3 per second): HQ
     * needs 84.73 %, 87.73 % with the reserve; the window leaves 88 %. HQ
     * is admitted with room for the reserve (not tight). */
    e.high_rate = true;
    e.c10 = cxp_cap_prior_c10(6);
    CHECK_EQ(e.c10, 2213);
    cxp_eval_level(&e, PKT_HQ, &ev);
    CHECK_EQ(ev.need_bt_bp, 8473);
    CHECK_EQ(ev.bt_min_bp, 8773);
    CHECK_EQ(ev.fit, CXP_FIT_WINDOW);
    CHECK_EQ(ev.chosen + 1u, CXP_PROVEN_N);
    CHECK(ev.proven);
    const cxp_cand_t *c = &ev.cand[CXP_PROVEN_N - 1u];
    CHECK_EQ(c->fail, CXP_CAND_OK);
    CHECK_EQ(c->floor_pct, CXP_PROVEN_PCT);
    CHECK_EQ(c->start_pct, CXP_PROVEN_PCT);
    CHECK_EQ(c->max_pct, CXP_PROVEN_PCT);
    CHECK(!c->tight);
    for (unsigned i = 0; i < CXP_N_MAX; i++) {
        if (i + 1u != CXP_PROVEN_N) {
            CHECK_EQ(ev.cand[i].fail, CXP_CAND_PROVEN);
        }
    }
    CHECK(strcmp(cxp_cand_fail_name(CXP_CAND_PROVEN), "proven") == 0);
    cxp_decide(&e, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.period, 3);
    CHECK_EQ(d.wifi_pct, 12);
    CHECK_EQ(d.floor_pct, 12);
    CHECK_EQ(d.max_pct, 12);
    CHECK_EQ(d.level_limit, 0);
    CHECK_EQ(d.reason, COEX_R_NONE);
    CHECK_EQ(d.lead_us, CXP_LEAD_SHORT_US);
    CHECK(d.fits);
    CHECK(d.proven);

    /* SQ, which the stock arithmetic carries (56.5 % + 3 % <= 60 %): the
     * proven table, with room for the reserve. */
    cxp_eval_level(&e, PKT_SQ, &ev);
    CHECK_EQ(ev.fit, CXP_FIT_WINDOW);
    CHECK_EQ(ev.chosen + 1u, CXP_PROVEN_N);
    CHECK(!ev.cand[CXP_PROVEN_N - 1u].tight);

    /* The admission boundary: need_bt 88.00 % is admitted, 88.02 % not. */
    cxp_env_t b = e;
    b.c10 = 2500;
    cxp_eval_level(&b, 4545, &ev);
    CHECK_EQ(ev.need_bt_bp, 8800);
    CHECK_EQ(ev.fit, CXP_FIT_WINDOW);
    cxp_eval_level(&b, 4544, &ev);
    CHECK_EQ(ev.need_bt_bp, 8802);
    CHECK_EQ(ev.fit, CXP_FIT_NONE);
    CHECK_EQ(ev.reason, COEX_R_LINK);
    CHECK_EQ(ev.cand[CXP_PROVEN_N - 1u].fail, CXP_CAND_BUDGET);

    /* A measured or recorded capacity by which HQ does not fit: SQ on the
     * same table. 213.0 per second is the first value below the bound. */
    cxp_env_t lo = e;
    lo.c10 = 2130;
    cxp_decide(&lo, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.period, 3);
    CHECK_EQ(d.wifi_pct, 12);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(d.reason, COEX_R_LINK);
    lo.c10 = 2131;
    cxp_decide(&lo, &l, 0, &d, NULL);
    CHECK_EQ(d.level_limit, 0);
    lo.c10 = 2000;
    cxp_decide(&lo, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.period, 3);
    CHECK_EQ(d.level_limit, 1);

    /* No own table allowed: the stock arithmetic as before, SQ on stock. */
    cxp_env_t na = e;
    na.table_allowed = false;
    cxp_decide(&na, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 1);
    CHECK_EQ(cxp_stock_level(&e, &l, 0), 1);

    /* The stream carried HQ on the stock table: stock. */
    cxp_env_t ev_s = e;
    ev_s.stock_pps_m = 1000000000u / PKT_HQ;
    cxp_decide(&ev_s, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 0);
    ev_s.stock_pps_m = 1000000000u / PKT_SQ;
    cxp_decide(&ev_s, &l, 0, &d, NULL);
    CHECK_EQ(d.mode, COEX_WINDOW);
    CHECK_EQ(d.level_limit, 0);
    cxp_decide(&ev_s, &l, 1, &d, NULL);
    CHECK_EQ(d.mode, COEX_STOCK);
    CHECK_EQ(d.level_limit, 1);
}

/* --- Table image ---------------------------------------------------------- */

static void test_image(void)
{
    uint8_t out[CXP_IMAGE_LEN];
    CHECK_EQ(cxp_stock_image_check(cxp_stock_image_pinned), CXP_IMG_OK);
    for (uint8_t n = CXP_N_MIN; n <= CXP_N_MAX; n++) {
        for (uint8_t pct = CXP_PCT_MIN; pct <= CXP_IMAGE_PCT_MAX; pct++) {
            memset(out, 0xee, sizeof(out));
            CHECK(cxp_table_image(cxp_stock_image_pinned, n, pct, out));
            uint8_t want[CXP_IMAGE_LEN] = { 0x02, n, pct, 0x03, 0x00, 0x00, (uint8_t)(100 - pct), 0x00, 0x00, 0x04 };
            CHECK(memcmp(out, want, CXP_IMAGE_LEN) == 0);
        }
    }
    memset(out, 0xee, sizeof(out));
    CHECK(!cxp_table_image(cxp_stock_image_pinned, 0, 12, out));
    CHECK(!cxp_table_image(cxp_stock_image_pinned, CXP_N_MAX + 1, 12, out));
    CHECK(!cxp_table_image(cxp_stock_image_pinned, 3, CXP_PCT_MIN - 1, out));
    CHECK(!cxp_table_image(cxp_stock_image_pinned, 3, CXP_IMAGE_PCT_MAX + 1, out));
    CHECK_EQ(out[0], 0xee); /* untouched */

    /* A stock image that fails any property is refused. */
    static const struct {
        unsigned idx;
        uint8_t val;
        cxp_img_check_t want;
    } bad[] = {
        { 0, 3, CXP_IMG_PHASES },    { 1, 2, CXP_IMG_PERIOD },  { 3, 0, CXP_IMG_WIFI_FLAG },
        { 9, 0, CXP_IMG_BT_FLAG },   { 2, 41, CXP_IMG_SUM },    { 7, 1, CXP_IMG_DIFFERS },
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        uint8_t img[CXP_IMAGE_LEN];
        memcpy(img, cxp_stock_image_pinned, CXP_IMAGE_LEN);
        img[bad[i].idx] = bad[i].val;
        CHECK_EQ(cxp_stock_image_check(img), bad[i].want);
        CHECK(!cxp_table_image(img, 3, 12, out));
    }
    /* Shares 30 / 70 add up but are not the recorded image. */
    uint8_t img[CXP_IMAGE_LEN];
    memcpy(img, cxp_stock_image_pinned, CXP_IMAGE_LEN);
    img[2] = 30;
    img[6] = 70;
    CHECK_EQ(cxp_stock_image_check(img), CXP_IMG_DIFFERS);
}

/* --- Self-check -------------------------------------------------------------- */

static cxp_check_table_t table_ok(void)
{
    cxp_check_table_t r;
    memset(&r, 0, sizeof(r));
    r.version_matches = true;
    memcpy(r.stock, cxp_stock_image_pinned, CXP_IMAGE_LEN);
    r.pointer_is_library_table = true;
    r.pointer_image = cxp_stock_image_pinned;
    r.getter_period = 1;
    memcpy(r.getter_phase0, cxp_stock_image_pinned + 2, 4);
    return r;
}

static cxp_check_wifi_t wifi_ok(void)
{
    cxp_check_wifi_t r;
    memset(&r, 0, sizeof(r));
    r.schm_interval = 1024;
    r.bi_us = 102400;
    r.pm_attached = true;
    r.overall_period = 1;
    r.idle_timer_us = 102400;
    r.lead_cfg_us = r.lead_run_us = CXP_LEAD_LIB_US;
    r.dtim = 2;
    return r;
}

static void test_selfcheck(void)
{
    cxp_check_result_t res;
    cxp_check_table_t t = table_ok();
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    CHECK_EQ(res.disable, 0);

    /* Table part: every check alone disables the own table. */
    t = table_ok();
    t.version_matches = false;
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_VERSION);
    CHECK_EQ(res.disable, CXP_DIS_TABLE);
    CHECK(strcmp(cxp_check_name(res.failed), "libs") == 0);
    t = table_ok();
    t.stock[2] = 30;
    t.stock[6] = 70;
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_IMAGE);
    CHECK_EQ(res.disable, CXP_DIS_TABLE);
    t = table_ok();
    t.pointer_is_library_table = false;
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_POINTER);
    CHECK_EQ(res.disable, CXP_DIS_TABLE);
    t = table_ok();
    t.getter_period = 3;
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_GETTERS);
    t = table_ok();
    t.getter_phase0[0] = 30;
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_GETTERS);
    t = table_ok();
    t.pointer_image = NULL;
    res = cxp_check_table(&t);
    CHECK_EQ(res.failed, CXP_CHK_GETTERS);

    /* Wi-Fi part: a failed check of the running state disables the lead
     * write and the DTIM read-out only. */
    cxp_check_wifi_t w = wifi_ok();
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    CHECK_EQ(res.disable, 0);
    w.schm_interval = 100; /* 10 ms: implausible */
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_INTERVAL);
    CHECK(res.disable & CXP_DIS_TABLE);
    w = wifi_ok();
    w.bi_us = 204800;
    w.idle_timer_us = 204800;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_INTERVAL_MATCH);
    CHECK_EQ(res.disable, CXP_DIS_LEAD | CXP_DIS_DTIM);
    w = wifi_ok();
    w.pm_attached = false;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_PM_ATTACHED);
    CHECK_EQ(res.disable, CXP_DIS_LEAD | CXP_DIS_DTIM);
    w = wifi_ok();
    w.idle_timer_us = 307200;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_IDLE_TIMER);
    CHECK_EQ(res.disable, CXP_DIS_LEAD | CXP_DIS_DTIM);
    w.overall_period = 3; /* consistent again */
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    w = wifi_ok();
    w.lead_run_us = 2500;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_LEAD_DEFAULT);
    CHECK_EQ(res.disable, CXP_DIS_LEAD | CXP_DIS_DTIM);
    w = wifi_ok();
    w.lead_cfg_us = 4000;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_LEAD_DEFAULT);
    w = wifi_ok();
    w.dtim = 0;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_DTIM);
    CHECK_EQ(res.disable, CXP_DIS_LEAD | CXP_DIS_DTIM);
    w.dtim = 11;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_DTIM);
    /* Two failures: the first is named, the parts add up. */
    w = wifi_ok();
    w.pm_attached = false;
    w.dtim = 0;
    res = cxp_check_wifi(&w);
    CHECK_EQ(res.failed, CXP_CHK_PM_ATTACHED);

    /* Hooks: a dead one disables the own table. */
    cxp_check_hooks_t h = { 10, 500, 600 };
    res = cxp_check_hooks(&h);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    h.restarts_since_assoc = 0;
    res = cxp_check_hooks(&h);
    CHECK_EQ(res.failed, CXP_CHK_HOOK_RESTART);
    CHECK_EQ(res.disable, CXP_DIS_TABLE);
    h = (cxp_check_hooks_t){ 10, 0, 600 };
    res = cxp_check_hooks(&h);
    CHECK_EQ(res.failed, CXP_CHK_HOOK_RX);
    CHECK_EQ(res.disable, CXP_DIS_TABLE);
    h = (cxp_check_hooks_t){ 10, 0, 0 }; /* nothing received: no judgement */
    res = cxp_check_hooks(&h);
    CHECK_EQ(res.failed, CXP_CHK_OK);
}

/* --- Capacity and rate ------------------------------------------------------- */

static void test_cap(void)
{
    CHECK_EQ(cxp_cap_prior_c10(6), 2213);
    CHECK_EQ(cxp_cap_prior_c10(4), 3320);
    CHECK_EQ(cxp_cap_prior_c10(0), 2213);

    cxp_cap_t c;
    cxp_cap_init(&c, 6, 0, false);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    cxp_cap_init(&c, 6, 2000, true);
    CHECK_EQ(c.c10, 2000);
    CHECK_EQ(c.kind, CXP_CAP_EXACT);
    /* A lower bound only raises. */
    cxp_cap_init(&c, 6, 2000, false);
    CHECK_EQ(c.c10, 2213);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    cxp_cap_init(&c, 6, 2300, false);
    CHECK_EQ(c.c10, 2300);
    CHECK_EQ(c.kind, CXP_CAP_LOWER);

    /* Not saturated: pps / share is a lower bound. 187.5 per second at a
     * Bluetooth share of 87 %: 215.5, below the prior: unchanged. */
    cxp_cap_init(&c, 6, 0, false);
    CHECK(!cxp_cap_second(&c, 187, 0, 8700, 187500));
    CHECK_EQ(c.c10, 2213);
    /* At 80 %: 234.4, raises the prior. */
    CHECK(cxp_cap_second(&c, 187, 0, 8000, 187500));
    CHECK_EQ(c.c10, 2343);
    CHECK_EQ(c.kind, CXP_CAP_LOWER);
    CHECK(c.changed);

    /* Saturated: refusals in three seconds in a row; five such seconds
     * give an exact value. 130 accepted at 60 %: 216.7. */
    cxp_cap_init(&c, 6, 0, false);
    CHECK(!cxp_cap_saturated(&c));
    bool moved = false;
    for (int i = 0; i < 7; i++) {
        moved |= cxp_cap_second(&c, 130, 20, 6000, 187500);
    }
    CHECK(cxp_cap_saturated(&c));
    CHECK(moved);
    CHECK_EQ(c.kind, CXP_CAP_EXACT);
    CHECK_EQ(c.c10, 2166);
    /* Share 0 is ignored. */
    CHECK(!cxp_cap_second(&c, 187, 0, 0, 187500));
    CHECK_EQ(c.c10, 2166);
}

/* The estimator as a whole: what counts as a measurement, what the stream
 * carried, the movement of an exact value both ways, plausible bounds. */
static void test_cap_rules(void)
{
    cxp_cap_t c;
    /* Refusals in three of five seconds, but never three in a row: the
     * buffer did not stay full, nothing is measured. */
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 20; i++) {
        bool ref = (i % 5) == 0 || (i % 5) == 2 || (i % 5) == 4;
        cxp_cap_second(&c, ref ? 110 : 125, ref ? 15 : 0, 6000, 125000);
    }
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    CHECK_EQ(c.c10, 2213);
    /* A skipped second breaks the run as well. */
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 20; i++) {
        if (i % 3 == 2) {
            cxp_cap_skip(&c);
        } else {
            cxp_cap_second(&c, 110, 15, 6000, 125000);
        }
    }
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);

    /* What the stream carried: 125 per second clean at 60 % is at least
     * 208.3. Saturated seconds that say 188 are rejected: they measure the
     * disturbance, not the link. */
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 10; i++) {
        cxp_cap_second(&c, 125, 0, 6000, 125000);
    }
    CHECK_EQ(c.carried_c10, 2083);
    CHECK_EQ(c.lb_c10, 2083);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    for (int i = 0; i < 20; i++) {
        CHECK(!cxp_cap_second(&c, 113, 12, 6000, 125000));
    }
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    CHECK_EQ(c.c10, 2213);
    CHECK(c.rejected > 0);
    /* Once that is longer ago than CXP_CAP_CARRIED_S, the link has
     * changed: the same seconds are a measurement. */
    for (unsigned i = 0; i < CXP_CAP_CARRIED_S; i++) {
        cxp_cap_second(&c, 113, 12, 6000, 125000);
    }
    CHECK_EQ(c.carried_c10, 0);
    CHECK_EQ(c.kind, CXP_CAP_EXACT);
    CHECK_EQ(c.c10, 1883);
    CHECK(c.changed);
    /* A clean second above an exact value disproves it: back to the
     * prior, raised by what was carried. */
    c.changed = false;
    CHECK(cxp_cap_second(&c, 125, 0, 6000, 125000));
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    CHECK_EQ(c.c10, 2213);
    CHECK(c.changed);
    CHECK(cxp_cap_second(&c, 187, 0, 8000, 187500));
    CHECK_EQ(c.kind, CXP_CAP_LOWER);
    CHECK_EQ(c.c10, 2343);

    /* A record's exact value is a starting point: the stream's first
     * measurement replaces it, up or down. */
    cxp_cap_init(&c, 6, 1890, true);
    CHECK_EQ(c.kind, CXP_CAP_EXACT);
    CHECK_EQ(c.c10, 1890);
    for (int i = 0; i < 7; i++) {
        cxp_cap_second(&c, 190, 5, 8700, 187500); /* 218.4 */
    }
    CHECK_EQ(c.c10, 2183);
    CHECK_EQ(c.n_meas, 1);
    /* Later measurements move it by half the difference, at most a tenth:
     * up ... */
    for (int i = 0; i < 5; i++) {
        cxp_cap_second(&c, 240, 5, 9000, 187500); /* 266.6: half the difference is more than a tenth */
    }
    CHECK_EQ(c.c10, 2183 + 218);
    /* ... and down. */
    for (int i = 0; i < 5; i++) {
        cxp_cap_second(&c, 200, 5, 9000, 187500); /* 222.2 */
    }
    CHECK_EQ(c.c10, 2401 - (2401 - 2222 + 1) / 2);

    /* Bounds of the packet type: 1600 / 6 slots is 266.7 per second; a
     * record above it or below 15 % of it is not used, nor is such a
     * measurement. */
    cxp_cap_init(&c, 6, 5000, true);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    CHECK_EQ(c.c10, 2213);
    cxp_cap_init(&c, 6, 300, true);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 10; i++) {
        cxp_cap_second(&c, 180, 5, 6000, 187500); /* 300: above the slot rate */
    }
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    /* A lower bound is at most the slot rate. */
    cxp_cap_second(&c, 187, 0, 6000, 187500);
    CHECK_EQ(c.c10, 2666);
    CHECK_EQ(c.kind, CXP_CAP_LOWER);

    /* Taking at once uses the qualified seconds collected, at
     * least CXP_CAP_TAKE_MIN of them; fewer are discarded. */
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 4; i++) {
        cxp_cap_second(&c, 160, 27, 8700, 187500);
    }
    CHECK_EQ(c.n_sat, 2);
    CHECK(!cxp_cap_take(&c));
    CHECK_EQ(c.n_sat, 0);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 5; i++) {
        cxp_cap_second(&c, 160, 27, 8700, 187500);
    }
    CHECK_EQ(c.n_sat, 3);
    CHECK(cxp_cap_take(&c));
    CHECK_EQ(c.c10, 1839);
    CHECK(!cxp_cap_take(&c));
}

/* Freshness of a measurement: nothing within CXP_CAP_HOLD_S of a
 * change, the qualified seconds of one measurement within CXP_CAP_SPAN_S,
 * and a low exact value that nothing measures again moves back toward the
 * prior. */
static void test_cap_fresh(void)
{
    cxp_cap_t c;
    /* Refusals right after a change: the queue of the plan before. */
    cxp_cap_init(&c, 6, 0, false);
    cxp_cap_hold(&c);
    for (unsigned i = 0; i < CXP_CAP_HOLD_S; i++) {
        CHECK(!cxp_cap_second(&c, 160, 27, 8700, 187500));
    }
    CHECK_EQ(c.n_sat, 0);
    CHECK_EQ(c.kind, CXP_CAP_PRIOR);
    /* After the hold, the run of full seconds starts again. */
    for (unsigned i = 0; i < CXP_CAP_SAT_SECONDS + CXP_CAP_EXACT_SECONDS - 1u; i++) {
        cxp_cap_second(&c, 160, 27, 8700, 187500);
    }
    CHECK_EQ(c.kind, CXP_CAP_EXACT);
    CHECK_EQ(c.c10, 1839);
    /* A clean second still counts in the hold: what the stream carried. */
    cxp_cap_init(&c, 6, 0, false);
    cxp_cap_hold(&c);
    cxp_cap_second(&c, 187, 0, 8000, 187500);
    CHECK_EQ(c.lb_c10, 2343);

    /* A change discards the qualified seconds collected before it. */
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 5; i++) {
        cxp_cap_second(&c, 160, 27, 8700, 187500);
    }
    CHECK_EQ(c.n_sat, 3);
    cxp_cap_hold(&c);
    CHECK_EQ(c.n_sat, 0);
    CHECK(!cxp_cap_take(&c));

    /* Qualified seconds further apart than CXP_CAP_SPAN_S are not one
     * measurement: two, a gap of clean seconds, two more. */
    cxp_cap_init(&c, 6, 0, false);
    for (int i = 0; i < 4; i++) {
        cxp_cap_second(&c, 160, 27, 8700, 187500);
    }
    CHECK_EQ(c.n_sat, 2);
    for (unsigned i = 0; i < CXP_CAP_SPAN_S; i++) {
        cxp_cap_skip(&c);
    }
    CHECK_EQ(c.n_sat, 0);

    /* An exact value stays while nothing measures the link. */
    cxp_cap_init(&c, 6, 1413, true);
    CHECK_EQ(c.kind, CXP_CAP_EXACT);
    for (unsigned i = 0; i < 600u; i++) {
        cxp_cap_skip(&c);
    }
    CHECK_EQ(c.c10, 1413);
}

static void test_rate(void)
{
    /* PCM 48 kHz 16-bit stereo: 1.536 Mbit/s plus framing. */
    CHECK_EQ(cxp_rate_announced(COEX_SRC_PCM, 16, 48000, 2), 1551360);
    /* Lossless 24-bit: the dense-material factor. */
    CHECK_EQ(cxp_rate_announced(COEX_SRC_LOSSLESS, 24, 48000, 2), 1977984);
    CHECK_EQ(cxp_rate_announced(COEX_SRC_LOSSY, 24, 48000, 2), 1977984);
    CHECK_EQ(cxp_rate_announced(COEX_SRC_LOSSLESS, 24, 96000, 2), 2 * 1977984);
    CHECK_EQ(cxp_rate_announced(COEX_SRC_NONE, 24, 48000, 2), 0);

    cxp_rate_t r;
    cxp_rate_init(&r, 1000000);
    for (int i = 0; i < 9; i++) {
        cxp_rate_second(&r, 200000);
    }
    CHECK_EQ(cxp_rate_bps(&r), 1000000); /* no block yet */
    cxp_rate_second(&r, 200000);
    CHECK_EQ(cxp_rate_bps(&r), 1760000); /* 1.6 Mbit/s plus a tenth */
    /* A denser block raises it; a quieter one does not lower it. */
    for (int i = 0; i < 10; i++) {
        cxp_rate_second(&r, 250000);
    }
    CHECK_EQ(cxp_rate_bps(&r), 2200000);
    for (int i = 0; i < 10; i++) {
        cxp_rate_second(&r, 100000);
    }
    CHECK_EQ(cxp_rate_bps(&r), 2200000);
    /* After a minute the dense block has left. */
    for (int i = 0; i < 50; i++) {
        cxp_rate_second(&r, 100000);
    }
    CHECK_EQ(cxp_rate_bps(&r), 880000);
}

/* --- Receive tap ---------------------------------------------------------------- */

static void test_tap(void)
{
    cxp_tap_win_t w;
    cxp_tap_cnt_t c;
    memset(&w, 0, sizeof(w));
    memset(&c, 0, sizeof(c));
    uint32_t sat_from = 30000; /* phase-end timer at 33 ms */

    /* Window 1: frames from 3 to 20 ms. */
    for (uint32_t t = 3000; t <= 20000; t += 1000) {
        cxp_tap_frame(&w, &c, 1, t, sat_from);
    }
    CHECK_EQ(c.windows, 0);
    /* Window 2 starts: window 1 closes, not saturated, a burst of 18
     * frames over 17 ms. */
    cxp_tap_frame(&w, &c, 2, 4000, sat_from);
    CHECK_EQ(c.windows, 1);
    CHECK_EQ(c.sat, 0);
    CHECK_EQ(c.burst_n, 1);
    CHECK_EQ(c.burst_frames, 18);
    CHECK_EQ(c.burst_us, 17000);
    CHECK_EQ(c.burst_first_us, 3000);
    /* Its last frame at 31 ms: saturated. */
    cxp_tap_frame(&w, &c, 2, 31000, sat_from);
    /* Windows 3 and 4 without traffic: not counted. */
    cxp_tap_flush(&w, &c, 5, sat_from);
    CHECK_EQ(c.windows, 2);
    CHECK_EQ(c.sat, 1);
    cxp_tap_flush(&w, &c, 5, sat_from);
    CHECK_EQ(c.windows, 2);
    /* One frame: a window with traffic, no burst. */
    cxp_tap_frame(&w, &c, 5, 5000, sat_from);
    cxp_tap_flush(&w, &c, 6, sat_from);
    CHECK_EQ(c.windows, 3);
    CHECK_EQ(c.burst_n, 2);
    /* Timer not known: never saturated. */
    cxp_tap_frame(&w, &c, 6, 99000, UINT32_MAX);
    cxp_tap_flush(&w, &c, 7, UINT32_MAX);
    CHECK_EQ(c.windows, 4);
    CHECK_EQ(c.sat, 1);
}

/* --- TCP (the diag build's cases, moved with the code) ------------------------ */

static size_t make_seg(uint8_t *f, uint32_t src, uint16_t sport, uint16_t dport, uint32_t seq, uint8_t flags,
                       uint16_t payload, unsigned tcp_hdr)
{
    memset(f, 0, 14 + 20 + tcp_hdr);
    f[12] = 0x08;
    f[13] = 0x00;
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    uint16_t tot = (uint16_t)(20 + tcp_hdr + payload);
    ip[2] = (uint8_t)(tot >> 8);
    ip[3] = (uint8_t)tot;
    ip[6] = 0x40; /* don't fragment */
    ip[9] = 6;
    memcpy(ip + 12, &src, 4);
    uint8_t *t = ip + 20;
    t[0] = (uint8_t)(sport >> 8);
    t[1] = (uint8_t)sport;
    t[2] = (uint8_t)(dport >> 8);
    t[3] = (uint8_t)dport;
    t[4] = (uint8_t)(seq >> 24);
    t[5] = (uint8_t)(seq >> 16);
    t[6] = (uint8_t)(seq >> 8);
    t[7] = (uint8_t)seq;
    t[12] = (uint8_t)((tcp_hdr / 4) << 4);
    t[13] = flags;
    return 14 + 20 + tcp_hdr + payload;
}

static void test_tcp_parse(void)
{
    static uint8_t f[1600];
    cxp_tcp_seg_t s;
    size_t n = make_seg(f, 0x0a000001u, 50000, 8928, 0x12345678u, CXP_TCP_ACK | CXP_TCP_PSH, 1448, 32);
    memset(f + 14 + 20 + 32, 0xab, 1448);
    CHECK(cxp_tcp_parse_eth(f, n, &s));
    CHECK_EQ(s.sport, 50000);
    CHECK_EQ(s.dport, 8928);
    CHECK_EQ(s.seq, 0x12345678u);
    CHECK_EQ(s.payload, 1448);
    CHECK_EQ(s.flags, CXP_TCP_ACK | CXP_TCP_PSH);
    CHECK(cxp_tcp_parse_eth(f, 14 + 20 + 32, &s));
    CHECK(!cxp_tcp_parse_eth(f, 14 + 20 + 19, &s));
    f[12] = 0x86;
    f[13] = 0xdd;
    CHECK(!cxp_tcp_parse_eth(f, n, &s));
    n = make_seg(f, 1, 1, 8928, 0, CXP_TCP_ACK, 0, 20);
    f[14 + 9] = 17;
    CHECK(!cxp_tcp_parse_eth(f, n, &s));
    n = make_seg(f, 1, 1, 8928, 0, CXP_TCP_ACK, 0, 20);
    f[14 + 7] = 0x10;
    CHECK(!cxp_tcp_parse_eth(f, n, &s));
    n = make_seg(f, 1, 1, 8928, 0, CXP_TCP_ACK, 0, 20);
    f[14 + 20 + 12] = 0x40;
    CHECK(!cxp_tcp_parse_eth(f, n, &s));
    CHECK(!cxp_tcp_parse_eth(NULL, 100, &s));
}

static cxp_tcp_seg_t seg(uint32_t peer, uint16_t port, uint32_t seq, uint16_t len, uint8_t flags)
{
    cxp_tcp_seg_t s;
    memset(&s, 0, sizeof(s));
    s.saddr = peer;
    s.sport = port;
    s.dport = 8928;
    s.seq = seq;
    s.payload = len;
    s.flags = flags;
    return s;
}

static void test_tcp_track(void)
{
    cxp_tcp_flow_t f;
    cxp_tcp_cnt_t c;
    memset(&f, 0, sizeof(f));
    memset(&c, 0, sizeof(c));
    cxp_tcp_seg_t s = seg(7, 40000, 999, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.flows, 1);
    CHECK_EQ(f.next, 1000);
    s = seg(7, 40000, 1000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    s = seg(7, 40000, 2000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.segs, 2);
    CHECK_EQ(c.retx + c.holes, 0);
    s = seg(7, 40000, 4000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.holes, 1);
    CHECK_EQ(c.hole_octets, 1000);
    s = seg(7, 40000, 3000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.retx, 1);
    CHECK_EQ(c.retx_octets, 1000);
    CHECK_EQ(f.next, 5000);
    s = seg(7, 40000, 4500, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.retx, 2);
    CHECK_EQ(c.retx_octets, 1500);
    CHECK_EQ(f.next, 5500);
    s = seg(7, 40000, 5500, 0, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.retx, 2);
    CHECK_EQ(c.holes, 1);
    s = seg(8, 40000, 77, 100, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.other, 1);
    CHECK_EQ(f.next, 5500);
    s = seg(9, 41000, 0xfffffff0u, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.flows, 2);
    s = seg(9, 41000, 0xfffffff1u, 100, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(f.next, 0x55u);
    s = seg(9, 41000, 0xfffffff1u, 100, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.retx, 3);
}

/* A page or any other connection opening on the server's port during a
 * stream does not take the flow while the audio connection's peer is
 * named: what is counted does not change. */
static void test_tcp_named_peer(void)
{
    cxp_tcp_flow_t f;
    cxp_tcp_cnt_t c;
    memset(&f, 0, sizeof(f));
    memset(&c, 0, sizeof(c));
    cxp_tcp_seg_t s = seg(7, 40000, 999, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    s = seg(7, 40000, 1000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    cxp_tcp_want(&f, 7, 40000);
    CHECK(f.valid); /* the named peer is the flow already: kept */
    s = seg(7, 40000, 2000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.octets, 2000);
    /* A page request: its SYN and data are other. */
    s = seg(9, 51000, 5000, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    s = seg(9, 51000, 5001, 300, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.other, 2);
    CHECK_EQ(c.flows, 1);
    s = seg(7, 40000, 3000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.octets, 3000);
    CHECK_EQ(c.segs, 3);
    CHECK_EQ(c.retx + c.holes, 0);
    CHECK_EQ(f.next, 4000);
    /* Without the name, the same page request takes the flow. */
    cxp_tcp_flow_t g;
    cxp_tcp_cnt_t d;
    memset(&g, 0, sizeof(g));
    memset(&d, 0, sizeof(d));
    s = seg(7, 40000, 999, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&g, &d, &s);
    s = seg(9, 51000, 5000, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&g, &d, &s);
    s = seg(7, 40000, 1000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&g, &d, &s);
    CHECK_EQ(d.octets, 0);
    CHECK_EQ(d.other, 1);
}

/* The page took the flow before the player named the audio peer: naming
 * it moves the flow back at its next segment, without a hole or a
 * retransmission counted; clearing the name returns to following the
 * newest connection. */
static void test_tcp_named_late(void)
{
    cxp_tcp_flow_t f;
    cxp_tcp_cnt_t c;
    memset(&f, 0, sizeof(f));
    memset(&c, 0, sizeof(c));
    cxp_tcp_seg_t s = seg(7, 40000, 999, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    s = seg(9, 51000, 5000, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    cxp_tcp_want(&f, 7, 40000);
    CHECK(!f.valid);
    s = seg(7, 40000, 8000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.octets, 1000);
    s = seg(7, 40000, 9000, 1000, CXP_TCP_ACK);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(c.octets, 2000);
    CHECK_EQ(c.retx + c.holes, 0);
    cxp_tcp_want(&f, 0, 0);
    CHECK(!f.want_set);
    s = seg(9, 51000, 6000, 0, CXP_TCP_SYN);
    cxp_tcp_rx(&f, &c, &s);
    CHECK_EQ(f.peer, 9);
}

/* --- Classification ------------------------------------------------------------- */

#define R_TEST 2000000u /* bit/s: 250000 octets per second */

static cxp_sec_t sec_ok(void)
{
    cxp_sec_t s;
    memset(&s, 0, sizeof(s));
    s.win = 3;
    s.sat = 0;
    s.oct = 240000;
    s.pkts = 187;
    s.min_fill_ms = 180;
    s.nominal_ms = 200;
    s.synced = true;
    s.stream = true;
    return s;
}

/* Feeds n copies; returns the class of the last. */
static cxp_class_t feed(cxp_classifier_t *k, const cxp_sec_t *s, unsigned n, bool dwell)
{
    cxp_class_t c;
    memset(&c, 0, sizeof(c));
    for (unsigned i = 0; i < n; i++) {
        cxp_classify(k, s, R_TEST, dwell, &c);
    }
    return c;
}

static void test_classify(void)
{
    cxp_classifier_t k;
    cxp_class_t c;
    cxp_sec_t s = sec_ok();

    /* Fewer than eight windows in five seconds: no judgement of
     * saturation; with them: ok. */
    cxp_class_reset(&k);
    c = feed(&k, &s, 2, false);
    CHECK_EQ(c.wifi, CXP_WIFI_NOJ);
    CHECK_EQ(c.sat_pct, 0xff);
    c = feed(&k, &s, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_OK);
    CHECK_EQ(c.sat_pct, 0);

    /* Idle: stream octets below a tenth of R; or no stream. */
    cxp_sec_t idle = s;
    idle.oct = R_TEST / 8 / 10 - 1;
    c = feed(&k, &idle, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_IDLE);
    idle.oct = R_TEST / 8 / 10;
    c = feed(&k, &idle, 1, false);
    CHECK(c.wifi != CXP_WIFI_IDLE);
    idle = s;
    idle.stream = false;
    c = feed(&k, &idle, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_IDLE);

    /* Stressed by saturation: 50 % of the windows of five seconds; 40 % is
     * not (without repairs); 40 % with a repair is. */
    cxp_class_reset(&k);
    cxp_sec_t st = s;
    st.win = 10;
    st.sat = 5;
    c = feed(&k, &st, 5, false);
    CHECK_EQ(c.wifi, CXP_WIFI_STRESSED);
    CHECK_EQ(c.sat_pct, 50);
    cxp_class_reset(&k);
    st.sat = 4;
    c = feed(&k, &st, 5, false);
    CHECK_EQ(c.wifi, CXP_WIFI_NOJ); /* between SAT_OK and SAT_BAD */
    st.rep = 1;
    c = feed(&k, &st, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_STRESSED);
    st.rep = 0;
    cxp_class_reset(&k);
    st.sat = 2; /* 20 % */
    c = feed(&k, &st, 5, false);
    CHECK_EQ(c.wifi, CXP_WIFI_OK);
    /* 25 % exactly is not ok. */
    cxp_class_reset(&k);
    st.win = 4;
    st.sat = 1;
    c = feed(&k, &st, 5, false);
    CHECK_EQ(c.sat_pct, 25);
    CHECK(c.wifi != CXP_WIFI_OK);

    /* Pipe below half its depth: stressed; at half: not. */
    cxp_class_reset(&k);
    cxp_sec_t p = s;
    feed(&k, &p, 4, false);
    p.min_fill_ms = 99;
    c = feed(&k, &p, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_STRESSED);
    p.min_fill_ms = 100;
    c = feed(&k, &p, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_OK);

    /* A completed burst with two unanswered messages: stressed; one: not.
     * The first burst after a reset is in grace when asked. */
    cxp_class_reset(&k);
    feed(&k, &s, 4, false);
    cxp_sec_t b = s;
    b.unans = 1;
    feed(&k, &b, 1, false);
    b.unans = 0;
    b.bursts = 1;
    c = feed(&k, &b, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_OK);
    b.unans = 2;
    c = feed(&k, &b, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_STRESSED);
    k.grace_burst = true;
    b.unans = 7;
    c = feed(&k, &b, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_OK);
    CHECK(!k.grace_burst);

    /* Bursts with many unanswered messages, even in a row, are stress,
     * not failing: the player's own signals say whether the audio
     * suffers. */
    cxp_class_reset(&k);
    feed(&k, &s, 4, false);
    b.unans = 6;
    c = feed(&k, &b, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_STRESSED);
    c = feed(&k, &b, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_STRESSED);

    /* Failing: sync lost in two consecutive seconds; one is not. */
    cxp_class_reset(&k);
    feed(&k, &s, 4, false);
    cxp_sec_t ds = s;
    ds.synced = false;
    c = feed(&k, &ds, 1, false);
    CHECK(c.wifi != CXP_WIFI_FAILING);
    c = feed(&k, &ds, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_FAILING);
    /* Reported by the library: at once, also when the octets fell. */
    cxp_class_reset(&k);
    cxp_sec_t lo = s;
    lo.lost = 1;
    lo.oct = 0;
    c = feed(&k, &lo, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_FAILING);

    /* Failing: underruns in two of the last five seconds. */
    cxp_class_reset(&k);
    feed(&k, &s, 3, false);
    cxp_sec_t u = s;
    u.under = 1;
    c = feed(&k, &u, 1, false);
    CHECK(c.wifi != CXP_WIFI_FAILING);
    feed(&k, &s, 3, false);
    c = feed(&k, &u, 1, false);
    CHECK_EQ(c.wifi, CXP_WIFI_FAILING);
    feed(&k, &s, 4, false);
    c = feed(&k, &u, 1, false); /* the earlier one has left the window */
    CHECK(c.wifi != CXP_WIFI_FAILING);

    /* Lossy: repairs above three per second for three seconds. */
    cxp_class_reset(&k);
    cxp_sec_t l = s;
    l.rep = 4;
    c = feed(&k, &l, 2, false);
    CHECK(!c.lossy);
    c = feed(&k, &l, 1, false);
    CHECK(c.lossy);
    l.rep = 3;
    c = feed(&k, &l, 1, false);
    CHECK(!c.lossy);

    /* Bluetooth short: a sustained deficit, refusals in six of the last
     * ten judged seconds and at least 2 % of the packets offered over them.
     * One second with many refusals is not short; neither are refusals in
     * every second below the margin. */
    cxp_class_reset(&k);
    cxp_sec_t r = s;
    r.refused = 16;
    c = feed(&k, &r, 1, false);
    CHECK(!c.bt_short);
    c = feed(&k, &s, 9, false);
    CHECK(!c.bt_short);
    cxp_class_reset(&k);
    r.refused = 4; /* 2.1 % of the 191 offered */
    c = feed(&k, &r, 5, false);
    CHECK(!c.bt_short);
    CHECK_EQ(c.bt_ref_secs, 5);
    c = feed(&k, &r, 1, false);
    CHECK(c.bt_short);
    r.refused = 3; /* 1.6 %: the queue at its limit, but within the margin */
    cxp_class_reset(&k);
    c = feed(&k, &r, 10, false);
    CHECK(!c.bt_short);
    /* Four clean seconds among ten: the backlog drains, not short (a
     * deficit below the heavy share). */
    cxp_class_reset(&k);
    r.refused = 8;
    for (int i = 0; i < 10; i++) {
        c = feed(&k, (i % 5) < 2 ? &s : &r, 1, false);
    }
    CHECK_EQ(c.bt_ref_secs, 6);
    CHECK(c.bt_short);
    c = feed(&k, &s, 3, false);
    CHECK(!c.bt_short);
    /* Heavy loss in bursts: short from the third second with refusals,
     * whatever the count of seconds; below the heavy share it waits for
     * the span's count. */
    cxp_class_reset(&k);
    cxp_sec_t hv = s;
    hv.refused = 60;
    c = feed(&k, &hv, 2, false);
    CHECK(!c.bt_short);
    c = feed(&k, &hv, 1, false);
    CHECK(c.bt_short);
    CHECK_EQ(c.bt_ref_secs, CXP_BT_HEAVY_SECONDS);
    cxp_class_reset(&k);
    for (int i = 0; i < 10; i++) {
        c = feed(&k, i < 5 ? &hv : &s, 1, false);
    }
    CHECK_EQ(c.bt_ref_secs, 5);
    CHECK(c.bt_short);
    cxp_class_reset(&k);
    for (int i = 0; i < 10; i++) {
        c = feed(&k, i < 5 ? &r : &s, 1, false);
    }
    CHECK_EQ(c.bt_ref_secs, 5);
    CHECK(!c.bt_short);
    /* A change empties the span. */
    cxp_class_reset(&k);
    r.refused = 8;
    feed(&k, &r, 8, false);
    cxp_class_changed(&k);
    c = feed(&k, &r, 5, false);
    CHECK(!c.bt_short);
    c = feed(&k, &r, 1, false);
    CHECK(c.bt_short);
    /* Seconds of the dwell do not enter the span. */
    cxp_class_reset(&k);
    feed(&k, &r, 5, true);
    c = feed(&k, &r, 5, false);
    CHECK(!c.bt_short);
    /* Media packets dropped by the stack: short at once (hard trigger),
     * not in the dwell. */
    cxp_class_reset(&k);
    cxp_sec_t md = s;
    md.drops = 1;
    c = feed(&k, &md, 1, true);
    CHECK(!c.bt_short);
    c = feed(&k, &md, 1, false);
    CHECK(c.bt_short);
    CHECK(c.bt_hard);

    /* An underrun in a restart's grace is not judged. */
    cxp_class_reset(&k);
    feed(&k, &s, 4, false);
    cxp_sec_t rs = s;
    rs.restart = true;
    rs.under = 1;
    c = feed(&k, &rs, 1, false);
    c = feed(&k, &rs, 1, false);
    CHECK(c.wifi != CXP_WIFI_FAILING);

    /* Dwell: only failing is judged. */
    cxp_class_reset(&k);
    c = feed(&k, &st, 5, true);
    CHECK_EQ(c.wifi, CXP_WIFI_NOJ);
    c = feed(&k, &ds, 2, true);
    CHECK_EQ(c.wifi, CXP_WIFI_FAILING);

    /* The sample's differences, across a wrap. */
    coex_sample_t a, z;
    memset(&a, 0, sizeof(a));
    a.rx_windows = 0xfffffffeu;
    a.bt_send_full = 5;
    z = a;
    z.rx_windows = 3;
    z.bt_send_full = 7;
    z.bt_txq_overflow = 1;
    z.ss_synced = true;
    cxp_sec_t d;
    cxp_sample_delta(&a, &z, &d);
    CHECK_EQ(d.win, 5);
    CHECK_EQ(d.refused, 3);
    CHECK(d.synced);
}

/* --- Trace line ------------------------------------------------------------------ */

static void test_trace(void)
{
    coex_sample_t s, t;
    memset(&s, 0, sizeof(s));
    s.bt_packets = 123456;
    s.bt_send_full = 7;
    s.pipe_min_fill_ms = 180;
    s.ss_stream = true;
    s.ss_synced = true;
    s.ss_unanswered = 9;
    s.src_codec = COEX_SRC_LOSSLESS;
    s.src_bits = 24;
    s.src_rate_hz = 48000;
    s.acl_links = 1;
    s.rx_windows = 0xffffffffu;
    s.rx_octets = 4000000000u;
    s.burst_us = 17;
    s.lib_other_table = true;
    char buf[512];
    size_t n = cxp_fmt_sample(buf, sizeof(buf), 4294967295u, &s);
    CHECK(n > 0 && n < sizeof(buf));
    CHECK(strncmp(buf, "t=4294967295 pk=123456 ", 23) == 0);
    uint32_t now = 0;
    CHECK(cxp_parse_sample(buf, &now, &t));
    CHECK_EQ(now, 4294967295u);
    CHECK(memcmp(&s, &t, sizeof(s)) == 0 || (t.bt_packets == s.bt_packets && t.rx_windows == s.rx_windows &&
                                              t.rx_octets == s.rx_octets && t.lib_other_table &&
                                              t.src_bits == 24 && t.burst_us == 17 && t.ss_unanswered == 9));
    /* Unknown keys and tokens without '=' are skipped; missing keys are 0. */
    CHECK(cxp_parse_sample("CXT t=5 zz=9 junk pk=3", &now, &t));
    CHECK_EQ(now, 5);
    CHECK_EQ(t.bt_packets, 3);
    CHECK_EQ(t.rx_windows, 0);
    CHECK(!cxp_parse_sample("pk=3", &now, &t));
    /* A short buffer is cut, terminated. */
    n = cxp_fmt_sample(buf, 16, 1, &s);
    CHECK(n < 16);
    CHECK_EQ(buf[n], 0);
}

/* --- Behaviour check and watch ---------------------------------------------- */

static void test_behaviour(void)
{
    uint32_t v[20] = { 0 };
    CHECK_EQ(cxp_median_u32(v, 0), 0);
    uint32_t a[] = { 5, 1, 4 };
    CHECK_EQ(cxp_median_u32(a, 3), 4);
    uint32_t b[] = { 9, 1, 4, 7 };
    CHECK_EQ(cxp_median_u32(b, 4), 4); /* lower median */
    /* Only the latest CXP_BEHAV_DIST_MAX count. */
    for (unsigned i = 0; i < 20; i++) {
        v[i] = i < 4 ? 1000000u : 300000u;
    }
    CHECK_EQ(cxp_median_u32(v, 20), 300000);

    const uint32_t bi = 102400;
    uint32_t d[6];
    for (unsigned i = 0; i < 6; i++) {
        d[i] = 3 * bi;
    }
    CHECK_EQ(cxp_behaviour_eval(d, 6, 3, bi, false), CXP_BEHAV_OK);
    /* Too few restarts: wait, or a failure once the time is over. */
    CHECK_EQ(cxp_behaviour_eval(d, 1, 3, bi, false), CXP_BEHAV_WAIT);
    CHECK_EQ(cxp_behaviour_eval(d, 1, 3, bi, true), CXP_BEHAV_PERIOD);
    /* Bounds 0.8 and 1.1 of N x BI, inclusive. */
    for (unsigned i = 0; i < 6; i++) {
        d[i] = 3 * bi * 8 / 10;
    }
    CHECK_EQ(cxp_behaviour_eval(d, 6, 3, bi, true), CXP_BEHAV_OK);
    d[0] = d[1] = d[2] = d[3] = 3 * bi * 8 / 10 - 1;
    CHECK_EQ(cxp_behaviour_eval(d, 6, 3, bi, true), CXP_BEHAV_PERIOD);
    for (unsigned i = 0; i < 6; i++) {
        d[i] = 3 * bi * 11 / 10;
    }
    CHECK_EQ(cxp_behaviour_eval(d, 6, 3, bi, true), CXP_BEHAV_OK);
    d[0] = d[1] = d[2] = d[3] = 3 * bi * 11 / 10 + 1;
    CHECK_EQ(cxp_behaviour_eval(d, 6, 3, bi, true), CXP_BEHAV_PERIOD);
    /* The scheme still restarting every beacon: the table did not take. */
    for (unsigned i = 0; i < 6; i++) {
        d[i] = bi;
    }
    CHECK_EQ(cxp_behaviour_eval(d, 6, 3, bi, true), CXP_BEHAV_PERIOD);
    /* At N = 4 some restarts come early: the median holds. */
    uint32_t e[] = { 4 * bi, 2 * bi, 4 * bi, 4 * bi, 3 * bi, 4 * bi };
    CHECK_EQ(cxp_behaviour_eval(e, 6, 4, bi, true), CXP_BEHAV_OK);
    CHECK_EQ(cxp_behaviour_eval(d, 6, 0, bi, true), CXP_BEHAV_PERIOD);
    CHECK(strcmp(cxp_behav_name(CXP_BEHAV_BT), "bt") == 0);

    /* Bluetooth: the mean of CXP_BEHAV_BT_S seconds against what the new
     * table should carry. Too few seconds: wait. */
    const unsigned S = CXP_BEHAV_BT_S;
    CHECK_EQ(cxp_behaviour_bt(125 * (S - 1), S - 1, 125000, 125000), CXP_BEHAV_WAIT);
    /* A table-only change at SQ on a dense stream: seconds a few percent
     * below the plan's rate on an unchanged table are the stream, not the
     * table. One second against the one before no longer decides. */
    CHECK_EQ(cxp_behaviour_bt(118 * S, S, 125000, 125000), CXP_BEHAV_OK);
    uint32_t tol_lo = 120u * (100u - CXP_BEHAV_BT_TOL_PCT) * S / 100u; /* at the bound */
    CHECK_EQ(tol_lo * 100u, 120u * (100u - CXP_BEHAV_BT_TOL_PCT) * S);
    CHECK_EQ(cxp_behaviour_bt(tol_lo, S, 120000, 120000), CXP_BEHAV_OK);
    CHECK_EQ(cxp_behaviour_bt(tol_lo - 1, S, 120000, 120000), CXP_BEHAV_BT);
    /* Clearly below the expectation and below what the previous table
     * carried: the table starves Bluetooth. */
    CHECK_EQ(cxp_behaviour_bt(60 * S, S, 125000, 125000), CXP_BEHAV_BT);
    /* Below the expectation but not below the previous table: the capacity
     * in use was high, not the table wrong. */
    CHECK_EQ(cxp_behaviour_bt(100 * S, S, 125000, 105000), CXP_BEHAV_OK);
    /* A level change with the table: no previous figure, the expectation
     * alone (HQ at 187.5 per second). */
    CHECK_EQ(cxp_behaviour_bt(170 * S, S, 187500, 0), CXP_BEHAV_OK);
    CHECK_EQ(cxp_behaviour_bt(150 * S, S, 187500, 0), CXP_BEHAV_BT);
    /* Nothing expected: not judged. */
    CHECK_EQ(cxp_behaviour_bt(0, S, 0, 0), CXP_BEHAV_OK);

    /* The expectation: the plan's rate, or the capacity times the new
     * Bluetooth share when that is less. */
    static cxp_t p;
    cxp_cfg_t cfg = { .mss = 1440, .wnd = 98304, .table_enabled = true, .lead_enabled = true,
                      .stock_wifi_pct = 40, .stock_bt_pct = 60 };
    cxp_init(&p, &cfg);
    p.link.role = COEX_ROLE_MASTER;
    p.link.codec_has_levels = 1;
    p.link.packet_us[0] = 5333;
    p.link.packet_us[1] = 8000;
    p.level_set = true;
    p.level = 1;
    p.cap.c10 = 2213;
    CHECK_EQ(cxp_behaviour_expect_pps_m(&p), 125000); /* stock table: the plan */
    p.table_on = true;
    p.n = 3;
    p.pct = 12;
    CHECK_EQ(cxp_behaviour_expect_pps_m(&p), 125000); /* 88 % of 221.3 carries 125 */
    p.level = 0;
    p.pct = 20;
    CHECK_EQ(cxp_behaviour_expect_pps_m(&p), 177040); /* 80 % of 221.3 is below 187.5 */
    p.link.role = COEX_ROLE_SLAVE;
    CHECK_EQ(cxp_behaviour_expect_pps_m(&p), 187511);
}

static void test_watch(void)
{
    cxp_watch_t w = { 0, 0 };
    /* Outside `window`: never an own buffer, never an unknown table. */
    CHECK_EQ(cxp_watch_step(&w, false, CXP_PTR_NONE), CXP_WATCH_OK);
    CHECK_EQ(cxp_watch_step(&w, false, CXP_PTR_LIB_STREAM), CXP_WATCH_OK);
    CHECK_EQ(cxp_watch_step(&w, false, CXP_PTR_LIB_OTHER), CXP_WATCH_OK);
    CHECK_EQ(cxp_watch_step(&w, false, CXP_PTR_OWN), CXP_WATCH_FAIL);
    CHECK_EQ(cxp_watch_step(&w, false, CXP_PTR_OWN_SPARE), CXP_WATCH_FAIL);
    CHECK_EQ(cxp_watch_step(&w, false, CXP_PTR_UNKNOWN), CXP_WATCH_FAIL);
    /* In `window`. */
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_OWN), CXP_WATCH_OK);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_OWN_SPARE), CXP_WATCH_FAIL);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_UNKNOWN), CXP_WATCH_FAIL);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_NONE), CXP_WATCH_FAIL);
    /* Another library table: tolerated until the policy suspends. */
    w = (cxp_watch_t){ 0, 0 };
    for (unsigned i = 0; i < CXP_OTHER_TABLE_S + 1u; i++) {
        CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_LIB_OTHER), CXP_WATCH_OK);
    }
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_LIB_OTHER), CXP_WATCH_FAIL);
    /* ... and counted afresh after the own table was seen again. */
    w = (cxp_watch_t){ 0, 0 };
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_LIB_OTHER), CXP_WATCH_OK);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_OWN), CXP_WATCH_OK);
    CHECK_EQ(w.other_s, 0);
    /* The streaming table: repaired once, a failure when found again. */
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_LIB_STREAM), CXP_WATCH_REINSTALL);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_OWN), CXP_WATCH_OK);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_LIB_STREAM), CXP_WATCH_REINSTALL);
    CHECK_EQ(cxp_watch_step(&w, true, CXP_PTR_LIB_STREAM), CXP_WATCH_FAIL);
    CHECK(strcmp(cxp_ptr_name(CXP_PTR_OWN_SPARE), "spare") == 0);
}

typedef struct {
    const char *name;
    void (*fn)(void);
} tcase_t;

static const tcase_t cases[] = {
    { "decide_worked_example", test_decide_worked_example },
    { "decide_reasons", test_decide_reasons },
    { "decide_rounding", test_decide_rounding },
    { "decide_unknown", test_decide_unknown },
    { "decide_bi", test_decide_bi },
    { "decide_cover", test_decide_cover },
    { "decide_levels", test_decide_levels },

    { "decide_proven", test_decide_proven },
    { "image", test_image },
    { "selfcheck", test_selfcheck },
    { "cap", test_cap },
    { "cap_rules", test_cap_rules },
    { "cap_fresh", test_cap_fresh },
    { "rate", test_rate },
    { "tap", test_tap },
    { "tcp_parse", test_tcp_parse },
    { "tcp_track", test_tcp_track },
    { "tcp_named_peer", test_tcp_named_peer },
    { "tcp_named_late", test_tcp_named_late },
    { "classify", test_classify },
    { "trace", test_trace },
    { "behaviour", test_behaviour },
    { "watch", test_watch },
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
