/*
 * panic_note.net_watch.*: the network part of the lock-up watch, one step
 * per simulated second. A scripted world supplies the station's address,
 * received and failed frame counters, the own access point and updates; the
 * test carries out the actions (a driver restart may bring the network
 * back; a restart starts a new boot with the persistent count increased).
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "net_watch.h"

typedef struct {
    nw_watch_t w;
    nw_in_t in;
    uint32_t row;            /* persistent restarts in a row */
    unsigned wifi_restarts, restarts, boots;
    uint32_t last_restart_uptime;
} sim_t;

static void boot(sim_t *s)
{
    nw_init(&s->w, 0);
    s->in.uptime_s = 0;
    s->in.has_addr = false;
    s->boots++;
}

/* One second; `net`: the network delivers frames this second. */
static nw_action_t tick(sim_t *s, bool net, bool tx_fails)
{
    s->in.uptime_s++;
    s->in.has_addr = net;   /* the link comes and goes with its address */
    if (net) {
        s->in.rx += 3;
    }
    if (tx_fails) {
        s->in.tx_fail++;
    }
    nw_action_t a = nw_step(&s->w, &s->in, &s->row);
    if (a == NW_ACT_WIFI_RESTART) {
        s->wifi_restarts++;
        s->in.has_addr = false;
    } else if (a == NW_ACT_RESTART) {
        s->restarts++;
        s->last_restart_uptime = s->in.uptime_s;
        s->row++;
        boot(s);
    }
    return a;
}

static void run(sim_t *s, unsigned secs, bool net, bool tx_fails)
{
    for (unsigned i = 0; i < secs; i++) {
        (void)tick(s, net, tx_fails);
    }
}

static sim_t fresh(void)
{
    sim_t s;
    memset(&s, 0, sizeof(s));
    s.in.configured = true;
    boot(&s);
    s.boots = 0;
    return s;
}

static void t_healthy(void)
{
    sim_t s = fresh();
    run(&s, 24 * 3600, true, false);
    CHECK_EQ(s.wifi_restarts, 0);
    CHECK_EQ(s.restarts, 0);
}

static void t_down_at_boot(void)
{
    /* No network from the start: one driver restart, then restarts spaced by the growing interval. */
    sim_t s = fresh();
    run(&s, NW_NOADDR_LIMIT_S - 1, false, false);
    CHECK_EQ(s.wifi_restarts, 0);
    run(&s, 1, false, false);
    CHECK_EQ(s.wifi_restarts, 1);
    run(&s, NW_BACKOFF_BASE_S, false, false);
    CHECK_EQ(s.restarts, 1);
    CHECK(s.last_restart_uptime >= NW_BACKOFF_BASE_S);
    CHECK_EQ(s.w.last_cause, NW_CAUSE_NOADDR);
}

static void t_lost_mid_stream(void)
{
    /* Network for an hour, then gone; the driver restart brings it back: no restart. */
    sim_t s = fresh();
    run(&s, 3600, true, false);
    run(&s, NW_NOADDR_LIMIT_S + 5, false, true);
    CHECK_EQ(s.wifi_restarts, 1);
    CHECK_EQ(s.w.last_cause, NW_CAUSE_NOADDR);
    run(&s, 3600, true, false);
    CHECK_EQ(s.restarts, 0);
    CHECK_EQ(s.w.st, NW_ST_OK);

    /* Address kept, frames stop, own transmissions fail: "silent". */
    sim_t t = fresh();
    run(&t, 3600, true, false);
    for (unsigned i = 0; i < NW_SILENT_LIMIT_S + 2; i++) {
        t.in.uptime_s++;
        t.in.tx_fail++;
        (void)nw_step(&t.w, &t.in, &t.row);   /* address stays */
    }
    CHECK_EQ(t.w.last_cause, NW_CAUSE_SILENT);
    CHECK(t.w.st == NW_ST_RECOVERING);
    run(&t, NW_RECOVER_S + 2, false, true);
    CHECK_EQ(t.restarts, 1);   /* uptime > first spacing: recorded restart */
}

