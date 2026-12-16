/*
 * bt_source: Bluetooth bring-up, connection manager, stream control, AVRCP.
 * This file holds the task and the connection manager; the list of files
 * is at the end of this comment.
 *
 * Every Bluedroid callback copies what it needs into a message for the
 * bt_source task; that task alone owns the state below, calls the stack's
 * control functions, opens and closes encoders (they allocate) and starts and
 * stops the stream task. Callbacks therefore never block the stack's task.
 *
 * Connection manager:
 *   - target known by address (set by the application, or remembered from
 *     an earlier inquiry): page it; on failure wait with back-off
 *     (BACKOFF_MIN_MS doubling to BACKOFF_MAX_MS) and page again, forever;
 *   - no address: inquiry, matching the reported name against the target
 *     name (case-insensitive substring); after the first successful
 *     connection the address is remembered;
 *   - a connection the speaker opens is taken if it is the target (or, while
 *     searching by name, a bonded device); others are dropped;
 *   - connectable always (so the speaker can reconnect to us), discoverable
 *     only during an explicit pairing window.
 *
 * Codec preference and stream endpoints: the stack takes the lowest matching
 * SEID when we initiate, so the codecs the preference allows are registered
 * best first and every remaining SEID carries SBC. There are two SEIDs for
 * vendor codecs (the last one always carries SBC):
 *   auto, ldac     LDAC, aptX HD, SBC (as long as both may be present)
 *   aptxhd         aptX HD, aptX, SBC
 *   aptx           aptX, SBC, SBC
 *   sbc            SBC, SBC, SBC
 * (without CODEC_LDAC, auto and ldac rank as aptxhd.) A codec the
 * preference excludes is not registered at all, so a speaker that opens the
 * connection itself cannot pick it either.
 *
 * Probe: the stack shows a speaker's vendor codec only on a link opened
 * with a local endpoint of that codec registered. With three vendor codecs
 * for two SEIDs, the endpoints are chosen from what is known of the speaker
 * (codec_select_endpoints(): known-absent codecs are left out), and what a
 * link shows is kept per speaker in NVS (bts.rec). A link that ends on a codec
 * below one whose presence is unknown is reconnected once with the next
 * selection (codec_link_target()); each codec is probed once per speaker,
 * build and rate. Every endpoint offers the base rate (the "rate" setting,
 * 44.1 or 48 kHz): the pipeline
 * does not resample, so a configuration at another rate would play at the
 * wrong speed. A new base rate therefore needs new endpoints, which the
 * stack only takes without a link: the link is dropped and connected again
 * (bt_source_set_base_rate()). The LDAC endpoint may list further rates
 * (88.2, 96 kHz; bt_source_set_ldac_rates()): the link then runs at the
 * rate the configuration names, the base rate or one of those, and
 * bt_source_request_rate() moves a live LDAC link to another of them
 * through the codec switch path (stream suspended, the same codec at the
 * new rate asked for with esp_a2d_source_set_pref_mcc()). The application
 * keeps the pipe at the link's rate. Every SEID is
 * registered explicitly: the stack pre-fills unregistered ones with its
 * default SBC endpoint, which offers configurations our encoder does not
 * implement.
 * Endpoints can only be registered while no link exists; a change on a live
 * link goes through esp_a2d_source_set_pref_mcc() with the stream suspended,
 * and the endpoints follow at the next disconnect. A codec whose endpoint was
 * missing when the link was opened is reached by reconnecting instead.
 *
 * Link policy (CONFIG_BT_SOURCE_LINK_POLICY, a build with the coexistence
 * policy only; decisions in bt_conn_policy.c): the LDAC level limit of the
 * radio policy, the radio facts and the speaker's record it uses, the
 * reconnect of a link the speaker opened and left slave, page scan off
 * while the target is paged, and shorter, rarer, gated pages toward an
 * absent speaker. Without it none of this code exists.
 *
 * Stand-in link (CONFIG_BT_SOURCE_STANDIN, development images): with no
 * link up, an LDAC 96 kHz link is played through the same state machine
 * steps without the stack, its packets counted instead of sent (see
 * bts_standin_enter()).
 *
 * Files of the bt_source task (state, messages and the functions they share
 * in bt_source_int.h):
 *   bt_source.c          the task, the connection manager, the A2DP and GAP
 *                        events, the stack's callbacks, bt_source_init()
 *   bt_src_api.c         the API messages (bts_on_api()) and the API
 *                        functions that only post one; the statistics getter
 *   bt_src_codec.c       codec preference, endpoints, the codec of a live
 *                        link and the speaker's stored codec record
 *   bt_src_enc.c         encoder, stream start and stop, pipe, base rate,
 *                        LDAC rates and levels, rate requests
 *   bt_src_disc.c        inquiry, the device search for display, bonds
 *   bt_src_avrc.c        AVRCP
 *   bt_src_lp.c          link policy glue (CONFIG_BT_SOURCE_LINK_POLICY)
 *   bt_src_standin.c     stand-in link (CONFIG_BT_SOURCE_STANDIN)
 * The stream task itself is bt_stream.c, the link settings bt_link.c.
 */

#include <inttypes.h>
#include <string.h>

#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bt_media_retry.h"
#include "codec_area.h"
#include "codec_sbc_tune.h"
#include "bt_source_priv.h"
#include "bt_source_int.h"
#if CONFIG_BT_SOURCE_LINK_POLICY
#include "bt_conn_policy.h"
#endif

static const char *TAG = "bt_source";

bt_src_t bts = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
};

/* --- helpers ---------------------------------------------------------------- */

void bts_post(const msg_t *msg)
{
    if (bts.q == NULL || xQueueSend(bts.q, msg, pdMS_TO_TICKS(50)) != pdTRUE) {
        ESP_LOGE(TAG, "event queue full, message %d/%d lost", msg->type, msg->event);
    }
}

void bts_emit(const bt_source_event_t *evt)
{
    if (bts.event_cb != NULL) {
        bts.event_cb(evt, bts.event_ctx);
    }
}

bool bts_current_target(uint8_t out[6])
{
    if (bts.target_addr_valid) {
        memcpy(out, bts.target_addr, 6);
        return true;
    }
    if (bts.mem_valid) {
        memcpy(out, bts.mem_addr, 6);
        return true;
    }
    return false;
}

static bool is_bonded(const uint8_t addr[6])
{
    int n = esp_bt_gap_get_bond_device_num();
    if (n <= 0) {
        return false;
    }
    if (n > 8) {
        n = 8;
    }
    esp_bd_addr_t list[8];
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        if (memcmp(list[i], addr, 6) == 0) {
            return true;
        }
    }
    return false;
}

#if CONFIG_BT_SOURCE_LINK_POLICY
/* Link policy state (helpers in bt_src_lp.c, decisions in bt_conn_policy.c). */
bts_lp_t bts_lp;
volatile bool bts_role_reconnect = true;
#endif

/* --- state reporting ---------------------------------------------------------- */

static bt_source_state_t compute_state(void)
{
    switch (bts.m) {
    case M_IDLE:
        return BT_SOURCE_STATE_IDLE;
    case M_INQUIRY:
        return BT_SOURCE_STATE_SCANNING;
    case M_WAIT: {
        uint8_t a[6];
        return bts_current_target(a) ? BT_SOURCE_STATE_CONNECTING : BT_SOURCE_STATE_SCANNING;
    }
    case M_PAGING:
        return BT_SOURCE_STATE_CONNECTING;
    case M_CONNECTED:
    case M_DISCONNECTING:
#if CONFIG_BT_SOURCE_STANDIN
    case M_STANDIN:
#endif
        return (bts.media == MEDIA_STARTED && bt_stream_running()) ? BT_SOURCE_STATE_STREAMING
                                                                 : BT_SOURCE_STATE_CONNECTED;
    }
    return BT_SOURCE_STATE_IDLE;
}

