/*
 * spk_tr_rfcomm: the serial-port (RFCOMM) transport of the control channel
 * (see spk_transport.h and docs/SPEAKER_PROTOCOL.md).
 *
 * The channel runs over the existing ACL link and bond of the audio
 * connection. The server channel is looked up through SDP at every open, in
 * both octet orders of the 128-bit UUID, because a speaker may move its
 * service between channels from one opening to the next. The stack's SPP
 * and SDP parts are started at the first connect, never before.
 *
 * Threads: the SPP and SDP callbacks run in the stack's task. They only
 * copy what arrives, set event bits and pass the channel events on to the
 * service. connect() runs in the caller's task and blocks until the channel
 * is open or has failed. The lines on each step of the lookup are
 * development diagnostics (spk_diag.h); a released image warns on failures
 * only.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_sdp_api.h"
#include "esp_spp_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include "spk_diag.h"
#include "spk_transport.h"

static const char *TAG = "spk";

#define SDP_TIMEOUT_MS    10000
#define OPEN_TIMEOUT_MS   10000
#define INIT_TIMEOUT_MS   3000

#define EVT_SPP_INIT   BIT0
#define EVT_SDP_INIT   BIT1
#define EVT_SDP_DONE   BIT2
#define EVT_SPP_DISC   BIT3
#define EVT_OPEN       BIT4
#define EVT_FAIL       BIT5

static EventGroupHandle_t s_evt;
static const spk_transport_events_t *s_ev;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static bool s_stack_up;           /* caller's task only */
/* Under s_mux. */
static bool s_open;
static uint32_t s_handle;
static uint8_t s_open_scn;
static uint8_t s_try_scn;         /* channel of the open in progress */

/* Results of the lookups, written by the callbacks before their event bit. */
static int s_sdp_scn;
static char s_sdp_name[33];
static int s_sdp_records;
static int s_sdp_status;
static uint8_t s_disc_num;
static uint8_t s_disc_scn[ESP_SPP_MAX_SCN];
/* channel names of a discovery: read only by the caller, so external RAM */
EXT_RAM_BSS_ATTR static char s_disc_name[ESP_SPP_MAX_SCN][24];
static int s_disc_status;
static int s_open_status;

/* --- Callbacks (stack task) ---------------------------------------------------------------- */

static void spp_cb(esp_spp_cb_event_t event, esp_spp_cb_param_t *p)
{
    switch (event) {
    case ESP_SPP_INIT_EVT:
        if (p->init.status == ESP_SPP_SUCCESS) {
            xEventGroupSetBits(s_evt, EVT_SPP_INIT);
        } else {
            ESP_LOGE(TAG, "SPP init failed: %d", p->init.status);
        }
        break;
    case ESP_SPP_DISCOVERY_COMP_EVT:
        s_disc_status = p->disc_comp.status;
        s_disc_num = 0;
        if (p->disc_comp.status == ESP_SPP_SUCCESS) {
            uint8_t n = p->disc_comp.scn_num < ESP_SPP_MAX_SCN ? p->disc_comp.scn_num : ESP_SPP_MAX_SCN;
            for (uint8_t i = 0; i < n; i++) {
                s_disc_scn[i] = p->disc_comp.scn[i];
                const char *nm = p->disc_comp.service_name[i];
                snprintf(s_disc_name[i], sizeof(s_disc_name[i]), "%s", nm ? nm : "");
            }
            s_disc_num = n;
        }
        xEventGroupSetBits(s_evt, EVT_SPP_DISC);
        break;
    case ESP_SPP_CL_INIT_EVT:
        if (p->cl_init.status != ESP_SPP_SUCCESS) {
            s_open_status = p->cl_init.status;
            xEventGroupSetBits(s_evt, EVT_FAIL);
        }
        break;
    case ESP_SPP_OPEN_EVT:
        s_open_status = p->open.status;
        if (p->open.status == ESP_SPP_SUCCESS) {
            taskENTER_CRITICAL(&s_mux);
            s_open = true;
            s_handle = p->open.handle;
            s_open_scn = s_try_scn;
            taskEXIT_CRITICAL(&s_mux);
            ESP_LOGI(TAG, "control channel open (handle %" PRIu32 ")", p->open.handle);
            if (s_ev && s_ev->opened) {
                s_ev->opened();
            }
            xEventGroupSetBits(s_evt, EVT_OPEN);
        } else {
            xEventGroupSetBits(s_evt, EVT_FAIL);
        }
        break;
    case ESP_SPP_CLOSE_EVT: {
        taskENTER_CRITICAL(&s_mux);
        bool was_open = s_open && p->close.handle == s_handle;
        if (was_open) {
            s_open = false;
            s_open_scn = 0;
        }
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "control channel closed (%s, port status 0x%" PRIx32 ")",
                 p->close.async ? "by the speaker or link loss" : "by us", p->close.port_status);
        if (was_open && s_ev && s_ev->closed) {
            s_ev->closed(p->close.async);
        }
        xEventGroupSetBits(s_evt, EVT_FAIL);
        break;
    }
    case ESP_SPP_DATA_IND_EVT:
        if (p->data_ind.status == ESP_SPP_SUCCESS && p->data_ind.len > 0 && s_ev && s_ev->data) {
            s_ev->data(p->data_ind.data, p->data_ind.len);
        }
        break;
    default:
        break;
    }
}

