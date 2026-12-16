/*
 * Trace of the coexistence policy as compact binary records: one record per second with the sample
 * and what the policy did, one per event the replay needs. The glue
 * core writes them into a ring of fixed records; a reader takes them out
 * and makes the CXT / CXE lines tools/coex_replay.py reads
 * (cxt_rec_text() in coex_policy_text.h). Writing a record copies numbers
 * and formats nothing.
 *
 * Pure C, no allocation: the ring's storage is given by the caller (the
 * firmware allocates it from external RAM, the host tests use an array).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coex_policy_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CXT_REC_TICK = 1,           /* CXT: the sample and the policy's step */
    CXT_REC_CFG,                /* CXE ev=cfg */
    CXT_REC_START,              /* CXE ev=start, with the link and the record of the sink */
    CXT_REC_PLAN,               /* CXE ev=plan */
    CXT_REC_STOP,               /* CXE ev=stop */
    CXT_REC_WIFI_LOST,          /* CXE ev=wifi_lost */
    CXT_REC_WIFI_UP,            /* CXE ev=wifi_up */
    CXT_REC_STOCK,              /* CXE ev=stock */
    CXT_REC_HOLD,               /* CXE ev=hold */
} cxt_kind_t;

/* One action of a step, as the trace shows it. */
typedef struct {
    uint8_t kind;               /* cxp_act_kind_t */
    uint8_t a, b;               /* INSTALL: n, pct; LEVEL: level, reason */
} cxt_act_t;

#define CXT_F_SS        0x01u   /* sample: ss_stream */
#define CXT_F_SY        0x02u   /* sample: ss_synced */
#define CXT_F_LOT       0x04u   /* sample: lib_other_table */
#define CXT_F_PROPOSED  0x08u   /* the rule was counted, not applied (stock-bad) */
#define CXT_F_INPUTS    0x10u   /* a rule or an action: the inputs below are set */
#define CXT_F_BT_SHORT  0x20u

/* The cumulative counters of coex_sample_t in the order of the trace line. */
enum {
    CXT_PK, CXT_SF, CXT_TQ, CXT_MD, CXT_PMIN, CXT_PNOM, CXT_PU, CXT_BU, CXT_UN, CXT_LS, CXT_SST, CXT_SR,
    CXT_WIN, CXT_SAT, CXT_OCT, CXT_REP, CXT_BN, CXT_BF, CXT_BFR, CXT_BUS, CXT_RST, CXT_N32
};

typedef struct {
    uint32_t v[CXT_N32];
    uint8_t sc, sb, acl;
    uint8_t st;                 /* cxp_state_t */
    uint8_t rule;               /* cxp_rule_t */
    uint8_t wifi;               /* cxp_wifi_class_t */
    uint8_t sat_pct;            /* 0xff: too few windows */
    uint8_t cap_kind;           /* cxp_cap_kind_t */
    uint8_t sf;                 /* seconds short on the stock table */
    uint8_t plan, tf;           /* settle: CXP_PLAN_*, the record's top-level failures */
    uint8_t n_acts;
    uint32_t refused;           /* refused packets of the second */
    uint32_t c10, used_c;       /* the capacity in use and the one the decision was taken with */
    cxt_act_t acts[CXP_ACTS_MAX];
} cxt_tick_t;

typedef struct {
    uint32_t mss, wnd;
    uint8_t table, lead, stock_w, stock_b;
} cxt_cfg_t;

typedef struct {
    uint8_t role, levels, best, worst, slots;
    bool have_rec;
    uint16_t oct;
    uint32_t pus[COEX_LEVELS_MAX];
    uint32_t rate_hz, src_bps;
    /* the record of the sink (START only) */
    uint16_t rec_c10;
    uint8_t rec_exact, rec_level, rec_mode, rec_n, rec_tf;
    uint32_t rec_rate;
} cxt_link_t;

typedef struct {
    uint8_t kind;               /* cxt_kind_t */
    uint8_t flags;              /* CXT_F_* */
    uint32_t t;                 /* ms of the policy's clock */
    union {
        cxt_tick_t tick;
        cxt_cfg_t cfg;
        cxt_link_t link;
        struct {
            uint32_t bi_us;
            uint8_t dtim;
        } wifi;
        bool stock_on;
        struct {
            uint8_t n, pct, level; /* level CXP_HOLD_LEVEL_KEEP: not forced */
            uint32_t s;
        } hold;
    } u;
} cxt_rec_t;

typedef struct {
    cxt_rec_t *rec;
    uint16_t cap, head, count;
    uint32_t lost;              /* records overwritten before a reader took them */
} cxt_ring_t;

void cxt_ring_init(cxt_ring_t *r, cxt_rec_t *storage, unsigned n);
/* The slot of a new record, cleared; the oldest is overwritten (and counted
 * as lost) when the ring is full. NULL without storage. */
cxt_rec_t *cxt_ring_put(cxt_ring_t *r, cxt_kind_t kind, uint32_t t);
/* The oldest record, removed; false when empty. lost: records overwritten
 * since the previous call (reset). */
bool cxt_ring_take(cxt_ring_t *r, cxt_rec_t *out, uint32_t *lost);

/* A second: the sample and the step the policy took on it. acts may be
 * NULL. */
void cxt_fill_tick(cxt_rec_t *r, const coex_sample_t *s, const cxp_t *p, const cxp_acts_t *acts);
/* The sample of a tick record. */
void cxt_tick_sample(const cxt_rec_t *r, coex_sample_t *s);
void cxt_fill_link(cxt_rec_t *r, const coex_link_t *l, const cxp_record_t *rec, uint32_t src_bps);

#ifdef __cplusplus
}
#endif
