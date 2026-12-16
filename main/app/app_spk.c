/*
 * The status page's speaker section (CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL): what
 * the page shows of the speaker's own settings, and a worker that reads them
 * over the speaker's control channel and carries out the page's writes, so
 * the page's handlers never wait for the radio (web_ui.h, speaker_ctl.h).
 *
 * Refresh policy. Every query opens the control channel next to the audio
 * stream on the same radio link (a service lookup, the channel, one request
 * and its reply; the speaker component closes the channel again after its
 * idle time), so queries are few:
 *   - one FIRST_QUERY_S after the speaker link comes up, so the link's own
 *     set-up (role check, codec, remote control, stream start) is over
 *     first; that query also identifies the speaker and chooses its driver;
 *   - after a query that left the speaker not identified yet, or that got
 *     no reply before any value was read on the link, the next one after
 *     a short, growing delay, a few times per link (spk_next_query_s());
 *   - otherwise one every REFRESH_S;
 *   - none while no speaker is connected, and none for the rest of a link
 *     whose speaker has no driver;
 *   - a write reads the state back itself (speaker_ctl_set()), which is the
 *     refresh after a write: no extra query follows it. A setting whose
 *     write restarts the speaker ends as "restarting" without a read-back;
 *     that result is kept across the link going down and up again, and
 *     the first query of the new link reads the value.
 *
 * The worker is a short-lived task, created when a query is due within the
 * next LINGER_S (from the application task's periodic tick) or a write is
 * queued (from the page's handler); it waits for a query due within
 * LINGER_S and ends once nothing is left. A permanent task would keep its
 * control block in internal RAM for good. Its stack is in external RAM:
 * nothing on its path reads or writes flash. The speaker component keeps its
 * state in RAM, reads the speaker name from the settings' RAM copy, and
 * reaches the Bluetooth stack only by posting to the stack's own task, which
 * does any storing of pairing data itself; this file stores nothing.
 *
 * Memory: the work record and the state copies are in external RAM; the
 * lock is the only internal RAM, plus, while a worker exists, its task
 * control block.
 */

#include "sdkconfig.h"

#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL

#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_priv.h"
#include "speaker_ctl.h"
#include "spk_ident.h"
#include "web_ui.h"

/*
 * The speaker reports its battery level coarsely and it moves over hours of
 * playback, while volume and EQ change only through this page or the
 * speaker's own buttons. A refresh every ten minutes keeps the shown level
 * within about one of the speaker's own steps, at a negligible share of the
 * link's air time.
 */
#define REFRESH_S        600
#define FIRST_QUERY_S    20
#define RETRY_S          60       /* the worker could not be created */
#define LINGER_S         10       /* the application task's tick: a query due sooner is waited for */
#define POLL_MS          1000     /* while waiting: how soon a queued write is taken */
#define WORKER_STACK     4096
#define WORKER_PRIO      2
#define WORKER_CORE      1        /* the radio's core is left alone */

#define US(s) ((int64_t)(s) * 1000000)

/* web_json.h's capability numbers in the speaker component's. */
static const uint8_t k_cap[WEB_SPK_CAPS] = {
    [WEB_SPK_MODEL] = SPK_CAP_MODEL,         [WEB_SPK_FIRMWARE] = SPK_CAP_FIRMWARE,
    [WEB_SPK_BATTERY] = SPK_CAP_BATTERY,     [WEB_SPK_VOLUME] = SPK_CAP_VOLUME,
    [WEB_SPK_EQ_PRESET] = SPK_CAP_EQ_PRESET, [WEB_SPK_EQ_CURVE] = SPK_CAP_EQ_CURVE,
    [WEB_SPK_HQ_CODEC] = SPK_CAP_HQ_CODEC,   [WEB_SPK_FIRMWARE2] = SPK_CAP_FIRMWARE2,
    [WEB_SPK_NOISE_MODE] = SPK_CAP_NOISE_MODE,
};

