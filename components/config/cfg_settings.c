/* Settings store; see include/cfg_settings.h. Platform calls go through
 * cfg_port.h, so this file is also built by the host tests. */

#include "cfg_settings.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cfg_known.h"
#include "cfg_nvs_keys.h"
#include "cfg_port.h"
#include "cfg_table.h"

static const char *TAG = "cfg";

/* NVS keys: cfg_nvs_keys.h (shared with the recovery image). */

typedef struct {
    cfg_change_cb_t cb;
    void *ctx;
} listener_t;

static cache_t s_c;
static bool s_inited;
/* ESP_OK when the namespace is open; otherwise the reason it is not. */
static esp_err_t s_store_err = ESP_ERR_INVALID_STATE;
static listener_t s_listeners[CFG_MAX_LISTENERS];

/* ------------------------------------------------------------------------ */

static bool is_scalar(const cfg_desc_t *d)
{
    return d->type == CFG_T_U32 || d->type == CFG_T_BOOL || d->type == CFG_T_ENUM;
}

/* The cache field of a scalar row: a bool for BOOL, 4 bytes otherwise. */
static uint32_t field_get(const cache_t *c, const cfg_desc_t *d)
{
    const uint8_t *f = (const uint8_t *)c + d->off;
    if (d->type == CFG_T_BOOL) {
        return *(const bool *)f ? 1u : 0u;
    }
    uint32_t v;
    memcpy(&v, f, sizeof(v));
    return v;
}

static void field_put(cache_t *c, const cfg_desc_t *d, uint32_t v)
{
    uint8_t *f = (uint8_t *)c + d->off;
    if (d->type == CFG_T_BOOL) {
        *(bool *)f = v != 0;
    } else {
        memcpy(f, &v, sizeof(v));
    }
}

static void set_defaults(cache_t *c)
{
    memset(c, 0, sizeof(*c));
    uint8_t mac[6];
    cfg_port_get_mac(mac);
    cfg_default_player_name(mac, c->default_name);
    strcpy(c->name, c->default_name);
    c->name_is_default = true;
    for (int k = 0; k < K_COUNT; ++k) {
        const cfg_desc_t *d = &cfg_desc[k];
        if (is_scalar(d)) {
            field_put(c, d, d->dflt);
        }
    }
    c->bt_master = true;
}

static void warn_bad(const char *key, esp_err_t err)
{
    if (err == ESP_OK) {
        CFG_LOGW(TAG, "stored %s is invalid, using the default", key);
    } else {
        CFG_LOGW(TAG, "cannot read %s (%s), using the default", key, cfg_port_err_name(err));
    }
}

/* Loads a string; returns true when a valid value was stored. */
static bool load_str(const char *key, char *buf, size_t len, bool (*valid)(const char *))
{
    char tmp[CFG_SPEAKER_NAME_MAX];
    if (len > sizeof(tmp)) {
        len = sizeof(tmp);
    }
    esp_err_t err = cfg_port_get_str(key, tmp, len);
    if (err == ESP_ERR_NOT_FOUND) {
        return false;
    }
    if (err != ESP_OK || !valid(tmp)) {
        warn_bad(key, err);
        return false;
    }
    strcpy(buf, tmp);
    return true;
}

/* A scalar row's stored value into the cache, when it is there and valid. */
static void load_scalar(cache_t *c, const cfg_desc_t *d)
{
    uint32_t v;
    esp_err_t err = cfg_port_get_u32(d->nvs, &v);
    if (err == ESP_ERR_NOT_FOUND) {
        return;
    }
    if (err != ESP_OK || v < d->min || v > d->max || (d->valid != NULL && !d->valid(v))) {
        warn_bad(d->nvs, err);
        return;
    }
    field_put(c, d, v);
}

static bool ssid_or_empty_valid(const char *s)
{
    return s[0] == '\0' || cfg_ssid_valid(s);
}

static void load_wifi(cache_t *c)
{
    char ssid[CFG_SSID_MAX] = "";
    char pass[CFG_PASSWORD_MAX] = "";
    if (load_str(CFG_NVS_KEY_SSID, ssid, sizeof(ssid), ssid_or_empty_valid)) {
        load_str(CFG_NVS_KEY_PASS, pass, sizeof(pass), cfg_password_valid);
        strcpy(c->ssid, ssid);
        strcpy(c->password, pass);
    }
}

static void load_name(cache_t *c)
{
    if (load_str(CFG_NVS_KEY_NAME, c->name, sizeof(c->name), cfg_player_name_valid)) {
        c->name_is_default = false;
    }
}

