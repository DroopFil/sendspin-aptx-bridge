/*
 * The bridge application's side of the status page (web_ui.h): what the
 * page shows, read on the server's task, and the speaker search and choice,
 * run on the application task (app_main_bridge.c). The speaker's own
 * settings are in app_spk.c.
 */

#include "sdkconfig.h"

#if CONFIG_BRIDGE_WEB_UI

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_coex.h"
#include "app_priv.h"
#include "audio_pipe.h"
#include "bt_source.h"
#include "bt_source_diag.h"
#include "cfg_settings.h"
#include "cfg_wifi.h"
#include "sendspin_player.h"
#include "web_ui.h"

/* Scratch of the page's reads, on the server's task: external RAM. */
EXT_RAM_BSS_ATTR static bt_source_stats_t s_web_bt;
EXT_RAM_BSS_ATTR static sendspin_player_stats_t s_web_ss;
EXT_RAM_BSS_ATTR static char s_web_spk[CFG_SPEAKER_NAME_MAX];
#if CONFIG_BRIDGE_WEB_UI_SEARCH
/* The application task's copy, for the comparison before the store (the
 * store itself is handed only the copies on that task's internal stack). */
EXT_RAM_BSS_ATTR static char s_web_spk_app[CFG_SPEAKER_NAME_MAX];
EXT_RAM_BSS_ATTR static cfg_known_list_t s_web_known;   /* the server task's copy */
#endif
EXT_RAM_BSS_ATTR static uint64_t s_web_idle[2];
EXT_RAM_BSS_ATTR static int64_t s_web_t;

