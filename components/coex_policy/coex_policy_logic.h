/*
 * Pure logic of the coexistence policy (README.md of this component has the
 * full description). A stream settles on the library's table, then one
 * decision is taken and kept for the stream:
 *   - 44.1 and 48 kHz, and every stream without the proven table: the
 *     levels from the best allowed down; the first that the library's
 *     table carries (by the stream's evidence or the budget arithmetic) or
 *     that an own table carries (the best candidate period) is taken.
 *     Without an own table (not allowed, or no candidate) the walk ends
 *     at the best level the library's table carries. Once per stream a
 *     measured burst shape that fails the period in force decides again
 *     from the level in force (another period or a lower level).
 *   - Above 48 kHz with a codec with levels and an own table allowed: the
 *     proven table (CXP_PROVEN_N, CXP_PROVEN_PCT), the levels that fit
 *     beside it; the arithmetic candidates are computed for display only.
 *     While it is in force the valve (coex_policy_valve.h) widens the
 *     window at SQ while the receive side catches up and gives Wi-Fi most
 *     of the period while no audio is due, the tight state
 *     (coex_policy_tight.h) shortens the Wi-Fi window for a bounded time
 *     while the stack's send queue refuses packets, the drop guard
 *     (coex_policy_dropg.h) lowers the top level by one while the sender
 *     drops packets, and the glue drives tick-tock and the start lead.
 *     The valve, the tight state and the guard act only when the player
 *     reports the audio it holds.
 *   - A second link or another library table suspends the decision, a
 *     failed behaviour check holds the library's table for a while; both
 *     end in the decision again. Guards (self-check, read-back, behaviour,
 *     watch) and every event that ends a stream or the association return
 *     to the library's table.
 *
 * Its parts: the budget arithmetic and the decision per stream, the
 * link-capacity and source-rate estimates, the table image, the evaluation
 * of the start-up self-check, the receive tap's per-window counting and TCP
 * parsing, the classification of the once-per-second sample, the record of
 * the sink and the state machine.
 *
 * No ESP-IDF include, no clock, no allocation: times come in as arguments
 * (milliseconds of a monotonic clock, wrapping), and every effect on the
 * radio or the audio link is returned as an ordered list of actions for the
 * caller to execute. Built by the firmware (components/coex_policy) and by
 * the host tests (test/host/coex_policy).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coex_policy_params.h"
#include "coex_policy_valve.h"
#include "coex_policy_dropg.h"
#include "coex_policy_tight.h"

#ifdef __cplusplus
extern "C" {
#endif

#define COEX_LEVELS_MAX 5u /* LDAC: HQ, SQ, Q0, Q1, MQ; 0 is the best */

/* Why the level in force is below the best one allowed (shown in the status). */
typedef enum {
    COEX_R_NONE = 0,
    COEX_R_MTU,    /* the link ceiling (set by bt_source, not by the policy) */
    COEX_R_ROLE,   /* the bridge is slave on this link */
    COEX_R_LINK,   /* the link's capacity does not carry the level even with the smallest window */
    COEX_R_WIFI,   /* the Wi-Fi stream's need does not leave enough */
    COEX_R_SETTLE, /* stream start */
    COEX_R_HOLD,   /* wait after a failure */
    COEX_R_BUSY,   /* second link, Wi-Fi reassociating, paging */
    COEX_R_GUARD,  /* the own table is disabled */
    COEX_R_OFF,    /* setting "coex stock" */
    COEX_R_DROPS,  /* the link drops packets at the top level (drop guard); not a failed level */
} coex_reason_t;

const char *cxp_reason_name(coex_reason_t r);

typedef enum {
    COEX_STOCK = 0, /* the library's table */
    COEX_WINDOW,    /* own table: one Wi-Fi window per N beacon intervals */
} coex_mode_t;

/* Role of the bridge on the audio link. */
#define COEX_ROLE_MASTER  0u
#define COEX_ROLE_SLAVE   1u
#define COEX_ROLE_UNKNOWN 0xffu

/* The audio link, from bt_source. */
typedef struct {
    uint8_t sink[6];
    uint8_t role;               /* COEX_ROLE_* */
    uint8_t codec_has_levels;   /* LDAC */
    uint8_t level;              /* level in force, 0 = best; 0xff not known yet */
    uint8_t level_best;         /* worse of the user's setting and the link ceiling */
    uint8_t level_worst;
    uint32_t packet_us[COEX_LEVELS_MAX]; /* nominal packet interval per level; [0] only without levels */
    uint16_t packet_octets;     /* media packet with its L2CAP header */
    uint8_t slots;              /* slots of one exchange; 0 = unknown */
    uint32_t rate_hz;
} coex_link_t;

/* Source format codes of coex_sample_t.src_codec. */
#define COEX_SRC_NONE     0u
#define COEX_SRC_PCM      1u
#define COEX_SRC_LOSSLESS 2u /* FLAC */
#define COEX_SRC_LOSSY    3u /* Opus: bounded by the lossless figure */

/*
 * Once per second. Counters run since boot and may wrap; the logic takes
 * differences. pipe_min_fill_ms is the lowest fill since the previous
 * sample, ss_stream / ss_synced / lib_other_table / acl_links the state now.
 */
