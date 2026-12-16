/*
 * Host tests for components/speaker_ctl/spk_ident.c together with the
 * registry's probe: the identification of one link against a fake speaker
 * whose channel may not open or whose reads may go unanswered, attempt by
 * attempt as the service runs them (speaker_ctl.c, identify()), and the
 * schedule of the automatic queries. Usage: test_spk_ident <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "spk_driver.h"
#include "spk_ident.h"
#include "spk_link.h"
#include "spk_registry.h"

#define REFRESH_S 600u

/* --- A fake speaker and its channel ---------------------------------------------------------- */

typedef struct {
    int no_open_until;     /* the channel does not open in attempts 1..this */
    int silent_until;      /* reads get no reply in attempts 1..this */
    bool in_layout;        /* a reply is in the probe driver's layout */
    int attempt;           /* the attempt running, from 1 */
    int opens, reads, closes;
    bool open;
} fake_t;

static fake_t *s_f;

static const uint8_t k_exact[16] = { 0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7,
                                     0xb8, 0xb9, 0xba, 0xbb, 0xbc, 0xbd, 0xbe, 0x01 };
static const uint8_t k_fam[16] = { 0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7,
                                   0xb8, 0xb9, 0xba, 0xbb, 0xbc, 0xbd, 0xbe, 0x00 };
static const uint8_t k_mask[16] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
static const uint8_t k_member[16] = { 0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7,
                                      0xb8, 0xb9, 0xba, 0xbb, 0xbc, 0xbd, 0xbe, 0x02 };

static const spk_request_t k_rows[] = {
    { .op = 0x0001, .dir = SPK_REQ_READ, .caps = SPK_CAP_BIT(SPK_CAP_FIRMWARE), .label = "state" },
};

static bool recognise(const spk_frame_t *f)
{
    (void)f;
    return s_f->in_layout;
}

/* One model by its own service; the rest of the family only through a probe. */
static const spk_match_t k_rules[] = {
    { .model = "exact", .service_uuid_be = k_exact },
    { .model = "family", .service_uuid_be = k_fam, .uuid_mask_be = k_mask, .probe = true },
};
static const spk_driver_t k_drv = { .name = "fake", .match = k_rules, .n_match = 2, .requests = k_rows,
                                    .n_requests = 1, .probe_op = 0x0001, .recognise = recognise };
static const spk_driver_t *const k_list[] = { &k_drv };

static bool f_open(void *ctx, const spk_candidate_t *c)
{
    fake_t *f = ctx;
    (void)c;
    CHECK(!f->open);
    if (f->attempt <= f->no_open_until) {
        return false;
    }
    f->opens++;
    f->open = true;
    return true;
}

static spk_probe_outcome_t f_identify(void *ctx, const spk_candidate_t *c, const spk_request_t *rq)
{
    fake_t *f = ctx;
    CHECK(f->open);
    CHECK(rq == spk_link_read_row(c->drv, c->drv->probe_op) && rq->dir == SPK_REQ_READ);
    f->reads++;
    if (f->attempt <= f->silent_until) {
        return SPK_PROBE_NO_REPLY;
    }
    spk_frame_t fr = { .id = rq->op };
    return c->drv->recognise(&fr) ? SPK_PROBE_RECOGNISED : SPK_PROBE_UNRECOGNISED;
}

static void f_close(void *ctx)
{
    fake_t *f = ctx;
    if (f->open) {
        f->closes++;
    }
    f->open = false;
}

/* One identification attempt as the service runs it; *drv receives the driver chosen, or NULL. */
static spk_attempt_t attempt(const uint8_t *uuid, fake_t *f, const spk_driver_t **drv)
{
    s_f = f;
    f->attempt++;
    spk_identity_t id;
    memset(&id, 0, sizeof(id));
    memcpy(id.uuid_be[0], uuid, 16);
    id.n_uuid = 1;
    spk_reg_result_t r;
    spk_registry_select(k_list, 1, &id, &r);
    *drv = r.chosen.drv;
    if (r.chosen.drv != NULL) {
        return SPK_ATTEMPT_DRIVER;
    }
    if (r.n_probe == 0) {
        return SPK_ATTEMPT_NO_CONTROL;
    }
    const spk_probe_ops_t ops = { .ctx = f, .open = f_open, .identify = f_identify, .close = f_close };
    const int k = spk_registry_probe(&r, &ops);
    if (k >= 0) {
        *drv = r.probe[k].drv;
        return SPK_ATTEMPT_DRIVER;
    }
    return k == SPK_PROBE_RETRY ? SPK_ATTEMPT_TRANSPORT : SPK_ATTEMPT_NO_CONTROL;
}