static void load_speaker_addr(cache_t *c)
{
    uint8_t addr[6];
    esp_err_t err = cfg_port_get_blob(CFG_NVS_KEY_SPK_ADDR, addr, sizeof(addr));
    if (err == ESP_OK) {
        char txt[CFG_BDADDR_STR_LEN];
        if (cfg_bdaddr_parse(cfg_bdaddr_format(addr, txt), c->spk_addr)) {
            c->spk_addr_set = true;
        } else {
            warn_bad(CFG_NVS_KEY_SPK_ADDR, ESP_OK);
        }
    } else if (err != ESP_ERR_NOT_FOUND) {
        warn_bad(CFG_NVS_KEY_SPK_ADDR, err);
    }
}

static void load_bt_role(cache_t *c)
{
    static const cfg_desc_t master = { .nvs = CFG_NVS_KEY_BT_MASTER, .type = CFG_T_BOOL,
                                       .off = offsetof(cache_t, bt_master), .max = 1 };
    static const cfg_desc_t ask = { .nvs = CFG_NVS_KEY_BT_ASK, .type = CFG_T_BOOL,
                                    .off = offsetof(cache_t, bt_ask), .max = 1 };
    load_scalar(c, &master);
    load_scalar(c, &ask);
    c->bt_ask = c->bt_master && c->bt_ask;
}

static void load_ap_key(cache_t *c)
{
    load_str(CFG_NVS_KEY_AP_KEY, c->ap_key, sizeof(c->ap_key), cfg_ap_key_valid);
}


static void load_all(cache_t *c)
{
    for (int k = 0; k < K_COUNT; ++k) {
        const cfg_desc_t *d = &cfg_desc[k];
        if (d->custom != NULL && d->custom->load != NULL) {
            d->custom->load(c);
        } else if (d->type == CFG_T_STR) {
            load_str(d->nvs, (char *)c + d->off, d->len, d->str_valid);
        } else if (is_scalar(d)) {
            load_scalar(c, d);
        }
    }
}

esp_err_t cfg_init(void)
{
    if (s_inited) {
        return s_store_err;
    }
    cache_t c;
    set_defaults(&c);
    s_store_err = cfg_port_open(CFG_NVS_NAMESPACE);
    if (s_store_err == ESP_OK) {
        load_all(&c);
    } else {
        CFG_LOGW(TAG, "settings storage unavailable (%s): defaults in RAM, changes are not kept",
                 cfg_port_err_name(s_store_err));
    }
    cfg_port_lock();
    s_c = c;
    s_inited = true;
    cfg_port_unlock();
    CFG_LOGI(TAG, "settings loaded, player name \"%s\"", c.name);
    return s_store_err;
}

#ifdef CFG_HOST_TEST
/* Host tests only: forget the loaded state, as a reboot would, so a test can
 * call cfg_init() again on the same fake storage. */
void cfg_test_forget(void);
void cfg_test_forget(void)
{
    memset(&s_c, 0, sizeof(s_c));
    memset(s_listeners, 0, sizeof(s_listeners));
    s_inited = false;
    s_store_err = ESP_ERR_INVALID_STATE;
}
#endif

esp_err_t cfg_on_change(cfg_change_cb_t cb, void *ctx)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    cfg_port_lock();
    for (int i = 0; i < CFG_MAX_LISTENERS; ++i) {
        if (s_listeners[i].cb == NULL) {
            s_listeners[i].cb = cb;
            s_listeners[i].ctx = ctx;
            err = ESP_OK;
            break;
        }
    }
    cfg_port_unlock();
    return err;
}

