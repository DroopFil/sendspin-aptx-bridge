/*
 * Host tests for components/speaker_ctl/spk_registry.c: driver choice from
 * the speaker's identity, with synthetic drivers and identities defined
 * here, and once with the real driver list. Usage: test_spk_registry <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "spk_driver.h"
#include "spk_link.h"
#include "spk_registry.h"

static const uint8_t k_uuid_a[16] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x47, 0x88,
                                      0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01 };
static const uint8_t k_uuid_b[16] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x47, 0x88,
                                      0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x02 };

static const spk_match_t k_rules_one[] = {
    { .model = "Alpha", .name_prefix = "Alpha " },
    { .model = "Beta", .vid_source = 1, .vid = 0x1234, .pid = 0x5678 },
    { .model = "Gamma", .service_uuid_be = k_uuid_a },
};
static const spk_driver_t k_one = { .name = "one", .match = k_rules_one, .n_match = 3 };

/* All three criteria in one rule. */
static const spk_match_t k_rules_all[] = {
    { .model = "Delta", .name_prefix = "Delta", .vid_source = 2, .vid = 0x0001, .pid = 0x0002,
      .service_uuid_be = k_uuid_b },
};
static const spk_driver_t k_all = { .name = "all", .match = k_rules_all, .n_match = 1 };

/* A rule with no criterion, and a driver never chosen automatically. */
static const spk_match_t k_rules_empty[] = { { .model = "Empty" } };
static const spk_driver_t k_empty = { .name = "empty", .match = k_rules_empty, .n_match = 1 };
static const spk_driver_t k_manual = { .name = "manual", .match = k_rules_one, .n_match = 0 };

/* A second driver that would also match uuid A. */
static const spk_match_t k_rules_late[] = { { .model = "Late", .service_uuid_be = k_uuid_a } };
static const spk_driver_t k_late = { .name = "late", .match = k_rules_late, .n_match = 1 };

static const spk_driver_t *const k_list[] = { &k_empty, &k_manual, &k_all, &k_one, &k_late };
#define N_LIST (sizeof(k_list) / sizeof(k_list[0]))

static spk_identity_t ident(void)
{
    spk_identity_t id;
    memset(&id, 0, sizeof(id));
    return id;
}

static void test_match_uuid(void)
{
    spk_identity_t id = ident();
    memcpy(id.uuid_be[0], k_uuid_b, 16);
    memcpy(id.uuid_be[1], k_uuid_a, 16);
    id.n_uuid = 2;
    const spk_match_t *rule;
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == &k_one);
    CHECK(rule == &k_rules_one[2]);
    /* Beyond n_uuid does not count. */
    id.n_uuid = 1;
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == NULL);
    CHECK(rule == NULL);
}

static void test_match_did(void)
{
    spk_identity_t id = ident();
    id.has_did = true;
    id.vid_source = 1;
    id.vid = 0x1234;
    id.pid = 0x5678;
    const spk_match_t *rule;
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == &k_one);
    CHECK(rule == &k_rules_one[1]);
    id.pid = 0x5679;
    CHECK(spk_registry_match(k_list, N_LIST, &id, NULL) == NULL);
    id.pid = 0x5678;
    id.vid_source = 2;
    CHECK(spk_registry_match(k_list, N_LIST, &id, NULL) == NULL);
    id.vid_source = 1;
    id.has_did = false;   /* values without a record do not count */
    CHECK(spk_registry_match(k_list, N_LIST, &id, NULL) == NULL);
}

static void test_match_name_prefix(void)
{
    spk_identity_t id = ident();
    const spk_match_t *rule;
    snprintf(id.name, sizeof(id.name), "Alpha 3");
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == &k_one);
    CHECK(rule == &k_rules_one[0]);
    snprintf(id.name, sizeof(id.name), "alpha 3");   /* case-sensitive */
    CHECK(spk_registry_match(k_list, N_LIST, &id, NULL) == NULL);
    snprintf(id.name, sizeof(id.name), "Alpha");     /* shorter than the prefix */
    CHECK(spk_registry_match(k_list, N_LIST, &id, NULL) == NULL);
}

