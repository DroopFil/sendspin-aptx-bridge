/*
 * Parameters of the coexistence policy. Every value here only places the
 * first decision or sets a threshold; what the policy measures on the
 * running association and link (the link's capacity, the burst goodput,
 * the delay to the first frame, the source rate) replaces the estimates at
 * run time. README.md of this component describes the model they serve.
 *
 * Units: times in microseconds (_US) or seconds (_S), shares in hundredths
 * of a percent (_BP), whole percent (_PCT), rates in frames or exchanges
 * per second.
 */

#pragma once

/* --- Link capacity ---------------------------------------------------------- */

/* Prior: 1600 / slots exchanges per second times this derating, which
 * stands for repeats and the sink's own air time; an estimate, replaced by
 * the link's measured capacity once the link has been full long enough. */
#define CXP_CAP_DERATE_PERMILLE 830u
/* Slots of one exchange when the link does not say (5-slot packet). */
#define CXP_SLOTS_DEFAULT       6u
/* A second measures the link only while the sender's buffer stays
 * full: refused packets in this many seconds in a row, this one included.
 * Qualified seconds averaged into one measurement. */
#define CXP_CAP_SAT_SECONDS     3u
#define CXP_CAP_EXACT_SECONDS   5u
/* A second without refused packets in which at least this share of the
 * plan's packets was accepted shows that the share in force carried them
 * (permille). */
#define CXP_CAP_CLEAN_PERMILLE  970u
/* What the stream carried is remembered this long; a measurement below it
 * is a disturbed second, not the link, and is rejected. A Wi-Fi burst that
 * takes more than its phase lasts seconds; a link that changes for good
 * stays changed past this time. */
#define CXP_CAP_CARRIED_S       60u
/* A measurement moves an exact value by half the difference, at most this
 * percent of the value per measurement, so that one disturbed measurement
 * cannot move the level on its own. */
#define CXP_CAP_STEP_PCT        10u
/* Plausible capacities: at most the slot rate of the packet type (1600 /
 * slots), at least this permille of it; a measurement or a record outside
 * is not used. */
#define CXP_CAP_MIN_PERMILLE    150u
/* No second counts as a measurement within this time after the stream's
 * start, a table change or a level change: the stack's queue still holds
 * packets of the plan before. */
#define CXP_CAP_HOLD_S          10u
/* The qualified seconds of one measurement must fall within this span;
 * older partial sums are discarded. */
#define CXP_CAP_SPAN_S          10u
/* A measurement taken at once needs at least this many qualified
 * seconds. */
#define CXP_CAP_TAKE_MIN        3u

/* --- Budget ----------------------------------------------------------------- */

/* Bluetooth reserve over its quotient need, hundredths of a percent: the
 * link's repeats vary from second to second, and a share sized to the
 * quotient alone runs short in the worse seconds. */
#define CXP_R_BT_BP             300u
/* Reserve of the Wi-Fi window over its need, percent of itself: a window
 * at exactly its computed need saturates in a good part of its periods. */
#define CXP_R_W_PCT             10u
/* Burst goodput g, frames per second: a low estimate, so that a first
 * window is not too narrow; replaced by the measured value after
 * CXP_BURST_MIN windows with a burst. */
#define CXP_G_DEFAULT_FPS       1600u
/* Delay from the scheme restart to the first data frame: an estimate,
 * replaced by the measured value like g. */
#define CXP_T_FIRST_DEFAULT_US  3000u
/* Phase-end lead: the library's default and the shortened value the guarded
 * write sets while an own table is in force. The station stops receiving
 * this long before its phase ends; in a window of a few tens of
 * milliseconds the shorter lead leaves noticeably more of it to data. */
#define CXP_LEAD_LIB_US         5000u
#define CXP_LEAD_SHORT_US       2500u
/* Backlog the access point delivers as one burst to a station waking from
 * power save, frames: a period whose audio needs more frames than this is
 * not delivered in one window. */
#define CXP_F_AP                60u
/* Share of the TCP receive window one period's audio may use: a period
 * that fills the window stalls the sender until the next window. */
#define CXP_WND_USE_PCT         85u
/* Measured g and t_first replace the defaults after this many windows with
 * a burst; a measured g outside these bounds is not used. */
