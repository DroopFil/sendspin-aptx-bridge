/*
 * Inquiry: the search for the target speaker by name, the device search
 * for display (bt_disc_list.h), and the bonded addresses other tasks read.
 *
 * Part of the bt_source task (bt_source.c); shared state in bt_source_int.h.
 */

#include <ctype.h>
#include <inttypes.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_gap_bt_api.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "bt_source_int.h"

static const char *TAG = "bt_source";

static bool name_matches(const char *name, const char *pattern)
{
    if (pattern == NULL || pattern[0] == '\0' || name == NULL) {
        return false;
    }
    size_t nl = strlen(name), pl = strlen(pattern);
    for (size_t i = 0; i + pl <= nl; i++) {
        size_t j = 0;
        while (j < pl && tolower((unsigned char)name[i + j]) == tolower((unsigned char)pattern[j])) {
            j++;
        }
        if (j == pl) {
            return true;
        }
    }
    return false;
}

/*
 * Bonded addresses for readers on other tasks (the status page): copied
 * from the stack on this task, so a reader neither calls into the stack nor
 * waits for its storage.
 */
#define BOND_CACHE_MAX 8
static uint8_t s_bonds[BOND_CACHE_MAX][6];   /* under bts.lock */
static uint8_t s_bonds_n;
int64_t bts_bonds_next_us;

void bts_bonds_refresh(void)
{
    esp_bd_addr_t list[BOND_CACHE_MAX];
    int n = esp_bt_gap_get_bond_device_num();
    if (n > BOND_CACHE_MAX) {
        n = BOND_CACHE_MAX;
    }
    if (n < 0 || (n > 0 && esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK)) {
        n = 0;
    }
    portENTER_CRITICAL(&bts.lock);
    memcpy(s_bonds, list, (size_t)n * 6);
    s_bonds_n = (uint8_t)n;
    portEXIT_CRITICAL(&bts.lock);
}

/*
 * Search for display (bt_disc_list.h): an inquiry that only lists what
 * answers. The list is in external RAM; the page's reader copies it under
 * bts_disc_mx, a mutex, so no critical section spans the copy.
 */
#define DISC_LIST_LEN 8                        /* x 1.28 s */
#define DISC_LIST_LIMIT_US ((DISC_LIST_LEN * 1280LL + 5000) * 1000)
EXT_RAM_BSS_ATTR static bt_disc_list_t s_disc;
SemaphoreHandle_t bts_disc_mx;
StaticSemaphore_t bts_disc_mx_buf;
bool bts_disc_active;                            /* this task's inquiry is the display search */
bool bts_disc_draining;                          /* cancelled; the stack's end of it has not come yet */
int64_t bts_disc_until_us;                       /* time limit of the search, then of the draining */
#define DISC_DRAIN_US (2 * 1000000LL)

/* Connection attempts wait while the display search holds the inquiry. */
bool bts_disc_holds_radio(void)
{
    return bts_disc_active || bts_disc_draining;
}

static void disc_lock(void)
{
    xSemaphoreTake(bts_disc_mx, portMAX_DELAY);
}

static void disc_unlock(void)
{
    xSemaphoreGive(bts_disc_mx);
}

/* Ends a running display search (the stack's own end, the time limit, or an interruption). */
void bts_disc_list_end(bt_disc_why_t why, bool cancel)
{
    if (!bts_disc_active) {
        return;
    }
    bts_disc_active = false;
    if (cancel) {
        esp_bt_gap_cancel_discovery();
        bts_disc_draining = true;   /* a new inquiry must not start before the stack ends this one */
        bts_disc_until_us = esp_timer_get_time() + DISC_DRAIN_US;
    }
    disc_lock();
    bt_disc_end(&s_disc, why);
    const unsigned n = s_disc.n;
    const uint32_t dropped = s_disc.dropped;
    disc_unlock();
    ESP_LOGI(TAG, "device search ended (%s): %u devices%s", why == BT_DISC_WHY_NONE ? "done" : bt_disc_why_text(why),
             n, dropped ? ", more not listed" : "");
}

