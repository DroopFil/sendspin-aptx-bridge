/*
 * State and messages shared by the bridge application's files
 * (app_main_bridge.c and its parts); not an interface of the application.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_pipe.h"
#include "bt_source.h"
#include "cfg_known.h"
#include "cfg_settings.h"
#include "codec.h"
#include "codec_offer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "web_ui.h"

/* Messages to the application task. */
typedef enum {
    APP_MSG_PEER_FOUND,   /* .addr */
    APP_MSG_CFG,          /* .key */
    APP_MSG_STATS,        /* print statistics now */
    APP_MSG_CODEC,        /* .codec, .rate_hz: the speaker link negotiated a configuration */
    APP_MSG_LINK_UP,      /* the speaker link is established (app_known.c) */
    APP_MSG_LINK_DOWN,    /* the speaker link is gone */
    APP_MSG_RATE_REQ,     /* .rate_hz: the Sendspin player needs the link at this rate */
    APP_MSG_RATE_RESULT,  /* .rate: bt_source's answer to a rate request */
    APP_MSG_WEB,          /* a setting change from the status page (web_ui_run_job()) */
    APP_MSG_WIFI_TRIAL,   /* a step of a Wi-Fi network trial is due (wifi_trial_run()) */
    APP_MSG_OTA,          /* an update step waits for this task (ota_host_run()) */
} app_msg_id_t;

typedef struct {
    app_msg_id_t id;
    union {
        uint8_t addr[6];
        cfg_key_t key;
        struct {
            bt_source_codec_t codec;
            uint32_t rate_hz;
        };
        struct {
            uint32_t requested_hz;
            uint32_t got_hz;
            bool ok;
        } rate;
    };
} app_msg_t;

/* --- app_main_bridge.c ----------------------------------------------------------------------- */

/* The application task's queue of app_msg_t. */
extern QueueHandle_t app_q;

/* Posts a message to the application task; a full queue drops it with a warning. Any task. */
void app_post(const app_msg_t *m);

/* The codec preference setting as bt_source's preference. */
bt_source_codec_pref_t app_codec_pref(cfg_codec_t c);

/* Bluetooth hop set: true while it follows the Wi-Fi channel (setting
 * bt_afh); the Wi-Fi channel it was set for, 0 none. Application task and
 * the console's manual range. */
extern bool app_afh_auto;
extern uint8_t app_afh_chan;

/* Part of the console's answers when LDAC rate control has only the queue-full signal. */
#define RATE_QUEUE_FULL_ONLY "rate control: queue-full signal only"

#if CONFIG_BRIDGE_WEB_UI
/* The status page reads the pipe's counters on the server's task: a pipe
 * is freed only under this lock, so that read never meets a freed pipe. */
extern SemaphoreHandle_t app_pipe_lock;
#endif

/* --- app_offer.c: the offer and the PCM pipe --------------------------------------------- */

/* The pipe in force; replaced by the application task only. */
extern audio_pipe_t *app_pipe;

/* Start-up (app_main): the first pipe at the base rate, returns its width; the
 * LDAC endpoint's rates in bt_source's configuration; after bt_source_init(),
 * the offer at the expected link and the rates the Sendspin player starts with. */
unsigned app_offer_create_pipe(uint32_t ring_ms, uint32_t rate);
void app_offer_ldac_config(bt_source_config_t *bc);
void app_offer_after_bt_init(uint32_t ring_ms, uint32_t rate, unsigned bits, uint32_t *first_offer,
                             unsigned *first_n);

/* The application task's messages. */
void app_offer_on_cfg(cfg_key_t key);
void app_offer_on_codec(bt_source_codec_t codec, uint32_t rate_hz);
void app_offer_on_link_down(void);
void app_offer_on_rate_req(uint32_t rate_hz);
void app_offer_on_rate_result(uint32_t requested_hz, uint32_t got_hz, bool ok);

/* The Sendspin player's rate request callback (sendspin_player_set_rate_request_cb()). */
void app_offer_rate_request_cb(uint32_t rate_hz, void *ctx);

/* --- app_stats.c: statistics ------------------------------------------------------------- */

/* The STATS, LATE, BT, SS and CX lines; the TASKS and STACKS lines. Application task. */
void app_stats_line(void);
void app_stats_tasks_line(void);

/* The "bt" part of the console's status line (cfg_status_register()). */
void app_stats_bt_status(char *buf, size_t len, void *ctx);

/* Where the stream's working memory went ("int" when where it is meant to be). */
const char *app_enc_mem_name(const bt_source_stats_t *st);

#if CODEC_AAC_ENABLED
/* Names of codec_aac_carrier_t, by value (4 entries). */
extern const char *const app_aac_carriers[];
#endif

/* --- app_known.c: the speakers the bridge has had a link with (cfg_known.h) ----------------- */

/* Start-up, after cfg_init() and bt_source_init(): loads the list; on the
 * first start the current target becomes its first entry if it is bonded. */
void app_known_start(void);
/* Application task: the speaker link is established; stores the list when
 * an entry was added or the order changed. */
void app_known_link_up(void);
/* Application task: the link's codec (RAM only). */
void app_known_codec(bt_source_codec_t codec);
/* Any task: whether a speaker-control driver matched addr (RAM only). */
void app_known_control(const uint8_t addr[6], bool matched);
/* Any task: the stored name of a known speaker into name; false when addr is not listed. */
bool app_known_name(const uint8_t addr[6], char *name, size_t cap);
/* Any task: a copy of the list. */
void app_known_get(cfg_known_list_t *out);

#if CONFIG_BRIDGE_WEB_UI
/* --- app_web.c: the status page's handlers (web_ui_start()) ------------------------------ */

extern const web_ui_ops_t app_web_ops;
#endif

#if CONFIG_BRIDGE_WEB_UI_SPEAKER_CTL
/* --- app_spk.c: the status page's speaker section ------------------------------------------ */

/* From the Bluetooth event callback: the speaker link is up (connected or streaming). Short. */
void app_spk_link(bool up);
/* From the application task's periodic tick: starts the worker when a query is due. */
void app_spk_tick(void);
/* The page's operations (web_ui_ops_t.spk_collect, .spk_submit); server task, no radio wait. */
void app_spk_collect(web_spkctl_t *s);
web_spk_submit_t app_spk_submit(const web_spk_req_t *r);
#endif

/* --- app_console.c: the application's console commands ----------------------------------- */

/* Registers "bt", "probe", "sbctest", "fastaead" (as the image has them) and the "bt" status part. */
void app_console_register(void);
#if CONFIG_BRIDGE_BOARD_LILYGO_T_A7670
/* Registers "modem" and its status part (before Wi-Fi, so it leads the status line). */
void app_console_register_modem(void);
#endif
