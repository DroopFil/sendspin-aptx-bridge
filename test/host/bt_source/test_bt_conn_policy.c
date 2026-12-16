/*
 * Host tests of bt_source's link policy (components/bt_source/bt_conn_policy.c):
 * the role decisions (every condition of "allowed", the loop limits), the
 * page schedule (length pattern, back-off ceilings,
 * deferral and its bound), page scan, the slots of a media packet and the
 * speaker's record. One executable, one test per argument.
 */

#include <string.h>

#include "bt_conn_policy.h"
#include "check.h"

#define S 1000u
#define MIN (60u * S)

static const uint8_t A1[6] = { 1, 2, 3, 4, 5, 6 };

/* --- Bluetooth short --------------------------------------------------------------- */

static void test_short_seconds(void)
{
    bcp_short_t s;
    bcp_short_reset(&s);
    uint32_t pk = 0, rf = 0, t = 0;
    CHECK(!bcp_short_feed(&s, t, pk, rf));               /* first sample: reference only */
    /* refused in two of five seconds, each below 5 %: not short */
    pk += 200; rf += 1; t += S; CHECK(!bcp_short_feed(&s, t, pk, rf));
    pk += 200;          t += S; CHECK(!bcp_short_feed(&s, t, pk, rf));
    pk += 200; rf += 1; t += S; CHECK(!bcp_short_feed(&s, t, pk, rf));
    CHECK_EQ(bcp_short_ms(&s, t), 0);
    /* the third such second within five: short */
    pk += 200; rf += 1; t += S; CHECK(bcp_short_feed(&s, t, pk, rf));
    uint32_t since = t;
    for (int i = 0; i < 10; i++) {
        pk += 200; rf += 1; t += S;
        CHECK(bcp_short_feed(&s, t, pk, rf));
    }
    CHECK_EQ(bcp_short_ms(&s, t), t - since);
    /* clean seconds: the window empties after three of them */
    pk += 200; t += S; CHECK(bcp_short_feed(&s, t, pk, rf));
    pk += 200; t += S; CHECK(bcp_short_feed(&s, t, pk, rf));
    pk += 200; t += S; CHECK(!bcp_short_feed(&s, t, pk, rf));
    CHECK_EQ(bcp_short_ms(&s, t), 0);
}

static void test_short_share(void)
{
    bcp_short_t s;
    bcp_short_reset(&s);
    uint32_t pk = 0xfffffff0u, rf = 0xfffffffeu, t = 0;  /* counters wrap */
    bcp_short_feed(&s, t, pk, rf);
    /* 10 refused of 200 packets is exactly 5 %: not more than it */
    pk += 200; rf += 10; t += S; CHECK(!bcp_short_feed(&s, t, pk, rf));
    /* 11 of 200: short at once */
    pk += 200; rf += 11; t += S; CHECK(bcp_short_feed(&s, t, pk, rf));
    CHECK_EQ(bcp_short_ms(&s, t), 0);
    pk += 200; t += S; CHECK(!bcp_short_feed(&s, t, pk, rf));
    /* refused with no packet accepted at all */
    rf += 1; t += S; CHECK(bcp_short_feed(&s, t, pk, rf));
}

/* --- Role ------------------------------------------------------------------------------ */

static void step(bcp_role_t *r, uint32_t t, uint8_t role, bool streaming, uint32_t short_ms, uint8_t rec,
                 bcp_role_out_t *o)
{
    bcp_role_step(r, t, role, streaming, short_ms, rec, o);
}

static void test_role_master_releases(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 1000, true, BCP_OUTCOME_UNTRIED));
    step(&r, 1100, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.hold && !o.reconnect);
    /* the switch the stack asked for succeeds within the wait */
    step(&r, 1900, BCP_ROLE_MASTER, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect && o.outcome == BCP_OUTCOME_UNTRIED);
    /* later, the link master and a stream running: nothing to do */
    step(&r, 9000, BCP_ROLE_MASTER, true, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect);
}

static void test_role_slave_reconnects(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 1000, true, 0));
    step(&r, 2499, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.hold && !o.reconnect);
    step(&r, 2500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.hold && o.reconnect);
    /* one per link: no second reconnect while the link goes down */
    step(&r, 2600, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.hold && !o.reconnect);
    bcp_role_link_down(&r);
    step(&r, 2700, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect);
}

