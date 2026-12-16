/*
 * Host tests of the Sendspin player's time-sync counters (ss_sync_track.c):
 * the recogniser of the library's log lines and the burst tracker. One
 * executable, one test per argument (see CMakeLists.txt).
 *
 * The formats are built the way ESP-IDF's log (version 1) builds them from
 * the library's macros: an optional colour code, the level letter,
 * " (%" PRIu32 ") %s: ", the library's format, the reset code and "\n".
 * The library's formats are copied from its source as the pieces in
 * ss_logtap_strings.h name them; tools/ci/check-logtap-strings.sh checks
 * those pieces against the library itself.
 */

#include <inttypes.h>
#include <string.h>

#include "check.h"
#include "ss_logtap_strings.h"
#include "ss_sync_track.h"

#define MS 1000LL
#define S  1000000LL

#define V1(letter, fmt)         letter " (%" PRIu32 ") %s: " fmt "\n"
#define V1_COLOUR(letter, fmt)  "\033[0;33m" letter " (%" PRIu32 ") %s: " fmt "\033[0m\n"

/* The library's lines (src/time_burst.cpp, src/sync_task.cpp). */
#define LIB_UNANSWERED "Time message %u/%u got no reply"
#define LIB_LOST_SYNC  "Lost sync (%" PRId64 "us off)"
#define LIB_DROPPING   "Dropping time response with non-positive max_error: %" PRId64 " us"

static void test_classify_lines(void)
{
    CHECK_EQ(ss_log_classify(V1("W", LIB_UNANSWERED), SS_LOGTAP_TAG_BURST), SS_LOG_UNANSWERED);
    CHECK_EQ(ss_log_classify(V1_COLOUR("W", LIB_UNANSWERED), SS_LOGTAP_TAG_BURST), SS_LOG_UNANSWERED);
    CHECK_EQ(ss_log_classify(V1("W", LIB_LOST_SYNC), SS_LOGTAP_TAG_SYNC), SS_LOG_LOST_SYNC);
    CHECK_EQ(ss_log_classify(V1_COLOUR("W", LIB_LOST_SYNC), SS_LOGTAP_TAG_SYNC), SS_LOG_LOST_SYNC);
    /* An error line with the same text would count too. */
    CHECK_EQ(ss_log_classify(V1("E", LIB_LOST_SYNC), SS_LOGTAP_TAG_SYNC), SS_LOG_LOST_SYNC);
    CHECK(ss_log_v1_warning(V1("W", LIB_UNANSWERED)));
    CHECK(ss_log_v1_warning(V1_COLOUR("E", LIB_UNANSWERED)));
}

static void test_classify_other(void)
{
    /* Other levels. */
    CHECK(!ss_log_v1_warning(V1("I", LIB_UNANSWERED)));
    CHECK(!ss_log_v1_warning(V1("D", LIB_UNANSWERED)));
    CHECK_EQ(ss_log_classify(V1("I", LIB_UNANSWERED), SS_LOGTAP_TAG_BURST), SS_LOG_NONE);
    CHECK_EQ(ss_log_classify(V1_COLOUR("D", LIB_LOST_SYNC), SS_LOGTAP_TAG_SYNC), SS_LOG_NONE);
    /* Not the v1 layout, or no format at all. */
    CHECK(!ss_log_v1_warning("W " LIB_UNANSWERED "\n"));
    CHECK(!ss_log_v1_warning("\033[0;33"));
    CHECK(!ss_log_v1_warning(NULL));
    CHECK_EQ(ss_log_classify("W " LIB_UNANSWERED "\n", SS_LOGTAP_TAG_BURST), SS_LOG_NONE);
    /* The right text under another tag, and a tag that is not the library's. */
    CHECK_EQ(ss_log_classify(V1("W", LIB_UNANSWERED), SS_LOGTAP_TAG_SYNC), SS_LOG_NONE);
    CHECK_EQ(ss_log_classify(V1("W", LIB_LOST_SYNC), SS_LOGTAP_TAG_BURST), SS_LOG_NONE);
    CHECK_EQ(ss_log_classify(V1("W", LIB_UNANSWERED), "sendspin.time_burst2"), SS_LOG_NONE);
    CHECK_EQ(ss_log_classify(V1("W", LIB_UNANSWERED), "BT_L2CAP"), SS_LOG_NONE);
    CHECK_EQ(ss_log_classify(V1("W", LIB_UNANSWERED), NULL), SS_LOG_NONE);
    /* Other warnings of the same tags. */
    CHECK_EQ(ss_log_classify(V1("W", LIB_DROPPING), SS_LOGTAP_TAG_BURST), SS_LOG_NONE);
    CHECK_EQ(ss_log_classify(V1("W", "Sync task thread already started"), SS_LOGTAP_TAG_SYNC), SS_LOG_NONE);
}

static void fresh(ss_track_t *t)
{
    ss_track_init(t);
    ss_track_set_schedule(t, 9000, 8);
}

