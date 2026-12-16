/*
 * Stand-in link (CONFIG_BT_SOURCE_STANDIN, development images): with no
 * link up, an LDAC 96 kHz link is played through the same state machine
 * steps without the stack, its packets counted instead of sent.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <string.h>

#include "esp_a2dp_api.h"
#include "esp_log.h"

#include "bt_source_int.h"

static const char *TAG = "bt_source";

/*
 * Stand-in link (bt_source_standin()). It takes the place of a link the
 * bridge opened, in the same order: negotiated configuration and audio MTU,
 * bts_open_encoder() (codec event, rate request answered), radio facts; the
 * stream starts and stops with bts.want_stream as on a link, through the same
 * bts_prepare_encoder_for_stream() and bts_start_stream_task(), and the state
 * events (STREAMING, then the state after a link loss) are the ones a link
 * gives. Nothing goes to the stack: no page, no media command, no packet.
 */
volatile bool bts_standin_want;          /* switched on; the link comes up at the next moment between attempts */

/* What a typical LDAC sink accepts at the stand-in rate: its capability
 * lists every rate, mono, dual channel and stereo. false while the LDAC
 * endpoint does not list the rate. */
static bool standin_cfg(esp_a2d_mcc_t *cfg)
{
    const uint8_t sink[2] = { codec_rate_mask_to_ldac(CODEC_RATE_BITS_ALL), 0x07 };
    esp_a2d_mcc_t peer;
    codec_ldac_peer_mcc(sink, &peer);
    return codec_switch_cfg(&codec_ldac_ops, STANDIN_RATE_HZ, &peer, cfg) && codec_cfg_rate_usable(cfg, bts.rate);
}

/* Back to the state after a link loss: the stream stops, the encoder closes, connection attempts resume. */
void bts_standin_exit(const char *why)
{
    bts_close_encoder();
    bts.media = MEDIA_IDLE;
    bts.cfg_valid = false;
    bts.mtu = 0;
#if CONFIG_BT_SOURCE_LINK_POLICY
    portENTER_CRITICAL(&bts.lock);
    bts_lp.radio.valid = false;
    portEXIT_CRITICAL(&bts.lock);
#endif
    bts.backoff_ms = BACKOFF_MIN_MS;
    bts_schedule_retry(0);
    ESP_LOGI(TAG, "stand-in link down (%s); connection attempts resume", why);
    bts_update_state();
}

void bts_standin_enter(void)
{
    esp_a2d_mcc_t cfg;
    if (!standin_cfg(&cfg)) {
        bts_standin_want = false;
        ESP_LOGW(TAG, "stand-in not started: the LDAC endpoint does not list %u Hz", (unsigned)STANDIN_RATE_HZ);
        return;
    }
    bts.m = M_STANDIN;
    /* No speaker: nothing a policy learns from this stream may be stored
     * as a speaker's record (MSG_SINK_RECORD and the role record need it).
     * The next page or incoming link sets it again. */
    bts.peer_valid = false;
    bts.cfg_mcc = cfg;
    bts.cfg_valid = true;
    bts.mtu = STANDIN_MTU;
    bts.media = MEDIA_IDLE;
    bts.next_start_us = bts_now_us() + (int64_t)MEDIA_START_DELAY_MS * 1000;
    ESP_LOGI(TAG, "stand-in link up: no speaker, LDAC %u Hz, audio_mtu %u; packets are counted, not sent",
             (unsigned)STANDIN_RATE_HZ, STANDIN_MTU);
    bool unusable;
    if (!bts_open_encoder(&unusable)) {
        bts_standin_want = false;
        bts_standin_exit("no encoder");
        return;
    }
#if CONFIG_BT_SOURCE_LINK_POLICY
    bts_lp_radio_refresh();
    bts_lp.next_second_us = bts_now_us() + 1000000;
#endif
}

void bts_standin_tick(int64_t now)
{
#if CONFIG_BT_SOURCE_LINK_POLICY
    if (now >= bts_lp.next_second_us) {
        bts_lp.next_second_us = now + 1000000;
        bts_lp_radio_refresh();
    }
#endif
    if (bts.want_stream && bts.media == MEDIA_IDLE && bts.enc != NULL && now >= bts.next_start_us) {
        /* What on_audio_state() does when the speaker confirms a start. */
        ESP_LOGI(TAG, "stand-in: audio stream started");
        bts.media = MEDIA_STARTED;
        if (!bts_prepare_encoder_for_stream()) {
            bts_standin_want = false;
            bts_standin_exit("encoder unusable");
            return;
        }
        bts_start_stream_task();
    } else if (!bts.want_stream && bts.media == MEDIA_STARTED) {
        ESP_LOGI(TAG, "stand-in: audio stream suspended");
        bts_stop_stream_task();
        bts.media = MEDIA_IDLE;
        bts.next_start_us = now + (int64_t)MEDIA_START_DELAY_MS * 1000;
    }
    bts_follow_fpp(now);
}

esp_err_t bt_source_standin(bool on)
{
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Read outside the bt_source task: an early answer for the console; the task checks again. */
    if (on) {
        mstate_t st = bts.m;
        if (st == M_CONNECTED || st == M_DISCONNECTING) {
            return ESP_ERR_INVALID_STATE;
        }
        esp_a2d_mcc_t cfg;
        if (st != M_STANDIN && !standin_cfg(&cfg)) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    msg_t msg = { .type = MSG_STANDIN, .b = on };
    bts_post(&msg);
    return ESP_OK;
}

void bt_source_standin_info(bt_source_standin_info_t *out)
{
    out->wanted = bts_standin_want;
    out->running = STANDIN_ON();
    bt_stream_standin_counts(&out->packets, &out->octets);
}