static void test_role_unknown_releases(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 0, true, 0));
    step(&r, 2000, BCP_ROLE_UNKNOWN, false, 0, 0, &o);
    CHECK(o.hold && !o.reconnect);
    step(&r, 2999, BCP_ROLE_UNKNOWN, false, 0, 0, &o);
    CHECK(o.hold);
    step(&r, 3000, BCP_ROLE_UNKNOWN, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect);
    /* it turns out slave later, with no stream: the kept link is reconnected */
    step(&r, 4000, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect && o.hold);
}

static void test_role_not_allowed(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    /* setting: ask only */
    bcp_role_init(&r, false);
    CHECK(!bcp_role_link_up(&r, 0, true, 0));
    step(&r, 2000, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect);
    step(&r, 60000, BCP_ROLE_SLAVE, true, 20000, 0, &o);
    CHECK(!o.hold && !o.reconnect);
    /* the record says paging did not give master */
    bcp_role_init(&r, true);
    CHECK(!bcp_role_link_up(&r, 0, true, BCP_OUTCOME_NO));
    step(&r, 2000, BCP_ROLE_SLAVE, false, 0, BCP_OUTCOME_NO, &o);
    CHECK(!o.hold && !o.reconnect);
    /* a record that says it did is no obstacle */
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 0, true, BCP_OUTCOME_MASTER));
    step(&r, 2000, BCP_ROLE_SLAVE, false, 0, BCP_OUTCOME_MASTER, &o);
    CHECK(o.reconnect);
    /* switched off while holding: released */
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 0, true, 0));
    bcp_role_set_enabled(&r, false);
    step(&r, 500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect);
}

static void test_role_outgoing(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    /* a link the bridge paged is never held or reconnected */
    CHECK(!bcp_role_link_up(&r, 0, false, 0));
    step(&r, 2000, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect && o.outcome == BCP_OUTCOME_UNTRIED);
    step(&r, 60000, BCP_ROLE_SLAVE, true, 30000, 0, &o);
    CHECK(!o.hold && !o.reconnect);
}

/* Reconnect one link the speaker opened at t; returns the time after the reconnect. */
static uint32_t reconnect_once(bcp_role_t *r, uint32_t t)
{
    bcp_role_out_t o;
    CHECK(bcp_role_link_up(r, t, true, 0));
    step(r, t + BCP_ROLE_CHECK_MS, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect);
    bcp_role_link_down(r);
    bcp_role_page_failed(r);
    return t + BCP_ROLE_CHECK_MS;
}

