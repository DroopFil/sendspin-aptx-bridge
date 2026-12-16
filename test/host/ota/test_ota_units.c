/*
 * Units of the update path: access key and form parsing (ota_access), the
 * application's start-up, command and probation decisions (ota_app_logic),
 * and recovery's start rule (rcv_start).
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "ota_access.h"
#include "ota_app_logic.h"
#include "rcv_start.h"

static void test_access(void)
{
    CHECK(ota_key_valid("abcdefgh"));
    CHECK(ota_key_valid("with space ok"));
    CHECK(!ota_key_valid("short7c"));
    CHECK(!ota_key_valid(NULL));
    CHECK(!ota_key_valid("tab\tinside"));
    char k[80];
    memset(k, 'x', 63);
    k[63] = '\0';
    CHECK(ota_key_valid(k));
    k[63] = 'x';
    k[64] = '\0';
    CHECK(!ota_key_valid(k));

    CHECK(ota_key_equal("secret-key", "secret-key"));
    CHECK(!ota_key_equal("secret-ke", "secret-key"));
    CHECK(!ota_key_equal("secret-keyX", "secret-key"));
    CHECK(!ota_key_equal("Secret-key", "secret-key"));
    CHECK(!ota_key_equal("", ""));
    CHECK(!ota_key_equal(NULL, "secret-key"));

    CHECK_EQ(ota_access_check(true, NULL, NULL), OTA_ACCESS_OK);
    CHECK_EQ(ota_access_check(false, NULL, "secret-key"), OTA_ACCESS_NO_KEY);
    CHECK_EQ(ota_access_check(false, "", "secret-key"), OTA_ACCESS_NO_KEY);
    CHECK_EQ(ota_access_check(false, "wrong-key!", "secret-key"), OTA_ACCESS_WRONG_KEY);
    CHECK_EQ(ota_access_check(false, "secret-key", "secret-key"), OTA_ACCESS_OK);
    CHECK_EQ(ota_access_check(false, "short", "short"), OTA_ACCESS_WRONG_KEY);   /* invalid stored key */

    /* The own access point: protected, its password is the credential; open, only while no key is stored. */
    CHECK_EQ(ota_access_ap_trusted(true, true, true), true);
    CHECK_EQ(ota_access_ap_trusted(true, true, false), true);
    CHECK_EQ(ota_access_ap_trusted(true, false, false), true);
    CHECK_EQ(ota_access_ap_trusted(true, false, true), false);
    CHECK_EQ(ota_access_ap_trusted(false, true, false), false);
    CHECK_EQ(ota_access_ap_trusted(false, false, false), false);

    char out[32];
    const char *body = "ssid=My+Net%21&pass=p%26ss%3Dw&empty=&flag";
    size_t len = strlen(body);
    CHECK(ota_form_get(body, len, "ssid", out, sizeof(out)) && strcmp(out, "My Net!") == 0);
    CHECK(ota_form_get(body, len, "pass", out, sizeof(out)) && strcmp(out, "p&ss=w") == 0);
    CHECK(ota_form_get(body, len, "empty", out, sizeof(out)) && out[0] == '\0');
    CHECK(ota_form_get(body, len, "flag", out, sizeof(out)) && out[0] == '\0');
    CHECK(!ota_form_get(body, len, "ss", out, sizeof(out)));
    CHECK(!ota_form_get(body, len, "missing", out, sizeof(out)));
    CHECK(!ota_form_get("a=%4", 4, "a", out, sizeof(out)));
    CHECK(!ota_form_get("a=%zz", 5, "a", out, sizeof(out)));
    CHECK(!ota_form_get("a=%00", 5, "a", out, sizeof(out)));
    CHECK(!ota_form_get("a=123456", 8, "a", out, 6));
    CHECK(ota_form_get("a=12345", 7, "a", out, 6) && strcmp(out, "12345") == 0);
    /* The body is not NUL-terminated at len. */
    CHECK(ota_form_get("a=xy&b=zz", 4, "a", out, sizeof(out)) && strcmp(out, "xy") == 0);
    CHECK(!ota_form_get("a=xy&b=zz", 4, "b", out, sizeof(out)));
}

/* --- ota_app_logic ------------------------------------------------------------------- */

