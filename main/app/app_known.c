/*
 * The speakers the bridge has had an established audio link with
 * (cfg_known.h): the list in RAM, its load at start and its store.
 *
 * The list is in external RAM; a mutex guards it, so the status page's
 * reader copies it on the server's task without a critical section. The
 * store runs on the application task (its stack is internal) and only when
 * an entry is added or the order changes; its scratch is taken from
 * internal RAM for the write and given back.
 */

#include <string.h>

#include "esp_attr.h"
#include "esp_gap_bt_api.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#include "app_priv.h"
#include "bt_source.h"
#include "cfg_known.h"
#include "cfg_settings.h"

static const char *TAG = "known";

#if defined(CONFIG_BT_SMP_MAX_BONDS)
_Static_assert(CFG_KNOWN_MAX == CONFIG_BT_SMP_MAX_BONDS, "the list holds as many speakers as the stack keeps bonds");
#endif
_Static_assert((int)CFG_KNOWN_CODEC_SBC == (int)BT_SOURCE_CODEC_SBC &&
                   (int)CFG_KNOWN_CODEC_APTX == (int)BT_SOURCE_CODEC_APTX &&
                   (int)CFG_KNOWN_CODEC_APTX_HD == (int)BT_SOURCE_CODEC_APTX_HD &&
                   (int)CFG_KNOWN_CODEC_LDAC == (int)BT_SOURCE_CODEC_LDAC &&
                   (int)CFG_KNOWN_CODEC_AAC == (int)BT_SOURCE_CODEC_AAC,
               "cfg_known.h codec numbers follow bt_source_codec_t");

EXT_RAM_BSS_ATTR static cfg_known_list_t s_list;
static SemaphoreHandle_t s_mx;
static StaticSemaphore_t s_mx_buf;

static void lock(void) { xSemaphoreTake(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mx); }

/* Application task. A store that fails is tried again with the next change. */
static void store(void)
{
    uint8_t *buf = heap_caps_malloc(CFG_KNOWN_BLOB_LEN, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        ESP_LOGW(TAG, "not stored: no memory for the write");
        return;
    }
    lock();
    esp_err_t err = cfg_known_store(&s_list, buf);
    unlock();
    heap_caps_free(buf);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "not stored: %s", esp_err_to_name(err));
    }
}

/* Whether the stack holds a bond for addr (start-up, after bt_source_init()). */
static bool stack_bonded(const uint8_t addr[6])
{
    esp_bd_addr_t list[CFG_KNOWN_MAX];
    int n = esp_bt_gap_get_bond_device_num();
    if (n <= 0) {
        return false;
    }
    if (n > (int)CFG_KNOWN_MAX) {
        n = CFG_KNOWN_MAX;
    }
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

void app_known_start(void)
{
    s_mx = xSemaphoreCreateMutexStatic(&s_mx_buf);
    uint8_t *buf = heap_caps_malloc(CFG_KNOWN_BLOB_LEN, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        ESP_LOGW(TAG, "not loaded: no memory for the read");
        return;
    }
    esp_err_t err = cfg_known_load(&s_list, buf);
    heap_caps_free(buf);
    if (err == ESP_ERR_INVALID_SIZE) {
        ESP_LOGW(TAG, "the stored list does not read; it starts empty");
    } else if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "not loaded: %s", esp_err_to_name(err));
    }
    if (err != ESP_ERR_NOT_FOUND) {
        return;
    }
    /* Nothing stored yet: the current target is the first entry if it has had a link. */
    uint8_t addr[6];
    char name[CFG_SPEAKER_NAME_MAX];
    const bool have = cfg_get_speaker_addr(addr);
    cfg_get_speaker_name(name);
    if (cfg_known_migrate(&s_list, have, addr, name, have && stack_bonded(addr))) {
        store();
    }
}

void app_known_link_up(void)
{
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    if (!st.peer_valid) {
        return;
    }
    /* The name: the target's stored one, or what the last search saw; else the entry keeps its own. */
    char name[CFG_SPEAKER_NAME_MAX > BT_DISC_NAME_MAX ? CFG_SPEAKER_NAME_MAX : BT_DISC_NAME_MAX];
    uint8_t target[6];
    name[0] = '\0';
    if (cfg_get_speaker_addr(target) && memcmp(target, st.peer_addr, 6) == 0) {
        cfg_get_speaker_name(name);
    }
    if (name[0] == '\0' && !bt_source_disc_find(st.peer_addr, name, sizeof(name))) {
        name[0] = '\0';
    }
    lock();
    const bool changed = cfg_known_connected(&s_list, st.peer_addr, name);
    if (st.codec != BT_SOURCE_CODEC_NONE) {
        cfg_known_set_codec(&s_list, st.peer_addr, (uint8_t)st.codec);
    }
    unlock();
    if (changed) {
        ESP_LOGD(TAG, "list changed");
        store();
    }
}

void app_known_codec(bt_source_codec_t codec)
{
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    if (!st.peer_valid) {
        return;
    }
    lock();
    cfg_known_set_codec(&s_list, st.peer_addr, (uint8_t)codec);
    unlock();
}

void app_known_control(const uint8_t addr[6], bool matched)
{
    lock();
    cfg_known_set_control(&s_list, addr, matched ? CFG_KNOWN_CTL_MATCHED : CFG_KNOWN_CTL_NONE);
    unlock();
}

bool app_known_name(const uint8_t addr[6], char *name, size_t cap)
{
    lock();
    const int i = cfg_known_find(&s_list, addr);
    if (i >= 0 && cap > 0) {
        strlcpy(name, s_list.e[i].name, cap);
    }
    unlock();
    return i >= 0;
}

void app_known_get(cfg_known_list_t *out)
{
    lock();
    memcpy(out, &s_list, sizeof(*out));
    unlock();
}
