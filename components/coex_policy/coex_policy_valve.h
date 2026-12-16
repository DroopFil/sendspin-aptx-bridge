/*
 * Start phase and lead-driven fallback of the proven table (the "valve"):
 * pure logic, host-tested.
 *
 * On the proven table of a high-rate link the Wi-Fi window is sized for a
 * receive side that has caught up: the server sends at the stream's rate
 * and the device holds about the server's announced buffer ahead of
 * playback. It is too narrow for the moments when the receive side is
 * behind:
 *   - at a stream start, a track change, a restart after a pause or a rate
 *     change, the server sends its whole buffer at once; the window drains
 *     it only a little faster than real time, so for many seconds the
 *     device holds little audio, any dip in delivery makes chunks late, and
 *     the time-sync replies wait behind the backlog in the same connection;
 *   - when delivery falls behind real time in the stream (a run of radio
 *     loss), the held audio drains.
 * The valve widens the window for those moments, with the LDAC level at the
 * one that fits beside the wide window, and narrows it again once the
 * receive side has caught up.
 *
 * States:
 *   IDLE    no stream;
 *   HEAVY   the link streams but no audio is due yet: the player has no
 *           stream (a pause), or the first chunk of a start or a track
 *           change plays more than switch_ms from now; Wi-Fi gets most of
 *           the air (Bluetooth carries silence at a low level) so that the
 *           server's send-ahead arrives during the start lead;
 *   START   a stream (re)started: wide;
 *   STEADY  caught up: the proven table's own share and level;
 *   FALL    fell behind in the stream: wide again.
 * The lead is the audio held on the device: the newest chunk's play time
 * minus now (sendspin_player_get_lead_ms()).
 *
 * HEAVY ends switch_ms before the first play time (or when audio is due
 * without one): to STEADY at once when the lead has reached up_ms, so the
 * stream begins at the proven share and level; otherwise to START.
 * Wide to STEADY: over the last hold seconds the lead stayed at or above
 * up_ms and grew by less than rise_ms (it reached the value the server
 * keeps and stays there), and the time filter took at least fed_need
 * measurements since the wide phase began (the clock is measured again).
 * STEADY to FALL: the lead fell below low_ms, or it fell by drop_ms or
 * more within drop_s seconds (intake behind real time).
 * Hysteresis: up_ms lies above low_ms, and a fall within quick_s seconds of
 * going up doubles the hold for the next way up, up to hold_max_s; a STEADY
 * phase that lasts quick_s seconds, or a new stream, returns it to hold_s.
 * A stream start or restart (rate change included) enters START from any
 * state; a track change inside a stream is seen through the lead (the new
 * track's first chunks are held for little time) and enters FALL.
 * The marks are CXV_CFG_DEFAULT (coex_policy_params.h).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CXV_IDLE = 0,
    CXV_START,
    CXV_STEADY,
    CXV_FALL,
    CXV_HEAVY,
} cxv_state_t;

const char *cxv_state_name(cxv_state_t s);

typedef struct {
    int32_t low_ms;     /* STEADY: a lead below this falls back */
    int32_t up_ms;      /* wide: the lead must stay at or above this to go up */
    int32_t rise_ms;    /* wide: and grow by less than this over the hold */
    int32_t drop_ms;    /* STEADY: a lead loss of this within drop_s falls back */
    uint8_t hold_s;     /* seconds the up condition is judged over */
    uint8_t hold_max_s; /* bound of the doubled hold */
    uint8_t drop_s;
    uint8_t quick_s;    /* a fall this soon after going up doubles the hold */
    uint8_t fed_need;   /* time-filter measurements since the wide phase began */
    int32_t switch_ms;  /* HEAVY ends this long before the first play time; 0: no HEAVY */
} cxv_cfg_t;

#define CXV_HIST 41 /* >= hold_max_s + 1 and drop_s + 1 */

typedef struct {
    cxv_state_t st;
    uint8_t hold_s;     /* the hold in force */
    uint8_t n;          /* seconds with a lead in hist since the phase began */
    uint8_t head;
    int32_t hist[CXV_HIST];
    uint32_t fed_at;    /* time-filter count when the wide phase began */
    uint32_t in_s;      /* seconds in the state */
    /* statistics since boot */
    uint32_t starts;    /* entries into START */
    uint32_t ups;       /* wide -> STEADY */
    uint32_t falls;     /* STEADY -> FALL */
    uint32_t wide_s;    /* seconds wide */
    uint32_t last_up_s; /* length of the last wide phase that went up */
    uint32_t max_up_s;  /* longest such phase */
    uint32_t heavies;   /* entries into HEAVY */
    uint32_t direct;    /* HEAVY -> STEADY: a start at the proven share and level */
    uint32_t shorts;    /* HEAVY -> START: the fill fell short of up_ms */
    uint32_t heavy_s;   /* seconds in HEAVY */
    int32_t last_switch_lead_ms; /* the lead when the last HEAVY ended */
} cxv_t;

typedef struct {
    bool stream;        /* the audio link streams (Bluetooth carries packets) */
    bool playing;       /* the player has a stream (audio may be due) */
    bool restart;       /* the stream (re)started in this second */
    bool to_play_valid;
    int32_t to_play_ms; /* time until the first chunk of the current start plays */
    bool lead_valid;
    int32_t lead_ms;
    uint32_t fed;       /* time-filter measurements since boot */
} cxv_in_t;

void cxv_init(cxv_t *v, const cxv_cfg_t *c);

/* Once a second. Returns true when the state changed. */
bool cxv_step(cxv_t *v, const cxv_cfg_t *c, const cxv_in_t *in);

/* START or FALL: the wide share and the level beside it. */
static inline bool cxv_wide(const cxv_t *v)
{
    return v->st == CXV_START || v->st == CXV_FALL;
}

/* HEAVY: no audio due on the Bluetooth side; Wi-Fi takes most of the air. */
static inline bool cxv_heavy(const cxv_t *v)
{
    return v->st == CXV_HEAVY;
}

#ifdef __cplusplus
}
#endif
