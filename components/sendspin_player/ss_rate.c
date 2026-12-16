/*
 * Rate changes on the Sendspin player's audio output; see ss_rate.h.
 */

#include <string.h>

#include "ss_rate.h"

uint8_t ss_rate_bit(uint32_t rate_hz)
{
    switch (rate_hz) {
    case 44100: return 0x01;
    case 48000: return 0x02;
    case 88200: return 0x04;
    case 96000: return 0x08;
    default: return 0;
    }
}

void ss_rate_init(ss_rate_t *c)
{
    memset(c, 0, sizeof(*c));
}

void ss_rate_reset(ss_rate_t *c)
{
    c->state = SS_RATE_IDLE;
    c->want = 0;
    c->refused = 0;
    c->drain_until_us = 0;
    c->requested_at_us = 0;
}

static void fail(ss_rate_t *c)
{
    c->refused |= ss_rate_bit(c->want);
    c->failed++;
    c->state = SS_RATE_IDLE;
    c->want = 0;
}

ss_rate_act_t ss_rate_on_write(ss_rate_t *c, uint32_t write_rate, uint32_t pipe_rate, bool offered, uint32_t owed,
                               int64_t now_us, int64_t drain_limit_us)
{
    if (c->state == SS_RATE_REQUESTED && pipe_rate == c->want) {
        /*
         * The pipe runs at the rate asked for: the request is done, whatever
         * the rate of this write and however long the link took to stream
         * again. Checked before the timeout, which is for requests that
         * never reached the rate.
         */
        c->completed++;
        c->state = SS_RATE_IDLE;
        c->want = 0;
    }
    if (c->state == SS_RATE_REQUESTED && now_us - c->requested_at_us > SS_RATE_REQUEST_TIMEOUT_US) {
        fail(c);
    }
    if (write_rate == pipe_rate) {
        if (c->state == SS_RATE_DRAINING) {
            /* the stream went back to the pipe's rate before the request */
            c->state = SS_RATE_IDLE;
            c->want = 0;
        }
        return SS_RATE_ACT_WRITE;
    }
    uint8_t bit = ss_rate_bit(write_rate);
    if (!offered || bit == 0 || (c->refused & bit)) {
        return SS_RATE_ACT_DISCARD;
    }
    if (c->state == SS_RATE_REQUESTED) {
        /* one request at a time; its answer decides */
        return SS_RATE_ACT_DISCARD;
    }
    if (c->state == SS_RATE_IDLE || c->want != write_rate) {
        c->state = SS_RATE_DRAINING;
        c->want = write_rate;
        c->drain_until_us = now_us + drain_limit_us;
    }
    if (owed != 0 && now_us < c->drain_until_us) {
        return SS_RATE_ACT_WAIT;
    }
    c->state = SS_RATE_REQUESTED;
    c->requested_at_us = now_us;
    c->requests++;
    return SS_RATE_ACT_FORCE_REQUEST;
}

void ss_rate_on_result(ss_rate_t *c, uint32_t requested, uint32_t got, bool ok)
{
    if (c->state != SS_RATE_REQUESTED || requested != c->want) {
        return;
    }
    if (!ok || got != requested) {
        fail(c);
    }
}
