/*
 * Pacing of the bridge's own TCP transmissions on the audio connection:
 * the decisions, free of lwIP (ss_tcp_pace.c applies them). See the
 * SENDSPIN_PLAYER_TCP_PACING option.
 *
 * lwIP acknowledges every second full segment at once and sends a window
 * update whenever reading has opened the window by a quarter of it or four
 * segments. At the stream's rate that is a pure ACK every few milliseconds,
 * each one an air-time request on a radio that Bluetooth shares; arriving
 * in clusters, they stand in line behind Bluetooth's slots. Pacing
 * acknowledges every Nth in-order segment instead, sends a held ACK after a
 * bounded delay, and keeps everything that the sender needs promptly
 * immediate: an ACK for a gap or for data out of order, one that carries
 * data or a FIN, and any ACK while the window the sender sees is small.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bounds of the settings (console and Kconfig). */
#define SS_TCP_PACE_ACK_EVERY_MAX 16
#define SS_TCP_PACE_HOLD_MS_MAX 50

typedef struct {
    int ack_every;       /* ACK every Nth in-order segment; <= 2: lwIP's own (off) */
    int hold_ms;         /* a held ACK goes out at the latest after this; 1..SS_TCP_PACE_HOLD_MS_MAX */
    uint32_t wnd_update; /* window update once the offered edge moved this far; 0: lwIP's threshold */
    uint32_t wnd_low;    /* below this offered window nothing is held */
} ss_tcp_pace_cfg_t;

/* What lwIP is about to send after it took in one segment. */
typedef struct {
    bool advanced;     /* the segment moved rcv_nxt: new in-order data */
    bool ack_now;      /* lwIP wants an immediate ACK (its every-second-segment rule) */
    bool has_unsent;   /* data of ours is waiting: the ACK rides along with it */
    bool out_of_order; /* segments wait beyond a gap */
    bool fin;          /* the connection is closing */
    uint32_t rcv_wnd;  /* the window we offer, before this ACK */
    int segs;          /* in-order segments since the last ACK sent, this one included */
} ss_tcp_pace_seg_t;

static inline bool ss_tcp_pace_cfg_valid(const ss_tcp_pace_cfg_t *c)
{
    return c->ack_every >= 0 && c->ack_every <= SS_TCP_PACE_ACK_EVERY_MAX && c->hold_ms >= 1 &&
           c->hold_ms <= SS_TCP_PACE_HOLD_MS_MAX;
}

static inline bool ss_tcp_pace_on(const ss_tcp_pace_cfg_t *c)
{
    return c->ack_every > 2;
}

/* Whether the immediate ACK lwIP is about to send may be held back. Only a
 * pure ACK for new in-order data is ever held, and never one that the
 * sender needs at once. */
static inline bool ss_tcp_pace_hold_ack(const ss_tcp_pace_cfg_t *c, const ss_tcp_pace_seg_t *s)
{
    if (!ss_tcp_pace_on(c) || !s->advanced || !s->ack_now) {
        return false;
    }
    if (s->has_unsent || s->out_of_order || s->fin) {
        return false;
    }
    if (s->rcv_wnd < c->wnd_low) {
        return false;
    }
    return s->segs < c->ack_every;
}

/* Whether reading data should send a window update now. inflation: how
 * far the right edge we would announce moved beyond the one announced;
 * ann_before: the window the sender has been told; lwip_threshold: lwIP's
 * own threshold (TCP_WND_UPDATE_THRESHOLD). */
static inline bool ss_tcp_pace_window_update(const ss_tcp_pace_cfg_t *c, uint32_t ann_before, uint32_t inflation,
                                             uint32_t lwip_threshold)
{
    if (inflation == 0) {
        return false;
    }
    const uint32_t thr = c->wnd_update != 0 ? c->wnd_update : lwip_threshold;
    return inflation >= thr || ann_before < c->wnd_low;
}

/* Target only (ss_tcp_pace.c). The local port of the library's WebSocket
 * server, which identifies the audio connection. */
void ss_tcp_pace_set_port(uint16_t port);
/* The window statistics since the previous call: the configured window,
 * the smallest window offered, how often it was below 16 KB, the samples
 * and the ACKs sent. */
void ss_tcp_pace_wnd_stats(uint32_t *wmax, uint32_t *min, uint32_t *lt16k, uint32_t *samples, uint32_t *acks);
/* The settings until the next reboot; false (nothing changed) when out of range. */
bool ss_tcp_pace_set(const ss_tcp_pace_cfg_t *cfg);
void ss_tcp_pace_get(ss_tcp_pace_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
