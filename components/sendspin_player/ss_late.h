/*
 * Recovery from a stream that stays late: the decisions, free of the
 * library and of the firmware (ss_late.cpp applies them). See the
 * SENDSPIN_PLAYER_LATE_RECOVERY option.
 *
 * The server counts an audio chunk as held by the player from the moment it
 * starts writing it to its socket, and stops counting it once the chunk's
 * play time has passed, whether it was delivered or not. When the TCP
 * stream stalls (a burst of radio loss, a sender that paused), the chunks
 * wait in the server's own socket buffer; their play times pass, the server
 * believes the player's buffer empty and fills the socket again, up to
 * about the buffer capacity the player announced. The server's own check
 * for late chunks looks only at the chunk leaving its application queue,
 * not at the socket queue in front of it. So once the stall has eaten the
 * lead, every chunk behind that queue arrives after its play time; the
 * player skips each one and stays silent while data arrives at the stream
 * rate. The state ends only when the network delivers faster than the
 * stream for long enough to drain the socket queue; under repeated loss
 * that takes tens of seconds or does not happen. Time-sync replies wait in
 * the same queue.
 *
 * Closing the connection throws that queue away; the server reconnects and
 * joins the player to the running stream at the playhead, at the cost of
 * the reconnection (one to two seconds without audio).
 *
 * The detector sees every audio chunk the sync task takes, with:
 *   late       the whole chunk ends before the time the next audio written
 *              would play (or now, while the output runs dry): playing it
 *              is impossible;
 *   send_ahead how far ahead of its play time the server sent it (the
 *              chunk header's send_ahead, the server's own clock);
 *   offset     the server-to-client time conversion applied to it.
 *
 * A late state is a run of late chunks with no playable chunk between them
 * and no gap in arrivals longer than gap_ms (a gap means nothing arrives:
 * a reconnection would not bring audio sooner). It is acted on once it has
 * lasted late_ms, unless:
 *   - the conversion moved by more than clock_step_us from one chunk to the
 *     next within clock_quiet_ms before the state began or during it: the
 *     clock, not the delivery, is then the likely cause, and a new
 *     connection would not change it;
 *   - the server's normal lead on this connection is known (the largest
 *     send_ahead of a playable chunk, at least lead_min_us) and fewer than
 *     sent_short_pct percent of the state's late chunks were sent with less
 *     than short_ratio_pct percent of it: a server that still sends with
 *     its normal lead is not behind, so the lateness is the player's
 *     clock. In a backlog the server's queue holds the chunks until little
 *     of their lead is left;
 *   - an earlier action is less than the hold-off ago. The hold-off doubles
 *     with each action, up to holdoff_max_ms, and returns to holdoff_ms
 *     after clean_ms of playable chunks without a late state.
 * A playable chunk ends the state at once: a server or network that
 * recovers by itself first leaves nothing to do.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t late_ms;          /* the late state must last this long before an action */
    int32_t gap_ms;           /* arrivals further apart end the state (no data) */
    int32_t lead_min_us;      /* a normal lead below this cannot tell a backlog from a clock error */
    int32_t short_ratio_pct;  /* a chunk sent with less than this share of the normal lead was sent short */
    int32_t sent_short_pct;   /* share of the state's late chunks that must be sent short */
    int32_t clock_step_us;    /* conversion change between two chunks that counts as a clock step */
    int32_t clock_quiet_ms;   /* a step this long before the state suppresses the action */
    int32_t holdoff_ms;       /* the first hold-off after an action */
    int32_t holdoff_max_ms;   /* the hold-off doubles up to this */
    int32_t clean_ms;         /* playable chunks this long reset the hold-off to holdoff_ms */
} ss_late_cfg_t;

#define SS_LATE_CFG_DEFAULT { 5000, 1500, 500000, 67, 50, 20000, 10000, 60000, 600000, 300000 }

typedef enum {
    SS_LATE_NONE = 0,
    SS_LATE_RESTART, /* close the connection and start again */
} ss_late_action_t;

typedef struct {
    /* counters, since start */
    uint32_t episodes;    /* late states that lasted SS_LATE_EPISODE_MIN_MS or longer */
    uint32_t detected;    /* late states that reached late_ms */
    uint32_t actions;     /* restarts asked for */
    uint32_t held_off;    /* detected states not acted on: hold-off */
    uint32_t clock;       /* detected states not acted on: a clock step */
    uint32_t sent_normal; /* detected states not acted on: the server still sent with its lead */
    int64_t last_us;      /* length of the last late state (at the action, if it was acted on) */
    int64_t longest_us;   /* longest late state */

    /* the current state; start_us 0: none */
    int64_t start_us;
    int64_t last_chunk_us;
    uint32_t n_late;
    uint32_t n_short;
    bool judged; /* the state reached late_ms and was judged (counted once) */

    /* this connection */
    int64_t lead_us;     /* the largest send_ahead of a playable chunk; 0 none */
    bool have_offset;
    int64_t offset_us;   /* the previous chunk's conversion */
    int64_t step_us;     /* when the conversion last stepped; 0 none */

    /* across connections */
    int64_t holdoff_until_us;
    int64_t next_holdoff_us;
    int64_t clean_since_us; /* playable chunks since; 0: none, or a late state since */
} ss_late_t;