static void test_all_criteria_must_hold(void)
{
    spk_identity_t id = ident();
    snprintf(id.name, sizeof(id.name), "Delta One");
    id.has_did = true;
    id.vid_source = 2;
    id.vid = 0x0001;
    id.pid = 0x0002;
    memcpy(id.uuid_be[0], k_uuid_b, 16);
    id.n_uuid = 1;
    const spk_match_t *rule;
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == &k_all);
    CHECK(rule == &k_rules_all[0]);

    spk_identity_t bad = id;
    bad.name[0] = 'd';
    CHECK(spk_registry_match(k_list, N_LIST, &bad, NULL) == NULL);
    bad = id;
    bad.pid = 3;
    CHECK(spk_registry_match(k_list, N_LIST, &bad, NULL) == NULL);
    bad = id;
    bad.n_uuid = 0;
    CHECK(spk_registry_match(k_list, N_LIST, &bad, NULL) == NULL);
}

static void test_first_match_wins(void)
{
    /* Name and uuid A: k_one's first rule (name) wins over its third, and
     * k_one wins over k_late, which comes later in the list. */
    spk_identity_t id = ident();
    snprintf(id.name, sizeof(id.name), "Alpha X");
    memcpy(id.uuid_be[0], k_uuid_a, 16);
    id.n_uuid = 1;
    const spk_match_t *rule;
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == &k_one);
    CHECK(rule == &k_rules_one[0]);

    static const spk_driver_t *const reversed[] = { &k_late, &k_one };
    CHECK(spk_registry_match(reversed, 2, &id, &rule) == &k_late);
    CHECK(rule == &k_rules_late[0]);
}

static void test_empty_rule_never_matches(void)
{
    spk_identity_t id = ident();
    static const spk_driver_t *const only_empty[] = { &k_empty };
    CHECK(spk_registry_match(only_empty, 1, &id, NULL) == NULL);
    snprintf(id.name, sizeof(id.name), "Anything");
    CHECK(spk_registry_match(only_empty, 1, &id, NULL) == NULL);
}

static void test_unknown_gives_none(void)
{
    spk_identity_t id = ident();
    const spk_match_t *rule = &k_rules_late[0];   /* overwritten */
    CHECK(spk_registry_match(k_list, N_LIST, &id, &rule) == NULL);
    CHECK(rule == NULL);
    snprintf(id.name, sizeof(id.name), "Unknown Speaker");
    memcpy(id.uuid_be[0], k_uuid_b, 16);
    id.n_uuid = 1;
    CHECK(spk_registry_match(k_list, N_LIST, &id, NULL) == NULL);
    CHECK(spk_registry_match(NULL, 0, &id, NULL) == NULL);
    CHECK(spk_registry_match(k_list, N_LIST, NULL, NULL) == NULL);
}

static void test_by_name(void)
{
    CHECK(spk_registry_by_name(k_list, N_LIST, "manual") == &k_manual);
    CHECK(spk_registry_by_name(k_list, N_LIST, "late") == &k_late);
    CHECK(spk_registry_by_name(k_list, N_LIST, "Late") == NULL);
    CHECK(spk_registry_by_name(k_list, N_LIST, "") == NULL);
    CHECK(spk_registry_by_name(k_list, N_LIST, NULL) == NULL);

    /* Every real driver is reachable by name, also those never matched. */
    for (size_t i = 0; i < spk_drivers_n; i++) {
        CHECK(spk_registry_by_name(spk_drivers, spk_drivers_n, spk_drivers[i]->name) == spk_drivers[i]);
        CHECK(strchr(spk_drivers[i]->name, ' ') == NULL);
    }
}

