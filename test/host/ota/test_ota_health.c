/*
 * Host tests for components/ota/core/ota_health.c: the confirmation verdict
 * of an image on probation over its uptime, the answer to a deliberate
 * restart, and the restart-loop counter.
 *
 * Usage: test_ota_health <test name>
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "ota_health.h"

#define ALL  (OTA_HEALTH_WIFI | OTA_HEALTH_BT | OTA_HEALTH_SERVICE)
#define BT   OTA_HEALTH_BT
#define SVC  OTA_HEALTH_SERVICE
#define WIFI OTA_HEALTH_WIFI

/* Expected verdict at a series of uptimes for one health state. */
typedef struct {
    const char   *what;
    uint32_t      have;
    bool          wifi_configured;
    uint32_t      uptime_s;
    ota_verdict_t expect;
} step_case_t;

static const step_case_t step_cases[] = {
    /* All bits early: wait until 60 s, then confirm. */
    { "all bits, start",              ALL, true,    0, OTA_VERDICT_WAIT },
    { "all bits, 59 s",               ALL, true,   59, OTA_VERDICT_WAIT },
    { "all bits, 60 s",               ALL, true,   60, OTA_VERDICT_CONFIRM },
    { "all bits, 61 s",               ALL, true,   61, OTA_VERDICT_CONFIRM },
    { "all bits, 299 s",              ALL, true,  299, OTA_VERDICT_CONFIRM },
    { "all bits, 300 s",              ALL, true,  300, OTA_VERDICT_CONFIRM },
    { "all bits, much later",         ALL, true, 100000, OTA_VERDICT_CONFIRM },
    /* Wi-Fi missing with a network configured: rollback at 300 s. */
    { "no wifi, configured, 60 s",    BT | SVC, true,  60, OTA_VERDICT_WAIT },
    { "no wifi, configured, 299 s",   BT | SVC, true, 299, OTA_VERDICT_WAIT },
    { "no wifi, configured, 300 s",   BT | SVC, true, 300, OTA_VERDICT_ROLLBACK },
    { "no wifi, configured, 301 s",   BT | SVC, true, 301, OTA_VERDICT_ROLLBACK },
    /* No network configured: Wi-Fi is not required. */
    { "no network, 59 s",             BT | SVC, false,  59, OTA_VERDICT_WAIT },
    { "no network, 60 s",             BT | SVC, false,  60, OTA_VERDICT_CONFIRM },
    { "no network, 300 s",            BT | SVC, false, 300, OTA_VERDICT_CONFIRM },
    { "no network, wifi bit anyway",  ALL, false,  60, OTA_VERDICT_CONFIRM },
    /* Service bit missing: rollback. */
    { "no service, 60 s",             WIFI | BT, true,  60, OTA_VERDICT_WAIT },
    { "no service, 300 s",            WIFI | BT, true, 300, OTA_VERDICT_ROLLBACK },
    { "no service, no network, 300 s", BT, false, 300, OTA_VERDICT_ROLLBACK },
    /* Bluetooth bit missing: rollback. */
    { "no bt, 60 s",                  WIFI | SVC, true,  60, OTA_VERDICT_WAIT },
    { "no bt, 300 s",                 WIFI | SVC, true, 300, OTA_VERDICT_ROLLBACK },
    { "no bt, no network, 300 s",     SVC, false, 300, OTA_VERDICT_ROLLBACK },
    /* Nothing at all. */
    { "nothing, 0 s",                 0, true,    0, OTA_VERDICT_WAIT },
    { "nothing, 300 s",               0, true,  300, OTA_VERDICT_ROLLBACK },
    { "nothing, no network, 300 s",   0, false, 300, OTA_VERDICT_ROLLBACK },
    /* Unknown bits change nothing. */
    { "unknown bits only, 300 s",     0xF8, true, 300, OTA_VERDICT_ROLLBACK },
    { "all plus unknown, 60 s",       ALL | 0xF8, true, 60, OTA_VERDICT_CONFIRM },
};

