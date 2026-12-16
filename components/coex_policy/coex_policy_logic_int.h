/*
 * Internal to the sources of the coexistence policy's pure logic
 * (coex_policy_logic.c and the files listed in coex_policy_logic.cmake): the
 * small helpers and the functions one of them uses from another. Not for
 * the glue, the radio part or the readers, and not part of the interface
 * of coex_policy_logic.h.
 */

#pragma once

#include "coex_policy_logic.h"

/* All of a share, in hundredths of a percent. */
#define BP_ALL 10000u

static inline uint32_t w_need_us(const cxp_env_t *env, uint32_t frames_m, uint32_t lead_us)
{
    uint32_t g = env->g_fps ? env->g_fps : CXP_G_DEFAULT_FPS;
    return env->t_first_us + (uint32_t)((uint64_t)frames_m * 1000u / g) + lead_us;
}

static inline uint8_t worst_of(const coex_link_t *l)
{
    if (!l->codec_has_levels) {
        return 0;
    }
    return l->level_worst < COEX_LEVELS_MAX ? l->level_worst : COEX_LEVELS_MAX - 1u;
}

static inline unsigned popcount32(uint32_t v)
{
    unsigned n = 0;
    for (; v != 0; v &= v - 1u) {
        n++;
    }
    return n;
}

static inline void push(cxp_acts_t *a, const cxp_act_t *x)
{
    if (a->n < CXP_ACTS_MAX) {
        a->a[a->n++] = *x;
    }
}

static inline bool elapsed_ms(uint32_t now, uint32_t since, uint32_t ms)
{
    return (uint32_t)(now - since) >= ms;
}

static inline bool table_allowed(const cxp_t *p)
{
    return p->cfg.table_enabled && !p->guard_boot && !p->guard_stream && !p->setting_stock;
}

static inline uint8_t best_level(const cxp_t *p)
{
    return p->link.codec_has_levels ? p->link.level_best : 0;
}

/* --- Shared between the logic's files ------------------------------------------ */

/* coex_policy_sm.c */
void cxl_decide(cxp_t *p, uint8_t from, coex_decision_t *d);
void cxl_set_level(cxp_t *p, uint32_t now, cxp_acts_t *a, uint8_t level, coex_reason_t why);
void cxl_table_install_share(cxp_t *p, cxp_acts_t *a, uint8_t pct, uint16_t lead_us);
void cxl_apply_decision(cxp_t *p, uint32_t now, const coex_decision_t *d, cxp_acts_t *a);
void cxl_enter_settle(cxp_t *p, uint32_t now, cxp_acts_t *a);
void cxl_enter_suspend(cxp_t *p, uint32_t now, uint8_t cause, cxp_acts_t *a);
