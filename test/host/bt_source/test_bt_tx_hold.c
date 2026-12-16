/*
 * Host tests of when the sender stops holding a packet the stack refused
 * (bt_tx_hold.h), with a model of the sender and the stream task's stop.
 */

#include <stdio.h>
#include <string.h>

#include "bt_tx_hold.h"
#include "check.h"

/* A short deficit: the packet is held while the queue has room. */
static void test_holds(void)
{
    CHECK(bt_tx_keep_holding(0, 40, false, false));
    CHECK(bt_tx_keep_holding(39, 40, false, false));
    CHECK(!bt_tx_keep_holding(40, 40, false, false));   /* the deficit lasts */
}

/* A refusal or a stop request ends the hold at once, whatever the queue. */
static void test_ends(void)
{
    CHECK(!bt_tx_keep_holding(0, 40, true, false));
    CHECK(!bt_tx_keep_holding(0, 40, false, true));
    CHECK(!bt_tx_keep_holding(1, 40, false, true));
}

/*
 * The transition: the peer stops acknowledging, so the stack refuses every
 * packet, and the stream task is then asked to stop. It queues no more
 * packets, only the end marker, and waits for the sender to reach it. The
 * sender must reach the marker in a bounded number of offers; with the
 * queue depth as the only limit it never would, as the queue does not
 * reach the wait depth again.
 */
static unsigned run_stop(unsigned depth, bool stop_seen)
{
    unsigned queued = 1;      /* the end marker behind the packet held */
    bool stop = false;
    for (unsigned offers = 1; offers <= 10000; offers++) {
        if (offers == 3) {
            stop = stop_seen;   /* the stop request arrives during the hold */
        }
        /* the stack refuses (its queue stays full) */
        if (!bt_tx_keep_holding(queued, depth, false, stop)) {
            return offers;      /* the packet goes; the next item is the marker */
        }
    }
    return 0;                   /* never released */
}

static void test_stop_releases(void)
{
    CHECK_EQ(run_stop(40, true), 3u);
    CHECK_EQ(run_stop(60, true), 3u);
    CHECK_EQ(run_stop(40, false), 0u);   /* without the stop request: held for ever */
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
        { "holds", test_holds },
        { "ends", test_ends },
        { "stop_releases", test_stop_releases },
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