static void test_role_quota(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    uint32_t t = reconnect_once(&r, 0);
    t = reconnect_once(&r, t + 60 * S);
    /* a third within ten minutes: the link is neither held nor reconnected */
    CHECK(!bcp_role_link_up(&r, t + 60 * S, true, 0));
    step(&r, t + 60 * S + 2 * S, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(!o.hold && !o.reconnect);
    /* the kept link: once the first reconnect is ten minutes old, allowed again (no stream) */
    step(&r, BCP_ROLE_CHECK_MS + 10 * MIN - 1, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(!o.reconnect);
    step(&r, BCP_ROLE_CHECK_MS + 10 * MIN, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect);
    /* another target starts the count again */
    bcp_role_init(&r, true);
    t = reconnect_once(&r, 0);
    t = reconnect_once(&r, t);
    CHECK(!bcp_role_quota(&r, t, 0));
    bcp_role_new_sink(&r);
    CHECK(bcp_role_quota(&r, t, 0));
    /* counted across a clock wrap */
    bcp_role_init(&r, true);
    t = reconnect_once(&r, 0xffffff00u);
    t = reconnect_once(&r, t + 1000);
    CHECK(!bcp_role_quota(&r, t + 1000, 0));
    CHECK(bcp_role_quota(&r, 0xffffff00u + BCP_ROLE_CHECK_MS + BCP_ROLE_WINDOW_MS, 0));
}

static void test_role_streaming(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    /* a link with the quota used up starts as slave; later the quota is back */
    r.recon_n = 2;
    r.recon_ms[0] = 0;
    r.recon_ms[1] = 0;
    CHECK(!bcp_role_link_up(&r, 1000, true, 0));
    step(&r, 2600, BCP_ROLE_SLAVE, true, 0, 0, &o);
    CHECK(!o.reconnect && !o.hold);
    uint32_t t = 10 * MIN + 5 * S;
    /* clean playback: left alone */
    step(&r, t, BCP_ROLE_SLAVE, true, 0, 0, &o);
    CHECK(!o.reconnect && !o.hold);
    step(&r, t, BCP_ROLE_SLAVE, true, BCP_ROLE_SHORT_MS - 1, 0, &o);
    CHECK(!o.reconnect);
    /* short for ten seconds: the reconnect is the repair */
    step(&r, t, BCP_ROLE_SLAVE, true, BCP_ROLE_SHORT_MS, 0, &o);
    CHECK(o.reconnect && o.hold);

    /* the same, but the stream stops: reconnected then */
    bcp_role_init(&r, true);
    r.recon_n = 2;
    CHECK(!bcp_role_link_up(&r, 1000, true, 0));
    step(&r, t, BCP_ROLE_SLAVE, true, 0, 0, &o);
    CHECK(!o.reconnect);
    step(&r, t + S, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect);
    /* a master link is never reconnected, however short */
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 0, true, 0));
    step(&r, 500, BCP_ROLE_MASTER, false, 0, 0, &o);
    step(&r, 60 * S, BCP_ROLE_MASTER, true, 30 * S, 0, &o);
    CHECK(!o.reconnect && !o.hold);
}