typedef struct {
    /* bt_source */
    uint32_t bt_packets, bt_send_full, bt_txq_overflow, bt_media_drop;
    /* audio pipe */
    uint32_t pipe_min_fill_ms, pipe_nominal_ms, pipe_underruns;
    /* Sendspin player */
    bool ss_stream, ss_synced;
    bool ss_counting;             /* the time-sync counters are live (else ts=off) */
    uint32_t ss_bursts, ss_unanswered, ss_lost_sync;
    uint32_t ss_starts;           /* streams the player started (a track change restarts one) */
    uint8_t src_codec, src_bits;
    uint32_t src_rate_hz;
    uint8_t acl_links;          /* ACL links up, the audio link included */
    /* receive tap and scheme hooks (coex_policy_radio) */
    uint32_t rx_windows, rx_sat;  /* Wi-Fi windows closed, of them saturated */
    uint32_t rx_octets;           /* octets of the Sendspin connection */
    uint32_t tcp_repairs;         /* retransmissions and holes */
    uint32_t burst_n, burst_first_us, burst_frames, burst_us; /* windows with a burst: sums */
    uint32_t restarts;
    bool lib_other_table;         /* the library selected a table other than its streaming one */
    /* appended for the valve of the proven table (coex_policy_valve.h) */
    bool ss_lead_valid;           /* ss_lead_ms is known */
    int32_t ss_lead_ms;           /* audio held on the device: newest chunk's play time minus now */
    uint32_t ss_clock_fed;        /* measurements the time filter took, since boot */
    bool ss_start_valid;          /* ss_to_play_ms is known */
    int32_t ss_to_play_ms;        /* time until the first chunk of the current start plays */
    /* appended for the tight state (coex_policy_tight.h) */
    uint32_t bt_txq_lines;        /* refusals of the stack's send queue (its overflow lines), since boot */
} coex_sample_t;

/* --- Budget and decision -------------------------------------------------- */

/* Environment of one decision. */
typedef struct {
    uint32_t bi_us;             /* beacon interval; 0: not associated */
    uint8_t dtim;               /* DTIM period; 0 = unknown (treated as 1) */
    uint32_t c10;               /* link capacity, tenths of exchanges per second */
    uint32_t r_bps;             /* source bit rate on the wire */
    uint32_t g_fps;             /* burst goodput, frames per second */
    uint32_t t_first_us;
    uint32_t lead_own_us;       /* lead while an own table is in force */
    uint32_t lead_lib_us;       /* the library's lead (stock table) */
    uint32_t mss;               /* TCP segment payload */
    uint32_t wnd;               /* TCP receive window */
    uint32_t gap_max_us;
    uint8_t stock_wifi_pct, stock_bt_pct; /* the library's streaming table */
    bool table_allowed;         /* an own table may be installed */
    /* Packets per second (thousandths) the stock table has carried in this
     * stream: a level at or below this rate fits the stock table whatever
     * the arithmetic says. 0: none. */
    uint32_t stock_pps_m;
    /* The link's sample rate is above CXP_PROVEN_ABOVE_HZ (a codec with
     * levels): with table_allowed, the proven table
     * decides instead of the stock arithmetic and the candidates. */
    bool high_rate;
} cxp_env_t;

/* Why a period is not a candidate. */
typedef enum {
    CXP_CAND_OK = 0,
    CXP_CAND_WND,
    CXP_CAND_BACKLOG,
    CXP_CAND_GAP,
    CXP_CAND_BUDGET,
    CXP_CAND_COVER,
    CXP_CAND_PROVEN,            /* another period is the proven table's */
} cxp_cand_fail_t;

const char *cxp_cand_fail_name(cxp_cand_fail_t f);

typedef struct {
    uint8_t n;
    cxp_cand_fail_t fail;
    uint32_t frames_m;          /* F(N), thousandths of frames */
    uint32_t w_need_us;
    uint8_t floor_pct, max_pct, start_pct;
    bool tight;
    int32_t slack_bp;           /* max - floor x (1 + r_w), hundredths of a percent */
    uint8_t cover_gcd;          /* gcd(N, D): cover = cover_gcd / N */
} cxp_cand_t;

typedef enum {
    CXP_FIT_NONE = 0,
    CXP_FIT_STOCK,
    CXP_FIT_WINDOW,
} cxp_fit_t;

/* One level (one packet interval) against the environment. */
typedef struct {
    uint32_t need_bt_bp;        /* pps / C */
    uint32_t bt_min_bp;
    cxp_fit_t fit;
    uint8_t chosen;             /* index into cand when fit == CXP_FIT_WINDOW */
    coex_reason_t reason;       /* LINK or WIFI when fit == CXP_FIT_NONE */
    bool proven;                /* the window is the proven table's (fit == CXP_FIT_WINDOW) */
    cxp_cand_t cand[CXP_N_MAX]; /* cand[i] is N = i + 1 */
} cxp_level_eval_t;

void cxp_eval_level(const cxp_env_t *env, uint32_t packet_us, cxp_level_eval_t *out);

/* What an evaluation is made of: the policy keeps these inputs, not the
 * evaluation (cxp_eval_level() is pure, so the same inputs give the same
 * evaluation again). Not set: the evaluation is all zero. */
typedef struct {
    cxp_env_t env;
    uint32_t packet_us;
    bool set;
} cxp_eval_src_t;

void cxp_eval_src_set(cxp_eval_src_t *s, const cxp_env_t *env, uint32_t packet_us);
void cxp_eval_from(const cxp_eval_src_t *s, cxp_level_eval_t *out);

/* The order of preference among candidates: true when a is preferred to b. */
bool cxp_cand_better(const cxp_cand_t *a, const cxp_cand_t *b);

typedef struct {
    coex_mode_t mode;
    uint8_t period;             /* N */
    uint8_t wifi_pct, floor_pct, max_pct;
    uint16_t lead_us;           /* 0: the library's value */
    uint8_t level_limit;        /* best level that fits */
    coex_reason_t reason;       /* why level_limit is below level_best; COEX_R_NONE otherwise */
    bool proven;                /* the own table is the proven table of a high-rate link */
    bool tight;
    uint32_t need_bt_bp;        /* of the chosen level */
    bool fits;                  /* false: not even the worst level fits; stock at the worst */
} coex_decision_t;