void bts_update_state(void)
{
    bt_source_state_t st = compute_state();
    if (st == bts.reported) {
        return;
    }
    portENTER_CRITICAL(&bts.lock);
    bts.reported = st;
    portEXIT_CRITICAL(&bts.lock);
    ESP_LOGI(TAG, "state: %s", bt_source_state_name(st));
    bt_source_event_t evt = { .id = BT_SOURCE_EVT_STATE, .state = st };
    bts_emit(&evt);
}

/*
 * Page scan during a stream. The bridge stays connectable while it streams:
 * the controller then keeps opening page scan windows, and each one is air
 * time the audio link cannot use. On a link that already needs most of the
 * Bluetooth part of the coexistence period, those windows add gaps between
 * completed packets and the stack's audio queue overflows more often.
 * While a stream runs, page scan is off (not connectable); it is on again
 * when the stream stops or the link goes, so the speaker can always open
 * the link itself, and during a pairing window. bt_source_set_pscan()
 * keeps it on instead.
 */
volatile bool bts_ps_keep_on;          /* BT_SOURCE_PSCAN_ON */
bool bts_ps_off;                       /* page scan switched off here */
bool bts_ps_streaming;                 /* a stream runs */

void bts_stream_scan(bool streaming)
{
    bts_ps_streaming = streaming;
    bool pairing = bts.discoverable_until_us > bts_now_us();
    bool off = streaming && !bts_ps_keep_on && !pairing;
    if (off == bts_ps_off) {
        return;
    }
    bts_ps_off = off;
    esp_bt_gap_set_scan_mode(off ? ESP_BT_NON_CONNECTABLE : ESP_BT_CONNECTABLE,
                             pairing ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
    ESP_LOGI(TAG, "page scan %s", off ? "off while the stream runs" : "on");
}

/* --- connection manager ----------------------------------------------------------------- */

void bts_schedule_retry(uint32_t delay_ms)
{
    bts.m = M_WAIT;
    bts.next_try_us = bts_now_us() + (int64_t)delay_ms * 1000;
#if CONFIG_BT_SOURCE_LINK_POLICY
    if (!bts_lp.role_page) {
        bts_lp_scan_on();   /* a speaker may connect to us during every wait */
    }
#endif
}

static void retry_with_backoff(void)
{
    uint32_t d = bts.fast_retry ? 500 : bts.backoff_ms;
#if CONFIG_BT_SOURCE_LINK_POLICY
    if (bts_lp.role_page) {
        d = 0;   /* the page of a role reconnect follows the dropped link at once */
    } else if (d > bts_backoff_max_ms()) {
        d = bts_backoff_max_ms();   /* a sign of the speaker lowered the ceiling */
    }
#endif
    bts.fast_retry = false;
    bts_schedule_retry(d);
    ESP_LOGI(TAG, "next connection attempt in %" PRIu32 " ms", d);
    bts.backoff_ms = bts.backoff_ms * 2 > bts_backoff_max_ms() ? bts_backoff_max_ms() : bts.backoff_ms * 2;
}

void bts_page(const uint8_t addr[6])
{
    esp_bd_addr_t a;
    memcpy(a, addr, 6);
    bts.connect_attempts++;
#if CONFIG_BT_SOURCE_LINK_POLICY
    /* Page length: full for a speaker likely in range, half while it stays away. */
    uint16_t to = bcp_page_timeout(PAGE_TO_DEFAULT, bts_lp.role_page || bcp_page_full(&bts_lp.page));
    if (to != (bts_lp.page_to ? bts_lp.page_to : PAGE_TO_DEFAULT)) {
        if (esp_bt_gap_set_page_timeout(to) == ESP_OK) {
            bts_lp.page_to = to;
        }
    }
    bcp_page_attempt(&bts_lp.page);
    bts_lp.pages++;
    bts_lp_scan_for_page();
    bt_link_page_allow_switch(bcp_page_allow_switch(bts_lp.role_page));
#endif
    esp_err_t err = esp_a2d_source_connect(a);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect to " BDA_FMT " failed: %s", BDA_ARG(addr), esp_err_to_name(err));
#if CONFIG_BT_SOURCE_LINK_POLICY
        if (bts_lp.role_page) {
            bts_lp.role_page = false;
            bcp_role_page_failed(&bts_lp.role);
        }
#endif
        retry_with_backoff();
        return;
    }
    memcpy(bts.peer, addr, 6);
    bts.peer_valid = true;
    bts.link_incoming = false;
    bts.m = M_PAGING;
    bts.paging_since_us = bts_now_us();
    ESP_LOGI(TAG, "connecting to " BDA_FMT, BDA_ARG(addr));
}

/*
 * The LDAC encoder's block, taken before a link comes up while the largest
 * free internal block is still large enough (codec_ldac_reserve()), when
 * the endpoints offer LDAC, the target speaker is not known to lack it and
 * a link is wanted; given back otherwise.
 */
static void ldac_reserve_follow(bool link_wanted)
{
#if CODEC_LDAC_ENABLED
    /* Not for a speaker whose stored capabilities say it has no LDAC at this rate. */
    uint8_t a[6];
    const bool absent = bts_current_target(a) && codec_peer_known_absent(bts_caps_of(a), CODEC_ID_LDAC);
    if (link_wanted && !absent && (bts_offered_mask() & bts_id_bit(CODEC_ID_LDAC))) {
        const bool had = codec_ldac_reserved_bytes() != 0;
        if (!codec_ldac_reserve()) {
            ESP_LOGW(TAG, "LDAC encoder block not reserved: largest internal block %u B",
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        } else if (!had && codec_ldac_reserved_bytes() != 0) {
            ESP_LOGI(TAG, "LDAC encoder block reserved: %" PRIu32 " B", codec_ldac_reserved_bytes());
        }
    } else if (codec_ldac_reserved_bytes() != 0) {
        ESP_LOGI(TAG, "LDAC encoder block given back (%" PRIu32 " B)", codec_ldac_reserved_bytes());
        codec_ldac_reserve_release();
    } else {
        codec_ldac_reserve_release();
    }
#else
    (void)link_wanted;
#endif
}

static void start_attempt(void)
{
    if (!bts.a2d_ready || bts.seps_pending > 0) {
        bts_schedule_retry(TICK_MS);
        return;
    }
    bts_apply_ldac_rates_if_idle();
    if (bts.seps_dirty || !bts_seps_match_pref()) {
        bts_register_seps();
        bts_schedule_retry(TICK_MS);
        return;
    }
    ldac_reserve_follow(true);
    uint8_t a[6];
    if (bts_current_target(a)) {
        /*
         * A speaker that was streaming from us pages us itself after our
         * restart or a link loss. If we page it at the same moment, the two
         * connection attempts collide and the controller can be left with a
         * half-open link that blocks every further attempt until it times
         * out. So paging waits while the speaker may be reconnecting.
         */
        int64_t wait = bts.page_not_before_us - bts_now_us();
#if CONFIG_BT_SOURCE_LINK_POLICY
        if (bts_lp.role_page) {
            wait = 0;   /* page scan is off: the speaker cannot page us meanwhile */
            /* Not before the speaker's link is down: paged while it is
             * up, the stack would reuse it, with the bridge slave. */
            bool late;
            uint32_t d = bcp_role_page_wait(bts_lp.target_acl, bts_now_ms(), bts_lp.role_drop_ms, &late);
            if (d > 0) {
                bts_schedule_retry(d);
                return;
            }
            if (late) {
                ESP_LOGW(TAG, "the speaker's link is still up %u ms after the drop; paging it anyway",
                         (unsigned)BCP_ROLE_ACL_WAIT_MS);
            }
        }
#endif
        if (wait > 0) {
            bts_schedule_retry((uint32_t)(wait / 1000) + 1);
            return;
        }
#if CONFIG_BT_SOURCE_LINK_POLICY
        /* No page across a time-sync burst of the Wi-Fi stream (bounded deferral). */
        if (!bts_lp.role_page && bts_lp.gate != NULL) {
            uint32_t page_ms = (uint32_t)bcp_page_timeout(PAGE_TO_DEFAULT, bcp_page_full(&bts_lp.page)) * 625u / 1000u;
            uint32_t d = bcp_page_gate(&bts_lp.page, bts_now_ms(), bts_lp.gate(page_ms + BCP_GATE_MARGIN_MS, bts_lp.gate_ctx));
            if (d > 0) {
                bts_lp.pages_deferred++;
                ESP_LOGI(TAG, "page deferred by %" PRIu32 " ms for a time-sync burst", d);
                bts_schedule_retry(d);
                return;
            }
        }
#endif
        bts_page(a);
    } else if (bts.target_name[0] != '\0') {
        bts_start_inquiry();
    } else {
        bts.m = M_IDLE;
        ldac_reserve_follow(false);   /* no link wanted */
#if CONFIG_BT_SOURCE_LINK_POLICY
        /* Nothing to page: a role reconnect's wait may have left page
         * scan off, and idle the bridge must stay connectable. */
        bts_lp_scan_on();
#endif
    }
}

static bool accept_peer(const uint8_t addr[6])
{
    uint8_t t[6];
    if (bts_current_target(t)) {
        return memcmp(t, addr, 6) == 0;
    }
    if (bts.found_valid && memcmp(bts.found_addr, addr, 6) == 0) {
        return true;
    }
    return bts.discoverable_until_us > bts_now_us() || is_bonded(addr);
}

static void request_media_start(void)
{
    esp_err_t err = esp_a2d_media_ctrl_by_handle(bts.conn, ESP_A2D_MEDIA_CTRL_START);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "media start request failed: %s", esp_err_to_name(err));
        bts.next_start_us = bts_now_us() + 1000000;
        return;
    }
    bts.media = MEDIA_STARTING;
    bts.media_deadline_us = bts_now_us() + (int64_t)MEDIA_TIMEOUT_MS * 1000;
    bts.suspend_refusals = 0;
    bts.suspend_retry_us = 0;
    ESP_LOGI(TAG, "media start requested");
}

