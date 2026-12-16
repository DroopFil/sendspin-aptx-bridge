/*
 * Internals shared by the bt_source sources.
 */

#ifndef BT_SOURCE_PRIV_H
#define BT_SOURCE_PRIV_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_a2dp_api.h"
#include "freertos/FreeRTOS.h"

#include "bt_source.h"
#include "bt_source_diag.h"
#include "codec.h"
#include "codec_offer.h"
#include "codec_select.h"

/* --- stream task (bt_stream.c) --------------------------------------------- */

/* What the stream task needs for one stream; owned by the caller until bt_stream_stop() returns. */
typedef struct {
    const codec_ops_t *ops;
    codec_enc_t *enc;
    codec_plan_t plan;
    esp_a2d_conn_hdl_t conn;
#if CONFIG_BT_SOURCE_STANDIN
    bool standin;           /* count and free each packet instead of sending it */
#endif
} bt_stream_params_t;

esp_err_t bt_stream_init(int core, unsigned priority);

/* Start sending; the task must be stopped. Returns at once. */
void bt_stream_start(const bt_stream_params_t *p);

/* Stop sending and wait until the stream task no longer touches the encoder. */
void bt_stream_stop(void);

/* Whether the stream task is sending: false also after it gave up because the stack refused the stream. */
bool bt_stream_running(void);

/* Only while the stream task is stopped: a running stream keeps the pipe it started with. */
void bt_stream_set_pipe(audio_pipe_t *pipe);
/* Sample width the encoder gets from a pipe of pipe_bits: 24 only where the codec carries it. */
unsigned bt_stream_enc_bits(const codec_ops_t *ops, unsigned pipe_bits);
void bt_stream_set_progress_cb(bt_source_progress_cb_t cb, void *ctx);
void bt_stream_get_progress(bt_source_progress_t *p);
void bt_stream_get_stats(bt_source_stats_t *st, bool reset_window);
/*
 * Codecs with levels: frames per packet of the running stream's plan as
 * the last plan_refresh() left it; 0 when no stream runs or the codec has
 * no levels.
 */
unsigned bt_stream_cur_fpp(void);

/* Internal octets the stream task's PCM buffer holds now (0: none, or in external RAM). */
size_t bt_stream_pcm_internal(void);

/*
 * Free the PCM buffer a finished stream left (it is kept between streams so
 * the next one need not allocate). Only while no stream runs; returns the
 * octets freed. For an encoder open that found no room.
 */
size_t bt_stream_pcm_release(void);

#if CONFIG_BT_SOURCE_STANDIN
/* Packets and payload octets a stand-in stream counted instead of sending, since boot. */
void bt_stream_standin_counts(uint32_t *packets, uint64_t *octets);
#endif

/* --- log tap (bt_logtap.c) ------------------------------------------------- */

void bt_logtap_get(bt_source_stats_t *st, bool reset_window);
/* Keep the counted stack tags at warning or above (bt_source_init()). */
void bt_logtap_keep_tag_levels(void);

/* --- link settings (bt_link.c), called from the bt_source task --------------- */

void bt_link_set_cfg(const bt_source_link_cfg_t *c);
void bt_link_get_cfg(bt_source_link_cfg_t *c);
void bt_link_apply_tx_power(void);
void bt_link_apply_afh(void);
void bt_link_apply_pkt_types(const uint8_t peer[6]);
void bt_link_apply_role(const uint8_t peer[6]);
/* Whether the next page of the bridge lets the paged device take the
 * master role at the connection (the stack's setting for its pages). */
void bt_link_page_allow_switch(bool allow);
void bt_link_on_connected(const uint8_t peer[6]);
void bt_link_poll(const uint8_t peer[6]);
void bt_link_log_info(const uint8_t peer[6]);
void bt_link_get_info(bt_source_link_info_t *out);
void bt_link_reset_info(void);
/* GAP callback context: packet type and AFH results. */
void bt_link_on_gap(int event, const void *param);
/* The peer's EDR packet features from the stack's ACL table and the largest
 * baseband payload the link's packet types allow (0 unknown); false while
 * the features have not been read. */