static void test_role_outcome(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 0, true, 0));
    step(&r, 1500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect);
    bcp_role_link_down(&r);
    /* the page's link comes up as master: noted once */
    CHECK(!bcp_role_link_up(&r, 3000, false, 0));
    step(&r, 3100, BCP_ROLE_MASTER, false, 0, 0, &o);
    CHECK_EQ(o.outcome, BCP_OUTCOME_UNTRIED);
    step(&r, 4500, BCP_ROLE_MASTER, false, 0, 0, &o);
    CHECK_EQ(o.outcome, BCP_OUTCOME_MASTER);
    CHECK(!o.hold && !o.reconnect);
    step(&r, 5500, BCP_ROLE_MASTER, false, 0, 0, &o);
    CHECK_EQ(o.outcome, BCP_OUTCOME_UNTRIED);

    /* slave again: "no", and the link is kept */
    bcp_role_init(&r, true);
    CHECK(bcp_role_link_up(&r, 0, true, 0));
    step(&r, 1500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    bcp_role_link_down(&r);
    bcp_role_link_up(&r, 3000, false, 0);
    step(&r, 4500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK_EQ(o.outcome, BCP_OUTCOME_NO);
    CHECK(!o.reconnect && !o.hold);
    step(&r, 60 * S, BCP_ROLE_SLAVE, true, 30 * S, 0, &o);
    CHECK(!o.reconnect && o.outcome == BCP_OUTCOME_UNTRIED);
    /* role never known: no outcome */
    bcp_role_init(&r, true);
    bcp_role_link_up(&r, 0, true, 0);
    step(&r, 1500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    bcp_role_link_down(&r);
    bcp_role_link_up(&r, 3000, false, 0);
    step(&r, 6000, BCP_ROLE_UNKNOWN, false, 0, 0, &o);
    step(&r, 7000, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK_EQ(o.outcome, BCP_OUTCOME_UNTRIED);
}

static void test_role_page_failed(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    bcp_role_link_up(&r, 0, true, 0);
    step(&r, 1500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect);
    bcp_role_link_down(&r);
    bcp_role_page_failed(&r);
    /* the connection manager's later page is an ordinary one */
    bcp_role_link_up(&r, 60 * S, false, 0);
    step(&r, 62 * S, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK_EQ(o.outcome, BCP_OUTCOME_UNTRIED);
    /* the speaker opens a link while the page is pending: that link is the speaker's */
    bcp_role_init(&r, true);
    bcp_role_link_up(&r, 0, true, 0);
    step(&r, 1500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    bcp_role_link_down(&r);
    CHECK(bcp_role_link_up(&r, 2000, true, 0));
    step(&r, 3500, BCP_ROLE_SLAVE, false, 0, 0, &o);
    CHECK(o.reconnect && o.outcome == BCP_OUTCOME_UNTRIED);
}

/* The page of a role reconnect waits for the speaker's ACL link to go
 * down, in short steps, at most BCP_ROLE_ACL_WAIT_MS; then it pages anyway,
 * noted as late. Its page does not let the speaker switch the role at the
 * connection; other pages do as before. */
static void test_role_page_wait(void)
{
    bool late = true;
    CHECK_EQ(bcp_role_page_wait(false, 1000, 1000, &late), 0);
    CHECK(!late);
    CHECK_EQ(bcp_role_page_wait(true, 1000, 1000, &late), BCP_ROLE_ACL_POLL_MS);
    CHECK(!late);
    CHECK_EQ(bcp_role_page_wait(true, 1000 + BCP_ROLE_ACL_WAIT_MS - 30, 1000, &late), 30);
    CHECK(!late);
    CHECK_EQ(bcp_role_page_wait(true, 1000 + BCP_ROLE_ACL_WAIT_MS, 1000, &late), 0);
    CHECK(late);
    /* the link down within the wait: page at once */
    CHECK_EQ(bcp_role_page_wait(false, 3000, 1000, &late), 0);
    CHECK(!late);
    /* across the wrap of the millisecond clock */
    CHECK_EQ(bcp_role_page_wait(true, 50, 0xffffff00u, &late), BCP_ROLE_ACL_POLL_MS);
    CHECK(!late);
    CHECK(!bcp_page_allow_switch(true));
    CHECK(bcp_page_allow_switch(false));
}

/* The record's role part: one page that ended as slave
 * does not stop the role reconnects for good; a link where the bridge is
 * master, a number of later links, or `bt role forget` lift "no". */
static void test_role_record(void)
{
    bcp_record_t r;
    bcp_record_clear(&r, A1);
    /* One slave page: still untried, one more try left. */
    CHECK(bcp_record_role(&r, BCP_REC_PAGE_SLAVE));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_UNTRIED);
    CHECK_EQ(r.role_fails, 1);
    /* A second one: "no". */
    CHECK(bcp_record_role(&r, BCP_REC_PAGE_SLAVE));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_NO);
    /* Retried after a number of links, with one try. */
    for (unsigned i = 1; i < BCP_ROLE_RETRY_LINKS; i++) {
        CHECK(bcp_record_role(&r, BCP_REC_LINK_UP));
        CHECK_EQ(r.role_outcome, BCP_OUTCOME_NO);
    }
    CHECK(bcp_record_role(&r, BCP_REC_LINK_UP));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_UNTRIED);
    CHECK_EQ(r.role_wait, 0);
    CHECK(bcp_record_role(&r, BCP_REC_PAGE_SLAVE));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_NO);
    /* Links do not count while the outcome is not "no": nothing to write. */
    bcp_record_t u;
    bcp_record_clear(&u, A1);
    CHECK(!bcp_record_role(&u, BCP_REC_LINK_UP));
    /* A link where the bridge is master lifts it, for one try. */
    CHECK(bcp_record_role(&r, BCP_REC_LINK_MASTER));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_UNTRIED);
    CHECK_EQ(r.role_fails, BCP_ROLE_NO_FAILS - 1u);
    CHECK_EQ(r.role_wait, 0);
    CHECK(!bcp_record_role(&r, BCP_REC_LINK_MASTER));
    /* Only a role reconnect page that gave master clears the count. */
    CHECK(bcp_record_role(&r, BCP_REC_PAGE_MASTER));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_MASTER);
    CHECK_EQ(r.role_fails, 0);
    /* So does the console. */
    bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
    bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_NO);
    CHECK(bcp_record_role(&r, BCP_REC_FORGET));
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_UNTRIED);
    CHECK_EQ(r.role_fails, 0);
    CHECK_EQ(r.role_wait, 0);
    /* The quota follows the record. */
    bcp_role_t q;
    bcp_role_init(&q, true);
    CHECK(bcp_role_quota(&q, 0, r.role_outcome));
    /* The counters survive the blob. */
    bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
    bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
    bcp_record_role(&r, BCP_REC_LINK_UP);
    uint8_t b[BCP_RECORD_LEN];
    bcp_record_pack(&r, b);
    bcp_record_t back;
    CHECK(bcp_record_unpack(b, sizeof(b), &back));
    CHECK(bcp_record_equal(&r, &back));
    CHECK_EQ(back.role_wait, 1);
    CHECK_EQ(back.role_fails, BCP_ROLE_NO_FAILS);
}

