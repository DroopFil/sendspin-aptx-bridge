/*
 * speaker_ctl: reads and changes settings of the connected speaker over its
 * own control channel, for the speakers the firmware has a driver for (see
 * docs/SPEAKER_PROTOCOL.md). Only rows of the driver's own request table
 * are ever transmitted; a write only with a value inside the bounds the
 * driver describes. A build with CONFIG_SPEAKER_CTL_WRITE off has no write
 * rows at all.
 *
 * Built only with CONFIG_SPEAKER_CTL (on in the product configuration,
 * sdkconfig.defaults). The speaker is identified
 * from its service records at the first query of a link, not at
 * connection; an identification that failed for a transport reason is
 * tried again by later queries, a bounded number of times (spk_ident.h). The control channel is opened on demand, over the existing
 * link and bond of the audio connection that bt_source holds, and closed
 * again after CONFIG_SPEAKER_CTL_IDLE_S seconds without a query or write.
 *
 * The console command "spk" is described in the protocol document.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "spk_cap.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Registers the console command and a status field. Does not touch the
 * Bluetooth stack: its parts are brought up at the first query. Call once,
 * after bt_source_init().
 */
esp_err_t speaker_ctl_init(void);

/*
 * From the application's Bluetooth event callback: up is true while the
 * audio link is connected or streaming. Only updates flags; a link going
 * down forgets the speaker's identity and state.
 */
void speaker_ctl_link_event(bool up);

/*
 * Reads the capabilities in caps (SPK_CAP_BIT values) and copies the state
 * into out (may be NULL). Blocks for up to some seconds; never call it from
 * a Bluetooth callback or the audio path. Identifies the speaker if that
 * was not done for this link, opens the channel if it is closed, sends the
 * read requests that cover caps and waits for the replies.
 * Returns ESP_ERR_INVALID_STATE (no audio link), ESP_ERR_NOT_SUPPORTED (no
 * driver for this speaker), ESP_ERR_NOT_FINISHED (not identified yet: the
 * identification failed for a transport reason and a later query tries
 * again), ESP_ERR_NOT_FOUND (control service not found), ESP_ERR_TIMEOUT
 * (no reply) or ESP_OK. This is an automatic query: once the attempts of
 * the link ran out it does not identify again.
 */
esp_err_t speaker_ctl_query(uint32_t caps, spk_state_t *out);

/* The last known state, without radio traffic. Empty while not identified; holds only values the
 * chosen driver decoded. */
void speaker_ctl_get_state(spk_state_t *out);

typedef struct {
    const char *driver;            /* driver name, "" when none */
    const uint16_t *eq_band_hz;    /* centre frequencies of the EQ curve entries, NULL when none */
    uint8_t eq_bands;
} speaker_ctl_desc_t;

/* What the chosen driver offers. */
void speaker_ctl_describe(speaker_ctl_desc_t *out);

/* Name of a value of cap (for example a preset), NULL when unnamed. */
const char *speaker_ctl_value_name(spk_cap_t cap, int v);

/*
 * What may be set for cap on the identified speaker and within which
 * bounds (constant data of the driver), or NULL: not identified yet, no
 * driver, or not settable. Does not block on the radio.
 */
const spk_setting_t *speaker_ctl_setting(spk_cap_t cap);

/*
 * Sets cap to v and confirms it by reading the state back. Blocks for up to
 * some seconds, like speaker_ctl_query(): call it from a worker task, never
 * from a Bluetooth callback, the audio path or an HTTP handler. One request
 * is in flight at a time; queries and writes are serialised.
 * Identifies the speaker and opens the channel if needed, reads the state
 * the write's confirmation depends on (nothing is sent when that fails),
 * sends the write, waits briefly for an echo, reads the state back (once
 * more after a short pause if it differs) and compares. The resulting
 * state is in speaker_ctl_get_state().
 */
spk_set_result_t speaker_ctl_set(spk_cap_t cap, const spk_setval_t *v);

/* After speaker_ctl_set() gave SPK_SET_BLOCKED: the driver's reason, a static text; NULL otherwise. */
const char *speaker_ctl_set_reason(void);

#ifdef __cplusplus
}
#endif