/* Lengths at or above this count as an episode (a single late chunk at a
 * stream start does not). */
#define SS_LATE_EPISODE_MIN_MS 1000

static inline bool ss_late_cfg_valid(const ss_late_cfg_t *c)
{
    return c->late_ms >= 1000 && c->gap_ms >= 100 && c->lead_min_us >= 0 && c->short_ratio_pct >= 1 &&
           c->short_ratio_pct <= 100 && c->sent_short_pct >= 0 &&
           c->sent_short_pct <= 100 && c->clock_step_us >= 1000 && c->clock_quiet_ms >= 0 &&
           c->holdoff_ms >= 1000 && c->holdoff_max_ms >= c->holdoff_ms && c->clean_ms >= 0;
}

static inline void ss_late_init(ss_late_t *s, const ss_late_cfg_t *c)
{
    memset(s, 0, sizeof(*s));
    s->next_holdoff_us = (int64_t)c->holdoff_ms * 1000;
}

/* A new connection: its chunks, conversion and server lead start afresh;
 * counters and hold-off stay. */
static inline void ss_late_connection(ss_late_t *s)
{
    s->start_us = 0;
    s->n_late = 0;
    s->n_short = 0;
    s->judged = false;
    s->lead_us = 0;
    s->have_offset = false;
    s->step_us = 0;
}

static inline void ss_late_end_state(ss_late_t *s, int64_t end_us)
{
    if (s->start_us == 0) {
        return;
    }
    const int64_t len = end_us - s->start_us;
    if (len >= (int64_t)SS_LATE_EPISODE_MIN_MS * 1000) {
        s->episodes++;
        s->last_us = len;
    }
    if (len > s->longest_us) {
        s->longest_us = len;
    }
    s->start_us = 0;
    s->n_late = 0;
    s->n_short = 0;
    s->judged = false;
}

/* One audio chunk taken by the sync task at now_us (monotonic, never 0).
 * send_ahead_us < 0: not known. */
static inline ss_late_action_t ss_late_on_chunk(ss_late_t *s, const ss_late_cfg_t *c, int64_t now_us, bool late,
                                                int64_t send_ahead_us, int64_t offset_us)
{
    if (s->have_offset) {
        const int64_t d = offset_us - s->offset_us;
        if (d > c->clock_step_us || d < -(int64_t)c->clock_step_us) {
            s->step_us = now_us;
        }
    }
    s->have_offset = true;
    s->offset_us = offset_us;
    if (!late) {
        if (send_ahead_us > s->lead_us) {
            s->lead_us = send_ahead_us;
        }
        ss_late_end_state(s, now_us);
        if (s->clean_since_us == 0) {
            s->clean_since_us = now_us;
        } else if (now_us - s->clean_since_us >= (int64_t)c->clean_ms * 1000) {
            s->next_holdoff_us = (int64_t)c->holdoff_ms * 1000;
        }
        s->last_chunk_us = now_us;
        return SS_LATE_NONE;
    }

    s->clean_since_us = 0;
    if (s->start_us != 0 && now_us - s->last_chunk_us > (int64_t)c->gap_ms * 1000) {
        ss_late_end_state(s, s->last_chunk_us);
    }
    s->last_chunk_us = now_us;
    if (s->start_us == 0) {
        s->start_us = now_us;
    }
    s->n_late++;
    if (send_ahead_us >= 0 && send_ahead_us * 100 < s->lead_us * c->short_ratio_pct) {
        s->n_short++;
    }

    const int64_t len = now_us - s->start_us;
    if (len < (int64_t)c->late_ms * 1000) {
        return SS_LATE_NONE;
    }
    const bool first = !s->judged;
    s->judged = true;
    if (first) {
        s->detected++;
    }
    if (s->step_us != 0 && s->step_us >= s->start_us - (int64_t)c->clock_quiet_ms * 1000) {
        s->clock += first ? 1 : 0;
        return SS_LATE_NONE;
    }
    if (s->lead_us >= (int64_t)c->lead_min_us && (uint64_t)s->n_short * 100u < (uint64_t)c->sent_short_pct * s->n_late) {
        /* counted once per state; the share can still change while it lasts */
        s->sent_normal += first ? 1 : 0;
        return SS_LATE_NONE;
    }
    if (now_us < s->holdoff_until_us) {
        s->held_off += first ? 1 : 0;
        return SS_LATE_NONE;
    }
    s->actions++;
    s->holdoff_until_us = now_us + s->next_holdoff_us;
    s->next_holdoff_us *= 2;
    if (s->next_holdoff_us > (int64_t)c->holdoff_max_ms * 1000) {
        s->next_holdoff_us = (int64_t)c->holdoff_max_ms * 1000;
    }
    ss_late_end_state(s, now_us);
    return SS_LATE_RESTART;
}

#ifdef __cplusplus
}
#endif
