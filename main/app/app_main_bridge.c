/*
 * Bridge application: a Sendspin player on Wi-Fi (Music Assistant) that plays
 * through a Bluetooth speaker over A2DP with LDAC, aptX HD, aptX, AAC or SBC,
 * chosen by the codec preference (auto ranks LDAC first, SBC last).
 *
 * Start-up order: NVS, default event loop, settings, update side, Wi-Fi
 * station and set-up access point, serial console, PCM pipe, Bluetooth
 * source, status page, Sendspin player, application task.
 *
 * The application task (core 0, low priority) owns the glue between the
 * settings and bt_source (speaker and codec changes apply at once; an
 * address found by searching for the speaker's name is stored), owns the
 * PCM pipe and its format, runs the status page's setting changes and
 * prints the statistics lines.
 *
 * Audio format and sampling rate: app_offer.c.
 *
 * Statistics lines: app_stats.c.
 *
 * Console commands: the measurement switches of "aac" in development
 * images (CONFIG_BRIDGE_DEV_COMMANDS) here; "bt", "modem" and the other
 * commands of the application in app_console.c.
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "app_coex.h"
#include "app_layout.h"
#include "app_priv.h"
#include "ota_app.h"
#include "ota_dev.h"
#include "app_log.h"
#if CONFIG_NETCON
#include "netcon.h"
#endif
#include "panic_note.h"
#include "audio_pipe.h"
#include "bt_source.h"
#include "bt_source_diag.h"
#include "cfg_ap.h"
#include "cfg_console.h"
#include "cfg_settings.h"
#include "board_modem.h"
#include "cfg_wifi.h"
#include "codec.h"
#include "codec_offer.h"
#include "mem_report.h"
#include "sendspin_player.h"
#include "sprof.h"
#include "heap_low.h"
#include "web_ui.h"
#if CONFIG_SPEAKER_CTL
#include "speaker_ctl.h"
#endif

static const char *TAG = "bridge";

#define STATS_PERIOD_MS  10000
#define TASKS_EVERY      6        /* per-task CPU line every 6th statistics period */
/* The statistics lines need about 3 KB; the update steps this task runs
 * for ota_app (ota_set_host()) hash an image, about 3 KB deep, at the top
 * of the loop: 5 KB leave a margin over either. */
#define APP_TASK_STACK   5120

#if CONFIG_BRIDGE_WEB_UI
SemaphoreHandle_t app_pipe_lock;
static StaticSemaphore_t s_pipe_lock_buf;
#endif
QueueHandle_t app_q;

static void nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* The partition layout or NVS format changed: start with an empty store. */
        ESP_LOGW(TAG, "NVS unusable (%s), erasing", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void app_post(const app_msg_t *m)
{
    if (app_q == NULL || xQueueSend(app_q, m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "application queue full; message %d dropped", (int)m->id);
    }
}

bt_source_codec_pref_t app_codec_pref(cfg_codec_t c)
{
    switch (c) {
    case CFG_CODEC_APTX:
        return BT_SOURCE_CODEC_PREF_APTX;
    case CFG_CODEC_SBC:
        return BT_SOURCE_CODEC_PREF_SBC;
    case CFG_CODEC_APTXHD:
        return BT_SOURCE_CODEC_PREF_APTX_HD;
    case CFG_CODEC_LDAC:
        return BT_SOURCE_CODEC_PREF_LDAC;
    case CFG_CODEC_AAC:
        /* An image without AAC keeps the setting and uses the auto ranking. */
        return bt_source_has_aac() ? BT_SOURCE_CODEC_PREF_AAC : BT_SOURCE_CODEC_PREF_AUTO;
    default:
        return BT_SOURCE_CODEC_PREF_AUTO;
    }
}

/* --- LDAC settings --------------------------------------------------------------------------- */

static bt_source_ldac_quality_t ldac_quality(cfg_ldac_q_t q)
{
    switch (q) {
    case CFG_LDAC_Q_AUTO:
        return BT_SOURCE_LDAC_Q_AUTO;
    case CFG_LDAC_Q_HQ:
        return BT_SOURCE_LDAC_Q_HQ;
    case CFG_LDAC_Q_MQ:
        return BT_SOURCE_LDAC_Q_MQ;
    case CFG_LDAC_Q_SQ:
    default:
        return BT_SOURCE_LDAC_Q_SQ;
    }
}

/* Applies the stored LDAC quality; a build without LDAC keeps it stored only. */
static void apply_ldac_quality(void)
{
    esp_err_t err = bt_source_set_ldac_quality(ldac_quality(cfg_get_ldac_q()));
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "LDAC quality: %s", esp_err_to_name(err));
    }
}

