/*
 * speaker_ctl: the service of the speaker control channel (see
 * include/speaker_ctl.h and docs/SPEAKER_PROTOCOL.md). It holds the lock,
 * the session of an open channel, the idle timer and what is known about
 * the connected speaker; it picks the driver (spk_registry.c) and the
 * transport, and sends only through spk_link_send() (spk_link.c).
 *
 * Threads:
 *   - Queries and writes (speaker_ctl_query, speaker_ctl_set, the console)
 *     run in the caller's task, one at a time (s_run), with one request in
 *     flight. They identify the speaker, open the channel, send the
 *     requests and wait for the replies. An identification that failed for
 *     a transport reason is tried again by the next one (spk_ident.h); a
 *     result that belongs to a link that went down meanwhile is dropped.
 *   - The transport's events run in the stack's task. They only take the
 *     lock, cut frames, decode them into the state and set event bits.
 *   - speaker_ctl_link_event() runs in bt_source's event callback and only
 *     updates flags under the lock.
 *   - The idle timer (esp_timer task) only asks the transport to close.
 * Nothing here is called from the audio path.
 *
 * Memory: the session (receive buffer, frame buffer, pending request)
 * exists only while a channel is open, in external RAM with internal RAM as
 * the fallback. With the channel closed the component holds the locks, the
 * event group, the timer and a few counters, plus the identity, the state
 * and the console's capture in external RAM.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bt_source.h"
#include "cfg_console.h"
#include "cfg_settings.h"
#include "speaker_ctl.h"
#include "speaker_ctl_priv.h"
#include "spk_diag.h"
#include "spk_ident.h"
#include "spk_link.h"
#include "spk_registry.h"
#include "spk_sdp.h"
#include "spk_set.h"
#include "spk_util.h"

static const char *TAG = "spk";

#define CLOSE_TIMEOUT_MS  10000   /* reply, echo and recheck times are in spk_set.h */
#define PROBE_REPLY_MS    SPK_SET_REPLY_MS   /* a probe candidate's identification read: as any read */

#define EVT_CLOSE  BIT0
#define EVT_FRAME  BIT1

typedef struct {
    spk_rx_t rx;
    uint8_t frame[SPK_FRAME_MAX];
    const spk_driver_t *drv;          /* cuts and decodes; NULL: chunks go to the capture unframed */
    const spk_request_t *pending;     /* request whose reply (or a write's echo) is awaited */
    bool pending_done;
    bool recognised;                  /* the reply to pending is in the driver's layout (drv->recognise) */
    bool decoded;                     /* the reply to pending decoded into the state */
    uint16_t reply_len;               /* payload octets of the reply to pending */
} spk_session_t;

static SemaphoreHandle_t s_lock;      /* the state below */
static SemaphoreHandle_t s_run;       /* recursive: one query or console operation at a time */
static EventGroupHandle_t s_evt;
static esp_timer_handle_t s_idle_timer;

/* Under s_lock. */
static spk_session_t *s_sess;
static const spk_transport_t *s_tr;  /* transport of the open channel */
static bool s_open;
static uint32_t s_opens;
static uint32_t s_frames;
static uint32_t s_refused;
static bool s_selected;               /* the registry ran for this link */
static uint32_t s_link_gen;           /* counts links going down: a result of an earlier link is dropped */
static spk_ident_t s_ident;           /* the identification of this link */
static const char *s_ident_why;       /* while not identified: why the last attempt decided nothing */
static const spk_driver_t *s_drv;     /* chosen driver; NULL: no control (or not identified yet) */
static const spk_match_t *s_rule;
static spk_opt_t s_opt;   /* optional reads sent and answered on this link */
static const char *s_last_why;        /* the driver's reason for the last SPK_SET_BLOCKED; NULL none */
static bool s_has_ctrl_uuid;          /* the service class s_rule matched: the channel is looked up by it */
EXT_RAM_BSS_ATTR static uint8_t s_ctrl_uuid[16];
EXT_RAM_BSS_ATTR static spk_identity_t s_id;
EXT_RAM_BSS_ATTR static spk_state_t s_state;
static const spk_driver_t *s_state_drv;   /* the driver whose replies the values and notes of s_state are from */

/* Under s_run. */
EXT_RAM_BSS_ATTR static bt_source_stats_t s_bt;
EXT_RAM_BSS_ATTR static char s_cfg_name[CFG_SPEAKER_NAME_MAX];
EXT_RAM_BSS_ATTR static spk_identity_t s_id_work;
EXT_RAM_BSS_ATTR static spk_reg_result_t s_reg_work;
EXT_RAM_BSS_ATTR static spk_ctl_result_t s_query_res;
#if SPK_DIAG
EXT_RAM_BSS_ATTR static char s_tx_hex[SPK_TX_MAX * 3 + 1];   /* the frame sent, for the console */
#endif

/*
 * Under s_lock: the session now decodes with drv. Values and notes decoded
 * by another driver are dropped (the model, from the identification,
 * stays): they would otherwise be shown with drv's labels and band
 * frequencies, and a write of drv would carry another driver's notes.
 */
