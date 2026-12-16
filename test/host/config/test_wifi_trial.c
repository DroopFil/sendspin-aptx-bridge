/*
 * Moving the station to another network as a trial (cfg_wifi_trial.h):
 * what is stored at each point, what the device uses after a power cut,
 * and how the trial meets the set-up access point's rule (cfg_ap.h).
 *
 * A small model stands for the device: "stored" is the NVS content (what
 * the next boot uses), "driver" is what the station tries now. The model
 * carries out the actions as cfg_wifi.c does: COMMIT stores the trial's
 * credentials, RESTORE loads the stored ones into the station.
 */

#include <stdio.h>
#include <string.h>

#include "cfg_ap.h"
#include "cfg_wifi_trial.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail = 1; } } while (0)

typedef struct {
    char ssid[33];
    char pass[65];
} creds_t;

typedef struct {
    creds_t stored;       /* NVS */
    creds_t driver;       /* what the station tries */
    creds_t trial;        /* the trial's copy in RAM */
    bool store_fails;
    cfg_wifi_trial_t t;
} model_t;

static void set(creds_t *c, const char *ssid, const char *pass)
{
    memset(c, 0, sizeof(*c));
    strcpy(c->ssid, ssid);
    strcpy(c->pass, pass);
}

static bool same(const creds_t *a, const creds_t *b)
{
    return strcmp(a->ssid, b->ssid) == 0 && strcmp(a->pass, b->pass) == 0;
}

static void boot(model_t *d, const char *ssid, const char *pass)
{
    memset(d, 0, sizeof(*d));
    set(&d->stored, ssid, pass);
    d->driver = d->stored;       /* a start loads the stored network */
}

static void start(model_t *d, const char *ssid, const char *pass)
{
    CHECK(cfg_wifi_trial_begin(&d->t, ssid));
    set(&d->trial, ssid, pass);
    d->driver = d->trial;
}

static void act(model_t *d, cfg_wt_act_t a)
{
    if (a == CFG_WT_ACT_COMMIT) {
        if (!d->store_fails) {
            d->stored = d->trial;
        }
        a = cfg_wifi_trial_stored(&d->t, !d->store_fails);
        memset(&d->trial, 0, sizeof(d->trial));
    }
    if (a == CFG_WT_ACT_RESTORE) {
        memset(&d->trial, 0, sizeof(d->trial));
        d->driver = d->stored;
    }
}

/* A power cut: RAM is lost, the next start uses what is stored. */
static void power_cut(model_t *d)
{
    const creds_t s = d->stored;
    memset(d, 0, sizeof(*d));
    d->stored = s;
    d->driver = s;
}

static void test_success(void)
{
    model_t d;
    boot(&d, "home", "old-password");
    start(&d, "flat", "new-password");
    CHECK(strcmp(d.stored.ssid, "home") == 0);          /* nothing stored while it tries */
    act(&d, cfg_wifi_trial_disconnected(&d.t, 201));     /* one "not found" is not the end */
    act(&d, cfg_wifi_trial_tick(&d.t, 5000));
    CHECK(d.t.state == CFG_WT_TRYING);
    const cfg_wt_act_t a = cfg_wifi_trial_got_ip(&d.t, 0x0a00a8c0);
    CHECK(a == CFG_WT_ACT_COMMIT && d.t.state == CFG_WT_STORING);
    act(&d, a);
    CHECK(d.t.state == CFG_WT_DONE && d.t.ip == 0x0a00a8c0);
    CHECK(strcmp(d.stored.ssid, "flat") == 0 && strcmp(d.stored.pass, "new-password") == 0);
    CHECK(same(&d.driver, &d.stored));
    CHECK(d.trial.pass[0] == '\0');                      /* the copy is gone */
    /* later events do nothing */
    CHECK(cfg_wifi_trial_disconnected(&d.t, 202) == CFG_WT_ACT_NONE);
    CHECK(cfg_wifi_trial_tick(&d.t, CFG_WIFI_TRIAL_MS) == CFG_WT_ACT_NONE);
    CHECK(d.t.state == CFG_WT_DONE);
    /* the next boot uses the new network */
    power_cut(&d);
    CHECK(strcmp(d.driver.ssid, "flat") == 0);
}

static void test_wrong_password(void)
{
    model_t d;
    boot(&d, "home", "old-password");
    start(&d, "flat", "typo-password");
    act(&d, cfg_wifi_trial_disconnected(&d.t, 15));
    CHECK(d.t.state == CFG_WT_TRYING);                   /* one refusal may be a fluke */
    const cfg_wt_act_t a = cfg_wifi_trial_disconnected(&d.t, 202);
    CHECK(a == CFG_WT_ACT_RESTORE);
    act(&d, a);
    CHECK(d.t.state == CFG_WT_FAILED && d.t.why == CFG_WT_WHY_WRONG_PASSWORD);
    CHECK(strcmp(d.stored.ssid, "home") == 0 && strcmp(d.driver.ssid, "home") == 0);
    CHECK(strcmp(d.driver.pass, "old-password") == 0);
    CHECK(strcmp(d.t.ssid, "flat") == 0);                /* the page shows which network failed */
    /* a new trial may start after a failed one */
    CHECK(cfg_wifi_trial_begin(&d.t, "flat") && d.t.seq == 2 && d.t.auth_fails == 0);
}

