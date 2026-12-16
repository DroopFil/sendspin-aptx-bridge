// Time-sync exchange inside the Wi-Fi window (SENDSPIN_PLAYER_TIME_WINDOW);
// the decisions are in ss_time_window.h.
//
// Link-time wrappers of library functions called from other object files
// of the library, all on the protocol task:
//   SendspinTimeBurst::loop()             (connection_manager.cpp) opens a
//                                          burst only at a window's opening;
//   SendspinTimeBurst::ms_until_due()     (connection_manager.cpp) sleeps
//                                          until that opening meanwhile;
//   SendspinConnection::send_time_message() (time_burst.cpp) and
//   compute_time_exchange()               (client_dispatch.cpp) takes the
//                                          measurement of a message sent at
//                                          a window's opening from its uplink
//                                          leg;
//   SendspinTimeBurst::on_time_response() (client_dispatch.cpp) count each
//                                          message's round trip by where in
//                                          the window it was sent.
// The filter's update() is wrapped by ss_clock_gate.cpp, which asks
// ss_tw_filter_accept() first.

#include "sdkconfig.h"

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "protocol_messages.h"
#include "time_burst.h"

#include "ss_time_window.h"
#include "ss_time_window_ctl.h"

extern "C" bool coex_tt_phase(int64_t now_us, bool *open, uint32_t *since_open_us, uint32_t *to_open_us,
                              uint32_t *win_us) __attribute__((weak));

namespace {

const char *const TAG = "ss_tw";

#if CONFIG_SENDSPIN_PLAYER_TIME_WINDOW_START_ON
std::atomic<bool> s_on{true};
#else
std::atomic<bool> s_on{false};
#endif
std::atomic<bool> s_log{false};

// protocol task
int64_t s_defer_since = 0;     // a due burst waits for a window since (0: none)
int64_t s_sent_us = 0;         // the message in flight: sent at
int64_t s_sent_embedded = 0;   // ... its echo
int s_sent_class = 2;
uint32_t s_sent_since = 0;
int64_t s_base_us = SS_TW_BASE_DEFAULT_US; // one-way delay of the path without tick-tock
bool s_base_seen = false;
ss_tw_env_t s_env = {};                 // recent uplink offsets (lower envelope)

EXT_RAM_BSS_ATTR ss_tw_counters_t s_n; // counters: external RAM

ss_tw_phase_t phase_now(int64_t now_us)
{
    ss_tw_phase_t ph{};
    if (coex_tt_phase != nullptr) {
        ph.active = coex_tt_phase(now_us, &ph.open, &ph.since_open_us, &ph.to_open_us, &ph.win_us);
    }
    return ph;
}

// The burst would open now: no burst running, or the one running is due to end.
bool would_open(const sendspin::SendspinTimeBurst *b, int64_t now_ms)
{
    return b->starts_burst(now_ms);
}

}  // namespace