static void sdp_cb(esp_sdp_cb_event_t event, esp_sdp_cb_param_t *p)
{
    switch (event) {
    case ESP_SDP_INIT_EVT:
        if (p->init.status == ESP_SDP_SUCCESS) {
            xEventGroupSetBits(s_evt, EVT_SDP_INIT);
        } else {
            ESP_LOGE(TAG, "SDP init failed: %d", p->init.status);
        }
        break;
    case ESP_SDP_SEARCH_COMP_EVT:
        s_sdp_status = p->search.status;
        s_sdp_records = p->search.record_count;
        s_sdp_scn = -1;
        s_sdp_name[0] = '\0';
        for (int i = 0; i < p->search.record_count; i++) {
            const esp_bluetooth_sdp_hdr_overlay_t *h = &p->search.records[i].hdr;
            if (h->rfcomm_channel_number > 0) {
                s_sdp_scn = h->rfcomm_channel_number;
                size_t n = h->service_name ? h->service_name_length : 0;
                if (n >= sizeof(s_sdp_name)) {
                    n = sizeof(s_sdp_name) - 1;
                }
                /* The name is not terminated and may end in padding: keep
                 * printable characters up to the first other one. */
                size_t k = 0;
                while (k < n && h->service_name[k] >= 0x20 && h->service_name[k] < 0x7F) {
                    s_sdp_name[k] = h->service_name[k];
                    k++;
                }
                s_sdp_name[k] = '\0';
                break;
            }
        }
        xEventGroupSetBits(s_evt, EVT_SDP_DONE);
        break;
    default:
        break;
    }
}

/* --- Caller's task ------------------------------------------------------------------------- */

static bool wait_bits(EventBits_t bits, uint32_t ms, EventBits_t *got)
{
    EventBits_t b = xEventGroupWaitBits(s_evt, bits, pdTRUE, pdFALSE, pdMS_TO_TICKS(ms));
    if (got) {
        *got = b;
    }
    return (b & bits) != 0;
}

