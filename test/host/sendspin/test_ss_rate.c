/*
 * sendspin.rate_change: the rate-change sequence of the Sendspin player's
 * audio output (components/sendspin_player/ss_rate.c), driven by a small
 * model of the output around it:
 *
 *   - writes arrive in chunks of 10 ms, twice as fast as real time (the
 *     library sends ahead); a write at the pipe's rate goes into the pipe
 *     (owed) while it has room (200 ms), one at another rate follows
 *     ss_rate_on_write();
 *   - the stream task drains the pipe in real time and reports what it
 *     played (owed falls), at the pipe's rate;
 *   - FORCE_REQUEST reports what is still owed (forced), flushes and asks
 *     the "link" for the rate; the link answers after a delay with success
 *     (the pipe is then retuned) or with a failure / another rate.
 *
 * Checks: every accepted frame is reported exactly once (written = reported
 * + forced, discarded frames reported as they are discarded); frames of the
 * old rate are all reported before the first frame of the new rate is
 * written; the drain never exceeds its limit; exactly one request per rate
 * change, none after a refusal until the offer changes; a write back at
 * the pipe's rate during a drain ends the drain without a request; a write
 * at a rate not offered is discarded without a request; a request without
 * an answer fails after the timeout.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "ss_rate.h"

#define CHUNK_MS   10
#define STEP_US    (CHUNK_MS * 1000 / 2)   /* time between two writes */
#define PIPE_MS    200
#define DRAIN_US   (225 * 1000)   /* pipe 200 ms + packet 25 ms */

typedef enum { LINK_OK = 0, LINK_REFUSE, LINK_OTHER, LINK_SILENT } link_answer_t;

typedef struct {
    ss_rate_t c;
    uint32_t pipe_rate;
    uint64_t pipe_fill;          /* frames in the pipe (owed) */
    uint64_t written, reported, forced, discarded;
    int64_t now;
    /* link */
    link_answer_t answer;
    uint32_t pending;            /* rate requested, 0 none */
    int64_t answer_at;
    unsigned requests_seen;
    bool new_rate_written;       /* a frame of the new rate went into the pipe */
    bool old_owed_at_new_write;  /* frames of the old rate still owed then */
    int64_t drain_started, drain_longest;
} sim_t;

static void sim_init(sim_t *s, uint32_t rate, link_answer_t answer)
{
    memset(s, 0, sizeof(*s));
    ss_rate_init(&s->c);
    s->pipe_rate = rate;
    s->answer = answer;
    s->drain_started = -1;
}

/* Time passes: the stream task plays out of the pipe, the link answers. */
static void sim_advance(sim_t *s, int64_t us)
{
    uint64_t play = (uint64_t)s->pipe_rate * (uint64_t)us / 1000000u;
    if (play > s->pipe_fill) {
        play = s->pipe_fill;
    }
    s->pipe_fill -= play;
    s->reported += play;
    s->now += us;
    if (s->pending != 0 && s->now >= s->answer_at) {
        uint32_t req = s->pending;
        s->pending = 0;
        switch (s->answer) {
        case LINK_OK:
            s->pipe_rate = req;   /* reconfigured; the pipe is retuned while empty */
            CHECK_EQ(s->pipe_fill, 0);
            ss_rate_on_result(&s->c, req, req, true);
            break;
        case LINK_REFUSE:
            ss_rate_on_result(&s->c, req, s->pipe_rate, false);
            break;
        case LINK_OTHER:
            ss_rate_on_result(&s->c, req, 44100, true);   /* another rate reported: a failure */
            break;
        case LINK_SILENT:
            break;
        }
    }
}

/* One write of CHUNK_MS at rate; the library retries what was not taken in the next round. */
static void sim_write(sim_t *s, uint32_t rate, bool offered)
{
    uint32_t frames = rate * CHUNK_MS / 1000u;
    ss_rate_act_t a = ss_rate_on_write(&s->c, rate, s->pipe_rate, offered, (uint32_t)s->pipe_fill, s->now, DRAIN_US);
    if (s->c.state == SS_RATE_DRAINING) {
        if (s->drain_started < 0) {
            s->drain_started = s->now;
        }
        if (s->now - s->drain_started > s->drain_longest) {
            s->drain_longest = s->now - s->drain_started;
        }
    } else {
        s->drain_started = -1;
    }
    switch (a) {
    case SS_RATE_ACT_WRITE:
        if (rate != s->pipe_rate) {
            CHECK(!"write at a rate other than the pipe's");
        }
        if (!s->new_rate_written && s->c.completed > 0) {
            s->new_rate_written = true;
        }
        /* without room the write is not taken and the library retries it */
        if (s->pipe_fill + frames <= (uint64_t)s->pipe_rate * PIPE_MS / 1000u) {
            s->pipe_fill += frames;
            s->written += frames;
        }
        break;
    case SS_RATE_ACT_DISCARD:
        s->discarded += frames;
        break;
    case SS_RATE_ACT_WAIT:
        break;
    case SS_RATE_ACT_FORCE_REQUEST:
        s->forced += s->pipe_fill;
        s->pipe_fill = 0;
        s->requests_seen++;
        s->pending = rate;
        s->answer_at = s->now + 300000;   /* reconfiguration takes a while */
        s->discarded += frames;
        break;
    }
    sim_advance(s, STEP_US);
}

