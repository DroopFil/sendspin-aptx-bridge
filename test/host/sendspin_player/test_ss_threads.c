/*
 * Host tests of the thread layout rule of components/sendspin_player
 * (ss_threads.h): which library thread a layout applies to, what it keeps,
 * and the range checks. The esp_pthread_set_cfg() and httpd_start()
 * wrappers are target-only.
 */

#include <string.h>

#include "check.h"
#include "ss_threads.h"

#define LIB_ANY  0x7FFFFFFF /* the caller's own "no affinity" value */
#define LIB_PRIO 6

static const ss_thread_layout_t DEFAULTS = {
    .sync = { SS_THREAD_ANY_CORE, 0 },
    .proto = { SS_THREAD_ANY_CORE, 0 },
    .httpd_core = SS_THREAD_ANY_CORE,
};

static void test_defaults_keep(void)
{
    int core = LIB_ANY, prio = LIB_PRIO;
    CHECK(ss_thread_apply(&DEFAULTS, "SsSync", &core, &prio));
    CHECK_EQ(core, LIB_ANY);
    CHECK_EQ(prio, LIB_PRIO);
    CHECK(ss_thread_apply(&DEFAULTS, "SsProto", &core, &prio));
    CHECK_EQ(core, LIB_ANY);
    CHECK_EQ(prio, LIB_PRIO);
}

static void test_by_name(void)
{
    ss_thread_layout_t l = DEFAULTS;
    l.sync = (ss_thread_place_t){ 1, 4 };
    l.proto = (ss_thread_place_t){ 0, 0 };
    int core = LIB_ANY, prio = LIB_PRIO;
    CHECK(ss_thread_apply(&l, "SsSync", &core, &prio));
    CHECK_EQ(core, 1);
    CHECK_EQ(prio, 4);
    core = LIB_ANY;
    prio = 5;
    CHECK(ss_thread_apply(&l, "SsProto", &core, &prio));
    CHECK_EQ(core, 0);
    CHECK_EQ(prio, 5);
}

static void test_httpd_apply(void)
{
    ss_thread_layout_t l = DEFAULTS;
    int core = 0x7FFFFFFF;
    unsigned prio = 5;
    l.httpd_prio = 0;
    CHECK(!ss_thread_httpd_apply(&l, &core, &prio)); /* the library's own: unchanged */
    CHECK_EQ(core, 0x7FFFFFFF);
    CHECK_EQ(prio, 5u);
    l.httpd_core = 0;
    l.httpd_prio = 17;
    CHECK(ss_thread_httpd_apply(&l, &core, &prio)); /* the default layout */
    CHECK_EQ(core, 0);
    CHECK_EQ(prio, 17u);
    CHECK(!ss_thread_httpd_apply(&l, &core, &prio)); /* already there */
    l.httpd_core = SS_THREAD_ANY_CORE;
    l.httpd_prio = 7;
    core = 1;
    CHECK(ss_thread_httpd_apply(&l, &core, &prio)); /* priority only, core kept */
    CHECK_EQ(core, 1);
    CHECK_EQ(prio, 7u);
}

static void test_other_threads(void)
{
    ss_thread_layout_t l = DEFAULTS;
    l.sync = (ss_thread_place_t){ 1, 4 };
    int core = LIB_ANY, prio = LIB_PRIO;
    CHECK(!ss_thread_apply(&l, "SsArt", &core, &prio));
    CHECK(!ss_thread_apply(&l, "SsSyncX", &core, &prio));
    CHECK(!ss_thread_apply(&l, "", &core, &prio));
    CHECK_EQ(core, LIB_ANY);
    CHECK_EQ(prio, LIB_PRIO);
}

static void test_ranges(void)
{
    CHECK(ss_thread_place_valid(&(ss_thread_place_t){ SS_THREAD_ANY_CORE, 0 }));
    CHECK(ss_thread_place_valid(&(ss_thread_place_t){ 1, SS_THREAD_PRIO_MAX }));
    CHECK(!ss_thread_place_valid(&(ss_thread_place_t){ 2, 0 }));
    CHECK(!ss_thread_place_valid(&(ss_thread_place_t){ -2, 0 }));
    CHECK(!ss_thread_place_valid(&(ss_thread_place_t){ 0, -1 }));
    CHECK(!ss_thread_place_valid(&(ss_thread_place_t){ 0, SS_THREAD_PRIO_MAX + 1 }));
    CHECK(ss_thread_core_valid(SS_THREAD_ANY_CORE));
    CHECK(ss_thread_core_valid(1));
    CHECK(!ss_thread_core_valid(2));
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
        { "defaults_keep", test_defaults_keep },
        { "by_name", test_by_name },
        { "httpd_apply", test_httpd_apply },
        { "other_threads", test_other_threads },
        { "ranges", test_ranges },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            return check_result(tests[i].name);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
