/*
 * Late-stream recovery (ss_late.h decides, ss_late.cpp applies;
 * SENDSPIN_PLAYER_LATE_RECOVERY): the hook the sync task calls, the
 * connection start the player task reports, and the console's settings and
 * counters.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ss_late.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Sync task: one audio chunk taken. late: the whole chunk ends before the
 * time the next audio written would play (or now, while the output runs
 * dry); send_ahead_us: the chunk header's send_ahead; offset_us: the
 * conversion applied to its timestamp (client time minus server time). */
void ss_late_hook_chunk(int64_t now_us, bool late, int64_t send_ahead_us, int64_t offset_us);

/* Sync task: the recovery is active (its undecoded skip applies). */
bool ss_late_hook_active(void);

/* Player task, while no sync task exists: a new client (connection). */
void ss_late_connection_start(void);

/* Implemented by the player glue (ss_client.cpp): asks the player
 * task to restart the client; safe from any task. */
void sendspin_player_late_restart(void);

/* Console, until the next reboot. */
void ss_late_set_active(bool on);
bool ss_late_active(void);
bool ss_late_set(const ss_late_cfg_t *c); /* false (nothing changed) when out of range */
void ss_late_get(ss_late_cfg_t *c, ss_late_t *counters);
/* Restarts asked for while active (the detector's own count includes
 * decisions taken while inactive). */
uint32_t ss_late_restarts(void);

#ifdef __cplusplus
}
#endif
