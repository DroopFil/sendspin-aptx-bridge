/*
 * Internal to the bt_source task's sources: bt_source.c (task, connection
 * manager, stack callbacks) and the bt_src_*.c files beside it. The task's
 * state and message types, the constants they share, and the functions and
 * variables one of them uses from another. Not for bt_stream.c or
 * bt_link.c, and not part of the component's API.
 */

#ifndef BT_SOURCE_INT_H
#define BT_SOURCE_INT_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_gap_bt_api.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "bt_disc_list.h"
#include "bt_source_priv.h"
#include "codec_sbc_tune.h"
#if CONFIG_BT_SOURCE_LINK_POLICY
#include "bt_conn_policy.h"
#endif

/*
 * LDAC leads the preference "auto": "auto" is the default preference and has
 * to reach the best codec a speaker has. Without LDAC in it, a speaker whose
 * other vendor codecs are known to be absent is never offered LDAC and stays
 * on SBC.
 */
#define AUTO_LDAC_RANK CODEC_AUTO_LDAC_FIRST

/* Internal RAM for the whole run: sized to the task's deepest path
 * (connection set-up with codec negotiation and the NVS writes of the
 * speaker's record) with a margin. */
#define TASK_STACK          3584
#define TASK_PRIO           8
#define TASK_CORE           0
#define QUEUE_LEN           24
#define TICK_MS             100

#define BACKOFF_MIN_MS      2000
#define BACKOFF_MAX_MS      30000
#define INQUIRY_LEN         10        /* x 1.28 s */
#define INQUIRY_PAUSE_MS    5000
#define MEDIA_START_DELAY_MS 300
#define MEDIA_TIMEOUT_MS    5000
#define START_FAILS_RECONNECT 8
#define RSSI_PERIOD_MS      5000
#define AUTH_FAILS_UNBOND   3
#define PAGING_TIMEOUT_MS   45000     /* no connection result at all: start over */
#define STALL_MS            3000      /* stream running, nothing accepted by the stack */
#define RATE_REQ_TIMEOUT_MS 8000      /* a rate request without an encoder at any rate by then fails */
#define BOOT_PAGE_DELAY_MS  4000      /* give a speaker that lost us a chance to reconnect first */
#define INCOMING_GRACE_MS   10000     /* the speaker's own connection is coming up: do not page */
#define PROBE_ACL_WAIT_MS   8000      /* capability probe: longest wait for the ACL to go before paging */
#define CAPS_WAIT_MS        2000      /* a link we opened: wait this long for the speaker's endpoint report */
#define CODEC_EVT_MIN_MS    1000      /* codec event again on a new frames-per-packet value, at most this often */

/* AVRCP transaction labels */
#define TL_GET_CAPS         0
#define TL_RN_VOLUME        1
#define TL_SET_VOLUME       2

/* Bonded-address cache: refreshed this often (bt_src_disc.c). */
#define BOND_REFRESH_US (5 * 1000000LL)

typedef enum {
    M_IDLE = 0,       /* nothing to connect to */
    M_WAIT,           /* waiting until next_try_us */
    M_INQUIRY,
    M_PAGING,         /* connect issued or incoming connection in progress */
    M_CONNECTED,
    M_DISCONNECTING,
#if CONFIG_BT_SOURCE_STANDIN
    M_STANDIN,        /* no link: the stand-in stream runs in its place (bt_source_standin()) */
#endif
} mstate_t;

#if CONFIG_BT_SOURCE_STANDIN
#define STANDIN_ON() (bts.m == M_STANDIN)
#else
#define STANDIN_ON() false
#endif

typedef enum {
    MEDIA_IDLE = 0,
    MEDIA_STARTING,
    MEDIA_STARTED,
    MEDIA_STOPPING,
} media_t;

