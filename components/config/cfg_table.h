/*
 * cfg_table: the settings as one table, private to this component.
 *
 * Every key of the text interface is one row of cfg_table.def. The row says
 * where the value is stored (NVS name), its type, default and bounds, how it
 * is parsed and printed, which listeners hear of a change and what the
 * text interface answers for a refused value. The settings code
 * (cfg_settings.c) derives defaults, loading, the text interface and the
 * scalar setters from the rows; the typed getters read the cache directly.
 *
 * Adding a setting: one row in cfg_table.def, one field in cache_t, the
 * typed getter and setter pair in cfg_settings.h / cfg_settings.c, and a
 * stored name in cfg_nvs_keys.h.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cfg_settings.h"

/* The settings in RAM. */
typedef struct {
    char ssid[CFG_SSID_MAX];
    char password[CFG_PASSWORD_MAX];
    char name[CFG_PLAYER_NAME_MAX];
    bool name_is_default;
    char default_name[CFG_PLAYER_NAME_MAX];
    bool spk_addr_set;
    uint8_t spk_addr[6];
    char spk_name[CFG_SPEAKER_NAME_MAX];
    cfg_codec_t codec;
    uint32_t delay_ms;
    uint32_t ring_ms;
    uint32_t volume;
    cfg_transport_t transport;
    uint32_t sendspin_buf_kb;
    bool sendspin_guest;
    bool bt_afh_auto;
    bool bt_master;
    bool bt_ask;            /* with bt_master: ask only, no reconnect for the role */
    uint32_t rate;
    uint32_t bits;
    cfg_ldac_q_t ldac_q;
    bool coex_stock;
    uint32_t rate_max;     /* cfg_rate_max_t */
    uint32_t rate_mode;    /* cfg_rate_mode_t */
    uint32_t netcon_port;  /* 0: the build's default */
    uint32_t ota_port;     /* 0: the build's default */
    uint32_t wifi_ch;      /* 0: any */
    uint32_t serial;       /* CFG_CONSOLE_* */
    uint32_t netcon;       /* CFG_CONSOLE_* */
    bool ap_on;
    char ap_key[CFG_AP_KEY_MAX];
    uint32_t aac_br_kbps;  /* 0: auto */
    uint32_t sbc;          /* CFG_SBC_PACK(); 0: the default */
} cache_t;

typedef enum {
    CFG_T_U32,     /* number; NVS u32 */
    CFG_T_BOOL,    /* bool in the cache, NVS u32 0/1; words from .name */
    CFG_T_ENUM,    /* 4-byte enum or uint32_t in the cache, NVS u32; words from .name */
    CFG_T_STR,     /* string in the cache, NVS string, erased when empty */
    CFG_T_SECRET,  /* string the text interface never shows: only <set> or <none> */
    CFG_T_CUSTOM,  /* everything through .custom */
} cfg_type_t;

#define CFG_F_READONLY  0x01  /* derived; not settable and not in the key list */
#define CFG_F_WEB       0x02  /* the page may change it */
#define CFG_F_ERASE_OFF 0x04  /* BOOL stored as 1 when on, key erased when off */

/* Operations a row does not do by its type. NULL: by type. */
typedef struct cfg_custom {
    /* Reads the stored value into the cache at start (store open). */
    void (*load)(cache_t *c);
    /* The value's text for "key=value". */
    void (*format)(char *out, size_t outlen);
    /* Parses and stores a text value; *reason may be replaced. */
    esp_err_t (*set_text)(const char *value, const char **reason);
    /* SECRET: whether one is stored. */
    bool (*present)(void);
} cfg_custom_t;

typedef struct cfg_desc {
    const char *text;          /* name in the text interface */
    const char *nvs;           /* stored name (cfg_nvs_keys.h); NULL when custom */
    uint8_t type;              /* cfg_type_t */
    uint8_t flags;             /* CFG_F_* */
    uint8_t notify;            /* cfg_key_t given to listeners */
    uint8_t len;               /* STR: size of the cache field */
    uint16_t off;              /* offsetof(cache_t, field): U32, BOOL, ENUM, STR */
    uint32_t dflt, min, max;   /* U32, BOOL, ENUM */
    bool (*valid)(uint32_t v);                         /* rule on top of min..max */
    bool (*str_valid)(const char *s);                  /* STR */
    const char *(*name)(uint32_t v, char *buf, size_t len); /* value -> text; NULL: decimal */
    bool (*parse)(const char *s, uint32_t *v);         /* text -> value; NULL: decimal min..max */
    esp_err_t (*set_str)(const char *s);               /* STR, SECRET: the typed setter */
    const cfg_custom_t *custom;
    const char *reason;        /* answer to a refused value */
} cfg_desc_t;

/* Row index, in the order of cfg_table.def (the order of "get"). */
typedef enum {
#define CFG_ROW(id, txt, ...) id,
#define CFG_ROW_RO(id, txt, ...) id,
#include "cfg_table.def"
#undef CFG_ROW
#undef CFG_ROW_RO
    K_COUNT
} text_key_t;

extern const cfg_desc_t cfg_desc[K_COUNT];

/* Custom operations of the rows, in cfg_settings.c. */
extern const cfg_custom_t cfg_custom_ssid;
extern const cfg_custom_t cfg_custom_password;
extern const cfg_custom_t cfg_custom_name;
extern const cfg_custom_t cfg_custom_hostname;
extern const cfg_custom_t cfg_custom_speaker_addr;
extern const cfg_custom_t cfg_custom_bt_role;
extern const cfg_custom_t cfg_custom_ap_key;