/*
 * Walks the levels from `from` to the link's worst and takes the first that
 * fits (stock first, then an own table; on a high-rate link with an own
 * table allowed, the stream's stock evidence, then the proven table, see
 * coex_policy_params.h). Without an association: stock, no
 * limit. A link that is not master: stock, limited to CXP_ROLE_LEVEL with
 * reason ROLE. `evals` (may be NULL) receives the evaluation of every level
 * walked, indexed by level.
 */
void cxp_decide(const cxp_env_t *env, const coex_link_t *link, uint8_t from, coex_decision_t *out,
                cxp_level_eval_t *evals);

/* The best level from `from` on that the stock table carries; the worst
 * level if none does. */
uint8_t cxp_stock_level(const cxp_env_t *env, const coex_link_t *link, uint8_t from);

/* --- Link capacity ---------------------------------------------------------- */

typedef enum {
    CXP_CAP_PRIOR = 0,
    CXP_CAP_LOWER,              /* what the stream carried raised the prior */
    CXP_CAP_EXACT,              /* from measurements on the saturated link */
} cxp_cap_kind_t;

typedef struct {
    uint32_t c10;               /* in use for the decisions */
    cxp_cap_kind_t kind;
    bool changed;               /* since the record was last written */
    uint32_t prior_c10;         /* from the packet type */
    uint32_t max_c10;           /* the packet type's slot rate: no link carries more */
    uint32_t lb_c10;            /* most the stream carried (pps / share), this stream; 0 none */
    uint32_t carried_c10;       /* the same within the last CXP_CAP_CARRIED_S seconds */
    uint16_t carried_age_s;
    uint8_t run_s;              /* seconds in a row with refused packets */
    uint8_t n_meas;             /* measurements taken in this stream */
    uint8_t n_sat;              /* qualified seconds collected */
    uint32_t sum_sat_c10;
    uint32_t rejected;          /* qualified seconds below what the stream carried */
    uint32_t tick;              /* seconds seen (counted and skipped) */
    uint32_t sum_start;         /* tick of the first qualified second collected */
    uint8_t hold_s;             /* seconds left in which no second qualifies */
} cxp_cap_t;

uint32_t cxp_cap_prior_c10(uint8_t slots);
/* Prior from the slots, then the sink's record (exact replaces; a lower
 * bound only raises). rec_c10 0: no record. A record outside what the
 * packet type allows is not used. */
void cxp_cap_init(cxp_cap_t *c, uint8_t slots, uint32_t rec_c10, bool rec_exact);
/*
 * One second of a master link while Wi-Fi carries the stream, with one
 * table in force for the whole second: packets accepted, packets refused,
 * the Bluetooth share of the table in force and the plan's packets per
 * second (thousandths). Returns true when the value in use moved.
 *
 * A second without refusals that carried the plan's rate shows pps / share
 * as a lower bound: it raises the value in use when above it, and an exact
 * value below it was wrong and is dropped. A second counts as a
 * measurement only when the buffer stayed full (refusals in
 * CXP_CAP_SAT_SECONDS seconds in a row) and accepted / share is not below
 * what the stream carried within CXP_CAP_CARRIED_S; CXP_CAP_EXACT_SECONDS
 * of them make one measurement. The stream's first measurement replaces
 * the value in use (a prior, a bound, or the record's value, which is a
 * starting point only); each later one moves it by half the difference,
 * at most CXP_CAP_STEP_PCT.
 */
bool cxp_cap_second(cxp_cap_t *c, uint32_t accepted, uint32_t refused, uint32_t bt_share_bp, uint32_t pps_m);
/* A second that cannot count (the table or level changed during it, the
 * library had another table, a second link): breaks the run of full
 * seconds; what was carried ages. */
void cxp_cap_skip(cxp_cap_t *c);
/* The measurement from the qualified seconds collected so far, at once;
 * false when fewer than CXP_CAP_TAKE_MIN were collected (they are
 * discarded) or the value did not move. */
bool cxp_cap_take(cxp_cap_t *c);
/* The buffer has stayed full long enough for a second to qualify. */
bool cxp_cap_saturated(const cxp_cap_t *c);
/* The stream started, the table or the level changed: no second qualifies
 * for CXP_CAP_HOLD_S, and the qualified seconds collected so far (of the
 * plan before) are discarded. */
void cxp_cap_hold(cxp_cap_t *c);

/* --- Source bit rate -------------------------------------------------------- */

uint32_t cxp_rate_announced(uint8_t codec, uint8_t bits, uint32_t rate_hz, uint8_t channels);

typedef struct {
    uint32_t announced_bps;
    uint32_t block[CXP_RATE_BLOCKS]; /* octets of completed ten-second blocks */
    uint8_t n_blocks, head;
    uint32_t cur_oct;
    uint8_t cur_s;
} cxp_rate_t;

void cxp_rate_init(cxp_rate_t *r, uint32_t announced_bps);
void cxp_rate_second(cxp_rate_t *r, uint32_t octets);
/* Announced figure until the first block, then the largest block mean plus
 * a tenth. */
uint32_t cxp_rate_bps(const cxp_rate_t *r);

/* --- Table image ------------------------------------------------------------ */

#define CXP_IMAGE_LEN 10u
/* The library's streaming table at the pinned commit. */
extern const uint8_t cxp_stock_image_pinned[CXP_IMAGE_LEN];