typedef enum {
    MSG_A2D = 0,
    MSG_AVRC_CT,
    MSG_AVRC_TG,
    MSG_DISC_RES,
    MSG_DISC_STATE,
    MSG_AUTH,
    MSG_SNK_CAPS,
    MSG_SET_TARGET,
    MSG_SCAN,
    MSG_PAIRING,
    MSG_DISCONNECT,
    MSG_STREAM,
    MSG_CODEC_PREF,
    MSG_ACL,
    MSG_LINK_CFG,
    MSG_LINK_INFO,
    MSG_PIPE,
    MSG_LDAC_LEVEL,
    MSG_CAPS_CLEAR,
    MSG_BASE_RATE,
    MSG_LDAC_RATES,
    MSG_RATE_REQ,
    MSG_PROBE,
    MSG_SBC_TUNE,
    MSG_PSCAN,
    MSG_DISC_LIST,
#if CONFIG_BT_SOURCE_LINK_POLICY
    MSG_SINK_RECORD,
    MSG_ROLE_FORGET,
#endif
#if CONFIG_BT_SOURCE_STANDIN
    MSG_STANDIN,
#endif
} msg_type_t;

/* The AVRCP controller events bt_source handles, reduced to the fields it
 * reads. The stack's own parameter union is sized for its largest event
 * (metadata and player-application responses), several hundred bytes, and
 * every slot of the task queue would pay for it in internal RAM. */
typedef struct {
    esp_avrc_conn_hdl_t conn_hdl;
    bool connected;            /* CONNECTION_STATE */
    uint32_t feat_mask;        /* REMOTE_FEATURES */
    uint16_t tg_feat_flag;
    esp_avrc_rn_evt_cap_mask_t evt_set; /* GET_RN_CAPABILITIES_RSP */
    uint8_t event_id;          /* CHANGE_NOTIFY */
    uint8_t volume;            /* CHANGE_NOTIFY (volume), SET_ABSOLUTE_VOLUME_RSP */
} avrc_ct_msg_t;

typedef struct {
    msg_type_t type;
    int event;
    union {
        esp_a2d_cb_param_t a2d;
        avrc_ct_msg_t ct;
        esp_avrc_tg_cb_param_t tg;
        struct {
            uint8_t bda[6];
            char name[BT_SOURCE_NAME_MAX];
            int8_t rssi;
            uint32_t cod;
        } disc;
        struct {
            uint8_t bda[6];
            int stat;
        } auth;
        struct {
            uint8_t bda[6];
            bool up;
        } acl;
        struct {
            uint8_t reported;         /* CODEC_ID_BIT()s of the vendor codecs usable at our rate */
            uint8_t ldac_value[2];
            bool has_sbc;
            uint8_t n_eps;            /* endpoints in the report */
            bool aac_present;         /* the report had an AAC endpoint (aac_value its element) */
            uint8_t aac_value[6];
        } caps;
        struct {
            uint8_t addr[6];
            bool has_addr;
            char name[BT_SOURCE_NAME_MAX];
        } target;
        uint32_t u32;
        bool b;
        audio_pipe_t *pipe;
#if CONFIG_BT_SOURCE_LINK_POLICY
        bcp_record_t rec;
#endif
    };
} msg_t;