/* A speaker that gives master when the bridge pages it, but whose own
 * connection wins the race against a role reconnect page: the bridge's
 * ordinary master links in between do not clear the count of slave pages,
 * so "no" is reached and the role reconnects stop. */
static void test_role_link_master_interleaved(void)
{
    bcp_record_t r;
    bcp_record_clear(&r, A1);
    unsigned pages = 0;
    for (unsigned link = 0; link < 59; link++) {
        bcp_record_role(&r, BCP_REC_LINK_UP);
        if (link % 3 == 2) {
            /* paged by the bridge: master */
            bcp_record_role(&r, BCP_REC_LINK_MASTER);
        } else if (r.role_outcome != BCP_OUTCOME_NO) {
            /* opened by the speaker, slave: a role reconnect page, slave */
            pages++;
            bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
        }
    }
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_NO);
    /* Two pages, then each master link of the bridge allows one more. */
    CHECK(pages <= BCP_ROLE_NO_FAILS + 20u);
    CHECK(pages < 40u);
    /* Below "no", a master link leaves the count. */
    bcp_record_clear(&r, A1);
    bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
    CHECK(!bcp_record_role(&r, BCP_REC_LINK_MASTER));
    CHECK_EQ(r.role_fails, 1);
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_UNTRIED);
    bcp_record_role(&r, BCP_REC_PAGE_SLAVE);
    CHECK_EQ(r.role_outcome, BCP_OUTCOME_NO);
}

/* Any link where the role is master after the check time says so, once. */
static void test_role_link_master(void)
{
    bcp_role_t r;
    bcp_role_out_t o;
    bcp_role_init(&r, true);
    bcp_role_link_up(&r, 0, false, BCP_OUTCOME_NO);
    step(&r, 500, BCP_ROLE_MASTER, false, 0, BCP_OUTCOME_NO, &o);
    CHECK(!o.link_master);
    step(&r, 1500, BCP_ROLE_MASTER, false, 0, BCP_OUTCOME_NO, &o);
    CHECK(o.link_master);
    step(&r, 2500, BCP_ROLE_MASTER, false, 0, BCP_OUTCOME_NO, &o);
    CHECK(!o.link_master);
    /* an incoming link that is slave: no */
    bcp_role_init(&r, true);
    bcp_role_link_up(&r, 0, true, BCP_OUTCOME_NO);
    step(&r, 1500, BCP_ROLE_SLAVE, false, 0, BCP_OUTCOME_NO, &o);
    CHECK(!o.link_master && !o.reconnect);
    /* an incoming one that is master: yes */
    bcp_role_init(&r, true);
    bcp_role_link_up(&r, 0, true, BCP_OUTCOME_UNTRIED);
    step(&r, 1600, BCP_ROLE_MASTER, false, 0, BCP_OUTCOME_UNTRIED, &o);
    CHECK(o.link_master);
}

/* --- Paging -------------------------------------------------------------------------- */

static void test_page_length(void)
{
    bcp_page_t p;
    bcp_page_init(&p, 0);
    static const bool want[] = { true, true, true, false, false, false, true, false, false, false, true, false };
    for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        CHECK_EQ(bcp_page_full(&p), want[i]);
        bcp_page_attempt(&p);
    }
    /* a sign of the speaker: full pages again */
    bcp_page_sink_seen(&p, 1000);
    CHECK(bcp_page_full(&p));
    CHECK_EQ(bcp_page_timeout(0x2000, true), 0x2000);
    CHECK_EQ(bcp_page_timeout(0x2000, false), 0x1000);
    CHECK_EQ(bcp_page_timeout(0x20, false), 0x16);
}

