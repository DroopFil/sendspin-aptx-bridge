/*
 * web_ui.job_*: the hand-over of a setting change between the page's
 * handler and the application task (web_job.h).
 */
#include <stdio.h>
#include <string.h>

#include "web_job.h"

static int s_fail;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);     \
            s_fail++;                                                    \
        }                                                                \
    } while (0)

/* A change stored while its handler waits: the handler takes its result. */
static void test_normal(void)
{
    web_job_ctl_t c = { 0 };
    uint32_t s = web_job_begin(&c);
    CHECK(s != 0);
    CHECK(web_job_claim(&c) == 0);           /* not ready while the handler fills it in */
    web_job_ready(&c, s);
    CHECK(web_job_begin(&c) == 0);           /* a second change is refused while one runs */
    CHECK(!web_job_take(&c, s));             /* no result yet */
    CHECK(web_job_claim(&c) == s);
    CHECK(web_job_claim(&c) == 0);           /* a second message finds nothing */
    CHECK(web_job_finish(&c, s));
    CHECK(web_job_begin(&c) == 0);           /* busy until its handler has the result */
    CHECK(web_job_take(&c, s));
    CHECK(c.state == WEB_JOB_IDLE);
    CHECK(web_job_begin(&c) == s + 1);
}

/*
 * The handler gives up; the store ends later and its wake-up is left over.
 * The next change is not answered with the earlier result.
 */
static void test_late_result(void)
{
    web_job_ctl_t c = { 0 };
    uint32_t a = web_job_begin(&c);
    web_job_ready(&c, a);
    CHECK(web_job_claim(&c) == a);
    CHECK(!web_job_take(&c, a));
    web_job_give_up(&c, a);                  /* answered "accepted" */
    CHECK(web_job_begin(&c) == 0);           /* still storing: refused */
    CHECK(web_job_finish(&c, a));            /* ends the change on its own */
    CHECK(c.state == WEB_JOB_IDLE);
    uint32_t b = web_job_begin(&c);
    CHECK(b != 0 && b != a);
    web_job_ready(&c, b);
    /* the earlier change's wake-up arrives first: nothing to take for b */
    CHECK(!web_job_take(&c, b));
    CHECK(!web_job_take(&c, a));
    CHECK(web_job_claim(&c) == b);
    CHECK(web_job_finish(&c, b));
    CHECK(web_job_take(&c, b));
}

/*
 * The old flag-based hand-over: the result of a store that ended just as
 * the next change began reached the next handler. Here the store of change
 * a finishing after b began cannot complete b.
 */
static void test_finish_wrong_seq(void)
{
    web_job_ctl_t c = { 0 };
    uint32_t a = web_job_begin(&c);
    web_job_ready(&c, a);
    CHECK(web_job_claim(&c) == a);
    web_job_give_up(&c, a);
    CHECK(web_job_finish(&c, a));
    uint32_t b = web_job_begin(&c);
    web_job_ready(&c, b);
    CHECK(!web_job_finish(&c, a));           /* a late duplicate finish of a */
    CHECK(c.state == WEB_JOB_RUNNING);
    CHECK(!web_job_take(&c, b));
}

/* Posting fails: the change ends unless an earlier message has taken it up. */
static void test_post_fails(void)
{
    web_job_ctl_t c = { 0 };
    uint32_t a = web_job_begin(&c);
    web_job_ready(&c, a);
    CHECK(web_job_cancel(&c, a));
    CHECK(c.state == WEB_JOB_IDLE);
    CHECK(web_job_claim(&c) == 0);           /* a leftover message finds nothing */
    uint32_t b = web_job_begin(&c);
    web_job_ready(&c, b);
    CHECK(web_job_claim(&c) == b);           /* a leftover message took it up */
    CHECK(!web_job_cancel(&c, b));           /* so it is not cancelled under the store */
    CHECK(web_job_finish(&c, b));
    CHECK(web_job_take(&c, b));
}

/* The give-up races the end of the store: the result is still taken. */
static void test_deadline_race(void)
{
    web_job_ctl_t c = { 0 };
    uint32_t a = web_job_begin(&c);
    web_job_ready(&c, a);
    CHECK(web_job_claim(&c) == a);
    CHECK(web_job_finish(&c, a));            /* done just before the deadline check */
    CHECK(web_job_take(&c, a));              /* the handler's check at the deadline */
    CHECK(c.state == WEB_JOB_IDLE);
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "normal") == 0) {
        test_normal();
    } else if (strcmp(t, "late_result") == 0) {
        test_late_result();
    } else if (strcmp(t, "finish_wrong_seq") == 0) {
        test_finish_wrong_seq();
    } else if (strcmp(t, "post_fails") == 0) {
        test_post_fails();
    } else if (strcmp(t, "deadline_race") == 0) {
        test_deadline_race();
    } else {
        fprintf(stderr, "unknown test %s\n", t);
        return 2;
    }
    return s_fail != 0;
}