/* Tells the console about LDAC in this build, logs once what a stored
 * setting means in a build without it, and applies the stored quality. */
static void ldac_setup(void)
{
    bool has = bt_source_has_ldac();
    cfg_console_set_ldac(has, has && !bt_source_log_signals() ? RATE_QUEUE_FULL_ONLY : NULL);
    if (!has && cfg_get_codec() == CFG_CODEC_LDAC) {
        ESP_LOGW(TAG, "codec ldac: LDAC is not in this build; using the aptxhd ranking");
    }
    apply_ldac_quality();
}

/* --- AAC settings ---------------------------------------------------------------------------- */

/* Applies the stored AAC bit rate; a build without AAC keeps it stored only. */
static void apply_aac_bitrate(void)
{
    esp_err_t err = bt_source_set_aac_bitrate(cfg_get_aac_br_kbps() * 1000u);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "AAC bit rate: %s", esp_err_to_name(err));
    }
}

#if CODEC_AAC_ENABLED && CONFIG_BRIDGE_DEV_COMMANDS
/*
 * Development images: measurement switches, not stored: `aac pkt auto|2dh5|3dh5|any` (the carrier of the
 * bit rate rule), `aac tables int|ext` (the encoder's shared tables) and
 * `aac mem default|in|out` (the encoder's working state: the chosen part
 * inside, all inside, all outside); for encoders opened from now on.
 */
static int aac_diag(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "pkt") == 0) {
        for (int i = 0; i < 4; i++) {
            if (strcmp(argv[2], app_aac_carriers[i]) == 0) {
                bt_source_set_aac_diag(i, -1);
                cfg_console_reply(true, "aac pkt %s (links planned from now on)", app_aac_carriers[i]);
                return 0;
            }
        }
    } else if (argc == 3 && strcmp(argv[1], "tables") == 0 &&
               (strcmp(argv[2], "int") == 0 || strcmp(argv[2], "ext") == 0)) {
        bt_source_set_aac_diag(-1, strcmp(argv[2], "int") == 0);
        cfg_console_reply(true, "aac tables %s (links planned from now on)", argv[2]);
        return 0;
    } else if (argc == 3 && strcmp(argv[1], "mem") == 0) {
        const uint32_t p = strcmp(argv[2], "default") == 0 ? codec_aac_w_place_default()
                         : strcmp(argv[2], "in") == 0      ? codec_aac_w_place_all()
                         : strcmp(argv[2], "out") == 0     ? 0u
                                                           : UINT32_MAX;
        if (p != UINT32_MAX) {
            codec_aac_set_w_place(p);
            cfg_console_reply(true, "aac mem %s (encoders opened from now on)", argv[2]);
            return 0;
        }
    } else if (argc == 2 && (strcmp(argv[1], "pkt") == 0 || strcmp(argv[1], "tables") == 0 ||
                             strcmp(argv[1], "mem") == 0)) {
        const uint32_t p = codec_aac_w_place();
        cfg_console_reply(true, "aac pkt %s, tables %s, mem %s (parts 0x%02x)", app_aac_carriers[codec_aac_carrier()],
                          codec_aac_tables_internal() ? "int" : "ext",
                          p == codec_aac_w_place_default() ? "default" : p == codec_aac_w_place_all() ? "in" : p == 0 ? "out" : "other",
                          (unsigned)p);
        return 0;
    }
    cfg_console_reply(false, "usage: aac pkt [auto|2dh5|3dh5|any] | aac tables [int|ext] | aac mem [default|in|out]");
    return 0;
}
#endif

