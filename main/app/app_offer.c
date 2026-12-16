/*
 * The bridge application's offer to the Sendspin server and its PCM pipe,
 * kept in line with the settings and the speaker link by the application
 * task (app_main_bridge.c) through the app_offer_* functions of app_priv.h.
 *
 * Audio format: with "bits" 24 the pipe carries 24-bit samples as long as
 * the codec can use them: when the codec preference excludes aptX HD and
 * LDAC, or the speaker link negotiated another codec, the pipe is 16-bit
 * and Sendspin is asked for 16 bits, which saves Wi-Fi air time and
 * decoding for bits the codec would drop.
 *
 * Sampling rate: nothing on the device resamples, so the rates offered to
 * the Sendspin server are those the speaker link can run (codec_offer.h):
 * the "rate" setting (the base rate) on every link, and on an LDAC link
 * whose speaker has them also 88.2 and 96 kHz up to "rate_max" ("rate_mode"
 * fixed: one rate, the highest; follow: every rate, the link changes rate
 * with the stream). rate_max 48000 offers the base rate alone; the
 * default is 96000, and a link that cannot run more than 48 kHz is offered
 * the base rate alone whatever the setting. The LDAC endpoint lists the rates
 * the settings allow, and a new LDAC link starts at the rate the offer
 * will want, so a speaker with 96 kHz under rate_max 96000 starts at
 * 96 kHz. The pipe is allocated for the highest offered rate and runs at
 * the link's rate (retuned while empty). When the link runs a rate the
 * offer does not have, the link is asked for the offered one
 * (bt_source_request_rate()); a rate it cannot reach is withdrawn from the
 * offer until the next link. A change of the offer or the width builds a new
 * pipe and hands it to the Sendspin player (client restart: the running
 * stream ends, the server reconnects within seconds, and playback may have
 * to be started again) and to bt_source. A change of the base rate
 * reconnects the speaker link with endpoints at that rate (a few seconds
 * of silence).
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "app_coex.h"
#include "app_priv.h"
#include "audio_pipe.h"
#include "bt_source.h"
#include "cfg_settings.h"
#include "codec.h"
#include "codec_offer.h"
#include "mem_report.h"
#include "sendspin_player.h"

static const char *TAG = "bridge";

audio_pipe_t *app_pipe;
#if CONFIG_BRIDGE_WEB_UI
/* A pipe is freed only under app_pipe_lock (app_priv.h). */
#define PIPE_LOCK()   xSemaphoreTake(app_pipe_lock, portMAX_DELAY)
#define PIPE_UNLOCK() xSemaphoreGive(app_pipe_lock)
#else
#define PIPE_LOCK()   ((void)0)
#define PIPE_UNLOCK() ((void)0)
#endif
static uint32_t s_ring_ms;
static uint32_t s_pipe_alloc_hz;   /* rate the pipe's depth was allocated for */
/* Codec of the last negotiated configuration; NONE until the first one. */
static bt_source_codec_t s_link_codec = BT_SOURCE_CODEC_NONE;

/* The speaker link as the offer sees it, kept while the link is down so
 * that a speaker that drops and comes back with the same codec and rate
 * changes nothing. */
static codec_offer_link_t s_olink;
static bool s_link_up;
static codec_offer_t s_offer;              /* offer in force; n == 0 before the first */
static codec_rate_mask_t s_withdrawn;      /* rates a rate request on this link did not reach */
static uint32_t s_req_hz;                  /* rate request in progress; 0 none */
static bool s_req_player;                  /* ... the Sendspin player waits for its answer */
static uint32_t s_req_next_hz;             /* a player request behind it */
static uint32_t s_base_hz;                 /* the base rate bt_source was given */
static codec_offer_retry_t s_offer_retry;  /* the offer's own rate requests: wait for a link, bounded */

/* --- Audio format ------------------------------------------------------------------------ */

/* Sample width the pipe should have: 24 only while a codec that carries it
 * (aptX HD, LDAC) can be used. */
