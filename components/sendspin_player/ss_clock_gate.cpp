// Gate between the Sendspin library's clock measurements and its clock
// filter, and slew of the offset playback sees (SENDSPIN_PLAYER_CLOCK_GATE);
// the decisions are in ss_clock_gate.h.
//
// Link-time wrappers of two library functions, both called from other
// object files of the library:
//   SendspinTimeFilter::update()      (time_burst.cpp, a burst's best
//                                      measurement) passes, weighs or drops
//                                      the measurement;
//   SendspinClient::get_client_time() (sync_task.cpp, playback timing)
//                                      returns the slewed conversion.
// With SENDSPIN_PLAYER_TIME_WINDOW a measurement whose round trip is longer
// than the Wi-Fi window of the own table is kept out first (ss_time_window.h).
// The protocol task calls the first, the sync task the second; each keeps
// its own state. The library's hard-resync threshold (5 ms) is inside
// sync_task.cpp and not reachable from here.

#include "sdkconfig.h"

#include <atomic>
#include <cstdint>

#include "esp_timer.h"
#include "time_filter.h"

#include "ss_clock_gate.h"
#include "ss_clock_gate_ctl.h"
#if CONFIG_SENDSPIN_PLAYER_TIME_WINDOW
#include "ss_time_window_ctl.h"
#endif

namespace {

ss_clock_gate_cfg_t s_gate_cfg = {
    CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_HIST,
    CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_RATIO_PCT,
    CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_ABS_US,
    CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_RELAX_US_PER_S,
};
std::atomic<int32_t> s_slew_rate{CONFIG_SENDSPIN_PLAYER_CLOCK_SLEW_US_PER_S};
std::atomic<int32_t> s_slew_pass{CONFIG_SENDSPIN_PLAYER_CLOCK_SLEW_PASS_US};
#if CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_START_ON
std::atomic<bool> s_active{true};
#else
std::atomic<bool> s_active{false};
#endif

ss_clock_gate_t s_gate;     // protocol task
ss_clock_slew_t s_slew;     // sync task

std::atomic<uint32_t> s_passed{0}, s_weighted{0}, s_rejected{0}, s_taken_at_once{0}, s_restarted{0};
// Measurements the filter took, gate on or off (ss_clock_gate_fed()).
std::atomic<uint32_t> s_fed{0};
std::atomic<int64_t> s_slew_max_us{0};

}  // namespace

extern "C" {

void __real__ZN8sendspin18SendspinTimeFilter6updateExxx(sendspin::SendspinTimeFilter *self, int64_t m, int64_t e,
                                                       int64_t t);

void __wrap__ZN8sendspin18SendspinTimeFilter6updateExxx(sendspin::SendspinTimeFilter *self, int64_t m, int64_t e,
                                                       int64_t t)
{
    if (!self->transform().synced) {
        // A new filter (a new connection): nothing remembered applies.
        ss_clock_gate_new_filter(&s_gate);
    }
#if CONFIG_SENDSPIN_PLAYER_TIME_WINDOW
    else if (!ss_tw_filter_accept(e)) {
        // Measured across a Wi-Fi window's gap (ss_time_window.h): the
        // filter keeps its offset and drift until one from inside a window.
        return;
    }
#endif
    const ss_clock_gate_cfg_t cfg = s_gate_cfg;
    const bool active = s_active.load();
    int64_t e_out = e;
    const ss_clock_gate_verdict_t v = ss_clock_gate_apply(active, &cfg, &s_gate, e, t, &e_out);
    if (!active) {
        s_fed.fetch_add(1);
        __real__ZN8sendspin18SendspinTimeFilter6updateExxx(self, m, e, t);
        return;
    }
    switch (v) {
    case SS_CLOCK_GATE_REJECT:
        s_rejected.fetch_add(1);
        return;
    case SS_CLOCK_GATE_WEIGHTED:
        s_weighted.fetch_add(1);
        break;
    case SS_CLOCK_GATE_PASS:
        s_passed.fetch_add(1);
        break;
    case SS_CLOCK_GATE_RESTART:
        // The filter is young and its first measurements were late ones: start it from this one.
        s_passed.fetch_add(1);
        s_restarted.fetch_add(1);
        self->reset();
        break;
    }
    s_fed.fetch_add(1);
    __real__ZN8sendspin18SendspinTimeFilter6updateExxx(self, m, e_out, t);
}

int64_t __real__ZNK8sendspin14SendspinClient15get_client_timeEx(const void *self, int64_t server_time);

int64_t __wrap__ZNK8sendspin14SendspinClient15get_client_timeEx(const void *self, int64_t server_time)
{
    const int64_t c = __real__ZNK8sendspin14SendspinClient15get_client_timeEx(self, server_time);
    if (c == 0) {
        return c;  // no connection
    }
    const int64_t d = c - server_time;
    const bool active = s_active.load();
    const int64_t before = s_slew.presented;
    const bool had = s_slew.have;
    const int64_t pass = s_slew_pass.load();
    const int64_t p = ss_clock_slew_apply(active, &s_slew, d, esp_timer_get_time(), s_slew_rate.load(), pass);
    if (!active) {
        return c;
    }
    if (had && (d - before > pass || before - d > pass)) {
        s_taken_at_once.fetch_add(1);
    }
    const int64_t off = p > d ? p - d : d - p;
    if (off > s_slew_max_us.load()) {
        s_slew_max_us.store(off);
    }
    return server_time + p;
}

}  // extern "C"

void ss_clock_gate_set_active(bool on)
{
    s_active.store(on);
}

bool ss_clock_gate_active(void)
{
    return s_active.load();
}

bool ss_clock_gate_set(const ss_clock_gate_settings_t *s)
{
    if (s->gate.hist < 1 || s->gate.hist > SS_CLOCK_GATE_HIST || s->gate.ratio_pct < 100 || s->gate.abs_us < 0 ||
        s->gate.relax_us_per_s < 0 || s->slew_us_per_s < 0 || s->slew_pass_us < 0) {
        return false;
    }
    s_gate_cfg = s->gate;
    s_slew_rate.store(s->slew_us_per_s);
    s_slew_pass.store(s->slew_pass_us);
    return true;
}

void ss_clock_gate_get(ss_clock_gate_settings_t *s, ss_clock_gate_counters_t *n)
{
    s->gate = s_gate_cfg;
    s->slew_us_per_s = s_slew_rate.load();
    s->slew_pass_us = s_slew_pass.load();
    n->passed = s_passed.load();
    n->weighted = s_weighted.load();
    n->rejected = s_rejected.load();
    n->taken_at_once = s_taken_at_once.load();
    n->restarted = s_restarted.load();
    n->slew_max_us = s_slew_max_us.load();
}

uint32_t ss_clock_gate_fed(void)
{
    return s_fed.load();
}
