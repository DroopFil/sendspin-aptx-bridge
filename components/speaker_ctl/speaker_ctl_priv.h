/*
 * speaker_ctl_priv: what the service (speaker_ctl.c) shares with the
 * console (spk_console.c). Not part of the component's interface.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "spk_driver.h"
#include "spk_transport.h"

typedef struct {
    const spk_driver_t *force_drv;   /* NULL: the driver chosen for this speaker */
    spk_locator_t loc;               /* used when have_loc; a NULL uuid means the driver's */
    bool have_loc;
} spk_ctl_opts_t;

#define SPK_CTL_MAX_REQ 8

typedef struct {
    const spk_driver_t *drv;         /* driver used; NULL when none */
    unsigned channel;                /* 0 when closed */
    uint8_t n;                       /* requests sent */
    const spk_request_t *rq[SPK_CTL_MAX_REQ];
    esp_err_t err[SPK_CTL_MAX_REQ];
    uint32_t start_seq;              /* spk_capture_seq() before the first request */
    uint32_t skipped;                /* octets the frame cutter dropped on this channel */
    bool still_open;
} spk_ctl_result_t;

/*
 * Identifies the speaker if needed, opens the channel if needed and, with
 * send, sends every read request of the driver (diagnostic ones too when
 * diagnostic). Without send it only opens the channel; the caller arms the
 * idle timer with spk_ctl_idle_arm() when it is done listening. A driver is
 * required to send; without one, opening requires a locator with a channel
 * or a UUID. Errors as speaker_ctl_query(); ESP_ERR_INVALID_ARG when the
 * channel is open on another channel than o->loc.channel. Counts as a
 * request of a person for the identification (spk_ctl_identify()).
 */
esp_err_t spk_ctl_run(const spk_ctl_opts_t *o, bool diagnostic, bool send, spk_ctl_result_t *res);

/*
 * Identifies the speaker if that is due, as a request of a person (it tries
 * again even after the attempts of the link ran out); copies the identity,
 * the chosen driver and rule, and while the speaker is not identified yet
 * why (a static text, else NULL). ESP_OK: settled; ESP_ERR_NOT_FINISHED:
 * not identified yet; ESP_ERR_INVALID_STATE: no link.
 */
esp_err_t spk_ctl_identify(spk_identity_t *id, const spk_driver_t **drv, const spk_match_t **rule,
                           const char **why);

/* The last known state as decoded by drv: values decoded by another driver (one forced with the
 * console's override, or the chosen one after it) are left out. speaker_ctl_get_state() is this for
 * the chosen driver. */
void spk_ctl_get_state_of(const spk_driver_t *drv, spk_state_t *out);

/* Lists the speaker's service records (spk_sdp_list), serialised with the queries. */
esp_err_t spk_ctl_sdp_list(void);

/* Closes the channel and waits for the close. ESP_ERR_INVALID_STATE when it is not open. */
esp_err_t spk_ctl_close(void);

void spk_ctl_idle_arm(void);
void spk_ctl_lock(void);
void spk_ctl_unlock(void);

/* Address of the connected speaker; false (and *state set) when no audio link is up. */
bool spk_ctl_peer(uint8_t addr[6], int *state);

/* Counters for the console and the status line. */
typedef struct {
    bool open;
    uint32_t opens;
    uint32_t frames;
    uint32_t refused;
    const char *drv;                 /* chosen driver name, "none" */
} spk_ctl_counters_t;

void spk_ctl_counters(spk_ctl_counters_t *c);

/* The write row of drv for cap when it is available on this link (spk_link_write_row_avail() with the
 * optional reads that answered, for the chosen driver; every row for another), or NULL. */
const spk_request_t *spk_ctl_write_row(const spk_driver_t *drv, spk_cap_t cap);

/* --- Implemented in spk_console.c -------------------------------------------------------------- */

esp_err_t spk_console_register(void);

/* Allocates the capture block at the first open (external RAM; off when that fails). */
void spk_capture_open(void);

/*
 * Records one received frame (f NULL: an unframed chunk of raw_len octets
 * when no driver cuts frames). Called with the service lock held, from the
 * stack's task.
 */
void spk_capture_frame(const spk_frame_t *f, const uint8_t *raw, size_t raw_len, spk_parse_t r);

/* Sequence number of the newest captured entry; with the service lock held. */
uint32_t spk_capture_seq(void);