static codec_id_t codec_id_of(bt_source_codec_t c);

static unsigned wanted_bits(void)
{
    return codec_offer_wanted_bits(cfg_get_bits(), bt_source_pref_allows_24bit(app_codec_pref(cfg_get_codec())),
                                   s_link_codec != BT_SOURCE_CODEC_NONE, codec_id_of(s_link_codec));
}

static codec_id_t codec_id_of(bt_source_codec_t c)
{
    switch (c) {
    case BT_SOURCE_CODEC_APTX: return CODEC_ID_APTX;
    case BT_SOURCE_CODEC_APTX_HD: return CODEC_ID_APTX_HD;
    case BT_SOURCE_CODEC_LDAC: return CODEC_ID_LDAC;
#if CODEC_AAC_ENABLED
    case BT_SOURCE_CODEC_AAC: return CODEC_ID_AAC;
#endif
    case BT_SOURCE_CODEC_SBC:
    default: return CODEC_ID_SBC;
    }
}

/* Settings that shape the offer. */
static void offer_settings(codec_offer_settings_t *st, unsigned bits)
{
    st->base_rate = cfg_get_rate();
    st->rate_max = cfg_rate_max_hz(cfg_get_rate_max());
    st->follow = cfg_get_rate_mode() == CFG_RATE_MODE_FOLLOW;
    st->bits = bits;
    st->ldac_high_levels = cfg_get_ldac_q() != CFG_LDAC_Q_MQ;
}

/* The LDAC endpoint's rates and the rate a new LDAC link starts at, from the
 * settings. */
static void apply_ldac_endpoint(void)
{
    if (!bt_source_has_ldac()) {
        return;
    }
    codec_offer_settings_t st;
    offer_settings(&st, cfg_get_bits() == 24 ? 24 : 16);
    esp_err_t err = bt_source_set_ldac_rates(codec_rate_mask_to_ldac(codec_offer_ldac_endpoint_rates(&st)),
                                             codec_offer_initial_rate(&st));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LDAC endpoint rates: %s", esp_err_to_name(err));
    }
}

/* The speaker's LDAC rate bits from its codec record; 0: not known. */
static uint8_t peer_ldac_sf(void)
{
    bt_source_peer_caps_t c;
    bt_source_get_peer_caps(&c);
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    if (!c.valid || !(c.has & BT_SOURCE_CODEC_BIT(BT_SOURCE_CODEC_LDAC)) || !st.peer_valid ||
        memcmp(c.addr, st.peer_addr, 6) != 0) {
        return 0;
    }
    return c.ldac_value[0];
}

/* The rates of the speaker's AAC element this bridge can run; 0: none, or no AAC in the build. */
static codec_rate_mask_t aac_rates_of(const uint8_t v[6])
{
    codec_rate_mask_t m = 0;
#if CODEC_AAC_ENABLED
    if (codec_aac_peer_usable(v, CODEC_RATE_44K)) {
        m |= CODEC_RATE_BIT_44K;
    }
    if (codec_aac_peer_usable(v, CODEC_RATE_48K)) {
        m |= CODEC_RATE_BIT_48K;
    }
#else
    (void)v;
#endif
    return m;
}

/* The speaker's AAC rates from its codec record; 0: not known. */
static codec_rate_mask_t peer_aac_rates(void)
{
    bt_source_peer_caps_t c;
    bt_source_get_peer_caps(&c);
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    if (!c.valid || !(c.has & BT_SOURCE_CODEC_BIT(BT_SOURCE_CODEC_AAC)) || !st.peer_valid ||
        memcmp(c.addr, st.peer_addr, 6) != 0) {
        return 0;
    }
    return aac_rates_of(c.aac_value);
}

/*
 * Before the first link: the link the stored speaker is expected to make.
 * With LDAC preferred and the speaker's codec record showing LDAC, its LDAC
 * rates stand for the link, so the first offer is already the one that
 * link brings and the Sendspin client does not restart when it comes up
 * (a restart makes the server stop the stream). Otherwise nothing is known.
 */