void bts_request_media_suspend(void)
{
    if (!bt_suspend_due(bts_now_us(), bts.suspend_retry_us)) {
        return;   /* a refused suspend waits; the tick asks again when it is due */
    }
    bts_stop_stream_task();
    esp_err_t err = esp_a2d_media_ctrl_by_handle(bts.conn, ESP_A2D_MEDIA_CTRL_SUSPEND);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "media suspend request failed: %s", esp_err_to_name(err));
    }
    bts.media = MEDIA_STOPPING;
    bts.media_deadline_us = bts_now_us() + (int64_t)MEDIA_TIMEOUT_MS * 1000;
    ESP_LOGI(TAG, "media suspend requested");
}

static void start_failed(const char *why)
{
    bts.media = MEDIA_IDLE;
    bts.start_failures++;
    uint32_t d = 1000u * (uint32_t)(bts.start_failures < 5 ? bts.start_failures : 5);
    bts.next_start_us = bts_now_us() + (int64_t)d * 1000;
    ESP_LOGW(TAG, "media start failed (%s), attempt %d, next in %" PRIu32 " ms", why, bts.start_failures, d);
    if (bts.start_failures >= START_FAILS_RECONNECT) {
        ESP_LOGW(TAG, "stream does not start; reconnecting");
        bts.start_failures = 0;
        esp_a2d_source_disconnect_by_handle(bts.conn);
        bts.m = M_DISCONNECTING;
    }
}

void bts_reconnect_now(void)
{
    bts.fast_retry = true;
    bts_stop_stream_task();
    esp_a2d_source_disconnect_by_handle(bts.conn);
    bts.m = M_DISCONNECTING;
}

static void link_down(void)
{
    bts_close_encoder();
    bts.sbc_peer_valid = false;
    bts.sbc_tune_tried = false;
    bts.sbc_tune_inflight = false;
    bts.media = MEDIA_IDLE;
    bts.cfg_valid = false;
    bts.mtu = 0;
    bts.reconfig_pending = false;
    bts.switch_pending = false;
    bts.link_reported = false;
    bts.caps_wait_until_us = 0;
    bts.probe_waiting = false;
    bts.link_skip = 0;
    bts.start_failures = 0;
    portENTER_CRITICAL(&bts.lock);
    bts.conn = ESP_A2D_INVALID_CONN_HDL;
    bts.rssi_valid = false;
    portEXIT_CRITICAL(&bts.lock);
    bt_link_reset_info();
    if (!bts_seps_match_pref()) {
        bts.seps_dirty = true;
    }
#if CONFIG_BT_SOURCE_LINK_POLICY
    bts_lp.hold = false;
    bcp_role_link_down(&bts_lp.role);
    portENTER_CRITICAL(&bts.lock);
    bts_lp.radio.valid = false;
    portEXIT_CRITICAL(&bts.lock);
#endif
}

