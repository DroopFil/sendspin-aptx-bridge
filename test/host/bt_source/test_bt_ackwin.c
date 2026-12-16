/*
 * Completion record of the Bluetooth send path (bt_ackwin.h): matching of
 * hand-overs and completions, the position bins, and the edge against the
 * middle of the Bluetooth part.
 */

#include <stdio.h>
#include <string.h>

#include "bt_ackwin.h"
#include "check.h"

#define PER 100000u   /* period, us */
#define WIN 30000u    /* Wi-Fi window [0, 30 ms) */

static ackw_t s_a;

static void test_where(void)
{
    CHECK_EQ(ackw_where_done(50000, WIN, PER, 10000), 0u);
    CHECK_EQ(ackw_where_done(97000, WIN, PER, 4000), 1u);   /* done inside the next Wi-Fi window */
    CHECK_EQ(ackw_where_done(97000, WIN, PER, 34000), 2u);  /* done in the next Bluetooth part */
}

static void test_edge_vs_mid(void)
{
    ackw_init(&s_a, 4);
    uint32_t t = 1000000;
    /* A packet handed in the middle, done 3 ms later. */
    ackw_sent(&s_a, 5, 671, t, true, 65000, WIN, PER);
    ackw_done(&s_a, 5, 1, t + 3000, true, 68000, WIN, PER);
    /* A packet handed 2 ms before the window opens, done in the next Bluetooth part. */
    t += 100000;
    ackw_sent(&s_a, 5, 671, t, true, 98000, WIN, PER);
    ackw_done(&s_a, 5, 1, t + 33000, true, 31000, WIN, PER);
    CHECK_EQ(s_a.st.mid_n, 1u);
    CHECK_EQ(s_a.st.mid_after, 0u);
    CHECK_EQ(s_a.st.edge_n, 1u);
    CHECK_EQ(s_a.st.edge_after, 1u);
    CHECK_EQ(s_a.st.edge_next_bt, 1u);
    CHECK_EQ(s_a.st.pos[98].n, 1u);
    CHECK_EQ(s_a.st.pos[98].lat_ms_sum, 33u);
    CHECK_EQ(s_a.st.pos[65].lat_ms_sum, 3u);
    CHECK_EQ(s_a.st.done_media, 2u);
}

static void test_fifo_and_handles(void)
{
    ackw_init(&s_a, 4);
    /* A small packet first: no audio handle yet, not recorded. */
    ackw_sent(&s_a, 5, 20, 10, true, 40000, WIN, PER);
    CHECK_EQ(s_a.st.sent, 0u);
    ackw_sent(&s_a, 5, 671, 100, true, 40000, WIN, PER);
    ackw_sent(&s_a, 5, 20, 200, true, 40100, WIN, PER);   /* signalling on the audio link: in order */
    ackw_sent(&s_a, 5, 671, 300, false, 0, 0, 0);          /* no window known */
    ackw_sent(&s_a, 7, 671, 400, true, 40300, WIN, PER);   /* another link takes over as audio */
    CHECK_EQ(s_a.handle, 7);
    ackw_done(&s_a, 5, 3, 1000, true, 41000, WIN, PER);          /* not the audio link now: ignored */
    CHECK_EQ(s_a.st.done, 0u);
    ackw_done(&s_a, 7, 5, 1000, true, 41000, WIN, PER);          /* more than in flight: matched in order */
    CHECK_EQ(s_a.st.done, 4u);
    CHECK_EQ(s_a.st.unmatched, 1u);
    CHECK_EQ(s_a.st.no_pos, 1u);
    for (unsigned i = 0; i < ACKW_FIFO + 3; i++) {
        ackw_sent(&s_a, 7, 671, 2000 + i, true, 40000, WIN, PER);
    }
    CHECK_EQ(s_a.st.fifo_full, 3u);
}

static void test_per_window(void)
{
    ackw_init(&s_a, 4);
    uint32_t t = 5000000;
    /* Window A: 3 completions; window B: 2; window C opens the count of B. */
    for (unsigned w = 0; w < 3; w++) {
        unsigned k = w == 0 ? 3u : w == 1 ? 2u : 1u;
        for (unsigned i = 0; i < k; i++) {
            uint32_t pos = WIN + 5000u + 10000u * i;
            ackw_sent(&s_a, 5, 671, t + pos - 2000u, true, pos - 2000u, WIN, PER);
            ackw_done(&s_a, 5, 1, t + pos, true, pos, WIN, PER);
        }
        t += PER;
    }
    CHECK_EQ(s_a.st.perwin[3], 1u);
    CHECK_EQ(s_a.st.perwin[2], 1u);
    CHECK_EQ(s_a.st.windows, 2u);
    /* Each part's first completion 5 ms after its opening; the last of the
     * parts at 25 and 15 ms of a 70 ms part (gaps over 31 ms: the last
     * bin), nothing left in the controller. */
    CHECK_EQ(s_a.st.first_gap[5], 3u);
    CHECK_EQ(s_a.st.end_gap_empty[ACKW_GAP_BINS - 1], 2u);
    CHECK_EQ(s_a.st.k_n[0], 3u);
    CHECK_EQ(s_a.st.k_int_us[0], 15000u);
    CHECK_EQ(s_a.st.k_n[1], 2u);
    CHECK_EQ(s_a.st.k_int_us[1], 20000u);
    /* both closed parts of the one length, none busy at its end */
    CHECK_EQ(s_a.st.lens[0].len_ms, (PER - WIN + 500u) / 1000u);
    CHECK_EQ(s_a.st.lens[0].parts, 2u);
    CHECK_EQ(s_a.st.lens[0].done, 5u);
    CHECK_EQ(s_a.st.lens[0].busy_parts, 0u);
    CHECK_EQ(s_a.st.lens[1].parts, 0u);
}