static void notify(cfg_key_t key)
{
    listener_t copy[CFG_MAX_LISTENERS];
    cfg_port_lock();
    memcpy(copy, s_listeners, sizeof(copy));
    cfg_port_unlock();
    for (int i = 0; i < CFG_MAX_LISTENERS; ++i) {
        if (copy[i].cb) {
            copy[i].cb(key, copy[i].ctx);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Getters */

bool cfg_get_wifi(char ssid[CFG_SSID_MAX], char password[CFG_PASSWORD_MAX])
{
    cfg_port_lock();
    bool set = s_c.ssid[0] != '\0';
    if (ssid) {
        strcpy(ssid, s_c.ssid);
    }
    if (password) {
        strcpy(password, s_c.password);
    }
    cfg_port_unlock();
    return set;
}

void cfg_get_player_name(char out[CFG_PLAYER_NAME_MAX])
{
    cfg_port_lock();
    strcpy(out, s_c.name);
    cfg_port_unlock();
}

void cfg_get_hostname(char out[CFG_HOSTNAME_MAX])
{
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    cfg_hostname_from_name(name, out);
}

bool cfg_get_speaker_addr(uint8_t addr[6])
{
    cfg_port_lock();
    bool set = s_c.spk_addr_set;
    if (set) {
        memcpy(addr, s_c.spk_addr, 6);
    }
    cfg_port_unlock();
    return set;
}

void cfg_get_speaker_name(char out[CFG_SPEAKER_NAME_MAX])
{
    cfg_port_lock();
    strcpy(out, s_c.spk_name);
    cfg_port_unlock();
}

static uint32_t get_u32(const uint32_t *field)
{
    cfg_port_lock();
    uint32_t v = *field;
    cfg_port_unlock();
    return v;
}

cfg_codec_t cfg_get_codec(void)
{
    cfg_port_lock();
    cfg_codec_t c = s_c.codec;
    cfg_port_unlock();
    return c;
}

uint32_t cfg_get_output_delay_ms(void)
{
    return get_u32(&s_c.delay_ms);
}

uint32_t cfg_get_ring_ms(void)
{
    return get_u32(&s_c.ring_ms);
}

uint32_t cfg_get_volume(void)
{
    return get_u32(&s_c.volume);
}

cfg_transport_t cfg_get_transport(void)
{
    cfg_port_lock();
    cfg_transport_t t = s_c.transport;
    cfg_port_unlock();
    return t;
}

uint32_t cfg_get_sendspin_buf_kb(void)
{
    return get_u32(&s_c.sendspin_buf_kb);
}

static bool get_bool(const bool *field)
{
    cfg_port_lock();
    bool on = *field;
    cfg_port_unlock();
    return on;
}

bool cfg_get_sendspin_guest(void)
{
    return get_bool(&s_c.sendspin_guest);
}

bool cfg_get_bt_afh_auto(void)
{
    return get_bool(&s_c.bt_afh_auto);
}

bool cfg_get_bt_master(void)
{
    return get_bool(&s_c.bt_master);
}

const char *cfg_bt_role_name(cfg_bt_role_t role)
{
    switch (role) {
    case CFG_BT_ROLE_MASTER: return "master";
    case CFG_BT_ROLE_ASK: return "ask";
    case CFG_BT_ROLE_ANY: return "any";
    }
    return "?";
}

cfg_bt_role_t cfg_get_bt_role(void)
{
    cfg_port_lock();
    cfg_bt_role_t r = !s_c.bt_master ? CFG_BT_ROLE_ANY : s_c.bt_ask ? CFG_BT_ROLE_ASK : CFG_BT_ROLE_MASTER;
    cfg_port_unlock();
    return r;
}

uint32_t cfg_get_rate(void)
{
    return get_u32(&s_c.rate);
}

uint32_t cfg_get_bits(void)
{
    return get_u32(&s_c.bits);
}

cfg_rate_max_t cfg_get_rate_max(void)
{
    return (cfg_rate_max_t)get_u32(&s_c.rate_max);
}

cfg_rate_mode_t cfg_get_rate_mode(void)
{
    return (cfg_rate_mode_t)get_u32(&s_c.rate_mode);
}

uint32_t cfg_get_netcon_port(void)
{
    return get_u32(&s_c.netcon_port);
}

uint32_t cfg_get_ota_port(void)
{
    return get_u32(&s_c.ota_port);
}

uint32_t cfg_get_wifi_ch(void)
{
    return get_u32(&s_c.wifi_ch);
}

uint32_t cfg_get_serial(void)
{
    return get_u32(&s_c.serial);
}

uint32_t cfg_get_netcon(void)
{
    return get_u32(&s_c.netcon);
}

uint32_t cfg_get_aac_br_kbps(void)
{
    return get_u32(&s_c.aac_br_kbps);
}

uint32_t cfg_get_sbc(void)
{
    return get_u32(&s_c.sbc);
}

cfg_ldac_q_t cfg_get_ldac_q(void)
{
    cfg_port_lock();
    cfg_ldac_q_t q = s_c.ldac_q;
    cfg_port_unlock();
    return q;
}

bool cfg_get_coex_stock(void)
{
    return get_bool(&s_c.coex_stock);
}

/* ------------------------------------------------------------------------ */
/* Setters. Pattern: validate, lock, compare, write + commit, update cache,
 * unlock, notify. The scalar settings share set_scalar(), driven by their
 * row; the strings and the coupled values have their own. */

static esp_err_t ready(void)
{
    return s_inited ? s_store_err : ESP_ERR_INVALID_STATE;
}

static esp_err_t put_str(const char *key, const char *val)
{
    return val[0] ? cfg_port_set_str(key, val) : cfg_port_erase_key(key);
}

/* Validates by the row, stores and notifies. An ERASE_OFF row erases its
 * key for 0. */
static esp_err_t set_scalar(const cfg_desc_t *d, uint32_t v)
{
    if (v < d->min || v > d->max || (d->valid != NULL && !d->valid(v))) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    if (field_get(&s_c, d) == v) {
        cfg_port_unlock();
        return ESP_OK;
    }
    err = (d->flags & CFG_F_ERASE_OFF) && v == 0 ? cfg_port_erase_key(d->nvs) : cfg_port_set_u32(d->nvs, v);
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        field_put(&s_c, d, v);
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify((cfg_key_t)d->notify);
    }
    return err;
}

bool cfg_get_ap_on(void)
{
    cfg_port_lock();
    bool on = s_c.ap_on;
    cfg_port_unlock();
    return on;
}

bool cfg_get_ap_key(char key[CFG_AP_KEY_MAX])
{
    cfg_port_lock();
    bool set = s_c.ap_key[0] != '\0';
    if (key) {
        strcpy(key, s_c.ap_key);
    }
    cfg_port_unlock();
    return set;
}

esp_err_t cfg_set_ap_on(bool on)
{
    return set_scalar(&cfg_desc[K_AP], on ? 1 : 0);
}

esp_err_t cfg_set_ap_key(const char *key)
{
    if (key == NULL) {
        key = "";
    }
    if (!cfg_ap_key_valid(key)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    if (strcmp(s_c.ap_key, key) == 0) {
        cfg_port_unlock();
        return ESP_OK;
    }
    err = put_str(CFG_NVS_KEY_AP_KEY, key);
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        strcpy(s_c.ap_key, key);
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_AP);
    }
    return err;
}

esp_err_t cfg_set_wifi(const char *ssid, const char *password)
{
    if (password == NULL) {
        password = "";
    }
    if (!cfg_ssid_valid(ssid) || !cfg_password_valid(password)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    if (strcmp(s_c.ssid, ssid) == 0 && strcmp(s_c.password, password) == 0) {
        cfg_port_unlock();
        return ESP_OK;
    }
    err = cfg_port_set_str(CFG_NVS_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = put_str(CFG_NVS_KEY_PASS, password);
    }
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        strcpy(s_c.ssid, ssid);
        strcpy(s_c.password, password);
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_WIFI);
    }
    return err;
}

