/*
 * Bit rate controller for LDAC: pure logic, no ESP-IDF dependency.
 *
 * The stack exposes no depth of its transmit queue, so the controller works
 * on the counters that exist, sampled once per observation window
 * (CODEC_LDAC_RATE_WINDOW_MS): it steps the level down quickly on a sign of
 * congestion and up slowly after a quiet time that grows with each step
 * down. Levels are numbered best first (0 = HQ), as the LDAC back end's.
 *
 * Signals: send_full (the send call refused a packet because the stack's
 * queue was full) exists in every configuration and is sufficient on its
 * own; txq_overflow, media_drop and cong_lines come from Bluetooth stack log
 * lines and arrive earlier, but only while those lines are printed. Every
 * field of an observation is the increase over the window.
 *
 * Rules (start values, named constants in codec_ldac_rate.c):
 *   - a window with send_full, txq_overflow or media_drop above zero, or
 *     with cong_lines above a quarter of packets, steps down one level; two
 *     levels when send_full + txq_overflow is above 4;
 *   - each step down raises the penalty by one, up to 4;
 *   - a window with all signals at zero is quiet; after 4 + 2 * penalty
 *     consecutive quiet windows the level steps up one; every 60
 *     consecutive quiet windows lower the penalty by one;
 *   - the level stays between ceiling and floor.
 */

#ifndef CODEC_LDAC_RATE_H
#define CODEC_LDAC_RATE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CODEC_LDAC_RATE_WINDOW_MS 500u

typedef struct {
    uint8_t  level;            /* current level, 0 = best */
    uint8_t  ceiling, floor;   /* best and worst level allowed */
    uint8_t  penalty;          /* grows with each step down, lengthens the wait before stepping up */
    uint16_t quiet_windows;    /* consecutive windows without a congestion sign (since the last change) */
} codec_ldac_rate_t;

typedef struct {
    uint32_t send_full;        /* send_fail_full in the window: needs no log line */
    uint32_t txq_overflow;     /* log tap */
    uint32_t media_drop;       /* log tap */
    uint32_t cong_lines;       /* log tap: L2CAP congestion lines in the window */
    uint32_t late;             /* packets sent late in the window (recorded; not a rule input) */
    uint32_t packets;          /* packets sent in the window */
} codec_ldac_rate_obs_t;

/*
 * Fresh state: level `start` (clamped to [ceiling, floor]), no penalty, no
 * quiet time. ceiling is the worse of the configured ceiling and the link
 * ceiling; a ceiling below the floor is raised to the floor.
 */
void codec_ldac_rate_init(codec_ldac_rate_t *r, uint8_t ceiling, uint8_t floor, uint8_t start);

/* One observation window. Returns the level to use from now on. */
uint8_t codec_ldac_rate_step(codec_ldac_rate_t *r, const codec_ldac_rate_obs_t *obs);

#ifdef __cplusplus
}
#endif

#endif /* CODEC_LDAC_RATE_H */