static void test_not_found(void)
{
    model_t d;
    boot(&d, "home", "old-password");
    start(&d, "far-away", "password1");
    for (unsigned i = 1; i < CFG_WIFI_TRIAL_NOT_FOUND; i++) {
        CHECK(cfg_wifi_trial_disconnected(&d.t, 201) == CFG_WT_ACT_NONE);
    }
    const cfg_wt_act_t a = cfg_wifi_trial_disconnected(&d.t, 201);
    CHECK(a == CFG_WT_ACT_RESTORE);
    act(&d, a);
    CHECK(d.t.why == CFG_WT_WHY_NOT_FOUND && strcmp(d.driver.ssid, "home") == 0);
}

static void test_timeout(void)
{
    model_t d;
    boot(&d, "home", "old-password");
    start(&d, "slow-dhcp", "password1");
    act(&d, cfg_wifi_trial_disconnected(&d.t, 8));       /* a reason of neither kind */
    cfg_wt_act_t a = CFG_WT_ACT_NONE;
    unsigned ticks = 0;
    while (a == CFG_WT_ACT_NONE && ticks < 100) {
        a = cfg_wifi_trial_tick(&d.t, 1000);
        ticks++;
    }
    CHECK(ticks == CFG_WIFI_TRIAL_MS / 1000);
    CHECK(a == CFG_WT_ACT_RESTORE);
    act(&d, a);
    CHECK(d.t.why == CFG_WT_WHY_NO_ADDRESS && strcmp(d.driver.ssid, "home") == 0);
    /* an address after the end is not taken */
    CHECK(cfg_wifi_trial_got_ip(&d.t, 1) == CFG_WT_ACT_NONE && d.t.ip == 0);
    /* one password refusal and then silence: reported as the password */
    start(&d, "flat", "maybe-wrong");
    act(&d, cfg_wifi_trial_disconnected(&d.t, 202));
    a = cfg_wifi_trial_tick(&d.t, CFG_WIFI_TRIAL_MS);
    CHECK(a == CFG_WT_ACT_RESTORE && d.t.why == CFG_WT_WHY_WRONG_PASSWORD);
}

static void test_store_fails(void)
{
    model_t d;
    boot(&d, "home", "old-password");
    d.store_fails = true;
    start(&d, "flat", "new-password");
    act(&d, cfg_wifi_trial_got_ip(&d.t, 5));
    CHECK(d.t.state == CFG_WT_FAILED && d.t.why == CFG_WT_WHY_STORE_FAILED);
    CHECK(strcmp(d.stored.ssid, "home") == 0 && strcmp(d.driver.ssid, "home") == 0);
}

/* A power cut at every point of a trial: before the store the device starts
 * on the previous network, after it on the new one; never on a mix. */
static void test_power_cut(void)
{
    for (int point = 0; point < 4; point++) {
        model_t d;
        boot(&d, "home", "old-password");
        start(&d, "flat", "new-password");
        if (point >= 1) {
            act(&d, cfg_wifi_trial_disconnected(&d.t, 202));
        }
        if (point >= 2) {
            CHECK(cfg_wifi_trial_got_ip(&d.t, 7) == CFG_WT_ACT_COMMIT);   /* cut before the store ran */
        }
        if (point >= 3) {
            act(&d, CFG_WT_ACT_COMMIT);   /* the store completed just before the cut */
        }
        power_cut(&d);
        CHECK(d.t.state == CFG_WT_IDLE);
        if (point < 3) {
            CHECK(strcmp(d.driver.ssid, "home") == 0 && strcmp(d.driver.pass, "old-password") == 0);
        } else {
            CHECK(strcmp(d.driver.ssid, "flat") == 0 && strcmp(d.driver.pass, "new-password") == 0);
        }
    }
}

/* The first set-up: nothing stored, the access point is up and the user is
 * on it. A failed trial returns to "nothing stored", which keeps the access
 * point up; a successful one stores the network, and the access point stays
 * for its linger time while the client is on it, then goes. */
