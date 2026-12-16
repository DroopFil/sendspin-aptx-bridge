/*
 * Audio lead held on the device (SENDSPIN_PLAYER_LEAD, ss_lead.cpp): the
 * sync task's hook. It passes the server-to-local conversion it applied to
 * the chunk it is about to decode (local play time minus server play time,
 * output delay included); the newest chunk received is converted with it.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ss_lead_hook_offset(int64_t offset_us);

/* The amount added to the start lead the player announces; true when it
 * changed (the caller then publishes the client state). */
bool ss_lead_set_extra(uint16_t ms);
uint16_t ss_lead_extra(void);

#ifdef __cplusplus
}
#endif