static void state_follow(const spk_driver_t *drv)
{
    if (drv == s_state_drv) {
        return;
    }
    const spk_value_t model = s_state.v[SPK_CAP_MODEL];
    const uint32_t model_bit = s_state.valid & SPK_CAP_BIT(SPK_CAP_MODEL);
    memset(s_state.v, 0, sizeof(s_state.v));
    memset(s_state.note, 0, sizeof(s_state.note));
    s_state.v[SPK_CAP_MODEL] = model;
    s_state.valid = model_bit;
    s_state_drv = drv;
}

/* --- Transport events (stack task) ---------------------------------------------------------- */

static void on_opened(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_open = true;
    s_opens++;
    const bool orphan = s_sess == NULL;
    if (s_sess) {
        spk_rx_reset(&s_sess->rx);
    }
    xSemaphoreGive(s_lock);
    if (orphan && s_idle_timer) {
        /* Opened after the open was given up: the next query adopts it, else it is closed when idle. */
        esp_timer_stop(s_idle_timer);
        esp_timer_start_once(s_idle_timer, (uint64_t)CONFIG_SPEAKER_CTL_IDLE_S * 1000000ULL);
    }
}

static void on_closed(bool by_peer)
{
    (void)by_peer;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_open = false;
    spk_session_t *sess = s_sess;
    s_sess = NULL;
    xSemaphoreGive(s_lock);
    heap_caps_free(sess);
    if (s_idle_timer) {
        esp_timer_stop(s_idle_timer);
    }
    xEventGroupSetBits(s_evt, EVT_CLOSE);
}

static void on_data(const uint8_t *d, size_t n)
{
    bool any = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    spk_session_t *ss = s_sess;
    if (ss && ss->drv) {
        spk_rx_push(&ss->rx, d, n);
        for (;;) {
            spk_frame_t f;
            spk_parse_t r = ss->drv->next(&ss->rx, &f, ss->frame, sizeof(ss->frame));
            if (r == SPK_PARSE_NEED_MORE) {
                break;
            }
            any = true;
            s_frames++;
            spk_capture_frame(&f, ss->frame, f.frame_len, r);
            const bool dec = r == SPK_PARSE_OK && ss->drv->decode(&f, &s_state);
            if (ss->pending && (r == SPK_PARSE_OK || r == SPK_PARSE_BAD_CSUM) &&
                ss->drv->is_reply(ss->pending, &f)) {
                ss->pending_done = true;
                ss->decoded = dec;
                ss->reply_len = (uint16_t)f.payload_len;
                ss->recognised = r == SPK_PARSE_OK && ss->drv->recognise != NULL && ss->drv->recognise(&f);
            }
        }
    } else if (ss) {
        any = true;
        s_frames++;
        spk_capture_frame(NULL, d, n, SPK_PARSE_OK);
    }
    xSemaphoreGive(s_lock);
    if (any) {
        xEventGroupSetBits(s_evt, EVT_FRAME);
    }
}

static const spk_transport_events_t k_events = {
    .opened = on_opened,
    .closed = on_closed,
    .data = on_data,
};

/* --- Idle timer (esp_timer task) ------------------------------------------------------------- */

static void idle_timer_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_transport_t *tr = s_open ? s_tr : NULL;
    xSemaphoreGive(s_lock);
    if (tr) {
        ESP_LOGI(TAG, "idle for %d s: closing the control channel", CONFIG_SPEAKER_CTL_IDLE_S);
        tr->close();
    }
}

void spk_ctl_idle_arm(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool open = s_open;
    xSemaphoreGive(s_lock);
    if (open) {
        esp_timer_stop(s_idle_timer);
        esp_timer_start_once(s_idle_timer, (uint64_t)CONFIG_SPEAKER_CTL_IDLE_S * 1000000ULL);
    }
}

/* --- Queries (caller's task, under s_run) ---------------------------------------------------- */

/* A GATT or L2CAP transport is added here, next to its spk_transport_kind_t value. */
static const spk_transport_t *transport_for(uint8_t kind)
{
    switch (kind) {
    case SPK_TR_RFCOMM: return &spk_tr_rfcomm;
    default: return NULL;
    }
}

static bool wait_bits(EventBits_t bits, uint32_t ms)
{
    EventBits_t b = xEventGroupWaitBits(s_evt, bits, pdTRUE, pdFALSE, pdMS_TO_TICKS(ms));
    return (b & bits) != 0;
}

bool spk_ctl_peer(uint8_t addr[6], int *state)
{
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    bt_source_get_stats(&s_bt, false);
    bool up = s_bt.peer_valid &&
              (s_bt.state == BT_SOURCE_STATE_CONNECTED || s_bt.state == BT_SOURCE_STATE_STREAMING);
    if (addr) {
        memcpy(addr, s_bt.peer_addr, 6);
    }
    if (state) {
        *state = s_bt.state;
    }
    xSemaphoreGiveRecursive(s_run);
    return up;
}

