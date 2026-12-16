/*
 * The hand-over of a setting change from the page's request handler to the
 * application task (header only, host tested; the caller holds a lock
 * around every call).
 *
 * The handler runs on the server task, which also receives the audio, so
 * it waits only briefly for the result and answers "accepted" when the
 * store takes longer. Each change has a sequence number. The result names
 * the change it belongs to, so a result that arrives after its handler has
 * given up, or a wake-up left over from it, is never taken for the result
 * of a later change. A change is busy until its result has been taken by
 * its handler, or, when the handler has given up, until the store is done;
 * a new change in that time is refused.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    WEB_JOB_IDLE = 0,
    WEB_JOB_PREPARING, /* its handler fills in the change */
    WEB_JOB_RUNNING,   /* ready for the application task, not taken up yet */
    WEB_JOB_STORING,   /* the application task stores it */
    WEB_JOB_DONE,      /* stored; the result waits for its handler */
} web_job_state_t;

typedef struct {
    web_job_state_t state;
    uint32_t seq;       /* the current (or last) change */
    bool waiting;       /* its handler still waits for the result */
} web_job_ctl_t;

/* A new change: its sequence number, or 0 when one is still busy. */
static inline uint32_t web_job_begin(web_job_ctl_t *c)
{
    if (c->state != WEB_JOB_IDLE) {
        return 0;
    }
    c->seq++;
    if (c->seq == 0) {
        c->seq = 1;
    }
    c->state = WEB_JOB_PREPARING;
    c->waiting = true;
    return c->seq;
}

/* The handler has filled in change seq: the application task may store it. */
static inline void web_job_ready(web_job_ctl_t *c, uint32_t seq)
{
    if (c->seq == seq && c->state == WEB_JOB_PREPARING) {
        c->state = WEB_JOB_RUNNING;
    }
}

/*
 * The change could not be posted: it ends unless the application task has
 * already taken it up (through an earlier message). Returns true when it
 * ended.
 */
static inline bool web_job_cancel(web_job_ctl_t *c, uint32_t seq)
{
    if (c->seq == seq && (c->state == WEB_JOB_PREPARING || c->state == WEB_JOB_RUNNING)) {
        c->state = WEB_JOB_IDLE;
        c->waiting = false;
        return true;
    }
    return false;
}

/* The application task takes up the change that is ready: its sequence number, 0 when none is. */
static inline uint32_t web_job_claim(web_job_ctl_t *c)
{
    if (c->state != WEB_JOB_RUNNING) {
        return 0;
    }
    c->state = WEB_JOB_STORING;
    return c->seq;
}

/*
 * The application task stored change seq and wrote its result. Returns
 * true when the result was for the current change.
 */
static inline bool web_job_finish(web_job_ctl_t *c, uint32_t seq)
{
    if (seq == 0 || c->seq != seq || c->state != WEB_JOB_STORING) {
        return false;
    }
    c->state = c->waiting ? WEB_JOB_DONE : WEB_JOB_IDLE;
    return true;
}

/*
 * The handler of change seq, woken or at its deadline: true when its
 * result is there (taken: the change is over). A wake-up for another
 * change returns false and changes nothing.
 */
static inline bool web_job_take(web_job_ctl_t *c, uint32_t seq)
{
    if (c->seq != seq || c->state != WEB_JOB_DONE) {
        return false;
    }
    c->state = WEB_JOB_IDLE;
    c->waiting = false;
    return true;
}

/* The handler of change seq gives up waiting: the store finishes on its own and ends the change. */
static inline void web_job_give_up(web_job_ctl_t *c, uint32_t seq)
{
    if (c->seq == seq) {
        c->waiting = false;
    }
}
