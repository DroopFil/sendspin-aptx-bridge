/*
 * When a refused stream suspend may be asked for again (header only, host
 * tested).
 *
 * A speaker refuses a suspend while the stream's start is still in
 * progress, and answers at once. Asking again at once only repeats the
 * refusal until the start completes: a burst of requests and log lines
 * that crowds out the rest of the log and keeps the stack busy just when
 * the stream starts. The retry waits instead, longer after each refusal of
 * the same suspend, up to a ceiling; a new start request or the stream's
 * suspension clears the wait.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BT_SUSPEND_RETRY_FIRST_MS 100u
#define BT_SUSPEND_RETRY_MAX_MS   1000u

/* Wait after the n-th refusal (n >= 1) of the same suspend, in microseconds. */
static inline int64_t bt_suspend_retry_wait_us(unsigned refusals)
{
    uint32_t ms = BT_SUSPEND_RETRY_FIRST_MS;
    for (unsigned i = 1; i < refusals && ms < BT_SUSPEND_RETRY_MAX_MS; i++) {
        ms *= 2;
    }
    if (ms > BT_SUSPEND_RETRY_MAX_MS) {
        ms = BT_SUSPEND_RETRY_MAX_MS;
    }
    return (int64_t)ms * 1000;
}

/* A suspend may be asked for now: no refusal waiting, or its wait is over. */
static inline bool bt_suspend_due(int64_t now_us, int64_t retry_at_us)
{
    return retry_at_us == 0 || now_us >= retry_at_us;
}