/* The automatic query's outcome for the page's schedule after an attempt. */
static spk_query_outcome_t outcome(const spk_ident_t *t, const spk_driver_t *drv)
{
    if (drv != NULL) {
        return SPK_QUERY_OK;
    }
    return t->phase == SPK_IDENT_PENDING ? SPK_QUERY_IDENTIFYING : SPK_QUERY_NO_CONTROL;
}

/* --- Tests ------------------------------------------------------------------------------------- */

/* The first read gets no reply: not identified yet, tried again soon; the second attempt settles it. */
static void test_timeout_then_success(void)
{
    fake_t f = { .silent_until = 1, .in_layout = true };
    spk_ident_t t;
    spk_ident_reset(&t);
    uint8_t soon = 0;
    const spk_driver_t *drv = NULL;

    CHECK(spk_ident_due(&t, false));
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_PENDING);
    CHECK(drv == NULL);
    CHECK(!f.open);   /* closed after the unanswered read */
    CHECK_EQ(spk_next_query_s(outcome(&t, drv), false, &soon, REFRESH_S), 3u);

    CHECK(spk_ident_due(&t, false));
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_DONE);
    CHECK(drv == &k_drv);
    CHECK(f.open);    /* left open for the driver */
    CHECK(!t.gave_up);
    CHECK_EQ(spk_next_query_s(outcome(&t, drv), true, &soon, REFRESH_S), REFRESH_S);
    CHECK(!spk_ident_due(&t, false));
    CHECK(!spk_ident_due(&t, true));
    CHECK_EQ(f.reads, 2);

    /* The same with a channel that did not open the first time: nothing was read then. */
    f = (fake_t){ .no_open_until = 1, .in_layout = true };
    spk_ident_reset(&t);
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_PENDING);
    CHECK_EQ(f.reads, 0);
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_DONE);
    CHECK(drv == &k_drv);
}

/* A reply that no candidate recognises is a verdict: no control, and no further attempt on the link. */
static void test_unrecognised_no_control(void)
{
    fake_t f = { .in_layout = false };
    spk_ident_t t;
    spk_ident_reset(&t);
    uint8_t soon = 0;
    const spk_driver_t *drv = NULL;
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_DONE);
    CHECK(drv == NULL);
    CHECK(!t.gave_up);
    CHECK(!f.open);
    CHECK_EQ(spk_next_query_s(outcome(&t, drv), false, &soon, REFRESH_S), 0u);
    CHECK(!spk_ident_due(&t, false));
    CHECK(!spk_ident_due(&t, true));   /* not even when asked: the speaker answered */
    CHECK_EQ(f.reads, 1);

    /* A speaker no rule matches: no control at once, nothing opened. */
    static const uint8_t other[16] = { 0x11 };
    f = (fake_t){ .in_layout = true };
    spk_ident_reset(&t);
    CHECK_EQ(spk_ident_record(&t, attempt(other, &f, &drv)), SPK_IDENT_DONE);
    CHECK(drv == NULL);
    CHECK_EQ(f.opens + f.reads, 0);
}