void bts_log_bonded(void)
{
    int n = esp_bt_gap_get_bond_device_num();
    esp_bd_addr_t list[8];
    if (n > 8) {
        n = 8;
    }
    if (n <= 0 || esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) {
        ESP_LOGI(TAG, "no paired devices stored");
        return;
    }
    for (int i = 0; i < n; i++) {
        ESP_LOGI(TAG, "paired device %d: " BDA_FMT, i, BDA_ARG(list[i]));
    }
}

void bts_start_inquiry(void)
{
    bts.found_valid = false;
    bts.seen_n = 0;
    esp_err_t err = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, INQUIRY_LEN, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "inquiry start failed: %s", esp_err_to_name(err));
        bts_schedule_retry(INQUIRY_PAUSE_MS);
        return;
    }
    bts.m = M_INQUIRY;
    ESP_LOGI(TAG, "searching for a speaker named like \"%s\"", bts.target_name);
}

void bts_on_disc_res(const msg_t *msg)
{
    if (bts_disc_active) {
        disc_lock();
        bt_disc_add(&s_disc, msg->disc.bda, msg->disc.name, msg->disc.rssi, msg->disc.cod);
        disc_unlock();
        return;
    }
    if (bts.m != M_INQUIRY) {
        return;
    }
    bool match = name_matches(msg->disc.name, bts.target_name);
    /* one line per device and inquiry; the controller reports a device several times */
    for (unsigned i = 0; i < bts.seen_n; i++) {
        if (memcmp(bts.seen[i], msg->disc.bda, 6) == 0 && !match) {
            return;
        }
    }
    if (bts.seen_n < sizeof(bts.seen) / sizeof(bts.seen[0]) && msg->disc.name[0] != '\0') {
        memcpy(bts.seen[bts.seen_n++], msg->disc.bda, 6);
    }
    ESP_LOGI(TAG, "found " BDA_FMT " \"%s\" cod 0x%06" PRIx32 " rssi %d%s", BDA_ARG(msg->disc.bda), msg->disc.name,
             msg->disc.cod, msg->disc.rssi, match ? "  <- target" : "");
    if (match && !bts.found_valid) {
#if CONFIG_BT_SOURCE_LINK_POLICY
        bts_lp_sink_seen();
#endif
        memcpy(bts.found_addr, msg->disc.bda, 6);
        strlcpy(bts.found_name, msg->disc.name, sizeof(bts.found_name));
        bts.found_valid = true;
        esp_bt_gap_cancel_discovery();
    }
}

void bts_on_disc_state(bool started)
{
    if (!started && bts_disc_active) {
        bts_disc_list_end(BT_DISC_WHY_NONE, false);
        return;
    }
    if (!started && bts_disc_draining) {
        bts_disc_draining = false;
        return;
    }
    if (started || bts.m != M_INQUIRY) {
        return;
    }
    if (bts.found_valid) {
        bts_page(bts.found_addr);
    } else {
        ESP_LOGI(TAG, "speaker not found; searching again in %d s", INQUIRY_PAUSE_MS / 1000);
        bts_schedule_retry(INQUIRY_PAUSE_MS);
    }
}

void bts_on_disc_list(bool force)
{
    const bt_disc_req_t r = {
        .ready = bts.a2d_ready,
        .streaming = bts.media != MEDIA_IDLE || bt_stream_running() || STANDIN_ON(),
        .connecting = bts.m == M_PAGING || bts.m == M_INQUIRY || bts.m == M_DISCONNECTING || bts_disc_draining,
        .force = force,
    };
    disc_lock();
    bt_disc_why_t why = bt_disc_begin(&s_disc, &r);
    disc_unlock();
    if (why != BT_DISC_WHY_NONE) {
        ESP_LOGI(TAG, "device search refused: %s", bt_disc_why_text(why));
        return;
    }
    esp_err_t err = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, DISC_LIST_LEN, 0);
    if (err != ESP_OK) {
        disc_lock();
        bt_disc_refuse(&s_disc, BT_DISC_WHY_START_FAILED);
        disc_unlock();
        ESP_LOGW(TAG, "device search: %s", esp_err_to_name(err));
        return;
    }
    bts_disc_active = true;
    bts_disc_until_us = bts_now_us() + DISC_LIST_LIMIT_US;
    bts_bonds_refresh();
    ESP_LOGI(TAG, "device search started%s (list only; the target is not changed)", r.streaming ? " during a stream" : "");
}