typedef enum {
    CXP_IMG_OK = 0,
    CXP_IMG_PHASES,             /* not two phases */
    CXP_IMG_PERIOD,             /* period count not 1 */
    CXP_IMG_WIFI_FLAG,          /* Wi-Fi phase flag octet zero */
    CXP_IMG_BT_FLAG,            /* Bluetooth phase flag octet zero */
    CXP_IMG_SUM,                /* shares do not add up to 100 */
    CXP_IMG_DIFFERS,            /* not the recorded image */
} cxp_img_check_t;

cxp_img_check_t cxp_stock_image_check(const uint8_t img[CXP_IMAGE_LEN]);
/* Own table for (N, Wi-Fi share) from a stock image; false (out untouched)
 * when the stock image fails its check or (N, pct) is out of range. */
bool cxp_table_image(const uint8_t stock[CXP_IMAGE_LEN], uint8_t n, uint8_t wifi_pct, uint8_t out[CXP_IMAGE_LEN]);

/* --- Self-check ------------------------------------------------------------- */

#define CXP_DIS_TABLE 0x01u
#define CXP_DIS_LEAD  0x02u
#define CXP_DIS_DTIM  0x04u

typedef enum {
    CXP_CHK_OK = 0,
    CXP_CHK_VERSION,
    CXP_CHK_IMAGE,
    CXP_CHK_POINTER,
    CXP_CHK_GETTERS,
    CXP_CHK_INTERVAL,
    CXP_CHK_INTERVAL_MATCH,
    CXP_CHK_PM_ATTACHED,
    CXP_CHK_IDLE_TIMER,
    CXP_CHK_LEAD_DEFAULT,
    CXP_CHK_DTIM,
    CXP_CHK_HOOK_RESTART,
    CXP_CHK_HOOK_RX,
} cxp_check_t;

const char *cxp_check_name(cxp_check_t c);

typedef struct {
    cxp_check_t failed;         /* first failed check */
    uint8_t disable;            /* CXP_DIS_* */
} cxp_check_result_t;

/* Table part, when the component starts. */
typedef struct {
    bool version_matches;
    uint8_t stock[CXP_IMAGE_LEN];
    bool pointer_is_library_table;
    uint8_t getter_period;      /* coex_schm_curr_period_get() */
    uint8_t getter_phase0[4];   /* coex_schm_get_phase_by_idx(0) */
    const uint8_t *pointer_image; /* image the pointer shows (for the getters' comparison) */
} cxp_check_table_t;

/* Wi-Fi part, at the first association. */
typedef struct {
    uint32_t schm_interval;     /* coex_schm_interval_get(): units of 100 us */
    uint32_t bi_us;             /* beacon interval in the Wi-Fi library's running state */
    bool pm_attached;
    uint32_t idle_timer_us;     /* running idle timer */
    uint32_t overall_period;    /* the scheme's overall period count */
    uint32_t lead_cfg_us, lead_run_us;
    uint32_t dtim;
} cxp_check_wifi_t;

/* Hooks, after the association. */
typedef struct {
    uint32_t restarts_since_assoc;
    uint32_t rx_frames_tap;
    uint32_t rx_frames_if;      /* frames the interface received meanwhile */
} cxp_check_hooks_t;

cxp_check_result_t cxp_check_table(const cxp_check_table_t *r);
cxp_check_result_t cxp_check_wifi(const cxp_check_wifi_t *r);
cxp_check_result_t cxp_check_hooks(const cxp_check_hooks_t *r);

/* --- Behaviour check and watch --------------------------------------------- */

/* Median of n values (n <= CXP_BEHAV_DIST_MAX; 0 for n == 0). */
uint32_t cxp_median_u32(const uint32_t *v, unsigned n);

typedef enum {
    CXP_BEHAV_OK = 0,
    CXP_BEHAV_WAIT,             /* too few scheme restarts, or too few seconds, yet to judge */
    CXP_BEHAV_PERIOD,           /* restarts not once per N beacon intervals */
    CXP_BEHAV_BT,               /* Bluetooth clearly below what the new table should carry */
} cxp_behav_t;

const char *cxp_behav_name(cxp_behav_t b);

/*
 * Period part of the behaviour check of an installed table: dist_us the
 * distances of the scheme restarts since the installation, period and
 * bi_us the table's period count and the beacon interval. With `final`
 * (the time for the check is over) too few restarts count as PERIOD
 * instead of WAIT.
 */
cxp_behav_t cxp_behaviour_eval(const uint32_t *dist_us, unsigned n, uint8_t period, uint32_t bi_us, bool final);

/*
 * Bluetooth part: `pkts` packets accepted in `secs` whole seconds on the
 * new table (the seconds right after the installation not among them).
 * expect_pps_m: what the new table should carry, packets per second in
 * thousandths (the plan's rate, or the link's capacity times the new
 * Bluetooth share when that is less; cxp_behaviour_expect_pps_m());
 * before_pps_m: the mean of the seconds before the installation when the
 * plan's rate did not change with it, 0 otherwise. WAIT until
 * CXP_BEHAV_BT_S seconds are in; BT when the mean is more than
 * CXP_BEHAV_BT_TOL_PCT below the expectation and, if known, below what
 * the previous table carried.
 */
cxp_behav_t cxp_behaviour_bt(uint32_t pkts, unsigned secs, uint32_t expect_pps_m, uint32_t before_pps_m);

/* What the scheme's table pointer shows. */
typedef enum {
    CXP_PTR_NONE = 0,           /* no table (the scheme has not started) */
    CXP_PTR_LIB_STREAM,         /* the library's streaming table */
    CXP_PTR_LIB_OTHER,          /* another table of the library */
    CXP_PTR_OWN,                /* the own table in force */
    CXP_PTR_OWN_SPARE,          /* the other own buffer, which must never be in force */
    CXP_PTR_UNKNOWN,            /* none of these */
} cxp_ptr_t;