static void test_app_boot(void)
{
    ota_app_boot_t b;
    ota_app_boot_in_t in = { .layout_b = false, .state = OTA_RUN_PENDING_VERIFY, .bootloop_limit = true };
    ota_app_boot_decide(&in, &b);
    CHECK(!b.available && !b.on_probation && !b.to_recovery);

    static const struct { ota_run_state_t st; bool limit; bool prob; bool rec; } rows[] = {
        { OTA_RUN_NONE, false, false, false },
        { OTA_RUN_NONE, true, false, true },
        { OTA_RUN_NEW, false, false, false },
        { OTA_RUN_PENDING_VERIFY, false, true, false },
        { OTA_RUN_PENDING_VERIFY, true, true, false },
        { OTA_RUN_VALID, false, false, false },
        { OTA_RUN_VALID, true, false, true },
        { OTA_RUN_UNDEFINED, true, false, true },
        { OTA_RUN_ABORTED, false, false, false },
        { OTA_RUN_INVALID, false, false, false },
    };
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        in.layout_b = true;
        in.state = rows[i].st;
        in.bootloop_limit = rows[i].limit;
        ota_app_boot_decide(&in, &b);
        CHECK(b.available);
        CHECK_EQ(b.on_probation, rows[i].prob);
        CHECK_EQ(b.to_recovery, rows[i].rec);
    }
}

static void test_app_cmd(void)
{
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY_IMAGE, false, true, false, false), OTA_CMD_UNAVAILABLE);
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY, false, true, false, false), OTA_CMD_UNAVAILABLE);
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY, true, false, false, false), OTA_CMD_NO_RECOVERY);
    /* A new recovery image does not need the old one to be valid. */
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY_IMAGE, true, false, false, false), OTA_CMD_OK);
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY_IMAGE, true, true, false, true), OTA_CMD_BUSY);
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY_IMAGE, true, true, true, false), OTA_CMD_NOT_CONFIRMED);
    CHECK_EQ(ota_app_cmd_check(OTA_CMD_RECOVERY, true, true, true, false), OTA_CMD_OK);
    CHECK(strcmp(ota_app_cmd_verdict_text(OTA_CMD_NOT_CONFIRMED), "update not confirmed yet") == 0);

    /* A check of the recovery image that could not run is never "not installed". */
    CHECK_EQ(ota_app_cmd_check_rcv(OTA_CMD_RECOVERY, true, OTA_RCV_VALID, false, false), OTA_CMD_OK);
    CHECK_EQ(ota_app_cmd_check_rcv(OTA_CMD_RECOVERY, true, OTA_RCV_DAMAGED, false, false), OTA_CMD_NO_RECOVERY);
    CHECK_EQ(ota_app_cmd_check_rcv(OTA_CMD_RECOVERY, true, OTA_RCV_NO_MEMORY, false, false), OTA_CMD_NO_MEMORY);
    CHECK_EQ(ota_app_cmd_check_rcv(OTA_CMD_RECOVERY, true, OTA_RCV_BUSY, false, false), OTA_CMD_BUSY);
    CHECK_EQ(ota_app_cmd_check_rcv(OTA_CMD_RECOVERY, false, OTA_RCV_NO_MEMORY, false, false), OTA_CMD_UNAVAILABLE);
    CHECK_EQ(ota_app_cmd_check_rcv(OTA_CMD_RECOVERY_IMAGE, true, OTA_RCV_NO_MEMORY, false, false), OTA_CMD_OK);
    const char *t = ota_app_cmd_verdict_text(OTA_CMD_NO_MEMORY);
    CHECK(strstr(t, "no memory") != NULL && strstr(t, "not installed") == NULL);
}

static void test_probation(void)
{
    ota_probation_t p;
    /* Not on probation: never a verdict, restarts go ahead. */
    ota_probation_start(&p, false, true);
    CHECK_EQ(ota_probation_tick(&p, 1000), OTA_VERDICT_WAIT);
    CHECK_EQ(ota_probation_restart(&p), OTA_RESTART_GO);
    CHECK(!ota_probation_pending(&p));

    /* Healthy: confirm once at 60 s, then nothing more. */
    ota_probation_start(&p, true, true);
    CHECK(ota_probation_pending(&p));
    CHECK_EQ(ota_probation_restart(&p), OTA_RESTART_REFUSE);
    ota_probation_report(&p, OTA_HEALTH_BT);
    ota_probation_report(&p, OTA_HEALTH_SERVICE);
    CHECK_EQ(ota_probation_restart(&p), OTA_RESTART_CONFIRM_THEN_GO);
    ota_probation_report(&p, OTA_HEALTH_WIFI);
    CHECK_EQ(ota_probation_tick(&p, 59), OTA_VERDICT_WAIT);
    CHECK_EQ(ota_probation_tick(&p, 60), OTA_VERDICT_CONFIRM);
    CHECK_EQ(ota_probation_tick(&p, 61), OTA_VERDICT_WAIT);
    CHECK(!ota_probation_pending(&p));
    CHECK_EQ(ota_probation_restart(&p), OTA_RESTART_GO);

    /* Network configured but never up: rollback once at 300 s. */
    ota_probation_start(&p, true, true);
    ota_probation_report(&p, OTA_HEALTH_BT | OTA_HEALTH_SERVICE);
    CHECK_EQ(ota_probation_tick(&p, 299), OTA_VERDICT_WAIT);
    CHECK_EQ(ota_probation_tick(&p, 300), OTA_VERDICT_ROLLBACK);
    CHECK_EQ(ota_probation_tick(&p, 400), OTA_VERDICT_WAIT);

    /* Confirmed before a deliberate restart. */
    ota_probation_start(&p, true, false);
    ota_probation_report(&p, OTA_HEALTH_BT | OTA_HEALTH_SERVICE);
    CHECK_EQ(ota_probation_restart(&p), OTA_RESTART_CONFIRM_THEN_GO);
    ota_probation_confirmed(&p);
    CHECK_EQ(ota_probation_tick(&p, 100), OTA_VERDICT_WAIT);
    CHECK_EQ(ota_probation_restart(&p), OTA_RESTART_GO);
}