static void tick(void)
{
    int64_t now = bts_now_us();

    if (bts_disc_active && now >= bts_disc_until_us) {
        bts_disc_list_end(BT_DISC_WHY_TIME_LIMIT, true);
    } else if (bts_disc_draining && now >= bts_disc_until_us) {
        bts_disc_draining = false;   /* the stack's end did not come; attempts go on */
    }
    if (now >= bts_bonds_next_us) {
        bts_bonds_next_us = now + BOND_REFRESH_US;
        bts_bonds_refresh();
    }

    if (bts.discoverable_until_us != 0 && now >= bts.discoverable_until_us) {
        bts.discoverable_until_us = 0;
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
        bts_ps_off = false;
        bts_stream_scan(bts_ps_streaming);
        ESP_LOGI(TAG, "pairing window closed");
    }
    if (!bts.a2d_ready) {
        return;
    }
    if (bts.rate_req != 0 && now >= bts.rate_req_until_us) {
        ESP_LOGW(TAG, "rate request %" PRIu32 " Hz: no answer", bts.rate_req);
        bts_end_rate_request(bts.cfg_valid && bts.m == M_CONNECTED ? codec_cfg_rate(&bts.cfg_mcc) : 0);
    }

    switch (bts.m) {
    case M_IDLE: {
        uint8_t a[6];
        if (STANDIN_WANTED()) {
            bts_standin_enter();
        } else if (bts_disc_holds_radio()) {
            /* the display search holds the radio's inquiry; attempts wait for its end */
        } else if (bts_current_target(a) || bts.target_name[0] != '\0') {
            start_attempt();
        }
        break;
    }
    case M_WAIT:
        if (STANDIN_WANTED()) {
            bts_standin_enter();   /* the connection attempts pause while the stand-in runs */
        } else if (now >= bts.next_try_us && !bts_disc_holds_radio()) {
            start_attempt();
        }
        break;
#if CONFIG_BT_SOURCE_STANDIN
    case M_STANDIN:
        bts_standin_tick(now);
        break;
#endif
    case M_PAGING:
        /* The stack normally reports a failed page as a disconnection; if no
         * result arrives at all the manager would wait forever. */
        if (now - bts.paging_since_us > (int64_t)PAGING_TIMEOUT_MS * 1000) {
            ESP_LOGW(TAG, "no connection result; starting over");
#if CONFIG_BT_SOURCE_LINK_POLICY
            if (bts_lp.role_page) {
                bts_lp.role_page = false;
                bcp_role_page_failed(&bts_lp.role);
            }
#endif
            retry_with_backoff();
        }
        break;
    case M_CONNECTED:
#if CONFIG_BT_SOURCE_LINK_POLICY
        if (!bts_lp_connected(now)) {
            break;
        }
#endif
        if (bts.want_stream && bts.media == MEDIA_IDLE && bts.enc != NULL && !bts.reconfig_pending &&
            !bts.switch_pending && !bts.probe_waiting && !ROLE_HOLD() && now >= bts.next_start_us) {
            request_media_start();
        } else if ((!bts.want_stream || bts.switch_pending) && bts.media == MEDIA_STARTED && bts.suspend_retry_us != 0 &&
                   bt_suspend_due(now, bts.suspend_retry_us)) {
            bts.suspend_retry_us = 0;   /* the refused suspend, now due */
            bts_request_media_suspend();
        } else if (!bts.want_stream && (bts.media == MEDIA_STARTED || bts.media == MEDIA_STARTING)) {
            bts_request_media_suspend();
        } else if (bts.media == MEDIA_STARTING && now > bts.media_deadline_us) {
            start_failed("no answer");
        } else if (bts.media == MEDIA_STOPPING && now > bts.media_deadline_us) {
            ESP_LOGW(TAG, "no answer to the suspend request");
            bts.media = MEDIA_IDLE;
            if (bts.switch_pending) {
                bts_do_codec_switch();
            }
        }
        if (bts.media == MEDIA_STARTED && bt_stream_running()) {
            /*
             * A link that stops taking audio while staying connected keeps
             * the speaker silent until the controller gives up on it, which
             * can take much longer than reconnecting. Every send then fails
             * with a full queue; if none has been accepted for STALL_MS,
             * drop the link and connect again.
             */
            bt_source_stats_t ss;
            bt_stream_get_stats(&ss, false);
            if (ss.packets_sent != bts.stall_pkts || bts.stall_since_us == 0) {
                bts.stall_pkts = ss.packets_sent;
                bts.stall_since_us = now;
            } else if (now - bts.stall_since_us > (int64_t)STALL_MS * 1000) {
                ESP_LOGW(TAG, "the link takes no audio (%" PRIu32 " sends refused); reconnecting",
                         ss.send_fail_full);
                bts.stall_since_us = 0;
                bts.fast_retry = true;
                bts_stop_stream_task();
                esp_a2d_source_disconnect_by_handle(bts.conn);
                bts.m = M_DISCONNECTING;
                break;
            }
        } else {
            bts.stall_since_us = 0;
        }
        if (bts.caps_wait_until_us != 0 && (bts.link_reported || now >= bts.caps_wait_until_us)) {
            bts.caps_wait_until_us = 0;
            bts.probe_waiting = false;
            if (!bts.switch_pending && !bts.reconfig_pending) {
                bts_apply_pref_on_link();
                if (bts.m != M_CONNECTED) {
                    break;
                }
            }
        }
        bts_follow_fpp(now);
        if (now >= bts.next_rssi_us && bts.peer_valid) {
            bts.next_rssi_us = now + (int64_t)RSSI_PERIOD_MS * 1000;
            esp_bt_gap_read_rssi_delta(bts.peer);
            bt_link_poll(bts.peer);
        }
        break;
    default:
        break;
    }
    bts_update_state();
}

/* --- A2DP events ------------------------------------------------------------------------ */

static void on_conn_state(const esp_a2d_cb_param_t *p)
{
    const uint8_t *bda = p->conn_stat.remote_bda;

    switch (p->conn_stat.state) {
    case ESP_A2D_CONNECTION_STATE_CONNECTING:
        if (bts.m != M_PAGING) {
            ESP_LOGI(TAG, "incoming connection from " BDA_FMT, BDA_ARG(bda));
            if (bts.m == M_INQUIRY) {
                esp_bt_gap_cancel_discovery();
            }
            bts_disc_list_end(BT_DISC_WHY_INTERRUPTED, true);
            memcpy(bts.peer, bda, 6);
            bts.peer_valid = true;
            bts.link_incoming = true;
            bts.m = M_PAGING;
            bts.paging_since_us = bts_now_us();
#if CONFIG_BT_SOURCE_LINK_POLICY
            bts_lp_sink_seen();
#endif
        }
        break;

    case ESP_A2D_CONNECTION_STATE_CONNECTED:
        memcpy(bts.peer, bda, 6);
        bts.peer_valid = true;
        portENTER_CRITICAL(&bts.lock);
        bts.conn = p->conn_stat.conn_hdl;
        portEXIT_CRITICAL(&bts.lock);
        bts.mtu = p->conn_stat.audio_mtu;
        ESP_LOGI(TAG, "connected to " BDA_FMT ", conn %u, audio_mtu %u", BDA_ARG(bda),
                 p->conn_stat.conn_hdl, p->conn_stat.audio_mtu);
        if (!accept_peer(bda)) {
            ESP_LOGW(TAG, "not the target speaker; disconnecting");
            esp_a2d_source_disconnect_by_handle(bts.conn);
            bts.m = M_DISCONNECTING;
            break;
        }
        bts.m = M_CONNECTED;
        bts.connects++;
        bt_probe_link_up(bda, bts.link_incoming);
        bts.backoff_ms = BACKOFF_MIN_MS;
        bts.auth_fails = 0;
        bts.media = MEDIA_IDLE;
        bts.start_failures = 0;
        bts.next_start_us = bts_now_us() + (int64_t)MEDIA_START_DELAY_MS * 1000;
        bts.next_rssi_us = bts_now_us() + 1000000;
        if (bts.found_valid && memcmp(bts.found_addr, bda, 6) == 0 && !bts.target_addr_valid) {
            memcpy(bts.mem_addr, bda, 6);
            strlcpy(bts.mem_name, bts.found_name, sizeof(bts.mem_name));
            bts.mem_valid = true;
            bts.found_valid = false;
            bt_nvs_store_peer(bda, bts.mem_name);
            ESP_LOGI(TAG, "remembering " BDA_FMT " (\"%s\")", BDA_ARG(bda), bts.mem_name);
            bt_source_event_t evt = { .id = BT_SOURCE_EVT_PEER_FOUND };
            memcpy(evt.peer.addr, bda, 6);
            strlcpy(evt.peer.name, bts.mem_name, sizeof(evt.peer.name));
            bts_emit(&evt);
        }
        bt_link_on_connected(bts.peer);
#if CONFIG_BT_SOURCE_LINK_POLICY
        bts_lp_scan_on();
        bts_lp.role_page = false;
        bts_lp_sink_seen();
        bcp_short_reset(&bts_lp.shrt);
        bts_lp.next_second_us = 0;
        {
            bt_source_link_cfg_t lc;
            bt_link_get_cfg(&lc);
            bcp_role_set_enabled(&bts_lp.role, bts_role_reconnect && lc.master);
        }
        bts_lp_role_event(BCP_REC_LINK_UP);
        bts_lp.hold = bcp_role_link_up(&bts_lp.role, bts_now_ms(), bts.link_incoming, bts_lp_rec_outcome());
        if (bts_lp.hold) {
            ESP_LOGI(TAG, "the speaker opened the link: stream start held until the role is known");
        }
#endif
        bts.caps_wait_until_us = bts_now_us() + (int64_t)CAPS_WAIT_MS * 1000;
        bool unusable;
        if (!bts_open_encoder(&unusable) && unusable) {
            bts.link_skip |= bts_id_bit(bts_id_of_ops(codec_for_mcc(&bts.cfg_mcc)));
        }
        bts_apply_pref_on_link();
        break;

    case ESP_A2D_CONNECTION_STATE_DISCONNECTING:
        ESP_LOGI(TAG, "disconnecting from " BDA_FMT, BDA_ARG(bda));
        if (bts.m == M_CONNECTED) {
            bts_stop_stream_task();
            bts.m = M_DISCONNECTING;
        }
        break;

    case ESP_A2D_CONNECTION_STATE_DISCONNECTED: {
        bool was_up = (bts.m == M_CONNECTED || bts.m == M_DISCONNECTING);
        ESP_LOGI(TAG, "disconnected from " BDA_FMT " (%s)", BDA_ARG(bda),
                 p->conn_stat.disc_rsn == ESP_A2D_DISC_RSN_NORMAL ? "normal" : "link loss");
        if (was_up) {
            bts.disconnects++;
            bts.last_disc = p->conn_stat.disc_rsn == ESP_A2D_DISC_RSN_NORMAL ? 1 : 2;
        }
#if CONFIG_BT_SOURCE_LINK_POLICY
        if (was_up) {
            bts_lp_sink_seen();   /* full pages again after a link loss */
        } else if (bts_lp.role_page && bts.m == M_PAGING && !bts.link_incoming) {
            ESP_LOGI(TAG, "the page of the role reconnect found no speaker");
            bts_lp.role_page = false;
            bcp_role_page_failed(&bts_lp.role);
        }
#endif
        bts_stream_scan(false);
        link_down();
        /* No link at this moment: endpoint rates that waited for it apply now,
         * before the speaker can open the next link itself. */
        bts_apply_ldac_rates_now();
        if (bts.m == M_INQUIRY) {
            break;  /* an incoming attempt failed while we keep searching */
        }
        retry_with_backoff();
        break;
    }
    }
}

