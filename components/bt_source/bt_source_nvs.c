/*
 * The address found by inquiry, kept in a small NVS entry of our own so a
 * reboot reconnects without searching again. The settings component may keep
 * its own copy (BT_SOURCE_EVT_PEER_FOUND); this one only covers the time
 * until it does.
 *
 * Also the speaker's codec record (codec_caps_record_t, key peer_caps): what
 * the links so far showed of its codecs, so a known speaker connects without
 * a probe reconnect.
 *
 * With the link policy, the speaker's record of what the coexistence
 * policy learned (key peer_radio, a versioned blob of bt_conn_policy.c).
 */

#include <string.h>

#include "esp_log.h"
#include "nvs.h"

#include "bt_source_priv.h"

static const char *TAG = "bt_source";

#define NVS_NS        "bt_source"
#define NVS_KEY_ADDR  "peer_addr"
#define NVS_KEY_NAME  "peer_name"
#define NVS_KEY_CAPS  "peer_caps"
#define NVS_KEY_RADIO "peer_radio"

bool bt_nvs_load_peer(uint8_t addr[6], char *name, size_t name_len)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = 6;
    bool ok = nvs_get_blob(h, NVS_KEY_ADDR, addr, &len) == ESP_OK && len == 6;
    if (ok && name != NULL && name_len > 0) {
        size_t n = name_len;
        if (nvs_get_str(h, NVS_KEY_NAME, name, &n) != ESP_OK) {
            name[0] = '\0';
        }
    }
    nvs_close(h);
    return ok;
}

void bt_nvs_store_peer(const uint8_t addr[6], const char *name)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, NVS_KEY_ADDR, addr, 6);
        if (err == ESP_OK) {
            err = nvs_set_str(h, NVS_KEY_NAME, name != NULL ? name : "");
        }
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "storing the peer address failed: %s", esp_err_to_name(err));
    }
}

void bt_nvs_forget_peer(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, NVS_KEY_ADDR);
        nvs_erase_key(h, NVS_KEY_NAME);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool bt_nvs_load_caps(codec_caps_record_t *rec)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = sizeof(*rec);
    bool ok = nvs_get_blob(h, NVS_KEY_CAPS, rec, &len) == ESP_OK && len == sizeof(*rec) &&
              rec->version == CODEC_CAPS_RECORD_VERSION;
    nvs_close(h);
    return ok;
}

void bt_nvs_store_caps(const codec_caps_record_t *rec)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, NVS_KEY_CAPS, rec, sizeof(*rec));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "storing the speaker's codec record failed: %s", esp_err_to_name(err));
    }
}

void bt_nvs_forget_caps(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_erase_key(h, NVS_KEY_CAPS) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
}

#if CONFIG_BT_SOURCE_LINK_POLICY
size_t bt_nvs_load_radio(uint8_t *blob, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    size_t n = len;
    bool ok = nvs_get_blob(h, NVS_KEY_RADIO, blob, &n) == ESP_OK && n <= len;
    nvs_close(h);
    return ok ? n : 0;
}

void bt_nvs_store_radio(const uint8_t *blob, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, NVS_KEY_RADIO, blob, len);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "storing the speaker's link record failed: %s", esp_err_to_name(err));
    }
}

void bt_nvs_forget_radio(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_erase_key(h, NVS_KEY_RADIO) == ESP_OK) {
            nvs_commit(h);
        }
        nvs_close(h);
    }
}
#endif