static void test_page_backoff(void)
{
    bcp_page_t p;
    bcp_page_init(&p, 5000);
    CHECK_EQ(bcp_backoff_max_ms(&p, 5000), BCP_BACKOFF_MAX_MS);
    CHECK_EQ(bcp_backoff_max_ms(&p, 5000 + 5 * MIN - 1), BCP_BACKOFF_MAX_MS);
    CHECK_EQ(bcp_backoff_max_ms(&p, 5000 + 5 * MIN), BCP_BACKOFF_MAX2_MS);
    CHECK_EQ(bcp_backoff_max_ms(&p, 5000 + 30 * MIN - 1), BCP_BACKOFF_MAX2_MS);
    CHECK_EQ(bcp_backoff_max_ms(&p, 5000 + 30 * MIN), BCP_BACKOFF_MAX3_MS);
    bcp_page_sink_seen(&p, 5000 + 40 * MIN);
    CHECK_EQ(bcp_backoff_max_ms(&p, 5000 + 41 * MIN), BCP_BACKOFF_MAX_MS);
    /* long-run duty below 5 %: half pages of the default timeout between 120 s waits */
    uint32_t half_ms = (uint32_t)bcp_page_timeout(0x2000, false) * 625u / 1000u;
    CHECK(half_ms * 100u < 5u * (BCP_BACKOFF_MAX3_MS + half_ms));
    /* across a clock wrap */
    bcp_page_init(&p, 0xfffff000u);
    CHECK_EQ(bcp_backoff_max_ms(&p, 0xfffff000u + 6 * MIN), BCP_BACKOFF_MAX2_MS);
}

static void test_page_gate(void)
{
    bcp_page_t p;
    bcp_page_init(&p, 0);
    CHECK_EQ(bcp_page_gate(&p, 1000, 0), 0);
    CHECK_EQ(bcp_page_gate(&p, 1000, 4000), 4000);
    CHECK_EQ(bcp_page_gate(&p, 5000, 9000), 9000);
    /* 14 s deferred: only one second is left */
    CHECK_EQ(bcp_page_gate(&p, 15000, 9000), 1000);
    CHECK_EQ(bcp_page_gate(&p, 16000, 9000), 0);
    /* the page went; a new deferral counts from zero */
    bcp_page_attempt(&p);
    CHECK_EQ(bcp_page_gate(&p, 20000, 3000), 3000);
    CHECK_EQ(bcp_page_gate(&p, 23000, 0), 0);
    CHECK_EQ(bcp_page_gate(&p, 30000, 2000), 2000);
    CHECK_EQ(bcp_page_gate(&p, 32000, 20000), 13000);
}

static void test_page_scan(void)
{
    CHECK(bcp_page_scan_off(true, true, false));
    CHECK(!bcp_page_scan_off(false, true, false));   /* back-off wait, no target known */
    CHECK(!bcp_page_scan_off(true, false, false));   /* setting ask or any */
    CHECK(!bcp_page_scan_off(true, true, true));     /* pairing window */
}

/* --- Radio facts ------------------------------------------------------------------------- */

static void test_slots(void)
{
    const uint32_t hdr = BCP_RTP_HDR + BCP_L2CAP_HDR;
    /* LDAC HQ, two frames: 1 + 660 octets of payload on a 2 Mbit/s link */
    CHECK_EQ(bcp_exchange_slots(661 + hdr, 679), 6);
    /* the same on a 3 Mbit/s link fits a 3-DH5; three HQ frames do too */
    CHECK_EQ(bcp_exchange_slots(661 + hdr, 1021), 6);
    CHECK_EQ(bcp_exchange_slots(991 + hdr, 1021), 6);
    /* small packets: 3-slot and 1-slot types of the same family */
    CHECK_EQ(bcp_exchange_slots(300, 679), 4);
    CHECK_EQ(bcp_exchange_slots(367, 679), 4);
    CHECK_EQ(bcp_exchange_slots(368, 679), 6);
    CHECK_EQ(bcp_exchange_slots(50, 679), 2);
    CHECK_EQ(bcp_exchange_slots(500, 1021), 4);
    /* 3-slot types only: a packet larger than one is sent in two */
    CHECK_EQ(bcp_exchange_slots(677, 367), 8);
    CHECK_EQ(bcp_exchange_slots(300, 367), 4);
    /* basic rate */
    CHECK_EQ(bcp_exchange_slots(300, 339), 6);
    CHECK_EQ(bcp_exchange_slots(100, 339), 4);
    CHECK_EQ(bcp_exchange_slots(200, 224), 6);
    /* unknown */
    CHECK_EQ(bcp_exchange_slots(677, 0), 6);
    CHECK_EQ(bcp_exchange_slots(0, 679), 6);
    CHECK_EQ(bcp_exchange_slots(677, 10), 6);
    /* a size between the types: the largest type below it */
    CHECK_EQ(bcp_exchange_slots(600, 700), 6);
}

