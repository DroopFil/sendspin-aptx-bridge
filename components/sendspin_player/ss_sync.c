/*
 * Time-sync counters of the Sendspin player: the log tap and the lock
 * around the tracker (ss_sync_track.c).
 *
 * The library reports unanswered time messages and losses of sync only as
 * warning lines. The tap wraps the log output function, recognises those
 * lines from their format string and tag without formatting them, and
 * passes every line on unchanged. The lines exist only while the library
 * prints them: the log format must be version 1 (the tap reads the time
 * stamp and the tag as the first two arguments), the build's log ceiling
 * must keep warnings, and the run-time level of both tags must admit them
 * (kept at warning or above here). Otherwise the counters stay at zero and
 * say so (sendspin_player_sync_counters_t.counting).
 *
 * Cost: the tap runs in the task that logs, for every log line: a test of
 * the format's first octets, and for warnings and errors a prefix test of
 * the tag and at most two string searches. Nothing runs in interrupt
 * context or with the cache disabled, so nothing is placed in IRAM.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

#include "sendspin_player.h"
#include "ss_logtap_strings.h"
#include "ss_sync.h"
#include "ss_sync_track.h"
#if CONFIG_SENDSPIN_PLAYER_CLOCK_GATE
#include "ss_clock_gate_ctl.h"
#endif

#if defined(CONFIG_LOG_VERSION) && CONFIG_LOG_VERSION == 1 && CONFIG_LOG_MAXIMUM_LEVEL >= 2
#define SS_SYNC_LINES 1
#else
#define SS_SYNC_LINES 0
#endif

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static ss_track_t s_t;
static bool s_started;
static vprintf_like_t s_prev;

#if SS_SYNC_LINES
static int tap(const char *fmt, va_list ap)
{
    if (ss_log_v1_warning(fmt)) {
        va_list cp;
        va_copy(cp, ap);
        (void)va_arg(cp, uint32_t);
        const char *tag = va_arg(cp, const char *);
        ss_log_event_t ev = ss_log_classify(fmt, tag);
        if (ev == SS_LOG_UNANSWERED) {
            unsigned index = va_arg(cp, unsigned);
            unsigned size = va_arg(cp, unsigned);
            int64_t now = esp_timer_get_time();
            portENTER_CRITICAL(&s_lock);
            ss_track_unanswered(&s_t, now, index, size);
            portEXIT_CRITICAL(&s_lock);
        } else if (ev == SS_LOG_LOST_SYNC) {
            portENTER_CRITICAL(&s_lock);
            ss_track_lost_sync(&s_t);
            portEXIT_CRITICAL(&s_lock);
        }
        va_end(cp);
    }
    /* Installed while other tasks log: a line between the installation and
     * the assignment of the previous function goes to the default. */
    vprintf_like_t prev = s_prev;
    return prev != NULL ? prev(fmt, ap) : vprintf(fmt, ap);
}

static void keep_tag_level(const char *tag)
{
    esp_log_level_t l = esp_log_level_get(tag);
    esp_log_level_set(tag, l > ESP_LOG_WARN ? l : ESP_LOG_WARN);
}
#endif

void ss_sync_client_started(uint32_t interval_ms, uint8_t size)
{
    bool first = false;
    portENTER_CRITICAL(&s_lock);
    if (!s_started) {
        s_started = true;
        first = true;
        ss_track_init(&s_t);
    }
    ss_track_set_schedule(&s_t, interval_ms, size);
    portEXIT_CRITICAL(&s_lock);
#if SS_SYNC_LINES
    if (first) {
        keep_tag_level(SS_LOGTAP_TAG_BURST);
        keep_tag_level(SS_LOGTAP_TAG_SYNC);
        s_prev = esp_log_set_vprintf(tap);
    }
#else
    (void)first;
#endif
}

void ss_sync_connection_lost(void)
{
    portENTER_CRITICAL(&s_lock);
    ss_track_reset_timing(&s_t);
    portEXIT_CRITICAL(&s_lock);
}

void ss_sync_hp_request(bool stream_active)
{
    if (stream_active) {
        return; /* the stream's hold, not a burst's */
    }
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    ss_track_burst_start(&s_t, now);
    portEXIT_CRITICAL(&s_lock);
}

void ss_sync_hp_release(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    ss_track_burst_released(&s_t, now);
    portEXIT_CRITICAL(&s_lock);
}

void ss_sync_stream_started(void)
{
    portENTER_CRITICAL(&s_lock);
    ss_track_start_was_stream(&s_t);
    portEXIT_CRITICAL(&s_lock);
}

void ss_sync_burst_done(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    ss_track_burst_done(&s_t, now);
    portEXIT_CRITICAL(&s_lock);
}

void sendspin_player_get_sync_counters(sendspin_player_sync_counters_t *out)
{
    portENTER_CRITICAL(&s_lock);
    out->counting = SS_SYNC_LINES && s_prev != NULL;
    out->bursts = s_t.bursts;
    out->unanswered = s_t.unanswered;
    out->lost_sync = s_t.lost_sync;
    out->last_burst_us = s_t.last_done_us;
    out->clock_fed = s_t.bursts;
    portEXIT_CRITICAL(&s_lock);
#if CONFIG_SENDSPIN_PLAYER_CLOCK_GATE
    out->clock_fed = ss_clock_gate_fed();
#endif
}

uint32_t sendspin_player_burst_wait_ms(uint32_t window_ms)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    int64_t w = s_started ? ss_track_wait_us(&s_t, now, (int64_t)window_ms * 1000) : 0;
    portEXIT_CRITICAL(&s_lock);
    return (uint32_t)((w + 999) / 1000);
}