static esp_err_t stack_up(void)
{
    if (s_stack_up) {
        return ESP_OK;
    }
    if (s_evt == NULL) {
        s_evt = xEventGroupCreate();
        if (s_evt == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    xEventGroupClearBits(s_evt, EVT_SPP_INIT | EVT_SDP_INIT);
    esp_err_t err = esp_spp_register_callback(spp_cb);
    if (err == ESP_OK) {
        /* Callback mode; basic L2CAP mode (what phones use towards the
         * speaker); a small transmit buffer, the requests are a few octets. */
        esp_spp_cfg_t cfg = { .mode = ESP_SPP_MODE_CB, .enable_l2cap_ertm = false, .tx_buffer_size = 256 };
        err = esp_spp_enhanced_init(&cfg);
    }
    if (err == ESP_OK && !wait_bits(EVT_SPP_INIT, INIT_TIMEOUT_MS, NULL)) {
        err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK) {
        err = esp_sdp_register_callback(sdp_cb);
    }
    if (err == ESP_OK) {
        err = esp_sdp_init();
    }
    if (err == ESP_OK && !wait_bits(EVT_SDP_INIT, INIT_TIMEOUT_MS, NULL)) {
        err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK) {
        s_stack_up = true;
    } else {
        ESP_LOGW(TAG, "SPP/SDP start: %s", esp_err_to_name(err));
    }
    return err;
}

/* SDP search for the control service (uuid_be in network order), in the given octet order. */
static int sdp_lookup(const uint8_t *addr, const uint8_t *uuid_be, bool reversed)
{
    esp_bt_uuid_t u = { .len = ESP_UUID_LEN_128 };
    for (int i = 0; i < 16; i++) {
        u.uuid.uuid128[i] = uuid_be[reversed ? 15 - i : i];
    }
    xEventGroupClearBits(s_evt, EVT_SDP_DONE);
    esp_err_t err = esp_sdp_search_record((uint8_t *)addr, u);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SDP search not started: %s", esp_err_to_name(err));
        return -1;
    }
    if (!wait_bits(EVT_SDP_DONE, SDP_TIMEOUT_MS, NULL)) {
        SPK_TRACE("spk: SDP search timed out\n");
        return -1;
    }
    SPK_TRACE("spk: SDP search (%s order): status %d, %d record(s)%s%s%s\n", reversed ? "reversed" : "network",
           s_sdp_status, s_sdp_records, s_sdp_scn > 0 ? ", service \"" : "", s_sdp_scn > 0 ? s_sdp_name : "",
           s_sdp_scn > 0 ? "\"" : "");
    return s_sdp_scn;
}

/* Diagnostics when the control service is not found: list the channels of
 * Serial Port records, the only other RFCOMM services the stack can list. */
static void spp_list(const uint8_t *addr)
{
    xEventGroupClearBits(s_evt, EVT_SPP_DISC);
    if (esp_spp_start_discovery((uint8_t *)addr) != ESP_OK || !wait_bits(EVT_SPP_DISC, SDP_TIMEOUT_MS, NULL)) {
        printf("spk: serial port discovery failed or timed out\n");
        return;
    }
    printf("spk: serial port discovery: status %d, %u channel(s)\n", s_disc_status, s_disc_num);
    for (uint8_t i = 0; i < s_disc_num; i++) {
        printf("spk:   channel %u \"%s\"\n", s_disc_scn[i], s_disc_name[i]);
    }
}

static int tr_connect(const uint8_t addr[6], const spk_locator_t *loc, const spk_transport_events_t *ev)
{
    esp_err_t err = stack_up();
    if (err != ESP_OK) {
        return err;
    }
    s_ev = ev;
    /* Looked up at every open, never cached: a stale channel is refused. */
    int scn = loc->channel;
    if (scn <= 0) {
        if (loc->service_uuid_be == NULL) {
            return ESP_ERR_INVALID_ARG;
        }
        scn = sdp_lookup(addr, loc->service_uuid_be, false);
        if (scn <= 0) {
            scn = sdp_lookup(addr, loc->service_uuid_be, true);
        }
        if (scn <= 0) {
            if (SPK_DIAG) {
                spp_list(addr);
            }
            return ESP_ERR_NOT_FOUND;
        }
    }
    SPK_TRACE("spk: opening RFCOMM channel %d\n", scn);
    xEventGroupClearBits(s_evt, EVT_OPEN | EVT_FAIL);
    taskENTER_CRITICAL(&s_mux);
    s_try_scn = (uint8_t)scn;
    taskEXIT_CRITICAL(&s_mux);
    /* Authentication only: the audio link is already bonded and encrypted,
     * so this reuses its link key and never starts a new pairing. */
    err = esp_spp_connect(ESP_SPP_SEC_AUTHENTICATE, ESP_SPP_ROLE_MASTER, (uint8_t)scn, (uint8_t *)addr);
    if (err != ESP_OK) {
        return err;
    }
    EventBits_t got;
    if (!wait_bits(EVT_OPEN | EVT_FAIL, OPEN_TIMEOUT_MS, &got)) {
        return ESP_ERR_TIMEOUT;
    }
    if (!(got & EVT_OPEN)) {
        SPK_TRACE("spk: channel %d refused or closed (status %d)\n", scn, s_open_status);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static int tr_send(const uint8_t *data, size_t len)
{
    taskENTER_CRITICAL(&s_mux);
    bool open = s_open;
    uint32_t h = s_handle;
    taskEXIT_CRITICAL(&s_mux);
    if (!open) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_spp_write(h, (int)len, (uint8_t *)data);
}

static int tr_close(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool open = s_open;
    uint32_t h = s_handle;
    taskEXIT_CRITICAL(&s_mux);
    if (!open) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_spp_disconnect(h);
}

static unsigned tr_channel(void)
{
    taskENTER_CRITICAL(&s_mux);
    unsigned ch = s_open ? s_open_scn : 0;
    taskEXIT_CRITICAL(&s_mux);
    return ch;
}

const spk_transport_t spk_tr_rfcomm = {
    .name = "rfcomm",
    .connect = tr_connect,
    .send = tr_send,
    .close = tr_close,
    .channel = tr_channel,
};
