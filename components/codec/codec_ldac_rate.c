/*
 * LDAC bit rate controller; see include/codec_ldac_rate.h.
 */

#include "codec_ldac_rate.h"

/*
 * Provisional thresholds: the host tests fix what the rules do, not these
 * values, which are to be set from runs on a real link.
 */
#define RATE_DOUBLE_STEP_LOSSES   4u    /* send_full + txq_overflow above this: two levels down */
#define RATE_CONG_SHARE_DIV       4u    /* cong_lines above packets / this: one level down */
#define RATE_UP_BASE_WINDOWS      4u    /* quiet windows before a step up, without penalty */
#define RATE_UP_PER_PENALTY       2u    /* more quiet windows per penalty point */
#define RATE_PENALTY_MAX          4u
#define RATE_PENALTY_DECAY        60u   /* quiet windows per penalty point removed */

void codec_ldac_rate_init(codec_ldac_rate_t *r, uint8_t ceiling, uint8_t floor, uint8_t start)
{
    if (ceiling > floor) {
        ceiling = floor;
    }
    r->ceiling = ceiling;
    r->floor = floor;
    r->level = start < ceiling ? ceiling : start > floor ? floor : start;
    r->penalty = 0;
    r->quiet_windows = 0;
}

uint8_t codec_ldac_rate_step(codec_ldac_rate_t *r, const codec_ldac_rate_obs_t *obs)
{
    const uint32_t losses = obs->send_full + obs->txq_overflow;
    const int down = losses > 0 || obs->media_drop > 0 ||
                     (uint64_t)obs->cong_lines * RATE_CONG_SHARE_DIV > obs->packets;

    if (down) {
        unsigned steps = losses > RATE_DOUBLE_STEP_LOSSES ? 2u : 1u;
        unsigned level = r->level + steps;
        r->level = (uint8_t)(level > r->floor ? r->floor : level);
        if (r->penalty < RATE_PENALTY_MAX) {
            r->penalty++;
        }
        r->quiet_windows = 0;
        return r->level;
    }
    if (obs->cong_lines > 0) {
        /* Close to the limit: no step down, but not quiet either. */
        r->quiet_windows = 0;
        return r->level;
    }
    if (r->quiet_windows < UINT16_MAX) {
        r->quiet_windows++;
    }
    if (r->quiet_windows % RATE_PENALTY_DECAY == 0 && r->penalty > 0) {
        r->penalty--;
    }
    if (r->level > r->ceiling &&
        r->quiet_windows >= RATE_UP_BASE_WINDOWS + RATE_UP_PER_PENALTY * (unsigned)r->penalty) {
        r->level--;
        r->quiet_windows = 0;
    }
    return r->level;
}
