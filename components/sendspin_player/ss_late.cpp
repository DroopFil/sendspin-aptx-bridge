// Late-stream recovery: applies ss_late.h to the chunks the library's sync
// task takes (hook in sync_override/sync_task.cpp, marked "late recovery")
// and asks the player task for a client restart when it decides so.

#include "ss_late_ctl.h"

#include <atomic>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

namespace {

constexpr const char *TAG = "ss_late";

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
ss_late_cfg_t s_cfg = []() {
    ss_late_cfg_t c = SS_LATE_CFG_DEFAULT;
    c.late_ms = CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY_MS;
    return c;
}();
ss_late_t s_state;   // under s_mux
bool s_init;         // under s_mux
#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY_START_ON
std::atomic<bool> s_active{true};
#else
std::atomic<bool> s_active{false};
#endif
std::atomic<uint32_t> s_restarts{0};

void ensure_init()
{
    if (!s_init) {
        ss_late_init(&s_state, &s_cfg);
        s_init = true;
    }
}

} // namespace

extern "C" void ss_late_hook_chunk(int64_t now_us, bool late, int64_t send_ahead_us, int64_t offset_us)
{
    ss_late_action_t a;
    int64_t len_us;
    taskENTER_CRITICAL(&s_mux);
    ensure_init();
    const int64_t start = s_state.start_us;
    a = ss_late_on_chunk(&s_state, &s_cfg, now_us, late, send_ahead_us, offset_us);
    len_us = now_us - start;
    taskEXIT_CRITICAL(&s_mux);
    if (a != SS_LATE_RESTART) {
        return;
    }
    // The detector runs either way (its counters show what it would do);
    // only an active recovery restarts.
    if (!s_active.load()) {
        ESP_LOGW(TAG, "every chunk late for %lld ms with data arriving: a restart would follow (recovery off)",
                 (long long)(len_us / 1000));
        return;
    }
    ESP_LOGW(TAG, "every chunk late for %lld ms with data arriving: restarting the connection",
             (long long)(len_us / 1000));
    s_restarts.fetch_add(1);
    sendspin_player_late_restart();
}

extern "C" uint32_t ss_late_restarts(void)
{
    return s_restarts.load();
}

extern "C" bool ss_late_hook_active(void)
{
    return s_active.load();
}

extern "C" void ss_late_connection_start(void)
{
    taskENTER_CRITICAL(&s_mux);
    ensure_init();
    ss_late_connection(&s_state);
    taskEXIT_CRITICAL(&s_mux);
}

extern "C" void ss_late_set_active(bool on)
{
    s_active.store(on);
}

extern "C" bool ss_late_active(void)
{
    return s_active.load();
}

extern "C" bool ss_late_set(const ss_late_cfg_t *c)
{
    if (!ss_late_cfg_valid(c)) {
        return false;
    }
    taskENTER_CRITICAL(&s_mux);
    ensure_init();
    s_cfg = *c;
    if (s_state.next_holdoff_us < (int64_t)c->holdoff_ms * 1000) {
        s_state.next_holdoff_us = (int64_t)c->holdoff_ms * 1000;
    }
    if (s_state.next_holdoff_us > (int64_t)c->holdoff_max_ms * 1000) {
        s_state.next_holdoff_us = (int64_t)c->holdoff_max_ms * 1000;
    }
    taskEXIT_CRITICAL(&s_mux);
    return true;
}

extern "C" void ss_late_get(ss_late_cfg_t *c, ss_late_t *counters)
{
    taskENTER_CRITICAL(&s_mux);
    ensure_init();
    if (c != nullptr) {
        *c = s_cfg;
    }
    if (counters != nullptr) {
        *counters = s_state;
    }
    taskEXIT_CRITICAL(&s_mux);
}