static void expect_link(void)
{
    if (s_olink.up) {
        return;   /* a link was seen: it is kept while it is down */
    }
    memset(&s_olink, 0, sizeof(s_olink));
    s_olink.codec = CODEC_ID_SBC;
    uint8_t addr[6];
    bt_source_peer_caps_t c;
    if (!cfg_get_speaker_addr(addr)) {
        return;
    }
#if CODEC_AAC_ENABLED
    /* The same for AAC preferred and a record showing AAC: its rates stand for the link. */
    if (cfg_get_codec() == CFG_CODEC_AAC) {
        bt_source_get_peer_caps(&c);
        if (c.valid && (c.has & BT_SOURCE_CODEC_BIT(BT_SOURCE_CODEC_AAC)) && memcmp(c.addr, addr, 6) == 0) {
            s_olink.codec = CODEC_ID_AAC;
            s_olink.aac_peer_rates = aac_rates_of(c.aac_value);
        }
        return;
    }
#endif
    if (!bt_source_has_ldac() || cfg_get_codec() != CFG_CODEC_LDAC) {
        return;
    }
    bt_source_get_peer_caps(&c);
    if (c.valid && (c.has & BT_SOURCE_CODEC_BIT(BT_SOURCE_CODEC_LDAC)) && memcmp(c.addr, addr, 6) == 0) {
        s_olink.codec = CODEC_ID_LDAC;
        s_olink.ldac_peer_sf = c.ldac_value[0];
    }
}

/* Ask bt_source for a rate (application task); one request at a time. */
static void request_link_rate(uint32_t hz, bool for_player)
{
    if (s_req_hz != 0) {
        if (hz == s_req_hz) {
            s_req_player = s_req_player || for_player;
        } else if (for_player) {
            s_req_next_hz = hz;   /* asked once the one in progress has ended */
        }
        return;
    }
    s_req_hz = hz;
    s_req_player = for_player;
    ESP_LOGI(TAG, "asking the speaker link for %" PRIu32 " Hz%s", hz, for_player ? " (stream)" : " (offer)");
    if (bt_source_request_rate(hz) != ESP_OK) {
        s_req_hz = 0;
        codec_offer_retry_result(&s_offer_retry, false, 0);
        if (for_player) {
            sendspin_player_rate_result(hz, s_olink.rate_hz, false);
        }
    }
}

/*
 * Bring the offer and the pipe in line with the settings and the speaker
 * link (application task): a new pipe and offer when either changed, the
 * pipe retuned to the link's rate otherwise, and the link asked for an
 * offered rate when it runs one the offer does not have.
 */
