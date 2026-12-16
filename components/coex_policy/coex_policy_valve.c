/*
 * Start phase and lead-driven fallback of the proven table (coex_policy_valve.h).
 */
#include "coex_policy_valve.h"

#include <string.h>

const char *cxv_state_name(cxv_state_t s)
{
    switch (s) {
    case CXV_IDLE: return "idle";
    case CXV_START: return "start";
    case CXV_STEADY: return "steady";
    case CXV_FALL: return "fall";
    case CXV_HEAVY: return "heavy";
    }
    return "?";
}

void cxv_init(cxv_t *v, const cxv_cfg_t *c)
{
    memset(v, 0, sizeof(*v));
    v->st = CXV_IDLE;
    v->hold_s = c->hold_s;
}

/* The lead k seconds before the newest one (k < v->n). */
static int32_t back(const cxv_t *v, unsigned k)
{
    unsigned i = (v->head + CXV_HIST - 1u - k) % CXV_HIST;
    return v->hist[i];
}

static void push(cxv_t *v, int32_t lead)
{
    v->hist[v->head] = lead;
    v->head = (uint8_t)((v->head + 1u) % CXV_HIST);
    if (v->n < CXV_HIST) {
        v->n++;
    }
}

static void enter(cxv_t *v, cxv_state_t st, uint32_t fed)
{
    v->st = st;
    v->in_s = 0;
    v->n = 0;
    v->head = 0;
    if (st == CXV_START || st == CXV_FALL) {
        v->fed_at = fed;
    }
}

static bool settled(const cxv_t *v, const cxv_cfg_t *c, uint32_t fed)
{
    unsigned h = v->hold_s;
    if (h >= CXV_HIST) {
        h = CXV_HIST - 1u;
    }
    if (v->n < h + 1u || fed - v->fed_at < c->fed_need) {
        return false;
    }
    for (unsigned k = 0; k <= h; k++) {
        if (back(v, k) < c->up_ms) {
            return false;
        }
    }
    return back(v, 0) - back(v, h) < c->rise_ms;
}

static bool behind(const cxv_t *v, const cxv_cfg_t *c)
{
    int32_t now = back(v, 0);
    if (now < c->low_ms) {
        return true;
    }
    unsigned d = c->drop_s;
    if (d == 0 || d >= CXV_HIST || v->n < d + 1u) {
        return false;
    }
    for (unsigned k = 1; k <= d; k++) {
        if (back(v, k) - now >= c->drop_ms) {
            return true;
        }
    }
    return false;
}

bool cxv_step(cxv_t *v, const cxv_cfg_t *c, const cxv_in_t *in)
{
    cxv_state_t was = v->st;
    if (!in->stream || (!in->playing && c->switch_ms <= 0)) {
        if (v->st != CXV_IDLE) {
            enter(v, CXV_IDLE, in->fed);
        }
        return v->st != was;
    }
    bool quiet = c->switch_ms > 0 && (!in->playing || (in->to_play_valid && in->to_play_ms > c->switch_ms));
    if (quiet) {
        if (v->st != CXV_HEAVY) {
            enter(v, CXV_HEAVY, in->fed);
            v->hold_s = c->hold_s;
            v->heavies++;
        }
        v->in_s++;
        v->heavy_s++;
        return v->st != was;
    }
    if (v->st == CXV_HEAVY) {
        /* Audio is due: straight to the proven share and level when the
         * start lead let the device fill up, else the wide start phase. */
        v->last_switch_lead_ms = in->lead_valid ? in->lead_ms : INT32_MIN;
        if (in->lead_valid && in->lead_ms >= c->up_ms) {
            v->direct++;
            enter(v, CXV_STEADY, in->fed);
        } else {
            v->shorts++;
            v->starts++;
            enter(v, CXV_START, in->fed);
        }
        v->in_s++;
        if (in->lead_valid) {
            push(v, in->lead_ms);
        }
        return v->st != was;
    }
    if (v->st == CXV_IDLE || in->restart) {
        /* A new stream says nothing about flapping: the hold starts over. */
        enter(v, CXV_START, in->fed);
        v->hold_s = c->hold_s;
        v->starts++;
    }
    v->in_s++;
    if (cxv_wide(v)) {
        v->wide_s++;
    }
    if (!in->lead_valid) {
        return v->st != was;
    }
    push(v, in->lead_ms);
    switch (v->st) {
    case CXV_START:
    case CXV_FALL:
        if (settled(v, c, in->fed)) {
            v->last_up_s = v->in_s;
            if (v->in_s > v->max_up_s) {
                v->max_up_s = v->in_s;
            }
            v->ups++;
            enter(v, CXV_STEADY, in->fed);
        }
        break;
    case CXV_STEADY:
        if (v->in_s >= c->quick_s) {
            v->hold_s = c->hold_s;
        }
        if (behind(v, c)) {
            if (v->in_s < c->quick_s) {
                unsigned h = v->hold_s * 2u;
                v->hold_s = (uint8_t)(h > c->hold_max_s ? c->hold_max_s : h);
            }
            v->falls++;
            enter(v, CXV_FALL, in->fed);
        }
        break;
    case CXV_IDLE:
    case CXV_HEAVY:
        break;
    }
    return v->st != was;
}