void bts_disc_res_to_msg(const esp_bt_gap_cb_param_t *param, msg_t *msg)
{
    memcpy(msg->disc.bda, param->disc_res.bda, 6);
    msg->disc.rssi = -128;
    for (int i = 0; i < param->disc_res.num_prop; i++) {
        const esp_bt_gap_dev_prop_t *p = &param->disc_res.prop[i];
        switch (p->type) {
        case ESP_BT_GAP_DEV_PROP_COD:
            msg->disc.cod = *(const uint32_t *)p->val;
            break;
        case ESP_BT_GAP_DEV_PROP_RSSI:
            msg->disc.rssi = *(const int8_t *)p->val;
            break;
        case ESP_BT_GAP_DEV_PROP_BDNAME:
            if (msg->disc.name[0] == '\0') {
                size_t n = (size_t)p->len < sizeof(msg->disc.name) - 1 ? (size_t)p->len : sizeof(msg->disc.name) - 1;
                memcpy(msg->disc.name, p->val, n);
                msg->disc.name[n] = '\0';
            }
            break;
        case ESP_BT_GAP_DEV_PROP_EIR: {
            uint8_t len = 0;
            uint8_t *n = esp_bt_gap_resolve_eir_data(p->val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &len);
            if (n == NULL) {
                n = esp_bt_gap_resolve_eir_data(p->val, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &len);
            }
            if (n != NULL) {
                size_t c = len < sizeof(msg->disc.name) - 1 ? len : sizeof(msg->disc.name) - 1;
                memcpy(msg->disc.name, n, c);
                msg->disc.name[c] = '\0';
            }
            break;
        }
        default:
            break;
        }
    }
}

esp_err_t bt_source_scan(void)
{
    return bts_post_simple(MSG_SCAN, 0, false);
}

esp_err_t bt_source_disc_start(bool force)
{
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    msg_t msg = { .type = MSG_DISC_LIST, .b = force };
    bts_post(&msg);
    return ESP_OK;
}

void bt_source_disc_get(bt_disc_list_t *out)
{
    if (bts_disc_mx == NULL) {
        memset(out, 0, sizeof(*out));
        return;
    }
    disc_lock();
    *out = s_disc;
    disc_unlock();
}

bool bt_source_disc_find(const uint8_t addr[6], char *name, size_t cap)
{
    if (bts_disc_mx == NULL) {
        return false;
    }
    disc_lock();
    const bt_disc_dev_t *d = bt_disc_find(&s_disc, addr);
    if (d != NULL && name != NULL && cap > 0) {
        bt_disc_copy_name(name, cap, d->name);
    }
    disc_unlock();
    return d != NULL;
}

bool bt_source_bonded(const uint8_t addr[6])
{
    bool found = false;
    portENTER_CRITICAL(&bts.lock);
    for (unsigned i = 0; i < s_bonds_n && !found; i++) {
        found = memcmp(s_bonds[i], addr, 6) == 0;
    }
    portEXIT_CRITICAL(&bts.lock);
    return found;
}

void bt_source_get_pair_info(bt_source_pair_info_t *out)
{
    memset(out, 0, sizeof(*out));
    const int64_t now = bts_now_us();
    portENTER_CRITICAL(&bts.lock);
    out->last_disc = bts.last_disc;
    const int64_t until = bts.discoverable_until_us;
    out->bonds = s_bonds_n;
    portEXIT_CRITICAL(&bts.lock);
    /* written by the task without the lock: a torn read can only give a bounded wrong figure */
    const int64_t left = until > now ? (until - now + 999999) / 1000000 : 0;
    out->pairing_window_s = left > 3600 ? 3600u : (uint32_t)left;
}

esp_err_t bt_source_pairing_window(uint32_t seconds)
{
    return bts_post_simple(MSG_PAIRING, seconds, false);
}