static void test_real_list(void)
{
    /* An identity holding the first driver's control service picks it. */
    const spk_driver_t *first = spk_drivers[0];
    CHECK(first->service_uuid_be != NULL);
    spk_identity_t id = ident();
    memcpy(id.uuid_be[2], first->service_uuid_be, 16);
    memcpy(id.uuid_be[0], k_uuid_a, 16);
    memcpy(id.uuid_be[1], k_uuid_b, 16);
    id.n_uuid = 3;
    const spk_match_t *rule;
    CHECK(spk_registry_match(spk_drivers, spk_drivers_n, &id, &rule) == first);
    CHECK(rule != NULL && rule->model != NULL && rule->model[0] != '\0');

    /* An empty identity, and one with unrelated services: no control. */
    spk_identity_t empty = ident();
    CHECK(spk_registry_match(spk_drivers, spk_drivers_n, &empty, NULL) == NULL);
    id.n_uuid = 2;
    CHECK(spk_registry_match(spk_drivers, spk_drivers_n, &id, NULL) == NULL);
}

/* --- Probe rules ------------------------------------------------------------------------------ */

/* A family of services that differ in the last octet only. */
static const uint8_t k_fam_base[16] = { 0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
                                        0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0x00 };
static const uint8_t k_fam_mask[16] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
static const uint8_t k_fam_x[16] = { 0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
                                     0xa8, 0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0x07 };

static const spk_request_t k_rows_p[] = {
    { .op = 0x0001, .dir = SPK_REQ_READ, .caps = SPK_CAP_BIT(SPK_CAP_FIRMWARE), .label = "id" },
};
static bool never(const spk_frame_t *f)
{
    (void)f;
    return false;
}

/* Three candidates of the same family, one twice, and one without an identification read. */
static const spk_match_t k_rules_p1[] = {
    { .model = "P1 exact", .service_uuid_be = k_uuid_b },
    { .model = "P1 family", .service_uuid_be = k_fam_base, .uuid_mask_be = k_fam_mask, .probe = true },
    { .model = "P1 again", .service_uuid_be = k_fam_x, .probe = true },
};
static const spk_driver_t k_p1 = { .name = "p1", .match = k_rules_p1, .n_match = 3, .requests = k_rows_p,
                                   .n_requests = 1, .probe_op = 0x0001, .recognise = never };
static const spk_match_t k_rules_p2[] = {
    { .model = "P2 family", .service_uuid_be = k_fam_base, .uuid_mask_be = k_fam_mask, .probe = true },
};
static const spk_driver_t k_p2 = { .name = "p2", .match = k_rules_p2, .n_match = 1, .requests = k_rows_p,
                                   .n_requests = 1, .probe_op = 0x0001, .recognise = never };
static const spk_driver_t k_p3 = { .name = "p3", .match = k_rules_p2, .n_match = 1, .requests = k_rows_p,
                                   .n_requests = 1, .probe_op = 0x0001, .recognise = never };
/* Its probe_op is not a read row of its table. */
static const spk_driver_t k_pbad = { .name = "pbad", .match = k_rules_p2, .n_match = 1, .requests = k_rows_p,
                                     .n_requests = 1, .probe_op = 0x0002, .recognise = never };

static const spk_driver_t *const k_plist[] = { &k_pbad, &k_p1, &k_p2, &k_p3, &k_one };
#define N_PLIST (sizeof(k_plist) / sizeof(k_plist[0]))