/* Copies at most cap - 1 bytes without cutting a UTF-8 sequence. */
static void copy_utf8(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* On the server's task (external RAM stack): getters only. */
static void web_collect(web_state_t *s)
{
    cfg_get_player_name(s->name);
    snprintf(s->version, sizeof(s->version), "%s", esp_app_get_description()->version);
    const int64_t t = esp_timer_get_time();
    s->uptime_s = (uint64_t)(t / 1000000);

    wifi_link_info_t wl;
    wifi_get_link_info(&wl);
    s->wifi_up = wl.ready;
    s->rssi = wl.rssi;
    s->channel = wl.channel;

    bt_source_get_stats(&s_web_bt, false);
    const bt_source_stats_t *st = &s_web_bt;
    s->speaker_state = bt_source_state_name(st->state);
    cfg_get_speaker_name(s_web_spk);
    copy_utf8(s->speaker_name, sizeof(s->speaker_name), s_web_spk);
    const bool enc = st->codec != BT_SOURCE_CODEC_NONE;
    s->codec = enc ? bt_source_codec_name(st->codec) : "none";
    s->rate_hz = enc ? st->rate_hz : 0;
    s->bits = st->enc_bits;
    s->has_level = enc && st->ldac_level != 0xff;
    s->level = app_ldac_level_name(st->ldac_level);
    s->level_kbps = st->ldac_kbps;
    s->enc_us = enc ? st->win_enc_avg_us : 0;
    s->enc_max_us = enc ? st->win_enc_max_us : 0;
    s->enc_mem = enc && (st->pcm_psram || st->tables_flash || st->enc_split || st->ldac_mem != 0) ? app_enc_mem_name(st)
                                                                                                  : NULL;
    s->qfull = st->send_fail_full;
    s->late = st->late;
    s->resyncs = st->resyncs;

    sendspin_player_get_stats(&s_web_ss);
    s->stream = !s_web_ss.running ? "stopped" : !s_web_ss.connected ? "no server" : s_web_ss.streaming ? "playing"
                                                                                                        : "connected";

    audio_pipe_stats_t ps = { 0 };
    uint32_t rate = 0;
    if (xSemaphoreTake(app_pipe_lock, pdMS_TO_TICKS(20)) == pdTRUE) {
        if (app_pipe != NULL) {
            audio_pipe_get_stats(app_pipe, &ps, false);
            rate = audio_pipe_rate(app_pipe);
        }
        xSemaphoreGive(app_pipe_lock);
    }
    s->underruns = ps.underruns;
    s->underrun_ms = rate ? ps.underrun_frames * 1000u / rate : 0;

    /* Free processor time since the page's previous read (since start at the first). */
    for (int c = 0; c < 2; c++) {
        const uint64_t v = ulTaskGetIdleRunTimeCounterForCore(c);
        const int64_t dt = t - s_web_t;
        uint64_t pm = dt > 0 ? (v - s_web_idle[c]) * 1000u / (uint64_t)dt : 0;
        s->idle_permille[c] = pm > 1000u ? 1000u : (unsigned)pm;
        s_web_idle[c] = v;
    }
    s_web_t = t;
    s->idle_valid = true;

    const uint32_t icaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    s->heap_free = (uint32_t)heap_caps_get_free_size(icaps);
    s->heap_min = (uint32_t)heap_caps_get_minimum_free_size(icaps);

    s->pref_codec = cfg_codec_name(cfg_get_codec());
    s->pref_ldac_q = cfg_ldac_q_name(cfg_get_ldac_q());
    s->pref_rate_max = cfg_rate_max_name(cfg_get_rate_max());
    s->has_ldac = bt_source_has_ldac();
    s->has_aac = bt_source_has_aac();
}

static bool web_post_job(void)
{
    app_msg_t m = { .id = APP_MSG_WEB };
    return app_q != NULL && xQueueSend(app_q, &m, 0) == pdTRUE;
}

#if CONFIG_BRIDGE_WEB_UI_SEARCH
_Static_assert((int)WEB_CODEC_SBC == (int)BT_SOURCE_CODEC_SBC && (int)WEB_CODEC_APTX == (int)BT_SOURCE_CODEC_APTX &&
                   (int)WEB_CODEC_APTX_HD == (int)BT_SOURCE_CODEC_APTX_HD &&
                   (int)WEB_CODEC_LDAC == (int)BT_SOURCE_CODEC_LDAC && (int)WEB_CODEC_AAC == (int)BT_SOURCE_CODEC_AAC,
               "web_json.h codec numbers follow bt_source_codec_t");

/* On the server's task (external RAM stack): getters of what the components keep in RAM. */
static void web_collect_speaker(web_speaker_t *s)
{
    s->has_addr = cfg_get_speaker_addr(s->addr);
    cfg_get_speaker_name(s_web_spk);
    copy_utf8(s->name, sizeof(s->name), s_web_spk);
    s->bonded = s->has_addr && bt_source_bonded(s->addr);

    bt_source_get_stats(&s_web_bt, false);
    const bt_source_stats_t *st = &s_web_bt;
    s->state = bt_source_state_name(st->state);
    s->link_up = st->state == BT_SOURCE_STATE_CONNECTED || st->state == BT_SOURCE_STATE_STREAMING;
    if (s->link_up && st->peer_valid) {
        memcpy(s->link_addr, st->peer_addr, 6);
    }
    s->connects = st->connects;
    s->disconnects = st->disconnects;
    bt_source_pair_info_t pi;
    bt_source_get_pair_info(&pi);
    s->last_disc = pi.last_disc;
    s->pairing_window_s = pi.pairing_window_s;
    s->bonds = pi.bonds;
    s->role_setting = cfg_bt_role_name(cfg_get_bt_role());
    bt_source_link_info_t li;
    bt_source_get_link_info(&li);
    s->link_role = s->link_up ? li.role : 0xff;

    sendspin_player_get_stats(&s_web_ss);
    /* as the status line names it; the session's keys are never read here */
    s->sendspin = !s_web_ss.running ? "stopped" : !s_web_ss.connected ? "none" : s_web_ss.paired ? "paired" : "guest";
    s->guest_allowed = s_web_ss.guest;

    bt_source_peer_caps_t c;
    bt_source_get_peer_caps(&c);
    s->caps_known = c.addr[0] | c.addr[1] | c.addr[2] | c.addr[3] | c.addr[4] | c.addr[5];
    s->caps_stale = s->caps_known && !c.valid;
    memcpy(s->caps_addr, c.addr, 6);
    s->caps_rate_hz = c.rate_hz;
    s->probed = c.probed;
    s->has = c.has;
    memcpy(s->ldac_value, c.ldac_value, sizeof(s->ldac_value));
    memcpy(s->aac_value, c.aac_value, sizeof(s->aac_value));
    s->build = c.build;
    s->ldac_endpoint_sf = c.ldac_endpoint_sf;

    s->pref = cfg_codec_name(cfg_get_codec());
    bt_source_codec_t rank[WEB_CODEC_COUNT];
    s->n_rank = bt_source_pref_ranking(rank, WEB_CODEC_COUNT);
    for (unsigned i = 0; i < s->n_rank; i++) {
        s->ranking[i] = (uint8_t)rank[i];
    }
    s->in_use = (uint8_t)st->codec;
    s->rate_hz = st->rate_hz;
    s->bits = st->enc_bits;
}

static void web_collect_search(web_search_t *s)
{
    bt_source_disc_get(&s->list);
    s->has_target = cfg_get_speaker_addr(s->target);
    for (unsigned i = 0; i < s->list.n && i < BT_DISC_LIST_MAX; i++) {
        if (bt_source_bonded(s->list.dev[i].addr)) {
            s->bonded |= 1u << i;
        }
    }
}

_Static_assert(WEB_KNOWN_MAX == CFG_KNOWN_MAX && WEB_KNOWN_NAME_MAX == CFG_KNOWN_NAME_MAX &&
                   (int)WEB_KNOWN_CTL_MATCHED == (int)CFG_KNOWN_CTL_MATCHED &&
                   (int)WEB_KNOWN_CTL_NONE == (int)CFG_KNOWN_CTL_NONE,
               "web_json.h's known speakers follow cfg_known.h");

static void web_collect_known(web_known_list_t *k)
{
    app_known_get(&s_web_known);
    k->has_target = cfg_get_speaker_addr(k->target);
    bt_source_get_stats(&s_web_bt, false);
    k->state = bt_source_state_name(s_web_bt.state);
    k->link_up = (s_web_bt.state == BT_SOURCE_STATE_CONNECTED || s_web_bt.state == BT_SOURCE_STATE_STREAMING) &&
                 s_web_bt.peer_valid;
    if (k->link_up) {
        memcpy(k->link_addr, s_web_bt.peer_addr, 6);
    }
    k->n = s_web_known.n <= WEB_KNOWN_MAX ? s_web_known.n : WEB_KNOWN_MAX;
    for (unsigned i = 0; i < k->n; i++) {
        const cfg_known_t *e = &s_web_known.e[i];
        memcpy(k->e[i].addr, e->addr, 6);
        memcpy(k->e[i].name, e->name, sizeof(k->e[i].name));
        k->e[i].codec = e->codec;
        k->e[i].control = e->control;
        k->e[i].order = e->order;
    }
}

/* On the application task. */
static int web_search(bool force, char *msg, size_t cap)
{
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    if (st.state == BT_SOURCE_STATE_STREAMING && !force) {
        snprintf(msg, cap, "audio is streaming; a search disturbs playback (confirm to search anyway)");
        return 409;
    }
    esp_err_t err = bt_source_disc_start(force);
    if (err != ESP_OK) {
        snprintf(msg, cap, "search not started: %s", esp_err_to_name(err));
        return 503;
    }
    snprintf(msg, cap, "search started; it ends by itself in about ten seconds");
    return 202;
}

/*
 * A device of the last search or a known speaker becomes the target. The
 * console's "speaker" command stores the target through the same setter
 * (cfg_set_speaker). Nothing remembers the previous target for a way back:
 * if the new one does not answer, the bridge keeps trying it.
 */
static int web_choose(const uint8_t addr[6], char *msg, size_t cap)
{
    char name[BT_DISC_NAME_MAX], txt[CFG_BDADDR_STR_LEN];
    _Static_assert(BT_DISC_NAME_MAX >= CFG_KNOWN_NAME_MAX, "a known speaker's name fits");
    cfg_bdaddr_format(addr, txt);
    if (!bt_source_disc_find(addr, name, sizeof(name)) && !app_known_name(addr, name, sizeof(name))) {
        snprintf(msg, cap, "%s is neither a known speaker nor among the devices of the last search; search again",
                 txt);
        return 404;
    }
    if (!cfg_speaker_name_valid(name)) {
        name[0] = '\0';   /* a name the setting refuses is not stored; the address is the target */
    }
    uint8_t cur[6];
    const bool had = cfg_get_speaker_addr(cur);
    cfg_get_speaker_name(s_web_spk_app);
    if (had && memcmp(cur, addr, 6) == 0 && strcmp(s_web_spk_app, name) == 0) {
        snprintf(msg, cap, "%s is already the target speaker; nothing changed", txt);
        return 200;
    }
    esp_err_t err = cfg_set_speaker(addr, name);
    if (err != ESP_OK) {
        snprintf(msg, cap, "not stored: %s", esp_err_to_name(err));
        return err == ESP_ERR_INVALID_ARG ? 400 : 500;
    }
    snprintf(msg, cap, "target is now %s; connecting (a new pairing needs pairing mode; no automatic way back)", txt);
    return 200;
}
#endif

const web_ui_ops_t app_web_ops = {
    .collect = web_collect,
    .post_job = web_post_job,
#if CONFIG_BRIDGE_WEB_UI_SEARCH
    .collect_speaker = web_collect_speaker,
    .collect_search = web_collect_search,
    .collect_known = web_collect_known,
    .search = web_search,
    .choose = web_choose,
#endif
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
    .spk_collect = app_spk_collect,
    .spk_submit = app_spk_submit,
#endif
};

#endif