extern "C" {

sendspin::TimeBurstResult __real__ZN8sendspin17SendspinTimeBurst4loopEPNS_18SendspinConnectionExb(
    sendspin::SendspinTimeBurst *self, sendspin::SendspinConnection *conn, int64_t now_ms, bool may_open);

sendspin::TimeBurstResult __wrap__ZN8sendspin17SendspinTimeBurst4loopEPNS_18SendspinConnectionExb(
    sendspin::SendspinTimeBurst *self, sendspin::SendspinConnection *conn, int64_t now_ms, bool may_open)
{
    if (may_open && would_open(self, now_ms)) {
        const int64_t now_us = esp_timer_get_time();
        const ss_tw_phase_t ph = phase_now(now_us);
        if (s_defer_since == 0) {
            s_defer_since = now_us;
        }
        if (ss_tw_may_open(s_on.load(), &ph, now_us, s_defer_since)) {
            if (ph.active) {
                s_n.bursts_in_window += ph.open ? 1u : 0u;
                s_n.bursts++;
            }
            s_defer_since = 0;
        } else {
            may_open = false;
        }
    }
    return __real__ZN8sendspin17SendspinTimeBurst4loopEPNS_18SendspinConnectionExb(self, conn, now_ms, may_open);
}

uint32_t __real__ZNK8sendspin17SendspinTimeBurst12ms_until_dueEx(const sendspin::SendspinTimeBurst *self,
                                                                  int64_t now_ms);

uint32_t __wrap__ZNK8sendspin17SendspinTimeBurst12ms_until_dueEx(const sendspin::SendspinTimeBurst *self,
                                                                  int64_t now_ms)
{
    const uint32_t r = __real__ZNK8sendspin17SendspinTimeBurst12ms_until_dueEx(self, now_ms);
    if (r != 0 || s_defer_since == 0 || self->burst_running() || !would_open(self, now_ms)) {
        return r;
    }
    // A due burst waits for the next opening: sleep until then, not spin.
    const int64_t now_us = esp_timer_get_time();
    const ss_tw_phase_t ph = phase_now(now_us);
    if (ss_tw_may_open(s_on.load(), &ph, now_us, s_defer_since)) {
        return 0;
    }
    return ss_tw_wait_ms(&ph);
}

int64_t __real__ZN8sendspin18SendspinConnection17send_time_messageEv(sendspin::SendspinConnection *self);

int64_t __wrap__ZN8sendspin18SendspinConnection17send_time_messageEv(sendspin::SendspinConnection *self)
{
    const int64_t e = __real__ZN8sendspin18SendspinConnection17send_time_messageEv(self);
    if (e != 0) {
        const int64_t now_us = esp_timer_get_time();
        const ss_tw_phase_t ph = phase_now(now_us);
        s_sent_us = now_us;
        s_sent_embedded = e;
        s_sent_class = ph.active ? ss_tw_class(&ph) : 3;
        s_sent_since = ph.open ? ph.since_open_us : 0;
    }
    return e;
}

void __real__ZN8sendspin21compute_time_exchangeERKNS_17ServerTimeMessageExxPxS3_(
    const sendspin::ServerTimeMessage &m, int64_t client_sent, int64_t client_received, int64_t *offset,
    int64_t *max_error);

void __wrap__ZN8sendspin21compute_time_exchangeERKNS_17ServerTimeMessageExxPxS3_(
    const sendspin::ServerTimeMessage &m, int64_t client_sent, int64_t client_received, int64_t *offset,
    int64_t *max_error)
{
    __real__ZN8sendspin21compute_time_exchangeERKNS_17ServerTimeMessageExxPxS3_(m, client_sent, client_received, offset,
                                                                                max_error);
    if (offset == nullptr || max_error == nullptr || s_sent_embedded == 0 || m.client_transmitted != s_sent_embedded) {
        return;
    }
    if (s_sent_class == 3) {
        ss_tw_env_reset(&s_env); // without tick-tock: a later window starts a new history
    }
    if (s_sent_class == 3 && *max_error > 0) {
        // No tick-tock: the path's own one-way delay, from its quickest round trips.
        const int64_t b = ss_tw_base_clamp(*max_error);
        if (!s_base_seen || b < s_base_us) {
            s_base_us = b;
            s_base_seen = true;
        }
        return;
    }
    int64_t o = 0, e = 0;
    if (ss_tw_uplink(s_on.load(), s_sent_class, client_sent, m.server_received, s_base_us, s_sent_since, *offset,
                     *max_error, &o, &e)) {
        const bool ok = ss_tw_env_take(&s_env, o);
        if (s_log.load()) {
            ESP_LOGI(TAG, "TW uplink offset=%" PRId64 "us (both legs %" PRId64 "us, err %" PRId64 " -> %" PRId64 "us) %s",
                     o, *offset, *max_error, e, ok ? "taken" : "above the envelope");
        }
        if (ok) {
            s_n.uplink++;
            *offset = o;
            *max_error = e;
        } else {
            s_n.uplink_late++;
        }
    } else if (s_on.load() && s_sent_class == 0) {
        s_n.uplink_out++; // outside the full exchange's bound: the library's stands
    }
}

bool __real__ZN8sendspin17SendspinTimeBurst16on_time_responseEPNS_18SendspinConnectionERKNS_12TimeResponseE(
    sendspin::SendspinTimeBurst *self, sendspin::SendspinConnection *conn, const sendspin::TimeResponse &r);

bool __wrap__ZN8sendspin17SendspinTimeBurst16on_time_responseEPNS_18SendspinConnectionERKNS_12TimeResponseE(
    sendspin::SendspinTimeBurst *self, sendspin::SendspinConnection *conn, const sendspin::TimeResponse &r)
{
    if (s_sent_embedded != 0 && r.client_transmitted == s_sent_embedded) {
        const int64_t now_us = esp_timer_get_time();
        const int64_t rtt = now_us - s_sent_us;
        const int c = s_sent_class;
        s_n.replies[c]++;
        s_n.rtt_sum_us[c] += (uint64_t)(rtt > 0 ? rtt : 0);
        if (s_n.rtt_min_us[c] == 0 || rtt < s_n.rtt_min_us[c]) {
            s_n.rtt_min_us[c] = (uint32_t)rtt;
        }
        s_n.err_sum_us[c] += (uint64_t)(r.max_error > 0 ? r.max_error : 0);
        const ss_tw_phase_t ph = phase_now(now_us);
        if (ph.active && ph.win_us != 0 && rtt <= (int64_t)ph.win_us) {
            s_n.short_rtt[c]++;
        }
        if (s_log.load()) {
            ESP_LOGI(TAG, "TW sent=%d@%" PRIu32 "us rtt=%" PRId64 "us err=%" PRId64 "us reply=%s@%" PRIu32 "us", c,
                     s_sent_since, rtt, r.max_error, ph.open ? "in" : "out", ph.open ? ph.since_open_us : 0u);
        }
        s_sent_embedded = 0;
    }
    return __real__ZN8sendspin17SendspinTimeBurst16on_time_responseEPNS_18SendspinConnectionERKNS_12TimeResponseE(
        self, conn, r);
}

bool ss_tw_filter_accept(int64_t max_error_us)
{
    const ss_tw_phase_t ph = phase_now(esp_timer_get_time());
    const bool ok = ss_tw_accept(s_on.load(), &ph, max_error_us);
    if (ph.active) {
        if (ok) {
            s_n.fed++;
        } else {
            s_n.held++;
        }
    }
    if (s_log.load() && ph.active) {
        ESP_LOGI(TAG, "TW burst best err=%" PRId64 "us %s", max_error_us, ok ? "fed" : "held");
    }
    return ok;
}

}  // extern "C"

