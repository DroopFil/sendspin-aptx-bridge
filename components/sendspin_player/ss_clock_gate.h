/*
 * Gate and slew between the Sendspin library's clock measurements and its
 * clock filter, and between the filter and the playback timing: the
 * decisions, free of the library (ss_clock_gate.cpp applies them). See the
 * SENDSPIN_PLAYER_CLOCK_GATE option.
 *
 * The library feeds the best measurement of each time-sync burst to its
 * Kalman filter whatever its round trip. While audio fills the downlink,
 * the time replies queue behind it: the round trip grows to tens or
 * hundreds of milliseconds, and since the queue is on one leg only, the
 * offset such a measurement gives is off by a large part of it. The filter
 * weighs it by its error but still moves, and its drift, estimated from
 * the first two measurements, can take one late measurement as a drift of
 * thousands of ppm; playback then sees a step of many milliseconds and
 * hard-resynchronises.
 *
 * The gate passes a burst's measurement when its half round trip (the
 * library's max_error) is within a multiple of the lowest of the recent
 * bursts, each aged by a relaxation rate, so the floor follows a path that
 * really became slower. A passed measurement whose error is above the floor
 * goes in with its error scaled up by its ratio to the floor, so it weighs
 * less than its own round trip says. The slew lets the offset playback sees
 * follow the filter at a bounded rate; a change beyond the pass-through
 * bound (a server clock that was set) is taken at once.
 *
 * The filter's first two measurements are not weighed at all: the first
 * sets the offset, the second sets it again and gives the drift as the
 * difference over the time between them. A connection made for a stream
 * measures its first bursts while the server sends its lead as fast as the
 * link takes it, the round trips that are longest and most one-sided; a
 * weighted measurement taken then as the second sets an offset off by
 * many milliseconds and a drift of hundreds of ppm, which the filter then
 * takes minutes to work off, with a hard resynchronisation at every larger
 * step. The second measurement is therefore judged against the first
 * one's own error, not against the aged floor (which grows by the
 * relaxation rate and, after a minute or two of queued replies, would let
 * a late measurement through): it goes in when its error is at most the
 * larger of the absolute bound and twice the first one's. A path that
 * became slower for good must still be followed, so the wait is bounded:
 * SS_CLOCK_GATE_SECOND_WAIT_US after the first measurement the reference
 * starts to grow by SS_CLOCK_GATE_SECOND_RELAX_US_PER_S. The bound is
 * twice the time the server's start-up lead at the high rate may take to
 * drain (only the intake's surplus over the stream rate drains it, which
 * takes up to about a minute), and short enough that the
 * offset held meanwhile (the first measurement's, without drift) stays
 * within the hard-resync threshold at the drift of two ordinary crystals.
 * And while the filter is young (fewer measurements than the history
 * holds), a measurement with less than half the error of the worse of its
 * first two starts the filter again from it: a connection whose first
 * bursts all fell into the lead starts over from the first quiet one, and
 * its second measurement is judged as above, from the new first.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SS_CLOCK_GATE_HIST 8
/* The filter's second measurement: wait for one near the first's error this long (us) ... */
#define SS_CLOCK_GATE_SECOND_WAIT_US (120LL * 1000000)
/* ... then let the reference grow by this (us per s) */
#define SS_CLOCK_GATE_SECOND_RELAX_US_PER_S 1000

typedef struct {
    int hist;              /* bursts the floor is taken over, 1..SS_CLOCK_GATE_HIST */
    int ratio_pct;         /* pass when error <= floor * ratio_pct / 100 */
    int64_t abs_us;        /* ... or when error <= abs_us */
    int64_t relax_us_per_s; /* each remembered burst's error grows by this per second of age */
} ss_clock_gate_cfg_t;

typedef struct {
    int64_t e[SS_CLOCK_GATE_HIST]; /* the bursts' errors (us) */
    int64_t t[SS_CLOCK_GATE_HIST]; /* their client times (us) */
    int n, next;
    int fed;                       /* measurements in the filter since it started (counted to 255) */
    int64_t init_e;                /* the larger error of the filter's first two measurements */
    int64_t first_t;               /* client time of the filter's first measurement */
} ss_clock_gate_t;

typedef enum {
    SS_CLOCK_GATE_PASS,     /* into the filter as it is */
    SS_CLOCK_GATE_WEIGHTED, /* into the filter with *err_out scaled up */
    SS_CLOCK_GATE_REJECT,   /* not into the filter */
    SS_CLOCK_GATE_RESTART,  /* the filter starts again, from this measurement as its first */
} ss_clock_gate_verdict_t;

/* Forgets the history; the filter's measurement count stays (see ss_clock_gate_new_filter()). */
static inline void ss_clock_gate_reset(ss_clock_gate_t *g)
{
    g->n = 0;
    g->next = 0;
}

/* A new filter (a new connection): nothing remembered applies. */
static inline void ss_clock_gate_new_filter(ss_clock_gate_t *g)
{
    ss_clock_gate_reset(g);
    g->fed = 0;
    g->init_e = 0;
    g->first_t = 0;
}

/* Counts a measurement (client time t) that went into the filter (`restart`: as its new first). */
static inline void ss_clock_gate_count(ss_clock_gate_t *g, int64_t err, int64_t t, bool restart)
{
    if (restart || g->fed == 0) {
        g->fed = 1;
        g->init_e = err;
        g->first_t = t;
        return;
    }
    if (g->fed == 1 && err > g->init_e) {
        g->init_e = err;
    }
    if (g->fed < 255) {
        g->fed++;
    }
}