/* Parts of two lengths (another share in force) are counted apart. */
static void test_by_length(void)
{
    ackw_init(&s_a, 4);
    uint32_t t = 5000000;
    for (unsigned w = 0; w < 5; w++) {
        uint32_t win = w < 2 ? WIN : WIN / 2u;
        unsigned k = w < 2 ? 2u : 3u;
        for (unsigned i = 0; i < k; i++) {
            uint32_t pos = win + 5000u + 10000u * i;
            ackw_sent(&s_a, 5, 671, t + pos - 2000u, true, pos - 2000u, win, PER);
            if (i + 1u == k) {
                ackw_sent(&s_a, 5, 671, t + pos - 1000u, true, pos - 1000u, win, PER); /* left at the end */
            }
            ackw_done(&s_a, 5, 1, t + pos, true, pos, win, PER);
        }
        t += PER;
    }
    CHECK_EQ(s_a.st.lens[0].parts, 2u);
    CHECK_EQ(s_a.st.lens[0].done, 4u);
    CHECK_EQ(s_a.st.lens[1].len_ms, (PER - WIN / 2u + 500u) / 1000u);
    CHECK_EQ(s_a.st.lens[1].parts, 2u); /* the last part is still open */
    CHECK_EQ(s_a.st.lens[1].done, 6u);
}

/* A backlog at the part's end: the stretch without completions is counted
 * apart, and the depth at each hand-over is recorded. */
static void test_end_gap_backlog(void)
{
    ackw_init(&s_a, 4);
    uint32_t t = 9000000;
    /* Three packets handed at the opening; two done, one left at the end. */
    for (unsigned i = 0; i < 3; i++) {
        ackw_sent(&s_a, 5, 671, t + WIN + i, true, WIN + i, WIN, PER);
    }
    CHECK_EQ(s_a.st.depth[0], 1u);
    CHECK_EQ(s_a.st.depth[1], 1u);
    CHECK_EQ(s_a.st.depth[2], 1u);
    ackw_done(&s_a, 5, 1, t + WIN + 4000, true, WIN + 4000, WIN, PER);
    ackw_done(&s_a, 5, 1, t + PER - 6500, true, PER - 6500, WIN, PER);
    /* The third completes in the next part. */
    ackw_done(&s_a, 5, 1, t + PER + WIN + 3000, true, WIN + 3000, WIN, PER);
    CHECK_EQ(s_a.st.windows, 1u);
    CHECK_EQ(s_a.st.end_gap_backlog[6], 1u);
    CHECK_EQ(s_a.st.k_depth[1], 1u);
}

/* A hand-over whose completion never came does not shift later matches. */
static void test_stale(void)
{
    ackw_init(&s_a, 4);
    ackw_sent(&s_a, 5, 671, 1000, true, 40000, WIN, PER);
    ackw_sent(&s_a, 5, 671, 5000000, true, 40000, WIN, PER);
    ackw_done(&s_a, 5, 1, 5004000, true, 44000, WIN, PER);
    CHECK_EQ(s_a.st.stale, 1u);
    CHECK_EQ(s_a.st.lat_max_us, 4000u);
    CHECK_EQ(s_a.count, 0u);
}

/* Clearing keeps the hand-overs in flight matched; forgetting them (a
 * record that starts) counts their completions as unmatched. */
static void test_clear_forget(void)
{
    ackw_init(&s_a, 4);
    ackw_sent(&s_a, 5, 671, 1000, true, 40000, WIN, PER);
    ackw_sent(&s_a, 5, 671, 2000, true, 41000, WIN, PER);
    ackw_clear(&s_a);
    CHECK_EQ(s_a.st.sent, 0u);
    ackw_done(&s_a, 5, 1, 5000, true, 44000, WIN, PER);
    CHECK_EQ(s_a.st.done_media, 1u);
    CHECK_EQ(s_a.st.lat_max_us, 4000u);
    ackw_forget(&s_a);
    ackw_done(&s_a, 5, 1, 6000, true, 45000, WIN, PER);
    CHECK_EQ(s_a.st.unmatched, 1u);
    CHECK_EQ(s_a.st.done_media, 1u);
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
        { "where", test_where },
        { "edge_vs_mid", test_edge_vs_mid },
        { "fifo_and_handles", test_fifo_and_handles },
        { "per_window", test_per_window },
        { "end_gap_backlog", test_end_gap_backlog },
        { "stale", test_stale },
        { "by_length", test_by_length },
        { "clear_forget", test_clear_forget },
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