bool bt_link_peer_edr(const uint8_t peer[6], bool *edr3, bool *edr_5slot, uint16_t *max_bb);
#if CONFIG_BT_SOURCE_LINK_POLICY
/* Role on the link now (0 master, 1 slave, 0xff unknown), from the stack's ACL table. */
uint8_t bt_link_role(const uint8_t peer[6]);
/* Largest baseband payload the link's packet types allow; 0 unknown. */
uint16_t bt_link_max_bb(const uint8_t peer[6]);
#endif

/* --- NVS (bt_source_nvs.c)-------------------------------------------------- */

bool bt_nvs_load_peer(uint8_t addr[6], char *name, size_t name_len);
void bt_nvs_store_peer(const uint8_t addr[6], const char *name);
void bt_nvs_forget_peer(void);
bool bt_nvs_load_caps(codec_caps_record_t *rec);
void bt_nvs_store_caps(const codec_caps_record_t *rec);
void bt_nvs_forget_caps(void);
#if CONFIG_BT_SOURCE_LINK_POLICY
/* The speaker's record of the link policy (bt_conn_policy.h), as its blob. */
/* Up to len bytes of the speaker's link record; its length, 0 if none. */
size_t bt_nvs_load_radio(uint8_t *blob, size_t len);
void bt_nvs_store_radio(const uint8_t *blob, size_t len);
void bt_nvs_forget_radio(void);
#endif

/* --- capability probe (bt_capprobe.c) ------------------------------------------ */

#define BT_PROBE_OP_RECONNECT 0x1u  /* register the endpoints anew and open a new link */
#define BT_PROBE_OP_IDENT     0x2u  /* apply the probe's identity (or the bridge's own) */

#if CONFIG_BT_SOURCE_CAPPROBE
/* Probe mode: no codec record learned, no encoder, no stream, no codec switches. */
bool bt_probe_active(void);
/* In probe mode: the endpoints to register instead of ids at base_rate; false: the normal ones. */
bool bt_probe_seps(codec_id_t ids[ESP_A2D_MAX_SEPS], uint32_t base_rate, const esp_a2d_mcc_t *out[ESP_A2D_MAX_SEPS]);
/* Rate the registered endpoints are for. */
uint32_t bt_probe_rate(uint32_t base_rate);
void bt_probe_registered(void);
void bt_probe_link_up(const uint8_t bda[6], bool incoming);
void bt_probe_cfg(const esp_a2d_mcc_t *mcc);
void bt_probe_report(unsigned n);
void bt_probe_apply_ident(const char *own_name);
/* For the probe: post ops (BT_PROBE_OP_*) to the bt_source task (bt_src_api.c); the preference's ranking
   (bt_src_codec.c). */
void bt_source_probe_post(uint32_t ops);
unsigned bt_source_probe_ranking(codec_id_t out[CODEC_ID_COUNT]);
#else
static inline bool bt_probe_active(void) { return false; }
static inline bool bt_probe_seps(codec_id_t ids[ESP_A2D_MAX_SEPS], uint32_t base_rate,
                                 const esp_a2d_mcc_t *out[ESP_A2D_MAX_SEPS])
{
    (void)ids;
    (void)base_rate;
    (void)out;
    return false;
}
static inline uint32_t bt_probe_rate(uint32_t base_rate) { return base_rate; }
static inline void bt_probe_registered(void) {}
static inline void bt_probe_link_up(const uint8_t bda[6], bool incoming) { (void)bda; (void)incoming; }
static inline void bt_probe_cfg(const esp_a2d_mcc_t *mcc) { (void)mcc; }
static inline void bt_probe_report(unsigned n) { (void)n; }
static inline void bt_probe_apply_ident(const char *own_name) { (void)own_name; }
#endif

#if CONFIG_BT_SOURCE_SBC_SELFTEST
/* Stream task, just before a media packet goes to the stack: a copy for
 * "sbctest live" while a capture is armed (bt_sbctest.c). */
void bt_sbctest_capture(const uint8_t *data, uint16_t len, uint16_t nf, uint32_t ts);
#endif

#endif /* BT_SOURCE_PRIV_H */