static void test_first_setup_and_ap(void)
{
    model_t d;
    boot(&d, "", "");
    cfg_ap_state_t ap;
    cfg_ap_init(&ap);
    cfg_ap_in_t in = { .configured = false, .ap_on = false };
    cfg_ap_why_t why;
    CHECK(cfg_ap_step(&ap, &in, 1000, &why) == CFG_AP_START);
    in.ap_on = true;
    in.clients = 1;

    start(&d, "flat", "typo-password");
    in.configured = true;   /* the driver holds the trial's network */
    cfg_wt_act_t a = CFG_WT_ACT_NONE;
    uint32_t ms = 0;
    while (a == CFG_WT_ACT_NONE) {
        CHECK(cfg_ap_step(&ap, &in, 1000, &why) != CFG_AP_STOP);   /* the user keeps the access point */
        a = cfg_wifi_trial_tick(&d.t, 1000);
        ms += 1000;
    }
    act(&d, a);
    in.configured = d.driver.ssid[0] != '\0';
    CHECK(!in.configured && d.stored.ssid[0] == '\0');
    for (int i = 0; i < 300; i++) {
        CHECK(cfg_ap_step(&ap, &in, 1000, &why) != CFG_AP_STOP);
    }

    start(&d, "flat", "new-password");
    in.configured = true;
    CHECK(cfg_ap_step(&ap, &in, 1000, &why) == CFG_AP_KEEP);
    act(&d, cfg_wifi_trial_got_ip(&d.t, 9));
    CHECK(d.t.state == CFG_WT_DONE && strcmp(d.stored.ssid, "flat") == 0);
    in.sta_ready = true;
    /* with the client on it, the access point lingers, then goes */
    unsigned up = 0;
    while (cfg_ap_step(&ap, &in, 1000, &why) != CFG_AP_STOP && up < 1000) {
        up++;
    }
    CHECK(up + 1 >= CFG_AP_LINGER_MS / 1000 && up < 1000);
}

/* A trial from a working network: the bound ends before the access point
 * rule's minute without an address, so a failed trial is back on the old
 * network without opening the access point; only if the old network does
 * not come back within the rest of the minute does it open. */
static void test_move_and_ap(void)
{
    model_t d;
    boot(&d, "home", "old-password");
    cfg_ap_state_t ap;
    cfg_ap_init(&ap);
    cfg_ap_in_t in = { .configured = true, .sta_ready = true };
    cfg_ap_why_t why;
    CHECK(cfg_ap_step(&ap, &in, 1000, &why) == CFG_AP_KEEP);

    start(&d, "far-away", "password1");
    in.sta_ready = false;
    cfg_wt_act_t a = CFG_WT_ACT_NONE;
    while (a == CFG_WT_ACT_NONE) {
        CHECK(cfg_ap_step(&ap, &in, 1000, &why) == CFG_AP_KEEP);
        a = cfg_wifi_trial_tick(&d.t, 1000);
    }
    act(&d, a);
    CHECK(strcmp(d.driver.ssid, "home") == 0);
    /* the old network answers a few seconds later: no access point */
    for (int i = 0; i < 5; i++) {
        CHECK(cfg_ap_step(&ap, &in, 1000, &why) == CFG_AP_KEEP);
    }
    in.sta_ready = true;
    CHECK(cfg_ap_step(&ap, &in, 1000, &why) == CFG_AP_KEEP);

    /* the old network does not come back: the access point opens once the minute is full */
    start(&d, "far-away", "password1");
    in.sta_ready = false;
    a = CFG_WT_ACT_NONE;
    uint32_t ms = 0;
    cfg_ap_action_t ap_act = CFG_AP_KEEP;
    while (ap_act == CFG_AP_KEEP && ms < 200000) {
        ap_act = cfg_ap_step(&ap, &in, 1000, &why);
        act(&d, cfg_wifi_trial_tick(&d.t, 1000));
        ms += 1000;
    }
    CHECK(ap_act == CFG_AP_START && why == CFG_AP_WHY_NO_ADDRESS);
    CHECK(ms >= CFG_AP_AFTER_MS && ms > CFG_WIFI_TRIAL_MS);
    CHECK(strcmp(d.driver.ssid, "home") == 0);
}

static void test_names(void)
{
    cfg_wifi_trial_t t;
    memset(&t, 0, sizeof(t));
    CHECK(strcmp(cfg_wifi_trial_state_name(t.state), "idle") == 0);
    for (int w = CFG_WT_WHY_NONE; w <= CFG_WT_WHY_STORE_FAILED; w++) {
        CHECK(cfg_wifi_trial_why_text((cfg_wt_why_t)w)[0] != '?');
    }
    /* a second start while one runs is refused, also while it stores */
    CHECK(cfg_wifi_trial_begin(&t, "a"));
    CHECK(!cfg_wifi_trial_begin(&t, "b"));
    cfg_wifi_trial_got_ip(&t, 1);
    CHECK(!cfg_wifi_trial_begin(&t, "b"));
    /* a 32-byte SSID fits */
    cfg_wifi_trial_stored(&t, true);
    CHECK(cfg_wifi_trial_begin(&t, "0123456789abcdef0123456789abcdef") && strlen(t.ssid) == 32);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        { "success", test_success },           { "wrong_password", test_wrong_password },
        { "not_found", test_not_found },       { "timeout", test_timeout },
        { "store_fails", test_store_fails },   { "power_cut", test_power_cut },
        { "first_setup", test_first_setup_and_ap }, { "move_and_ap", test_move_and_ap },
        { "names", test_names },
    };
    if (argc != 2) {
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            printf("%s: %s\n", argv[1], s_fail ? "FAIL" : "PASS");
            return s_fail;
        }
    }
    return 2;
}