esp_err_t cfg_clear_wifi(void)
{
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    if (s_c.ssid[0] == '\0' && s_c.password[0] == '\0') {
        cfg_port_unlock();
        return ESP_OK;
    }
    err = cfg_port_erase_key(CFG_NVS_KEY_SSID);
    if (err == ESP_OK) {
        err = cfg_port_erase_key(CFG_NVS_KEY_PASS);
    }
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        s_c.ssid[0] = '\0';
        s_c.password[0] = '\0';
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_WIFI);
    }
    return err;
}

esp_err_t cfg_set_player_name(const char *name)
{
    bool to_default = name == NULL || name[0] == '\0';
    if (!to_default && !cfg_player_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    if (to_default ? s_c.name_is_default : (!s_c.name_is_default && strcmp(s_c.name, name) == 0)) {
        cfg_port_unlock();
        return ESP_OK;
    }
    err = to_default ? cfg_port_erase_key(CFG_NVS_KEY_NAME) : cfg_port_set_str(CFG_NVS_KEY_NAME, name);
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        strcpy(s_c.name, to_default ? s_c.default_name : name);
        s_c.name_is_default = to_default;
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_PLAYER_NAME);
    }
    return err;
}

/* addr: NULL = leave, name: NULL = leave; clear_addr: remove the address. */
static esp_err_t set_speaker(const uint8_t *addr, bool clear_addr, const char *name)
{
    if (addr) {
        char txt[CFG_BDADDR_STR_LEN];
        uint8_t check[6];
        if (!cfg_bdaddr_parse(cfg_bdaddr_format(addr, txt), check)) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (name && !cfg_speaker_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    bool addr_change = addr ? (!s_c.spk_addr_set || memcmp(s_c.spk_addr, addr, 6) != 0)
                            : (clear_addr && s_c.spk_addr_set);
    bool name_change = name && strcmp(s_c.spk_name, name) != 0;
    if (!addr_change && !name_change) {
        cfg_port_unlock();
        return ESP_OK;
    }
    if (addr_change) {
        err = addr ? cfg_port_set_blob(CFG_NVS_KEY_SPK_ADDR, addr, 6) : cfg_port_erase_key(CFG_NVS_KEY_SPK_ADDR);
    }
    if (err == ESP_OK && name_change) {
        err = put_str(CFG_NVS_KEY_SPK_NAME, name);
    }
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        if (addr_change) {
            s_c.spk_addr_set = addr != NULL;
            if (addr) {
                memcpy(s_c.spk_addr, addr, 6);
            } else {
                memset(s_c.spk_addr, 0, 6);
            }
        }
        if (name_change) {
            strcpy(s_c.spk_name, name);
        }
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_SPEAKER);
    }
    return err;
}