static void test_mask_and_candidates(void)
{
    spk_identity_t id = ident();
    memcpy(id.uuid_be[0], k_fam_x, 16);
    id.n_uuid = 1;
    spk_reg_result_t r;
    spk_registry_select(k_plist, N_PLIST, &id, &r);
    CHECK(r.chosen.drv == NULL);
    /* List order, each driver once, at most SPK_PROBE_MAX. */
    CHECK_EQ(r.n_probe, SPK_PROBE_MAX);
    CHECK(r.probe[0].drv == &k_pbad);
    CHECK(r.probe[1].drv == &k_p1 && r.probe[1].rule == &k_rules_p1[1]);
    CHECK(r.probe[1].has_uuid && memcmp(r.probe[1].uuid_be, k_fam_x, 16) == 0);
    /* Probe rules never match directly. */
    CHECK(spk_registry_match(k_plist, N_PLIST, &id, NULL) == NULL);
    /* A direct rule, even of a later driver, beats every probe rule. */
    memcpy(id.uuid_be[1], k_uuid_a, 16);
    id.n_uuid = 2;
    spk_registry_select(k_plist, N_PLIST, &id, &r);
    CHECK(r.chosen.drv == &k_one && r.chosen.rule == &k_rules_one[2]);
    CHECK_EQ(r.n_probe, 0);
    /* Outside the mask: no candidate. */
    uint8_t other[16];
    memcpy(other, k_fam_x, 16);
    other[14] ^= 0x01;
    memcpy(id.uuid_be[0], other, 16);
    id.n_uuid = 1;
    spk_registry_select(k_plist, N_PLIST, &id, &r);
    CHECK(r.chosen.drv == NULL && r.n_probe == 0);
}

/* A fake channel: records opens, reads and closes; accepts the candidate at index accept. */
typedef struct {
    int accept;           /* -1: none */
    int fail_open;        /* index whose open fails; -1 none */
    int silent;           /* index whose read gets no reply; -1 none */
    int opens, reads, closes;
    bool open;
    bool write_seen;
    const spk_driver_t *read_by[8];
} fake_ch_t;

static const spk_reg_result_t *s_cur;

static int index_of(const spk_candidate_t *c)
{
    return (int)(c - s_cur->probe);
}

static bool f_open(void *ctx, const spk_candidate_t *c)
{
    fake_ch_t *f = ctx;
    CHECK(!f->open);   /* the previous candidate's channel was closed */
    if (index_of(c) == f->fail_open) {
        return false;
    }
    f->opens++;
    f->open = true;
    return true;
}

static spk_probe_outcome_t f_identify(void *ctx, const spk_candidate_t *c, const spk_request_t *rq)
{
    fake_ch_t *f = ctx;
    CHECK(f->open);
    f->write_seen = f->write_seen || rq->dir != SPK_REQ_READ;
    CHECK(rq == spk_link_read_row(c->drv, c->drv->probe_op));
    if (f->reads < 8) {
        f->read_by[f->reads] = c->drv;
    }
    f->reads++;
    if (index_of(c) == f->silent) {
        return SPK_PROBE_NO_REPLY;
    }
    return index_of(c) == f->accept ? SPK_PROBE_RECOGNISED : SPK_PROBE_UNRECOGNISED;
}

static void f_close(void *ctx)
{
    fake_ch_t *f = ctx;
    if (f->open) {
        f->closes++;
    }
    f->open = false;
}

static int run_probe(const spk_reg_result_t *r, fake_ch_t *f)
{
    s_cur = r;
    const spk_probe_ops_t ops = { .ctx = f, .open = f_open, .identify = f_identify, .close = f_close };
    return spk_registry_probe(r, &ops);
}

