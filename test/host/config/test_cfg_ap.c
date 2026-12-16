/*
 * The set-up access point rule (components/config/cfg_ap_rule.c): when it
 * starts, stops and returns, over simulated time in steps of one second.
 */

#include <stdio.h>
#include <string.h>

#include "cfg_ap.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail = 1; } } while (0)

/* A device: the rule's actions are applied to ap_on. */
typedef struct {
    cfg_ap_state_t st;
    cfg_ap_in_t in;
    cfg_ap_why_t why;
} dev_t;

static cfg_ap_action_t tick(dev_t *d)
{
    cfg_ap_action_t a = cfg_ap_step(&d->st, &d->in, CFG_AP_TICK_MS, &d->why);
    if (a == CFG_AP_START) {
        d->in.ap_on = true;
    } else if (a == CFG_AP_STOP) {
        d->in.ap_on = false;
        d->in.clients = 0;
    }
    return a;
}

/* Runs n seconds; returns the second (1-based) of the first action, 0 if none. */
static unsigned run(dev_t *d, unsigned n, cfg_ap_action_t *first)
{
    for (unsigned i = 1; i <= n; i++) {
        cfg_ap_action_t a = tick(d);
        if (a != CFG_AP_KEEP) {
            if (first) {
                *first = a;
            }
            return i;
        }
    }
    return 0;
}

static void dev_init(dev_t *d)
{
    memset(d, 0, sizeof(*d));
    cfg_ap_init(&d->st);
}

static void test_new_module(void)
{
    /* No credentials: up at once, stays up with or without clients. */
    dev_t d;
    dev_init(&d);
    cfg_ap_action_t a = CFG_AP_KEEP;
    CHECK(run(&d, 1, &a) == 1 && a == CFG_AP_START && d.why == CFG_AP_WHY_UNCONFIGURED);
    CHECK(run(&d, 600, NULL) == 0);
    d.in.clients = 1;
    CHECK(run(&d, 600, NULL) == 0);
    /* Credentials entered, station gets an address with the client still on:
     * the access point stays for the linger time, then goes. */
    d.in.configured = true;
    CHECK(run(&d, 30, NULL) == 0);
    d.in.sta_ready = true;
    unsigned t = run(&d, 1000, &a);
    CHECK(a == CFG_AP_STOP && d.why == CFG_AP_WHY_STATION_UP);
    CHECK(t == CFG_AP_LINGER_MS / CFG_AP_TICK_MS);
    /* Without a client it goes as soon as the station has its address. */
    dev_init(&d);
    run(&d, 1, NULL);
    d.in.configured = true;
    d.in.sta_ready = true;
    CHECK(run(&d, 5, &a) == 1 && a == CFG_AP_STOP);
}

static void test_join_fails(void)
{
    /* Credentials stored, no address: the access point returns after
     * CFG_AP_AFTER_MS and stays while the station keeps failing. */
    dev_t d;
    dev_init(&d);
    d.in.configured = true;
    cfg_ap_action_t a = CFG_AP_KEEP;
    unsigned t = run(&d, 1000, &a);
    CHECK(a == CFG_AP_START && d.why == CFG_AP_WHY_NO_ADDRESS && t == CFG_AP_AFTER_MS / CFG_AP_TICK_MS);
    CHECK(run(&d, 3600, NULL) == 0);
    /* The station joins (no client): down; it drops again: back after the delay. */
    d.in.sta_ready = true;
    CHECK(run(&d, 2, &a) == 1 && a == CFG_AP_STOP);
    CHECK(run(&d, 3600, NULL) == 0);
    d.in.sta_ready = false;
    t = run(&d, 1000, &a);
    CHECK(a == CFG_AP_START && t == CFG_AP_AFTER_MS / CFG_AP_TICK_MS);
    /* A short outage does not bring it up. */
    dev_init(&d);
    d.in.configured = true;
    d.in.sta_ready = true;
    run(&d, 10, NULL);
    d.in.sta_ready = false;
    CHECK(run(&d, CFG_AP_AFTER_MS / CFG_AP_TICK_MS - 1, NULL) == 0);
    d.in.sta_ready = true;
    CHECK(run(&d, 3600, NULL) == 0 && !d.in.ap_on);
}

static void test_streaming(void)
{
    /* Up because the network gave no address, then a stream plays (the
     * station came back meanwhile with a client on the AP): down at once. */
    dev_t d;
    dev_init(&d);
    d.in.configured = true;
    run(&d, 1000, NULL);
    CHECK(d.in.ap_on);
    d.in.clients = 1;
    d.in.streaming = true;
    cfg_ap_action_t a = CFG_AP_KEEP;
    CHECK(run(&d, 2, &a) == 1 && a == CFG_AP_STOP && d.why == CFG_AP_WHY_STREAMING);
    /* While it plays, a failing station does not bring it back. */
    d.in.sta_ready = false;
    CHECK(run(&d, 3600, NULL) == 0);
    /* ap = on keeps it up next to the stream. */
    d.in.forced = true;
    CHECK(run(&d, 2, &a) == 1 && a == CFG_AP_START && d.why == CFG_AP_WHY_FORCED);
    d.in.sta_ready = true;
    CHECK(run(&d, 3600, NULL) == 0 && d.in.ap_on);
    /* ap back to auto with the station up and no client: down. */
    d.in.forced = false;
    d.in.clients = 0;
    CHECK(run(&d, 2, &a) == 1 && a == CFG_AP_STOP);
}

static void test_forced_and_names(void)
{
    dev_t d;
    dev_init(&d);
    d.in.configured = true;
    d.in.sta_ready = true;
    d.in.forced = true;
    cfg_ap_action_t a = CFG_AP_KEEP;
    CHECK(run(&d, 1, &a) == 1 && a == CFG_AP_START);
    CHECK(run(&d, 3600, NULL) == 0);
    CHECK(strcmp(cfg_ap_why_text(CFG_AP_WHY_UNCONFIGURED), "no network stored") == 0);
    CHECK(strcmp(cfg_ap_why_text(CFG_AP_WHY_SETTINGS), "settings changed") == 0);

    char ssid[33];
    cfg_ap_ssid("aptx-bridge-1a2b", ssid);
    CHECK(strcmp(ssid, "aptx-bridge-1a2b-setup") == 0);
    cfg_ap_ssid("a-very-long-player-name-that-does-not-fit", ssid);
    CHECK(strlen(ssid) == 32 && strcmp(ssid + 26, "-setup") == 0);
}

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    { "ap_new_module", test_new_module },
    { "ap_join_fails", test_join_fails },
    { "ap_streaming", test_streaming },
    { "ap_forced_and_names", test_forced_and_names },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            printf("%s: %s\n", argv[1], s_fail ? "FAIL" : "ok");
            return s_fail;
        }
    }
    return 2;
}
