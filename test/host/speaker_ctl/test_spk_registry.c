/*
 * Host tests for components/speaker_ctl/spk_registry.c: driver choice from
 * the speaker's identity, with synthetic drivers and identities defined
 * here, and once with the real driver list. Usage: test_spk_registry <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "spk_driver.h"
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

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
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