static esp_err_t ensure_open(const spk_ctl_opts_t *o, const spk_driver_t *drv, const uint8_t addr[6]);
static esp_err_t request(const spk_request_t *rq, const spk_setval_t *v, uint32_t timeout_ms, bool *sent);

/* Records the chosen driver (c->drv NULL: no control) for the link of generation gen; keep_state keeps
 * what a probe reply already decoded. False, with nothing recorded, when that link went down meanwhile. */
static bool set_chosen(const spk_candidate_t *c, bool keep_state, uint32_t gen)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen != s_link_gen) {
        xSemaphoreGive(s_lock);
        return false;
    }
    s_selected = true;
    s_drv = c->drv;
    s_rule = c->rule;
    s_has_ctrl_uuid = c->drv != NULL && c->has_uuid;
    if (s_has_ctrl_uuid) {
        memcpy(s_ctrl_uuid, c->uuid_be, sizeof(s_ctrl_uuid));
    }
    if (!keep_state) {
        memset(&s_state, 0, sizeof(s_state));
    }
    s_state_drv = c->drv;   /* kept: what the probe decoded is the chosen driver's */
    memset(&s_opt, 0, sizeof(s_opt));
    spk_link_caps_avail(c->drv, 0, &s_state.supported, &s_state.settable);
    if (c->rule && c->rule->model) {
        s_state.v[SPK_CAP_MODEL].kind = SPK_VAL_TEXT;
        snprintf(s_state.v[SPK_CAP_MODEL].text, sizeof(s_state.v[SPK_CAP_MODEL].text), "%s", c->rule->model);
        s_state.valid |= SPK_CAP_BIT(SPK_CAP_MODEL);
        s_state.supported |= SPK_CAP_BIT(SPK_CAP_MODEL);
    }
    xSemaphoreGive(s_lock);
    return true;
}

/* The service's side of spk_registry_probe(); ctx is the speaker's address. Under s_run. */
static bool probe_open(void *ctx, const spk_candidate_t *c)
{
    spk_ctl_opts_t o = { .have_loc = true };
    o.loc.service_uuid_be = c->has_uuid ? c->uuid_be : NULL;
    const esp_err_t err = ensure_open(&o, c->drv, (const uint8_t *)ctx);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "probe %s: %s (%s)", c->drv->name, spk_probe_outcome_name(SPK_PROBE_NOT_OPENED),
                 esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static spk_probe_outcome_t probe_identify(void *ctx, const spk_candidate_t *c, const spk_request_t *rq)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_sess) {
        s_sess->recognised = false;
        s_sess->reply_len = 0;
    }
    xSemaphoreGive(s_lock);
    const esp_err_t err = request(rq, NULL, PROBE_REPLY_MS, NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool recognised = err == ESP_OK && s_sess != NULL && s_sess->recognised;
    const unsigned len = err == ESP_OK && s_sess != NULL ? s_sess->reply_len : 0;
    xSemaphoreGive(s_lock);
    const spk_probe_outcome_t o = err != ESP_OK ? SPK_PROBE_NO_REPLY
                                : recognised    ? SPK_PROBE_RECOGNISED
                                                : SPK_PROBE_UNRECOGNISED;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "probe %s: channel open, reply of %u octets, %s", c->drv->name, len,
                 recognised ? "recognised" : "not recognised");
    } else if (err == ESP_ERR_TIMEOUT) {
        ESP_LOGI(TAG, "probe %s: channel open, no reply within %u ms", c->drv->name, (unsigned)PROBE_REPLY_MS);
    } else {
        ESP_LOGI(TAG, "probe %s: channel open, no reply (%s)", c->drv->name,
                 err == ESP_ERR_INVALID_STATE ? "the channel closed" : esp_err_to_name(err));
    }
    return o;
}

static void probe_close(void *ctx)
{
    (void)ctx;
    spk_ctl_close();
}

/*
 * Identifies the speaker of this link when that is due (spk_ident.h):
 * the service listing, the registry, and the probe when only probe rules
 * matched. explicit_request: a person asked, which tries again even after
 * the attempts of the link ran out. ESP_OK: settled (a driver, or no
 * control); ESP_ERR_NOT_FINISHED: not identified yet; ESP_ERR_INVALID_STATE:
 * the link went down meanwhile. A driver chosen by name while the listing
 * fails is used meanwhile.
 */
