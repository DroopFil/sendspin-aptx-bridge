/*
 * Counters for the stack's log-only reports.
 *
 * Bluedroid reports transmit congestion, transmit queue overflows and
 * dropped media packets only as log lines. The tap wraps the log output
 * function, recognises those lines from their format string and tag
 * (without formatting them) and counts them.
 *
 * Quiet mode suppresses the lines that repeat once per packet while the
 * link is at its limit: the congestion line (BTU task) and the queue
 * overflow warning (printed in the stream task, inside the send call).
 * Writing them to the console delays the task that prints them; for the
 * BTU task that prolongs the congestion being reported, for the stream task
 * it makes the next packets late. Both are fully represented by counters.
 *
 * The lines exist only while the stack prints them: the trace level of
 * their layer must admit them (L2CAP at error, APPL and AVDT at warning),
 * the stack log must not be compiled out, the log output must be in the
 * version 1 format the tap parses, and the log level of their tag must
 * admit warnings. The first three are build settings
 * (bt_source_log_signals()); the last is kept at run time
 * (bt_logtap_keep_tag_levels()). The pieces of text the tap looks for are
 * in bt_logtap_strings.h, which tools/ci/check-logtap-strings.sh checks
 * against the ESP-IDF tree.
 */

#include <stdarg.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#include "bt_logtap_strings.h"
#include "bt_source_priv.h"

/*
 * Build settings under which the stack prints the counted lines. Each
 * condition has its own message, so a build that removes the lines says
 * which option did it.
 */
#if defined(CONFIG_BT_STACK_NO_LOG) && CONFIG_BT_STACK_NO_LOG
#define LOGTAP_NO_STACK_LOG 1
#else
#define LOGTAP_NO_STACK_LOG 0
#endif
#if !defined(CONFIG_LOG_VERSION) || CONFIG_LOG_VERSION != 1
#define LOGTAP_LOG_V1 0
#else
#define LOGTAP_LOG_V1 1
#endif
#if defined(CONFIG_BT_LOG_L2CAP_TRACE_LEVEL) && CONFIG_BT_LOG_L2CAP_TRACE_LEVEL >= 1
#define LOGTAP_L2CAP 1
#else
#define LOGTAP_L2CAP 0
#endif
#if defined(CONFIG_BT_LOG_APPL_TRACE_LEVEL) && CONFIG_BT_LOG_APPL_TRACE_LEVEL >= 2
#define LOGTAP_APPL 1
#else
#define LOGTAP_APPL 0
#endif
#if defined(CONFIG_BT_LOG_AVDT_TRACE_LEVEL) && CONFIG_BT_LOG_AVDT_TRACE_LEVEL >= 2
#define LOGTAP_AVDT 1
#else
#define LOGTAP_AVDT 0
#endif
/* Without per-tag levels the tag level is the default level. */
#if defined(CONFIG_LOG_TAG_LEVEL_IMPL_NONE) && CONFIG_LOG_TAG_LEVEL_IMPL_NONE && CONFIG_LOG_DEFAULT_LEVEL < 2
#define LOGTAP_TAG_LEVEL 0
#else
#define LOGTAP_TAG_LEVEL 1
#endif

#define LOGTAP_SIGNALS (!LOGTAP_NO_STACK_LOG && LOGTAP_LOG_V1 && LOGTAP_L2CAP && LOGTAP_APPL && LOGTAP_AVDT && \
                        LOGTAP_TAG_LEVEL)

/*
 * The LDAC rate control steps down early on these lines. A configuration
 * that removes them (a size configuration lowering trace levels, for
 * example) must say so with CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS.
 */
#if defined(CONFIG_CODEC_LDAC) && !defined(CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS)
#if LOGTAP_NO_STACK_LOG
#error "CONFIG_BT_STACK_NO_LOG removes the stack log lines the LDAC rate control reads; set CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y if that is intended"
#endif
#if !LOGTAP_LOG_V1
#error "CONFIG_LOG_VERSION is not 1: the log tap cannot read the stack log lines the LDAC rate control uses; set CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y if that is intended"
#endif
#if !LOGTAP_L2CAP
#error "CONFIG_BT_LOG_L2CAP_TRACE_LEVEL below ERROR removes the congestion lines the LDAC rate control reads; set CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y if that is intended"
#endif
#if !LOGTAP_APPL
#error "CONFIG_BT_LOG_APPL_TRACE_LEVEL below WARNING removes the queue overflow and drop lines the LDAC rate control reads; set CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y if that is intended"
#endif
#if !LOGTAP_AVDT
#error "CONFIG_BT_LOG_AVDT_TRACE_LEVEL below WARNING removes the drop lines the LDAC rate control reads; set CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y if that is intended"
#endif
#if !LOGTAP_TAG_LEVEL
#error "CONFIG_LOG_TAG_LEVEL_IMPL_NONE with CONFIG_LOG_DEFAULT_LEVEL below WARNING removes the stack log lines the LDAC rate control reads; set CONFIG_BT_SOURCE_RATE_WITHOUT_LOG_SIGNALS=y if that is intended"
#endif
#endif