esp_err_t cfg_set_speaker_addr(const uint8_t addr[6])
{
    return set_speaker(addr, addr == NULL, NULL);
}

esp_err_t cfg_set_speaker_name(const char *name)
{
    return set_speaker(NULL, false, name ? name : "");
}

esp_err_t cfg_set_speaker(const uint8_t addr[6], const char *name)
{
    return set_speaker(addr, addr == NULL, name ? name : "");
}

esp_err_t cfg_set_codec(cfg_codec_t codec)
{
    return set_scalar(&cfg_desc[K_CODEC], (uint32_t)codec);
}

esp_err_t cfg_set_output_delay_ms(uint32_t ms)
{
    return set_scalar(&cfg_desc[K_DELAY], ms);
}

esp_err_t cfg_set_ring_ms(uint32_t ms)
{
    return set_scalar(&cfg_desc[K_RING], ms);
}

esp_err_t cfg_set_volume(uint32_t volume)
{
    return set_scalar(&cfg_desc[K_VOLUME], volume);
}

esp_err_t cfg_set_transport(cfg_transport_t transport)
{
    return set_scalar(&cfg_desc[K_TRANSPORT], (uint32_t)transport);
}

esp_err_t cfg_set_sendspin_buf_kb(uint32_t kb)
{
    return set_scalar(&cfg_desc[K_SS_BUF], kb);
}

esp_err_t cfg_set_sendspin_guest(bool on)
{
    return set_scalar(&cfg_desc[K_SS_GUEST], on ? 1 : 0);
}

esp_err_t cfg_set_bt_afh_auto(bool on)
{
    return set_scalar(&cfg_desc[K_BT_AFH], on ? 1 : 0);
}

esp_err_t cfg_set_bt_role(cfg_bt_role_t role)
{
    if (role != CFG_BT_ROLE_MASTER && role != CFG_BT_ROLE_ASK && role != CFG_BT_ROLE_ANY) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    bool master = role != CFG_BT_ROLE_ANY;
    bool ask = role == CFG_BT_ROLE_ASK;
    cfg_port_lock();
    if (s_c.bt_master == master && s_c.bt_ask == ask) {
        cfg_port_unlock();
        return ESP_OK;
    }
    err = cfg_port_set_u32(CFG_NVS_KEY_BT_MASTER, master ? 1 : 0);
    if (err == ESP_OK) {
        err = ask ? cfg_port_set_u32(CFG_NVS_KEY_BT_ASK, 1) : cfg_port_erase_key(CFG_NVS_KEY_BT_ASK);
    }
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        s_c.bt_master = master;
        s_c.bt_ask = ask;
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_BT_ROLE);
    }
    return err;
}

esp_err_t cfg_set_bt_master(bool on)
{
    return cfg_set_bt_role(on ? CFG_BT_ROLE_MASTER : CFG_BT_ROLE_ANY);
}

esp_err_t cfg_set_coex_stock(bool stock)
{
    return set_scalar(&cfg_desc[K_COEX], stock ? 1 : 0);
}

esp_err_t cfg_set_rate(uint32_t hz)
{
    return set_scalar(&cfg_desc[K_RATE], hz);
}

esp_err_t cfg_set_bits(uint32_t bits)
{
    return set_scalar(&cfg_desc[K_BITS], bits);
}

esp_err_t cfg_set_ldac_q(cfg_ldac_q_t q)
{
    return set_scalar(&cfg_desc[K_LDAC_Q], (uint32_t)q);
}

esp_err_t cfg_set_rate_max(cfg_rate_max_t m)
{
    return set_scalar(&cfg_desc[K_RATE_MAX], (uint32_t)m);
}

esp_err_t cfg_set_rate_mode(cfg_rate_mode_t m)
{
    return set_scalar(&cfg_desc[K_RATE_MODE], (uint32_t)m);
}

esp_err_t cfg_set_netcon_port(uint32_t port)
{
    return set_scalar(&cfg_desc[K_NETCON_PORT], port);
}

esp_err_t cfg_set_wifi_ch(uint32_t ch)
{
    return set_scalar(&cfg_desc[K_WIFI_CH], ch);
}

esp_err_t cfg_set_serial(uint32_t v)
{
    return set_scalar(&cfg_desc[K_SERIAL], v);
}

esp_err_t cfg_set_netcon(uint32_t v)
{
    return set_scalar(&cfg_desc[K_NETCON], v);
}

