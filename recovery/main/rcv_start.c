/* rcv_start.c - see rcv_start.h. */

#include "rcv_start.h"

rcv_reason_t rcv_start_reason(bool app_valid, rcv_app_state_t st)
{
    if (!app_valid) {
        return RCV_REASON_NO_APP;
    }
    if (st == RCV_APP_STATE_ABORTED || st == RCV_APP_STATE_INVALID) {
        return RCV_REASON_APP_ABORTED;
    }
    return RCV_REASON_REQUESTED;
}

bool rcv_retry_due(rcv_reason_t reason, bool app_valid, uint32_t idle_ms, uint32_t tries)
{
    if (!app_valid) {
        return false;
    }
    if (reason == RCV_REASON_REQUESTED) {
        return idle_ms >= RCV_REQUESTED_IDLE_MS;
    }
    return reason == RCV_REASON_APP_ABORTED && idle_ms >= RCV_RETRY_IDLE_MS && tries < RCV_RETRY_MAX;
}

bool rcv_retry_counts(rcv_reason_t reason)
{
    return reason == RCV_REASON_APP_ABORTED;
}
