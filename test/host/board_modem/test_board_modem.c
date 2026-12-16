/*
 * Host tests of the modem switch-off decision sequence (board_modem_seq.c)
 * against a scripted modem: which commands it sends, in which order, how
 * long it may wait, and what it concludes.
 */
#include <stdio.h>
#include <string.h>

#include "board_modem.h"
#include "check.h"

/* A scripted modem: it answers "AT" while on; CFUN/CPOF answer as set;
   after CPOF it goes silent once off_after probes have been answered. */
typedef struct {
    int on;
    bm_reply_t at_reply;          /* reply to "AT" while on */
    int first_probes_missed;      /* initial "AT" calls that get no answer although on */
    bm_reply_t cfun_reply, cpof_reply;
    int powers_off;               /* CPOF actually switches it off */
    int off_after;                /* "AT" answers still given after CPOF */
    int flaky_after_cpof;         /* pattern: answer, miss, answer, miss ... after CPOF */
    uint32_t modem_rate;          /* the modem's UART rate; 0 = BM_RATE_DEFAULT */
    uint32_t cur_rate;            /* the rate the probe uses; 0 = BM_RATE_DEFAULT */
    char log[32][16];
    uint32_t log_rate[32];
    int n;
    uint32_t waited_ms;
    int after_cpof_calls;
} modem_t;

static bm_reply_t cmd(void *ctx, const char *line, uint32_t timeout_ms)
{
    modem_t *m = ctx;
    if (m->n < 32) {
        snprintf(m->log[m->n], sizeof(m->log[0]), "%s", line);
        m->log_rate[m->n] = m->cur_rate ? m->cur_rate : BM_RATE_DEFAULT;
    }
    m->n++;
    if ((m->cur_rate ? m->cur_rate : BM_RATE_DEFAULT) != (m->modem_rate ? m->modem_rate : BM_RATE_DEFAULT)) {
        /* Wrong rate: the modem sees noise and the probe sees nothing. */
        m->waited_ms += timeout_ms;
        return BM_REPLY_NONE;
    }
    if (strcmp(line, "AT") == 0) {
        if (m->first_probes_missed > 0) {
            m->first_probes_missed--;
            m->waited_ms += timeout_ms;
            return BM_REPLY_NONE;
        }
        if (!m->on) {
            m->waited_ms += timeout_ms;
            return BM_REPLY_NONE;
        }
        if (m->flaky_after_cpof && m->after_cpof_calls > 0) {
            int k = m->after_cpof_calls++;
            if (k % 2) {
                m->waited_ms += timeout_ms;
                return BM_REPLY_NONE;
            }
            return m->at_reply;
        }
        if (m->after_cpof_calls > 0) {
            if (m->off_after-- <= 0) {
                m->on = 0;
                m->waited_ms += timeout_ms;
                return BM_REPLY_NONE;
            }
        }
        return m->at_reply;
    }
    if (!m->on) {
        m->waited_ms += timeout_ms;
        return BM_REPLY_NONE;
    }
    if (strcmp(line, "AT+CFUN=0") == 0) {
        return m->cfun_reply;
    }
    if (strcmp(line, "AT+CPOF") == 0) {
        m->after_cpof_calls = 1;
        if (!m->powers_off) {
            m->off_after = 1 << 20;
        }
        return m->cpof_reply;
    }
    return BM_REPLY_ERROR;
}

static void sleep_ms(void *ctx, uint32_t ms)
{
    ((modem_t *)ctx)->waited_ms += ms;
}

static int set_rate(void *ctx, uint32_t baud)
{
    ((modem_t *)ctx)->cur_rate = baud;
    return 0;
}

static bm_result_t probe(modem_t *m, int scan, uint32_t *rate)
{
    bm_ops_t ops = { .cmd = cmd, .sleep_ms = sleep_ms, .set_rate = set_rate, .ctx = m };
    m->n = 0;
    m->waited_ms = 0;
    return board_modem_probe(&ops, scan, rate);
}

static bm_result_t run(modem_t *m)
{
    bm_ops_t ops = { .cmd = cmd, .sleep_ms = sleep_ms, .ctx = m };
    return board_modem_off_sequence(&ops);
}

static int sent_anything_but_at(const modem_t *m)
{
    for (int i = 0; i < m->n && i < 32; i++) {
        if (strcmp(m->log[i], "AT") != 0) {
            return 1;
        }
    }
    return 0;
}

static int test_silent(void)
{
    modem_t m = { .on = 0 };
    CHECK_EQ(run(&m), BM_SILENT);
    CHECK_EQ(m.n, BM_PROBE_TRIES);
    CHECK(!sent_anything_but_at(&m));
    /* What start-up costs with the modem off. */
    CHECK(m.waited_ms <= BM_PROBE_TRIES * BM_PROBE_TIMEOUT_MS);
    return check_result("silent");
}

