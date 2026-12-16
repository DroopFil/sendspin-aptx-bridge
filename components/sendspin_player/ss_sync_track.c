/*
 * Time-sync health of the Sendspin connection; see ss_sync_track.h.
 */

#include <string.h>

#include "ss_logtap_strings.h"
#include "ss_sync_track.h"

bool ss_log_v1_warning(const char *fmt)
{
    if (fmt == NULL) {
        return false;
    }
    const char *f = fmt;
    if (f[0] == '\033') {
        const char *m = strchr(f, 'm');
        if (m == NULL) {
            return false;
        }
        f = m + 1;
    }
    return (f[0] == 'W' || f[0] == 'E') && strncmp(f + 1, " (%", 3) == 0;
}

ss_log_event_t ss_log_classify(const char *fmt, const char *tag)
{
    if (tag == NULL || strncmp(tag, "sendspin.", 9) != 0 || !ss_log_v1_warning(fmt)) {
        return SS_LOG_NONE;
    }
    if (strcmp(tag, SS_LOGTAP_TAG_BURST) == 0 && strstr(fmt, SS_LOGTAP_STR_UNANSWERED) != NULL) {
        return SS_LOG_UNANSWERED;
    }
    if (strcmp(tag, SS_LOGTAP_TAG_SYNC) == 0 && strstr(fmt, SS_LOGTAP_STR_LOST_SYNC) != NULL) {
        return SS_LOG_LOST_SYNC;
    }
    return SS_LOG_NONE;
}

void ss_track_init(ss_track_t *t)
{
    memset(t, 0, sizeof(*t));
}

void ss_track_set_schedule(ss_track_t *t, uint32_t interval_ms, uint8_t size)
{
    t->size = size != 0 ? size : 1;
    t->interval_us = (int64_t)interval_ms * 1000;
    t->msg_wait_us = t->interval_us / (t->size + 1);
    t->burst_max_us = t->msg_wait_us * t->size;
    ss_track_reset_timing(t);
}

void ss_track_reset_timing(ss_track_t *t)
{
    t->open = false;
    t->start_exact = false;
    t->open_unanswered = 0;
    t->due_known = false;
    t->last_end_us = 0;
}

/* A burst ended now: the next one is due one interval after its start. */
static void end_burst(ss_track_t *t, int64_t now_us)
{
    int64_t start;
    if (t->open) {
        start = t->start_us;
    } else if (t->last_end_us != 0 && now_us - t->last_end_us < SS_TRACK_SAME_BURST_US) {
        return; /* the second report of the burst that just ended */
    } else {
        start = now_us;
    }
    t->due_us = start + t->interval_us;
    t->due_known = true;
    t->open = false;
    t->start_exact = false;
    t->open_unanswered = 0;
    t->last_end_us = now_us;
}

void ss_track_burst_start(ss_track_t *t, int64_t now_us)
{
    t->open = true;
    t->start_exact = true;
    t->start_us = now_us;
    t->open_until_us = now_us + t->burst_max_us;
    t->open_unanswered = 0;
}

void ss_track_start_was_stream(ss_track_t *t)
{
    if (t->open && t->start_exact && t->open_unanswered == 0) {
        t->open = false;
        t->start_exact = false;
    }
}

void ss_track_burst_released(ss_track_t *t, int64_t now_us)
{
    end_burst(t, now_us);
}

void ss_track_burst_done(ss_track_t *t, int64_t now_us)
{
    t->bursts++;
    t->last_done_us = now_us;
    end_burst(t, now_us);
}

void ss_track_unanswered(ss_track_t *t, int64_t now_us, unsigned index, unsigned size)
{
    t->unanswered++;
    if (!t->open) {
        t->open = true;
        t->start_exact = false;
        t->start_us = now_us - t->msg_wait_us;
        t->open_unanswered = 0;
    }
    if (t->open_unanswered < UINT8_MAX) {
        t->open_unanswered++;
    }
    if (size != 0 && index >= size) {
        end_burst(t, now_us); /* the last message: the burst is over */
    } else if (!t->start_exact) {
        /* The next message waits at most as long; a seen start keeps its full bound. */
        t->open_until_us = now_us + t->msg_wait_us + SS_TRACK_OPEN_GRACE_US;
    }
}

void ss_track_lost_sync(ss_track_t *t)
{
    t->lost_sync++;
}

int64_t ss_track_wait_us(const ss_track_t *t, int64_t now_us, int64_t window_us)
{
    if (t->open && now_us < t->open_until_us) {
        return t->open_until_us - now_us;
    }
    int64_t due;
    if (t->open) {
        due = t->start_us + t->interval_us; /* ended unseen */
    } else if (t->due_known) {
        due = t->due_us;
    } else {
        return 0;
    }
    if (now_us >= due + SS_TRACK_OPEN_GRACE_US && t->interval_us > 0) {
        /* Bursts that left no trace ran on schedule. */
        due += ((now_us - due - SS_TRACK_OPEN_GRACE_US) / t->interval_us + 1) * t->interval_us;
    }
    if (due - now_us <= window_us) {
        return due + SS_TRACK_OPEN_GRACE_US - now_us;
    }
    return 0;
}