#define CXP_BURST_MIN           50u
/* The sums behind g and t_first are halved once they hold this many
 * windows: bounded, so they cannot overflow on a long association, and
 * weighted toward the recent windows. */
#define CXP_BURST_SUM_MAX       1024u
#define CXP_G_MIN_FPS           200u
#define CXP_G_MAX_FPS           20000u
/* Longest Bluetooth pause, i.e. Wi-Fi window in time, that the sink plays
 * through without a gap. */
#define CXP_GAP_MAX_US          45000u
/* Period range in beacon intervals. An access point holds the frames of a
 * station in power save only for a limited time; longer periods exceed it
 * and the frames are dropped. */
#define CXP_N_MIN               1u
#define CXP_N_MAX               4u
/* Least share of DTIM beacons the station must handle: cover = gcd(N, D) / N
 * >= NUM / DEN. Group traffic (address resolution, multicast) is sent after
 * DTIM beacons; a station that misses most of them loses it. */
#define CXP_COVER_MIN_NUM       1u
#define CXP_COVER_MIN_DEN       4u
/* Wi-Fi share of an own table, whole percent: bounds of the table image. */
#define CXP_PCT_MIN             5u
#define CXP_PCT_MAX             60u
/* Largest Wi-Fi share the table image takes: above the range of the
 * decision and the console's hold, for the valve's state with no audio due, where the Bluetooth side only
 * keeps the link and its silence going. */
#define CXP_IMAGE_PCT_MAX       80u
/* Proven table of a link whose sample rate is above CXP_PROVEN_ABOVE_HZ,
 * while an own table is allowed. For such a stream the stock table's
 * arithmetic fit does not hold under the Wi-Fi traffic the stream brings
 * (the Bluetooth send queue overflows in bursts), and the candidates of the
 * model, sized from assumed bounds stricter than what the air carries,
 * miss the table that carries both legs. The decision therefore takes no
 * arithmetic stock fit and offers one fixed candidate: period
 * CXP_PROVEN_N, Wi-Fi window CXP_PROVEN_PCT percent as floor, start and
 * max. A level is admitted when its Bluetooth need fits the rest, need_bt
 * <= 100 % - CXP_PROVEN_PCT, the budget rule of every own-table candidate;
 * otherwise the next lower level is tried on the same table. Evidence of
 * the stream itself (the stock table carried the level) still decides for
 * the stock table. */
#define CXP_PROVEN_ABOVE_HZ     48000u
#define CXP_PROVEN_N            3u
#define CXP_PROVEN_PCT          12u

/* The proven table's valve (coex_policy_valve.h): while the receive side
 * catches up, the Wi-Fi window CXP_VALVE_PCT percent on the same period and
 * the LDAC level CXP_VALVE_LEVEL (SQ), whose Bluetooth need fits beside it;
 * the level in force is kept if it is already that low. */
#define CXP_VALVE_PCT           18u
#define CXP_VALVE_LEVEL         1u
/* While no audio is due on the link (a pause, the start lead of a start or a
 * track change) the same period with a Wi-Fi window of CXP_VALVE_HEAVY_PCT
 * percent and the link's lowest level, which carries the silence in the
 * rest (the link's polling and its remote-control messages need little). */
#define CXP_VALVE_HEAVY_PCT     80u
/* The valve's marks (cxv_cfg_t, in its order): low_ms, up_ms, rise_ms,
 * drop_ms, hold_s, hold_max_s, drop_s, quick_s, fed_need, switch_ms. A
 * server that has caught up keeps a lead of a few seconds (more for a
 * material of a higher bit rate); a track change leaves a few hundred
 * milliseconds; intake that stops drains a second per second. up_ms lies
 * well inside the caught-up range and low_ms well below it, so that a
 * caught-up stream neither falls back nor stays wide. */
#define CXV_CFG_DEFAULT { 1200, 2000, 600, 1500, 5, 40, 3, 30, 1, 1200 }
/* The drop guard's thresholds (cxd_cfg_t, in its order): n, secs, hold_s,
 * hold_max_s, quiet_s, quick_s, start_s. A clean link drops a packet now
 * and then, and a handful in one second at most; a link that cannot carry
 * the level drops several in every second. */