typedef struct {
    QueueHandle_t q;
    TaskHandle_t task;
    portMUX_TYPE lock;            /* fields read by API functions from other tasks */
    bt_source_event_cb_t event_cb;
    void *event_ctx;

    char device_name[BT_SOURCE_NAME_MAX];
    char target_name[BT_SOURCE_NAME_MAX];
    uint8_t target_addr[6];
    bool target_addr_valid;
    uint8_t mem_addr[6];          /* remembered from an inquiry (own NVS entry) */
    bool mem_valid;
    char mem_name[BT_SOURCE_NAME_MAX];
    uint8_t found_addr[6];        /* inquiry hit being connected */
    bool found_valid;
    char found_name[BT_SOURCE_NAME_MAX];

    mstate_t m;
    media_t media;
    bool a2d_ready;               /* profile up */
    bool seps_dirty;              /* endpoints do not match the preference yet */
    int seps_pending;             /* registrations in flight */
    bt_source_codec_pref_t pref;
    uint32_t rate;                /* base rate: the endpoints offer it, the speaker record is kept for it */
    uint8_t ldac_sf;              /* LDAC rate bits wanted for the endpoint (bt_source_set_ldac_rates()) */
    uint32_t ldac_want_hz;        /* rate a new LDAC link starts at */
    bool ldac_rates_pending;      /* ldac_sf not applied yet: waits for a moment without a link */
    uint32_t rate_req;            /* rate request in progress (bt_source_request_rate()); 0 none */
    int64_t rate_req_until_us;    /* ... given up then */
    uint32_t enc_rate_last;       /* rate of the last encoder opened, for rate_switches */
    uint32_t rate_switches;       /* encoders opened at another rate than the one before, since boot */
    unsigned pipe_bits;           /* sample width of the pipe */
    SemaphoreHandle_t pipe_done;  /* bt_source_set_pipe() waits on it */
    const esp_a2d_mcc_t *seps[ESP_A2D_MAX_SEPS]; /* capability last registered per SEID */

    int64_t next_try_us;
    int64_t paging_since_us;
    int64_t page_not_before_us;   /* paging deferred until then (see start_attempt) */
    uint32_t stall_pkts;          /* packets_sent at the last check */
    int64_t stall_since_us;       /* last time packets_sent moved */
    uint32_t backoff_ms;
    bool fast_retry;              /* reconnect right away (our own disconnect for a codec change) */

    uint8_t peer[6];
    bool peer_valid;
    esp_a2d_conn_hdl_t conn;
    uint16_t mtu;
    codec_caps_record_t rec;      /* the speaker's codecs, as links showed them (NVS); see bts_caps_of() */
    bool rec_valid;
    bool link_reported;           /* the speaker's endpoint report arrived for this link */
    bool link_incoming;           /* the speaker opened this link (its report covers one endpoint) */
    int64_t caps_wait_until_us;   /* a probe decision waits for that report until then */
    bool probe_waiting;           /* a reconnect may follow the report: no stream start meanwhile */
    uint8_t link_skip;            /* CODEC_ID_BIT()s not usable on this link (encoder failed, no configuration) */
    uint8_t probe_tried;          /* CODEC_ID_BIT()s a reconnect was made for (probe, missing endpoint) */
    uint8_t ldac_ceil;            /* link ceiling of the open LDAC encoder; 0xff: no LDAC encoder */
    uint32_t evt_fpp;             /* frames per packet last reported in BT_SOURCE_EVT_CODEC */
    int64_t evt_at_us;

    esp_a2d_mcc_t cfg_mcc;
    bool cfg_valid;
    esp_a2d_mcc_t enc_mcc;
    const codec_ops_t *ops;
    codec_enc_t *enc;
    codec_plan_t plan;
    uint16_t payload_max;
    uint8_t sbc_bitpool;
    /* The last encoder opened, kept after it is closed: what it takes from
       the internal heap (under lock; see bt_source_internal_need()). */
    struct {
        uint32_t rate_hz;         /* 0: no encoder opened yet */
        uint32_t frames;          /* frames per packet of the level in force when last seen */
        bool ldac;
        size_t ctx_bytes;         /* internal octets its opening took, table copies excluded */
    } enc_last;

    bool want_stream;
    int64_t next_start_us;
    int64_t media_deadline_us;
    int start_failures;
    bool switch_pending;          /* codec switch waits for the stream to be suspended */
    esp_a2d_mcc_t switch_mcc;
    bool reconfig_pending;        /* set_pref_mcc in flight */
    codec_sbc_tune_t sbc_tune;    /* the setting sbc */
    esp_a2d_cie_sbc_t sbc_peer;   /* the speaker's SBC endpoint chosen for this link */
    bool sbc_peer_valid;
    bool sbc_tune_tried;          /* this link was reconfigured for the setting once */
    bool sbc_tune_inflight;       /* the switch in flight is that reconfiguration */
    bool sbc_tune_refused;        /* the speaker refused it: joint stereo until the setting changes */
    unsigned suspend_refusals;    /* refusals of the suspend asked for now (bt_media_retry.h) */
    int64_t suspend_retry_us;     /* no suspend request before this; 0: none waiting */

    esp_avrc_conn_hdl_t avrc_hdl;
    bool abs_vol;

    int64_t next_rssi_us;
    int8_t rssi;
    bool rssi_valid;
    int64_t discoverable_until_us;
    int auth_fails;
    uint8_t auth_fail_addr[6];
    uint8_t seen[16][6];          /* devices already logged in this inquiry */
    unsigned seen_n;

    bt_source_state_t reported;
    uint32_t connects, disconnects, connect_attempts;
    uint8_t last_disc;            /* reason of the last end of a link: 0 none yet, 1 normal, 2 link loss */
} bt_src_t;