_Static_assert(WEB_SPK_TEXT_MAX == SPK_VAL_TEXT_MAX && WEB_SPK_BANDS_MAX == SPK_VAL_LIST_MAX &&
                   WEB_SPK_CELLS_MAX == SPK_VAL_CELLS_MAX,
               "web_json.h sizes follow spk_cap.h");
_Static_assert(WEB_SPK_CAPS == 9, "k_cap lists every capability of the page");

/* Under s_mux. */
typedef struct {
    bool     link_up;
    uint32_t link_gen;          /* counts link-ups: a result belongs to the link it started on */
    int64_t  due_us;            /* the next query; 0 none */
    uint8_t  soon;              /* short delays given on this link (spk_next_query_s()) */
    bool     worker;            /* a worker task exists */
    bool     query_running;
    uint8_t  query;             /* web_spk_query_t of the last query on this link */
    int64_t  query_us;
    bool     write_queued, write_running;
    web_spk_req_t write;
    bool     has_last;          /* a write of the page on this link */
    uint8_t  last_cap;          /* WEB_SPK_* */
    uint8_t  last_res;          /* spk_set_result_t */
    const char *last_why;       /* the driver's reason for a blocked write; NULL none */
    int64_t  last_us;           /* its result, or its request while pending */
    int64_t  read_us[WEB_SPK_CAPS];   /* the last read that returned each capability; 0 none */
} spk_work_t;

EXT_RAM_BSS_ATTR static spk_work_t s_w;
EXT_RAM_BSS_ATTR static spk_state_t s_st_srv;   /* the server task's copy */
EXT_RAM_BSS_ATTR static spk_state_t s_st_wrk;   /* the worker's copy */
EXT_RAM_BSS_ATTR static bt_source_stats_t s_bt_wrk;   /* the worker's read of the link's address */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static void worker(void *arg);