static void test_probe_sequence(void)
{
    spk_reg_result_t r;
    memset(&r, 0, sizeof(r));
    r.n_probe = 2;
    r.probe[0].drv = &k_p1;
    r.probe[1].drv = &k_p2;

    /* The second recognises its reply: the first's channel closed, the second's left open. */
    fake_ch_t f = { .accept = 1, .fail_open = -1, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), 1);
    CHECK_EQ(f.reads, 2);
    CHECK(f.read_by[0] == &k_p1 && f.read_by[1] == &k_p2);
    CHECK_EQ(f.closes, 1);
    CHECK(f.open);
    CHECK(!f.write_seen);

    /* The first recognises it: one read only. */
    f = (fake_ch_t){ .accept = 0, .fail_open = -1, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), 0);
    CHECK_EQ(f.reads, 1);
    CHECK(f.open);

    /* Nobody: one read per candidate, each answered in another layout: no control, channel closed. */
    f = (fake_ch_t){ .accept = -1, .fail_open = -1, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), SPK_PROBE_NONE);
    CHECK_EQ(f.reads, 2);
    CHECK_EQ(f.opens, 2);
    CHECK(!f.open);
    CHECK_EQ(f.closes, 2);

    /* A channel that does not open: skipped without a read; the next one still decides. */
    f = (fake_ch_t){ .accept = 1, .fail_open = 0, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), 1);
    CHECK_EQ(f.reads, 1);

    /* ... but when no other recognises its reply, the speaker is not identified yet, not "no control". */
    f = (fake_ch_t){ .accept = -1, .fail_open = 0, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), SPK_PROBE_RETRY);
    CHECK(!f.open);

    /* A read without a reply decides nothing either, whatever the other candidate answered. */
    f = (fake_ch_t){ .accept = -1, .fail_open = -1, .silent = 1 };
    CHECK_EQ(run_probe(&r, &f), SPK_PROBE_RETRY);
    CHECK_EQ(f.reads, 2);
    CHECK(!f.open);
    f = (fake_ch_t){ .accept = 1, .fail_open = -1, .silent = 0 };
    CHECK_EQ(run_probe(&r, &f), 1);
    CHECK(f.open);

    /* A candidate without a valid identification read is not even opened. */
    r.probe[0].drv = &k_pbad;
    f = (fake_ch_t){ .accept = 0, .fail_open = -1, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), SPK_PROBE_NONE);
    CHECK_EQ(f.opens, 1);
    CHECK_EQ(f.reads, 1);
    CHECK(!f.open);

    /* A direct match or no candidate: nothing happens. */
    r.n_probe = 0;
    f = (fake_ch_t){ .accept = 0, .fail_open = -1, .silent = -1 };
    CHECK_EQ(run_probe(&r, &f), SPK_PROBE_NONE);
    CHECK_EQ(f.opens + f.reads + f.closes, 0);
    r.n_probe = 2;
    r.chosen.drv = &k_one;
    CHECK_EQ(run_probe(&r, &f), SPK_PROBE_NONE);
    CHECK_EQ(f.opens + f.reads + f.closes, 0);

    CHECK(strcmp(spk_probe_outcome_name(SPK_PROBE_NO_REPLY), "no reply") == 0);
    CHECK(strcmp(spk_probe_outcome_name((spk_probe_outcome_t)9), "?") == 0);
}

/* Every probe rule of the real list belongs to a driver with an identification read and a recogniser. */
static void test_real_probe_rules(void)
{
    for (size_t d = 0; d < spk_drivers_n; d++) {
        const spk_driver_t *drv = spk_drivers[d];
        for (size_t i = 0; i < drv->n_match; i++) {
            if (drv->match[i].probe) {
                CHECK(drv->recognise != NULL);
                const spk_request_t *rq = spk_link_read_row(drv, drv->probe_op);
                CHECK(rq != NULL && rq->dir == SPK_REQ_READ);
            }
        }
    }
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "mask_and_candidates", test_mask_and_candidates },
    { "probe_sequence", test_probe_sequence },
    { "real_probe_rules", test_real_probe_rules },
    { "match_uuid", test_match_uuid },
    { "match_did", test_match_did },
    { "match_name_prefix", test_match_name_prefix },
    { "all_criteria_must_hold", test_all_criteria_must_hold },
    { "first_match_wins", test_first_match_wins },
    { "empty_rule_never_matches", test_empty_rule_never_matches },
    { "unknown_gives_none", test_unknown_gives_none },
    { "by_name", test_by_name },
    { "real_list", test_real_list },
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
