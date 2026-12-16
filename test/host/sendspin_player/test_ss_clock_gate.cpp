/*
 * Host tests of the clock gate and slew of components/sendspin_player
 * (ss_clock_gate.h, header only), alone and in front of the Sendspin
 * library's own clock filter (its time_filter.cpp, built here as it is).
 * The library wrappers that apply them are target-only.
 *
 * The scenarios replay half round trips of time-sync bursts recorded while
 * the bridge streamed to a Bluetooth speaker at the high and at the
 * standard LDAC rate. A measurement's offset is off by part of the round
 * trip above the path's own, on one side, as when the replies queue behind
 * audio on the downlink.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

extern "C" {
#include "check.h"
}
#include "ss_clock_gate.h"
#include "time_filter.h"

namespace {

// Half round trips (us) of the bursts' best measurements.
const int64_t BUSY[] = { 80737,  100986, 80232,  102097, 163173, 25689,  37341,  32267,  199353, 165887, 29910,
                         69183,  49959,  52808,  165677, 140079, 126303, 138321, 126489, 92136,  125385, 109731,
                         84257,  78671,  131412, 114794, 126049, 81068,  108809, 137130, 51241 };
const int64_t STANDARD[] = { 30942, 18375, 30556, 34448, 12829, 25881, 30220, 5686, 13670, 13484 };
const int64_t IDLE = 4389;
// Half round trips (us) of the bursts of a connection made for a high-rate
// stream: one before the stream, then the ones while the server sent its
// lead (recorded on the board).
const int64_t START[] = { 3978, 34750, 35491, 35552, 39564, 30948, 42621 };

const ss_clock_gate_cfg_t CFG = { 8, 300, 3000, 200 };
const int64_t BURST_US = 9000000;
const int64_t SLEW = 400;
const int64_t PASS = 20000;

uint32_t s_rng;
double rnd()
{
    s_rng = s_rng * 1103515245u + 12345u;
    return ((s_rng >> 8) & 0xFFFF) / 65535.0;
}

enum Scenario {
    QUIET_WITH_LATE, // a quiet path, every fourth burst late
    STANDARD_RATE,   // the standard rate's round trips throughout
    PATH_CHANGE,     // the path's own round trip rises and stays
    CLOCK_SET,       // the server's clock is set forward
    START_UP,        // one quiet burst, then the bursts while the server sends its lead, then a quiet path
    START_UP_LATE,   // the same without the quiet burst: the connection's first burst is a late one
};

struct Result {
    double max_step_ms;   // largest change of playback's error between two 100 ms looks
    double max_err_ms;    // largest playback error after the first bursts
    int rejected, weighted;
    int first_accept_after_change; // bursts from the path change to the first accepted one
    int rejected_after_settle;     // rejections from the change + history + 1 on
    int follow_bursts;             // bursts from the clock set until within 3 ms
    int resyncs;                   // playback moved more than 5 ms from where it was last aligned
    int resyncs_late;              // the same from burst 10 on
    double max_err_late_ms;        // largest playback error from burst 10 on
};

// gate: the wrappers' path (ss_clock_gate_apply, ss_clock_slew_apply), with
// active as `sendspin clock on|off` sets it; without gate the library alone.
Result run(Scenario sc, bool gate, double ppm, int bursts, bool active = true)
{
    s_rng = 1;
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    ss_clock_slew_t sl = {};
    sendspin::SendspinTimeFilter f;
    const double o0 = 1e9;
    const int change = 20;
    int64_t t = 1000000;
    double prev = NAN;
    double anchor = NAN;
    Result r = {};
    r.first_accept_after_change = -1;
    r.follow_bursts = -1;
    for (int b = 0; b < bursts; b++) {
        int64_t e;
        double own = IDLE;
        switch (sc) {
        case QUIET_WITH_LATE:
            e = (b % 4 == 3) ? BUSY[b % 31] : 4000 + (int64_t)(rnd() * 4000);
            break;
        case STANDARD_RATE:
            e = b == 0 ? IDLE : STANDARD[(b - 1) % 10];
            break;
        case PATH_CHANGE:
            own = b < change ? IDLE : 40000;
            e = (int64_t)own + STANDARD[b % 10] / 4;
            break;
        case START_UP:
        case START_UP_LATE:
            if (b == 0 && sc == START_UP) {
                e = START[0];
            } else if (b < 7) {
                e = START[b == 0 ? 1 : b]; // the start's lead
            } else {
                e = (b % 4 == 3) ? BUSY[b % 31] : 4000 + (int64_t)(rnd() * 4000); // then as a quiet path
            }
            break;
        default: // CLOCK_SET
            e = (b % 4 == 3) ? BUSY[b % 31] : 4000 + (int64_t)(rnd() * 4000);
            break;
        }
        const double set = (sc == CLOCK_SET && b >= change) ? 50000.0 : 0.0;
        const double truth = o0 + ppm * 1e-6 * t + set;
        const double extra = e > own ? e - own : 0;
        const double bias = -extra * (0.5 + 0.5 * rnd()) + (rnd() - 0.5) * 0.5 * own;
        const int64_t m = (int64_t)(truth + bias);
        int64_t e_in = e;
        bool feed = true;
        if (gate) {
            const ss_clock_gate_verdict_t v = ss_clock_gate_apply(active, &CFG, &g, e, t, &e_in);
            feed = v != SS_CLOCK_GATE_REJECT;
            if (v == SS_CLOCK_GATE_RESTART) {
                f.reset(); // as the wrapper does
            }
            r.rejected += !feed;
            r.weighted += v == SS_CLOCK_GATE_WEIGHTED;
            if (sc == PATH_CHANGE && b >= change) {
                if (feed && r.first_accept_after_change < 0) {
                    r.first_accept_after_change = b - change;
                }
                if (!feed && b >= change + SS_CLOCK_GATE_HIST + 1) {
                    r.rejected_after_settle++;
                }
            }
        }
        if (feed) {
            f.update(m, e_in, t);
        }
        for (int k = 0; k < 90; k++) {
            const int64_t now = t + k * 100000;
            const double tr = o0 + ppm * 1e-6 * now + set;
            const int64_t server = (int64_t)(now + tr);
            const int64_t d = f.compute_client_time(server) - server;
            const int64_t p = gate ? ss_clock_slew_apply(active, &sl, d, now, SLEW, PASS) : d;
            const double err = (double)(server + p) - (double)now;
            if (!std::isnan(prev)) {
                r.max_step_ms = std::fmax(r.max_step_ms, std::fabs(err - prev) / 1000.0);
            }
            prev = err;
            // the sync task's hard resync: more than 5 ms from the last alignment
            if (std::isnan(anchor) || std::fabs(err - anchor) > 5000.0) {
                r.resyncs += !std::isnan(anchor);
                r.resyncs_late += !std::isnan(anchor) && b >= 10;
                anchor = err;
            }
            if (b >= 10) {
                r.max_err_late_ms = std::fmax(r.max_err_late_ms, std::fabs(err) / 1000.0);
            }
            const bool settling = sc == CLOCK_SET && b >= change && r.follow_bursts < 0;
            if (b >= 3 && !settling) {
                r.max_err_ms = std::fmax(r.max_err_ms, std::fabs(err) / 1000.0);
            }
            if (sc == CLOCK_SET && b >= change && k == 89 && r.follow_bursts < 0 && std::fabs(err) < 3000) {
                r.follow_bursts = b - change + 1;
            }
        }
        t += BURST_US;
    }
    return r;
}

void test_first_passes()
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    int64_t out = 0;
    CHECK(ss_clock_gate_judge(&CFG, &g, 200000, 0, &out) == SS_CLOCK_GATE_PASS);
    CHECK_EQ(out, 200000);
}

void test_judge()
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    g.fed = SS_CLOCK_GATE_HIST; // a grown filter (the first measurements: test_first_two)
    int64_t out = 0;
    CHECK(ss_clock_gate_judge(&CFG, &g, 10000, 0, &out) == SS_CLOCK_GATE_PASS);
    // at or below the floor, or below the absolute bound: as it is
    CHECK(ss_clock_gate_judge(&CFG, &g, 10000, 1000, &out) == SS_CLOCK_GATE_PASS);
    CHECK(ss_clock_gate_judge(&CFG, &g, 2000, 2000, &out) == SS_CLOCK_GATE_PASS);
    // floor now 2000 (+ age): up to three times it is weighted by its ratio
    CHECK(ss_clock_gate_judge(&CFG, &g, 4000, 3000, &out) == SS_CLOCK_GATE_WEIGHTED);
    CHECK(out >= 7900 && out <= 8000);
    CHECK(ss_clock_gate_judge(&CFG, &g, 7000, 4000, &out) == SS_CLOCK_GATE_REJECT);
}

void test_floor_ages()
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    int64_t out = 0;
    ss_clock_gate_judge(&CFG, &g, 5000, 0, &out);
    CHECK_EQ(ss_clock_gate_floor(&CFG, &g, 0), 5000);
    // 200 us per second of age
    CHECK_EQ(ss_clock_gate_floor(&CFG, &g, 10 * 1000000), 7000);
    // a measurement rejected now passes later against the aged floor
    CHECK(ss_clock_gate_judge(&CFG, &g, 30000, 1000000, &out) == SS_CLOCK_GATE_REJECT);
    ss_clock_gate_reset(&g);
    ss_clock_gate_judge(&CFG, &g, 5000, 0, &out);
    CHECK(ss_clock_gate_judge(&CFG, &g, 30000, 60 * 1000000, &out) != SS_CLOCK_GATE_REJECT);
}

void test_history_bound()
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    ss_clock_gate_cfg_t c = CFG;
    c.relax_us_per_s = 0;
    int64_t out = 0;
    ss_clock_gate_judge(&c, &g, 1000, 0, &out);
    for (int i = 1; i <= SS_CLOCK_GATE_HIST; i++) {
        ss_clock_gate_judge(&c, &g, 50000, i, &out);
    }
    // the low one has left the history
    CHECK_EQ(ss_clock_gate_floor(&c, &g, 100), 50000);
}

void test_slew()
{
    ss_clock_slew_t s = {};
    CHECK_EQ(ss_clock_slew(&s, 1000, 0, SLEW, PASS), 1000);
    // 10 ms away, one second later: 400 us of it
    CHECK_EQ(ss_clock_slew(&s, 11000, 1000000, SLEW, PASS), 1400);
    // within what the rate allows: taken
    CHECK_EQ(ss_clock_slew(&s, 1500, 1500000, SLEW, PASS), 1500);
    // beyond the pass-through bound: taken at once
    CHECK_EQ(ss_clock_slew(&s, 100000, 1500100, SLEW, PASS), 100000);
    // rate 0: as it is
    CHECK_EQ(ss_clock_slew(&s, 0, 1500200, 0, PASS), 0);
}

// Late bursts on a quiet path: without the gate playback sees steps well
// above the library's 5 ms hard-resync threshold; with it no step beyond
// what the slew allows between two looks.
void test_late_no_step()
{
    const Result stock = run(QUIET_WITH_LATE, false, 30, 70);
    const Result gated = run(QUIET_WITH_LATE, true, 30, 70);
    printf("late bursts: step stock %.2f ms gated %.2f ms; rejected %d weighted %d\n", stock.max_step_ms,
           gated.max_step_ms, gated.rejected, gated.weighted);
    CHECK(stock.max_step_ms > 2.0);
    CHECK(gated.max_step_ms <= SLEW * 0.1 / 1000.0 + 0.01);
    CHECK(gated.rejected > 0);
}

// A crystal-size drift, ten minutes, late bursts among the quiet ones: the
// playback clock stays within a few ms of the truth.
void test_drift_tracked()
{
    for (double ppm : { -50.0, 20.0, 50.0 }) {
        const Result r = run(QUIET_WITH_LATE, true, ppm, 70);
        printf("drift %+.0f ppm: largest error %.2f ms\n", ppm, r.max_err_ms);
        CHECK(r.max_err_ms < 5.0);
    }
}

// The standard rate's round trips: smaller errors and no steps.
void test_standard_rate()
{
    const Result stock = run(STANDARD_RATE, false, 30, 70);
    const Result gated = run(STANDARD_RATE, true, 30, 70);
    printf("standard rate: error stock %.2f gated %.2f ms, step stock %.2f gated %.2f ms\n", stock.max_err_ms,
           gated.max_err_ms, stock.max_step_ms, gated.max_step_ms);
    CHECK(gated.max_err_ms < stock.max_err_ms);
    CHECK(gated.max_step_ms < 0.1);
}

// A path that became slower for good is followed: measurements are taken
// again within the history's length, and none is kept out afterwards.
void test_path_change()
{
    const Result r = run(PATH_CHANGE, true, 30, 70);
    printf("path change: first taken after %d bursts, kept out afterwards %d\n", r.first_accept_after_change,
           r.rejected_after_settle);
    CHECK(r.first_accept_after_change >= 0 && r.first_accept_after_change <= SS_CLOCK_GATE_HIST);
    CHECK_EQ(r.rejected_after_settle, 0);
}

// A server clock set forward is followed in bounded time, no slower than
// without the gate.
void test_clock_set()
{
    const Result stock = run(CLOCK_SET, false, 30, 70);
    const Result gated = run(CLOCK_SET, true, 30, 70);
    printf("clock set: followed after %d bursts (stock %d)\n", gated.follow_bursts, stock.follow_bursts);
    CHECK(gated.follow_bursts > 0 && gated.follow_bursts <= 20);
    CHECK(stock.follow_bursts > 0 && gated.follow_bursts <= stock.follow_bursts + 3);
}

// A connection made for a stream: its first bursts are measured while the
// server sends its lead. Without the gate the second measurement sets the
// offset and the drift from a late one, and playback resynchronises hard
// several times while the filter works it off; with the gate neither of
// the filter's first two measurements is a late one, also when the
// connection's very first burst is (then playback is off until the first
// quiet burst restarts the filter, and settled from then on).
void test_start_up()
{
    for (Scenario sc : { START_UP, START_UP_LATE }) {
        const Result stock = run(sc, false, 30, 25);
        const Result gated = run(sc, true, 30, 25);
        printf("%s: resyncs stock %d gated %d (from burst 10: %d / %d), largest error from burst 10 stock %.2f "
               "gated %.2f ms\n",
               sc == START_UP ? "start-up" : "start-up, first burst late", stock.resyncs, gated.resyncs,
               stock.resyncs_late, gated.resyncs_late, stock.max_err_late_ms, gated.max_err_late_ms);
        CHECK_EQ(gated.resyncs_late, 0);
        if (sc == START_UP) {
            // with one quiet burst to start from (as a connection made
            // before the stream has): none at all, where the library alone
            // resynchronises several times
            CHECK(stock.resyncs >= 4);
            CHECK_EQ(gated.resyncs, 0);
            CHECK(gated.max_err_ms < 5.0);
        } else {
            // nothing quiet to start from: off until the first quiet burst
            // restarts the filter, no worse than the library alone
            CHECK(gated.resyncs <= stock.resyncs);
        }
    }
}

// One burst of a replay: client time (s from the first), half round trip
// and the measurement's bias (us).
struct Burst {
    double at_s;
    int64_t e, bias;
};

struct Replay {
    int resyncs;           // playback moved more than 5 ms from where it was last aligned
    double second_at_s;    // when the filter took its second measurement; -1: never
    double max_err_late_ms; // largest playback error from late_from_s on
    double followed_s;     // first look after the clock set within 3 ms of the truth; -1: never
};

// The bursts through the gate into the library's filter; playback looks
// every 100 ms, the clock drifting by ppm, the server's clock set forward
// by set_us at set_at_s.
Replay replay(const Burst *b, int n, double ppm, double late_from_s, double set_at_s = 1e9, double set_us = 0,
              bool gate = true)
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    ss_clock_slew_t sl = {};
    sendspin::SendspinTimeFilter f;
    const double o0 = 1e9;
    const int64_t t0 = 1000000;
    Replay r = { 0, -1, 0, -1 };
    double anchor = NAN;
    for (int i = 0; i < n; i++) {
        const int64_t t = t0 + (int64_t)(b[i].at_s * 1e6);
        const double set = b[i].at_s >= set_at_s ? set_us : 0.0;
        const int64_t m = (int64_t)(o0 + ppm * 1e-6 * t + set + b[i].bias);
        int64_t e_in = b[i].e;
        const ss_clock_gate_verdict_t v = ss_clock_gate_apply(gate, &CFG, &g, b[i].e, t, &e_in);
        if (v == SS_CLOCK_GATE_RESTART) {
            f.reset();
        }
        if (v != SS_CLOCK_GATE_REJECT) {
            const int before = g.fed;
            f.update(m, e_in, t);
            if (before == 2 && r.second_at_s < 0) {
                r.second_at_s = b[i].at_s;
            }
        }
        const double next = i + 1 < n ? b[i + 1].at_s : b[i].at_s + 9.0;
        for (double s = b[i].at_s; s < next; s += 0.1) {
            const int64_t now = t0 + (int64_t)(s * 1e6);
            const double tr = o0 + ppm * 1e-6 * now + (s >= set_at_s ? set_us : 0.0);
            const int64_t server = (int64_t)(now + tr);
            const int64_t d = f.compute_client_time(server) - server;
            const int64_t p = ss_clock_slew_apply(gate, &sl, d, now, SLEW, PASS);
            const double err = (double)(server + p) - (double)now;
            if (s >= set_at_s && r.followed_s < 0 && std::fabs(err) < 3000.0) {
                r.followed_s = s - set_at_s;
            }
            if (std::isnan(anchor) || std::fabs(err - anchor) > 5000.0) {
                r.resyncs += !std::isnan(anchor);
                anchor = err;
            }
            if (s >= late_from_s) {
                r.max_err_late_ms = std::fmax(r.max_err_late_ms, std::fabs(err) / 1000.0);
            }
        }
    }
    return r;
}

// A connection made for a high-rate stream while the network queued the
// replies behind a backlog for minutes (round trips recorded on the board in
// that state): one quiet burst before the stream, then bursts late by tens
// to hundreds of ms, one of them at about two minutes with an error the
// aged floor had grown to admit and a bias of about 16 ms, then quiet ones.
// The second measurement must not be the late one.
void test_backlog_second()
{
    const Burst b[] = {
        { 0, 4011, 0 },           { 9, 34750, -26715 },     { 18, 468361, -448718 },  { 27, 26966, -19324 },
        { 36, 467533, -432835 },  { 45, 111586, -79765 },   { 54, 39241, -5438 },     { 63, 372646, -315676 },
        { 72, 400414, -376572 },  { 81, 410452, -347764 },  { 90, 35491, -24809 },    { 99, 39564, -21380 },
        { 108, 30948, -21094 },   { 117, 42621, -7183 },    { 126, 24000, 16500 },    { 135, 35552, -28321 },
        { 144, 5200, 600 },       { 153, 4800, -900 },      { 162, 6100, 1200 },      { 171, 4500, -300 },
        { 180, 5600, 700 },       { 189, 4900, -500 },
    };
    // the hole this closes: the aged floor at the late burst admits it
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    int64_t out = 0;
    ss_clock_gate_judge(&CFG, &g, 4011, 0, &out);
    CHECK(ss_clock_gate_floor(&CFG, &g, 126 * 1000000LL) >= 24000);
    const Replay r = replay(b, (int)(sizeof(b) / sizeof(b[0])), 20, 0);
    printf("backlog: second measurement at %.0f s, resyncs %d, largest error %.2f ms\n", r.second_at_s, r.resyncs,
           r.max_err_late_ms);
    CHECK(r.second_at_s >= 144);
    CHECK_EQ(r.resyncs, 0);
    CHECK(r.max_err_late_ms < 5.0);
}

// A clean network: the lead's bursts (recorded) are kept out and the first
// quiet burst after it becomes the second measurement.
void test_clean_second()
{
    Burst b[24];
    int n = 0;
    b[n++] = { 0, START[0], 0 };
    for (int i = 1; i < 7; i++, n++) {
        b[n] = { 9.0 * i, START[i], -START[i] * 7 / 10 };
    }
    for (; n < 24; n++) {
        b[n] = { 9.0 * n, 4000 + (n % 3) * 800, (n % 2 ? 1 : -1) * 600 };
    }
    const Replay r = replay(b, n, 20, 0);
    printf("clean: second measurement at %.0f s, resyncs %d, largest error %.2f ms\n", r.second_at_s, r.resyncs,
           r.max_err_late_ms);
    CHECK(r.second_at_s >= 63 && r.second_at_s <= 63);
    CHECK_EQ(r.resyncs, 0);
    CHECK(r.max_err_late_ms < 5.0);
}

// A path slow from the start for good (the first burst before the stream
// was quick, every later one 40 ms with an ordinary, two-sided spread): the
// second measurement is taken after the bounded wait, not never, and the
// clock is followed from then on.
void test_slow_path_second()
{
    Burst b[40];
    int n = 0;
    b[n++] = { 0, 4000, 0 };
    for (; n < 40; n++) {
        b[n] = { 9.0 * n, 40000 + (n % 4) * 1000, (n % 2 ? 1 : -1) * 2000 };
    }
    const Replay r = replay(b, n, 20, 200);
    printf("slow path: second measurement at %.0f s, resyncs %d, largest error from 200 s %.2f ms\n",
           r.second_at_s, r.resyncs, r.max_err_late_ms);
    const double wait = SS_CLOCK_GATE_SECOND_WAIT_US / 1e6;
    CHECK(r.second_at_s > wait && r.second_at_s < wait + 60);
    CHECK(r.max_err_late_ms < 5.0);
}

// A server clock set forward by 50 ms while the filter waits for its second
// measurement, and once it has it: followed in both cases within bounded
// time (the library alone for comparison).
void test_clock_set_second()
{
    for (double set_at : { 30.0, 150.0 }) {
        Burst b[60];
        int n = 0;
        b[n++] = { 0, 4000, 0 };
        for (; n < 60; n++) {
            b[n] = { 9.0 * n, (n < 7 ? START[n] : 4000 + (n % 3) * 800),
                     n < 7 ? -START[n] * 7 / 10 : (n % 2 ? 1 : -1) * 1500 };
        }
        const Replay gated = replay(b, n, 20, 1e9, set_at, 50000);
        const Replay stock = replay(b, n, 20, 1e9, set_at, 50000, false);
        printf("clock set at %.0f s: followed after %.0f s (library alone %.0f s)\n", set_at, gated.followed_s,
               stock.followed_s);
        CHECK(gated.followed_s >= 0 && stock.followed_s >= 0);
        // within 20 bursts, as test_clock_set (steps below the pass-through bound are slewed)
        CHECK(gated.followed_s <= 20 * 9.0);
    }
}

// The first two measurements: a weighted one is kept out, and while the
// filter is young a measurement far better than its first two starts it
// again; afterwards as before.
void test_first_two()
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    int64_t out = 0;
    CHECK(ss_clock_gate_judge(&CFG, &g, 5000, 0, &out) == SS_CLOCK_GATE_PASS);
    // the second: at most twice the first's error (11000 would be weighted later; kept out now)
    CHECK(ss_clock_gate_judge(&CFG, &g, 11000, 1000, &out) == SS_CLOCK_GATE_REJECT);
    CHECK_EQ(g.fed, 1);
    CHECK(ss_clock_gate_judge(&CFG, &g, 9000, 2000, &out) == SS_CLOCK_GATE_PASS);
    CHECK_EQ(out, 9000);
    CHECK_EQ(g.fed, 2);
    // from the third on, the floor as before
    CHECK(ss_clock_gate_judge(&CFG, &g, 9000, 3000, &out) == SS_CLOCK_GATE_WEIGHTED);
    CHECK(ss_clock_gate_judge(&CFG, &g, 20000, 4000, &out) == SS_CLOCK_GATE_REJECT);
    // the reference is not aged: two minutes later the same 11000 is still kept out ...
    ss_clock_gate_new_filter(&g);
    ss_clock_gate_judge(&CFG, &g, 5000, 0, &out);
    CHECK_EQ(ss_clock_gate_second_ref(&CFG, &g, SS_CLOCK_GATE_SECOND_WAIT_US), 10000);
    CHECK(ss_clock_gate_judge(&CFG, &g, 11000, SS_CLOCK_GATE_SECOND_WAIT_US, &out) == SS_CLOCK_GATE_REJECT);
    // ... and after the bounded wait it grows: 1 ms per second
    CHECK_EQ(ss_clock_gate_second_ref(&CFG, &g, SS_CLOCK_GATE_SECOND_WAIT_US + 5 * 1000000), 15000);
    CHECK(ss_clock_gate_judge(&CFG, &g, 11000, SS_CLOCK_GATE_SECOND_WAIT_US + 5 * 1000000, &out) ==
          SS_CLOCK_GATE_PASS);
    // small first errors: the absolute bound
    ss_clock_gate_new_filter(&g);
    ss_clock_gate_judge(&CFG, &g, 500, 0, &out);
    CHECK(ss_clock_gate_judge(&CFG, &g, 2900, 1000, &out) == SS_CLOCK_GATE_PASS);
    // a late first one: a far better second one restarts the filter
    ss_clock_gate_new_filter(&g);
    CHECK(ss_clock_gate_judge(&CFG, &g, 120000, 0, &out) == SS_CLOCK_GATE_PASS);
    CHECK(ss_clock_gate_judge(&CFG, &g, 30000, 1000, &out) == SS_CLOCK_GATE_RESTART);
    CHECK_EQ(g.fed, 1);
    CHECK_EQ(g.init_e, 30000);
    // the restart's second is judged from the new first, and its wait starts again
    CHECK_EQ(g.first_t, 1000);
    CHECK(ss_clock_gate_judge(&CFG, &g, 70000, 1500, &out) == SS_CLOCK_GATE_REJECT);
    CHECK(ss_clock_gate_judge(&CFG, &g, 20000, 2000, &out) == SS_CLOCK_GATE_PASS);
    CHECK_EQ(g.fed, 2);
    // both late: a quiet one while the filter is young starts it again
    CHECK(ss_clock_gate_judge(&CFG, &g, 5000, 3000, &out) == SS_CLOCK_GATE_RESTART);
    CHECK_EQ(g.init_e, 5000);
    // a grown filter is not started again
    for (int i = 0; i < SS_CLOCK_GATE_HIST; i++) {
        ss_clock_gate_judge(&CFG, &g, 5000, 4000 + i, &out);
    }
    CHECK(ss_clock_gate_judge(&CFG, &g, 1000, 9000, &out) == SS_CLOCK_GATE_PASS);
    // switched off, the library's own measurements count as well: switched
    // on while the filter is young, a far better one starts it again
    ss_clock_gate_new_filter(&g);
    ss_clock_gate_apply(false, &CFG, &g, 120000, 0, &out);
    ss_clock_gate_apply(false, &CFG, &g, 120000, 1000, &out);
    CHECK_EQ(g.fed, 2);
    CHECK(ss_clock_gate_apply(true, &CFG, &g, 4000, 2000, &out) == SS_CLOCK_GATE_RESTART);
}

// Switched off: the library's own clock handling, the same playback clock
// as without the gate, nothing weighted or kept out.
void test_off_is_stock()
{
    for (Scenario sc : { QUIET_WITH_LATE, STANDARD_RATE, CLOCK_SET }) {
        const Result stock = run(sc, false, 30, 70);
        const Result off = run(sc, true, 30, 70, false);
        CHECK(off.max_step_ms == stock.max_step_ms);
        CHECK(off.max_err_ms == stock.max_err_ms);
        CHECK(off.follow_bursts == stock.follow_bursts);
        CHECK_EQ(off.rejected, 0);
        CHECK_EQ(off.weighted, 0);
    }
}

// Off, then on: the gate judges from the bursts after the switch (the
// floor remembered before is gone), and the slew starts from the filter's
// offset at the switch, not from what it presented before.
void test_switch()
{
    ss_clock_gate_t g;
    ss_clock_gate_new_filter(&g);
    int64_t out = 0;
    CHECK(ss_clock_gate_apply(true, &CFG, &g, 4000, 0, &out) == SS_CLOCK_GATE_PASS);
    CHECK(ss_clock_gate_apply(true, &CFG, &g, 50000, 1000, &out) == SS_CLOCK_GATE_REJECT);
    // off: as it is, and the history cleared
    CHECK(ss_clock_gate_apply(false, &CFG, &g, 50000, 2000, &out) == SS_CLOCK_GATE_PASS);
    CHECK_EQ(out, 50000);
    CHECK_EQ(g.n, 0);
    // on again: the first burst after the switch passes and sets the floor
    CHECK(ss_clock_gate_apply(true, &CFG, &g, 30000, 3000, &out) == SS_CLOCK_GATE_PASS);
    CHECK(ss_clock_gate_apply(true, &CFG, &g, 120000, 4000, &out) == SS_CLOCK_GATE_REJECT);

    ss_clock_slew_t s = {};
    CHECK_EQ(ss_clock_slew_apply(true, &s, 1000, 0, SLEW, PASS), 1000);
    CHECK_EQ(ss_clock_slew_apply(true, &s, 11000, 1000000, SLEW, PASS), 1400);
    // off: the filter's offset as it is
    CHECK_EQ(ss_clock_slew_apply(false, &s, 11000, 1100000, SLEW, PASS), 11000);
    // on: from the offset at the switch, no step back to the old value
    CHECK_EQ(ss_clock_slew_apply(true, &s, 11000, 1200000, SLEW, PASS), 11000);
    CHECK_EQ(ss_clock_slew_apply(true, &s, 12000, 2200000, SLEW, PASS), 11400);
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    const char *t = argv[1];
    if (strcmp(t, "first_passes") == 0) {
        test_first_passes();
    } else if (strcmp(t, "start_up") == 0) {
        test_start_up();
    } else if (strcmp(t, "first_two") == 0) {
        test_first_two();
    } else if (strcmp(t, "backlog_second") == 0) {
        test_backlog_second();
    } else if (strcmp(t, "clean_second") == 0) {
        test_clean_second();
    } else if (strcmp(t, "slow_path_second") == 0) {
        test_slow_path_second();
    } else if (strcmp(t, "clock_set_second") == 0) {
        test_clock_set_second();
    } else if (strcmp(t, "judge") == 0) {
        test_judge();
    } else if (strcmp(t, "floor_ages") == 0) {
        test_floor_ages();
    } else if (strcmp(t, "history_bound") == 0) {
        test_history_bound();
    } else if (strcmp(t, "slew") == 0) {
        test_slew();
    } else if (strcmp(t, "late_no_step") == 0) {
        test_late_no_step();
    } else if (strcmp(t, "drift_tracked") == 0) {
        test_drift_tracked();
    } else if (strcmp(t, "standard_rate") == 0) {
        test_standard_rate();
    } else if (strcmp(t, "path_change") == 0) {
        test_path_change();
    } else if (strcmp(t, "clock_set") == 0) {
        test_clock_set();
    } else if (strcmp(t, "off_is_stock") == 0) {
        test_off_is_stock();
    } else if (strcmp(t, "switch") == 0) {
        test_switch();
    } else {
        return 2;
    }
    return check_result(t);
}