#define BDA_FMT "%02x:%02x:%02x:%02x:%02x:%02x"
#define BDA_ARG(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5]

#if CONFIG_BT_SOURCE_LINK_POLICY
typedef struct {
    bcp_role_t role;
    bcp_page_t page;
    bcp_short_t shrt;
    bool hold;                    /* stream start held until the role is judged */
    bool role_page;               /* the next page is the one of a role reconnect */
    bool target_acl;              /* the target's ACL link is up */
    uint32_t role_drop_ms;        /* when the role reconnect dropped the link */
    bool scan_off;                /* page scan switched off for a page */
    uint16_t page_to;             /* page timeout last set; 0: the stack's default */
    int64_t next_second_us;
    uint8_t acl_links;
    bt_source_page_gate_t gate;
    void *gate_ctx;
    uint32_t role_reconnects, pages, pages_deferred;
    bcp_record_t rec;             /* the speaker's record (NVS) */
    bool rec_valid;
    bt_source_radio_link_t radio; /* radio facts, under bts.lock */
} bts_lp_t;

#define PAGE_TO_DEFAULT 0x2000u   /* the stack's page timeout, 5.12 s */

#define ROLE_HOLD() (bts_lp.hold)
#else
#define ROLE_HOLD() false
#define bts_backoff_max_ms() BACKOFF_MAX_MS
#endif

#if CONFIG_BT_SOURCE_STANDIN
/* The stand-in link: the audio MTU a typical LDAC sink reports, and packet
 * types that allow every EDR packet (largest baseband payload: a 3-DH5). */
#define STANDIN_MTU     666
#define STANDIN_MAX_BB  1021
#define STANDIN_RATE_HZ 96000
#endif

#if CONFIG_BT_SOURCE_STANDIN
#define STANDIN_WANTED() bts_standin_want
#else
#define STANDIN_WANTED() false
#define bts_standin_enter() ((void)0)
#endif

extern bt_src_t bts;
#if CONFIG_BT_SOURCE_LINK_POLICY
extern bts_lp_t bts_lp;
#endif

/* --- bt_source.c: task, connection manager, stack callbacks --- */
void bts_post(const msg_t *msg);
void bts_emit(const bt_source_event_t *evt);
bool bts_current_target(uint8_t out[6]);
#if CONFIG_BT_SOURCE_LINK_POLICY
extern volatile bool bts_role_reconnect;
#endif
void bts_update_state(void);
extern volatile bool bts_ps_keep_on;
extern bool bts_ps_off;
extern bool bts_ps_streaming;
void bts_stream_scan(bool streaming);
void bts_schedule_retry(uint32_t delay_ms);
void bts_page(const uint8_t addr[6]);
void bts_request_media_suspend(void);
void bts_reconnect_now(void);

/* --- bt_src_disc.c: inquiry, device search for display, bonded devices --- */
extern int64_t bts_bonds_next_us;
void bts_bonds_refresh(void);
extern SemaphoreHandle_t bts_disc_mx;
extern StaticSemaphore_t bts_disc_mx_buf;
extern bool bts_disc_active;
extern bool bts_disc_draining;
extern int64_t bts_disc_until_us;
bool bts_disc_holds_radio(void);
void bts_disc_list_end(bt_disc_why_t why, bool cancel);
void bts_log_bonded(void);
void bts_start_inquiry(void);
void bts_on_disc_res(const msg_t *msg);
void bts_on_disc_state(bool started);
void bts_on_disc_list(bool force);
void bts_disc_res_to_msg(const esp_bt_gap_cb_param_t *param, msg_t *msg);