static void apply_audio_format(void)
{
    expect_link();
    codec_offer_settings_t st;
    offer_settings(&st, wanted_bits());
    codec_offer_t o;
    codec_offer_build(&st, &s_olink, s_withdrawn, &o);
    const unsigned bits = o.bits;
    const uint32_t base = cfg_get_rate();
    const uint32_t link_hz = s_link_up ? s_olink.rate_hz : 0;
    codec_offer_pipe_t pp;
    codec_offer_pipe_plan(&o, link_hz, s_link_codec == BT_SOURCE_CODEC_LDAC, base, &pp);
    const uint32_t alloc_hz = pp.alloc_hz;
    const uint32_t pipe_hz = pp.pipe_hz;

    bool renew = app_pipe == NULL || !codec_offer_equal(&o, &s_offer) || audio_pipe_bits(app_pipe) != bits ||
                 s_pipe_alloc_hz < alloc_hz;
    if (renew) {
        char was[48], now[48];
        codec_offer_text(&s_offer, was, sizeof(was));
        codec_offer_text(&o, now, sizeof(now));
        audio_pipe_t *np = audio_pipe_create_fmt(AUDIO_PIPE_FRAMES_FROM_MS_AT(s_ring_ms, alloc_hz), alloc_hz, bits);
        if (np == NULL) {
            ESP_LOGE(TAG, "no memory for a %" PRIu32 " ms pipe at %" PRIu32 " Hz %u-bit; offer %s kept", s_ring_ms,
                     alloc_hz, bits, was);
            if (codec_offer_highest(&o) > CODEC_OFFER_RATE_LOW) {
                /* Refused rather than kept at a format the link does not run: the rates above 48 kHz go. */
                s_withdrawn |= (codec_rate_mask_t)(CODEC_RATE_BIT_88K | CODEC_RATE_BIT_96K);
                apply_audio_format();
            }
            return;
        }
        if (pipe_hz != alloc_hz && !audio_pipe_retune(np, pipe_hz, AUDIO_PIPE_FRAMES_FROM_MS_AT(s_ring_ms, pipe_hz))) {
            ESP_LOGW(TAG, "pipe at %" PRIu32 " Hz instead of %" PRIu32 " Hz", alloc_hz, pipe_hz);
        }
        ESP_LOGI(TAG, "offer %s -> %s, pipe %" PRIu32 " Hz (for %" PRIu32 " Hz) %u-bit, link %" PRIu32 " Hz",
                 s_offer.n ? was : "-", now, audio_pipe_rate(np), alloc_hz, bits, link_hz);
        /* One rate at the pipe's rate is what the player offers without a list:
         * passed as none, so the start-up offer and this one compare equal. */
        unsigned n = (o.n == 1 && o.rate[0] == audio_pipe_rate(np)) ? 0 : o.n;
        esp_err_t e1 = sendspin_player_set_offer(np, s_ring_ms, o.rate, n);
        esp_err_t e2 = bt_source_set_pipe(np);
        if (e1 != ESP_OK || e2 != ESP_OK) {
            /* One side may still use the old pipe: keep it rather than free it under its reader. */
            ESP_LOGE(TAG, "pipe handover: sendspin %s, bt_source %s; old pipe kept", esp_err_to_name(e1),
                     esp_err_to_name(e2));
            app_pipe = np;
            s_pipe_alloc_hz = alloc_hz;
            s_offer = o;
            app_coex_set_pipe(np, s_ring_ms);
            return;
        }
        app_coex_set_pipe(np, s_ring_ms);
        PIPE_LOCK();
        audio_pipe_destroy(app_pipe);
        app_pipe = np;
        PIPE_UNLOCK();
        s_pipe_alloc_hz = alloc_hz;
        s_offer = o;
        mem_report_log("pipe");
    } else if (link_hz != 0 && audio_pipe_rate(app_pipe) != link_hz) {
        /* The link changed rate: the pipe follows while empty (the player flushes it first). */
        ESP_LOGI(TAG, "pipe %" PRIu32 " -> %" PRIu32 " Hz", audio_pipe_rate(app_pipe), link_hz);
        esp_err_t err = sendspin_player_retune(link_hz);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "pipe retune: %s", esp_err_to_name(err));
        }
    }
    if (pp.request_hz != 0 && codec_offer_retry_may_request(&s_offer_retry)) {
        /* The link runs a rate the offer does not list: ask for the offered one before a stream needs it.
         * After an answer without a link the next request waits for one (codec_offer_retry_t). */
        request_link_rate(pp.request_hz, false);
    }
}

/* A rate request of the Sendspin player (its sync task posted it). */
void app_offer_rate_request_cb(uint32_t rate_hz, void *ctx)
{
    (void)ctx;
    app_msg_t m = { .id = APP_MSG_RATE_REQ, .rate_hz = rate_hz };
    app_post(&m);
}

/* --- Offer: the application task's messages ---------------------------------------------- */