static esp_err_t identify(const uint8_t addr[6], bool explicit_request)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool due = spk_ident_due(&s_ident, explicit_request);
    const uint32_t gen = s_link_gen;
    xSemaphoreGive(s_lock);
    if (!due) {
        return ESP_OK;
    }
    spk_identity_t *id = &s_id_work;
    memset(id, 0, sizeof(*id));
    cfg_get_speaker_name(s_cfg_name);
    size_t nl = strnlen(s_cfg_name, sizeof(id->name) - 1);   /* a longer name is cut; prefixes still match */
    memcpy(id->name, s_cfg_name, nl);
    id->name[nl] = '\0';
    const esp_err_t lerr = spk_sdp_identify(addr, id);
    spk_reg_result_t *rr = &s_reg_work;
    spk_registry_select(spk_drivers, spk_drivers_n, id, rr);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen == s_link_gen) {
        s_id = *id;
    }
    xSemaphoreGive(s_lock);
    if (!set_chosen(&rr->chosen, false, gen)) {
        return ESP_ERR_INVALID_STATE;
    }

    spk_attempt_t a = SPK_ATTEMPT_NO_CONTROL;
    const char *why = NULL;
    const spk_candidate_t *won = &rr->chosen;
    if (lerr != ESP_OK) {
        a = SPK_ATTEMPT_TRANSPORT;   /* repeated by the next query; a driver chosen by name serves meanwhile */
        why = "service listing failed";
    } else if (rr->chosen.drv != NULL) {
        a = SPK_ATTEMPT_DRIVER;
    } else if (rr->n_probe > 0) {
        /* At most SPK_PROBE_MAX identification reads, one per candidate; the channel stays open for the
         * driver that recognised its reply and is closed otherwise. */
        const spk_probe_ops_t ops = {
            .ctx = (void *)addr, .open = probe_open, .identify = probe_identify, .close = probe_close,
        };
        const int k = spk_registry_probe(rr, &ops);
        if (k >= 0) {
            a = SPK_ATTEMPT_DRIVER;
            won = &rr->probe[k];
            if (!set_chosen(won, true, gen)) {
                return ESP_ERR_INVALID_STATE;
            }
            spk_ctl_idle_arm();   /* left open for the driver: closed when idle like after a query */
        } else if (k == SPK_PROBE_RETRY) {
            a = SPK_ATTEMPT_TRANSPORT;
            why = "a candidate's channel did not open or its read got no reply";
        }
        /* Otherwise no control; what a candidate decoded was dropped with the state at the start. */
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen != s_link_gen) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    const spk_ident_phase_t ph = spk_ident_record(&s_ident, a);
    const unsigned failed = s_ident.failed;
    const bool gave_up = s_ident.gave_up;
    s_ident_why = ph == SPK_IDENT_DONE && !gave_up ? NULL : why;
    const spk_driver_t *drv = s_drv;
    xSemaphoreGive(s_lock);
    if (drv != NULL) {
        ESP_LOGI(TAG, "speaker identified: %s, model %s%s%s", drv->name,
                 won->rule && won->rule->model ? won->rule->model : "?",
                 won->rule && won->rule->probe ? " (confirmed by its reply)" : "",
                 lerr == ESP_OK ? "" : " (service listing failed: repeated by the next query)");
    } else if (ph == SPK_IDENT_PENDING) {
        ESP_LOGI(TAG, "speaker not identified yet: %s (attempt %u of %u on this link)", why, failed,
                 (unsigned)SPK_IDENT_TRIES);
    } else {
        ESP_LOGI(TAG, "speaker identified: no control%s%s", gave_up ? "; attempts ran out: " : "",
                 gave_up ? why : rr->n_probe ? " (no candidate recognised its reply)" : "");
    }
    return ph == SPK_IDENT_DONE ? ESP_OK : ESP_ERR_NOT_FINISHED;
}