const char *cxp_ptr_name(cxp_ptr_t p);

typedef enum {
    CXP_WATCH_OK = 0,
    CXP_WATCH_REINSTALL,        /* the library's streaming table came back unseen: install again */
    CXP_WATCH_FAIL,             /* restore the library's table, own table off for the boot */
} cxp_watch_res_t;

typedef struct {
    uint8_t other_s;            /* consecutive seconds with another library table in `window` */
    uint8_t stream_s;           /* consecutive seconds the streaming table was found in `window` */
} cxp_watch_t;

/*
 * Once per second. own_expected: the policy has an own table in force
 * (state `window`). In `window` the pointer must show the own table, or
 * another library table for at most CXP_OTHER_TABLE_S seconds (paging,
 * inquiry; the policy suspends after that); the streaming table means a
 * status change was not seen by the wrapper, which is repaired once and
 * fails when it is found again in the next second. Outside `window` the
 * pointer must never show an own buffer.
 */
cxp_watch_res_t cxp_watch_step(cxp_watch_t *w, bool own_expected, cxp_ptr_t shows);

/* --- Receive tap ------------------------------------------------------------ */

/* A window counts as saturated when its last frame came this close to the
 * station's phase-end timer, or after it. */
#define CXP_SAT_MARGIN_US 3000u

typedef struct {
    uint32_t windows, sat;
    uint32_t burst_n, burst_first_us, burst_frames, burst_us;
} cxp_tap_cnt_t;

typedef struct {
    bool valid;
    uint32_t seq;               /* restart count at the window's start */
    uint32_t n;
    uint32_t first_us, last_us;
} cxp_tap_win_t;

/* A received frame `since_us` after the start of window `seq`. sat_from_us:
 * the phase-end timer minus CXP_SAT_MARGIN_US (UINT32_MAX: not known),
 * applied to the window this call closes. */
void cxp_tap_frame(cxp_tap_win_t *w, cxp_tap_cnt_t *c, uint32_t seq, uint32_t since_us, uint32_t sat_from_us);
/* Closes the open window once the restart count has moved past it. */
void cxp_tap_flush(cxp_tap_win_t *w, cxp_tap_cnt_t *c, uint32_t seq, uint32_t sat_from_us);

/* --- TCP segments of the Sendspin connection ------------------------------ */

typedef struct {
    uint32_t saddr, daddr;      /* network order as on the wire, compared only */
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint16_t payload;
    uint8_t flags;
} cxp_tcp_seg_t;

#define CXP_TCP_FIN 0x01u
#define CXP_TCP_SYN 0x02u
#define CXP_TCP_RST 0x04u
#define CXP_TCP_PSH 0x08u
#define CXP_TCP_ACK 0x10u

/* An Ethernet II frame carrying IPv4 and TCP (no fragment, complete
 * headers); false for anything else. */
bool cxp_tcp_parse_eth(const uint8_t *f, size_t len, cxp_tcp_seg_t *s);

typedef struct {
    bool valid;
    uint32_t peer;
    uint16_t peer_port;
    uint32_t next;              /* highest sequence number seen + 1 */
    /* The audio connection's peer as the player names it (cxp_tcp_want);
     * while set, only its segments are the flow, whatever else opens a
     * connection to the same port. */
    bool want_set;
    uint32_t want_peer;
    uint16_t want_port;
} cxp_tcp_flow_t;

typedef struct {
    uint32_t segs, octets;
    uint32_t retx, retx_octets;
    uint32_t holes, hole_octets;
    uint32_t flows, other;
} cxp_tcp_cnt_t;

/* The server's port also serves pages and other connections. Without a
 * named peer the newest connection (its SYN) is taken as the flow; with
 * one, only that peer's segments are, and any other connection to the
 * port counts as other. */
void cxp_tcp_rx(cxp_tcp_flow_t *f, cxp_tcp_cnt_t *c, const cxp_tcp_seg_t *s);
/* Names the audio connection's peer (address in network order as on the
 * wire, port in host order); port 0 clears it. */
void cxp_tcp_want(cxp_tcp_flow_t *f, uint32_t peer, uint16_t port);

/* --- Classification --------------------------------------------------------- */

typedef enum {
    CXP_WIFI_NOJ = 0,           /* no judgement */
    CXP_WIFI_IDLE,
    CXP_WIFI_OK,
    CXP_WIFI_STRESSED,
    CXP_WIFI_FAILING,
} cxp_wifi_class_t;

const char *cxp_wifi_class_name(cxp_wifi_class_t c);

typedef struct {
    cxp_wifi_class_t wifi;
    bool lossy;
    bool bt_short;              /* a deficit sustained over CXP_BT_SPAN_S, or media packets dropped */
    bool bt_hard;               /* the stack dropped media packets in this second */
    uint8_t sat_pct;            /* of the last five seconds; 0xff: too few windows */
    uint8_t bt_ref_secs;        /* seconds with refusals in the span */
} cxp_class_t;

/* One second's differences. */
typedef struct {
    uint32_t win, sat, oct, rep, under, refused, pkts, bursts, unans, lost;
    uint32_t drops;             /* media packets the stack dropped after accepting them */
    uint32_t min_fill_ms, nominal_ms;
    bool synced, stream;
    bool restart;               /* the player's stream (re)started in this second */
} cxp_sec_t;

/* Classification state: the last five seconds and the burst history. Of
 * each second only what the window judges is kept: its receive windows
 * and saturated windows, and whether it had TCP repairs or underruns. */