static void on_audio_cfg(const esp_a2d_cb_param_t *p)
{
    char hex[64];
    bts_mcc_hex(&p->audio_cfg.mcc, hex, sizeof(hex));
    ESP_LOGI(TAG, "negotiated configuration: %s (%s)", hex, bt_source_codec_name(bts_codec_of(&p->audio_cfg.mcc)));
    bts.cfg_mcc = p->audio_cfg.mcc;
    bts.cfg_valid = true;
    bt_probe_cfg(&bts.cfg_mcc);
    if (bts.m == M_CONNECTED) {
        /* reconfiguration of a live link */
        bts_stop_stream_task();
        bts.media = MEDIA_IDLE;
        bool unusable;
        if (!bts_open_encoder(&unusable) && unusable) {
            bts.link_skip |= bts_id_bit(bts_id_of_ops(codec_for_mcc(&bts.cfg_mcc)));
            bts_apply_pref_on_link();
        }
        bts.next_start_us = bts_now_us() + (int64_t)MEDIA_START_DELAY_MS * 1000;
    }
}

static void on_media_ack(const esp_a2d_cb_param_t *p)
{
    esp_a2d_media_ctrl_t cmd = p->media_ctrl_stat.cmd;
    esp_a2d_media_ctrl_ack_t st = p->media_ctrl_stat.status;
    ESP_LOGI(TAG, "media ack: cmd %d status %d", cmd, st);
    if (cmd == ESP_A2D_MEDIA_CTRL_START && bts.media == MEDIA_STARTING && st != ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
        start_failed(st == ESP_A2D_MEDIA_CTRL_ACK_BUSY ? "busy" : "refused");
    } else if (cmd == ESP_A2D_MEDIA_CTRL_SUSPEND && bts.media == MEDIA_STOPPING &&
               st != ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
        /* Refused while the start is still in progress: asking again at once only repeats it. */
        bts.suspend_refusals++;
        int64_t wait = bt_suspend_retry_wait_us(bts.suspend_refusals);
        bts.suspend_retry_us = bts_now_us() + wait;
        ESP_LOGW(TAG, "suspend refused (%u); asking again in %" PRId64 " ms", bts.suspend_refusals, wait / 1000);
        bts.media = MEDIA_STARTED;
    }
}

static void on_audio_state(const esp_a2d_cb_param_t *p)
{
    if (p->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED) {
        ESP_LOGI(TAG, "audio stream started");
        bts.media = MEDIA_STARTED;
        bts.start_failures = 0;
        if (!bts.want_stream || bts.switch_pending) {
            bts_request_media_suspend();
            return;
        }
        if (bts.enc == NULL) {
            ESP_LOGE(TAG, "stream started without an encoder; suspending");
            bts_request_media_suspend();
            return;
        }
        if (!bts_prepare_encoder_for_stream()) {
            bts_apply_pref_on_link();   /* the next codec; suspends the stream first */
            if (bts.m == M_CONNECTED && bts.media == MEDIA_STARTED) {
                bts_request_media_suspend();
            }
            return;
        }
        bts_start_stream_task();
    } else {
        bool ours = (bts.media == MEDIA_STOPPING);
        ESP_LOGI(TAG, "audio stream suspended (%s)", ours ? "by us" : "by the speaker");
        bts.suspend_refusals = 0;
        bts.suspend_retry_us = 0;
        bts_stop_stream_task();
        bts.media = MEDIA_IDLE;
        bts.next_start_us = bts_now_us() + (ours ? (int64_t)MEDIA_START_DELAY_MS * 1000 : 1000000);
        if (bts.switch_pending) {
            bts_do_codec_switch();
        }
    }
}

static void on_a2d(int event, const esp_a2d_cb_param_t *p)
{
#if CONFIG_BT_SOURCE_STANDIN
    /* A speaker link comes up: the stand-in makes way for it (it never drops
     * a real link). While it runs no page of the bridge is under way, so
     * any link event is the speaker's; a stand-in still waiting for the
     * end of a page gives up when that page connects. */
    const bool conn_evt = event == ESP_A2D_CONNECTION_STATE_EVT;
    const bool link_up = conn_evt && p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED;
    if ((STANDIN_ON() && (event == ESP_A2D_AUDIO_CFG_EVT ||
                          (conn_evt && p->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTING) || link_up)) ||
        (bts_standin_want && link_up)) {
        bts_standin_want = false;
        ESP_LOGW(TAG, "stand-in switched off: a speaker link comes up");
        if (STANDIN_ON()) {
            bts_standin_exit("a speaker link comes up");
        }
    }
#endif
    switch (event) {
    case ESP_A2D_PROF_STATE_EVT:
        if (p->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS) {
            esp_err_t err = esp_a2d_source_register_vendor_codec_ops(&codec_vendor_ops);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "vendor codec ops not registered: %s", esp_err_to_name(err));
            }
            bts.a2d_ready = true;
            bts.page_not_before_us = bts_now_us() + (int64_t)BOOT_PAGE_DELAY_MS * 1000;
            bts.seps_dirty = true;
            ESP_LOGI(TAG, "A2DP source ready");
            bts_log_bonded();
            start_attempt();
        }
        break;
    case ESP_A2D_SEP_REG_STATE_EVT:
        ESP_LOGI(TAG, "endpoint SEID %u registration: %d", p->a2d_sep_reg_stat.seid, p->a2d_sep_reg_stat.reg_state);
        if (bts.seps_pending > 0) {
            bts.seps_pending--;
        }
        if (p->a2d_sep_reg_stat.reg_state != ESP_A2D_SEP_REG_SUCCESS) {
            bts.seps_dirty = true;
        } else if (bts.seps_pending == 0) {
            bts.seps_dirty = false;
        }
        break;
    case ESP_A2D_CONNECTION_STATE_EVT:
        on_conn_state(p);
        break;
    case ESP_A2D_AUDIO_CFG_EVT:
        on_audio_cfg(p);
        break;
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
        on_media_ack(p);
        break;
    case ESP_A2D_AUDIO_STATE_EVT:
        on_audio_state(p);
        break;
    case ESP_A2D_SRC_SET_PREF_MCC_EVT:
        ESP_LOGI(TAG, "set_pref_mcc result: %d", p->a2d_set_pref_mcc_stat.set_status);
        bts.reconfig_pending = false;
        if (bts.sbc_tune_inflight && p->a2d_set_pref_mcc_stat.set_status != ESP_BT_STATUS_SUCCESS) {
            /* Not asked again on the next links: they keep the stack's joint stereo. */
            bts.sbc_tune_refused = true;
            ESP_LOGW(TAG, "SBC settings refused; joint stereo until the setting changes");
        }
        bts.sbc_tune_inflight = false;
        if (p->a2d_set_pref_mcc_stat.set_status != ESP_BT_STATUS_SUCCESS && bts.m == M_CONNECTED) {
            ESP_LOGW(TAG, "the speaker refused the reconfiguration; reconnecting with new endpoints");
            bts.fast_retry = true;
            esp_a2d_source_disconnect_by_handle(bts.conn);
            bts.m = M_DISCONNECTING;
        }
        bts.next_start_us = bts_now_us() + (int64_t)MEDIA_START_DELAY_MS * 1000;
        break;
    case ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT: {
        char hex[64];
        bts_mcc_hex(&p->a2d_report_snk_codec_caps_stat.mcc, hex, sizeof(hex));
        ESP_LOGI(TAG, "speaker endpoint chosen, its capability: %s", hex);
        if (p->a2d_report_snk_codec_caps_stat.mcc.type == ESP_A2D_MCT_SBC) {
            bts.sbc_peer = p->a2d_report_snk_codec_caps_stat.mcc.cie.sbc_info;
            bts.sbc_peer_valid = true;
            if (!codec_sbc_tune_is_default(&bts.sbc_tune)) {
                bts_apply_pref_on_link();   /* the SBC settings need the speaker's capability */
            }
        }
        break;
    }
    case ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT:
        ESP_LOGI(TAG, "speaker delay report: %u.%u ms", p->a2d_report_delay_value_stat.delay_value / 10,
                 p->a2d_report_delay_value_stat.delay_value % 10);
        break;
    default:
        ESP_LOGD(TAG, "A2DP event %d", event);
        break;
    }
}

