/*
 * Coexistence policy's pure logic: the estimates of the link capacity and
 * of the source's bit rate; see coex_policy_logic.h.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

/* --- Link capacity ------------------------------------------------------------ */

uint32_t cxp_cap_prior_c10(uint8_t slots)
{
    if (slots == 0) {
        slots = CXP_SLOTS_DEFAULT;
    }
    return 16000u * CXP_CAP_DERATE_PERMILLE / (slots * 1000u);
}

static uint32_t cap_max_c10(uint8_t slots)
{
    if (slots == 0) {
        slots = CXP_SLOTS_DEFAULT;
    }
    return 16000u / slots;
}

static bool cap_plausible(const cxp_cap_t *c, uint32_t v)
{
    return v <= c->max_c10 && (uint64_t)v * 1000u >= (uint64_t)c->max_c10 * CXP_CAP_MIN_PERMILLE;
}

void cxp_cap_init(cxp_cap_t *c, uint8_t slots, uint32_t rec_c10, bool rec_exact)
{
    memset(c, 0, sizeof(*c));
    c->prior_c10 = cxp_cap_prior_c10(slots);
    c->max_c10 = cap_max_c10(slots);
    c->c10 = c->prior_c10;
    c->kind = CXP_CAP_PRIOR;
    if (rec_c10 > 0 && cap_plausible(c, rec_c10)) {
        if (rec_exact) {
            c->c10 = rec_c10;
            c->kind = CXP_CAP_EXACT;
        } else if (rec_c10 > c->c10) {
            c->c10 = rec_c10;
            c->kind = CXP_CAP_LOWER;
        }
    }
}

bool cxp_cap_saturated(const cxp_cap_t *c)
{
    return c->run_s >= CXP_CAP_SAT_SECONDS;
}

static void cap_discard(cxp_cap_t *c)
{
    c->n_sat = 0;
    c->sum_sat_c10 = 0;
}

static void cap_age(cxp_cap_t *c)
{
    c->tick++;
    if (c->hold_s > 0) {
        c->hold_s--;
    }
    if (c->carried_c10 != 0 && ++c->carried_age_s > CXP_CAP_CARRIED_S) {
        c->carried_c10 = 0;
        c->carried_age_s = 0;
    }
    if (c->n_sat > 0 && c->tick - c->sum_start >= CXP_CAP_SPAN_S) {
        /* Qualified seconds too far apart: not one state of the link. */
        cap_discard(c);
    }
}

void cxp_cap_hold(cxp_cap_t *c)
{
    c->hold_s = CXP_CAP_HOLD_S;
    c->run_s = 0;
    cap_discard(c);
}

void cxp_cap_skip(cxp_cap_t *c)
{
    c->run_s = 0;
    cap_age(c);
}

bool cxp_cap_take(cxp_cap_t *c)
{
    if (c->n_sat < CXP_CAP_TAKE_MIN) {
        cap_discard(c);
        return false;
    }
    uint32_t v = c->sum_sat_c10 / c->n_sat;
    c->n_sat = 0;
    c->sum_sat_c10 = 0;
    uint32_t nv = v;
    if (c->kind == CXP_CAP_EXACT && c->n_meas > 0) {
        /* Half the difference, at most CXP_CAP_STEP_PCT of the value: one
         * measurement cannot throw a known value far, several in a row
         * still follow a link that changed. */
        uint32_t lim = c->c10 * CXP_CAP_STEP_PCT / 100u;
        if (lim == 0) {
            lim = 1;
        }
        uint32_t d = v > c->c10 ? (v - c->c10 + 1u) / 2u : (c->c10 - v + 1u) / 2u;
        if (d > lim) {
            d = lim;
        }
        nv = v > c->c10 ? c->c10 + d : c->c10 - d;
    }
    bool moved = nv != c->c10 || c->kind != CXP_CAP_EXACT;
    if (c->n_meas < 255u) {
        c->n_meas++;
    }
    c->c10 = nv;
    c->kind = CXP_CAP_EXACT;
    c->changed |= moved;
    return moved;
}