#define CXD_CFG_DEFAULT { 3, 2, 30, 240, 10, 60, 10 }
/* The proven table's tight state (coex_policy_tight.h): while the Bluetooth
 * sender is behind, the Wi-Fi window CXP_TIGHT_PCT percent on the same
 * period, the level unchanged. The window still holds the time-sync
 * exchange (its first message leaves within a few milliseconds of the
 * opening, and a burst's round trip must fit the window to be used), the
 * first frame after the restart and the phase-end lead, with room for a
 * window's frames at the stream's mean rate; the period, and with it the
 * share of beacons the station handles, stays that of the proven table.
 * Below about this share the Wi-Fi side is at its limit (most windows cut
 * at the phase end, time-sync messages unanswered), so it is not taken
 * lower. The window carries the stream with a smaller reserve for dense
 * passages and catch-up than the proven one, which is why the state is
 * held only for a bounded time. */
#define CXP_TIGHT_PCT           10u
/* The tight state's thresholds (cxk_cfg_t, in its order): ovf_n, clear_s,
 * max_s, rest_s. One refusal of the stack's send queue marks the sender
 * behind: a link that keeps up never fills the queue, and the queue
 * refuses well before the sender drops a packet. The clear time is longer
 * than the gap between the refusal bursts of one rise in retransmissions,
 * so that one rise is one entry. The bound and the rest are a few tens of
 * seconds and equal, so that over a long stretch the proven window is in
 * force at least about half of the time for the Wi-Fi side's reserve. */
#define CXK_CFG_DEFAULT { 1, 3, 30, 30 }

/* --- Source bit rate --------------------------------------------------------- */

/* Framing of the stream on the wire over the PCM payload (WebSocket and
 * Sendspin headers, TCP/IP headers are not part of the segment payload):
 * permille added. */
#define CXP_FRAMING_PERMILLE    10u
/* Dense material of a lossless stream, permille of the PCM rate: an upper
 * estimate until the running estimate below has a minute of the stream. */
#define CXP_LOSSLESS_PERMILLE   850u
/* The running estimate: largest ten-second mean of the last minute, plus a
 * tenth. */
#define CXP_RATE_BLOCK_S        10u
#define CXP_RATE_BLOCKS         6u
#define CXP_RATE_MARGIN_PCT     10u

/* --- Settle and hold ---------------------------------------------------------- */

/* The times below are set from the spacing of the player's time-sync
 * bursts (several seconds) and from how long a disturbance of the air
 * lasts: shorter, a burst or one disturbance would count as the table's
 * failure; longer, a table that does not carry the stream would stay in
 * force with audible gaps. */

#define CXP_SETTLE_S            3u
#define CXP_SETTLE_KNOWN_S      2u   /* the record says this decision held */
#define CXP_SETTLE_MAX_S        10u
/* Catch-up over: receive rate below 13/10 of R for this many seconds. */
#define CXP_CATCHUP_NUM         13u
#define CXP_CATCHUP_DEN         10u
#define CXP_CATCHUP_S           2u
/* No own table within this time after the station has an address again. */
#define CXP_ASSOC_WAIT_S        3u
/* A second ACL link: suspended until this long after it is gone. */
#define CXP_ACL_WAIT_S          5u
/* The library selected another table (paging, inquiry) for longer than
 * this: suspended. */
#define CXP_OTHER_TABLE_S       2u

#define CXP_DWELL_S             3u   /* nothing but "failing" judged after a table change or a stream restart */
/* A restart of the player's stream within a running audio stream (a track
 * change): the pipe is flushed and refilled, the connection delivers the
 * new stream's catch-up and the player syncs anew. Its underruns, repairs
 * and pipe fill are not judged in the restart second and this many
 * seconds after it in all (the classification window). */
#define CXP_RESTART_GRACE_S     5u
/* At most this many restarts within CXP_RESTART_SPAN_S get that grace; a
 * later one in the span is judged like any other second. Track changes in
 * quick succession stay within it, while a link that keeps losing the
 * player's stream cannot hide its underruns behind the restarts it causes. */
#define CXP_RESTART_GRACED_MAX  3u
#define CXP_RESTART_SPAN_S      60u
#define CXP_HOLD_S              60u  /* stock table after a failed behaviour check */
#define CXP_LEVEL_GAP_S         10u  /* at most one level change per this time */
/* Bluetooth short this many seconds in a row on the stock table: the stock
 * table does not carry the level in force after all. */