/* --- bt_src_codec.c: codec selection, endpoints, the speaker's codec record --- */
void bts_mcc_hex(const esp_a2d_mcc_t *mcc, char *out, size_t cap);
bt_source_codec_t bts_codec_of_ops(const codec_ops_t *ops);
codec_id_t bts_id_of_ops(const codec_ops_t *ops);
uint8_t bts_id_bit(codec_id_t id);
bt_source_codec_t bts_codec_of(const esp_a2d_mcc_t *mcc);
const codec_peer_caps_t *bts_caps_of(const uint8_t addr[6]);
uint8_t bts_offered_mask(void);
void bts_forget_caps(const char *why);
void bts_register_seps(void);
bool bts_seps_match_pref(void);
void bts_do_codec_switch(void);
void bts_apply_pref_on_link(void);
void bts_note_sink_caps(const msg_t *msg);

/* --- bt_src_lp.c: link policy (CONFIG_BT_SOURCE_LINK_POLICY) --- */
#if CONFIG_BT_SOURCE_LINK_POLICY
uint32_t bts_now_ms(void);
void bts_lp_scan_on(void);
void bts_lp_scan_for_page(void);
void bts_lp_sink_seen(void);
uint8_t bts_lp_rec_outcome(void);
void bts_lp_store_record(const bcp_record_t *rec);
void bts_lp_record_for_peer(bcp_record_t *out);
uint8_t bts_lp_role_event(uint8_t event);
void bts_lp_forget_record(void);
uint32_t bts_backoff_max_ms(void);
void bts_lp_radio_refresh(void);
bool bts_lp_connected(int64_t now);
#endif

/* --- bt_src_enc.c: encoder, stream start and stop, rates --- */
#if CONFIG_BT_SOURCE_LINK_POLICY
extern volatile uint8_t bts_ldac_limit;
extern volatile uint8_t bts_ldac_limit_reason;
#endif
#if CODEC_LDAC_ENABLED
unsigned bts_ldac_user_level(void);
unsigned bts_ldac_wanted_level(void);
#endif
void bts_stop_stream_task(void);
void bts_close_encoder(void);
void bts_end_rate_request(uint32_t link_hz);
bool bts_open_encoder(bool *unusable);
bool bts_prepare_encoder_for_stream(void);
void bts_start_stream_task(void);
void bts_follow_fpp(int64_t now);
void bts_set_pipe(audio_pipe_t *pipe);
void bts_set_base_rate(uint32_t rate);
void bts_apply_ldac_rates_now(void);
void bts_apply_ldac_rates_if_idle(void);
void bts_set_ldac_rates(uint8_t sf, uint32_t want_hz);
void bts_request_rate(uint32_t hz);

/* --- bt_src_standin.c: stand-in link (CONFIG_BT_SOURCE_STANDIN) --- */
#if CONFIG_BT_SOURCE_STANDIN
extern volatile bool bts_standin_want;
void bts_standin_exit(const char *why);
void bts_standin_enter(void);
void bts_standin_tick(int64_t now);
#endif

/* --- bt_src_avrc.c: AVRCP --- */
void bts_on_avrc_ct(int event, const avrc_ct_msg_t *p);
void bts_on_avrc_tg(int event, const esp_avrc_tg_cb_param_t *p);
void bts_avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param);
void bts_avrc_tg_cb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t *param);

/* --- bt_src_api.c: API messages and the posting API --- */
void bts_on_api(const msg_t *msg);

/* --- small helpers every file uses --- */

static inline int64_t bts_now_us(void)
{
    return esp_timer_get_time();
}

static inline esp_err_t bts_post_simple(msg_type_t t, uint32_t u, bool b)
{
    if (bts.q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    msg_t msg = { .type = t };
    if (t == MSG_STREAM) {
        msg.b = b;
    } else {
        msg.u32 = u;
    }
    bts_post(&msg);
    return ESP_OK;
}

#endif /* BT_SOURCE_INT_H */