static void aac_setup(void)
{
#if CODEC_AAC_ENABLED && CONFIG_BRIDGE_DEV_COMMANDS
    cfg_console_set_aac(true, aac_diag);
#elif CODEC_AAC_ENABLED
    cfg_console_set_aac(true, NULL);
#else
    cfg_console_set_aac(false, NULL);
    if (cfg_get_codec() == CFG_CODEC_AAC) {
        ESP_LOGW(TAG, "codec aac: AAC is not in this build; using the auto ranking");
    }
#endif
    apply_aac_bitrate();
}

/* Applies the stored SBC settings (channel mode, allocation, bitpool limit). */
static void apply_sbc(void)
{
    uint32_t v = cfg_get_sbc();
    esp_err_t err = bt_source_set_sbc_tune(CFG_SBC_MODE(v), CFG_SBC_SNR(v) != 0, CFG_SBC_BP(v));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SBC settings: %s", esp_err_to_name(err));
    }
}

/* --- Bluetooth events (bt_source task: short, non-blocking) ----------------------------- */

static const char *button_name(bt_source_button_t b)
{
    static const char *names[] = { "play", "pause", "stop", "next", "previous", "volume up", "volume down" };
    return (unsigned)b < sizeof(names) / sizeof(names[0]) ? names[b] : "?";
}

static void on_bt_event(const bt_source_event_t *evt, void *ctx)
{
    (void)ctx;
    sendspin_player_bt_event(evt);
    app_coex_bt_event(evt);
    switch (evt->id) {
    case BT_SOURCE_EVT_STATE:
        ESP_LOGI(TAG, "speaker link: %s", bt_source_state_name(evt->state));
#if CONFIG_NETCON
        netcon_set_streaming(evt->state == BT_SOURCE_STATE_STREAMING);
#endif
        cfg_ap_set_streaming(evt->state == BT_SOURCE_STATE_STREAMING);
        ota_set_streaming(evt->state == BT_SOURCE_STATE_STREAMING);
#if CONFIG_SPEAKER_CTL
        speaker_ctl_link_event(evt->state == BT_SOURCE_STATE_CONNECTED ||
                               evt->state == BT_SOURCE_STATE_STREAMING);
#endif
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
        app_spk_link(evt->state == BT_SOURCE_STATE_CONNECTED || evt->state == BT_SOURCE_STATE_STREAMING);
#endif
        if (evt->state != BT_SOURCE_STATE_CONNECTED && evt->state != BT_SOURCE_STATE_STREAMING) {
            app_msg_t m = { .id = APP_MSG_LINK_DOWN };
            app_post(&m);
        } else {
            app_msg_t m = { .id = APP_MSG_LINK_UP };   /* at each start and stop of the stream too: no write then */
            app_post(&m);
        }
        break;
    case BT_SOURCE_EVT_CODEC:
        ESP_LOGI(TAG, "codec %s %" PRIu32 " Hz %u-bit input mtu %u payload %u frames/packet %u (%" PRIu32
                      " us) bitpool %u",
                 bt_source_codec_name(evt->codec.codec), evt->codec.rate_hz, evt->codec.enc_bits,
                 evt->codec.audio_mtu, evt->codec.payload_max, evt->codec.frames_per_packet, evt->codec.packet_us,
                 evt->codec.sbc_bitpool);
        {
            /* The pipe's width and rate follow the link: handled in the application task. */
            app_msg_t m = { .id = APP_MSG_CODEC, .codec = evt->codec.codec, .rate_hz = evt->codec.rate_hz };
            app_post(&m);
        }
        break;
    case BT_SOURCE_EVT_RATE: {
        ESP_LOGI(TAG, "rate request %" PRIu32 " Hz: %s, link at %" PRIu32 " Hz", evt->rate.requested_hz,
                 evt->rate.ok ? "done" : "not reached", evt->rate.rate_hz);
        app_msg_t m = { .id = APP_MSG_RATE_RESULT };
        m.rate.requested_hz = evt->rate.requested_hz;
        m.rate.got_hz = evt->rate.rate_hz;
        m.rate.ok = evt->rate.ok;
        app_post(&m);
        break;
    }
    case BT_SOURCE_EVT_PEER_FOUND: {
        ESP_LOGI(TAG, "speaker found: %02x:%02x:%02x:%02x:%02x:%02x \"%s\"", evt->peer.addr[0], evt->peer.addr[1],
                 evt->peer.addr[2], evt->peer.addr[3], evt->peer.addr[4], evt->peer.addr[5], evt->peer.name);
        /* Stored by the application task: a flash write does not belong in
         * the Bluetooth task. */
        app_msg_t m = { .id = APP_MSG_PEER_FOUND };
        memcpy(m.addr, evt->peer.addr, 6);
        app_post(&m);
        break;
    }
    case BT_SOURCE_EVT_REMOTE_VOLUME:
        ESP_LOGI(TAG, "speaker volume %u %%", evt->volume);
        break;
    case BT_SOURCE_EVT_ABS_VOLUME:
        ESP_LOGI(TAG, "absolute volume %s", evt->abs_volume_supported ? "supported" : "not available");
        break;
    case BT_SOURCE_EVT_BUTTON:
        ESP_LOGI(TAG, "speaker button %s", button_name(evt->button));
        break;
    }
}