#define CXP_AT_LIMIT_S          5u
/* The burst shape moved when an input moved by more than this. */
#define CXP_SHAPE_MOVED_PCT       10u
#define CXP_BEHAV_FAILS_MAX     3u   /* period failures of the behaviour check per boot before the table is disabled */
/* Behaviour check after an installation. Period: judged
 * this long after it, on the median distance of the scheme restarts,
 * which must lie between these fractions of N beacon intervals
 * (permille); at least this many distances. */
#define CXP_BEHAV_S             2u
#define CXP_BEHAV_LO_PERMILLE   800u
#define CXP_BEHAV_HI_PERMILLE   1100u
#define CXP_BEHAV_DIST_MIN      2u
#define CXP_BEHAV_DIST_MAX      16u
/* Bluetooth: the packets accepted over this many whole seconds on the new
 * table, after skipping the seconds in which the plan may still follow a
 * level change, against what the new table should carry (the plan's
 * rate, or the capacity times the new share) and, for a change of the
 * table alone, the mean of as many seconds before it. One second's count
 * varies by several percent on an unchanged table; the mean over the span
 * may fall this many percent below both before it counts. */
#define CXP_BEHAV_BT_S          5u
#define CXP_BEHAV_BT_SKIP_S     1u
#define CXP_BEHAV_BT_TOL_PCT    10u
/* A Bluetooth failure says less about the table than a wrong period: it
 * ends the own table for the stream at this count, never for the boot. */
#define CXP_BEHAV_BT_STREAM_MAX 2u

/* Level a link in the slave role is limited to (SQ). */
#define CXP_ROLE_LEVEL          1u

/* --- Classification ----------------------------------------------------------- */

/* Saturated windows (the window ended with data still arriving) and TCP
 * repairs separate a healthy table from a failing one: a healthy one
 * saturates a minority of its windows and repairs a few segments a
 * minute; a failing one saturates most and repairs several per second. */

#define CXP_CLASS_S             5u   /* sliding window */
#define CXP_CLASS_MIN_WINDOWS   8u   /* fewer Wi-Fi windows: no judgement of saturation */
#define CXP_SAT_OK_PCT          25u
#define CXP_SAT_BAD_PCT         50u
#define CXP_LOSS_RATE           3u   /* repairs per second */
#define CXP_LOSS_S              3u
#define CXP_IDLE_DIV            10u  /* idle: stream octets below R / this */
#define CXP_BURST_STRESS        2u   /* unanswered messages in one burst */
#define CXP_UNDERRUN_SECONDS    2u   /* seconds with underruns among the last five */
/* Bluetooth short: a deficit sustained over the span, not one second's
 * refusals: a single second of refusals is absorbed by the sink's buffer
 * and does not interrupt the audio. Among the last CXP_BT_SPAN_S judged
 * seconds at least
 * CXP_BT_SHORT_SECONDS with refused packets (the stack's queue stays at
 * its limit), and the refused packets at least CXP_BT_SHORT_PCT of those
 * offered over the span. */
#define CXP_BT_SPAN_S           10u
#define CXP_BT_SHORT_SECONDS    6u
#define CXP_BT_SHORT_PCT        2u
/* A refused packet is a lost audio packet (the stream drops it): heavy
 * loss in bursts is short as well, whatever the count of seconds. At least
 * CXP_BT_HEAVY_SECONDS with refused packets among the span, and the
 * refused packets at least CXP_BT_HEAVY_PCT of those offered over it. */
#define CXP_BT_HEAVY_SECONDS    3u
#define CXP_BT_HEAVY_PCT        5u

/* The stock table carries a level when the stream ran it on that table
 * this long with Bluetooth not short and Wi-Fi neither stressed nor
 * failing (two time-sync bursts). */
#define CXP_STOCK_HELD_S        20u

/* --- Record of the sink -------------------------------------------------------- */

#define CXP_RECORD_HELD_S       90u  /* a level held this long counts for the record */
/* Streams in which the top level failed (the check of the burst shape
 * left it for Wi-Fi), counted in the record up to CXP_TOP_FAILS_MAX; a
 * stream that held the top level for CXP_RECORD_HELD_S takes one off. A
 * count of one or more lets the record's capacity count as measured. */
#define CXP_TOP_FAILS_MAX       3u