/* --- GAP messages ------------------------------------------------------------------------------ */

static void on_auth(const msg_t *msg)
{
    if (msg->auth.stat == ESP_BT_STATUS_SUCCESS) {
        bts.auth_fails = 0;
        return;
    }
    if (memcmp(bts.auth_fail_addr, msg->auth.bda, 6) != 0) {
        memcpy(bts.auth_fail_addr, msg->auth.bda, 6);
        bts.auth_fails = 0;
    }
    if (++bts.auth_fails >= AUTH_FAILS_UNBOND && is_bonded(msg->auth.bda)) {
        esp_bd_addr_t a;
        memcpy(a, msg->auth.bda, 6);
        ESP_LOGW(TAG, "authentication with " BDA_FMT " keeps failing: removing the stored pairing; "
                      "the speaker has to be in pairing mode for the next attempt", BDA_ARG(a));
        esp_bt_gap_remove_bond_device(a);
        bts.auth_fails = 0;
    }
}

static void on_acl(const msg_t *msg)
{
#if CONFIG_BT_SOURCE_LINK_POLICY
    /* ACL links of every device: a second one is a condition of the coexistence policy. */
    if (msg->acl.up) {
        bts_lp.acl_links++;
    } else if (bts_lp.acl_links > 0) {
        bts_lp.acl_links--;
    }
    portENTER_CRITICAL(&bts.lock);
    bts_lp.radio.acl_links = bts_lp.acl_links;
    portEXIT_CRITICAL(&bts.lock);
#endif
    uint8_t t[6];
    if (!bts_current_target(t) || memcmp(t, msg->acl.bda, 6) != 0) {
        return;
    }
#if CONFIG_BT_SOURCE_LINK_POLICY
    bts_lp.target_acl = msg->acl.up;
#endif
    if (msg->acl.up && (bts.m == M_WAIT || bts.m == M_IDLE)) {
        /* not our page: the speaker is connecting to us */
        bts.page_not_before_us = bts_now_us() + (int64_t)INCOMING_GRACE_MS * 1000;
        ESP_LOGI(TAG, "the speaker is connecting to us; not paging for %d s", INCOMING_GRACE_MS / 1000);
#if CONFIG_BT_SOURCE_LINK_POLICY
        bts_lp_sink_seen();
#endif
    } else if (!msg->acl.up && bts.m != M_CONNECTED && bts.m != M_PAGING) {
        bts.page_not_before_us = 0;
        if (bt_probe_active() && bts.m == M_WAIT) {
            bts.next_try_us = bts_now_us();   /* the probe's page waited for this */
        }
    }
}

static void bt_source_task(void *arg)
{
    (void)arg;
    msg_t msg;
    for (;;) {
        if (xQueueReceive(bts.q, &msg, pdMS_TO_TICKS(TICK_MS)) == pdTRUE) {
            switch (msg.type) {
            case MSG_A2D:        on_a2d(msg.event, &msg.a2d); break;
            case MSG_AVRC_CT:    bts_on_avrc_ct(msg.event, &msg.ct); break;
            case MSG_AVRC_TG:    bts_on_avrc_tg(msg.event, &msg.tg); break;
            case MSG_DISC_RES:   bts_on_disc_res(&msg); break;
            case MSG_DISC_STATE: bts_on_disc_state(msg.b); break;
            case MSG_AUTH:       on_auth(&msg); break;
            case MSG_ACL:        on_acl(&msg); break;
            case MSG_SNK_CAPS:
                bts_note_sink_caps(&msg);
                /* the list normally precedes the connection; if it follows, act on it now */
                if (!bts.switch_pending && !bts.reconfig_pending) {
                    bts_apply_pref_on_link();
                }
                break;
            default:             bts_on_api(&msg); break;
            }
        }
        tick();
    }
}

/* --- stack callbacks (Bluetooth task context) ---------------------------------------------------- */

static void log_all_sink_caps(const esp_a2d_cb_param_t *p)
{
    const struct a2d_report_snk_all_codec_caps_param *c = &p->a2d_report_snk_all_codec_caps_stat;
    msg_t msg = { .type = MSG_SNK_CAPS };
    portENTER_CRITICAL(&bts.lock);
    uint32_t rate = bts.rate;
    portEXIT_CRITICAL(&bts.lock);
    rate = bt_probe_rate(rate);
    msg.caps.n_eps = (uint8_t)c->sep_num;
    /* The stack lists only the sink endpoints it examined and kept: one the
       speaker reports in use (held by another source) is never asked for its
       codec, and a vendor codec without a local endpoint is dropped. With the
       stack's APPL trace at debug level, the stack logs every endpoint of the
       discovery. */
    ESP_LOGI(TAG, "speaker endpoints usable by this stack: %u (endpoints in use or of codecs not registered here "
                  "are not listed)", c->sep_num);
    for (unsigned i = 0; i < c->sep_num; i++) {
        const esp_a2d_mcc_t *mcc = &c->sep_mcc[i].mcc;
        char hex[64];
        bts_mcc_hex(mcc, hex, sizeof(hex));
        const char *kind = "other";
        const char *note = "";
        if (mcc->type == ESP_A2D_MCT_SBC) {
            kind = "SBC";
            msg.caps.has_sbc = true;
        } else if (mcc->type == ESP_A2D_MCT_M24) {
            kind = "AAC";
#if CODEC_AAC_ENABLED
            /* An AAC build sees the speaker's AAC endpoint on every link, with or without a local one. */
            msg.caps.aac_present = true;
            codec_aac_mcc_octets(mcc, msg.caps.aac_value);
            if (!codec_aac_peer_usable(msg.caps.aac_value, rate)) {
                note = " (not usable: MPEG-2 AAC LC, the rate and two channels needed)";
            }
#endif
        } else if (mcc->type == ESP_A2D_MCT_NON_A2DP) {
            const codec_ops_t *ops = codec_for_mcc(mcc);
            kind = ops != NULL ? ops->name : "vendor";
            codec_id_t id = bts_id_of_ops(ops);
            esp_a2d_mcc_t cfg;
            const esp_a2d_mcc_t *local = ops != NULL ? codec_local_caps(ops, rate) : NULL;
            /* present, and a configuration at our rate exists */
            if (id != CODEC_ID_COUNT && local != NULL && codec_vendor_select_cfg(local, mcc, &cfg)) {
                msg.caps.reported |= CODEC_ID_BIT(id);
                if (id == CODEC_ID_LDAC && mcc->cie.vendor_info.value_len >= 2) {
                    msg.caps.ldac_value[0] = mcc->cie.vendor_info.value[0];
                    msg.caps.ldac_value[1] = mcc->cie.vendor_info.value[1];
                }
            } else if (id != CODEC_ID_COUNT) {
                note = " (no configuration at our rate)";
            }
        }
        ESP_LOGI(TAG, "  speaker SEID %u: codec type 0x%02x %s%s  [%s]", c->sep_mcc[i].seid, (unsigned)mcc->type,
                 kind, note, hex);
        if (mcc->type == ESP_A2D_MCT_SBC) {
            const esp_a2d_cie_sbc_t *s = &mcc->cie.sbc_info;
            ESP_LOGI(TAG, "    SBC sf 0x%x ch 0x%x blocks 0x%x subbands 0x%x alloc 0x%x bitpool %u..%u",
                     s->samp_freq, s->ch_mode, s->block_len, s->num_subbands, s->alloc_mthd, s->min_bitpool,
                     s->max_bitpool);
        } else if (mcc->type == ESP_A2D_MCT_NON_A2DP) {
            const esp_a2d_cie_vendor_t *v = &mcc->cie.vendor_info;
            ESP_LOGI(TAG, "    vendor %02X %02X %02X %02X codec %02X %02X, %u value octets, first 0x%02x",
                     v->vendor_id[0], v->vendor_id[1], v->vendor_id[2], v->vendor_id[3], v->codec_id[0],
                     v->codec_id[1], v->value_len, v->value_len ? v->value[0] : 0);
        }
    }
    bts_post(&msg);
}

