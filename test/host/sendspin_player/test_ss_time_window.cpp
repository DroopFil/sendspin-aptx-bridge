/*
 * Host tests of the time-sync exchange inside the Wi-Fi window
 * (components/sendspin_player/ss_time_window.h, header only), alone and in
 * front of the Sendspin library's own clock filter (its time_filter.cpp,
 * built here as it is). The library wrappers are target-only.
 */

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
#include "check.h"
}
#include "ss_time_window.h"
#include "time_filter.h"

namespace {

ss_tw_phase_t ph(bool active, bool open, uint32_t since, uint32_t to_open, uint32_t win)
{
    ss_tw_phase_t p{};
    p.active = active;
    p.open = open;
    p.since_open_us = since;
    p.to_open_us = to_open;
    p.win_us = win;
    return p;
}

// Off, or without tick-tock: a due burst opens at once and every
// measurement goes into the filter, as in the library alone.
void test_off_is_stock()
{
    const ss_tw_phase_t closed = ph(true, false, 0, 200000, 36864);
    const ss_tw_phase_t none = ph(false, false, 0, 0, 0);
    CHECK(ss_tw_may_open(false, &closed, 1000, 1000));
    CHECK(ss_tw_may_open(true, &none, 1000, 1000));
    CHECK(ss_tw_accept(false, &closed, 150000));
    CHECK(ss_tw_accept(true, &none, 150000));
}

// A due burst waits for the opening of a window: not outside it, not late
// in it; the wait is the time to the next opening.
void test_opens_at_window()
{
    const int64_t due = 5000000;
    ss_tw_phase_t p = ph(true, false, 0, 120000, 36864);
    CHECK(!ss_tw_may_open(true, &p, due + 10000, due));
    CHECK_EQ(ss_tw_wait_ms(&p), 120u);
    p = ph(true, true, 20000, 287200, 36864);
    CHECK(!ss_tw_may_open(true, &p, due + 10000, due));
    p = ph(true, true, SS_TW_OPEN_SLACK_US, 270000, 36864);
    CHECK(ss_tw_may_open(true, &p, due + 10000, due));
    p = ph(true, true, 0, 307200, 36864);
    CHECK(ss_tw_may_open(true, &p, due, due));
    p = ph(true, false, 0, 400, 36864);
    CHECK_EQ(ss_tw_wait_ms(&p), 1u);
}

// Windows that stopped coming do not hold the clock's bursts for long.
void test_defer_bounded()
{
    const ss_tw_phase_t p = ph(true, false, 0, 100000, 36864);
    CHECK(!ss_tw_may_open(true, &p, SS_TW_MAX_DEFER_US, 0));
    CHECK(ss_tw_may_open(true, &p, SS_TW_MAX_DEFER_US + 1, 0));
}

// The bound is the window's length on the round trip (twice max_error).
void test_accept_bound()
{
    const ss_tw_phase_t p = ph(true, true, 1000, 300000, 36000);
    CHECK(ss_tw_accept(true, &p, 18000));
    CHECK(!ss_tw_accept(true, &p, 18001));
    CHECK(ss_tw_accept(true, &p, 2500));
}

// Where a message was sent.
void test_class()
{
    ss_tw_phase_t p = ph(true, true, 1000, 0, 36000);
    CHECK_EQ(ss_tw_class(&p), 0);
    p.since_open_us = 20000;
    CHECK_EQ(ss_tw_class(&p), 1);
    p.open = false;
    CHECK_EQ(ss_tw_class(&p), 2);
}

/*
 * The library's filter over ten minutes of bursts every 9 s, the client
 * crystal 20 ppm off the server's. The first two minutes are measured
 * inside windows (half round trip 2 ms, symmetric). Then most bursts
 * measure across a window's gap: the reply waited on the downlink, so the
 * offset is off by most of the round trip, on one side; one burst in five
 * still falls inside a window. Returns the largest error of the client
 * time the filter gives over the last eight minutes (us).
 */
double drift_run(bool tw)
{
    sendspin::SendspinTimeFilter f;
    const ss_tw_phase_t p = ph(true, true, 0, 300000, 36864);
    const double ppm = 20e-6;
    const double o0 = 5e8;
    uint32_t rng = 7;
    double worst = 0;
    for (int b = 0; b < 67; b++) {
        const int64_t t = 1000000 + (int64_t)b * 9000000;
        const double truth = o0 + ppm * (double)t;
        int64_t e = 2000;
        double bias = 0;
        if (b >= 13 && b % 5 != 0) {
            rng = rng * 1103515245u + 12345u;
            e = 30000 + (int64_t)((rng >> 8) % 120000); // waited 30..150 ms on one leg
            bias = -0.8 * (double)e;                    // the reply's leg: offset off by most of it
        }
        if (!f.transform().synced || ss_tw_accept(tw, &p, e)) {
            f.update((int64_t)std::llround(truth + bias), e, t);
        }
        if (b >= 13) {
            const int64_t tq = t + 4500000;
            const double server = (double)tq + o0 + ppm * (double)tq;
            const double err = std::fabs((double)f.compute_client_time((int64_t)server) - (double)tq);
            if (err > worst) {
                worst = err;
            }
        }
    }
    return worst;
}

// Held across the gaps, the filter's client time keeps the offset and
// drift learnt inside the windows (well within the hard-resync threshold,
// 5 ms) and is no worse than with the one-sided measurements fed in.
void test_filter_holds()
{
    const double with = drift_run(true);
    const double without = drift_run(false);
    std::printf("worst client-time error: held %.0f us, fed %.0f us\n", with, without);
    CHECK(with < 1000.0);
    CHECK(without > with);
}

// A message sent early in a window: its offset from the uplink leg (the
// server's receive time against the send time, less the one-way delay),
// its error that leg's bound; any other message keeps the library's.
void test_uplink()
{
    int64_t o = 0, e = 0;
    const int64_t offset = 700000000;
    const int64_t t1 = 5000000;
    const int64_t t2 = t1 + 1800 + offset; // reached the server 1.8 ms later
    // the full exchange: the reply waited 300 ms on its leg
    const int64_t full_o = offset - 150000, full_e = 151000;
    CHECK(ss_tw_uplink(true, 0, t1, t2, 2000, 1500, full_o, full_e, &o, &e));
    CHECK(o - offset >= -300 && o - offset <= 300);
    CHECK_EQ(e, 2000 + 1500 + SS_TW_UP_MARGIN_US);
    CHECK(!ss_tw_uplink(true, 1, t1, t2, 2000, 20000, full_o, full_e, &o, &e));
    CHECK(!ss_tw_uplink(true, 2, t1, t2, 2000, 0, full_o, full_e, &o, &e));
    CHECK(!ss_tw_uplink(false, 0, t1, t2, 2000, 0, full_o, full_e, &o, &e));
    // outside the full exchange's bound (a server clock that moved): not taken
    CHECK(!ss_tw_uplink(true, 0, t1, t2 + 400000, 2000, 0, full_o, full_e, &o, &e));
    CHECK_EQ(ss_tw_base_clamp(100), SS_TW_BASE_MIN_US);
    CHECK_EQ(ss_tw_base_clamp(1900), 1900);
    CHECK_EQ(ss_tw_base_clamp(90000), SS_TW_BASE_MAX_US);
    // Its error passes the window's bound, a round trip across the gap does not.
    const ss_tw_phase_t p = ph(true, true, 0, 300000, 36864);
    CHECK(ss_tw_accept(true, &p, e));
    CHECK(!ss_tw_accept(true, &p, 100000));
}

/*
 * The library's filter fed one uplink-leg measurement per burst (every
 * 9 s) for ten minutes, the true one-way delay 0.5..3.5 ms against an
 * assumed 2 ms, the crystals 20 ppm apart: the client time it gives stays
 * within 2 ms, far inside the hard-resync threshold (5 ms).
 */
void test_uplink_filter()
{
    sendspin::SendspinTimeFilter f;
    const double ppm = 20e-6;
    const double o0 = 5e8;
    uint32_t rng = 11;
    double worst = 0;
    for (int b = 0; b < 67; b++) {
        const int64_t t1 = 1000000 + (int64_t)b * 9000000;
        rng = rng * 1103515245u + 12345u;
        const int64_t up = 500 + (int64_t)((rng >> 8) % 3000);
        const int64_t t2 = t1 + up + (int64_t)std::llround(o0 + ppm * (double)(t1 + up));
        int64_t o = 0, e = 0;
        const double truth = o0 + ppm * (double)(t1 + up);
        CHECK(ss_tw_uplink(true, 0, t1, t2, 2000, 1000, (int64_t)truth - 140000, 150000, &o, &e));
        f.update(o, e, t1 + 300000); // the reply came a period later
        if (b >= 10) {
            const int64_t tq = t1 + 4500000;
            const double server = (double)tq + o0 + ppm * (double)tq;
            const double err = std::fabs((double)f.compute_client_time((int64_t)std::llround(server)) - (double)tq);
            if (err > worst) {
                worst = err;
            }
        }
    }
    std::printf("worst client-time error, uplink leg: %.0f us\n", worst);
    CHECK(worst < 2000.0);
}

// A request that still waited a window is above the envelope and stays
// out; one near the lowest goes in; the first has nothing to compare with.
void test_envelope()
{
    ss_tw_env_t v;
    ss_tw_env_reset(&v);
    const int64_t o = 100416938000LL;
    CHECK(!ss_tw_env_take(&v, o + 270000));     // first: not taken
    CHECK(ss_tw_env_take(&v, o));               // far below: taken
    CHECK(!ss_tw_env_take(&v, o + 265000));     // waited a window
    CHECK(ss_tw_env_take(&v, o + 1500));        // within the margin
    CHECK(!ss_tw_env_take(&v, o + SS_TW_ENV_US + 1));
    // The history slides: after SS_TW_ENV_N values a clock that moved is followed.
    for (int i = 0; i < SS_TW_ENV_N; i++) {
        (void)ss_tw_env_take(&v, o + 10000);
    }
    CHECK(ss_tw_env_take(&v, o + 10500));
}

}  // namespace

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    const char *t = argv[1];
    if (strcmp(t, "off_is_stock") == 0) {
        test_off_is_stock();
    } else if (strcmp(t, "opens_at_window") == 0) {
        test_opens_at_window();
    } else if (strcmp(t, "defer_bounded") == 0) {
        test_defer_bounded();
    } else if (strcmp(t, "accept_bound") == 0) {
        test_accept_bound();
    } else if (strcmp(t, "class") == 0) {
        test_class();
    } else if (strcmp(t, "envelope") == 0) {
        test_envelope();
    } else if (strcmp(t, "uplink") == 0) {
        test_uplink();
    } else if (strcmp(t, "uplink_filter") == 0) {
        test_uplink_filter();
    } else if (strcmp(t, "filter_holds") == 0) {
        test_filter_holds();
    } else {
        return 2;
    }
    return check_result(t);
}
