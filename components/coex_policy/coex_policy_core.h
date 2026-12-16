/*
 * Glue core of the coexistence policy: everything coex_policy.c does between the events and the radio,
 * without the task, the queue, the event loop and the console, so that the
 * host tests can drive it with a fake clock against the radio part's stub
 * build.
 *
 *   - start-up: the table part of the self-check (repeated each second
 *     until the scheme has a table), the Wi-Fi part at the first address,
 *     the hooks some seconds after it; stream events are kept until the
 *     table part has run, then handed on;
 *   - per stream: the logic's actions executed in their order (level limit,
 *     table removal and installation); an installation the
 *     library refuses for the moment (busy, lock) is tried again each
 *     second with the actions after it, and given up for the stream after
 *     CXG_PENDING_MAX_S; a read-back failure disables the own table for
 *     the boot;
 *   - after every installation the behaviour check, every second the
 *     watch of the table pointer;
 *   - the record of the sink: loaded at stream start, stored at its end
 *     when it changed;
 *   - output as numbers only: what happened (a guard, a self-check) as a
 *     note of codes and values through the note callback, the state as a
 *     snapshot (cxg_snapshot(), cxg_detail()) a reader takes under the
 *     caller's lock and formats outside it (coex_policy_show.h), and the
 *     trace as binary records in a ring (coex_policy_trace.h) a reader
 *     turns into the CXE/CXT lines tools/coex_replay.py reads.
 *
 * Not thread-safe: the caller serialises every call (coex_policy.c holds
 * its mutex around each).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coex_policy.h"
#include "coex_policy_logic.h"
#include "coex_policy_radio.h"
#include "coex_policy_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An installation refused as busy is given up for the stream after this. */
#define CXG_PENDING_MAX_S 5u
/* The behaviour check judges the period CXP_BEHAV_S after an
 * installation; with too few scheme restarts by then it waits this much
 * longer. Its Bluetooth part follows over CXP_BEHAV_BT_S seconds. */
#define CXG_BEHAV_EXTRA_S 2u
/* Restarts of the player's stream that start the Bluetooth part again;
 * after more, it is not judged. */
#define CXG_BEHAV_RESTARTS_MAX 3u
/* The hooks are checked this long after the first address. */
#define CXG_HOOKS_S 5u
/* Beacon interval assumed when the scheme does not say (radio part absent,
 * or an implausible reading): 100 time units, the usual value. The level
 * the library's table carries is then still computed. */
#define CXG_BI_FALLBACK_US 102400u
#define CXG_BI_MIN_US 20000u
#define CXG_BI_MAX_US 1000000u

typedef struct {
    uint32_t mss, wnd;          /* TCP segment payload and receive window of the build */
    bool table_cfg;             /* CONFIG_BRIDGE_COEX_POLICY_TABLE */
    bool lead_cfg;              /* CONFIG_BRIDGE_COEX_POLICY_LEAD */
    bool stock;                 /* setting coex=stock at start */
    bool trace;                 /* the trace lines from the start (CONFIG_BRIDGE_COEX_POLICY_TRACE_BOOT) */
} cxg_cfg_t;

/* What disabled the own table: a kind and the code of its cause. The text
 * ("install:busy", "check:getters", "libs") is made by the reader
 * (cxg_guard_text()). */
typedef enum {
    CXG_GUARD_NONE = 0,
    CXG_GUARD_ABSENT,           /* code: CXG_ABSENT_*; not in this build */
    CXG_GUARD_CHECK,            /* code: cxp_check_t of the self-check part that failed */
    CXG_GUARD_INSTALL,          /* code: cxr_err_t of the installation */
    CXG_GUARD_BEHAVIOUR,        /* code: cxp_behav_t of the behaviour check */
    CXG_GUARD_WATCH,            /* code: cxp_ptr_t the table pointer showed */
} cxg_guard_kind_t;

#define CXG_ABSENT_CONFIG 0u    /* CONFIG_BRIDGE_COEX_POLICY_TABLE off */
#define CXG_ABSENT_LIBS   1u    /* the closed archives are not the verified ones */

typedef struct {
    uint8_t kind;               /* cxg_guard_kind_t */
    uint8_t code;
} cxg_guard_t;

/* Something the core reports once: codes and values, made into a log line
 * by the reader (cxg_note_text()). */
