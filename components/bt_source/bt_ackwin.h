/*
 * Completion record of the Bluetooth send path (development images,
 * CONFIG_BT_SOURCE_ACKWIN): where in the coexistence period the controller
 * completes the packets the host hands to it. The wraps and the console
 * are in bt_ackwin.c, the logic in bt_ackwin_logic.c (host tested).
 *
 * One radio is shared: when the Wi-Fi window opens between the end of a
 * Bluetooth transmission and the slot that carries its acknowledgement,
 * the acknowledgement is not heard and the controller sends the packet
 * again in the next Bluetooth part, paying its air time twice. From
 * outside the closed controller this shows only as the time from the
 * host's hand-over (HCI send) to the controller's report that the packet
 * is done (HCI Number Of Completed Packets), against the position in the
 * period at the hand-over. The record keeps:
 *   - per bin of that position: the packets handed over, their summed
 *     completion time, how many completed only after the next Wi-Fi
 *     window had opened and how many only in the next Bluetooth part;
 *   - the same for the last edge_ms of the Bluetooth part against its
 *     middle half;
 *   - a histogram of the completion time and the packets in the
 *     controller at each hand-over;
 *   - per Bluetooth part: the packets it completed (also by the part's
 *     length, so that parts of two window shares are not mixed), the time
 *     from its opening to the first completion and from the last
 *     completion to its end (apart for parts that ended with packets
 *     still in the controller), and for the k-th completion of a part the
 *     mean time since the previous one and the mean depth.
 *
 * Pure logic, no locks: the caller serialises.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACKW_FIFO       64u      /* hand-overs kept at once (the controller holds fewer) */
#define ACKW_POS_BINS   128u     /* bins of the position in the period, ceil(period / 128) ms wide */
#define ACKW_LAT_BINS   16u
#define ACKW_PERWIN     96u      /* packets completed per Bluetooth part, last bin: more */
#define ACKW_GAP_BINS   32u      /* 1 ms bins, last bin: more */
#define ACKW_DEPTH_BINS 32u      /* packets in the controller at a hand-over, last bin: more */
#define ACKW_K          32u      /* completions by their order in a Bluetooth part, last: later */
#define ACKW_MEDIA_MIN  300u     /* HCI ACL length from which a packet is audio */
#define ACKW_STALE_US   1000000u /* a hand-over this old without completion is dropped */
#define ACKW_LENS       6u       /* Bluetooth part lengths counted apart (the first ones seen) */
#define ACKW_EDGE_MS    4u       /* the end of the Bluetooth part counted apart */

/* Completions of the Bluetooth parts of one length (ms): all parts, and
 * those that ended with packets still in the controller (busy to the end,
 * so their count is what the part could carry). */
typedef struct {
    uint32_t len_ms;
    uint32_t parts, done;
    uint32_t busy_parts, busy_done;
} ackw_len_t;

typedef struct {
    uint32_t t_us;           /* hand-over, low 32 bits of the microsecond clock */
    uint32_t pos_us;         /* position in the period at the hand-over */
    uint32_t win_us, per_us; /* the window then (per 0: not known) */
    uint16_t len;
} ackw_ent_t;

typedef struct {
    uint32_t n, lat_ms_sum, after_open, into_next_bt;
} ackw_bin_t;

typedef struct {
    uint32_t sent, sent_media, done, done_media;
    uint32_t no_pos;              /* audio packets handed over without a known window */
    uint32_t fifo_full;           /* hand-overs not recorded (more in flight than the record holds) */
    uint32_t unmatched;           /* completions without a recorded hand-over */
    uint32_t stale;               /* hand-overs dropped without completion (ACKW_STALE_US) */
    uint32_t edge_n, edge_after;  /* handed in the last edge_ms of the Bluetooth part; done after the next opening */
    uint32_t mid_n, mid_after;    /* handed in the middle half of the Bluetooth part */
    uint32_t edge_next_bt, mid_next_bt; /* of those, done only in the next Bluetooth part */
    uint32_t in_wifi_n;           /* handed over while the Wi-Fi window was open */
    uint32_t done_in_wifi;        /* audio packets reported done while the Wi-Fi window was open */
    uint32_t lat_hist[ACKW_LAT_BINS];
    uint32_t lat_max_us;
    uint32_t pos_bin_ms;          /* width of the position bins (from the period last seen) */
    uint32_t windows;             /* Bluetooth parts closed with at least one completion */
    uint32_t perwin[ACKW_PERWIN];
    /* From a part's last completion to its end, split by whether packets
     * were still in the controller then (a stretch without completions
     * although there was something to send). */
    uint32_t end_gap_backlog[ACKW_GAP_BINS], end_gap_empty[ACKW_GAP_BINS];
    uint32_t first_gap[ACKW_GAP_BINS];  /* opening of a part to its first completion */
    uint32_t depth[ACKW_DEPTH_BINS];    /* packets in the controller at each audio hand-over */
    /* k-th completion of a part: count, summed time since the previous
     * one (the opening for the first), summed packets in the controller. */
    uint32_t k_n[ACKW_K], k_int_us[ACKW_K], k_depth[ACKW_K];
    ackw_bin_t pos[ACKW_POS_BINS];
    ackw_len_t lens[ACKW_LENS];
    uint32_t lens_other;          /* parts of a length beyond the first ACKW_LENS */
} ackw_stats_t;

typedef struct {
    ackw_ent_t fifo[ACKW_FIFO];
    uint32_t head, count;
    uint16_t handle;              /* the audio link's ACL handle (0xffff: none yet) */
    uint32_t edge_ms;
    /* Bluetooth part being counted: the time of its opening (Wi-Fi window end), 0: none */
    uint32_t win_bt_open_us;
    uint32_t win_done;
    uint32_t win_bt_len_us;       /* its length */
    uint32_t win_last_t_us;       /* its last completion */
    bool win_last_backlog;        /* packets left in the controller after it */
    ackw_stats_t st;
} ackw_t;

void ackw_init(ackw_t *a, uint32_t edge_ms);
/* Clears the counts; the hand-overs in flight stay matched. */
void ackw_clear(ackw_t *a);
/* Forgets the hand-overs in flight: a record that starts cannot know
 * which completions belong to the packets handed over before it. */
void ackw_forget(ackw_t *a);
/* The host hands an ACL packet of len octets on handle to the controller
 * at t_us; have_pos with the window's position then. */
void ackw_sent(ackw_t *a, uint16_t handle, uint16_t len, uint32_t t_us, bool have_pos, uint32_t pos_us,
               uint32_t win_us, uint32_t per_us);
/* The controller reports n packets of handle done at t_us; have_pos with
 * the window's position then (for the counts per Bluetooth part). */
void ackw_done(ackw_t *a, uint16_t handle, uint16_t n, uint32_t t_us, bool have_pos, uint32_t pos_us,
               uint32_t win_us, uint32_t per_us);
/* Lower edge of latency bin i in ms (bins: 0,1,2,3,4,6,8,12,16,24,32,48,64,96,128,192). */
uint32_t ackw_lat_edge_ms(unsigned i);

/* The completion of a packet handed at pos (Bluetooth part: pos >= win)
 * after lat_us: 0 in the same Bluetooth part, 1 after the next Wi-Fi
 * window opened but before it closed, 2 in the next Bluetooth part or
 * later. */
unsigned ackw_where_done(uint32_t pos_us, uint32_t win_us, uint32_t per_us, uint32_t lat_us);

#ifdef __cplusplus
}
#endif