/* A session for drv in external RAM, internal RAM as the fallback; NULL without memory. */
static spk_session_t *session_new(const spk_driver_t *drv)
{
    spk_session_t *sess = heap_caps_calloc(1, sizeof(*sess), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (sess == NULL) {
        sess = heap_caps_calloc(1, sizeof(*sess), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (sess != NULL) {
        sess->drv = drv;
        spk_rx_reset(&sess->rx);
    }
    return sess;
}

/* Opens the channel for drv unless it is open; switches an open session to drv. */
static esp_err_t ensure_open(const spk_ctl_opts_t *o, const spk_driver_t *drv, const uint8_t addr[6])
{
    const spk_transport_t *tr = transport_for(drv ? drv->transport : SPK_TR_RFCOMM);
    if (tr == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool open = s_open;
    const spk_transport_t *open_tr = s_tr;
    const bool orphan = open && s_sess == NULL;
    if (open && s_sess && s_sess->drv != drv) {
        s_sess->drv = drv;
        spk_rx_reset(&s_sess->rx);
        state_follow(drv);
    }
    xSemaphoreGive(s_lock);
    if (open) {
        if (open_tr != tr || (o->have_loc && o->loc.channel && o->loc.channel != tr->channel())) {
            return ESP_ERR_INVALID_ARG;
        }
        esp_timer_stop(s_idle_timer);
        if (orphan) {
            /* The channel opened after its open had been given up, so it has no session: one is
             * attached here, else every request on it would fail until the link drops. */
            spk_session_t *sess = session_new(drv);
            if (sess == NULL) {
                return ESP_ERR_NO_MEM;
            }
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if (s_open && s_sess == NULL) {
                s_sess = sess;
                sess = NULL;
                state_follow(drv);
            }
            const bool still_open = s_open;
            xSemaphoreGive(s_lock);
            heap_caps_free(sess);
            if (!still_open) {
                return ESP_ERR_INVALID_STATE;
            }
        }
        return ESP_OK;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    const bool use_matched = s_has_ctrl_uuid && drv != NULL && drv == s_drv;
    xSemaphoreGive(s_lock);
    /* The service class the rule matched (a family rule may match another model's), else the driver's. */
    spk_locator_t loc = { .service_uuid_be = use_matched ? s_ctrl_uuid : drv ? drv->service_uuid_be : NULL };
    if (o->have_loc) {
        loc.channel = o->loc.channel;
        if (o->loc.service_uuid_be) {
            loc.service_uuid_be = o->loc.service_uuid_be;
        }
    }
    if (loc.channel == 0 && loc.service_uuid_be == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    spk_capture_open();
    spk_session_t *sess = session_new(drv);
    if (sess == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_sess = sess;
    s_tr = tr;
    state_follow(drv);
    xSemaphoreGive(s_lock);
    esp_err_t err = tr->connect(addr, &loc, &k_events);
    if (err != ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (!s_open && s_sess == sess) {
            s_sess = NULL;
        } else {
            sess = NULL;   /* opened after all: the closed event frees it */
        }
        xSemaphoreGive(s_lock);
        heap_caps_free(sess);
        return err;
    }
    esp_timer_stop(s_idle_timer);
    return ESP_OK;
}

/*
 * Sends rq (with v for a write) through the gate and waits up to timeout_ms
 * for its reply. ESP_ERR_NOT_ALLOWED: refused by the gate; ESP_ERR_INVALID_ARG:
 * the value is out of the row's bounds; ESP_ERR_INVALID_STATE: the channel
 * is not open, or closed while waiting. *sent (may be NULL) tells whether the
 * frame was handed to the transport.
 */
static esp_err_t request(const spk_request_t *rq, const spk_setval_t *v, uint32_t timeout_ms, bool *sent)
{
    if (sent) {
        *sent = false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_sess == NULL || !s_open) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    spk_link_t link = { .drv = s_sess->drv, .tr = s_tr };
    memcpy(link.note, s_state.note, sizeof(link.note));
    s_sess->pending = rq;
    s_sess->pending_done = false;
    s_sess->decoded = false;
    xSemaphoreGive(s_lock);

    /* Sent without the lock: the stack's task takes it to deliver data. */
    xEventGroupClearBits(s_evt, EVT_FRAME);
    int tr_err = 0;
    spk_send_t sr = spk_link_send(&link, rq, v, &tr_err);
    esp_err_t err = ESP_OK;
    if (sr == SPK_SEND_REFUSED) {
        err = ESP_ERR_NOT_ALLOWED;
    } else if (sr == SPK_SEND_RANGE) {
        err = ESP_ERR_INVALID_ARG;
    } else if (sr == SPK_SEND_BUILD) {
        err = ESP_ERR_INVALID_SIZE;
    } else if (sr == SPK_SEND_IO) {
        err = tr_err ? tr_err : ESP_FAIL;
    } else {
        if (sent) {
            *sent = true;
        }
#if SPK_DIAG
        spk_hex(link.last_tx, link.last_tx_len, s_tx_hex, sizeof(s_tx_hex));
        printf("spk: tx %s\n", s_tx_hex);
#endif
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (err == ESP_OK) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool done = s_sess && s_sess->pending_done;
        bool open = s_sess && s_open;
        xSemaphoreGive(s_lock);
        if (done) {
            break;
        }
        if (!open) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        int64_t left_ms = (deadline - esp_timer_get_time()) / 1000;
        if (left_ms <= 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        wait_bits(EVT_FRAME | EVT_CLOSE, (uint32_t)left_ms);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_refused += link.refused;
    if (s_sess) {
        s_sess->pending = NULL;
    }
    xSemaphoreGive(s_lock);
    return err;
}

static esp_err_t run(const spk_ctl_opts_t *o, uint32_t caps, bool diagnostic, bool send, bool explicit_request,
                     spk_ctl_result_t *res)
{
    static const spk_ctl_opts_t k_none = { 0 };
    if (o == NULL) {
        o = &k_none;
    }
    memset(res, 0, sizeof(*res));
    uint8_t addr[6];
    if (!spk_ctl_peer(addr, NULL)) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t ierr = identify(addr, explicit_request);
    if (ierr == ESP_ERR_INVALID_STATE) {
        return ierr;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *drv = o->force_drv ? o->force_drv : s_drv;
    xSemaphoreGive(s_lock);
    res->drv = drv;
    if (drv == NULL && (send || !o->have_loc)) {
        return ierr == ESP_ERR_NOT_FINISHED ? ESP_ERR_NOT_FINISHED : ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = ensure_open(o, drv, addr);
    if (err != ESP_OK) {
        return err;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    res->start_seq = spk_capture_seq();
    xSemaphoreGive(s_lock);
    if (send) {
        res->n = (uint8_t)spk_link_plan(drv, caps, diagnostic, res->rq, SPK_CTL_MAX_REQ);
        bool any = false;
        bool opt_answered[SPK_CTL_MAX_REQ] = { false };
        bool opt_first[SPK_CTL_MAX_REQ] = { false };
        for (unsigned i = 0; i < res->n; i++) {
            const spk_request_t *rq = res->rq[i];
            xSemaphoreTake(s_lock, portMAX_DELAY);
            /* Optional reads are tracked for the chosen driver only; another one tries every row. */
            const spk_opt_step_t step = drv == s_drv ? spk_opt_step(drv, rq, &s_opt) : SPK_OPT_SEND;
            xSemaphoreGive(s_lock);
            if (step == SPK_OPT_SKIP) {
                res->err[i] = ESP_ERR_NOT_SUPPORTED;   /* did not answer on this link: not sent again */
                continue;
            }
            res->err[i] = request(rq, NULL, SPK_SET_REPLY_MS, NULL);
            if (step == SPK_OPT_FIRST) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                opt_answered[i] = res->err[i] == ESP_OK && s_sess != NULL && s_sess->decoded;
                xSemaphoreGive(s_lock);
                opt_first[i] = true;
                if (!opt_answered[i] && res->err[i] == ESP_OK) {
                    res->err[i] = ESP_ERR_INVALID_RESPONSE;
                }
                continue;   /* its answer, or none, does not decide the query */
            }
            any = any || res->err[i] == ESP_OK;
        }
        /* An optional read's silence is recorded only when an ordinary read of the same query was
         * answered: otherwise the speaker answered nothing at all (a channel that does not carry
         * replies yet), and the optional read is tried again by the next query instead of being
         * dropped for the rest of the link. */
        for (unsigned i = 0; i < res->n; i++) {
            if (!opt_first[i]) {
                continue;
            }
            const bool record = opt_answered[i] || any;
            if (record) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                spk_opt_record(drv, res->rq[i], &s_opt, opt_answered[i]);
                const uint32_t model = s_state.supported & SPK_CAP_BIT(SPK_CAP_MODEL);
                spk_link_caps_avail(s_drv, s_opt.ok, &s_state.supported, &s_state.settable);
                s_state.supported |= model;
                xSemaphoreGive(s_lock);
            }
            ESP_LOGI(TAG, "optional read %s: %s", res->rq[i]->label,
                     opt_answered[i] ? "answered" : record ? "not answered" : "no reply, tried again by the next query");
        }
        if (res->n && !any) {
            err = ESP_ERR_TIMEOUT;   /* no reply; res->err says why per request */
        }
        spk_ctl_idle_arm();
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    res->still_open = s_open;
    res->skipped = s_sess ? s_sess->rx.skipped : 0;
    const spk_transport_t *tr = s_open ? s_tr : NULL;
    xSemaphoreGive(s_lock);
    res->channel = tr ? tr->channel() : 0;
    return err;
}

esp_err_t spk_ctl_run(const spk_ctl_opts_t *o, bool diagnostic, bool send, spk_ctl_result_t *res)
{
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    esp_err_t err = run(o, SPK_CAPS_ALL, diagnostic, send, true, res);
    xSemaphoreGiveRecursive(s_run);
    return err;
}

esp_err_t spk_ctl_identify(spk_identity_t *id, const spk_driver_t **drv, const spk_match_t **rule,
                           const char **why)
{
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    uint8_t addr[6];
    esp_err_t err = spk_ctl_peer(addr, NULL) ? identify(addr, true) : ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (why) {
        *why = s_ident_why;
    }
    if (id) {
        *id = s_id;
    }
    if (drv) {
        *drv = s_selected ? s_drv : NULL;
    }
    if (rule) {
        *rule = s_selected ? s_rule : NULL;
    }
    xSemaphoreGive(s_lock);
    xSemaphoreGiveRecursive(s_run);
    return err;
}

esp_err_t spk_ctl_sdp_list(void)
{
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    uint8_t addr[6];
    esp_err_t err = spk_ctl_peer(addr, NULL) ? spk_sdp_list(addr) : ESP_ERR_INVALID_STATE;
    xSemaphoreGiveRecursive(s_run);
    return err;
}

esp_err_t spk_ctl_close(void)
{
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_transport_t *tr = s_open ? s_tr : NULL;
    xSemaphoreGive(s_lock);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (tr) {
        esp_timer_stop(s_idle_timer);
        xEventGroupClearBits(s_evt, EVT_CLOSE);
        err = tr->close();
        if (err == ESP_OK && !wait_bits(EVT_CLOSE, CLOSE_TIMEOUT_MS)) {
            err = ESP_ERR_TIMEOUT;
        }
    }
    xSemaphoreGiveRecursive(s_run);
    return err;
}

void spk_ctl_lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

void spk_ctl_unlock(void)
{
    xSemaphoreGive(s_lock);
}

void spk_ctl_counters(spk_ctl_counters_t *c)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    c->open = s_open;
    c->opens = s_opens;
    c->frames = s_frames;
    c->refused = s_refused;
    c->drv = s_selected && s_drv ? s_drv->name : "none";
    xSemaphoreGive(s_lock);
}

/* --- Writes (caller's task, under s_run) ----------------------------------------------------- */

/* The service's side of spk_set_sequence(); runs under s_run. */
static spk_io_t set_request(void *ctx, const spk_request_t *rq, const spk_setval_t *v, uint32_t timeout_ms)
{
    (void)ctx;
    bool sent = false;
    esp_err_t err = request(rq, v, timeout_ms, &sent);
    switch (err) {
    case ESP_OK: return SPK_IO_OK;
    case ESP_ERR_TIMEOUT: return SPK_IO_TIMEOUT;
    case ESP_ERR_INVALID_STATE: return sent ? SPK_IO_CLOSED : SPK_IO_NO_CHANNEL;
    case ESP_ERR_NOT_ALLOWED: return SPK_IO_REFUSED;
    case ESP_ERR_INVALID_ARG: return SPK_IO_RANGE;
    default: return SPK_IO_FAILED;
    }
}

static void set_invalidate(void *ctx, spk_cap_t cap)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.valid &= ~SPK_CAP_BIT(cap);
    xSemaphoreGive(s_lock);
}

static int set_compare(void *ctx, const spk_setting_t *s, const spk_setval_t *v)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int c = spk_setting_compare(s, v, &s_state);
    xSemaphoreGive(s_lock);
    return c;
}

static void set_delay(void *ctx, uint32_t ms)
{
    (void)ctx;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/*
 * The speaker is about to change the codecs it offers: the bridge's record
 * of them would otherwise keep a codec it no longer has as the one to ask
 * for, or keep one it now has out of the endpoints for good. Clearing it
 * makes the next link learn them again.
 */
static void set_codecs_change(void *ctx)
{
    (void)ctx;
    esp_err_t err = bt_source_clear_peer_caps();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "the speaker's codec record could not be cleared: %s", esp_err_to_name(err));
    }
}

/* After a write that restarts the speaker: the session is freed by the closed event. */
static void set_drop_channel(void *ctx)
{
    (void)ctx;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_transport_t *tr = s_open ? s_tr : NULL;
    xSemaphoreGive(s_lock);
    if (tr) {
        tr->close();
    }
}

/* The row's guard read (when it has one), then its blocked() on the notes of the state. */
static const char *set_blocked(void *ctx, const spk_request_t *row, const spk_setval_t *v)
{
    (void)ctx;
    if (row->blocked == NULL) {
        return NULL;
    }
    if (row->guard_op != 0) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const spk_driver_t *drv = s_sess ? s_sess->drv : NULL;
        xSemaphoreGive(s_lock);
        const spk_request_t *g = spk_link_read_row(drv, row->guard_op);
        if (g == NULL || request(g, NULL, SPK_SET_REPLY_MS, NULL) != ESP_OK) {
            return "the state this setting depends on could not be read";
        }
    }
    uint8_t note[SPK_NOTE_MAX];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(note, s_state.note, sizeof(note));
    xSemaphoreGive(s_lock);
    return row->blocked(row, v, note);
}

static const spk_set_ops_t k_set_ops = {
    .request = set_request,
    .invalidate = set_invalidate,
    .compare = set_compare,
    .delay = set_delay,
    .codecs_change = set_codecs_change,
    .drop_channel = set_drop_channel,
    .blocked = set_blocked,
};

static spk_set_result_t set_locked(spk_cap_t cap, const spk_setval_t *v)
{
    static const spk_ctl_opts_t k_none = { 0 };
    uint8_t addr[6];
    if (!spk_ctl_peer(addr, NULL)) {
        return SPK_SET_NO_LINK;
    }
    if (identify(addr, true) == ESP_ERR_INVALID_STATE) {
        return SPK_SET_NO_LINK;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *drv = s_drv;
    xSemaphoreGive(s_lock);
    const spk_request_t *row = spk_ctl_write_row(drv, cap);
    if (row == NULL) {
        return SPK_SET_NOT_SUPPORTED;
    }
    if (!spk_setting_check(row->setting, v)) {
        return SPK_SET_RANGE;
    }
    const spk_request_t *rd = row->confirm_op ? spk_link_read_row(drv, row->confirm_op) : NULL;
    esp_err_t err = ensure_open(&k_none, drv, addr);
    if (err == ESP_ERR_NO_MEM) {
        return SPK_SET_FAILED;
    }
    if (err != ESP_OK) {
        return SPK_SET_NO_LINK;
    }
    const char *why = NULL;
    spk_set_result_t r = spk_set_sequence(&k_set_ops, row, rd, v, &why);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_last_why = why;
    xSemaphoreGive(s_lock);
    spk_ctl_idle_arm();
    return r;
}

spk_set_result_t speaker_ctl_set(spk_cap_t cap, const spk_setval_t *v)
{
    if (s_run == NULL) {
        return SPK_SET_NO_LINK;
    }
    if (v == NULL || (unsigned)cap >= SPK_CAP_COUNT) {
        return SPK_SET_RANGE;
    }
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_last_why = NULL;
    xSemaphoreGive(s_lock);
    spk_set_result_t r = set_locked(cap, v);
    xSemaphoreGiveRecursive(s_run);
    const char *why = speaker_ctl_set_reason();
    ESP_LOGI(TAG, "set %s: %s%s%s", spk_cap_name(cap), spk_set_result_name(r), why ? ": " : "", why ? why : "");
    return r;
}

const char *speaker_ctl_set_reason(void)
{
    if (s_lock == NULL) {
        return NULL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const char *why = s_last_why;
    xSemaphoreGive(s_lock);
    return why;
}

const spk_setting_t *speaker_ctl_setting(spk_cap_t cap)
{
    if (s_lock == NULL) {
        return NULL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *d = s_selected ? s_drv : NULL;
    xSemaphoreGive(s_lock);
    const spk_request_t *row = spk_ctl_write_row(d, cap);
    return row ? row->setting : NULL;
}

const spk_request_t *spk_ctl_write_row(const spk_driver_t *drv, spk_cap_t cap)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const uint32_t ok = drv != NULL && drv == s_drv ? s_opt.ok : SPK_OPT_ALL;
    xSemaphoreGive(s_lock);
    return spk_link_write_row_avail(drv, cap, ok);
}

/* --- Public interface ------------------------------------------------------------------------ */

void speaker_ctl_link_event(bool up)
{
    if (s_lock == NULL) {
        return;
    }
    if (!up) {
        /* Another speaker may connect next: identify again at the next query. A query still running
         * for this link drops what it finds (s_link_gen). */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_link_gen++;
        s_selected = false;
        spk_ident_reset(&s_ident);
        s_ident_why = NULL;
        s_drv = NULL;
        s_rule = NULL;
        s_has_ctrl_uuid = false;
        xSemaphoreGive(s_lock);
    }
}

esp_err_t speaker_ctl_query(uint32_t caps, spk_state_t *out)
{
    if (s_run == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    esp_err_t err = run(NULL, caps, false, true, false, &s_query_res);
    xSemaphoreGiveRecursive(s_run);
    if (out) {
        speaker_ctl_get_state(out);
    }
    return err;
}

void spk_ctl_get_state_of(const spk_driver_t *drv, spk_state_t *out)
{
    memset(out, 0, sizeof(*out));
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_selected) {
        *out = s_state;
        if (drv != s_state_drv) {
            out->valid &= SPK_CAP_BIT(SPK_CAP_MODEL);   /* the values are another driver's */
            memset(out->note, 0, sizeof(out->note));
        }
    }
    xSemaphoreGive(s_lock);
}

void speaker_ctl_get_state(spk_state_t *out)
{
    const spk_driver_t *drv = NULL;
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        drv = s_drv;
        xSemaphoreGive(s_lock);
    }
    spk_ctl_get_state_of(drv, out);
}

void speaker_ctl_describe(speaker_ctl_desc_t *out)
{
    memset(out, 0, sizeof(*out));
    out->driver = "";
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *d = s_selected ? s_drv : NULL;
    xSemaphoreGive(s_lock);
    if (d) {
        out->driver = d->name;
        out->eq_band_hz = d->eq_band_hz;
        out->eq_bands = d->eq_bands;
    }
}

const char *speaker_ctl_value_name(spk_cap_t cap, int v)
{
    if (s_lock == NULL) {
        return NULL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *d = s_selected ? s_drv : NULL;
    xSemaphoreGive(s_lock);
    return d && d->value_name ? d->value_name(cap, v) : NULL;
}

static void spk_status(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    spk_ctl_counters_t c;
    spk_ctl_counters(&c);
    snprintf(buf, len, "spk=%s spk_opens=%" PRIu32 " spk_frames=%" PRIu32 " spk_drv=%s",
             c.open ? "open" : "closed", c.opens, c.frames, c.drv);
}

esp_err_t speaker_ctl_init(void)
{
    if (s_lock != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_run = xSemaphoreCreateRecursiveMutex();
    s_evt = xEventGroupCreate();
    SemaphoreHandle_t lock = xSemaphoreCreateMutex();
    if (s_run == NULL || s_evt == NULL || lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t ta = { .callback = idle_timer_cb, .name = "spk_idle" };
    esp_err_t err = esp_timer_create(&ta, &s_idle_timer);
    if (err != ESP_OK) {
        return err;
    }
    s_lock = lock;   /* last: speaker_ctl_link_event() tests it */
    err = spk_console_register();
    if (err == ESP_OK) {
        err = cfg_status_register(spk_status, NULL);
    }
    return err;
}