typedef struct {
    uint32_t win[CXP_CLASS_S], sat[CXP_CLASS_S];
    uint8_t rep_mask, under_mask; /* bit i: second i of the window had repairs / underruns */
    uint8_t n, head;
    uint8_t desync_run;         /* consecutive seconds without sync while a stream runs */
    uint8_t loss_run;           /* consecutive seconds above CXP_LOSS_RATE */
    uint32_t unans_acc;         /* unanswered since the last completed burst */
    /* Bluetooth span: refused and offered packets of the last judged
     * seconds; emptied at every change of the table or the level. */
    uint16_t bt_ref[CXP_BT_SPAN_S];
    uint16_t bt_off[CXP_BT_SPAN_S];
    uint8_t bt_n, bt_head;
    bool grace_burst;           /* the next completed burst is not judged */
    uint8_t restart_s;          /* seconds left in which a stream restart's effects are not judged */
    uint8_t restart_span_s;     /* seconds left of the span the graced restarts are counted in */
    uint8_t restarts_graced;    /* restarts given the grace within that span */
    uint32_t last_refused;      /* refused packets of the last second, for the trace */
} cxp_classifier_t;

/* Differences of two samples. */
void cxp_sample_delta(const coex_sample_t *prev, const coex_sample_t *cur, cxp_sec_t *out);
void cxp_class_reset(cxp_classifier_t *k);
/* No stream, or its octets below a tenth of R (0: below one octet). */
bool cxp_sec_idle(const cxp_sec_t *sec, uint32_t r_bps);
/*
 * Feeds one second; r_bps for the idle test; dwell: only "failing" judged.
 * A second with sec->restart (the player's stream ended and started again,
 * a track change, or a resume) starts CXP_RESTART_GRACE_S seconds in which
 * the underruns, TCP repairs and pipe fill the restart causes are not
 * judged; the underruns and repairs of the seconds before it (the end of
 * the old stream, the gap) are dropped from the window, and the next
 * time-sync burst is not judged. Only CXP_RESTART_GRACED_MAX restarts
 * within CXP_RESTART_SPAN_S get the grace; a later one is judged as is.
 */
void cxp_classify(cxp_classifier_t *k, const cxp_sec_t *sec, uint32_t r_bps, bool dwell, cxp_class_t *out);
/* Whether a restart in the next second fed would get the grace. */
bool cxp_class_graces_restart(const cxp_classifier_t *k);
/* The table or the level changed: the Bluetooth span and the histories
 * start empty, the evidence was about the table before. */
void cxp_class_changed(cxp_classifier_t *k);

/* --- Record of the sink ----------------------------------------------------- */

#define CXP_RECORD_VERSION 2u

/* Why settle started the stream at its level (shown in its trace line). */
#define CXP_PLAN_DECIDED   0u   /* the decision for the link and the stream */
#define CXP_PLAN_RECORD    1u   /* the record held this decision before */

typedef struct {
    uint8_t version;
    uint8_t c_exact;            /* 1: exact, 0: lower bound */
    uint16_t c10;               /* 0: none */
    uint8_t level;              /* best level that held for a whole stream; 0xff none */
    uint8_t mode;               /* coex_mode_t it ran at */
    uint8_t period;
    uint8_t role_outcome;       /* 0 untried, 1 paging gave master, 2 it did not */
    uint32_t rate_hz;
    uint32_t gap_max_us;        /* 0: the default */
    uint8_t top_fails;          /* recent streams in which the top level failed (CXP_TOP_FAILS_MAX at most) */
} cxp_record_t;

void cxp_record_clear(cxp_record_t *r);

/* --- Policy: state machine ---------------------------------------------------- */

typedef enum {
    CXP_ST_OFF = 0,
    CXP_ST_IDLE,
    CXP_ST_SETTLE,
    CXP_ST_STOCK,
    CXP_ST_WINDOW,
    CXP_ST_HOLD,
    CXP_ST_SUSPEND,
} cxp_state_t;

const char *cxp_state_name(cxp_state_t s);

typedef enum {
    CXP_ACT_REMOVE = 1,         /* the library's table back (and the lead restored) */
    CXP_ACT_INSTALL,            /* own table n, pct; lead_us 0: the library's lead */
    CXP_ACT_LEVEL,              /* level limit with its reason */
} cxp_act_kind_t;

typedef struct {
    cxp_act_kind_t kind;
    uint8_t n, pct;
    uint16_t lead_us;
    bool share_only;            /* INSTALL: a share move within the period in force; the checks of an installation are not armed again */
    uint8_t level;
    coex_reason_t reason;
} cxp_act_t;

/*
 * Actions of one call, in the order they must be executed. The caller stops
 * at the first that fails and reports it (cxp_guard_failed()). A level
 * raised after an INSTALL is applied only after the table's read-back
 * passed; a level lowered before a table change is applied first.
 */
#define CXP_ACTS_MAX 4u
typedef struct {
    cxp_act_t a[CXP_ACTS_MAX];
    uint8_t n;
} cxp_acts_t;

/* The rule of a tick or an event: what changed the decision in force, or
 * (STOCK_BAD) what was only counted. */