typedef enum {
    CXG_NOTE_GUARD_OFF = 1,     /* warn; a: 1 boot, 0 stream; b, c: the guard's kind and code */
    CXG_NOTE_LEAD_OFF,          /* warn; the lead write refused by its guard */
    CXG_NOTE_NOT_IN_BUILD,      /* a: CXG_ABSENT_* */
    CXG_NOTE_SELFCHECK_PASS,    /* a, b: the library table's Wi-Fi and Bluetooth shares */
    CXG_NOTE_SELFCHECK_FAIL,    /* warn; a: cxp_check_t, b: CXP_DIS_* disabled */
    CXG_NOTE_RECHECK_FAIL,      /* warn; a: cxp_check_t */
    CXG_NOTE_HOOKS_FAIL,        /* warn; a: cxp_check_t */
    CXG_NOTE_BEHAV_PERIOD,      /* warn; a: cxp_behav_t; v0: restart distances, v1: their median (us) */
    CXG_NOTE_BEHAV_BT,          /* warn; a: seconds; v0: packets per second, v1: expected, v2: before */
} cxg_note_id_t;

typedef struct {
    uint8_t id;                 /* cxg_note_id_t */
    uint8_t a, b, c;
    uint32_t v[3];
} cxg_note_t;

typedef void (*cxg_note_cb_t)(const cxg_note_t *note, void *ctx);

/* Result of `coex hold` (cxg_hold()); the reader words it
 * (cxg_hold_text()). */
typedef enum {
    CXG_HOLD_OK = 0,
    CXG_HOLD_NOT_STARTED,       /* the scheme has not started yet */
    CXG_HOLD_NO_STREAM,
    CXG_HOLD_GUARD,             /* the own table is disabled (the guard says why) */
    CXG_HOLD_SETTING_STOCK,
    CXG_HOLD_LEVEL_ABOVE,       /* the level asked is better than the setting and the link allow */
    CXG_HOLD_RANGE,             /* period or share out of range */
} cxg_hold_res_t;

typedef struct {
    cxp_t p;
    coex_policy_io_t io;
    cxg_note_cb_t note;
    void *note_ctx;
    cxt_ring_t *ring;           /* the trace's records; NULL: no trace */
    cxg_cfg_t cfg;

    bool ready;                 /* the table part of the self-check has run */
    /* the stream as the application reports it */
    bool stream;
    coex_link_t link;
    /* association */
    bool have_ip;
    bool wifi_checked;
    bool hooks_pending;
    uint32_t hooks_at_ms;
    bool bi_guessed;
    /* installation refused for the moment: the actions from pend_i on */
    bool pend;
    cxp_acts_t pend_acts;
    uint8_t pend_i;
    uint8_t pend_s;
    /* behaviour check of the installation in force: the period part, then
     * the Bluetooth part over CXP_BEHAV_BT_S seconds */
    bool behav;
    bool behav_period_ok;
    uint32_t behav_ms;
    uint8_t behav_ticks;        /* seconds since the installation */
    uint8_t behav_bt_secs;
    uint8_t behav_level;        /* level in force in the first second counted */
    uint8_t behav_restarts;     /* player stream restarts that restarted the Bluetooth part */
    uint8_t restart_ago;        /* seconds since the player's stream last restarted (255: long ago) */
    uint32_t behav_bt_pkts;
    uint32_t behav_before_m;    /* mean of the seconds before (thousandths); 0: the plan's rate changed */
    cxp_watch_t watch;
    /* samples */
    coex_sample_t last;
    bool have_last;
    uint32_t last_pps;          /* Bluetooth packets accepted in the last second */
    uint32_t pps_hist[CXP_BEHAV_BT_S]; /* the last seconds' accepted packets */
    uint8_t pps_n, pps_head;
    coex_sample_t cx_prev;      /* at the previous CX line */
    bool cx_have;
    /* guards */
    cxg_guard_t guard;          /* what disabled the own table */
    uint32_t guard_events;
    uint32_t behav_fails;
    /* diagnostics */
    bool trace;
    bool lead_user;
    uint32_t now_ms;            /* time of the last call */
} cxg_t;

/* note: the notes (may be NULL), with note_ctx; ring: where the trace's
 * records go while the trace is on (NULL: no trace). */
void cxg_init(cxg_t *g, const cxg_cfg_t *cfg, const coex_policy_io_t *io, cxg_note_cb_t note, void *note_ctx,
              cxt_ring_t *ring);
/* The radio part's start and the first try of the table self-check. */
void cxg_start(cxg_t *g, uint32_t now_ms);

void cxg_stream_started(cxg_t *g, uint32_t now_ms, const coex_link_t *link);
void cxg_plan_changed(cxg_t *g, uint32_t now_ms, const coex_link_t *link);
void cxg_stream_stopped(cxg_t *g, uint32_t now_ms);
void cxg_link_down(cxg_t *g, uint32_t now_ms);

/* Station associated (a new association, also to the same access point). */
void cxg_wifi_assoc(cxg_t *g, uint32_t now_ms);
/* Disconnect, beacon timeout, address lost. */
void cxg_wifi_lost(cxg_t *g, uint32_t now_ms);
/* The station has an address. */
void cxg_wifi_ip(cxg_t *g, uint32_t now_ms);

void cxg_set_stock(cxg_t *g, uint32_t now_ms, bool stock);