/* s_w.worker was set by the caller. */
static bool start_worker(void)
{
    return xTaskCreatePinnedToCoreWithCaps(worker, "spk_web", WORKER_STACK, NULL, WORKER_PRIO, NULL, WORKER_CORE,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

/* --- Worker -------------------------------------------------------------------------------- */

static uint8_t query_result(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return WEB_SPK_Q_OK;
    case ESP_ERR_NOT_SUPPORTED: return WEB_SPK_Q_NO_DRIVER;
    case ESP_ERR_NOT_FINISHED: return WEB_SPK_Q_IDENTIFYING;
    case ESP_ERR_NOT_FOUND: return WEB_SPK_Q_NO_SERVICE;
    case ESP_ERR_TIMEOUT: return WEB_SPK_Q_TIMEOUT;
    case ESP_ERR_INVALID_STATE: return WEB_SPK_Q_NO_LINK;
    default: return WEB_SPK_Q_FAILED;
    }
}

static void run_query(uint32_t gen)
{
    /* Everything the page shows; the model comes from the identification. */
    const uint32_t caps = SPK_CAP_BIT(SPK_CAP_FIRMWARE) | SPK_CAP_BIT(SPK_CAP_FIRMWARE2) |
                          SPK_CAP_BIT(SPK_CAP_BATTERY) | SPK_CAP_BIT(SPK_CAP_VOLUME) |
                          SPK_CAP_BIT(SPK_CAP_EQ_PRESET) | SPK_CAP_BIT(SPK_CAP_EQ_CURVE) |
                          SPK_CAP_BIT(SPK_CAP_HQ_CODEC) | SPK_CAP_BIT(SPK_CAP_NOISE_MODE);
    const uint8_t q = query_result(speaker_ctl_query(caps, &s_st_wrk));
    const spk_query_outcome_t o = q == WEB_SPK_Q_OK          ? SPK_QUERY_OK
                                : q == WEB_SPK_Q_IDENTIFYING ? SPK_QUERY_IDENTIFYING
                                : q == WEB_SPK_Q_NO_DRIVER   ? SPK_QUERY_NO_CONTROL
                                                             : SPK_QUERY_FAILED;
    const int64_t now = esp_timer_get_time();
    bool same = false;
    portENTER_CRITICAL(&s_mux);
    s_w.query_running = false;
    if (gen == s_w.link_gen && s_w.link_up) {
        same = true;
        s_w.query = q;
        s_w.query_us = now;
        bool have_values = false;
        for (unsigned c = 0; c < WEB_SPK_CAPS; c++) {
            if (q == WEB_SPK_Q_OK && (s_st_wrk.valid & SPK_CAP_BIT(k_cap[c]))) {
                s_w.read_us[c] = now;
            }
            have_values = have_values || (c != WEB_SPK_MODEL && s_w.read_us[c] != 0);
        }
        /* A speaker without a driver has nothing to read: no further query on this link. One not
         * identified yet, or not answered yet, is asked again soon. */
        const uint32_t next_s = spk_next_query_s(o, have_values, &s_w.soon, REFRESH_S);
        s_w.due_us = next_s ? now + US(next_s) : 0;
    }
    portEXIT_CRITICAL(&s_mux);
    /* The list of known speakers notes whether a driver matched the speaker of this link. */
    if (same && (q == WEB_SPK_Q_OK || q == WEB_SPK_Q_NO_DRIVER)) {
        bt_source_get_stats(&s_bt_wrk, false);
        portENTER_CRITICAL(&s_mux);
        same = gen == s_w.link_gen && s_w.link_up;   /* the address read belongs to the queried link */
        portEXIT_CRITICAL(&s_mux);
        if (same && s_bt_wrk.peer_valid) {
            app_known_control(s_bt_wrk.peer_addr, q == WEB_SPK_Q_OK);
        }
    }
}

static void run_write(const web_spk_req_t *w, uint32_t gen)
{
    spk_setval_t v = { .n = w->n <= SPK_VAL_LIST_MAX ? w->n : SPK_VAL_LIST_MAX };
    memcpy(v.v, w->v, v.n * sizeof(v.v[0]));
    const spk_set_result_t r = speaker_ctl_set((spk_cap_t)k_cap[w->cap], &v);
    const char *why = speaker_ctl_set_reason();
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    s_w.write_running = false;
    /* A restart drops the link while the write runs: its result belongs to the next link too. */
    if (gen == s_w.link_gen || r == SPK_SET_RESTARTING) {
        s_w.has_last = true;
        s_w.last_cap = w->cap;
        s_w.last_res = (uint8_t)r;
        s_w.last_why = r == SPK_SET_BLOCKED ? why : NULL;
        s_w.last_us = now;
        if (r == SPK_SET_CONFIRMED || r == SPK_SET_REFUSED) {
            s_w.read_us[w->cap] = now;   /* the read-back returned it */
        }
    }
    portEXIT_CRITICAL(&s_mux);
}

/* Takes the queued write first, then a due query; waits for a query due within LINGER_S; ends when
 * neither is left. */
static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        enum { NONE, WRITE, QUERY, WAIT } job = NONE;
        web_spk_req_t w = { 0 };
        const int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&s_mux);
        const uint32_t gen = s_w.link_gen;
        if (s_w.write_queued) {
            w = s_w.write;
            s_w.write_queued = false;
            s_w.write_running = true;
            job = WRITE;
        } else if (s_w.link_up && s_w.due_us != 0 && now >= s_w.due_us) {
            s_w.due_us = 0;
            s_w.query_running = true;
            job = QUERY;
        } else if (s_w.link_up && s_w.due_us != 0 && s_w.due_us - now <= US(LINGER_S)) {
            job = WAIT;
        } else {
            s_w.worker = false;
        }
        const int64_t wait_us = job == WAIT ? s_w.due_us - now : 0;
        portEXIT_CRITICAL(&s_mux);
        if (job == WRITE) {
            run_write(&w, gen);
        } else if (job == QUERY) {
            run_query(gen);
        } else if (job == WAIT) {
            const int64_t ms = wait_us / 1000 + 1;
            vTaskDelay(pdMS_TO_TICKS(ms < POLL_MS ? ms : POLL_MS));
        } else {
            break;
        }
    }
    vTaskDeleteWithCaps(NULL);
}