/* A setting changed (APP_MSG_CFG): the base rate and the settings that shape the offer. */
void app_offer_on_cfg(cfg_key_t key)
{
    if (key == CFG_KEY_RATE || key == CFG_KEY_ALL) {
        if (cfg_get_rate() != s_base_hz && bt_source_set_base_rate(cfg_get_rate()) == ESP_OK) {
            s_base_hz = cfg_get_rate();
            s_link_up = false;   /* the link reconnects with endpoints at the new base rate */
        }
    }
    if (key == CFG_KEY_CODEC || key == CFG_KEY_RATE || key == CFG_KEY_BITS || key == CFG_KEY_LDAC_Q ||
        key == CFG_KEY_RATE_MAX || key == CFG_KEY_RATE_MODE || key == CFG_KEY_ALL) {
        if (key == CFG_KEY_RATE_MAX || key == CFG_KEY_RATE_MODE || key == CFG_KEY_ALL) {
            s_withdrawn = 0;   /* a new choice of rates is tried afresh */
            codec_offer_retry_reset(&s_offer_retry);
        }
        apply_ldac_endpoint();
        apply_audio_format();
    }
}

/* The speaker link negotiated a configuration (APP_MSG_CODEC). */
void app_offer_on_codec(bt_source_codec_t codec, uint32_t rate_hz)
{
    /* NONE (no encoder) says nothing about the speaker: keep the last codec, so a
     * reconnect does not switch the width back and forth. */
    if (codec != BT_SOURCE_CODEC_NONE) {
        if (!s_link_up) {
            /* A new link: what the last one could not reach is tried again. */
            s_withdrawn = 0;
        }
        s_link_up = true;
        codec_offer_retry_link_up(&s_offer_retry);
        s_link_codec = codec;
        s_olink.up = true;
        s_olink.codec = codec_id_of(codec);
        s_olink.rate_hz = rate_hz;
        s_olink.ldac_peer_sf = codec == BT_SOURCE_CODEC_LDAC ? peer_ldac_sf() : 0;
        s_olink.aac_peer_rates = codec == BT_SOURCE_CODEC_AAC ? peer_aac_rates() : 0;
        apply_audio_format();
    }
}

/* The speaker link is gone (APP_MSG_LINK_DOWN). */
void app_offer_on_link_down(void)
{
    s_link_up = false;   /* the offer stays as it is (s_olink is kept) */
}

/* The Sendspin player needs the link at rate_hz (APP_MSG_RATE_REQ). */
void app_offer_on_rate_req(uint32_t rate_hz)
{
    if (s_link_up && rate_hz == s_olink.rate_hz) {
        /* Already there (the pipe follows from the codec event). */
        apply_audio_format();
        sendspin_player_rate_result(rate_hz, rate_hz, true);
    } else if (!s_link_up) {
        sendspin_player_rate_result(rate_hz, 0, false);
    } else {
        request_link_rate(rate_hz, true);
    }
}

/* bt_source's answer to a rate request (APP_MSG_RATE_RESULT). */
void app_offer_on_rate_result(uint32_t requested_hz, uint32_t got_hz, bool ok)
{
    bool player = s_req_player && requested_hz == s_req_hz;
    if (requested_hz == s_req_hz) {
        s_req_hz = 0;
        s_req_player = false;
    }
    codec_offer_retry_result(&s_offer_retry, ok, got_hz);
    if (!ok && got_hz == 0) {
        ESP_LOGI(TAG, "rate %" PRIu32 " Hz: no link to ask; asked again once a link is up", requested_hz);
    }
    if (!ok && got_hz != 0) {
        /* Not offered again on this link: no request per write, no request per stream.
         * Without a link (a reconnect in progress) nothing is learned. */
        s_withdrawn |= codec_rate_bit(requested_hz);
    }
    if (player) {
        sendspin_player_rate_result(requested_hz, got_hz, ok);
    }
    apply_audio_format();
    if (s_req_next_hz != 0 && s_req_hz == 0) {
        uint32_t next = s_req_next_hz;
        s_req_next_hz = 0;
        if (s_link_up && next != s_olink.rate_hz) {
            request_link_rate(next, true);
        } else {
            sendspin_player_rate_result(next, s_olink.rate_hz, next == s_olink.rate_hz);
        }
    }
}

