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
 *     requests and wait for the replies.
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
#include "spk_link.h"
#include "spk_registry.h"
#include "spk_sdp.h"
#include "spk_set.h"
#include "spk_util.h"

static const char *TAG = "spk";

#define CLOSE_TIMEOUT_MS  10000   /* reply, echo and recheck times are in spk_set.h */

#define EVT_CLOSE  BIT0
#define EVT_FRAME  BIT1

typedef struct {
    spk_rx_t rx;
    uint8_t frame[SPK_FRAME_MAX];
    const spk_driver_t *drv;          /* cuts and decodes; NULL: chunks go to the capture unframed */
    const spk_request_t *pending;     /* request whose reply (or a write's echo) is awaited */
    bool pending_done;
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
static bool s_have_id;                /* the service listing succeeded for this link */
static const spk_driver_t *s_drv;     /* chosen driver; NULL: no control */
static const spk_match_t *s_rule;
EXT_RAM_BSS_ATTR static spk_identity_t s_id;
EXT_RAM_BSS_ATTR static spk_state_t s_state;
static const spk_driver_t *s_state_drv;   /* the driver whose replies the values of s_state are from */

/* Under s_run. */
EXT_RAM_BSS_ATTR static bt_source_stats_t s_bt;
EXT_RAM_BSS_ATTR static char s_cfg_name[CFG_SPEAKER_NAME_MAX];
EXT_RAM_BSS_ATTR static spk_identity_t s_id_work;
EXT_RAM_BSS_ATTR static spk_ctl_result_t s_query_res;
#if SPK_DIAG
EXT_RAM_BSS_ATTR static char s_tx_hex[SPK_TX_MAX * 3 + 1];   /* the frame sent, for the console */
#endif

/*
 * Under s_lock: the session now decodes with drv. Values decoded by
 * another driver are dropped (the model, from the identification, stays):
 * they would otherwise be shown with drv's labels and band frequencies.
 */
static void state_follow(const spk_driver_t *drv)
{
    if (drv == s_state_drv) {
        return;
    }
    const spk_value_t model = s_state.v[SPK_CAP_MODEL];
    const uint32_t model_bit = s_state.valid & SPK_CAP_BIT(SPK_CAP_MODEL);
    memset(s_state.v, 0, sizeof(s_state.v));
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
    if (s_sess) {
        spk_rx_reset(&s_sess->rx);
    }
    xSemaphoreGive(s_lock);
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
            if (r == SPK_PARSE_OK) {
                ss->drv->decode(&f, &s_state);
            }
            if (ss->pending && (r == SPK_PARSE_OK || r == SPK_PARSE_BAD_CSUM) &&
                ss->drv->is_reply(ss->pending, &f)) {
                ss->pending_done = true;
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

/* Runs the service listing once per link, then the registry. */
static esp_err_t identify(const uint8_t addr[6])
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool done = s_have_id;
    xSemaphoreGive(s_lock);
    if (done) {
        return ESP_OK;
    }
    spk_identity_t *id = &s_id_work;
    memset(id, 0, sizeof(*id));
    cfg_get_speaker_name(s_cfg_name);
    size_t nl = strnlen(s_cfg_name, sizeof(id->name) - 1);   /* a longer name is cut; prefixes still match */
    memcpy(id->name, s_cfg_name, nl);
    id->name[nl] = '\0';
    esp_err_t err = spk_sdp_identify(addr, id);
    const spk_match_t *rule = NULL;
    const spk_driver_t *drv = spk_registry_match(spk_drivers, spk_drivers_n, id, &rule);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_id = *id;
    s_drv = drv;
    s_rule = rule;
    s_selected = true;
    s_have_id = err == ESP_OK;   /* a failed listing is repeated by the next query */
    memset(&s_state, 0, sizeof(s_state));
    s_state_drv = drv;
    spk_link_caps(drv, &s_state.supported, &s_state.settable);
    if (rule && rule->model) {
        s_state.v[SPK_CAP_MODEL].kind = SPK_VAL_TEXT;
        snprintf(s_state.v[SPK_CAP_MODEL].text, sizeof(s_state.v[SPK_CAP_MODEL].text), "%s", rule->model);
        s_state.valid |= SPK_CAP_BIT(SPK_CAP_MODEL);
        s_state.supported |= SPK_CAP_BIT(SPK_CAP_MODEL);
    }
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "speaker identified: %s%s", drv ? drv->name : "no control",
             err == ESP_OK ? "" : " (service listing failed)");
    return err;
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
        return ESP_OK;
    }

    spk_locator_t loc = { .service_uuid_be = drv ? drv->service_uuid_be : NULL };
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
    spk_session_t *sess = heap_caps_calloc(1, sizeof(*sess), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (sess == NULL) {
        sess = heap_caps_calloc(1, sizeof(*sess), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (sess == NULL) {
        return ESP_ERR_NO_MEM;
    }
    sess->drv = drv;
    spk_rx_reset(&sess->rx);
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
    s_sess->pending = rq;
    s_sess->pending_done = false;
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

static esp_err_t run(const spk_ctl_opts_t *o, uint32_t caps, bool diagnostic, bool send, spk_ctl_result_t *res)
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
    identify(addr);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *drv = o->force_drv ? o->force_drv : s_drv;
    xSemaphoreGive(s_lock);
    res->drv = drv;
    if (drv == NULL && (send || !o->have_loc)) {
        return ESP_ERR_NOT_SUPPORTED;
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
        for (unsigned i = 0; i < res->n; i++) {
            res->err[i] = request(res->rq[i], NULL, SPK_SET_REPLY_MS, NULL);
            any = any || res->err[i] == ESP_OK;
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
    esp_err_t err = run(o, SPK_CAPS_ALL, diagnostic, send, res);
    xSemaphoreGiveRecursive(s_run);
    return err;
}

esp_err_t spk_ctl_identify(spk_identity_t *id, const spk_driver_t **drv, const spk_match_t **rule)
{
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    uint8_t addr[6];
    esp_err_t err = spk_ctl_peer(addr, NULL) ? identify(addr) : ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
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

static const spk_set_ops_t k_set_ops = {
    .request = set_request,
    .invalidate = set_invalidate,
    .compare = set_compare,
    .delay = set_delay,
    .codecs_change = set_codecs_change,
    .drop_channel = set_drop_channel,
};

static spk_set_result_t set_locked(spk_cap_t cap, const spk_setval_t *v)
{
    static const spk_ctl_opts_t k_none = { 0 };
    uint8_t addr[6];
    if (!spk_ctl_peer(addr, NULL)) {
        return SPK_SET_NO_LINK;
    }
    identify(addr);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *drv = s_drv;
    xSemaphoreGive(s_lock);
    const spk_request_t *row = spk_link_write_row(drv, cap);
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
    spk_set_result_t r = spk_set_sequence(&k_set_ops, row, rd, v);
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
    spk_set_result_t r = set_locked(cap, v);
    xSemaphoreGiveRecursive(s_run);
    ESP_LOGI(TAG, "set %s: %s", spk_cap_name(cap), spk_set_result_name(r));
    return r;
}

const spk_setting_t *speaker_ctl_setting(spk_cap_t cap)
{
    if (s_lock == NULL) {
        return NULL;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const spk_driver_t *d = s_selected ? s_drv : NULL;
    xSemaphoreGive(s_lock);
    const spk_request_t *row = spk_link_write_row(d, cap);
    return row ? row->setting : NULL;
}

/* --- Public interface ------------------------------------------------------------------------ */

void speaker_ctl_link_event(bool up)
{
    if (s_lock == NULL) {
        return;
    }
    if (!up) {
        /* Another speaker may connect next: identify again at the next query. */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_selected = false;
        s_have_id = false;
        s_drv = NULL;
        s_rule = NULL;
        xSemaphoreGive(s_lock);
    }
}

esp_err_t speaker_ctl_query(uint32_t caps, spk_state_t *out)
{
    if (s_run == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(s_run, portMAX_DELAY);
    esp_err_t err = run(NULL, caps, false, true, &s_query_res);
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