/* --- Application task and Bluetooth events -------------------------------------------------- */

void app_spk_link(bool up)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    if (up != s_w.link_up) {
        /* What was read belongs to the speaker of the previous link. */
        s_w.link_gen++;
        s_w.link_up = up;
        s_w.due_us = up ? now + US(FIRST_QUERY_S) : 0;
        s_w.soon = 0;
        s_w.query = WEB_SPK_Q_NONE;
        s_w.query_us = 0;
        s_w.write_queued = false;   /* not sent yet: dropped with its speaker */
        if (s_w.write_running || s_w.last_res != SPK_SET_RESTARTING) {
            s_w.has_last = false;   /* a restart's result stays until the next write */
        }
        memset(s_w.read_us, 0, sizeof(s_w.read_us));
    }
    portEXIT_CRITICAL(&s_mux);
}

void app_spk_tick(void)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    const bool start = s_w.link_up && s_w.due_us != 0 && s_w.due_us - now <= US(LINGER_S) && !s_w.worker;
    if (start) {
        s_w.worker = true;
    }
    portEXIT_CRITICAL(&s_mux);
    if (start && !start_worker()) {
        portENTER_CRITICAL(&s_mux);
        s_w.worker = false;
        s_w.due_us = now + US(RETRY_S);
        portEXIT_CRITICAL(&s_mux);
    }
}

/* --- The page (server task) ---------------------------------------------------------------- */

static uint32_t age_s(int64_t now, int64_t t)
{
    return t <= 0 ? WEB_SPK_AGE_NONE : now <= t ? 0 : (uint32_t)((now - t) / 1000000);
}

static void copy_value(web_spk_value_t *wv, unsigned c, const spk_value_t *sv)
{
    switch (c) {
    case WEB_SPK_MODEL:
    case WEB_SPK_FIRMWARE:
    case WEB_SPK_FIRMWARE2:
        if (sv->kind == SPK_VAL_TEXT) {
            memcpy(wv->text, sv->text, sizeof(wv->text));
            wv->text[sizeof(wv->text) - 1] = '\0';
            wv->valid = true;
        }
        break;
    case WEB_SPK_BATTERY:
        if (sv->kind == SPK_VAL_CELLS) {
            wv->n_cells = sv->n <= WEB_SPK_CELLS_MAX ? sv->n : WEB_SPK_CELLS_MAX;
            for (unsigned i = 0; i < wv->n_cells; i++) {
                const spk_battery_cell_t *e = &sv->cells[i];
                wv->cells[i].name = spk_cell_name((spk_cell_t)e->cell);
                wv->cells[i].percent = e->percent;
                wv->cells[i].charging = e->charging == SPK_CHG_YES ? 1 : e->charging == SPK_CHG_NO ? 0 : -1;
            }
            wv->valid = wv->n_cells > 0;
        }
        break;
    case WEB_SPK_EQ_CURVE:
        if (sv->kind == SPK_VAL_LIST) {
            wv->n = sv->n <= WEB_SPK_BANDS_MAX ? sv->n : WEB_SPK_BANDS_MAX;
            memcpy(wv->list, sv->list, wv->n * sizeof(wv->list[0]));
            wv->valid = true;
        }
        break;
    default:
        if (sv->kind == SPK_VAL_INT) {
            wv->v = sv->i.v;
            wv->has_range = sv->i.min < sv->i.max;
            wv->min = sv->i.min;
            wv->max = sv->i.max;
            wv->name = speaker_ctl_value_name((spk_cap_t)k_cap[c], sv->i.v);
            wv->valid = true;
        }
        break;
    }
}