/* Tags of the stack's layers whose lines are counted (bt_common.h, bt_trace.h). */
static const char *const s_tags[] = { "BT_L2CAP", "BT_APPL", "BT_AVDT" };

/* Congestion lines closer together than this belong to one episode. */
#define EPISODE_GAP_US 100000

static vprintf_like_t s_prev;
static volatile bool s_quiet;
static bool s_started;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct {
    uint32_t cong;
    uint32_t episodes;
    uint32_t txq_overflow;
    uint32_t media_drop;
    uint32_t other;
    int64_t last_cong_us;
    uint32_t cur_events;      /* events of the open episode */
    uint32_t win_episode_max; /* largest episode closed or open in the window */
} s_c;

static void on_cong(int64_t now)
{
    portENTER_CRITICAL(&s_lock);
    s_c.cong++;
    if (s_c.cur_events == 0 || now - s_c.last_cong_us > EPISODE_GAP_US) {
        s_c.episodes++;
        s_c.cur_events = 0;
    }
    s_c.cur_events++;
    if (s_c.cur_events > s_c.win_episode_max) {
        s_c.win_episode_max = s_c.cur_events;
    }
    s_c.last_cong_us = now;
    portEXIT_CRITICAL(&s_lock);
}

/*
 * Log v1 hands the full format "L (%lu) %s: message\n" (optionally wrapped
 * in colour codes) with the timestamp and the tag as the first two
 * arguments, so a line is recognised without formatting it.
 */
static int tap(const char *fmt, va_list ap)
{
    const char *f = fmt;
    if (f[0] == '\033') {
        const char *m = strchr(f, 'm');
        f = m ? m + 1 : f;
    }
    if ((f[0] == 'E' || f[0] == 'W') && strncmp(f + 1, " (%", 3) == 0) {
        va_list cp;
        va_copy(cp, ap);
        (void)va_arg(cp, uint32_t);
        const char *tag = va_arg(cp, const char *);
        va_end(cp);
        if (tag != NULL && strncmp(tag, "BT_", 3) == 0) {
            if (strstr(f, BT_LOGTAP_STR_CONG) != NULL) {
                on_cong(esp_timer_get_time());
                if (s_quiet) {
                    return 0;
                }
            } else if (strstr(f, BT_LOGTAP_STR_TXQ) != NULL) {
                portENTER_CRITICAL(&s_lock);
                s_c.txq_overflow++;
                portEXIT_CRITICAL(&s_lock);
                if (s_quiet) {
                    return 0;
                }
            } else {
                portENTER_CRITICAL(&s_lock);
                if (strstr(f, BT_LOGTAP_STR_DROP_CO) != NULL || strstr(f, BT_LOGTAP_STR_DROP_AVDT) != NULL) {
                    s_c.media_drop++;
                } else {
                    s_c.other++;
                }
                portEXIT_CRITICAL(&s_lock);
            }
        }
    }
    return s_prev(fmt, ap);
}

void bt_source_log_tap_start(bool quiet)
{
    s_quiet = quiet;
    if (!s_started) {
        s_started = true;
        s_prev = esp_log_set_vprintf(tap);
    }
}

void bt_source_log_set_quiet(bool quiet)
{
    s_quiet = quiet;
}

bool bt_source_log_quiet(void)
{
    return s_quiet;
}

bool bt_source_log_signals(void)
{
    return LOGTAP_SIGNALS;
}

/*
 * A per-tag level for each counted tag, at least warning: the tag entry
 * outlives a later esp_log_level_set("*", ...), which only moves the
 * default level, so the lines keep coming whatever the rest of the log
 * does. A tag already more verbose keeps its level.
 */
void bt_logtap_keep_tag_levels(void)
{
    for (size_t i = 0; i < sizeof(s_tags) / sizeof(s_tags[0]); i++) {
        esp_log_level_t l = esp_log_level_get(s_tags[i]);
        esp_log_level_set(s_tags[i], l > ESP_LOG_WARN ? l : ESP_LOG_WARN);
    }
}

void bt_logtap_get(bt_source_stats_t *st, bool reset_window)
{
    portENTER_CRITICAL(&s_lock);
    st->cong = s_c.cong;
    st->cong_episodes = s_c.episodes;
    st->cong_episode_max = s_c.win_episode_max;
    st->txq_overflow = s_c.txq_overflow;
    st->media_drop = s_c.media_drop;
    st->bt_log_errors = s_c.other;
    if (reset_window) {
        s_c.win_episode_max = 0;
    }
    portEXIT_CRITICAL(&s_lock);
}