static void test_counters(void)
{
    ss_track_t t;
    fresh(&t);
    CHECK_EQ(t.bursts, 0);
    ss_track_burst_done(&t, 10 * S);
    ss_track_burst_done(&t, 19 * S);
    ss_track_unanswered(&t, 27 * S, 3, 8);
    ss_track_unanswered(&t, 28 * S, 4, 8);
    ss_track_burst_done(&t, 28 * S + 100 * MS);
    ss_track_lost_sync(&t);
    CHECK_EQ(t.bursts, 3);
    CHECK_EQ(t.unanswered, 2);
    CHECK_EQ(t.lost_sync, 1);
    CHECK_EQ(t.last_done_us, 28 * S + 100 * MS);
    /* A release counts nothing. */
    ss_track_burst_released(&t, 40 * S);
    CHECK_EQ(t.bursts, 3);
    /* Forgetting the timing keeps the counters, and so does a new schedule. */
    ss_track_reset_timing(&t);
    ss_track_set_schedule(&t, 5000, 10);
    CHECK_EQ(t.bursts, 3);
    CHECK_EQ(t.unanswered, 2);
    CHECK_EQ(t.lost_sync, 1);
}

static void test_schedule(void)
{
    ss_track_t t;
    fresh(&t);
    CHECK_EQ(t.interval_us, 9 * S);
    CHECK_EQ(t.msg_wait_us, 1 * S);
    CHECK_EQ(t.burst_max_us, 8 * S);
    /* Nothing known: nothing to wait for. */
    CHECK_EQ(ss_track_wait_us(&t, 5 * S, 3 * S), 0);
    ss_track_set_schedule(&t, 9000, 0);
    CHECK_EQ(t.size, 1);
}

/* Start and end seen (no stream holds high performance). */
static void test_exact_burst(void)
{
    ss_track_t t;
    fresh(&t);
    const int64_t t0 = 100 * S;
    ss_track_burst_start(&t, t0);
    CHECK(t.open);
    /* Running: wait for its longest end. */
    CHECK_EQ(ss_track_wait_us(&t, t0 + 10 * MS, 0), 8 * S - 10 * MS);
    ss_track_burst_released(&t, t0 + 50 * MS);
    CHECK(!t.open);
    CHECK_EQ(t.due_us, t0 + 9 * S);
    /* Between bursts: free unless the next one is due within the window. */
    CHECK_EQ(ss_track_wait_us(&t, t0 + 1 * S, 2 * S), 0);
    CHECK_EQ(ss_track_wait_us(&t, t0 + 6900 * MS, 2 * S), 0);
    CHECK_EQ(ss_track_wait_us(&t, t0 + 7500 * MS, 2 * S), 2 * S);
    /* Inside the predicted burst, before its grace has passed. */
    CHECK_EQ(ss_track_wait_us(&t, t0 + 9100 * MS, 0), 400 * MS);
}

/* The request at a stream start is the stream's. */
static void test_stream_request(void)
{
    ss_track_t t;
    fresh(&t);
    ss_track_burst_done(&t, 50 * S); /* due at 59 s */
    ss_track_burst_start(&t, 52 * S);
    ss_track_start_was_stream(&t);
    CHECK(!t.open);
    CHECK_EQ(t.due_us, 59 * S);
    CHECK_EQ(ss_track_wait_us(&t, 53 * S, 1 * S), 0);
    /* A start with an unanswered message is a burst and stays. */
    fresh(&t);
    ss_track_burst_start(&t, 52 * S);
    ss_track_unanswered(&t, 53 * S, 1, 8);
    ss_track_start_was_stream(&t);
    CHECK(t.open);
    CHECK_EQ(t.start_us, 52 * S);
}

/* During a stream: only the library's report of the end is seen. */
static void test_burst_done_only(void)
{
    ss_track_t t;
    fresh(&t);
    ss_track_burst_done(&t, 20 * S);
    CHECK_EQ(t.due_us, 29 * S);
    CHECK_EQ(ss_track_wait_us(&t, 27500 * MS, 1 * S), 0);
    CHECK_EQ(ss_track_wait_us(&t, 28 * S, 1 * S), 1500 * MS);
}

/* Release and report of one burst: the second does not move the schedule. */
static void test_same_burst(void)
{
    ss_track_t t;
    fresh(&t);
    ss_track_burst_start(&t, 30 * S);
    ss_track_burst_released(&t, 30 * S + 40 * MS);
    ss_track_burst_done(&t, 30 * S + 45 * MS);
    CHECK_EQ(t.due_us, 39 * S);
    CHECK_EQ(t.bursts, 1);
    /* A report a second later is another burst. */
    ss_track_burst_done(&t, 31 * S + 50 * MS);
    CHECK_EQ(t.due_us, 40 * S + 50 * MS);
}

