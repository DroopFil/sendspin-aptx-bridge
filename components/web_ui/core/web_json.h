/*
 * web_json.h - the pure parts of the status page (web_ui.h): the JSON
 * document of GET /api/state built from a snapshot of the figures, and the
 * parsing and checking of a POST /api/settings request. No ESP-IDF; tested
 * on the host (test/host/web_ui).
 *
 * The document holds no secret: no Wi-Fi password, no access key, no
 * pairing data. Text from the settings (player and speaker name) is
 * escaped; numbers are written without floating point.
 */

#ifndef WEB_JSON_H
#define WEB_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bt_disc_list.h"   /* pure: the search result's types */
#include "cfg_wifi_trial.h"  /* pure: the Wi-Fi move's state */

#ifdef __cplusplus
extern "C" {
#endif

/* Bounded writer: never writes past cap, keeps buf terminated, and remembers
 * that something did not fit. */
typedef struct {
    char  *buf;
    size_t cap;        /* bytes, terminating NUL included */
    size_t len;
    bool   overflow;
} web_jb_t;

void web_jb_init(web_jb_t *b, char *buf, size_t cap);
void web_jb_raw(web_jb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* A JSON string literal: quotes, backslash and control characters escaped;
 * NULL is written as null. Other bytes (UTF-8) are copied. */
void web_jb_str(web_jb_t *b, const char *s);

#define WEB_NAME_MAX    64     /* player name copy */
#define WEB_SPK_MAX     64     /* speaker name copy (cut, it is for display) */
#define WEB_TEXT_MAX    32

/* The figures of one answer; the device fills it (web_ui_ops_t.collect). */
typedef struct {
    char        name[WEB_NAME_MAX];
    char        version[WEB_TEXT_MAX];
    uint64_t    uptime_s;
    bool        wifi_up;
    int         rssi;               /* dBm */
    unsigned    channel;
    const char *speaker_state;      /* bt_source_state_name() */
    char        speaker_name[WEB_SPK_MAX];   /* the setting speaker_name; "" none */
    const char *stream;             /* "playing", "connected", "no server", "stopped" */
    const char *codec;              /* codec in use, "none" without an encoder */
    uint32_t    rate_hz;            /* of the link; 0 none */
    unsigned    bits;               /* fed to the encoder; 0 none */
    bool        has_level;          /* the codec has levels (LDAC) */
    const char *level;              /* "HQ", "SQ", ... */
    unsigned    level_kbps;
    uint32_t    enc_us;             /* encoder time per packet, mean of the current statistics window; 0: none */
    uint32_t    enc_max_us;
    const char *enc_mem;            /* where the encoder's working memory is (as the status line's emem); NULL: not shown */
    uint32_t    underruns;          /* gaps in the audio pipe since it was created */
    uint64_t    underrun_ms;        /* silence they inserted */
    uint32_t    qfull;              /* packets dropped on a full Bluetooth queue */
    uint32_t    late;               /* late wake-ups of the stream task */
    uint32_t    resyncs;
    bool        idle_valid;
    unsigned    idle_permille[2];   /* free processor time per core, 0..1000 */
    uint32_t    heap_free;          /* internal RAM, bytes */
    uint32_t    heap_min;           /* lowest since start */
    /* Stored preferences (cfg_*_name() of the settings). */
    const char *pref_codec;
    const char *pref_ldac_q;
    const char *pref_rate_max;
    bool        has_ldac;           /* the image has LDAC */
    bool        has_aac;
} web_state_t;

/*
 * Writes the document into buf (cap bytes). Returns its length, or 0 when
 * it did not fit (buf then holds a terminated prefix, never more than cap
 * bytes). The choices of the settings that the page offers come from the
 * settings' own rows (cfg_choice_by_key), so the page lists what the
 * firmware accepts.
 */
size_t web_json_state(const web_state_t *s, char *buf, size_t cap);

/* --- GET /api/speaker: pairing and the speaker's codecs -------------------- */

/* Codec numbers: the values of bt_source_codec_t (checked where the device fills the snapshot). */
enum {
    WEB_CODEC_NONE = 0,
    WEB_CODEC_SBC,
    WEB_CODEC_APTX,
    WEB_CODEC_APTX_HD,
    WEB_CODEC_LDAC,
    WEB_CODEC_AAC,
    WEB_CODEC_COUNT
};
#define WEB_CODEC_BIT(c) ((uint8_t)(1u << (c)))

/* The snapshot of one answer; the device fills it (web_ui_ops_t.collect_speaker). */
typedef struct {
    /* Pairing */
    bool        has_addr;           /* the setting speaker_addr */
    uint8_t     addr[6];
    char        name[WEB_SPK_MAX];  /* the setting speaker_name; "" none */
    bool        bonded;             /* the stack holds a pairing for addr (with has_addr) */
    uint8_t     bonds;              /* pairings the stack holds */
    const char *state;              /* bt_source_state_name() */
    bool        link_up;
    uint8_t     link_addr[6];       /* the speaker of the link (with link_up) */
    uint8_t     last_disc;          /* 0 none since start, 1 normal, 2 link loss */
    uint32_t    connects, disconnects;
    const char *role_setting;       /* the setting bt_role */
    uint8_t     link_role;          /* 0 master, 1 slave, 0xff unknown or no link */
    uint32_t    pairing_window_s;   /* the bridge is discoverable this long; 0 closed */
    const char *sendspin;           /* the server session as the status line says it: paired, guest, none, stopped */
    bool        guest_allowed;      /* unpaired access enabled */
    /* What is known of the speaker's codecs (bt_source_peer_caps_t) */
    bool        caps_known;         /* a record exists */
    bool        caps_stale;         /* written by an image with other codecs: not used */
    uint8_t     caps_addr[6];
    uint32_t    caps_rate_hz;       /* the base rate it was learned at */
    uint8_t     probed, has;        /* WEB_CODEC_BIT()s */
    uint8_t     ldac_value[2];
    uint8_t     aac_value[6];
    /* Our side */
    uint8_t     build;              /* WEB_CODEC_BIT()s of the codecs in this image */
    uint8_t     ldac_endpoint_sf;   /* LDAC rate bits our endpoint lists now; 0 none */
    const char *pref;               /* the setting codec */
    uint8_t     ranking[WEB_CODEC_COUNT];   /* codecs the preference allows, best first (SBC not listed) */
    unsigned    n_rank;
    uint8_t     in_use;             /* WEB_CODEC_*; NONE without a link encoder */
    uint32_t    rate_hz;            /* of the link */
    unsigned    bits;               /* fed to the encoder */
    /* Page features of this image */
    bool        search;             /* GET/POST /api/search and POST /api/speaker */
} web_speaker_t;

/* Why a codec is or is not the one in use (one entry of the codec list). */
typedef enum {
    WEB_WHY_IN_USE = 0,
    WEB_WHY_NOT_BUILT,       /* this image does not have it */
    WEB_WHY_ABSENT,          /* the speaker does not offer it at the learned rate */
    WEB_WHY_UNKNOWN,         /* not known yet: no link had its endpoint registered */
    WEB_WHY_PREF,            /* the codec preference leaves it out */
    WEB_WHY_RANKED_BELOW,    /* a codec the preference ranks higher is in use */
    WEB_WHY_NO_LINK,         /* no link now */
    WEB_WHY_NOT_CHOSEN,      /* ranked higher, offered, yet not used on this link (e.g. a failed
                              * open, a rate the link could not take); the log has the details */
    WEB_WHY_FALLBACK,        /* SBC: in use only when no vendor codec is */
} web_codec_why_t;

web_codec_why_t web_codec_why(const web_speaker_t *s, unsigned codec);
const char *web_codec_why_text(web_codec_why_t w);

/* Same contract as web_json_state(). */
size_t web_json_speaker(const web_speaker_t *s, char *buf, size_t cap);

/* --- GET /api/search: the device search for display ---------------------- */

typedef struct {
    bt_disc_list_t list;            /* bt_source_disc_get() */
    bool    has_target;             /* the setting speaker_addr */
    uint8_t target[6];
    uint32_t bonded;                /* bit i: list.dev[i] is bonded */
} web_search_t;

/*
 * Writes the document; devices that do not fit are left out whole and
 * "truncated" says so (the rest of the document always fits a buffer of
 * WEB_SEARCH_MIN bytes). Returns 0 only when even that does not fit.
 */
#define WEB_SEARCH_MIN 256
size_t web_json_search(const web_search_t *s, char *buf, size_t cap);

/*
 * The speakers the bridge has had a link with (GET /api/speaker/known), most
 * recent first; the device fills it from its list (cfg_known.h). Fetched
 * when the page loads and after a change, not with the polled state.
 */
#define WEB_KNOWN_MAX       15
#define WEB_KNOWN_NAME_MAX  64

enum { WEB_KNOWN_CTL_UNKNOWN = 0, WEB_KNOWN_CTL_NONE, WEB_KNOWN_CTL_MATCHED };

typedef struct {
    uint8_t  addr[6];
    char     name[WEB_KNOWN_NAME_MAX];   /* as last seen; "" none */
    uint8_t  codec;                      /* WEB_CODEC_* last used; NONE unknown */
    uint8_t  control;                    /* WEB_KNOWN_CTL_* */
    uint32_t order;                      /* of its last connection */
} web_known_t;

typedef struct {
    bool        has_target;             /* the setting speaker_addr */
    uint8_t     target[6];
    const char *state;                  /* bt_source_state_name() */
    bool        link_up;
    uint8_t     link_addr[6];           /* the speaker of the link (with link_up) */
    uint8_t     n;
    web_known_t e[WEB_KNOWN_MAX];
} web_known_list_t;

/* Same contract as web_json_state(); entries that do not fit are left out and "truncated" says so. */
size_t web_json_known(const web_known_list_t *k, char *buf, size_t cap);

/* "aa:bb:cc:dd:ee:ff" (lower case) into out (18 bytes). */
void web_bdaddr_text(const uint8_t a[6], char out[18]);

/* --- POST /api/settings ------------------------------------------------- */

#define WEB_SET_BODY_MAX  512      /* a longer body is refused (a network name and password, escaped) */
#define WEB_SET_VALUE_MAX 64       /* the player name, 63 bytes */
#define WEB_WIFI_CH_MAX   13

typedef enum {
    WEB_SET_OK = 0,
    WEB_SET_BAD_JSON,       /* not one flat {"key":"value"} object */
    WEB_SET_UNKNOWN_KEY,    /* not a setting the page may change */
    WEB_SET_BAD_VALUE,      /* not a value the setting accepts */
    WEB_SET_MISMATCH,       /* a new key and its confirmation differ */
} web_set_result_t;

typedef struct {
    const char *key;                    /* "codec", "ldac_q", "rate_max", "wifi_ch" or "name" */
    char        value[WEB_SET_VALUE_MAX];   /* the canonical name of the value */
} web_set_t;

/*
 * Parses a body of exactly one member, {"codec":"ldac"}, with a key the
 * page may change (cfg_web_key: codec, ldac_q, rate_max, wifi_ch and name).
 * The value is checked with the settings' own rules (cfg_canon_by_key) and
 * returned in its canonical spelling, which the device then hands to the
 * same set function the console uses. Escapes are accepted in free text
 * (the name) only; no accepted value of the others has one.
 */
web_set_result_t web_parse_set(const char *body, size_t len, web_set_t *out);

/* Text of a result, for the answer. */
const char *web_set_result_text(web_set_result_t r);

/* --- POST /api/search and POST /api/speaker ------------------------------- */

/* {} or {"force":true|false}: force accepts disturbing a running stream. */
web_set_result_t web_parse_search(const char *body, size_t len, bool *force);
/* {"addr":"aa:bb:cc:dd:ee:ff"} (either case). */
web_set_result_t web_parse_choose(const char *body, size_t len, uint8_t addr[6]);

/* --- GET/POST /api/speaker/ctl: the speaker's own settings ---------------- */

/*
 * What the speaker control channel has read from the speaker and what its
 * driver says may be set, for a page that knows no model: every bound,
 * choice and band comes from the driver's description. The serial number
 * the speaker may report is not part of it: the page shows no identifier
 * beyond the model and the firmware version.
 */
enum {
    WEB_SPK_MODEL = 0,     /* text */
    WEB_SPK_FIRMWARE,      /* text */
    WEB_SPK_BATTERY,       /* cells: one per battery (the speaker's, or left, right and case), percent */
    WEB_SPK_VOLUME,        /* integer, the speaker's own steps */
    WEB_SPK_EQ_PRESET,     /* integer, a preset id */
    WEB_SPK_EQ_CURVE,      /* list, gain per band in tenths of a dB */
    WEB_SPK_HQ_CODEC,      /* integer, the speaker's own codec mode (a choice id) */
    WEB_SPK_FIRMWARE2,     /* text: a second firmware version (a device of two parts) */
    WEB_SPK_NOISE_MODE,    /* integer, noise control (a choice id) */
    WEB_SPK_CAPS
};

#define WEB_SPK_TEXT_MAX    20      /* the speaker component's longest text value */
#define WEB_SPK_BANDS_MAX   12      /* ... and longest list */
#define WEB_SPK_CHOICES_MAX 16
#define WEB_SPK_CELLS_MAX   4       /* the speaker component's most batteries */
#define WEB_SPK_AGE_NONE    UINT32_MAX

typedef enum {
    WEB_SPK_KIND_NONE = 0,  /* not settable */
    WEB_SPK_KIND_INT,       /* one integer in min..max, min plus a multiple of step */
    WEB_SPK_KIND_CHOICE,    /* one id out of choices */
    WEB_SPK_KIND_BANDS,     /* n_bands gains in tenths of a dB, each in min..max, min plus a multiple of step */
} web_spk_kind_t;

typedef struct {
    int16_t     id;
    const char *name;
} web_spk_choice_t;

typedef struct {
    uint8_t          kind;              /* web_spk_kind_t */
    bool             restarts;          /* applying it restarts the speaker or drops its links */
    int16_t          min, max, step;    /* INT, BANDS; step >= 1 */
    const char      *unit;              /* INT: for display; NULL none */
    uint8_t          n_choices;
    web_spk_choice_t choices[WEB_SPK_CHOICES_MAX];
    uint8_t          n_bands;
    uint16_t         band_hz[WEB_SPK_BANDS_MAX];
} web_spk_setting_t;

typedef struct {
    bool        valid;
    uint32_t    age_s;                  /* since the last read that returned it; WEB_SPK_AGE_NONE unknown */
    int16_t     v, min, max;            /* integer capabilities; min and max with has_range */
    bool        has_range;
    const char *name;                   /* the value's name (a preset); NULL none */
    char        text[WEB_SPK_TEXT_MAX]; /* text capabilities */
    uint8_t     n;                      /* list capabilities */
    int16_t     list[WEB_SPK_BANDS_MAX];
    uint8_t     n_cells;                /* the battery */
    struct {
        const char *name;               /* "battery" (the only one), "left", "right", "case" */
        uint8_t     percent;
        int8_t      charging;           /* -1 unknown, 0 no, 1 yes */
    } cells[WEB_SPK_CELLS_MAX];
} web_spk_value_t;

/* The last query's outcome on the current link. */
typedef enum {
    WEB_SPK_Q_NONE = 0,     /* none yet */
    WEB_SPK_Q_OK,
    WEB_SPK_Q_NO_DRIVER,    /* no driver matched the speaker: no control */
    WEB_SPK_Q_NO_SERVICE,   /* the driver's control service was not found */
    WEB_SPK_Q_TIMEOUT,      /* no reply */
    WEB_SPK_Q_NO_LINK,
    WEB_SPK_Q_FAILED,
    WEB_SPK_Q_IDENTIFYING,  /* the speaker is not identified yet: asked again soon */
} web_spk_query_t;

typedef struct {
    bool        compiled;           /* speaker control is in this image; nothing else is written without it */
    bool        writes;             /* the image has the drivers' write rows */
    bool        link_up;
    const char *driver;             /* the chosen driver; NULL or "" none (yet) */
    uint8_t     query;              /* web_spk_query_t */
    bool        query_running;
    uint32_t    query_age_s;        /* WEB_SPK_AGE_NONE: none yet */
    uint32_t    refresh_s;          /* the periodic refresh's interval */
    web_spk_value_t   cap[WEB_SPK_CAPS];
    web_spk_setting_t set[WEB_SPK_CAPS];
    /* The last write of the page on this link. */
    bool        has_last;
    uint8_t     last_cap;           /* WEB_SPK_* */
    bool        last_pending;       /* queued or running: no result yet */
    const char *last_result;        /* "confirmed", "refused", "restarting", ... (the speaker component's names) */
    const char *last_reason;        /* "blocked": the driver's reason; NULL none */
    uint32_t    last_age_s;         /* since the result (since the request while pending) */
} web_spkctl_t;

/* "model", "firmware", "battery", "volume", "eq_preset", "eq_curve", "hq_codec", "firmware2", "noise_mode"; NULL
 * otherwise. */
const char *web_spk_cap_name(unsigned cap);

/* Same contract as web_json_state(). Without compiled the document is {"compiled":false}. */
size_t web_json_spkctl(const web_spkctl_t *s, char *buf, size_t cap);

/* A write of the page: INT and CHOICE one value, BANDS one gain per band. */
typedef struct {
    uint8_t cap;                         /* WEB_SPK_* */
    uint8_t n;
    int16_t v[WEB_SPK_BANDS_MAX];
} web_spk_req_t;

typedef enum {
    WEB_SPK_REQ_OK = 0,
    WEB_SPK_REQ_BAD_JSON,       /* not {"cap":"..","value":..} */
    WEB_SPK_REQ_UNKNOWN_CAP,    /* not a capability the page knows */
    WEB_SPK_REQ_NOT_SETTABLE,   /* the driver describes no setting for it (or no speaker is identified) */
    WEB_SPK_REQ_BAD_VALUE,      /* not a value the description allows */
} web_spk_req_result_t;

/* True when r fits s: count, range, step, or one of the choices. */
bool web_spk_check(const web_spk_setting_t *s, const web_spk_req_t *r);

/*
 * Parses {"cap":"eq_preset","value":255}, {"cap":"volume","value":9} or
 * {"cap":"eq_curve","value":[-60,-30,0,...]} (gains in tenths of a dB),
 * members in either order, and checks the value against set[cap], the
 * driver's description at the time of the request. Integers only, within the
 * range of int16_t; on a refusal out is zero.
 */
web_spk_req_result_t web_parse_spk_set(const char *body, size_t len, const web_spk_setting_t set[WEB_SPK_CAPS],
                                       web_spk_req_t *out);
const char *web_spk_req_text(web_spk_req_result_t r);

/* --- POST /api/wifi, /api/key, /api/ap_key: secrets ---------------------- */

/*
 * None of these ever puts a value into a result, a text or a document; on
 * every refusal the outputs are wiped. The caller wipes its body buffer and
 * the outputs after use.
 */
#define WEB_SSID_MAX 33
#define WEB_PASS_MAX 65
#define WEB_KEY_MAX  64

/* {"ssid":"..","password":".."}: an SSID of 1..32 bytes, a password that is
 * empty, 8..63 printable ASCII characters or 64 hex digits. */
web_set_result_t web_parse_wifi(const char *body, size_t len, char ssid[WEB_SSID_MAX], char pass[WEB_PASS_MAX]);

/* {"key":"..","confirm":".."}: both the same, 8..63 printable ASCII
 * characters (the access key; also the access point's key, which may be
 * empty when allow_empty: an open access point). */
web_set_result_t web_parse_new_key(const char *body, size_t len, bool allow_empty, char key[WEB_KEY_MAX]);

/* --- Access to the page ---------------------------------------------------- */

/*
 * The password of an "Authorization: Basic .." header (the browser's own
 * prompt; the user name is not looked at). False when the header is not
 * Basic, not valid base64, has no ':' or no password, or the password does
 * not fit cap; out is then empty.
 */
bool web_basic_password(const char *hdr, char *out, size_t cap);

typedef struct {
    bool key_set;      /* an access key is stored */
    bool ap_trusted;   /* the request came through the own access point and ota_access_ap_trusted() says so */
    bool locked;       /* the wait after a wrong key runs */
    bool given;        /* the request carries a password */
    bool key_ok;       /* ... and it is the key */
} web_auth_in_t;

typedef enum {
    WEB_AUTH_OPEN = 0,  /* no key stored, or trusted through the access point */
    WEB_AUTH_OK,
    WEB_AUTH_ASK,       /* 401 with the prompt; not counted as a guess */
    WEB_AUTH_WRONG,     /* 401 with the prompt; counted, the wait grows */
    WEB_AUTH_LOCKED,    /* 429 until the wait is over; the key is not checked */
} web_auth_t;

web_auth_t web_auth_decide(const web_auth_in_t *in);

/* --- GET /api/config ------------------------------------------------------- */

typedef struct {
    bool     key_set, ap_trusted, via_ap;
    bool     wifi_set;              /* a network is stored */
    char     ssid[WEB_SSID_MAX];    /* its name (never the password) */
    bool     wifi_up;
    uint32_t ip;                    /* network order */
    int      rssi;
    unsigned channel, wifi_ch, last_reason;
    cfg_wifi_trial_t trial;
    bool     ap_on, ap_key_set;
    char     ap_ssid[33];
    char     name[WEB_SET_VALUE_MAX];
    char     hostname[33];
    unsigned port;
} web_config_t;

/* Where the device's part of the snapshot comes from. get_wifi and
 * get_ap_key also give the password and the key (the settings' getters);
 * the collector keeps those in locals that it wipes. get_link fills the
 * rest (link, trial, access point, access). */
typedef struct {
    bool (*get_wifi)(char ssid[WEB_SSID_MAX], char pass[WEB_PASS_MAX]);
    bool (*get_ap_key)(char key[WEB_KEY_MAX]);
    bool (*key_is_set)(void);
    void (*get_name)(char name[WEB_SET_VALUE_MAX]);
    void (*get_hostname)(char host[33]);
    void (*get_link)(web_config_t *c);
} web_config_src_t;

void web_config_collect(web_config_t *c, const web_config_src_t *src);
size_t web_json_config(const web_config_t *s, char *buf, size_t cap);

/* Whether a Content-Type header value is application/json (parameters such
 * as "; charset=utf-8" allowed, case ignored). A browser sends a cross-site
 * form only as a form or text/plain, and a cross-site script cannot send
 * JSON without the device's consent in a preflight, which it never gives. */
bool web_content_type_json(const char *ct);

#ifdef __cplusplus
}
#endif

#endif /* WEB_JSON_H */