static const char *verdict_name(ota_verdict_t v)
{
    switch (v) {
    case OTA_VERDICT_WAIT:     return "wait";
    case OTA_VERDICT_CONFIRM:  return "confirm";
    case OTA_VERDICT_ROLLBACK: return "rollback";
    }
    return "?";
}

static void test_step_table(void)
{
    for (size_t i = 0; i < sizeof(step_cases) / sizeof(step_cases[0]); i++) {
        const step_case_t *c = &step_cases[i];
        ota_health_t h = { .have = c->have, .wifi_configured = c->wifi_configured };
        ota_verdict_t v = ota_health_step(&h, c->uptime_s);
        if (v != c->expect) {
            fprintf(stderr, "%s: got %s, expected %s\n", c->what, verdict_name(v),
                    verdict_name(c->expect));
        }
        CHECK_EQ(v, c->expect);
    }
}

/* A timeline as the device runs it: bits arrive one by one, the verdict is
 * polled every second, and the first non-WAIT verdict ends the probation. */
static ota_verdict_t run_timeline(bool wifi_configured, uint32_t t_bt, uint32_t t_svc,
                                  uint32_t t_wifi, uint32_t *at)
{
    ota_health_t h = { .have = 0, .wifi_configured = wifi_configured };
    for (uint32_t t = 0; t < 1000; t++) {
        if (t == t_bt) h.have |= BT;
        if (t == t_svc) h.have |= SVC;
        if (t == t_wifi) h.have |= WIFI;
        ota_verdict_t v = ota_health_step(&h, t);
        if (v != OTA_VERDICT_WAIT) {
            *at = t;
            return v;
        }
    }
    *at = 1000;
    return OTA_VERDICT_WAIT;
}

static void test_step_timeline(void)
{
    const uint32_t never = 100000;
    uint32_t at;
    /* Everything up within a few seconds: confirmed at 60 s. */
    CHECK_EQ(run_timeline(true, 2, 3, 8, &at), OTA_VERDICT_CONFIRM);
    CHECK_EQ(at, 60);
    /* Wi-Fi comes late but before the deadline: confirmed when it comes. */
    CHECK_EQ(run_timeline(true, 2, 3, 200, &at), OTA_VERDICT_CONFIRM);
    CHECK_EQ(at, 200);
    /* Wi-Fi never comes: rolled back at 300 s. */
    CHECK_EQ(run_timeline(true, 2, 3, never, &at), OTA_VERDICT_ROLLBACK);
    CHECK_EQ(at, 300);
    /* No network configured: confirmed at 60 s without Wi-Fi. */
    CHECK_EQ(run_timeline(false, 2, 3, never, &at), OTA_VERDICT_CONFIRM);
    CHECK_EQ(at, 60);
    /* Service never comes up: rolled back. */
    CHECK_EQ(run_timeline(true, 2, never, 5, &at), OTA_VERDICT_ROLLBACK);
    CHECK_EQ(at, 300);
    /* Bluetooth never comes up: rolled back, also without a network. */
    CHECK_EQ(run_timeline(false, never, 3, never, &at), OTA_VERDICT_ROLLBACK);
    CHECK_EQ(at, 300);
}

typedef struct {
    const char   *what;
    uint32_t      have;
    bool          on_probation;
    ota_restart_t expect;
} restart_case_t;

static const restart_case_t restart_cases[] = {
    /* Not on probation: go, whatever the bits say. */
    { "not on probation, nothing",       0,          false, OTA_RESTART_GO },
    { "not on probation, all",           ALL,        false, OTA_RESTART_GO },
    /* On probation with Bluetooth and service: confirm, then go; with and
     * without the Wi-Fi bit. */
    { "probation, bt+svc+wifi",          ALL,        true,  OTA_RESTART_CONFIRM_THEN_GO },
    { "probation, bt+svc",               BT | SVC,   true,  OTA_RESTART_CONFIRM_THEN_GO },
    /* On probation with either bit missing: refuse. */
    { "probation, bt only",              BT,         true,  OTA_RESTART_REFUSE },
    { "probation, bt+wifi",              BT | WIFI,  true,  OTA_RESTART_REFUSE },
    { "probation, svc only",             SVC,        true,  OTA_RESTART_REFUSE },
    { "probation, svc+wifi",             SVC | WIFI, true,  OTA_RESTART_REFUSE },
    { "probation, wifi only",            WIFI,       true,  OTA_RESTART_REFUSE },
    { "probation, nothing",              0,          true,  OTA_RESTART_REFUSE },
};

