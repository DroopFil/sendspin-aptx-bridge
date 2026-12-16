/*
 * Tick-tock of the coexistence policy (CONFIG_BRIDGE_COEX_POLICY_TICKTOCK);
 * its names carry the prefix ctt_ (cxt_ is the trace's).
 *
 * While the proven own table of a high-rate link is in force
 * (cxp_proven_in_force()), the work on the audio path that is not time
 * critical leaves the processor to the reception while the Wi-Fi window
 * is open: the encoder sends packets it prepared before the window and
 * prepares none inside it, and the decoder's hand-off to the pipe in
 * front of the encoder waits until the window has closed. Outside the
 * window the encoder prepares packets ahead and the decoder catches up.
 * The protocol task is never held: it answers the clock synchronisation.
 * Two safety rules: the encoder works inside the window when fewer than
 * CTT_ENC_LW packets are ready, the decoder when the pipe holds less than
 * its low-water mark; both are counted. While tick-tock is active lwIP's
 * network task runs on core 1 at its configured priority, so that core 0
 * serves the radio alone; it returns to its own core when tick-tock ends.
 *
 * Pure part (coex_policy_ttl.c, tested on the host): the phase of the
 * window, the decisions, the size of the pre-fill. Radio side
 * (coex_policy_tt.c): the state, the network task's core, the counters.
 * The audio path calls coex_tt_enc() and coex_tt_gate() through weak
 * references, so an image without this option is unchanged, and so is a
 * stream at 44.1 or 48 kHz: there the encoder does not ask and the decoder
 * is answered at once.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- Pure part ------------------------------------------------------------ */

/* Packets ready beyond the window's own count before a window. */
#define CTT_MARGIN 3u
/* Below this many packets ready, the encoder works inside the window. */
#define CTT_ENC_LW 2u
/* Longest single wait of the decoder's hand-off, us. */
#define CTT_WAIT_MAX_US 5000u

/* Packets to hold ready before a window of win_us with packets of pkt_us:
 * the window's packets rounded up plus margin, within 1..cap. */
uint32_t ctt_prefill(uint32_t win_us, uint32_t pkt_us, uint32_t margin, uint32_t cap);

/* Phase of the window at now: rst the last restart (a window start), wend
 * the window's length, period the table's period, all in us. A restart
 * that did not come is taken as on time (the phase runs on from the last).
 * True while the window is open; *to_close: until its end (0 when closed),
 * *to_open: until the next start. False with no window known. */
bool ctt_phase(int64_t now, int64_t rst, uint32_t wend, uint32_t period, uint32_t *to_close, uint32_t *to_open);

typedef enum {
    CTT_GO = 0,  /* do the work */
    CTT_WAIT,    /* wait: the window is open and there is enough ahead */
    CTT_LOW,     /* do the work in the window: below the low-water mark (counted) */
} ctt_dec_t;

/* Encoder, with have packets ready: outside the window it prepares up to
 * target; inside it waits unless have is below lw. */
ctt_dec_t ctt_enc(bool open, uint32_t have, uint32_t target, uint32_t lw);
/* Decoder, with fill frames in the pipe before the encoder: waits in the
 * window unless fill is below lw. */
ctt_dec_t ctt_dec(bool open, uint32_t fill, uint32_t lw);

/* Whether tick-tock is active: the proven table in force, unless a
 * diagnostic switch forces it (force 1 on, 0 off, -1 none). */
bool ctt_want(bool proven_in_force, int force);

/* --- Radio side (coex_policy_tt.c) ----------------------------------------- */

/* Once a second from the radio part: the window and period of the own
 * table in force, us (0: none). */
void ctt_window(uint32_t own_end_us, uint32_t own_period_us);
/* After every step of the policy, in its task: active or not. Moves the
 * network task to core 1 when it becomes active and back to its own core
 * when it ends; returns at once when nothing changes. */
void ctt_follow(bool active);
bool ctt_active(void);
/* It has been active since the start (its line is logged from then on). */
bool ctt_ever(void);
/* The development switch (console "coex ticktock on|off|auto"): forced on
 * (1) or off (0), or following the policy (-1, the default). */
void ctt_force(int force);
/* Moves the network task to core c (0 or 1) at its next switch-out; waits
 * up to about 100 ms for it. False without the task. */
bool ctt_tcpip_core(int c);
/* "TT ..." without the tag: state, target, counters. */
void ctt_text(char *buf, size_t len);

/* FreeRTOS hook (coex_policy_tt_trace.h): a requested core is written into
 * the network task's control block while it is switched out. */
void ctt_core_req(void *tcb, void *core_id);

/* The audio path's calls (weak references there). coex_tt_enc(): the
 * encoder, with have packets prepared ahead of their release, packets of
 * pkt_us, at most cap; *target the packets to hold ready before a window;
 * the answer a ctt_dec_t. Inactive: CTT_GO while nothing is ready, else
 * CTT_WAIT, with *target 1 (the encoder's usual one packet ahead).
 * coex_tt_gate(): the decoder's hand-off (who 0), with fill frames in the
 * pipe before the encoder and its low-water mark lw: 0 to go on, otherwise
 * the time in us to wait before asking again (again: the same wait goes
 * on). */
int coex_tt_enc(int64_t now_us, uint32_t have, uint32_t pkt_us, uint32_t cap, uint32_t *target);
uint32_t coex_tt_gate(unsigned who, uint32_t fill, uint32_t lw, bool again);
/* coex_tt_phase(): the Wi-Fi window of the own table while tick-tock is
 * active, for the time-sync exchange (the Sendspin player): false when
 * not active. *since_open_us: time since the window opened (valid while
 * *open); *to_open_us: time to the next opening; *win_us: the window's
 * length. */
bool coex_tt_phase(int64_t now_us, bool *open, uint32_t *since_open_us, uint32_t *to_open_us, uint32_t *win_us);
/* coex_tt_where(): the same window as a position in the period, for the
 * completion record of the Bluetooth send path (CONFIG_BT_SOURCE_ACKWIN,
 * development images only): *pos_us from the window's opening (the Wi-Fi
 * window is [0, *win_us), the Bluetooth part the rest of *period_us).
 * False when tick-tock is not active or no restart was seen. */
bool coex_tt_where(int64_t now_us, uint32_t *pos_us, uint32_t *win_us, uint32_t *period_us);

#ifdef __cplusplus
}
#endif