static void copy_setting(web_spk_setting_t *ws, const spk_setting_t *s)
{
    ws->restarts = (s->flags & SPK_SET_F_RESTARTS) != 0;
    ws->kind = s->kind == SPK_SET_KIND_INT      ? WEB_SPK_KIND_INT
             : s->kind == SPK_SET_KIND_CHOICE   ? WEB_SPK_KIND_CHOICE
             : s->kind == SPK_SET_KIND_BANDS    ? WEB_SPK_KIND_BANDS
                                                : WEB_SPK_KIND_NONE;
    ws->min = s->min;
    ws->max = s->max;
    ws->step = s->step;
    ws->unit = s->unit;
    ws->n_choices = s->choices != NULL ? (s->n_choices <= WEB_SPK_CHOICES_MAX ? s->n_choices : WEB_SPK_CHOICES_MAX) : 0;
    for (unsigned i = 0; i < ws->n_choices; i++) {
        ws->choices[i].id = s->choices[i].id;
        ws->choices[i].name = s->choices[i].name;
    }
    ws->n_bands = s->band_hz != NULL && s->n_bands <= WEB_SPK_BANDS_MAX ? s->n_bands : 0;
    for (unsigned i = 0; i < ws->n_bands; i++) {
        ws->band_hz[i] = s->band_hz[i];
    }
    /* A description the page cannot render whole is not offered at all. */
    if ((ws->kind == WEB_SPK_KIND_CHOICE && (s->choices == NULL || s->n_choices > WEB_SPK_CHOICES_MAX)) ||
        (ws->kind == WEB_SPK_KIND_BANDS && ws->n_bands == 0)) {
        ws->kind = WEB_SPK_KIND_NONE;
    }
}

void app_spk_collect(web_spkctl_t *s)
{
    speaker_ctl_get_state(&s_st_srv);
    speaker_ctl_desc_t d;
    speaker_ctl_describe(&d);
    s->compiled = true;
#if CONFIG_SPEAKER_CTL_WRITE
    s->writes = true;
#endif
    s->driver = d.driver;
    s->refresh_s = REFRESH_S;
    for (unsigned c = 0; c < WEB_SPK_CAPS; c++) {
        if (s_st_srv.valid & SPK_CAP_BIT(k_cap[c])) {
            copy_value(&s->cap[c], c, &s_st_srv.v[k_cap[c]]);
        }
        const spk_setting_t *st = speaker_ctl_setting((spk_cap_t)k_cap[c]);
        if (st != NULL) {
            copy_setting(&s->set[c], st);
            if (s->cap[c].valid && s->cap[c].name == NULL && st->kind == SPK_SET_KIND_CHOICE) {
                s->cap[c].name = spk_setting_choice_name(st, s->cap[c].v);
            }
        }
    }
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    s->link_up = s_w.link_up;
    s->query = s_w.query;
    s->query_running = s_w.query_running;
    s->query_age_s = age_s(now, s_w.query_us);
    for (unsigned c = 0; c < WEB_SPK_CAPS; c++) {
        s->cap[c].age_s = age_s(now, s_w.read_us[c]);
    }
    s->has_last = s_w.has_last;
    s->last_cap = s_w.last_cap;
    s->last_pending = s_w.write_queued || s_w.write_running;
    const uint8_t res = s_w.last_res;
    s->last_reason = s_w.last_why;
    s->last_age_s = age_s(now, s_w.last_us);
    portEXIT_CRITICAL(&s_mux);
    s->last_result = spk_set_result_name((spk_set_result_t)res);
}

/* r was checked against the driver's description by the page's handler. */
web_spk_submit_t app_spk_submit(const web_spk_req_t *r)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    if (s_w.write_queued || s_w.write_running) {
        portEXIT_CRITICAL(&s_mux);
        return WEB_SPK_BUSY;
    }
    s_w.write = *r;
    s_w.write_queued = true;
    s_w.has_last = true;
    s_w.last_cap = r->cap;
    s_w.last_us = now;
    const bool start = !s_w.worker;
    if (start) {
        s_w.worker = true;
    }
    portEXIT_CRITICAL(&s_mux);
    if (start && !start_worker()) {
        portENTER_CRITICAL(&s_mux);
        s_w.worker = false;
        s_w.write_queued = false;
        s_w.has_last = false;
        portEXIT_CRITICAL(&s_mux);
        return WEB_SPK_NO_WORKER;
    }
    return WEB_SPK_ACCEPTED;
}

#endif
