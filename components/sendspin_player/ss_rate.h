/*
 * ss_rate: what the Sendspin player's audio output does with a write whose
 * sampling rate is offered but is not the rate of the pipe (the rate the
 * speaker link runs). Pure logic, no ESP-IDF or library dependency, owned
 * by the library's sync task (the one that calls the audio output); host
 * tested as sendspin.rate_change.
 *
 * Sequence for a write at an offered rate R that is not the pipe's rate:
 *   1. Drain: the audio of the old rate still in the pipe and in the packet
 *      the stream task prepared plays out. Writes at R take nothing (WAIT)
 *      until every frame still owed has been reported played, for at most
 *      the drain limit (the pipe depth plus a packet). A write may then
 *      block only up to its own timeout, the library's contract.
 *   2. Request: what is still owed is reported played now (the forced
 *      report: the library's accounting of queued audio takes reports in
 *      write order, so every frame of the old rate is reported before any
 *      frame of R), and the application is asked to run the link at R
 *      (FORCE_REQUEST, once).
 *   3. While the request runs, writes at R are discarded at real-time pace
 *      and reported played (DISCARD), as while the speaker link is down:
 *      the server's timeline never stalls.
 *   4. The request ends in one of two ways. The link runs at R and the
 *      pipe is retuned to R: the next write completes the request, whatever
 *      its rate and however late it comes, and one at R goes to the pipe
 *      (WRITE).
 *      Or it did not reach R (refused, failed, another rate reported, no
 *      answer within the request timeout): R is marked refused, and writes
 *      at R are discarded without a new request until the offer changes
 *      (the application withdraws R from the offer, which restarts the
 *      client). One request per rate and offer, never a request per write.
 *
 * A write at a rate that is not offered, or one refused, is discarded as
 * before (nothing resamples). A write at the pipe's rate is written; one
 * that arrives while a drain for another rate runs ends that drain.
 */

#ifndef SS_RATE_H
#define SS_RATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* No answer to a request within this time counts as a failure. */
#define SS_RATE_REQUEST_TIMEOUT_US  10000000LL

typedef enum {
    SS_RATE_IDLE = 0,
    SS_RATE_DRAINING,      /* old audio plays out before the request */
    SS_RATE_REQUESTED,     /* the link is asked for `want` */
} ss_rate_state_t;

typedef enum {
    SS_RATE_ACT_WRITE = 0,       /* the write's rate is the pipe's: write it */
    SS_RATE_ACT_DISCARD,         /* discard at real-time pace, report played */
    SS_RATE_ACT_WAIT,            /* take nothing now (old audio still playing out) */
    SS_RATE_ACT_FORCE_REQUEST,   /* report what is still owed as played, flush the pipe,
                                    ask for `want`, then discard this write */
} ss_rate_act_t;

typedef struct {
    ss_rate_state_t state;
    uint32_t want;               /* rate drained for or requested */
    uint8_t refused;             /* rates refused under the current offer (ss_rate_bit()) */
    int64_t drain_until_us;
    int64_t requested_at_us;
    uint32_t requests;           /* requests made */
    uint32_t completed;          /* requests that ended with the pipe at the rate */
    uint32_t failed;             /* requests that did not reach the rate */
} ss_rate_t;

/* Bit of a rate the bridge can run (44.1, 48, 88.2, 96 kHz); 0 for others. */
uint8_t ss_rate_bit(uint32_t rate_hz);

void ss_rate_init(ss_rate_t *c);

/* A new offer, or a new speaker link: forget refusals and any request in progress. */
void ss_rate_reset(ss_rate_t *c);

/*
 * A write at write_rate. pipe_rate: the pipe's rate now; offered: whether
 * write_rate is in the offer; owed: frames written and not yet reported;
 * drain_limit_us: the longest drain.
 */
ss_rate_act_t ss_rate_on_write(ss_rate_t *c, uint32_t write_rate, uint32_t pipe_rate, bool offered, uint32_t owed,
                               int64_t now_us, int64_t drain_limit_us);

/*
 * The answer to a request: requested is the rate asked for, got the rate
 * the link runs now, ok whether the request succeeded. An answer to an
 * earlier request (another rate) is ignored. Success leaves the state at
 * REQUESTED: the next write completes it once the pipe has been retuned.
 */
void ss_rate_on_result(ss_rate_t *c, uint32_t requested, uint32_t got, bool ok);

#ifdef __cplusplus
}
#endif

#endif /* SS_RATE_H */