bool cxp_cap_second(cxp_cap_t *c, uint32_t accepted, uint32_t refused, uint32_t bt_share_bp, uint32_t pps_m)
{
    if (bt_share_bp == 0 || bt_share_bp > BP_ALL) {
        cxp_cap_skip(c);
        return false;
    }
    bool held = c->hold_s > 0;
    cap_age(c);
    if (refused == 0) {
        c->run_s = 0;
        /* The share in force carried the plan's rate: pps / share is a
         * lower bound of the capacity. */
        if (pps_m == 0 || (uint64_t)accepted * 1000u * 1000u < (uint64_t)pps_m * CXP_CAP_CLEAN_PERMILLE) {
            return false;
        }
        uint32_t lb = (uint32_t)((uint64_t)pps_m * 100u / bt_share_bp);
        if (lb > c->max_c10) {
            lb = c->max_c10;
        }
        if (lb >= c->carried_c10) {
            c->carried_c10 = lb;
            c->carried_age_s = 0;
        }
        if (lb > c->lb_c10) {
            c->lb_c10 = lb;
        }
        if (lb <= c->c10) {
            return false;
        }
        /* An exact value below what the link has just carried was taken
         * from disturbed seconds: back to what is known, the prior raised
         * by the bound. */
        c->n_sat = 0;
        c->sum_sat_c10 = 0;
        if (lb > c->prior_c10) {
            c->c10 = lb;
            c->kind = CXP_CAP_LOWER;
        } else {
            c->c10 = c->prior_c10;
            c->kind = CXP_CAP_PRIOR;
        }
        c->changed = true;
        return true;
    }
    if (held) {
        /* Just after a change: the refusals measure the change. */
        c->run_s = 0;
        return false;
    }
    if (c->run_s < 255u) {
        c->run_s++;
    }
    if (!cxp_cap_saturated(c)) {
        return false;
    }
    uint32_t v = (uint32_t)((uint64_t)accepted * 10u * BP_ALL / bt_share_bp);
    if (!cap_plausible(c, v)) {
        return false;
    }
    if (v < c->carried_c10) {
        /* Less than the same link carried a moment ago: the share in force
         * was not what Bluetooth got (Wi-Fi bursts), not the link. */
        c->rejected++;
        return false;
    }
    if (c->n_sat == 0) {
        c->sum_start = c->tick;
    }
    c->sum_sat_c10 += v;
    if (++c->n_sat >= CXP_CAP_EXACT_SECONDS) {
        return cxp_cap_take(c);
    }
    return false;
}

/* --- Source bit rate ---------------------------------------------------------- */

uint32_t cxp_rate_announced(uint8_t codec, uint8_t bits, uint32_t rate_hz, uint8_t channels)
{
    if (codec == COEX_SRC_NONE || bits == 0 || rate_hz == 0) {
        return 0;
    }
    uint64_t r = (uint64_t)rate_hz * bits * (channels ? channels : 2u);
    r = r * (1000u + CXP_FRAMING_PERMILLE) / 1000u;
    if (codec != COEX_SRC_PCM) {
        r = r * CXP_LOSSLESS_PERMILLE / 1000u;
    }
    return r > UINT32_MAX ? UINT32_MAX : (uint32_t)r;
}

void cxp_rate_init(cxp_rate_t *r, uint32_t announced_bps)
{
    memset(r, 0, sizeof(*r));
    r->announced_bps = announced_bps;
}

void cxp_rate_second(cxp_rate_t *r, uint32_t octets)
{
    r->cur_oct += octets;
    if (++r->cur_s >= CXP_RATE_BLOCK_S) {
        r->block[r->head] = r->cur_oct;
        r->head = (uint8_t)((r->head + 1u) % CXP_RATE_BLOCKS);
        if (r->n_blocks < CXP_RATE_BLOCKS) {
            r->n_blocks++;
        }
        r->cur_oct = 0;
        r->cur_s = 0;
    }
}

uint32_t cxp_rate_bps(const cxp_rate_t *r)
{
    if (r->n_blocks == 0) {
        return r->announced_bps;
    }
    uint32_t mx = 0;
    for (unsigned i = 0; i < r->n_blocks; i++) {
        if (r->block[i] > mx) {
            mx = r->block[i];
        }
    }
    uint64_t bps = (uint64_t)mx * 8u / CXP_RATE_BLOCK_S;
    bps = bps * (100u + CXP_RATE_MARGIN_PCT) / 100u;
    return bps > UINT32_MAX ? UINT32_MAX : (uint32_t)bps;
}