/* A speaker that never answers: a bounded number of attempts with growing spacing, then no control. */
static void test_retries_bounded(void)
{
    fake_t f = { .silent_until = 1000, .in_layout = true };
    spk_ident_t t;
    spk_ident_reset(&t);
    uint8_t soon = 0;
    const spk_driver_t *drv = NULL;
    static const uint32_t k_expect[] = { 3, 6, 12, 24 };
    unsigned attempts = 0;
    uint32_t total_s = 0, last = 0;
    while (spk_ident_due(&t, false) && attempts < 100) {
        spk_ident_record(&t, attempt(k_member, &f, &drv));
        attempts++;
        const uint32_t next = spk_next_query_s(outcome(&t, drv), false, &soon, REFRESH_S);
        if (attempts <= SPK_SOON_N) {
            CHECK_EQ(next, k_expect[attempts - 1]);
            CHECK(next > last);
            last = next;
            total_s += next;
        } else {
            CHECK_EQ(next, 0u);   /* settled as no control: no further query on this link */
        }
    }
    CHECK_EQ(attempts, SPK_IDENT_TRIES);
    CHECK_EQ(attempts, SPK_SOON_N + 1);
    CHECK_EQ(total_s, 45u);
    CHECK_EQ(t.phase, SPK_IDENT_DONE);
    CHECK(t.gave_up);
    CHECK(drv == NULL);
    CHECK_EQ(f.reads, (int)SPK_IDENT_TRIES);   /* one read per attempt, never more */
    CHECK(!f.open);

    /* A person asking tries once more each time; a later answer still settles the link. */
    CHECK(spk_ident_due(&t, true));
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_DONE);
    CHECK(t.gave_up);
    f.silent_until = 0;
    CHECK_EQ(spk_ident_record(&t, attempt(k_member, &f, &drv)), SPK_IDENT_DONE);
    CHECK(drv == &k_drv && !t.gave_up);
    CHECK(!spk_ident_due(&t, true));

    /* A new link starts over. */
    spk_ident_reset(&t);
    CHECK(spk_ident_due(&t, false));
    CHECK_EQ(t.failed, 0);
}

/* A model with its own exact rule: identified at once; a first read without a reply is repeated soon
 * instead of after the refresh time, a bounded number of times. */
static void test_exact_rule_first_timeout(void)
{
    fake_t f = { .silent_until = 1000, .in_layout = true };
    spk_ident_t t;
    spk_ident_reset(&t);
    uint8_t soon = 0;
    const spk_driver_t *drv = NULL;
    CHECK_EQ(spk_ident_record(&t, attempt(k_exact, &f, &drv)), SPK_IDENT_DONE);
    CHECK(drv == &k_drv);
    CHECK_EQ(f.opens + f.reads, 0);   /* no probe */

    /* The first query's read times out: soon again, twice; then it answers. */
    CHECK_EQ(spk_next_query_s(SPK_QUERY_FAILED, false, &soon, REFRESH_S), 3u);
    CHECK_EQ(spk_next_query_s(SPK_QUERY_FAILED, false, &soon, REFRESH_S), 6u);
    CHECK_EQ(spk_next_query_s(SPK_QUERY_OK, true, &soon, REFRESH_S), REFRESH_S);
    /* Once values were read, a later read without a reply waits for the refresh time. */
    CHECK_EQ(spk_next_query_s(SPK_QUERY_FAILED, true, &soon, REFRESH_S), REFRESH_S);

    /* Never answering: the short delays run out and the refresh time follows. */
    soon = 0;
    for (unsigned i = 0; i < SPK_SOON_N; i++) {
        CHECK(spk_next_query_s(SPK_QUERY_FAILED, false, &soon, REFRESH_S) < 60u);
    }
    CHECK_EQ(spk_next_query_s(SPK_QUERY_FAILED, false, &soon, REFRESH_S), REFRESH_S);
    CHECK_EQ(spk_next_query_s(SPK_QUERY_IDENTIFYING, false, &soon, REFRESH_S), REFRESH_S);
    CHECK_EQ(soon, SPK_SOON_N);
    CHECK_EQ(spk_next_query_s(SPK_QUERY_NO_CONTROL, false, &soon, REFRESH_S), 0u);
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "timeout_then_success", test_timeout_then_success },
    { "unrecognised_no_control", test_unrecognised_no_control },
    { "retries_bounded", test_retries_bounded },
    { "exact_rule_first_timeout", test_exact_rule_first_timeout },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(s_tests) / sizeof(s_tests[0]); ++i) {
        if (strcmp(argv[1], s_tests[i].name) == 0) {
            s_tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
