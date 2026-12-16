/*
 * Time-sync health of the Sendspin connection: counters and burst timing.
 *
 * Pure logic without ESP-IDF, no clock and no lock: the caller passes the
 * time and serialises the calls (ss_sync.c does both on the target; the host
 * tests call it directly).
 *
 * The library measures the server clock in bursts of time messages, one
 * burst per interval (time_burst_interval_ms from one burst's start to the
 * next's, time_burst_size messages, each waiting at most interval / (size
 * + 1) for its reply). What it tells the player:
 *   - a warning line for every message without a reply, with the message's
 *     index and the burst's size, and a warning line for every loss of sync
 *     (ss_log_classify() recognises them);
 *   - the end of every burst while the clock is synced (on_time_sync_updated);
 *   - its high-performance request and release, which bracket a burst
 *     exactly while no stream holds that request for playback.
 *
 * From that the tracker keeps
 *   - counters since boot: completed bursts, unanswered messages, losses of
 *     sync (the coexistence policy takes differences once per second);
 *   - whether a burst is open now and when the next one is due, so that a
 *     Bluetooth page, which takes most of the shared radio for its length,
 *     can wait for the time between two bursts (ss_track_wait_us()).
 *
 * A burst whose start was not seen is placed by its evidence: the first
 * unanswered message of a burst started its wait one message wait before
 * its line (the messages before it, without a line, were answered within
 * a round trip each), and a burst that ends with nothing seen before
 * started at its end. A burst that left no trace at all (answered while the
 * clock was not yet synced, or reported in the same report as the one
 * before) is assumed to have run on schedule. The estimates are off by
 * round trips, not by message waits; the caller keeps a margin around them
 * and bounds how long it defers a page.
 */

#ifndef SS_SYNC_TRACK_H
#define SS_SYNC_TRACK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A burst is expected to be over this long after its predicted start when nothing else is known. */
#define SS_TRACK_OPEN_GRACE_US   500000
/* Two burst ends closer than this are the same burst (release and sync report of one burst). */
#define SS_TRACK_SAME_BURST_US   1000000

typedef enum {
    SS_LOG_NONE = 0,
    SS_LOG_UNANSWERED,   /* a time message got no reply; arguments: index (1-based), burst size */
    SS_LOG_LOST_SYNC,    /* playback lost sync */
} ss_log_event_t;

/*
 * Recognise a line from the format ESP-IDF's log (version 1) hands to the
 * output function: "<level> (%lu) %s: <message>\n", optionally wrapped in
 * colour codes, with the time stamp and the tag as the first two
 * arguments. ss_log_v1_warning() tells from the format alone whether the
 * line is a warning or an error (the tag is then the second argument);
 * ss_log_classify() takes that format and the tag.
 */
bool ss_log_v1_warning(const char *fmt);
ss_log_event_t ss_log_classify(const char *fmt, const char *tag);

typedef struct {
    /* configuration */
    int64_t interval_us;      /* from one burst's start to the next's */
    int64_t msg_wait_us;      /* longest wait for one reply */
    int64_t burst_max_us;     /* longest burst: size message waits */
    uint8_t size;

    /* counters since boot */
    uint32_t bursts;          /* bursts completed (reported by the library) */
    uint32_t unanswered;      /* time messages without a reply */
    uint32_t lost_sync;       /* losses of sync */
    int64_t last_done_us;     /* end of the last completed burst; 0 none */

    /* timing */
    bool open;                /* a burst runs */
    bool start_exact;         /* ... and its start was seen */
    int64_t start_us;         /* its start, seen or estimated */
    int64_t open_until_us;    /* it is taken as running until then without further evidence */
    uint8_t open_unanswered;  /* unanswered messages of the running burst */
    bool due_known;
    int64_t due_us;           /* start of the next burst */
    int64_t last_end_us;      /* end of the last burst; 0 none */
} ss_track_t;

/* Counters at zero, nothing known of the timing. */
void ss_track_init(ss_track_t *t);

/*
 * Interval in ms and messages per burst as the client was configured; at
 * every client start (forgets the timing, keeps the counters).
 */
void ss_track_set_schedule(ss_track_t *t, uint32_t interval_ms, uint8_t size);

/* The connection or the client went away: forget the timing, keep the counters. */
void ss_track_reset_timing(ss_track_t *t);

/* High-performance request while no stream holds it: a burst starts now. */
void ss_track_burst_start(ss_track_t *t, int64_t now_us);

/*
 * A stream started right after a request: the request was the stream's,
 * not a burst's. Drops a start that has no other evidence.
 */
void ss_track_start_was_stream(ss_track_t *t);

/* High-performance release: no burst runs (counts nothing). */
void ss_track_burst_released(ss_track_t *t, int64_t now_us);

/* The library reported a completed burst. */
void ss_track_burst_done(ss_track_t *t, int64_t now_us);

/* Message `index` (1-based) of a burst of `size` got no reply. */
void ss_track_unanswered(ss_track_t *t, int64_t now_us, unsigned index, unsigned size);

void ss_track_lost_sync(ss_track_t *t);

/*
 * How long to wait before an activity of window_us (a page plus its margin)
 * can start without meeting a burst: 0 when no burst is running and none
 * is due within the window; otherwise the time until the running or the
 * due burst is expected to be over. 0 when nothing is known of the timing.
 */
int64_t ss_track_wait_us(const ss_track_t *t, int64_t now_us, int64_t window_us);

#ifdef __cplusplus
}
#endif

#endif /* SS_SYNC_TRACK_H */