/* --- Offer: start-up ------------------------------------------------------------------------ */

/* The first pipe, before bt_source starts: no link yet, so the offer is the
 * base rate alone and the pipe runs at it. Returns the pipe's width. */
unsigned app_offer_create_pipe(uint32_t ring_ms, uint32_t rate)
{
    unsigned bits = wanted_bits();
    s_ring_ms = ring_ms;
    {
        codec_offer_settings_t st;
        offer_settings(&st, bits);
        codec_offer_build(&st, NULL, 0, &s_offer);
    }
    app_pipe = audio_pipe_create_fmt(AUDIO_PIPE_FRAMES_FROM_MS_AT(ring_ms, rate), rate, bits);
    if (app_pipe == NULL) {
        ESP_LOGE(TAG, "no memory for the audio pipe (%" PRIu32 " ms, %" PRIu32 " Hz, %u-bit)", ring_ms, rate, bits);
        abort();
    }
    s_pipe_alloc_hz = rate;
    s_base_hz = rate;
    return bits;
}

/* The LDAC endpoint's rates from the settings, in place before the endpoints are registered. */
void app_offer_ldac_config(bt_source_config_t *bc)
{
    codec_offer_settings_t st;
    offer_settings(&st, cfg_get_bits() == 24 ? 24 : 16);
    bc->ldac_rates = codec_rate_mask_to_ldac(codec_offer_ldac_endpoint_rates(&st));
    bc->ldac_start_rate_hz = codec_offer_initial_rate(&st);
}

/* After bt_source_init() has read the speaker's codec record: the offer at
 * the expected link, and the rates the Sendspin player starts with
 * (first_offer, *first_n; left as they are when the offer is the pipe's
 * rate alone). */
void app_offer_after_bt_init(uint32_t ring_ms, uint32_t rate, unsigned bits, uint32_t *first_offer,
                             unsigned *first_n)
{
    expect_link();
    codec_offer_settings_t st;
    offer_settings(&st, bits);
    codec_offer_t o;
    codec_offer_build(&st, &s_olink, 0, &o);
    codec_offer_pipe_t pp;
    codec_offer_pipe_plan(&o, 0, false, rate, &pp);
    if (!codec_offer_equal(&o, &s_offer) || pp.pipe_hz != audio_pipe_rate(app_pipe)) {
        audio_pipe_t *np = audio_pipe_create_fmt(AUDIO_PIPE_FRAMES_FROM_MS_AT(ring_ms, pp.alloc_hz), pp.alloc_hz,
                                                 bits);
        if (np != NULL && (pp.pipe_hz == pp.alloc_hz ||
                           audio_pipe_retune(np, pp.pipe_hz, AUDIO_PIPE_FRAMES_FROM_MS_AT(ring_ms, pp.pipe_hz))) &&
            bt_source_set_pipe(np) == ESP_OK) {
            PIPE_LOCK();
            audio_pipe_destroy(app_pipe);
            app_pipe = np;
            PIPE_UNLOCK();
            s_pipe_alloc_hz = pp.alloc_hz;
            s_offer = o;
            char now[48];
            ESP_LOGI(TAG, "offer %s from the speaker's codec record, pipe %" PRIu32 " Hz",
                     codec_offer_text(&o, now, sizeof(now)), audio_pipe_rate(np));
        } else if (np != NULL) {
            audio_pipe_destroy(np);   /* not taken: the base-rate offer stays, the link changes it later */
        }
    }
    if (!(s_offer.n == 1 && s_offer.rate[0] == audio_pipe_rate(app_pipe))) {
        *first_n = s_offer.n;
        memcpy(first_offer, s_offer.rate, sizeof(uint32_t) * s_offer.n);
    }
}