static void on_cfg_change(cfg_key_t key, void *ctx)
{
    (void)ctx;
    if (key == CFG_KEY_SPEAKER || key == CFG_KEY_CODEC || key == CFG_KEY_BT_AFH || key == CFG_KEY_BT_ROLE ||
        key == CFG_KEY_RATE || key == CFG_KEY_BITS || key == CFG_KEY_LDAC_Q || key == CFG_KEY_RATE_MAX ||
        key == CFG_KEY_RATE_MODE || key == CFG_KEY_AAC_BR || key == CFG_KEY_SBC || key == CFG_KEY_ALL) {
        app_msg_t m = { .id = APP_MSG_CFG, .key = key };
        app_post(&m);
    }
}

/* Applies the stored speaker target to bt_source: the address wins, the name
 * is searched for when there is no address; neither stops connecting. */
static void apply_speaker(void)
{
    uint8_t addr[6];
    char name[CFG_SPEAKER_NAME_MAX];
    bool have_addr = cfg_get_speaker_addr(addr);
    cfg_get_speaker_name(name);
    esp_err_t err = bt_source_set_target(have_addr ? addr : NULL, name[0] ? name : NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "speaker target: %s", esp_err_to_name(err));
    }
}

/* A Wi-Fi network trial has a step due (from the Wi-Fi event or timer task): its store writes
 * NVS, so it runs on this task. A full queue is retried by the trial's next timer tick. */
static void wifi_trial_kick(void)
{
    app_msg_t m = { .id = APP_MSG_WIFI_TRIAL };
    if (app_q != NULL) {
        (void)xQueueSend(app_q, &m, 0);
    }
}

/* --- Application task ------------------------------------------------------------------- */

/* Bluetooth hop set follows the Wi-Fi channel.
 *
 * The station's 20 MHz channel and the Bluetooth channels under it share
 * the air: while Bluetooth hops there it collides with the access point's
 * frames to this device and with every other station on that channel, and
 * both sides retransmit, which costs the audio link air time it does not
 * have to spare. The Wi-Fi channel plus a guard band is therefore marked
 * bad in the AFH host channel classification. The controller uses it for
 * the hop set when this device is piconet master (see bt_source's role
 * setting); as slave it is only a report to the speaker. The channel is
 * checked on every stats period, so a reconnect to another channel is
 * followed within one period; bt_source re-applies it on each connection. */