static int test_answers_second_probe(void)
{
    modem_t m = { .on = 1, .at_reply = BM_REPLY_OK, .first_probes_missed = 1, .cfun_reply = BM_REPLY_OK,
                  .cpof_reply = BM_REPLY_OK, .powers_off = 1, .off_after = 0 };
    CHECK_EQ(run(&m), BM_SWITCHED_OFF);
    CHECK(strcmp(m.log[2], "AT+CFUN=0") == 0);
    return check_result("answers_second_probe");
}

static int test_switched_off(void)
{
    modem_t m = { .on = 1, .at_reply = BM_REPLY_OK, .cfun_reply = BM_REPLY_OK, .cpof_reply = BM_REPLY_OK,
                  .powers_off = 1, .off_after = 2 };
    CHECK_EQ(run(&m), BM_SWITCHED_OFF);
    /* AT, then radio off before power down, then probes. */
    CHECK(strcmp(m.log[0], "AT") == 0);
    CHECK(strcmp(m.log[1], "AT+CFUN=0") == 0);
    CHECK(strcmp(m.log[2], "AT+CPOF") == 0);
    for (int i = 3; i < m.n; i++) {
        CHECK(strcmp(m.log[i], "AT") == 0);
    }
    /* two answered probes, then two silent ones end it */
    CHECK_EQ(m.n, 3 + 2 + BM_CHECK_SILENT_NEEDED);
    return check_result("switched_off");
}

static int test_still_on(void)
{
    modem_t m = { .on = 1, .at_reply = BM_REPLY_OK, .cfun_reply = BM_REPLY_OK, .cpof_reply = BM_REPLY_ERROR,
                  .powers_off = 0 };
    CHECK_EQ(run(&m), BM_STILL_ON);
    CHECK_EQ(m.n, 3 + BM_CHECK_ROUNDS);
    /* bounded: never more than the configured rounds */
    CHECK(m.waited_ms <= BM_CHECK_ROUNDS * (BM_CHECK_PAUSE_MS + BM_CHECK_TIMEOUT_MS));
    return check_result("still_on");
}

static int test_error_replies(void)
{
    /* An ERROR is an answer: the modem runs. A refused radio-off does not stop the power-down. */
    modem_t m = { .on = 1, .at_reply = BM_REPLY_ERROR, .cfun_reply = BM_REPLY_ERROR, .cpof_reply = BM_REPLY_OK,
                  .powers_off = 1, .off_after = 0 };
    CHECK_EQ(run(&m), BM_SWITCHED_OFF);
    CHECK(strcmp(m.log[2], "AT+CPOF") == 0);
    return check_result("error_replies");
}

static int test_flaky_check(void)
{
    /* Answers alternating with misses after the power-down never count as off. */
    modem_t m = { .on = 1, .at_reply = BM_REPLY_OK, .cfun_reply = BM_REPLY_OK, .cpof_reply = BM_REPLY_OK,
                  .powers_off = 1, .flaky_after_cpof = 1 };
    CHECK_EQ(run(&m), BM_STILL_ON);
    return check_result("flaky_check");
}

static int test_late_probe_finds_starting_modem(void)
{
    /* Still starting at the start-up probe: silent. Running at the late one: switched off. */
    modem_t m = { .on = 0, .at_reply = BM_REPLY_OK, .cfun_reply = BM_REPLY_OK, .cpof_reply = BM_REPLY_OK,
                  .powers_off = 1, .off_after = 1 };
    bm_history_t h = { .last = BM_NOT_CHECKED };
    uint32_t rate = 0;
    bm_result_t r = probe(&m, 0, &rate);
    CHECK_EQ(r, BM_SILENT);
    bm_history_note(&h, r, rate, 300);
    CHECK_EQ(h.last, BM_SILENT);
    m.on = 1;
    r = probe(&m, 1, &rate);
    CHECK_EQ(r, BM_SWITCHED_OFF);
    CHECK_EQ(rate, BM_RATE_DEFAULT);
    bm_history_note(&h, r, rate, 10000);
    CHECK_EQ(h.last, BM_SWITCHED_OFF);
    CHECK_EQ(h.probes, 2);
    CHECK_EQ(h.answered, 1);
    CHECK_EQ(h.last_ms, 10000);
    /* The next probe finds it off; the count of probes that found it running stays. */
    r = probe(&m, 1, &rate);
    CHECK_EQ(r, BM_SILENT);
    bm_history_note(&h, r, rate, 40000);
    CHECK_EQ(h.last, BM_SILENT);
    CHECK_EQ(h.probes, 3);
    CHECK_EQ(h.answered, 1);
    return check_result("late_probe_finds_starting_modem");
}