static void t_ap_away_for_hours(void)
{
    /* Ten hours without the access point: restarts never closer than the growing interval, bounded. */
    sim_t s = fresh();
    uint32_t total = 0, prev_gap_ok = 1;
    unsigned restarts_before = 0;
    while (total < 10 * 3600) {
        uint32_t row = s.row;
        (void)tick(&s, false, false);
        total++;
        if (s.restarts != restarts_before) {
            restarts_before = s.restarts;
            if (s.last_restart_uptime < nw_backoff_s(row)) {
                prev_gap_ok = 0;
            }
        }
    }
    CHECK(prev_gap_ok);
    CHECK(s.restarts >= 3 && s.restarts <= 8);
    CHECK_EQ(nw_backoff_s(100), NW_BACKOFF_MAX_S);
    /* Access point back: network again, and after the stable time the count clears. */
    run(&s, NW_STABLE_S + 2, true, false);
    CHECK_EQ(s.row, 0);
}

static void t_flapping(void)
{
    /* Network for a minute, gone for two, over and over: never long enough to act. */
    sim_t s = fresh();
    for (int i = 0; i < 200; i++) {
        run(&s, 60, true, false);
        run(&s, NW_NOADDR_LIMIT_S - 30, false, false);
    }
    CHECK_EQ(s.wifi_restarts, 0);
    CHECK_EQ(s.restarts, 0);
    /* Longer gaps: driver restarts that help each time, no restart. */
    for (int i = 0; i < 20; i++) {
        run(&s, 60, true, false);
        run(&s, NW_NOADDR_LIMIT_S + 10, false, false);
    }
    CHECK(s.wifi_restarts >= 19);
    CHECK_EQ(s.restarts, 0);
}

static void t_quiet_link(void)
{
    /* Address, no frames for an hour, but nothing fails: a quiet network, not a dead one. */
    sim_t s = fresh();
    run(&s, 600, true, false);
    for (unsigned i = 0; i < 3600; i++) {
        s.in.uptime_s++;
        (void)nw_step(&s.w, &s.in, &s.row);
    }
    CHECK_EQ(s.wifi_restarts, 0);
    CHECK_EQ(s.restarts, 0);
}

static void t_held(void)
{
    /* Own access point serving a client, or an update: nothing at all. */
    sim_t s = fresh();
    s.in.ap_up = true;
    s.in.ap_clients = true;
    run(&s, 5 * 3600, false, false);
    CHECK_EQ(s.wifi_restarts, 0);
    CHECK_EQ(s.restarts, 0);
    s.in.ap_clients = false;
    s.in.update = true;
    run(&s, 3600, false, false);
    CHECK_EQ(s.restarts, 0);
    /* Own access point up without a client: no driver restart (it would drop the access point), restart spaced. */
    s.in.update = false;
    run(&s, NW_BACKOFF_BASE_S + 5, false, false);
    CHECK_EQ(s.wifi_restarts, 0);
    CHECK_EQ(s.restarts, 1);
}

static void t_unconfigured(void)
{
    sim_t s = fresh();
    s.in.configured = false;
    run(&s, 24 * 3600, false, false);
    CHECK_EQ(s.wifi_restarts, 0);
    CHECK_EQ(s.restarts, 0);
}

static void t_backoff(void)
{
    CHECK_EQ(nw_backoff_s(0), NW_BACKOFF_BASE_S);
    CHECK_EQ(nw_backoff_s(1), 2 * NW_BACKOFF_BASE_S);
    CHECK_EQ(nw_backoff_s(10), NW_BACKOFF_MAX_S);
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } T[] = {
        { "healthy", t_healthy }, { "down_at_boot", t_down_at_boot }, { "lost_mid_stream", t_lost_mid_stream },
        { "ap_away_for_hours", t_ap_away_for_hours }, { "flapping", t_flapping }, { "quiet_link", t_quiet_link },
        { "held", t_held }, { "unconfigured", t_unconfigured }, { "backoff", t_backoff },
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        if (argc < 2 || strcmp(argv[1], T[i].name) == 0) {
            T[i].fn();
        }
    }
    return check_result("panic_note.net_watch");
}