static void a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    if (event == ESP_A2D_REPORT_SNK_ALL_CODEC_CAPS_EVT) {
        /* the endpoint array is freed when this callback returns */
        log_all_sink_caps(param);
        return;
    }
    msg_t msg = { .type = MSG_A2D, .event = event };
    msg.a2d = *param;
    bts_post(&msg);
}

static void gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_BT_GAP_DISC_RES_EVT: {
        msg_t msg = { .type = MSG_DISC_RES };
        bts_disc_res_to_msg(param, &msg);
        bts_post(&msg);
        break;
    }
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT: {
        msg_t msg = { .type = MSG_DISC_STATE, .b = param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED };
        bts_post(&msg);
        break;
    }
    case ESP_BT_GAP_AUTH_CMPL_EVT: {
        if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "paired/authenticated with " BDA_FMT " \"%s\"", BDA_ARG(param->auth_cmpl.bda),
                     param->auth_cmpl.device_name);
        } else {
            ESP_LOGW(TAG, "authentication with " BDA_FMT " failed: status %d", BDA_ARG(param->auth_cmpl.bda),
                     param->auth_cmpl.stat);
        }
        msg_t msg = { .type = MSG_AUTH };
        memcpy(msg.auth.bda, param->auth_cmpl.bda, 6);
        msg.auth.stat = param->auth_cmpl.stat;
        bts_post(&msg);
        break;
    }
    case ESP_BT_GAP_PIN_REQ_EVT: {
        esp_bt_pin_code_t pin;
        uint8_t len = param->pin_req.min_16_digit ? 16 : 4;
        memset(pin, '0', sizeof(pin));
        ESP_LOGI(TAG, "legacy pairing: answering PIN with %u zeros", len);
        esp_bt_gap_pin_reply(param->pin_req.bda, true, len, pin);
        break;
    }
    case ESP_BT_GAP_CFM_REQ_EVT:
        ESP_LOGI(TAG, "pairing confirmation %06" PRIu32 " accepted", param->cfm_req.num_val);
        esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        break;
    case ESP_BT_GAP_KEY_NOTIF_EVT:
        ESP_LOGI(TAG, "pairing passkey %06" PRIu32, param->key_notif.passkey);
        break;
    case ESP_BT_GAP_KEY_REQ_EVT:
        ESP_LOGW(TAG, "speaker asks for a passkey; answering 000000");
        esp_bt_gap_ssp_passkey_reply(param->key_req.bda, true, 0);
        break;
    case ESP_BT_GAP_READ_RSSI_DELTA_EVT:
        portENTER_CRITICAL(&bts.lock);
        bts.rssi_valid = param->read_rssi_delta.stat == ESP_BT_STATUS_SUCCESS;
        bts.rssi = param->read_rssi_delta.rssi_delta;
        portEXIT_CRITICAL(&bts.lock);
        break;
    case ESP_BT_GAP_ACL_PKT_TYPE_CHANGED_EVT:
    case ESP_BT_GAP_SET_AFH_CHANNELS_EVT:
        bt_link_on_gap(event, param);
        break;
    case ESP_BT_GAP_MODE_CHG_EVT:
        ESP_LOGI(TAG, "link power mode %d", param->mode_chg.mode);
        break;
    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT: {
        ESP_LOGI(TAG, "ACL to " BDA_FMT " up, status 0x%x", BDA_ARG(param->acl_conn_cmpl_stat.bda),
                 param->acl_conn_cmpl_stat.stat);
        if (param->acl_conn_cmpl_stat.stat == ESP_BT_STATUS_SUCCESS) {
            msg_t msg = { .type = MSG_ACL };
            memcpy(msg.acl.bda, param->acl_conn_cmpl_stat.bda, 6);
            msg.acl.up = true;
            bts_post(&msg);
        }
        break;
    }
    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT: {
        ESP_LOGI(TAG, "ACL to " BDA_FMT " down, reason 0x%x", BDA_ARG(param->acl_disconn_cmpl_stat.bda),
                 param->acl_disconn_cmpl_stat.reason);
        msg_t msg = { .type = MSG_ACL };
        memcpy(msg.acl.bda, param->acl_disconn_cmpl_stat.bda, 6);
        msg.acl.up = false;
        bts_post(&msg);
        break;
    }
    default:
        ESP_LOGD(TAG, "GAP event %d", event);
        break;
    }
}

/* --- public API ----------------------------------------------------------------------------------------- */