static int test_other_rate(void)
{
    modem_t m = { .on = 1, .modem_rate = 57600, .at_reply = BM_REPLY_OK, .cfun_reply = BM_REPLY_OK,
                  .cpof_reply = BM_REPLY_OK, .powers_off = 1, .off_after = 0 };
    uint32_t rate = 0;
    /* The start-up probe does not scan: silent at the default rate, and as short as before. */
    CHECK_EQ(probe(&m, 0, &rate), BM_SILENT);
    CHECK_EQ(m.n, BM_PROBE_TRIES);
    CHECK(m.waited_ms <= BM_PROBE_TRIES * BM_PROBE_TIMEOUT_MS);
    /* A late probe finds it at its rate and switches it off there. */
    CHECK_EQ(probe(&m, 1, &rate), BM_SWITCHED_OFF);
    CHECK_EQ(rate, 57600);
    int cfun = 0, cpof = 0;
    for (int i = 0; i < m.n && i < 32; i++) {
        if (strcmp(m.log[i], "AT+CFUN=0") == 0) {
            cfun = 1;
            CHECK_EQ(m.log_rate[i], 57600);
        }
        if (strcmp(m.log[i], "AT+CPOF") == 0) {
            cpof = 1;
            CHECK_EQ(m.log_rate[i], 57600);
        }
    }
    CHECK(cfun && cpof);
    CHECK(sent_anything_but_at(&m));
    return check_result("other_rate");
}

static int test_never_answers(void)
{
    static const uint32_t rates[] = BM_SCAN_RATES;
    const int nrates = (int)(sizeof(rates) / sizeof(rates[0]));
    modem_t m = { .on = 0 };
    bm_history_t h = { .last = BM_NOT_CHECKED };
    uint32_t rate = 0;
    const int scans[] = { 0, 1, 1, 1 };
    for (int k = 0; k < 4; k++) {
        bm_result_t r = probe(&m, scans[k], &rate);
        CHECK_EQ(r, BM_SILENT);
        CHECK_EQ(rate, BM_RATE_DEFAULT);
        CHECK(!sent_anything_but_at(&m));
        CHECK_EQ(m.n, BM_PROBE_TRIES + (scans[k] ? nrates : 0));
        /* What a probe costs with the modem off: well under a second. */
        CHECK(m.waited_ms <= BM_PROBE_TRIES * BM_PROBE_TIMEOUT_MS + (scans[k] ? nrates * BM_SCAN_TIMEOUT_MS : 0));
        bm_history_note(&h, r, rate, 1000u * (unsigned)k);
    }
    CHECK_EQ(h.last, BM_SILENT);
    CHECK_EQ(h.probes, 4);
    CHECK_EQ(h.answered, 0);
    CHECK(strcmp(board_modem_result_name(h.last), "off") == 0);
    return check_result("never_answers");
}

static int test_still_on_late(void)
{
    /* Running at a late probe and refusing the power-down: still-on, counted as running. */
    modem_t m = { .on = 1, .modem_rate = 9600, .at_reply = BM_REPLY_OK, .cfun_reply = BM_REPLY_OK,
                  .cpof_reply = BM_REPLY_ERROR, .powers_off = 0 };
    bm_history_t h = { .last = BM_NOT_CHECKED };
    uint32_t rate = 0;
    bm_result_t r = probe(&m, 1, &rate);
    CHECK_EQ(r, BM_STILL_ON);
    CHECK_EQ(rate, 9600);
    bm_history_note(&h, r, rate, 40000);
    CHECK_EQ(h.answered, 1);
    CHECK(strcmp(board_modem_result_name(h.last), "still-on") == 0);
    return check_result("still_on_late");
}

static int test_names(void)
{
    CHECK(strcmp(board_modem_result_name(BM_SILENT), "off") == 0);
    CHECK(strcmp(board_modem_result_name(BM_SWITCHED_OFF), "was-on,switched-off") == 0);
    CHECK(strcmp(board_modem_result_name(BM_STILL_ON), "still-on") == 0);
    CHECK(strcmp(board_modem_result_name(BM_NOT_CHECKED), "not-checked") == 0);
    return check_result("names");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "silent", test_silent },           { "answers_second_probe", test_answers_second_probe },
        { "switched_off", test_switched_off }, { "still_on", test_still_on },
        { "error_replies", test_error_replies }, { "flaky_check", test_flaky_check },
        { "names", test_names },
        { "late_probe_finds_starting_modem", test_late_probe_finds_starting_modem },
        { "other_rate", test_other_rate }, { "never_answers", test_never_answers },
        { "still_on_late", test_still_on_late },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (argc < 2 || strcmp(argv[1], tests[i].name) == 0) {
            int r = tests[i].fn();
            if (argc >= 2) {
                return r;
            }
        }
    }
    return argc < 2 ? 0 : 2;
}