#define AFH_GUARD_MHZ 2
bool app_afh_auto = true;
uint8_t app_afh_chan;

static void afh_follow_wifi(bool force)
{
    if (!app_afh_auto) {
        return;
    }
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || ap.primary < 1 || ap.primary > 14) {
        return;
    }
    if (ap.primary == app_afh_chan && !force) {
        return;
    }
    int f = ap.primary == 14 ? 2484 : 2407 + 5 * ap.primary;
    int lo = f - 10 - AFH_GUARD_MHZ - 2402, hi = f + 10 + AFH_GUARD_MHZ - 2402;
    if (lo < 0) {
        lo = 0;
    }
    if (hi > 78) {
        hi = 78;
    }
    if (lo > hi) {
        return;
    }
    bt_source_link_cfg_t lc;
    bt_source_get_link_cfg(&lc);
    lc.afh_bad_first = (uint8_t)lo;
    lc.afh_bad_last = (uint8_t)hi;
    if (bt_source_set_link_cfg(&lc) == ESP_OK) {
        app_afh_chan = ap.primary;
        ESP_LOGI(TAG, "AFH: Wi-Fi channel %u, Bluetooth channels %d..%d marked bad", ap.primary, lo, hi);
    }
}

/* Applies the stored link settings (bt_afh, bt_role) to bt_source. */
static void apply_link_settings(void)
{
    bt_source_link_cfg_t lc;
    bt_source_get_link_cfg(&lc);
    lc.master = cfg_get_bt_master();
#if CONFIG_BT_SOURCE_LINK_POLICY
    /* bt_role ask: the role is asked for, the link is not dropped for it. */
    bt_source_set_role_reconnect(cfg_get_bt_role() == CFG_BT_ROLE_MASTER);
#endif
    app_afh_auto = cfg_get_bt_afh_auto();
    if (!app_afh_auto) {
        app_afh_chan = 0;
        lc.afh_bad_first = 1; /* none */
        lc.afh_bad_last = 0;
    }
    bt_source_set_link_cfg(&lc);
    afh_follow_wifi(true);
}

/* Wakes the application task for an update step (ota_set_host()). */
static bool ota_host_post(void)
{
    app_msg_t m = { .id = APP_MSG_OTA };
    return app_q != NULL && xQueueSend(app_q, &m, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void app_task(void *arg)
{
    (void)arg;
    TickType_t next = xTaskGetTickCount() + pdMS_TO_TICKS(STATS_PERIOD_MS);
    unsigned k = 0;
    app_stats_tasks_line();
    for (;;) {
        TickType_t now = xTaskGetTickCount();
        TickType_t wait = (TickType_t)(next - now) > pdMS_TO_TICKS(STATS_PERIOD_MS) ? 0 : next - now;
        app_msg_t m;
        if (xQueueReceive(app_q, &m, wait) == pdTRUE) {
            switch (m.id) {
            case APP_MSG_PEER_FOUND: {
                /* Keep the found address so later connections page it
                 * directly; the stored name stays as the fallback. */
                esp_err_t err = cfg_set_speaker_addr(m.addr);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "storing the speaker address: %s", esp_err_to_name(err));
                }
                break;
            }
            case APP_MSG_CFG:
                if (m.key == CFG_KEY_SPEAKER || m.key == CFG_KEY_ALL) {
                    apply_speaker();
                }
                if (m.key == CFG_KEY_CODEC || m.key == CFG_KEY_ALL) {
                    bt_source_set_codec_pref(app_codec_pref(cfg_get_codec()));
                }
                app_offer_on_cfg(m.key);
                if (m.key == CFG_KEY_BT_AFH || m.key == CFG_KEY_BT_ROLE || m.key == CFG_KEY_ALL) {
                    apply_link_settings();
                }
                if (m.key == CFG_KEY_LDAC_Q || m.key == CFG_KEY_ALL) {
                    apply_ldac_quality();
                }
                if (m.key == CFG_KEY_AAC_BR || m.key == CFG_KEY_ALL) {
                    apply_aac_bitrate();
                }
                if (m.key == CFG_KEY_SBC || m.key == CFG_KEY_ALL) {
                    apply_sbc();
                }
                break;
            case APP_MSG_STATS:
                app_stats_line();
                app_stats_tasks_line();
                break;
            case APP_MSG_WEB:
                web_ui_run_job();   /* writes NVS: this task's stack is internal */
                break;
            case APP_MSG_WIFI_TRIAL:
                wifi_trial_run();   /* stores the network when it is taken: NVS again */
                break;
            case APP_MSG_OTA:
                ota_host_run();     /* checks and selects the recovery image, restarts: flash, on this stack */
                break;
            case APP_MSG_CODEC:
                app_offer_on_codec(m.codec, m.rate_hz);
                app_known_codec(m.codec);
                break;
            case APP_MSG_LINK_UP:
                app_known_link_up();   /* may write NVS: this task's stack is internal */
                break;
            case APP_MSG_LINK_DOWN:
                app_offer_on_link_down();
                break;
            case APP_MSG_RATE_REQ:
                app_offer_on_rate_req(m.rate_hz);
                break;
            case APP_MSG_RATE_RESULT:
                app_offer_on_rate_result(m.rate.requested_hz, m.rate.got_hz, m.rate.ok);
                break;
            }
            continue;
        }
        next += pdMS_TO_TICKS(STATS_PERIOD_MS);
        afh_follow_wifi(false);
#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
        app_spk_tick();
#endif
        app_stats_line();
        if (++k % TASKS_EVERY == 0) {
            app_stats_tasks_line();
        }
    }
}