static void test_restart_table(void)
{
    for (size_t i = 0; i < sizeof(restart_cases) / sizeof(restart_cases[0]); i++) {
        const restart_case_t *c = &restart_cases[i];
        for (int cfg = 0; cfg < 2; cfg++) {
            /* The answer does not depend on whether a network is configured. */
            ota_health_t h = { .have = c->have, .wifi_configured = cfg != 0 };
            ota_restart_t r = ota_health_restart(&h, c->on_probation);
            if (r != c->expect) {
                fprintf(stderr, "%s (network %s): got %d, expected %d\n", c->what,
                        cfg ? "configured" : "not configured", r, c->expect);
            }
            CHECK_EQ(r, c->expect);
        }
    }
    /* Without a health record: only "not on probation" can be answered. */
    CHECK_EQ(ota_health_restart(NULL, false), OTA_RESTART_GO);
    CHECK_EQ(ota_health_restart(NULL, true), OTA_RESTART_REFUSE);
}

static void test_bootloop(void)
{
    ota_bootloop_t s;

    /* Arbitrary memory content after a power cycle: a fresh start. */
    memset(&s, 0xA5, sizeof(s));
    CHECK(!ota_bootloop_enter(&s));
    CHECK_EQ(s.magic, OTA_BOOTLOOP_MAGIC);
    CHECK_EQ(s.count, 1);

    /* Starts 2 to 4 without stable uptime: not yet; the 5th reaches the
     * limit, and so does every further one. */
    for (uint32_t n = 2; n < OTA_BOOTLOOP_LIMIT; n++) {
        CHECK(!ota_bootloop_enter(&s));
        CHECK_EQ(s.count, n);
    }
    CHECK(ota_bootloop_enter(&s));
    CHECK_EQ(s.count, OTA_BOOTLOOP_LIMIT);
    for (int i = 0; i < 100; i++) {
        CHECK(ota_bootloop_enter(&s));
    }
    CHECK_EQ(s.count, OTA_BOOTLOOP_LIMIT);

    /* Stable uptime clears it. */
    ota_bootloop_stable(&s);
    CHECK_EQ(s.count, 0);
    CHECK(!ota_bootloop_enter(&s));
    CHECK_EQ(s.count, 1);

    /* A stable run between restarts keeps it below the limit forever. */
    for (int i = 0; i < 50; i++) {
        CHECK(!ota_bootloop_enter(&s));
        CHECK(!ota_bootloop_enter(&s));
        ota_bootloop_stable(&s);
    }

    /* Magic right but a count this code never writes: a fresh start. */
    s.magic = OTA_BOOTLOOP_MAGIC;
    s.count = 0xDEADBEEF;
    CHECK(!ota_bootloop_enter(&s));
    CHECK_EQ(s.count, 1);

    /* Zeroed memory (magic wrong): a fresh start. */
    memset(&s, 0, sizeof(s));
    CHECK(!ota_bootloop_enter(&s));
    CHECK_EQ(s.count, 1);

    /* stable() on arbitrary content leaves a valid, cleared state. */
    memset(&s, 0x5A, sizeof(s));
    ota_bootloop_stable(&s);
    CHECK_EQ(s.magic, OTA_BOOTLOOP_MAGIC);
    CHECK_EQ(s.count, 0);
}

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    { "health_step_table", test_step_table },
    { "health_step_timeline", test_step_timeline },
    { "health_restart_table", test_restart_table },
    { "bootloop", test_bootloop },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test name>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test '%s'\n", argv[1]);
    return 2;
}