/* Start not seen: the first unanswered message places it. */
static void test_unanswered_first(void)
{
    ss_track_t t;
    fresh(&t);
    const int64_t u = 200 * S;
    ss_track_unanswered(&t, u, 1, 8);
    CHECK(t.open);
    CHECK(!t.start_exact);
    CHECK_EQ(t.start_us, u - 1 * S);
    /* Open until the next message's deadline and the grace. */
    CHECK_EQ(ss_track_wait_us(&t, u + 200 * MS, 0), 1300 * MS);
    /* A second unanswered message extends it. */
    ss_track_unanswered(&t, u + 1 * S, 2, 8);
    CHECK_EQ(t.open_unanswered, 2);
    CHECK_EQ(ss_track_wait_us(&t, u + 2 * S, 0), 500 * MS);
    /* The rest answered: the end is reported; the start stays the estimate. */
    ss_track_burst_done(&t, u + 1100 * MS);
    CHECK(!t.open);
    CHECK_EQ(t.due_us, u - 1 * S + 9 * S);
}

/* The last message without a reply ends the burst. */
static void test_unanswered_last(void)
{
    ss_track_t t;
    fresh(&t);
    const int64_t u = 300 * S;
    ss_track_unanswered(&t, u, 8, 8);
    CHECK(!t.open);
    CHECK_EQ(t.due_us, u - 1 * S + 9 * S);
    /* The library's report of the same burst counts it but keeps the schedule. */
    ss_track_burst_done(&t, u + 5 * MS);
    CHECK_EQ(t.bursts, 1);
    CHECK_EQ(t.due_us, u + 8 * S);
}

/* A seen start keeps its own bound and its time. */
static void test_unanswered_exact(void)
{
    ss_track_t t;
    fresh(&t);
    ss_track_burst_start(&t, 400 * S);
    ss_track_unanswered(&t, 401 * S, 1, 8);
    CHECK(t.start_exact);
    CHECK_EQ(t.start_us, 400 * S);
    CHECK_EQ(t.open_until_us, 408 * S);
    ss_track_burst_released(&t, 403 * S);
    CHECK_EQ(t.due_us, 409 * S);
    CHECK_EQ(t.unanswered, 1);
}

/* An estimated burst whose end was never seen. */
static void test_stale_open(void)
{
    ss_track_t t;
    fresh(&t);
    const int64_t u = 500 * S;
    ss_track_unanswered(&t, u, 3, 8);
    /* Past its bound it is taken as over; the next is due one interval after its start. */
    CHECK_EQ(ss_track_wait_us(&t, u + 2 * S, 1 * S), 0);
    CHECK_EQ(ss_track_wait_us(&t, u + 7 * S, 1 * S), 1500 * MS);
}

/* Bursts that left no trace are assumed on schedule. */
static void test_on_schedule(void)
{
    ss_track_t t;
    fresh(&t);
    ss_track_burst_done(&t, 0 + 1 * S); /* due 10 s */
    /* Three intervals later and past the grace: the next is due at 37 s. */
    const int64_t now = 28 * S + 600 * MS;
    CHECK_EQ(ss_track_wait_us(&t, now, 1 * S), 0);
    CHECK_EQ(ss_track_wait_us(&t, 36 * S, 1 * S), 1500 * MS);
    /* Within the grace of a predicted burst: wait for it. */
    CHECK_EQ(ss_track_wait_us(&t, 37 * S + 100 * MS, 0), 400 * MS);
    /* Just after it: the one after next. */
    CHECK_EQ(ss_track_wait_us(&t, 37 * S + 500 * MS, 8 * S), 0);
    CHECK_EQ(ss_track_wait_us(&t, 37 * S + 500 * MS, 9 * S), 9 * S);
}

static void test_reset_timing(void)
{
    ss_track_t t;
    fresh(&t);
    ss_track_burst_start(&t, 10 * S);
    ss_track_reset_timing(&t);
    CHECK(!t.open);
    CHECK_EQ(ss_track_wait_us(&t, 11 * S, 20 * S), 0);
    ss_track_burst_done(&t, 20 * S);
    ss_track_reset_timing(&t);
    CHECK_EQ(ss_track_wait_us(&t, 28 * S, 2 * S), 0);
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
        { "classify_lines", test_classify_lines },
        { "classify_other", test_classify_other },
        { "counters", test_counters },
        { "schedule", test_schedule },
        { "exact_burst", test_exact_burst },
        { "stream_request", test_stream_request },
        { "burst_done_only", test_burst_done_only },
        { "same_burst", test_same_burst },
        { "unanswered_first", test_unanswered_first },
        { "unanswered_last", test_unanswered_last },
        { "unanswered_exact", test_unanswered_exact },
        { "stale_open", test_stale_open },
        { "on_schedule", test_on_schedule },
        { "reset_timing", test_reset_timing },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            char name[64];
            snprintf(name, sizeof(name), "sendspin_player.%s", argv[1]);
            return check_result(name);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