/* The lowest remembered error, each aged to client time now; INT64_MAX with none. */
static inline int64_t ss_clock_gate_floor(const ss_clock_gate_cfg_t *c, const ss_clock_gate_t *g, int64_t now)
{
    int64_t f = INT64_MAX;
    for (int i = 0; i < g->n; i++) {
        int64_t age = now - g->t[i];
        if (age < 0) {
            age = 0;
        }
        const int64_t aged = g->e[i] + age / 1000 * c->relax_us_per_s / 1000;
        if (aged < f) {
            f = aged;
        }
    }
    return f;
}

/* The largest error the filter's second measurement may have at client time t. */
static inline int64_t ss_clock_gate_second_ref(const ss_clock_gate_cfg_t *c, const ss_clock_gate_t *g, int64_t t)
{
    int64_t ref = 2 * g->init_e;
    if (ref < c->abs_us) {
        ref = c->abs_us;
    }
    const int64_t waited = t - g->first_t;
    if (waited > SS_CLOCK_GATE_SECOND_WAIT_US) {
        ref += (waited - SS_CLOCK_GATE_SECOND_WAIT_US) / 1000 * SS_CLOCK_GATE_SECOND_RELAX_US_PER_S / 1000;
    }
    return ref;
}

/* Judges a burst's best measurement (error err in us, client time t) and
 * remembers it. *err_out is the error to give the filter. */
static inline ss_clock_gate_verdict_t ss_clock_gate_judge(const ss_clock_gate_cfg_t *c, ss_clock_gate_t *g,
                                                          int64_t err, int64_t t, int64_t *err_out)
{
    const int64_t floor = ss_clock_gate_floor(c, g, t);
    const int hist = c->hist < 1 ? 1 : c->hist > SS_CLOCK_GATE_HIST ? SS_CLOCK_GATE_HIST : c->hist;
    g->e[g->next] = err;
    g->t[g->next] = t;
    g->next = (g->next + 1) % hist;
    if (g->n < hist) {
        g->n++;
    }
    *err_out = err;
    ss_clock_gate_verdict_t v;
    if (floor == INT64_MAX || err <= c->abs_us || err <= floor) {
        v = SS_CLOCK_GATE_PASS;
    } else if (err * 100 > floor * c->ratio_pct) {
        v = SS_CLOCK_GATE_REJECT;
    } else {
        /* weight: the error scaled by its ratio to the floor */
        *err_out = err * err / (floor > 0 ? floor : 1);
        v = SS_CLOCK_GATE_WEIGHTED;
    }
    /* The filter's second measurement goes in unweighed: judged against the first one's error (see above). */
    if (g->fed == 1) {
        *err_out = err;
        v = err <= ss_clock_gate_second_ref(c, g, t) ? SS_CLOCK_GATE_PASS : SS_CLOCK_GATE_REJECT;
    }
    if (g->fed >= 1 && g->fed < hist && v == SS_CLOCK_GATE_PASS && err * 2 < g->init_e) {
        v = SS_CLOCK_GATE_RESTART;
    }
    if (v != SS_CLOCK_GATE_REJECT) {
        ss_clock_gate_count(g, err, t, v == SS_CLOCK_GATE_RESTART);
    }
    return v;
}

/* The gate as the wrapper applies it: while it is switched off (`sendspin
 * clock off`) a measurement goes into the filter as it is and the history
 * is cleared, so that switching it on again judges from the bursts after
 * that, not from a floor remembered before. */
static inline ss_clock_gate_verdict_t ss_clock_gate_apply(bool active, const ss_clock_gate_cfg_t *c,
                                                          ss_clock_gate_t *g, int64_t err, int64_t t,
                                                          int64_t *err_out)
{
    if (!active) {
        ss_clock_gate_reset(g);
        ss_clock_gate_count(g, err, t, false);
        *err_out = err;
        return SS_CLOCK_GATE_PASS;
    }
    return ss_clock_gate_judge(c, g, err, t, err_out);
}

/* --- Slew of the offset playback sees --------------------------------------- */

typedef struct {
    int64_t presented; /* offset playback sees (client minus server, us) */
    int64_t last_us;   /* time of the previous call */
    bool have;
} ss_clock_slew_t;

/* d: the filter's offset now; rate: us per s (0: none); pass_us: a change
 * beyond this is taken at once. Returns the offset playback sees. */
static inline int64_t ss_clock_slew(ss_clock_slew_t *s, int64_t d, int64_t now_us, int64_t rate, int64_t pass_us)
{
    if (!s->have || rate <= 0) {
        s->presented = d;
    } else {
        const int64_t diff = d - s->presented;
        int64_t dt = now_us - s->last_us;
        if (dt < 0) {
            dt = 0;
        }
        const int64_t allowed = dt * rate / 1000000;
        if (diff > pass_us || diff < -pass_us) {
            s->presented = d;
        } else if (diff > allowed) {
            s->presented += allowed;
        } else if (diff < -allowed) {
            s->presented -= allowed;
        } else {
            s->presented = d;
        }
    }
    s->have = true;
    s->last_us = now_us;
    return s->presented;
}

/* The slew as the wrapper applies it: switched off, playback sees the
 * filter's offset as it is, and switching it on starts from that offset. */
static inline int64_t ss_clock_slew_apply(bool active, ss_clock_slew_t *s, int64_t d, int64_t now_us, int64_t rate,
                                          int64_t pass_us)
{
    if (!active) {
        s->have = false;
        return d;
    }
    return ss_clock_slew(s, d, now_us, rate, pass_us);
}

#ifdef __cplusplus
}
#endif