#if BRIDGE_BENCH_LDAC
void app_bench_ldac_register(void);  /* app_bench_ldac.c */
#endif
#if BRIDGE_BENCH_AAC
void app_bench_aac_register(void);   /* app_bench_aac.c */
#endif

/* --- Entry -------------------------------------------------------------------------------- */

void app_main(void)
{
    /* First: every task that logs from here on is decoupled from the console. */
    app_log_start();
    bt_source_log_tap_start(true);
    mem_report_boot_info();
    app_layout_report();
    mem_report_require_psram();
    mem_report_log("boot");
#if CONFIG_HEAP_WATCH
    heap_watch_start();
#endif

    nvs_init();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    /* An NVS failure leaves defaults in RAM; the device stays usable. */
    esp_err_t err = cfg_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "settings: %s", esp_err_to_name(err));
    }
    /* Update side (CONFIG_BRIDGE_OTA): restart-loop count, probation of a
     * fresh install, console command; empty otherwise. */
    err = ota_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota: %s", esp_err_to_name(err));
    }

    app_q = xQueueCreate(8, sizeof(app_msg_t));
#if CONFIG_BRIDGE_WEB_UI
    app_pipe_lock = xSemaphoreCreateMutexStatic(&s_pipe_lock_buf);
#endif
    ESP_ERROR_CHECK(app_q != NULL ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(cfg_on_change(on_cfg_change, NULL));

    /* An on-board modem is switched off before either radio starts. */
    board_modem_start();
#if CONFIG_BRIDGE_BOARD_LILYGO_T_A7670
    app_console_register_modem();
#endif
    ESP_ERROR_CHECK(wifi_start_sta());
    wifi_trial_set_kick(wifi_trial_kick);
    /* The set-up access point (cfg_ap.h), in images with soft-AP support:
     * up while no network is stored, so a module without a serial port is
     * set up over it. */
    err = cfg_ap_start();
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGE(TAG, "set-up access point: %s", esp_err_to_name(err));
    }
#if CONFIG_NETCON
    /* Development images only: the console over TCP, without a password;
     * not created at all while the setting netcon switches it off. */
    cfg_console_plan_t cp = cfg_console_plan_now();
    if (cp.netcon) {
        if (cp.netcon_kept) {
            ESP_LOGW(TAG, "network console kept on: the serial console is off and it is the only way in");
        }
        err = netcon_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "network console: %s", esp_err_to_name(err));
        }
    } else {
        ESP_LOGI(TAG, "network console off (setting netcon)");
    }