/* Diagnostics `coex hold`: n = 0 ends it; level CXP_HOLD_LEVEL_KEEP or the
 * level to force with the table, refused when it is better than what the
 * user's setting and the link ceiling allow. CXG_HOLD_OK when accepted,
 * else why not. */
cxg_hold_res_t cxg_hold(cxg_t *g, uint32_t now_ms, uint8_t n, uint8_t pct, uint32_t seconds, uint8_t level);
/* Diagnostics `coex lead on|off`: whether the lead write is used; a table
 * in force is put in again at once with or without it. */
void cxg_set_lead(cxg_t *g, uint32_t now_ms, bool on);
void cxg_set_trace(cxg_t *g, bool on);
/* Test builds: runs the three self-check parts again now. */
void cxg_recheck(cxg_t *g, uint32_t now_ms);

/* Once per second. */
void cxg_tick(cxg_t *g, uint32_t now_ms);

/*
 * The state as numbers, for the status field, the CX line and the console
 * (formatted by coex_policy_show.h). The CX counters are differences since
 * the previous snapshot taken with period set, which then becomes the new
 * base (the statistics line); the console's snapshot leaves the base.
 */
typedef struct {
    uint8_t st;                 /* cxp_state_t */
    uint8_t off_reason;         /* coex_reason_t */
    bool table_on;
    uint8_t n, pct;
    uint32_t hold_left_s;
    /* the stream as the application reports it */
    bool stream;
    bool codec_has_levels;
    uint8_t link_level;         /* level in force on the link */
    uint8_t link_level_best;    /* best level the setting and the link allow, as the logic has it */
    /* the level limit */
    bool level_set;
    uint8_t level;
    uint8_t level_reason;       /* coex_reason_t */
    cxg_guard_t guard;
    /* the CX line */
    uint8_t floor_pct, max_pct;
    uint32_t lead_us;           /* the phase-end lead in force */
    uint32_t sat, win;          /* saturated and all Wi-Fi windows of the period */
    bool ts_counting;
    uint32_t unans, bursts, lost, repairs; /* of the period */
    uint32_t cap_c10;
    uint8_t cap_kind;           /* cxp_cap_kind_t */
    uint32_t need_bt_bp;
    uint32_t r_bps, g_fps, t_first_us;
    uint32_t bi_us;
    bool bi_guessed;
    uint8_t dtim;
    uint32_t table_changes;
    uint32_t fails;             /* behaviour failures in the boot */
    uint32_t installs;          /* installations and re-installations of the radio part */
    uint8_t last_rule;          /* cxp_rule_t */
    bool last_rule_applied;
    /* the proven table's valve (coex_policy_valve.h) */
    bool valve_on;
    uint8_t valve_st;           /* cxv_state_t */
    uint8_t valve_pct;
    bool held_valid;
    int32_t held_ms;            /* audio held on the device, last sample */
    uint32_t valve_starts, valve_ups, valve_falls, valve_wide_s, valve_last_up_s, valve_max_up_s;
    uint32_t valve_heavies, valve_direct, valve_shorts, valve_heavy_s;
    int32_t valve_switch_lead_ms;
    /* the drop guard (coex_policy_dropg.h) */
    bool dg_on, dg_down;
    uint16_t dg_hold;
    uint32_t dg_falls, dg_returns, dg_drops_top, dg_drops_low;
    /* the tight state (coex_policy_tight.h) */
    bool tk_on;
    uint8_t tk_st;              /* cxk_state_t */
    uint32_t tk_entries, tk_secs, tk_bounded, tk_yields;
} cxg_snap_t;

void cxg_snapshot(cxg_t *g, cxg_snap_t *out, bool period);

/*
 * The decision in force and the inputs it was taken with, for the console's
 * details: the candidates of the level in force, every level the decision
 * refused evaluated anew with those inputs (cxg_level_line() of
 * coex_policy_show.h), the record of the sink.
 */
typedef struct {
    bool stream;                /* the logic's stream */
    bool level_set, table_on;
    uint8_t level, level_reason;
    bool codec_has_levels;
    uint8_t level_best;
    uint32_t packet_us[COEX_LEVELS_MAX];
    bool env_ok;                /* env_used is valid: a stream on a master link, associated */
    cxp_env_t env_used;         /* the environment now with the inputs of the decision in force */
    uint32_t used_r, used_g, used_tf, used_c;
    cxp_level_eval_t eval;      /* candidates of the level in force */
    bool have_rec;
    cxp_record_t rec;
} cxg_detail_t;

void cxg_detail(const cxg_t *g, cxg_detail_t *out);

/* An own table is in force (installed, not waiting for the library): what
 * the network task's raised priority follows
 * (CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO). */
bool cxg_own_in_force(const cxg_t *g);

#ifdef __cplusplus
}
#endif