static void check_accounting(const sim_t *s)
{
    CHECK_EQ(s->written, s->reported + s->forced + s->pipe_fill);
}

/* 48 kHz stream, then 96 kHz: drain, one request, discard, resume at 96 kHz. */
static void change_ok(void)
{
    sim_t s;
    sim_init(&s, 48000, LINK_OK);
    for (int i = 0; i < 100; i++) {
        sim_write(&s, 48000, true);   /* fills the pipe ahead of real time */
    }
    uint64_t written_48 = s.written;
    for (int i = 0; i < 200; i++) {
        uint64_t owed_before = s.pipe_fill;
        uint32_t completed_before = s.c.completed;
        sim_write(&s, 96000, true);
        if (s.c.completed != completed_before) {
            /* first frame of the new rate: nothing of the old rate still owed */
            CHECK_EQ(owed_before, 0);
        }
    }
    CHECK_EQ(s.requests_seen, 1);
    CHECK_EQ(s.c.requests, 1);
    CHECK_EQ(s.c.completed, 1);
    CHECK_EQ(s.c.failed, 0);
    CHECK_EQ(s.pipe_rate, 96000);
    CHECK(s.written > written_48);
    CHECK(s.discarded > 0);
    CHECK(s.drain_longest <= DRAIN_US);
    check_accounting(&s);
}

/* The pipe never drains in time (the stream task stopped): the drain ends at its limit with a forced report. */
static void drain_timeout(void)
{
    sim_t s;
    sim_init(&s, 44100, LINK_OK);
    for (int i = 0; i < 20; i++) {
        sim_write(&s, 44100, true);
    }
    uint64_t owed = s.pipe_fill;
    CHECK(owed > 0);
    /* nothing plays from here on: write at the new rate without advancing the stream task */
    int64_t start = s.now;
    ss_rate_act_t a;
    do {
        a = ss_rate_on_write(&s.c, 96000, s.pipe_rate, true, (uint32_t)s.pipe_fill, s.now, DRAIN_US);
        s.now += STEP_US;
    } while (a == SS_RATE_ACT_WAIT && s.now - start < 10 * DRAIN_US);
    CHECK_EQ(a, SS_RATE_ACT_FORCE_REQUEST);
    CHECK(s.now - start <= DRAIN_US + STEP_US);
    CHECK_EQ(s.c.state, SS_RATE_REQUESTED);
}

/* A refused rate: one request, then discarded without another until the offer changes. */
static void refused(link_answer_t answer)
{
    sim_t s;
    sim_init(&s, 48000, answer);
    for (int i = 0; i < 50; i++) {
        sim_write(&s, 48000, true);
    }
    for (int i = 0; i < 300; i++) {
        sim_write(&s, 96000, true);
    }
    CHECK_EQ(s.requests_seen, 1);
    CHECK_EQ(s.c.failed, 1);
    CHECK_EQ(s.c.completed, 0);
    CHECK(s.c.refused & ss_rate_bit(96000));
    CHECK_EQ(s.pipe_rate, 48000);
    check_accounting(&s);
    /* the offer changes (96 kHz withdrawn, client restarted): a later offer may ask again */
    ss_rate_reset(&s.c);
    CHECK_EQ(s.c.refused, 0);
    s.answer = LINK_OK;
    for (int i = 0; i < 100; i++) {
        sim_write(&s, 96000, true);
    }
    CHECK_EQ(s.requests_seen, 2);
    CHECK_EQ(s.pipe_rate, 96000);
}

/* No answer at all: the request fails after the timeout, no repeat. */
static void silent(void)
{
    sim_t s;
    sim_init(&s, 48000, LINK_SILENT);
    for (int64_t t = 0; t < SS_RATE_REQUEST_TIMEOUT_US + 2000000; t += STEP_US) {
        sim_write(&s, 88200, true);
    }
    CHECK_EQ(s.requests_seen, 1);
    CHECK_EQ(s.c.failed, 1);
    CHECK(s.c.refused & ss_rate_bit(88200));
    check_accounting(&s);
}