#endif

    app_console_register();
    ldac_setup();
    aac_setup();
    apply_sbc();
#if BRIDGE_BENCH_LDAC
    app_bench_ldac_register();
#endif
#if BRIDGE_BENCH_AAC
    app_bench_aac_register();
#endif
#if CONFIG_SPROF_SAMPLER
    sprof_register();
#endif
#if CONFIG_HEAP_WATCH
    heap_watch_register();
#endif
    ESP_ERROR_CHECK(cfg_console_start("bridge>"));
    panic_note_start();
    panic_watch_start();
    panic_watch_set_update_check(ota_busy);   /* no network remedy while an update job runs, on any task */
    ota_health_report(OTA_HEALTH_SERVICE);

    uint32_t ring_ms = cfg_get_ring_ms();
    uint32_t rate = cfg_get_rate();
    unsigned bits = app_offer_create_pipe(ring_ms, rate);
    /* The offer at the expected link, known once bt_source_init() has read the speaker's codec record. */
    static uint32_t first_offer[CODEC_OFFER_MAX];
    unsigned first_n = 0;

    /* Static: app_main returns, bt_source may keep the pointers. */
    static uint8_t addr[6];
    static char spk_name[CFG_SPEAKER_NAME_MAX];
    static char name[CFG_PLAYER_NAME_MAX];
    bool have_addr = cfg_get_speaker_addr(addr);
    cfg_get_speaker_name(spk_name);
    cfg_get_player_name(name);
    bt_source_config_t bc = BT_SOURCE_CONFIG_DEFAULT();
    bc.device_name = name;
    bc.target_addr = have_addr ? addr : NULL;
    bc.target_name = spk_name[0] ? spk_name : NULL;
    bc.codec_pref = app_codec_pref(cfg_get_codec());
    bc.event_cb = on_bt_event;
    bc.pipe = app_pipe;
    bc.base_rate_hz = rate;
    app_offer_ldac_config(&bc);
    apply_link_settings();
    ESP_ERROR_CHECK(bt_source_init(&bc));
    ota_health_report(OTA_HEALTH_BT);
    app_known_start();
    app_offer_after_bt_init(ring_ms, rate, bits, first_offer, &first_n);
#if CONFIG_SPEAKER_CTL
    /* Registers the console command only; the stack parts start at the first query. */
    err = speaker_ctl_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "speaker control: %s", esp_err_to_name(err));
    }
#endif

#if CONFIG_BRIDGE_WEB_UI
    /* The page's handlers join the Sendspin server whenever it starts. */
    err = web_ui_start(&app_web_ops);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "status page: %s", esp_err_to_name(err));
    }
#endif
    sendspin_player_config_t sc = SENDSPIN_PLAYER_CONFIG_DEFAULT();
    sc.pipe = app_pipe;
    sc.pipe_ms = ring_ms;
    sc.software_version = esp_app_get_description()->version;   /* the image's own version, as the page shows it */
    sc.offer = first_offer;
    sc.offer_n = first_n;
    ESP_ERROR_CHECK(sendspin_player_start(&sc));
    sendspin_player_set_rate_request_cb(app_offer_rate_request_cb, NULL);
    app_coex_start(app_pipe, ring_ms);
    mem_report_log("started");

    TaskHandle_t app_task_h = NULL;
    if (xTaskCreatePinnedToCore(app_task, "bridge", APP_TASK_STACK, NULL, 2, &app_task_h, 0) == pdPASS) {
        /* The update's flash steps run here from now on: no task of their own to create. */
        ota_set_host(app_task_h, ota_host_post);
    }
    ESP_LOGI(TAG, "bridge running (pipe %" PRIu32 " ms, %" PRIu32 " Hz, %u-bit); type 'help' for commands", ring_ms,
             rate, bits);
}