/* --- Recovery's start rule (rcv_start) ------------------------------------------------------ */

static void test_rcv_start(void)
{
    CHECK_EQ(rcv_start_reason(false, RCV_APP_STATE_VALID), RCV_REASON_NO_APP);
    CHECK_EQ(rcv_start_reason(false, RCV_APP_STATE_ABORTED), RCV_REASON_NO_APP);
    CHECK_EQ(rcv_start_reason(true, RCV_APP_STATE_ABORTED), RCV_REASON_APP_ABORTED);
    CHECK_EQ(rcv_start_reason(true, RCV_APP_STATE_INVALID), RCV_REASON_APP_ABORTED);
    CHECK_EQ(rcv_start_reason(true, RCV_APP_STATE_VALID), RCV_REASON_REQUESTED);
    CHECK_EQ(rcv_start_reason(true, RCV_APP_STATE_NEW), RCV_REASON_REQUESTED);
    CHECK_EQ(rcv_start_reason(true, RCV_APP_STATE_NONE), RCV_REASON_REQUESTED);

    CHECK(!rcv_retry_due(RCV_REASON_APP_ABORTED, true, RCV_RETRY_IDLE_MS - 1, 0));
    CHECK(rcv_retry_due(RCV_REASON_APP_ABORTED, true, RCV_RETRY_IDLE_MS, 0));
    CHECK(rcv_retry_due(RCV_REASON_APP_ABORTED, true, RCV_RETRY_IDLE_MS, RCV_RETRY_MAX - 1));
    CHECK(!rcv_retry_due(RCV_REASON_APP_ABORTED, true, RCV_RETRY_IDLE_MS, RCV_RETRY_MAX));
    CHECK(!rcv_retry_due(RCV_REASON_APP_ABORTED, false, RCV_RETRY_IDLE_MS, 0));
    CHECK(!rcv_retry_due(RCV_REASON_NO_APP, false, RCV_RETRY_IDLE_MS, 0));
    CHECK(rcv_retry_counts(RCV_REASON_APP_ABORTED));
}

/* Recovery that was asked for hands back to a valid application once no client came for a while. */
static void test_rcv_requested(void)
{
    CHECK(!rcv_retry_due(RCV_REASON_REQUESTED, true, RCV_REQUESTED_IDLE_MS - 1, 0));
    CHECK(rcv_retry_due(RCV_REASON_REQUESTED, true, RCV_REQUESTED_IDLE_MS, 0));
    CHECK(!rcv_retry_due(RCV_REASON_REQUESTED, false, RCV_REQUESTED_IDLE_MS, 0));   /* nothing to start */
    /* not a failing image: the bound of failed starts neither applies nor grows */
    CHECK(rcv_retry_due(RCV_REASON_REQUESTED, true, RCV_REQUESTED_IDLE_MS, RCV_RETRY_MAX));
    CHECK(!rcv_retry_counts(RCV_REASON_REQUESTED));
    /* shorter than the wait for an application that did not confirm itself */
    CHECK(RCV_REQUESTED_IDLE_MS < RCV_RETRY_IDLE_MS);
    /* longer than tools/ota.sh may take from the trigger to the upload (90 s for the page) */
    CHECK(RCV_REQUESTED_IDLE_MS > 2u * 90u * 1000u);
}

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    { "access", test_access },
    { "app_boot", test_app_boot },
    { "app_cmd", test_app_cmd },
    { "probation", test_probation },
    { "rcv_start", test_rcv_start },
    { "rcv_requested", test_rcv_requested },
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