esp_err_t cfg_set_ota_port(uint32_t port)
{
    return set_scalar(&cfg_desc[K_OTA_PORT], port);
}

esp_err_t cfg_set_aac_br_kbps(uint32_t kbps)
{
    return set_scalar(&cfg_desc[K_AAC_BR], kbps);
}

static const char *const s_sbc_modes[CFG_SBC_MODE_MAX + 1] = { "joint", "stereo", "dual" };

const char *cfg_sbc_text(uint32_t v, char *out, size_t len)
{
    uint8_t m = CFG_SBC_MODE(v), bp = CFG_SBC_BP(v);
    char b[8];
    snprintf(b, sizeof(b), "%u", bp);
    snprintf(out, len, "%s,%s,%s", m <= CFG_SBC_MODE_MAX ? s_sbc_modes[m] : "?", CFG_SBC_SNR(v) ? "snr" : "loudness",
             bp ? b : "auto");
    return out;
}

bool cfg_sbc_parse(const char *text, uint32_t base, uint32_t *out)
{
    uint8_t m = CFG_SBC_MODE(base), snr = CFG_SBC_SNR(base), bp = CFG_SBC_BP(base);
    char buf[48];
    if (text == NULL || strlen(text) >= sizeof(buf)) {
        return false;
    }
    strcpy(buf, text);
    bool any = false;
    for (char *save = NULL, *tok = strtok_r(buf, ", ", &save); tok; tok = strtok_r(NULL, ", ", &save)) {
        bool ok = false;
        for (uint8_t i = 0; i <= CFG_SBC_MODE_MAX; i++) {
            if (strcasecmp(tok, s_sbc_modes[i]) == 0) {
                m = i;
                ok = true;
            }
        }
        uint32_t n;
        if (strcasecmp(tok, "loudness") == 0) {
            snr = 0;
            ok = true;
        } else if (strcasecmp(tok, "snr") == 0) {
            snr = 1;
            ok = true;
        } else if (strcasecmp(tok, "auto") == 0) {
            bp = 0;
            ok = true;
        } else if (!ok && cfg_parse_uint(tok, CFG_SBC_BP_MIN, CFG_SBC_BP_MAX, &n)) {
            bp = (uint8_t)n;
            ok = true;
        }
        if (!ok) {
            return false;
        }
        any = true;
    }
    if (!any) {
        return false;
    }
    *out = CFG_SBC_PACK(m, snr, bp);
    return true;
}

esp_err_t cfg_set_sbc(uint32_t packed)
{
    return set_scalar(&cfg_desc[K_SBC], packed);
}

esp_err_t cfg_factory_reset(void)
{
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    err = cfg_port_erase_all();
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    if (err == ESP_OK) {
        set_defaults(&s_c);
    }
    cfg_port_unlock();
    if (err == ESP_OK) {
        notify(CFG_KEY_ALL);
    }
    return err;
}

/* ------------------------------------------------------------------------ */
/* Custom operations of the rows (cfg_table.def) */

static void format_ssid(char *out, size_t outlen)
{
    char ssid[CFG_SSID_MAX];
    cfg_get_wifi(ssid, NULL);
    cfg_quote(ssid, out, outlen);
}

static bool password_present(void)
{
    cfg_port_lock();
    bool set = s_c.password[0] != '\0';
    cfg_port_unlock();
    return set;
}

static void format_hostname(char *out, size_t outlen)
{
    char v[CFG_HOSTNAME_MAX];
    cfg_get_hostname(v);
    snprintf(out, outlen, "%s", v);
}

static void format_speaker_addr(char *out, size_t outlen)
{
    uint8_t a[6];
    char txt[CFG_BDADDR_STR_LEN];
    snprintf(out, outlen, "%s", cfg_get_speaker_addr(a) ? cfg_bdaddr_format(a, txt) : "<none>");
}

static void format_bt_role(char *out, size_t outlen)
{
    snprintf(out, outlen, "%s", cfg_bt_role_name(cfg_get_bt_role()));
}

static bool ap_key_present(void)
{
    return cfg_get_ap_key(NULL);
}

static esp_err_t set_text_ssid(const char *value, const char **reason)
{
    if (value[0] == '\0') {
        *reason = "invalid value";
        return cfg_clear_wifi();
    }
    char pass[CFG_PASSWORD_MAX];
    cfg_get_wifi(NULL, pass);
    esp_err_t err = cfg_set_wifi(value, pass);
    memset(pass, 0, sizeof(pass));
    return err;
}

static esp_err_t set_text_password(const char *value, const char **reason)
{
    char ssid[CFG_SSID_MAX];
    if (!cfg_get_wifi(ssid, NULL)) {
        *reason = "set wifi_ssid first (or use: wifi <ssid> <password>)";
        return ESP_ERR_INVALID_ARG;
    }
    return cfg_set_wifi(ssid, value);
}

