/*
 * Time-sync counters of the Sendspin player, the player's side
 * (CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS); the interface towards the
 * application is in sendspin_player.h. Every function may be called from
 * any task; none blocks.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * At every client start, with the burst schedule the client was given.
 * The first call installs the log tap and keeps the counted tags at
 * warning or above.
 */
void ss_sync_client_started(uint32_t interval_ms, uint8_t size);

/* The server connection or the client went away. */
void ss_sync_connection_lost(void);

/* The library's high-performance request and release. */
void ss_sync_hp_request(bool stream_active);
void ss_sync_hp_release(void);

/* The library started a stream (after its high-performance request). */
void ss_sync_stream_started(void);

/* The library reported a completed burst (on_time_sync_updated). */
void ss_sync_burst_done(void);

#ifdef __cplusplus
}
#endif