typedef enum {
    CXP_RULE_NONE = 0,
    CXP_RULE_NEXT_PERIOD,       /* the burst shape check: another period */
    CXP_RULE_STOCK_BAD,         /* a second of failing Wi-Fi on the stock table: counted only */
    CXP_RULE_LEVEL_DOWN,        /* the burst shape check: a lower level */
    CXP_RULE_SETTLE,            /* the decision at the end of settle */
    CXP_RULE_HOLD_END,          /* a hold ended: the decision again */
    CXP_RULE_SUSPEND,           /* a condition without an own table began */
    CXP_RULE_RESUME,            /* ... ended: settle again */
    CXP_RULE_VALVE_WIDE,        /* the proven table's valve: wide while the receive side catches up */
    CXP_RULE_VALVE_NARROW,      /* ... caught up: the proven share and level again */
    CXP_RULE_VALVE_HEAVY,       /* ... no audio due: Wi-Fi most of the air, the lowest level */
    CXP_RULE_DROP_FALL,         /* the drop guard: the sender drops packets at the top level, one level down */
    CXP_RULE_DROP_RETURN,       /* ... its hold is over and the sender has kept up: back */
    CXP_RULE_TIGHT_IN,          /* the tight state: the sender is behind, the shorter Wi-Fi window */
    CXP_RULE_TIGHT_OUT,         /* ... caught up, bounded or yielded: the proven share again */
} cxp_rule_t;

const char *cxp_rule_name(cxp_rule_t r);

typedef struct {
    uint32_t mss, wnd;          /* TCP segment payload and receive window of the build */
    bool table_enabled;         /* CONFIG_BRIDGE_COEX_POLICY_TABLE and the identity check */
    bool lead_enabled;          /* CONFIG_BRIDGE_COEX_POLICY_LEAD */
    uint8_t stock_wifi_pct, stock_bt_pct;
} cxp_cfg_t;

#define CXP_SUSP_WIFI  0x01u
#define CXP_SUSP_ACL   0x02u
#define CXP_SUSP_OTHER 0x04u

typedef struct {
    cxp_cfg_t cfg;
    cxp_state_t st;
    coex_reason_t off_reason;   /* OFF: GUARD or OFF */
    bool guard_boot;            /* own table disabled for this boot */
    bool guard_stream;          /* ... for this stream */
    bool setting_stock;
    bool lead_ok;
    uint8_t behav_fails;        /* period failures of the behaviour check in this boot */
    uint8_t behav_bt_fails;     /* Bluetooth failures of the behaviour check in this stream */

    /* association */
    bool assoc;
    uint32_t bi_us;
    uint8_t dtim;
    bool dtim_disabled;         /* the DTIM read-out failed its check: treated as unknown */
    uint32_t assoc_ms;          /* station has an address */
    uint32_t g_fps, t_first_us; /* measured on this association; 0: default */
    /* sums since the association, halved at CXP_BURST_SUM_MAX windows */
    uint32_t burst_n, burst_first_us, burst_frames, burst_us;

    /* stream */
    bool stream;
    coex_link_t link;
    cxp_record_t rec;
    bool have_rec;
    uint32_t stream_ms;
    cxp_cap_t cap;
    /* What the stock table has carried in this stream (cxp_env_t), and the
     * seconds the level in force has run on it without a fault. */
    uint32_t stock_pps_m;
    uint32_t stock_try_pps_m;
    uint16_t stock_ok_s;
    /* The table or the level changed since the last sample, or may have
     * (an installation pending): the next second does not count for the
     * capacity. */
    bool cap_mixed;
    cxp_rate_t rate;

    /* in force */
    coex_decision_t dec;        /* last decision */
    cxp_eval_src_t eval;        /* inputs of the evaluation of the decision's level (cxp_eval()) */
    /* ... of the last decision taken, in force only once applied */
    cxp_eval_src_t dec_eval;
    bool dec_eval_ok;
    bool table_on;
    uint8_t n, pct;
    uint8_t level;              /* level limit applied */
    coex_reason_t level_reason;
    uint32_t level_ms;          /* last level change */
    bool level_set;

    /* settle */
    uint32_t settle_s;          /* seconds since settle started */
    uint8_t settle_need_s;
    uint8_t catchup_s;

    /* suspend */
    uint8_t susp;               /* CXP_SUSP_* */
    uint32_t acl_gone_s;        /* seconds since the second link went */
    uint32_t other_s;           /* seconds the library has had another table */

    /* the stream's run */
    uint32_t active_s;          /* seconds not idle in this stream */
    uint32_t dwell_until;       /* active_s until which nothing but failing is judged */
    uint32_t hold_left_s;
    uint8_t short_floor_s;      /* seconds in a row Bluetooth was short on the stock table */
    uint32_t used_r, used_g, used_tf, used_c; /* inputs of the decision in force */
    bool shape_checked;         /* the decision checked once against the measured burst shape */
    bool idle;
    uint32_t held_level_s;      /* seconds the level in force has held */
    uint8_t best_held;          /* best level held CXP_RECORD_HELD_S in this stream; 0xff none */
    uint8_t failed_levels;      /* bit l: level l was left downward on the stream's evidence */
    uint8_t settle_plan;        /* CXP_PLAN_*: why the stream started at its level */
    uint32_t wifi_bad_stock;    /* seconds of failing Wi-Fi on the stock table (rule stock-bad) */
    uint32_t table_changes, installs;

    /* the decision in force is the proven table of a high-rate link (CXP_PROVEN_*) */
    bool proven;
    /* its valve (coex_policy_valve.h): wide share and lower level while
     * the receive side catches up */
    cxv_t valve;
    cxv_cfg_t valve_cfg;
    bool valve_on;
    uint8_t valve_pct;          /* the wide share */
    uint8_t valve_heavy_pct;    /* the share while no audio is due */
    uint8_t valve_level;        /* the level the valve lowered; 0xff none */
    coex_reason_t valve_reason; /* ... and its reason */
    /* the drop guard (coex_policy_dropg.h): one level down while the sender drops packets */
    cxd_t dropg;
    cxd_cfg_t dropg_cfg;
    bool dropg_on;
    /* the tight state (coex_policy_tight.h): the shorter Wi-Fi window while the sender is behind */
    cxk_t tight;
    cxk_cfg_t tight_cfg;
    bool tight_on;

    /* diagnostics: `coex hold` */
    bool diag_hold;
    bool diag_used;             /* a hold ran in this stream: no record */
    uint32_t diag_left_s;
    cxp_rule_t last_rule;       /* rule of the last tick */
    bool last_rule_applied;     /* false: counted only (stock-bad) */

    cxp_classifier_t cls;
    cxp_class_t last_class;
    coex_sample_t prev;
    bool have_prev;
} cxp_t;

