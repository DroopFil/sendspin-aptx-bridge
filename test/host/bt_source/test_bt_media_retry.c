/*
 * Host tests of the wait before a refused stream suspend is asked for
 * again (bt_media_retry.h).
 */

#include <stdio.h>
#include <string.h>

#include "bt_media_retry.h"
#include "check.h"

/* The first refusal waits; no request goes out before the wait is over. */
static void test_first_waits(void)
{
    int64_t now = 5000000;
    int64_t at = now + bt_suspend_retry_wait_us(1);
    CHECK(at > now);
    CHECK(!bt_suspend_due(now, at));
    CHECK(!bt_suspend_due(at - 1, at));
    CHECK(bt_suspend_due(at, at));
    CHECK(bt_suspend_due(now, 0));     /* no refusal pending */
}

/* Repeated refusals wait longer each time, up to the ceiling. */
static void test_backoff(void)
{
    int64_t prev = 0;
    for (unsigned n = 1; n <= 20; n++) {
        int64_t w = bt_suspend_retry_wait_us(n);
        CHECK(w >= prev);
        CHECK(w <= (int64_t)BT_SUSPEND_RETRY_MAX_MS * 1000);
        prev = w;
    }
    CHECK_EQ(bt_suspend_retry_wait_us(1), (int64_t)BT_SUSPEND_RETRY_FIRST_MS * 1000);
    CHECK(bt_suspend_retry_wait_us(2) > bt_suspend_retry_wait_us(1));
    CHECK_EQ(bt_suspend_retry_wait_us(20), (int64_t)BT_SUSPEND_RETRY_MAX_MS * 1000);
}

/* A start that stays refused for five seconds costs a bounded number of requests. */
static void test_bounded(void)
{
    int64_t t = 0, end = 5000000;
    unsigned requests = 0, refusals = 0;
    while (t < end) {
        requests++;
        refusals++;
        t += bt_suspend_retry_wait_us(refusals);
    }
    CHECK(requests <= 12);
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
        { "first_waits", test_first_waits },
        { "backoff", test_backoff },
        { "bounded", test_bounded },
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