static esp_err_t set_text_speaker_addr(const char *value, const char **reason)
{
    if (value[0] == '\0') {
        *reason = "invalid value";
        return cfg_set_speaker_addr(NULL);
    }
    uint8_t a[6];
    return cfg_bdaddr_parse(value, a) ? cfg_set_speaker_addr(a) : ESP_ERR_INVALID_ARG;
}

static esp_err_t set_text_bt_role(const char *value, const char **reason)
{
    (void)reason;
    if (strcasecmp(value, "master") == 0) {
        return cfg_set_bt_role(CFG_BT_ROLE_MASTER);
    }
    if (strcasecmp(value, "ask") == 0) {
        return cfg_set_bt_role(CFG_BT_ROLE_ASK);
    }
    if (strcasecmp(value, "any") == 0) {
        return cfg_set_bt_role(CFG_BT_ROLE_ANY);
    }
    return ESP_ERR_INVALID_ARG;
}

const cfg_custom_t cfg_custom_ssid = { .load = load_wifi, .format = format_ssid, .set_text = set_text_ssid };
const cfg_custom_t cfg_custom_password = { .present = password_present, .set_text = set_text_password };
const cfg_custom_t cfg_custom_name = { .load = load_name };
const cfg_custom_t cfg_custom_hostname = { .format = format_hostname };
const cfg_custom_t cfg_custom_speaker_addr = { .load = load_speaker_addr, .format = format_speaker_addr,
                                               .set_text = set_text_speaker_addr };
const cfg_custom_t cfg_custom_bt_role = { .load = load_bt_role, .format = format_bt_role,
                                          .set_text = set_text_bt_role };
const cfg_custom_t cfg_custom_ap_key = { .load = load_ap_key, .present = ap_key_present };

/* ------------------------------------------------------------------------ */
/* Text interface */

const char *cfg_key_list(void)
{
    /* " key" per listed row, without the leading space. */
    return (""
#define CFG_ROW(id, txt, ...) " " txt
#define CFG_ROW_RO(id, txt, ...)
#include "cfg_table.def"
#undef CFG_ROW
#undef CFG_ROW_RO
            ) + 1;
}

static int find_key(const char *key)
{
    for (int i = 0; key && i < K_COUNT; ++i) {
        if (strcmp(key, cfg_desc[i].text) == 0) {
            return i;
        }
    }
    return -1;
}

static void format_key(int k, char *out, size_t outlen)
{
    const cfg_desc_t *d = &cfg_desc[k];
    char val[2 * CFG_SPEAKER_NAME_MAX + 3];
    const char *v = val;
    if (d->custom != NULL && d->custom->format != NULL) {
        d->custom->format(val, sizeof(val));
    } else if (d->type == CFG_T_SECRET) {
        /* The row has no way to the secret's bytes, only to whether one is stored. */
        v = d->custom->present() ? "<set>" : "<none>";
    } else if (d->type == CFG_T_STR) {
        char str[CFG_SPEAKER_NAME_MAX];
        cfg_port_lock();
        strcpy(str, (const char *)&s_c + d->off);
        cfg_port_unlock();
        cfg_quote(str, val, sizeof(val));
    } else {
        cfg_port_lock();
        uint32_t x = field_get(&s_c, d);
        cfg_port_unlock();
        snprintf(val, sizeof(val), "%lu", (unsigned long)x);
        if (d->name != NULL) {
            v = d->name(x, val, sizeof(val));
        }
    }
    snprintf(out, outlen, "%s=%s", d->text, v);
}

esp_err_t cfg_get_by_key(const char *key, char *out, size_t outlen)
{
    int k = find_key(key);
    if (k < 0) {
        if (outlen) {
            out[0] = '\0';
        }
        return ESP_ERR_NOT_FOUND;
    }
    format_key(k, out, outlen);
    return ESP_OK;
}

void cfg_format_all(char *out, size_t outlen)
{
    size_t used = 0;
    if (outlen == 0) {
        return;
    }
    out[0] = '\0';
    for (int k = 0; k < K_COUNT && used + 1 < outlen; ++k) {
        if (k > 0) {
            out[used++] = ' ';
            out[used] = '\0';
        }
        format_key(k, out + used, outlen - used);
        used += strlen(out + used);
    }
}

const char *cfg_store_fail_text(esp_err_t err)
{
    return err == ESP_ERR_NO_MEM ? "no memory" : "storage error";
}