void cxp_init(cxp_t *p, const cxp_cfg_t *cfg);

/* The evaluation of the level in force (made again from its inputs). */
void cxp_eval(const cxp_t *p, cxp_level_eval_t *out);

/* Environment of a decision from the policy's state. */
void cxp_env(const cxp_t *p, cxp_env_t *env);

/* Events. `acts` is cleared and filled. */
void cxp_stream_started(cxp_t *p, uint32_t now_ms, const coex_link_t *link, const cxp_record_t *rec,
                        uint32_t src_bps, cxp_acts_t *acts);
void cxp_plan_changed(cxp_t *p, uint32_t now_ms, const coex_link_t *link, cxp_acts_t *acts);
void cxp_stream_stopped(cxp_t *p, uint32_t now_ms, cxp_acts_t *acts);
void cxp_link_down(cxp_t *p, uint32_t now_ms, cxp_acts_t *acts);
/* Disconnect, beacon timeout, new association, roam. */
void cxp_wifi_lost(cxp_t *p, uint32_t now_ms, cxp_acts_t *acts);
/* The station has an address; beacon interval and DTIM period read. */
void cxp_wifi_up(cxp_t *p, uint32_t now_ms, uint32_t bi_us, uint8_t dtim);
void cxp_set_stock(cxp_t *p, uint32_t now_ms, bool stock, cxp_acts_t *acts);
/* A guard failed (self-check, installation): for this stream or for the boot. */
void cxp_guard_failed(cxp_t *p, uint32_t now_ms, bool boot, cxp_acts_t *acts);
/*
 * The behaviour check after an installation failed. period:
 * the scheme does not run the table as written, which counts toward
 * disabling the own table for the boot (CXP_BEHAV_FAILS_MAX); otherwise
 * the Bluetooth figure was below the expectation, which may be the stream
 * or the capacity estimate as well as the table: it counts only within
 * the stream (CXP_BEHAV_BT_STREAM_MAX, then the stock table for the rest
 * of it).
 */
void cxp_behaviour_failed(cxp_t *p, uint32_t now_ms, bool period, cxp_acts_t *acts);
/* Packets per second (thousandths) the table in force should carry at the
 * level in force: the plan's rate, or the capacity in use times the
 * table's Bluetooth share when that is less. 0: not known. */
uint32_t cxp_behaviour_expect_pps_m(const cxp_t *p);
/* Self-check result: disables parts for the boot. */
void cxp_disable(cxp_t *p, uint32_t now_ms, uint8_t dis, cxp_acts_t *acts);
/* Diagnostics: an own table fixed for `seconds` in place of the decision
 * (the guards still act). n = 0: end it.
 * level: the level limit forced with it (reason hold; never above what the
 * user's setting and the link allow), CXP_HOLD_LEVEL_KEEP to leave the
 * limit in force. A stream with a hold writes no record of the sink. */
#define CXP_HOLD_LEVEL_KEEP 0xffu
void cxp_diag_hold(cxp_t *p, uint32_t now_ms, uint8_t n, uint8_t pct, uint32_t seconds, uint8_t level,
                   cxp_acts_t *acts);

/* Once per second. */
void cxp_tick(cxp_t *p, uint32_t now_ms, const coex_sample_t *s, cxp_acts_t *acts);

/*
 * The environment with the inputs the decision in force was taken with (R,
 * g, t_first and C; the rest as now), so that a refused better level can be
 * evaluated beside the one in force (cxp_eval_level() with its packet
 * interval). false when there is nothing to evaluate: no stream, no
 * association, a link that is not master.
 */
bool cxp_env_used(const cxp_t *p, cxp_env_t *env);

/* Record of the sink to store at stream end; true when it changed. */
bool cxp_record_update(const cxp_t *p, cxp_record_t *rec);

/*
 * Whether the network task runs at the raised priority (one below the
 * Wi-Fi task) now. option: CONFIG_BRIDGE_COEX_POLICY_TCPIP_PRIO;
 * own_in_force: an own table is in force; core: the core the task is
 * pinned to (-1: none). Raised only on core 0, where it shares the core
 * with the radio tasks it works with. On core 1 the raised priority would
 * put it above the Bluetooth sender and the encoder, which it would then
 * preempt in the middle of a packet; there it keeps its configured
 * priority.
 */
bool cxp_tcpip_raise(bool option, bool own_in_force, int core);

/* The proven table of a high-rate link is in force, not under a console hold. */
bool cxp_proven_in_force(const cxp_t *p);

/* The proven table's valve (coex_policy_valve.h): on or off, the wide share
 * (CXP_PCT_MIN..CXP_PCT_MAX; 0 keeps it). Until the next reboot. */
void cxp_valve_set(cxp_t *p, bool on, uint8_t pct);

/* The drop guard (coex_policy_dropg.h): on or off. Until the next reboot. */
void cxp_dropg_set(cxp_t *p, bool on);
/* The tight state (coex_policy_tight.h): on or off. Until the next reboot. */
void cxp_tight_set(cxp_t *p, bool on);

#ifdef __cplusplus
}
#endif
