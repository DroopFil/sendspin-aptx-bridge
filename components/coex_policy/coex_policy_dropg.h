/*
 * Drop guard of the proven table: leave the top LDAC level while the
 * Bluetooth sender itself cannot deliver (header only, host tested).
 *
 * On the proven table the level follows the valve (coex_policy_valve.h),
 * which watches the audio held on the device, i.e. the receive side.
 * Nothing else watches the send side: when the link to
 * the speaker cannot carry the top level (the peer farther away, a body in
 * the path), the sender's queue fills and whole packets are dropped every
 * second, each an audible gap, while the level stays where it is.
 *
 * The guard counts the packets the sender could not hand on (the policy's
 * refused count) once a second. At the top level, outside the first
 * start_s seconds of a stream and while the valve is steady, drops of at
 * least n in each of secs consecutive seconds lower the level by one. It
 * returns when hold seconds have passed and the last quiet_s seconds had
 * no drop. A fall within quick_s seconds of a return doubles the hold for
 * the next one, up to hold_max_s; quick_s seconds at the top level without
 * a fall, or a new stream, set it back to hold_s. The guard lowers by one
 * level only and never below it. The thresholds are CXD_CFG_DEFAULT
 * (coex_policy_params.h).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t n;          /* drops in a second that count */
    uint8_t secs;       /* consecutive such seconds that lower the level */
    uint16_t hold_s;    /* least time at the lower level */
    uint16_t hold_max_s;
    uint8_t quiet_s;    /* seconds without a drop before the return */
    uint8_t quick_s;    /* a fall this soon after a return doubles the hold */
    uint8_t start_s;    /* no fall this soon after a stream (re)start */
} cxd_cfg_t;

typedef enum {
    CXD_NONE = 0,
    CXD_FALL,           /* lower the level by one */
    CXD_RETURN,         /* back to the level the guard left */
} cxd_act_t;

typedef struct {
    bool down;          /* the guard holds the lower level */
    bool returned;      /* a return happened in this stream (for the quick rule) */
    uint8_t run;        /* consecutive seconds with drops at the top level */
    uint16_t hold;      /* the hold in force */
    uint32_t since_start, in_s, quiet, up_s;
    /* statistics since boot */
    uint32_t falls, returns, drops_top, drops_low;
} cxd_t;

typedef struct {
    bool on;            /* the guard may act */
    bool restart;       /* the stream (re)started in this second */
    bool top;           /* the level in force is the link's best */
    bool steady;        /* the proven table is in force and the valve is steady */
    uint32_t drops;     /* packets the sender could not hand on in this second */
} cxd_in_t;

static inline void cxd_init(cxd_t *d, const cxd_cfg_t *c)
{
    *d = (cxd_t){ 0 };
    d->hold = c->hold_s;
}

/* Once a second. */
static inline cxd_act_t cxd_step(cxd_t *d, const cxd_cfg_t *c, const cxd_in_t *in)
{
    if (in->restart) {
        d->since_start = 0;
        d->run = 0;
        d->down = false;
        d->returned = false;
        d->hold = c->hold_s;
        d->up_s = 0;
    }
    d->since_start++;
    if (d->down) {
        d->drops_low += in->drops;
        d->in_s++;
        d->quiet = in->drops == 0 ? d->quiet + 1 : 0;
        if (!in->on || (d->in_s >= d->hold && d->quiet >= c->quiet_s)) {
            d->down = false;
            d->returned = true;
            d->up_s = 0;
            d->returns++;
            return CXD_RETURN;
        }
        return CXD_NONE;
    }
    if (in->top) {
        d->drops_top += in->drops;
        d->up_s++;
        if (d->up_s >= c->quick_s && d->hold != c->hold_s) {
            d->hold = c->hold_s;
        }
    }
    if (!in->on || !in->top || !in->steady || d->since_start <= c->start_s) {
        d->run = 0;
        return CXD_NONE;
    }
    d->run = in->drops >= c->n ? (uint8_t)(d->run + 1u) : 0u;
    if (d->run < c->secs) {
        return CXD_NONE;
    }
    if (d->returned && d->up_s < c->quick_s) {
        uint32_t h = (uint32_t)d->hold * 2u;
        d->hold = (uint16_t)(h > c->hold_max_s ? c->hold_max_s : h);
    }
    d->down = true;
    d->run = 0;
    d->in_s = 0;
    d->quiet = 0;
    d->falls++;
    return CXD_FALL;
}
