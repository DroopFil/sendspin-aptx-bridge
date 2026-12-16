/*
 * web_ui.h - a small status and configuration page served by the Sendspin
 * library's own HTTP server (the one that carries the audio WebSocket, on
 * its port 8928), with CONFIG_BRIDGE_WEB_UI. No second server and no task
 * of its own:
 *
 *   GET  /               the page (embedded in flash)
 *   GET  /api/state      the live figures as JSON (web_json.h)
 *   POST /api/settings   one setting: {"codec":"ldac"}, {"ldac_q":"hq"},
 *                        {"rate_max":"96000"}, {"wifi_ch":"6"} (0 = any
 *                        channel) or {"name":".."}
 *   GET  /api/config     the configuration: the stored network's name, the
 *                        link, the channel pin, the last network trial,
 *                        whether an access key and an access point key are
 *                        set, the access point, the name; never a password
 *                        or key
 *   POST /api/wifi       {"ssid":"..","password":".."}: tries the network
 *                        and stores it only when it gives an address within
 *                        CFG_WIFI_TRIAL_MS, otherwise returns to the stored
 *                        one (cfg_wifi_trial.h); answered 202 before the
 *                        station drops
 *   POST /api/key        {"key":"..","confirm":".."}: the access key
 *   POST /api/ap_key     {"key":"..","confirm":".."}: the own access
 *                        point's key ("" for an open access point)
 *
 * With CONFIG_BRIDGE_WEB_UI_SEARCH also:
 *
 *   GET  /api/speaker    the pairing (target, bond, link, last disconnect,
 *                        role, the server session) and the speaker's codecs
 *                        as the bridge has learned them, with ours
 *   GET  /api/search     state and result of the device search
 *   POST /api/search     {} starts the device search (list only: it changes
 *                        no target, address, bond or record); refused while
 *                        audio streams unless {"force":true}, which is a
 *                        confirmation, not an access right
 *   POST /api/speaker    {"addr":".."} makes a device of the last search, or
 *                        a known speaker, the target speaker
 *   GET  /api/speaker/known  the speakers the bridge has had a link with,
 *                        most recent first (cfg_known.h)
 *
 * In every image:
 *
 *   GET  /api/speaker/ctl  the speaker's own settings and state as its
 *                        control channel last read them, with the age of
 *                        each value, the driver's description of each
 *                        setting and the last write's result;
 *                        {"compiled":false} without
 *                        CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
 *   POST /api/speaker/ctl  {"cap":"eq_preset","value":255}, {"cap":
 *                        "volume","value":9} or {"cap":"eq_curve","value":
 *                        [..]} (tenths of a dB): checked against the
 *                        driver's description and queued for the worker;
 *                        answered at once (202 accepted, 409 busy, 400
 *                        invalid, 404 not supported); the result is read by
 *                        the next GET
 *
 * POST bodies are JSON with Content-Type application/json, at most
 * WEB_SET_BODY_MAX bytes; answers are {"ok":..,"accepted":..,"msg":".."}.
 *
 * Access: the page is protected as a whole, one check in front of every
 * handler, reads and the page itself included. Once an access key is
 * stored (the setting ota_key of the update port; no second secret), a
 * request needs it as the password of HTTP Basic authentication, which the
 * browser asks for with its own prompt and then sends with every request
 * of the page; the user name is not looked at. A wrong key starts the
 * update port's growing wait (429 meanwhile). Open while no key is stored,
 * for the first set-up; through the own access point the update port's
 * rule applies (ota_access_ap_trusted(): a protected access point is the
 * credential itself). The transport is plain HTTP: the key is only as
 * private as the network it crosses. A cross-site form cannot send
 * application/json, and a script of another site cannot read the answers.
 *
 * Secrets: no answer, log line or error text holds a password or key. The
 * request body and the handed-over change are wiped once used.
 *
 * The handlers run on the server's task, whose stack is in external RAM and
 * which also receives the audio: they only read state the components keep
 * in RAM, build the answer in external RAM and send it, and close the
 * connection after each answer so a browser holds none of the server's few
 * session slots. A change is written to NVS, which a task with its stack in
 * external RAM must never do: the POST handler hands it to the application
 * task (web_ui_ops_t.post_job, which calls web_ui_run_job() there) and
 * waits a bounded time for its result. Settings go through
 * cfg_set_by_key(), the function behind the console's commands, so the
 * checks and what follows a change are the same.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"
#include "web_json.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Whether a checked speaker write was queued (web_ui_ops_t.spk_submit). */
typedef enum {
    WEB_SPK_ACCEPTED = 0,
    WEB_SPK_BUSY,          /* an earlier write is queued or running */
    WEB_SPK_NO_WORKER,     /* the worker task could not be created */
} web_spk_submit_t;

typedef struct {
    /* Fills the figures; on the server's task (external RAM stack): reads
     * only, no flash or NVS. */
    void (*collect)(web_state_t *s);
    /* Asks a task with an internal stack to call web_ui_run_job() soon;
     * false when the request could not be queued. */
    bool (*post_job)(void);
    /* CONFIG_BRIDGE_WEB_UI_SEARCH (all five needed). On the server's task,
     * reads only of what the components keep in RAM: */
    void (*collect_speaker)(web_speaker_t *s);
    void (*collect_search)(web_search_t *s);
    void (*collect_known)(web_known_list_t *k);
    /* On the application task (web_ui_run_job()): start the device search,
     * and make a device of its result, or a known speaker, the target
     * speaker. They return the HTTP status and write the answer's text into
     * msg. */
    int (*search)(bool force, char *msg, size_t cap);
    int (*choose)(const uint8_t addr[6], char *msg, size_t cap);
    /* CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL (both needed). On the server's task;
     * neither waits for the radio: the last known state, the driver's
     * description and the last write; and a write already checked against
     * that description, queued for the worker. */
    void (*spk_collect)(web_spkctl_t *s);
    web_spk_submit_t (*spk_submit)(const web_spk_req_t *r);
} web_ui_ops_t;

#if CONFIG_BRIDGE_WEB_UI

/* Before sendspin_player_start(): the handlers are registered on the
 * server each time the library starts it. ops must stay valid. */
esp_err_t web_ui_start(const web_ui_ops_t *ops);

/* Carries out a pending setting change; on the task post_job asked, which
 * must have its stack in internal RAM. Nothing to do: returns at once. */
void web_ui_run_job(void);

#else

static inline esp_err_t web_ui_start(const web_ui_ops_t *ops) { (void)ops; return ESP_OK; }
static inline void web_ui_run_job(void) {}

#endif

#ifdef __cplusplus
}
#endif
