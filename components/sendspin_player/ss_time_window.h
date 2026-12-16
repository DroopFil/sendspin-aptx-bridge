/*
 * Time-sync exchange inside the Wi-Fi window of the coexistence policy's
 * own table (SENDSPIN_PLAYER_TIME_WINDOW): the decisions, free of the
 * library (ss_time_window.cpp applies them).
 *
 * While tick-tock runs (the proven own table of a high-rate link), the
 * radio belongs to Wi-Fi for a short window once a period and to
 * Bluetooth for the rest. A time message sent outside the window waits in
 * the station for the next one, and a reply that misses the window waits
 * at the access point: the round trip grows by up to a period, on one leg
 * only, so the offset such a measurement gives is off by a large part of
 * it. The library feeds the best measurement of each burst to its clock
 * filter whatever its round trip; with only such measurements the
 * filter's estimate wanders until playback resynchronises hard.
 *
 * The reply cannot be brought into the window: the server writes it into
 * the same connection behind the audio it has queued, which drains only
 * in the following windows. The request can: a burst opens only at the
 * opening of a window, so its first message reaches the server at once.
 * That message's measurement is taken from the uplink leg alone (the
 * server's receive time against the send time, less the path's one-way
 * delay learnt without tick-tock), with that leg's bound as its error.
 * The burst's best measurement then is that one; one whose round trip is
 * longer than the window (no such first message) goes not into the
 * filter, which keeps its offset and drift until the next. Outside
 * tick-tock nothing changes.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A burst opens at most this long after its window opened (us). */
#define SS_TW_OPEN_SLACK_US 4000
/* A burst due longer than this opens anyway (us): the windows stopped. */
#define SS_TW_MAX_DEFER_US 2000000

/* Window phase as the coexistence policy gives it (coex_tt_phase()). */
typedef struct {
    bool active;         /* tick-tock runs: the window is known */
    bool open;
    uint32_t since_open_us;
    uint32_t to_open_us;
    uint32_t win_us;
} ss_tw_phase_t;

/* May a burst due since due_us (client time, us) open now? */
static inline bool ss_tw_may_open(bool on, const ss_tw_phase_t *ph, int64_t now_us, int64_t due_us)
{
    if (!on || !ph->active) {
        return true;
    }
    if (now_us - due_us > SS_TW_MAX_DEFER_US) {
        return true;
    }
    return ph->open && ph->since_open_us <= SS_TW_OPEN_SLACK_US;
}

/* Milliseconds to wait for the next opening (at least 1). */
static inline uint32_t ss_tw_wait_ms(const ss_tw_phase_t *ph)
{
    uint32_t ms = ph->to_open_us / 1000u;
    return ms < 1u ? 1u : ms;
}

/* Does a burst's best measurement (max_error: half its round trip, us) go
 * into the filter? Not when its round trip is longer than the window. */
static inline bool ss_tw_accept(bool on, const ss_tw_phase_t *ph, int64_t max_error_us)
{
    if (!on || !ph->active || ph->win_us == 0) {
        return true;
    }
    return 2 * max_error_us <= (int64_t)ph->win_us;
}

/* One-way delay of the path while no tick-tock runs: half the lowest
 * round trip seen then (us), within these bounds; this until one is seen. */
#define SS_TW_BASE_DEFAULT_US 2000
#define SS_TW_BASE_MIN_US 500
#define SS_TW_BASE_MAX_US 5000
/* Added to the uplink leg's error: the radio's own access delay (us). */
#define SS_TW_UP_MARGIN_US 1000

static inline int64_t ss_tw_base_clamp(int64_t half_rtt_us)
{
    return half_rtt_us < SS_TW_BASE_MIN_US ? SS_TW_BASE_MIN_US
         : half_rtt_us > SS_TW_BASE_MAX_US ? SS_TW_BASE_MAX_US : half_rtt_us;
}

/* The uplink leg's measurement of a message sent early in a window
 * (class 0, since_open_us after the opening): server_received against
 * client_sent less the path's assumed one-way delay base_us; its error
 * bound is that delay plus the time since the opening plus the radio's
 * access margin. The full exchange (the library's offset full_offset and
 * max_error full_error, both legs) bounds the true offset in any case:
 * an uplink offset outside it is not taken. False: not such a message,
 * or outside the bound; the library's own computation stands. */
static inline bool ss_tw_uplink(bool on, int cls, int64_t client_sent, int64_t server_received, int64_t base_us,
                                uint32_t since_open_us, int64_t full_offset, int64_t full_error, int64_t *offset,
                                int64_t *max_error)
{
    if (!on || cls != 0) {
        return false;
    }
    const int64_t o = server_received - client_sent - base_us;
    const int64_t d = o > full_offset ? o - full_offset : full_offset - o;
    if (full_error <= 0 || d > full_error) {
        return false;
    }
    *offset = o;
    *max_error = base_us + (int64_t)since_open_us + SS_TW_UP_MARGIN_US;
    return true;
}

/*
 * The uplink leg only ever adds delay, so its offset is an upper bound of
 * the true one and the lowest of them is the best. A request sent at what
 * the policy gives as the opening sometimes still waits for the next
 * window; its offset is then larger by about a period. An uplink offset
 * goes in only when it is within SS_TW_ENV_US of the lowest of the
 * previous SS_TW_ENV_N (the history slides, so a drifting clock is
 * followed); the first of a stream's history goes not in.
 */
#define SS_TW_ENV_N 8
#define SS_TW_ENV_US 3000

typedef struct {
    int64_t o[SS_TW_ENV_N];
    int n, next;
} ss_tw_env_t;

static inline void ss_tw_env_reset(ss_tw_env_t *v)
{
    v->n = 0;
    v->next = 0;
}

/* Remembers the uplink offset o; true when it may go in. */
static inline bool ss_tw_env_take(ss_tw_env_t *v, int64_t o)
{
    bool ok = false;
    if (v->n > 0) {
        int64_t lo = v->o[0];
        for (int i = 1; i < v->n; i++) {
            if (v->o[i] < lo) {
                lo = v->o[i];
            }
        }
        ok = o <= lo + SS_TW_ENV_US;
    }
    v->o[v->next] = o;
    v->next = (v->next + 1) % SS_TW_ENV_N;
    if (v->n < SS_TW_ENV_N) {
        v->n++;
    }
    return ok;
}

/* Where a message was sent: 0 early in the window, 1 late in it, 2 outside. */
static inline int ss_tw_class(const ss_tw_phase_t *ph)
{
    if (!ph->open) {
        return 2;
    }
    return ph->since_open_us * 2u < ph->win_us ? 0 : 1;
}

#ifdef __cplusplus
}
#endif
