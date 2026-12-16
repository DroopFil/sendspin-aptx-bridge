/*
 * Coexistence policy: interface towards the application (the model it
 * follows: README.md of this component).
 *
 * The policy decides per audio stream whether the coexistence library's own
 * scheme carries it, installs an own scheme table for the streams that need
 * one, and limits the LDAC level where neither is enough. It runs in its own
 * task ("coex"); every call below only posts to that task's queue or reads
 * a snapshot, and never blocks its caller for longer than a mutex taken
 * around a copy.
 *
 * The component knows neither bt_source nor the Sendspin player nor the
 * audio pipe: the application fills the once-per-second sample, forwards
 * the stream and link events, applies the level limit, and keeps the
 * speaker's record (coex_policy_io_t). Only in a build with
 * CONFIG_BRIDGE_COEX_POLICY; without it the header still compiles and the
 * component builds nothing.
 *
 * Settings: "coex" (auto | stock, cfg_get_coex_stock()), applied at start
 * and on every change. Console: "coex" (see coex_policy.c). Status field:
 * coex=<state> and, for a codec with levels, ldac=<level>[(<reason>)].
 * Statistics: the CX line, printed by coex_policy_log_stats() once per
 * statistics period of the application.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "coex_policy_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Once per second, in the policy's task: counters since boot (see
     * coex_sample_t; the radio part's fields are filled by the policy). */
    void (*sample)(coex_sample_t *out, void *ctx);
    /* Best LDAC level the radio allows now (0 = HQ: none), with its reason. */
    void (*apply_level_limit)(uint8_t level, coex_reason_t why, void *ctx);
    /* The speaker's record, at stream start: false when there is none for
     * this sink. May be NULL. */
    bool (*load_record)(const uint8_t sink[6], cxp_record_t *out, void *ctx);
    /* Store it, at stream end, only when it changed. May be NULL. */
    void (*store_record)(const uint8_t sink[6], const cxp_record_t *rec, void *ctx);
    /* The link needs a larger start lead (the proven table of a high-rate
     * stream is in force); false once a stream runs on any other decision.
     * Kept across the gaps between streams. May be NULL. */
    void (*apply_start_lead)(bool high, void *ctx);
    void *ctx;
} coex_policy_io_t;

/*
 * Starts the task, registers the Wi-Fi and IP event handlers, the setting
 * listener, the console command and the status field. After cfg_init(),
 * esp_event_loop_create_default() and wifi_start_sta(); before or after
 * cfg_console_start() (after it, the command is registered at once). An
 * association that already has its address is taken at start. io is
 * copied. Call once.
 */
esp_err_t coex_policy_init(const coex_policy_io_t *io);

/* The audio stream started (A2DP streaming); link: its facts. */
void coex_policy_stream_started(const coex_link_t *link);
/* The link's facts changed while a stream runs: level in force, best level
 * (user setting, link ceiling), role, packet plan. Changes that only follow
 * the limit the policy set are recognised as such. */
void coex_policy_plan_changed(const coex_link_t *link);
/* The stream stopped or was suspended; the link stays. */
void coex_policy_stream_stopped(void);
/* The audio link is gone. */
void coex_policy_link_down(void);

typedef struct {
    cxp_state_t state;
    bool table_on;
    uint8_t n, pct;             /* own table in force */
    uint8_t level;              /* level limit applied; 0xff: none yet */
    coex_reason_t reason;
    char text[48];              /* the status field without "coex=" */
} coex_status_t;

void coex_policy_get_status(coex_status_t *out);

/* The audio connection's peer, so that the receive count follows that
 * connection alone: other connections to the server's port (the page)
 * never take its place. IPv4 address in network order, port in host
 * order; port 0 when none is known (then the newest connection to the
 * port is counted). Cheap; call it whenever the player's peer may have
 * changed. */
void coex_policy_audio_peer(uint32_t addr, uint16_t port);

/* Time (esp_timer us) of the latest coexistence scheme restart, 0 before
 * the first; callable from IRAM code. */
int64_t cxr_last_restart_us(void);

/* Logs the CX statistics line (counters of the period since the previous
 * call). From the application's statistics task. */
void coex_policy_log_stats(void);

/* "wifi", "link", "settle", ...: the reason shown with the level limit. */
const char *coex_policy_reason_name(coex_reason_t r);

#ifdef __cplusplus
}
#endif