/* --- Record ---------------------------------------------------------------------------------- */

static void test_record(void)
{
    bcp_record_t r, q;
    bcp_record_clear(&r, A1);
    CHECK_EQ(r.level, 0xff);
    CHECK(memcmp(r.addr, A1, 6) == 0);
    r.cap_c10 = 2220;
    r.cap_exact = true;
    r.level = 0;
    r.mode = 1;
    r.period = 3;
    r.role_outcome = BCP_OUTCOME_MASTER;
    r.rate_hz = 48000;
    r.gap_max_us = 45000;
    r.top_fails = 2;
    uint8_t b[BCP_RECORD_LEN];
    bcp_record_pack(&r, b);
    CHECK_EQ(b[0], BCP_RECORD_VERSION);
    CHECK_EQ(b[24], 2);
    CHECK_EQ(b[8], 2220 & 0xff);
    CHECK_EQ(b[9], 2220 >> 8);
    CHECK(bcp_record_unpack(b, sizeof(b), &q));
    CHECK(bcp_record_equal(&r, &q));
    CHECK_EQ(q.rate_hz, 48000);
    CHECK_EQ(q.gap_max_us, 45000);
    CHECK(q.cap_exact);
    q.period = 4;
    CHECK(!bcp_record_equal(&r, &q));
    CHECK_EQ(q.top_fails, 2);
    /* A version 1 record (no failure count): read, the count 0. */
    b[0] = 1;
    CHECK(bcp_record_unpack(b, BCP_RECORD_LEN_V1, &q));
    CHECK_EQ(q.top_fails, 0);
    CHECK_EQ(q.cap_c10, 2220);
    CHECK(!bcp_record_unpack(b, sizeof(b), &q)); /* version 1 with the length of 2 */
    /* wrong version or length: cleared */
    b[0] = 3;
    CHECK(!bcp_record_unpack(b, sizeof(b), &q));
    CHECK_EQ(q.level, 0xff);
    CHECK_EQ(q.cap_c10, 0);
    b[0] = BCP_RECORD_VERSION;
    CHECK(!bcp_record_unpack(b, sizeof(b) - 1, &q));
    CHECK(!bcp_record_unpack(NULL, sizeof(b), &q));
    /* an outcome value this build does not know reads as untried */
    b[13] = 7;
    CHECK(bcp_record_unpack(b, sizeof(b), &q));
    CHECK_EQ(q.role_outcome, BCP_OUTCOME_UNTRIED);
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        { "short_seconds", test_short_seconds },
        { "short_share", test_short_share },
        { "role_master_releases", test_role_master_releases },
        { "role_slave_reconnects", test_role_slave_reconnects },
        { "role_unknown_releases", test_role_unknown_releases },
        { "role_not_allowed", test_role_not_allowed },
        { "role_outgoing", test_role_outgoing },
        { "role_quota", test_role_quota },
        { "role_streaming", test_role_streaming },
        { "role_outcome", test_role_outcome },
        { "role_page_failed", test_role_page_failed },
        { "role_record", test_role_record },
        { "role_page_wait", test_role_page_wait },
        { "role_link_master", test_role_link_master },
        { "role_link_master_interleaved", test_role_link_master_interleaved },
        { "page_length", test_page_length },
        { "page_backoff", test_page_backoff },
        { "page_gate", test_page_gate },
        { "page_scan", test_page_scan },
        { "slots", test_slots },
        { "record", test_record },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            char name[64];
            snprintf(name, sizeof(name), "bt_source.%s", argv[1]);
            return check_result(name);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
