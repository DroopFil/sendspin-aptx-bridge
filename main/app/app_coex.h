/*
 * The application's side of the coexistence policy: the policy sees the
 * radio only through what bt_source, the audio pipe and the Sendspin
 * player report, so this file fills its once-per-second sample from them,
 * forwards the stream and link events, applies the level limit, keeps the
 * speaker's record, and answers bt_source's page gate from the Sendspin
 * player's time-sync bursts (components/coex_policy/README.md).
 *
 * Only in a build with CONFIG_BRIDGE_COEX_POLICY; without it every call is
 * an empty inline function.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "audio_pipe.h"
#include "bt_source.h"
#include "sdkconfig.h"

/* LDAC level by number (0 = HQ, 1 = SQ, 2 = Q0, 3 = Q1, 4 = MQ); "-" for
 * any other value. The application's name for
 * bt_source_ldac_level_name() (app_stats.c). */
const char *app_ldac_level_name(uint8_t level);

#if CONFIG_BRIDGE_COEX_POLICY

/* After bt_source_init() and sendspin_player_start(); may follow
 * cfg_console_start() (the command is then registered at once). pipe: the
 * PCM pipe and its depth. */
void app_coex_start(audio_pipe_t *pipe, uint32_t ring_ms);
/* The pipe is replaced (call before the old one is destroyed). */
void app_coex_set_pipe(audio_pipe_t *pipe, uint32_t ring_ms);
/* Every bt_source event (bt_source's task; never blocks). */
void app_coex_bt_event(const bt_source_event_t *evt);
/* " lim=<level>/<reason>" (LDAC only) and " rrc=<role reconnects>
 * pg=<pages>/<deferred pages>" for the BT statistics line. */
void app_coex_bt_fields(const bt_source_stats_t *st, char *buf, size_t len);
/* The CX statistics line. */
void app_coex_stats_line(void);

#else

static inline void app_coex_start(audio_pipe_t *pipe, uint32_t ring_ms)
{
    (void)pipe;
    (void)ring_ms;
}
static inline void app_coex_set_pipe(audio_pipe_t *pipe, uint32_t ring_ms)
{
    (void)pipe;
    (void)ring_ms;
}
static inline void app_coex_bt_event(const bt_source_event_t *evt)
{
    (void)evt;
}
static inline void app_coex_bt_fields(const bt_source_stats_t *st, char *buf, size_t len)
{
    (void)st;
    if (len > 0) {
        buf[0] = '\0';
    }
}
static inline void app_coex_stats_line(void)
{
}

#endif