/* A drain interrupted by the old rate coming back: no request. */
static void back_to_pipe_rate(void)
{
    sim_t s;
    sim_init(&s, 48000, LINK_OK);
    for (int i = 0; i < 30; i++) {
        sim_write(&s, 48000, true);
    }
    sim_write(&s, 96000, true);
    CHECK_EQ(s.c.state, SS_RATE_DRAINING);
    sim_write(&s, 48000, true);
    CHECK_EQ(s.c.state, SS_RATE_IDLE);
    CHECK_EQ(s.requests_seen, 0);
    check_accounting(&s);
}

/* Not offered, or a rate the bridge cannot run: discarded, never requested. */
static void not_offered(void)
{
    sim_t s;
    sim_init(&s, 48000, LINK_OK);
    for (int i = 0; i < 50; i++) {
        sim_write(&s, 96000, false);
        sim_write(&s, 32000, true);
    }
    CHECK_EQ(s.requests_seen, 0);
    CHECK_EQ(s.written, 0);
    CHECK(s.discarded > 0);
    CHECK_EQ(ss_rate_bit(32000), 0);
    CHECK_EQ(ss_rate_bit(44100) | ss_rate_bit(48000) | ss_rate_bit(88200) | ss_rate_bit(96000), 0x0F);
}

/* A stale answer (another rate) is ignored. */
static void stale_answer(void)
{
    ss_rate_t c;
    ss_rate_init(&c);
    CHECK_EQ(ss_rate_on_write(&c, 96000, 48000, true, 0, 0, DRAIN_US), SS_RATE_ACT_FORCE_REQUEST);
    ss_rate_on_result(&c, 88200, 48000, false);
    CHECK_EQ(c.state, SS_RATE_REQUESTED);
    CHECK_EQ(c.failed, 0);
    /* a second new rate while the first request runs: discarded, no second request */
    CHECK_EQ(ss_rate_on_write(&c, 88200, 48000, true, 0, 1000, DRAIN_US), SS_RATE_ACT_DISCARD);
    CHECK_EQ(c.requests, 1);
    ss_rate_on_result(&c, 96000, 96000, true);
    CHECK_EQ(ss_rate_on_write(&c, 96000, 96000, true, 0, 2000, DRAIN_US), SS_RATE_ACT_WRITE);
    CHECK_EQ(c.completed, 1);
    CHECK_EQ(c.state, SS_RATE_IDLE);
}

/*
 * The pipe was retuned in time, but the first write after it comes later
 * than the request timeout (the link took long to stream again, writes at
 * the new rate were discarded meanwhile): the request completes, and the
 * rate it reached is not marked refused.
 */
static void late_first_write(void)
{
    ss_rate_t c;
    ss_rate_init(&c);
    CHECK_EQ(ss_rate_on_write(&c, 96000, 48000, true, 0, 0, DRAIN_US), SS_RATE_ACT_FORCE_REQUEST);
    ss_rate_on_result(&c, 96000, 96000, true);   /* pipe retuned to 96 kHz soon after */
    CHECK_EQ(ss_rate_on_write(&c, 96000, 96000, true, 0, SS_RATE_REQUEST_TIMEOUT_US + 2000000, DRAIN_US),
             SS_RATE_ACT_WRITE);
    CHECK_EQ(c.completed, 1);
    CHECK_EQ(c.failed, 0);
    CHECK_EQ(c.refused, 0);
    CHECK_EQ(c.state, SS_RATE_IDLE);
}

/*
 * The stream goes back to the old rate while the link changes to the new
 * one: once the pipe runs at the new rate the request is done, and the old
 * rate is asked for in turn, without the new rate being refused.
 */
static void back_after_change(void)
{
    ss_rate_t c;
    ss_rate_init(&c);
    CHECK_EQ(ss_rate_on_write(&c, 96000, 48000, true, 0, 0, DRAIN_US), SS_RATE_ACT_FORCE_REQUEST);
    /* the old rate again, before the link has changed: written as before */
    CHECK_EQ(ss_rate_on_write(&c, 48000, 48000, true, 0, 1000, DRAIN_US), SS_RATE_ACT_WRITE);
    ss_rate_on_result(&c, 96000, 96000, true);   /* the pipe now runs at 96 kHz */
    CHECK_EQ(ss_rate_on_write(&c, 48000, 96000, true, 0, 300000, DRAIN_US), SS_RATE_ACT_FORCE_REQUEST);
    CHECK_EQ(c.completed, 1);
    CHECK_EQ(c.failed, 0);
    CHECK_EQ(c.refused, 0);
    CHECK_EQ(c.requests, 2);
    CHECK_EQ(c.want, 48000);
}

int main(void)
{
    change_ok();
    drain_timeout();
    refused(LINK_REFUSE);
    refused(LINK_OTHER);
    silent();
    back_to_pipe_rate();
    not_offered();
    stale_answer();
    late_first_write();
    back_after_change();
    return check_result("sendspin.rate_change");
}