void ss_tw_set(bool on)
{
    s_on.store(on);
}

bool ss_tw_on(void)
{
    return s_on.load();
}

void ss_tw_set_log(bool on)
{
    s_log.store(on);
}

void ss_tw_text(char *buf, size_t len)
{
    const ss_tw_counters_t n = s_n;
    size_t o = (size_t)snprintf(buf, len,
                                "tw %s bursts=%" PRIu32 " in_win=%" PRIu32 " uplink=%" PRIu32 "/late%" PRIu32 "/out%" PRIu32 " fed=%" PRIu32
                                " held=%" PRIu32 " base=%" PRId32 "us",
                                s_on.load() ? "on" : "off", n.bursts, n.bursts_in_window, n.uplink, n.uplink_late, n.uplink_out, n.fed, n.held,
                                (int32_t)s_base_us);
    static const char *const names[4] = {"early", "late", "out", "none"};
    for (int c = 0; c < 4 && o < len; c++) {
        if (n.replies[c] == 0) {
            continue;
        }
        o += (size_t)snprintf(buf + o, len - o, " %s=%" PRIu32 "/rtt%" PRIu32 "ms/min%" PRIu32 "us/err%" PRIu32
                              "us/short%" PRIu32,
                              names[c], n.replies[c], (uint32_t)(n.rtt_sum_us[c] / n.replies[c] / 1000u),
                              n.rtt_min_us[c], (uint32_t)(n.err_sum_us[c] / n.replies[c]), n.short_rtt[c]);
    }
}