#define RETURN_ON_ERR(expr)                                              \
    do {                                                                 \
        esp_err_t err_ = (expr);                                         \
        if (err_ != ESP_OK) {                                            \
            ESP_LOGE(TAG, "%s: %s", #expr, esp_err_to_name(err_));       \
            return err_;                                                 \
        }                                                                \
    } while (0)

esp_err_t bt_source_init(const bt_source_config_t *cfg)
{
    if (cfg == NULL || bts.q != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
#if CONFIG_BT_LOG_APPL_TRACE_LEVEL_DEBUG
    /* The stack's per-endpoint discovery lines are debug lines of this tag. */
    esp_log_level_set("BT_APPL", ESP_LOG_DEBUG);
#endif
    bts.event_cb = cfg->event_cb;
    bts.event_ctx = cfg->event_ctx;
    strlcpy(bts.device_name, cfg->device_name ? cfg->device_name : BT_SOURCE_DEFAULT_DEVICE_NAME,
            sizeof(bts.device_name));
    strlcpy(bts.target_name, cfg->target_name ? cfg->target_name : "", sizeof(bts.target_name));
    if (cfg->target_addr != NULL) {
        memcpy(bts.target_addr, cfg->target_addr, 6);
        bts.target_addr_valid = true;
    }
    bts.pref = cfg->codec_pref > BT_SOURCE_CODEC_PREF_AAC ? BT_SOURCE_CODEC_PREF_AUTO : cfg->codec_pref;
    bts.rate = cfg->pipe != NULL ? audio_pipe_rate(cfg->pipe) : CODEC_RATE_44K;
    bts.pipe_bits = cfg->pipe != NULL ? audio_pipe_bits(cfg->pipe) : 16;
    if (cfg->base_rate_hz != 0) {
        bts.rate = cfg->base_rate_hz;
    }
    if (bts.rate != CODEC_RATE_44K && bts.rate != CODEC_RATE_48K) {
        ESP_LOGE(TAG, "audio rate %" PRIu32 " Hz not supported", bts.rate);
        return ESP_ERR_INVALID_ARG;
    }
#if CODEC_LDAC_ENABLED
    /* Before the endpoints are registered: no link exists yet. */
    bts.ldac_sf = cfg->ldac_rates;
    bts.ldac_want_hz = cfg->ldac_start_rate_hz;
    codec_ldac_set_local_rates(bts.ldac_sf, bts.ldac_want_hz);
#endif
#if CODEC_AAC_ENABLED
    /* AAC takes its work block at open and gives it back at close (codec_area.h). */
    ESP_LOGI(TAG, "AAC work block: %u B internal, while AAC is open", (unsigned)codec_area_bytes());
    /* AAC's library calls run on a helper task beside the stream task. */
    codec_aac_set_task(cfg->stream_core, cfg->stream_priority);
#endif
    bt_stream_set_pipe(cfg->pipe);
    bts.pipe_done = xSemaphoreCreateBinary();
    if (bts.pipe_done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    bts.seps_dirty = true;
    bts.backoff_ms = BACKOFF_MIN_MS;
    bts.reported = BT_SOURCE_STATE_IDLE;
    bts.mem_valid = bt_nvs_load_peer(bts.mem_addr, bts.mem_name, sizeof(bts.mem_name));
    if (bts.mem_valid) {
        ESP_LOGI(TAG, "remembered speaker " BDA_FMT " \"%s\"", BDA_ARG(bts.mem_addr), bts.mem_name);
    }
    bts.ldac_ceil = 0xff;
    bts.rec_valid = bt_nvs_load_caps(&bts.rec);
    if (bts.rec_valid) {
        ESP_LOGI(TAG, "codec record of " BDA_FMT " at %" PRIu32 " Hz: probed 0x%02x, present 0x%02x%s",
                 BDA_ARG(bts.rec.addr), bts.rec.rate_hz, bts.rec.caps.probed, bts.rec.caps.has,
                 bts.rec.build_mask != codec_build_mask() ? " (written by a build with other codecs: not used)" : "");
    }
    bt_logtap_keep_tag_levels();
#if CONFIG_BT_SOURCE_LINK_POLICY
    bcp_role_init(&bts_lp.role, true);
    bcp_page_init(&bts_lp.page, bts_now_ms());
    bcp_short_reset(&bts_lp.shrt);
    bts_lp.radio.role = 0xff;
    {
        uint8_t blob[BCP_RECORD_LEN];
        size_t n = bt_nvs_load_radio(blob, sizeof(blob));
        bts_lp.rec_valid = n > 0 && bcp_record_unpack(blob, n, &bts_lp.rec);
        if (bts_lp.rec_valid) {
            ESP_LOGI(TAG,
                     "link record of " BDA_FMT ": capacity %u.%u%s, level %u, mode %u/%u, role outcome %u, "
                     "top level failed in %u streams",
                     BDA_ARG(bts_lp.rec.addr), bts_lp.rec.cap_c10 / 10, bts_lp.rec.cap_c10 % 10,
                     bts_lp.rec.cap_exact ? "" : " (lower bound)", bts_lp.rec.level, bts_lp.rec.mode, bts_lp.rec.period,
                     bts_lp.rec.role_outcome, bts_lp.rec.top_fails);
        }
    }
#endif
#if CODEC_LDAC_ENABLED
    if (!bt_source_log_signals()) {
        ESP_LOGW(TAG, "LDAC rate control: queue-full signal only (the stack's log lines are not in this build)");
    }
#endif

    bt_link_reset_info();
    /* The task queue is a buffer of events from the stack's tasks (never
     * from an interrupt): in PSRAM when there is one, so the internal heap
     * keeps its room for working memory. */
    bts.q = xQueueCreateWithCaps(QUEUE_LEN, sizeof(msg_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (bts.q == NULL) {
        bts.q = xQueueCreate(QUEUE_LEN, sizeof(msg_t));
    }
    if (bts.q == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (bts_disc_mx == NULL) {
        bts_disc_mx = xSemaphoreCreateMutexStatic(&bts_disc_mx_buf);
    }
    RETURN_ON_ERR(bt_stream_init(cfg->stream_core, cfg->stream_priority));

    /* Classic only: hand the BLE controller memory back to the heap. */
    RETURN_ON_ERR(esp_bt_controller_mem_release(ESP_BT_MODE_BLE));
    esp_bt_controller_config_t ctrl_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    RETURN_ON_ERR(esp_bt_controller_init(&ctrl_cfg));
    RETURN_ON_ERR(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    /* before anything transmits: inquiry and paging use the power set here */
    bt_link_apply_tx_power();
    esp_bluedroid_config_t bd_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    bd_cfg.ssp_en = true;
    RETURN_ON_ERR(esp_bluedroid_init_with_cfg(&bd_cfg));
    RETURN_ON_ERR(esp_bluedroid_enable());

    RETURN_ON_ERR(esp_bt_gap_set_device_name(bts.device_name));
    RETURN_ON_ERR(esp_bt_gap_register_callback(gap_cb));
    bt_link_apply_afh();

    /* An audio source: Audio/Video major class, capturing and audio service bits. */
    esp_bt_cod_t cod = { 0 };
    cod.major = ESP_BT_COD_MAJOR_DEV_AV;
    cod.minor = 0x0A; /* HiFi audio device */
    cod.service = ESP_BT_COD_SRVC_CAPTURING | ESP_BT_COD_SRVC_AUDIO;
    RETURN_ON_ERR(esp_bt_gap_set_cod(cod, ESP_BT_INIT_COD));

    /* Secure Simple Pairing without input or output ("just works"); legacy PIN 0000. */
    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;
    RETURN_ON_ERR(esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof(iocap)));
    esp_bt_pin_code_t pin;
    memset(pin, '0', sizeof(pin));
    RETURN_ON_ERR(esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_FIXED, 4, pin));

    /* AVRCP: controller for absolute volume, target for the speaker's buttons. */
    RETURN_ON_ERR(esp_avrc_ct_register_callback(bts_avrc_ct_cb));
    RETURN_ON_ERR(esp_avrc_ct_init());
    RETURN_ON_ERR(esp_avrc_tg_register_callback(bts_avrc_tg_cb));
    esp_avrc_tg_cfg_t tg_cfg = ESP_AVRC_TG_CFG_DEFAULT();
    RETURN_ON_ERR(esp_avrc_tg_init_with_cfg(&tg_cfg));
    esp_avrc_psth_bit_mask_t psth = { 0 };
    if (esp_avrc_tg_get_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_ALLOWED_CMD, &psth) == ESP_OK) {
        esp_avrc_tg_set_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD, &psth);
    }

    RETURN_ON_ERR(esp_a2d_register_callback(a2d_cb));
    RETURN_ON_ERR(esp_a2d_source_init());

    /* Connectable so the speaker can reconnect to us; not discoverable outside a pairing window. */
    RETURN_ON_ERR(esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE));

    const uint8_t *own = esp_bt_dev_get_address();
    if (own != NULL) {
        ESP_LOGI(TAG, "own address " BDA_FMT ", name \"%s\"", BDA_ARG(own), bts.device_name);
    }

    if (xTaskCreatePinnedToCore(bt_source_task, "bt_source", TASK_STACK, NULL, TASK_PRIO, &bts.task, TASK_CORE) !=
        pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