static esp_err_t fail(char *msg, size_t msglen, esp_err_t err, const char *reason)
{
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_NOT_FOUND) {
        snprintf(msg, msglen, "%s", reason);
    } else {
        snprintf(msg, msglen, "%s: %s", cfg_store_fail_text(err), cfg_port_err_name(err));
    }
    return err;
}

/* Parses value by the row and stores it; *reason may be replaced. */
static esp_err_t set_text(const cfg_desc_t *d, const char *value, const char **reason)
{
    if (d->custom != NULL && d->custom->set_text != NULL) {
        return d->custom->set_text(value, reason);
    }
    if (d->type == CFG_T_STR || d->type == CFG_T_SECRET) {
        return d->set_str(value);
    }
    uint32_t v;
    bool ok = d->parse != NULL ? d->parse(value, &v) : cfg_parse_uint(value, d->min, d->max, &v);
    return ok ? set_scalar(d, v) : ESP_ERR_INVALID_ARG;
}

esp_err_t cfg_set_by_key(const char *key, const char *value, char *msg, size_t msglen)
{
    char dummy[1];
    if (msg == NULL || msglen == 0) {
        msg = dummy;
        msglen = sizeof(dummy);
    }
    int k = find_key(key);
    if (k < 0 || (cfg_desc[k].flags & CFG_F_READONLY)) {
        return fail(msg, msglen, ESP_ERR_NOT_FOUND, k < 0 ? "unknown key" : cfg_desc[k].reason);
    }
    if (value == NULL) {
        value = "";
    }
    const char *reason = cfg_desc[k].reason;
    esp_err_t err = set_text(&cfg_desc[k], value, &reason);
    if (err != ESP_OK) {
        return fail(msg, msglen, err, reason);
    }
    format_key(k, msg, msglen);
    return ESP_OK;
}

const char *cfg_web_key(const char *key, bool *free_text)
{
    int k = find_key(key);
    if (k < 0 || !(cfg_desc[k].flags & CFG_F_WEB)) {
        return NULL;
    }
    *free_text = cfg_desc[k].type == CFG_T_STR;
    return cfg_desc[k].text;
}

bool cfg_canon_by_key(const char *key, const char *value, char *out, size_t cap)
{
    int k = find_key(key);
    if (k < 0 || value == NULL || cap == 0) {
        return false;
    }
    const cfg_desc_t *d = &cfg_desc[k];
    char num[16];
    const char *canon = num;
    if (d->type == CFG_T_STR) {
        if (!d->str_valid(value)) {
            return false;
        }
        canon = value;
    } else if (is_scalar(d)) {
        uint32_t v;
        bool ok = d->parse != NULL ? d->parse(value, &v) : cfg_parse_uint(value, d->min, d->max, &v);
        if (!ok || v < d->min || v > d->max || (d->valid != NULL && !d->valid(v))) {
            return false;
        }
        snprintf(num, sizeof(num), "%lu", (unsigned long)v);
        if (d->name != NULL) {
            canon = d->name(v, num, sizeof(num));
        }
    } else {
        return false;
    }
    if (strlen(canon) >= cap) {
        return false;
    }
    strcpy(out, canon);
    return true;
}

const char *cfg_choice_by_key(const char *key, unsigned i)
{
    int k = find_key(key);
    if (k < 0) {
        return NULL;
    }
    const cfg_desc_t *d = &cfg_desc[k];
    if ((d->type != CFG_T_ENUM && d->type != CFG_T_BOOL) || i > d->max - d->min) {
        return NULL;
    }
    return d->name(d->min + i, NULL, 0);
}

/* --- Known speakers (cfg_known.h) ------------------------------------------ */

esp_err_t cfg_known_load(cfg_known_list_t *l, uint8_t *buf)
{
    memset(l, 0, sizeof(*l));
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_port_lock();
    err = cfg_port_get_blob(CFG_NVS_KEY_SPK_KNOWN, buf, CFG_KNOWN_BLOB_LEN);
    cfg_port_unlock();
    if (err == ESP_OK && !cfg_known_decode(buf, CFG_KNOWN_BLOB_LEN, l)) {
        err = ESP_ERR_INVALID_SIZE;
    } else if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        err = ESP_ERR_INVALID_SIZE;   /* another length or type */
    }
    return err;
}

esp_err_t cfg_known_store(const cfg_known_list_t *l, uint8_t *buf)
{
    esp_err_t err = ready();
    if (err != ESP_OK) {
        return err;
    }
    cfg_known_encode(l, buf);
    cfg_port_lock();
    err = cfg_port_set_blob(CFG_NVS_KEY_SPK_KNOWN, buf, CFG_KNOWN_BLOB_LEN);
    if (err == ESP_OK) {
        err = cfg_port_commit();
    }
    cfg_port_unlock();
    return err;
}
