/*
 * Tight window of the proven table: a shorter Wi-Fi window on the same
 * period while the Bluetooth sender is behind (header only, host tested).
 *
 * On the proven table of a high-rate link the Bluetooth part of each
 * period is nearly all used by the stream at the top level. A short rise
 * in the link's retransmissions then leaves the controller's buffers full
 * and the stack's send queue grows to its limit; when that lasts, the
 * sender drops packets, each an audible gap, and the drop guard
 * (coex_policy_dropg.h) lowers the level. The tight state gives the
 * Bluetooth side more of the air instead, for as long as it is behind:
 * the Wi-Fi window CXP_TIGHT_PCT percent on the same period, the level
 * unchanged.
 *
 * Behind, once a second: at least ovf_n refusals of the stack's send
 * queue (its overflow lines) in the second. The queue refuses well before
 * the sender drops a packet.
 *
 * OUT to IN in the second the sender is behind, while the proven table is
 * in force with its valve steady (the receive side caught up). IN to OUT
 * after clear_s seconds in a row without a refusal. The receive side
 * comes first: when the valve leaves its steady state (low lead, a start
 * or a pause) the state goes to OUT at once and stays there; the valve
 * and the drop guard then decide as without the tight state.
 *
 * The time in tight is bounded with a credit: a second in IN adds one, a
 * second outside it takes one away. When the credit reaches max_s the
 * state goes to REST for rest_s seconds, back at the proven share whatever
 * the refusals say. So the time in a row is at most max_s, and over a
 * long stretch the Wi-Fi side has its proven window at least about half
 * of the time. The thresholds are CXK_CFG_DEFAULT (coex_policy_params.h).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t ovf_n;     /* send-queue refusals in a second that mark the sender behind */
    uint8_t clear_s;    /* seconds without one before leaving */
    uint16_t max_s;     /* bound of the credit: the longest time in a row */
    uint16_t rest_s;    /* least time at the proven share after the bound */
} cxk_cfg_t;

typedef enum {
    CXK_OUT = 0,
    CXK_IN,
    CXK_REST,
} cxk_state_t;

static inline const char *cxk_state_name(cxk_state_t s)
{
    return s == CXK_IN ? "in" : s == CXK_REST ? "rest" : "out";
}

typedef struct {
    uint8_t st;         /* cxk_state_t */
    uint8_t clear;      /* seconds in a row without a refusal, in IN */
    uint16_t credit;
    uint16_t rest;      /* seconds of REST left */
    uint32_t in_s;      /* seconds in the current IN */
    /* statistics since boot */
    uint32_t entries;   /* OUT -> IN */
    uint32_t secs;      /* seconds in IN */
    uint32_t bounded;   /* IN -> REST: the credit ran out */
    uint32_t yields;    /* IN -> OUT: the valve left its steady state */
    uint32_t behind_s;  /* seconds with refusals, wherever the state was */
    uint32_t ovf;       /* refusals, summed */
    uint32_t last_in_s; /* length of the last IN */
} cxk_t;

typedef struct {
    bool on;            /* the tight state may act */
    bool restart;       /* the stream (re)started in this second */
    bool steady;        /* the proven table is in force and the valve is steady */
    uint32_t ovf;       /* send-queue refusals in this second */
} cxk_in_t;

static inline void cxk_init(cxk_t *k)
{
    *k = (cxk_t){ 0 };
}

static inline bool cxk_tight(const cxk_t *k)
{
    return k->st == CXK_IN;
}

static inline void cxk_leave(cxk_t *k, cxk_state_t to)
{
    k->st = (uint8_t)to;
    k->last_in_s = k->in_s;
    k->clear = 0;
}

/* Once a second. Returns true when the share changes (into or out of IN). */
static inline bool cxk_step(cxk_t *k, const cxk_cfg_t *c, const cxk_in_t *in)
{
    const bool was = cxk_tight(k);
    const bool behind = c->ovf_n != 0 && in->ovf >= c->ovf_n;
    k->behind_s += behind ? 1u : 0u;
    k->ovf += in->ovf;
    if (in->restart) {
        if (was) {
            cxk_leave(k, CXK_OUT);
        }
        k->st = CXK_OUT;
        k->credit = 0;
        k->rest = 0;
    }
    if (k->st == CXK_IN) {
        if (!in->on || !in->steady) {
            k->yields += in->on ? 1u : 0u;
            cxk_leave(k, CXK_OUT);
        } else {
            k->secs++;
            k->in_s++;
            k->credit++;
            k->clear = behind ? 0u : (uint8_t)(k->clear + 1u);
            if (k->credit >= c->max_s) {
                k->bounded++;
                cxk_leave(k, CXK_REST);
                k->rest = c->rest_s;
            } else if (k->clear >= c->clear_s) {
                cxk_leave(k, CXK_OUT);
            }
        }
        return was != cxk_tight(k);
    }
    if (k->credit > 0) {
        k->credit--;
    }
    if (k->st == CXK_REST) {
        if (k->rest > 0) {
            k->rest--;
        }
        if (k->rest == 0) {
            k->st = CXK_OUT;
        }
    } else if (in->on && in->steady && behind && k->credit < c->max_s) {
        k->st = CXK_IN;
        k->in_s = 0;
        k->clear = 0;
        k->entries++;
    }
    return was != cxk_tight(k);
}
