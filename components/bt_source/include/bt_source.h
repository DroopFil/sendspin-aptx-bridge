/*
 * bt_source: Bluetooth A2DP source towards one speaker, with the vendor
 * codecs the build has (LDAC, aptX HD, aptX, AAC) preferred as the codec
 * preference says and SBC as fallback, AVRCP absolute volume and button
 * events, a connection manager and a paced stream task.
 *
 * Threads:
 *   - Bluedroid callbacks only copy their data and post it to the bt_source
 *     task (core 0), which runs the connection state machine, opens the
 *     encoders and calls the application's event callback.
 *   - The stream task (core 1, high priority) pulls PCM from the
 *     application's audio_pipe, encodes and sends one packet per deadline.
 *   - Every public function may be called from any task after
 *     bt_source_init(), unless noted otherwise.
 *
 * PCM: an audio_pipe, interleaved stereo with 16- or 24-bit samples, at the
 * rate of the link. Every endpoint offers the base rate (44.1 or 48 kHz,
 * bt_source_set_base_rate()); the LDAC endpoint may list 88.2 and 96 kHz
 * as well (bt_source_set_ldac_rates()). Nothing is resampled: the
 * application keeps the pipe at the rate the link runs (BT_SOURCE_EVT_CODEC
 * and BT_SOURCE_EVT_RATE). 24-bit samples reach the encoder where the codec
 * carries them (aptX HD, LDAC) and are rounded to 16 bits for the others.
 */

#ifndef BT_SOURCE_H
#define BT_SOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_a2dp_api.h"
#include "esp_err.h"
#include "sdkconfig.h"
#include "audio_pipe.h"
#include "bt_disc_list.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Our name as seen by the speaker when the application gives none. */
#ifndef BT_SOURCE_DEFAULT_DEVICE_NAME
#define BT_SOURCE_DEFAULT_DEVICE_NAME "Audio bridge"
#endif

#define BT_SOURCE_NAME_MAX 64

typedef enum {
    BT_SOURCE_STATE_IDLE = 0,    /* no target, or stopped */
    BT_SOURCE_STATE_SCANNING,    /* inquiry for the target name */
    BT_SOURCE_STATE_CONNECTING,  /* paging the target, or waiting to page it again */
    BT_SOURCE_STATE_CONNECTED,   /* A2DP link up, no audio stream */
    BT_SOURCE_STATE_STREAMING,   /* A2DP stream started, packets flowing */
} bt_source_state_t;

typedef enum {
    BT_SOURCE_CODEC_NONE = 0,
    BT_SOURCE_CODEC_SBC,
    BT_SOURCE_CODEC_APTX,
    BT_SOURCE_CODEC_APTX_HD,
    BT_SOURCE_CODEC_LDAC,          /* only in a build with CODEC_LDAC */
    BT_SOURCE_CODEC_AAC,           /* only in a build with CODEC_AAC */
} bt_source_codec_t;

/*
 * Codec preference. aptX HD needs the codec component built with it
 * (CODEC_APTX_HD_ENABLED); without it, auto and aptxhd behave like aptx.
 */
typedef enum {
    BT_SOURCE_CODEC_PREF_AUTO = 0, /* best the speaker has: LDAC, aptX HD, aptX, SBC */
    BT_SOURCE_CODEC_PREF_APTX,     /* aptX, else SBC; aptX HD is not offered to the speaker */
    BT_SOURCE_CODEC_PREF_SBC,      /* SBC only: no vendor codec is offered to the speaker at all */
    BT_SOURCE_CODEC_PREF_APTX_HD,  /* same negotiation as auto; SBC remains the mandatory fallback */
    BT_SOURCE_CODEC_PREF_LDAC,     /* LDAC, aptX HD, aptX, SBC; without CODEC_LDAC the ranking of aptxhd */
    BT_SOURCE_CODEC_PREF_AAC,      /* AAC, then the ldac ranking (auto without CODEC_LDAC); without CODEC_AAC: auto */
} bt_source_codec_pref_t;

typedef enum {
    BT_SOURCE_BUTTON_PLAY = 0,
    BT_SOURCE_BUTTON_PAUSE,
    BT_SOURCE_BUTTON_STOP,
    BT_SOURCE_BUTTON_NEXT,
    BT_SOURCE_BUTTON_PREVIOUS,
    BT_SOURCE_BUTTON_VOLUME_UP,
    BT_SOURCE_BUTTON_VOLUME_DOWN,
} bt_source_button_t;

typedef enum {
    BT_SOURCE_EVT_STATE = 0,      /* .state */
    BT_SOURCE_EVT_CODEC,          /* .codec: negotiated codec and packet plan of the link */
    BT_SOURCE_EVT_PEER_FOUND,     /* .peer: inquiry found the target by name and connected; store .addr */
    BT_SOURCE_EVT_REMOTE_VOLUME,  /* .volume: speaker volume changed (its buttons, or the answer to set_volume) */
    BT_SOURCE_EVT_ABS_VOLUME,     /* .abs_volume_supported: known after AVRCP came up, false after it went down */
    BT_SOURCE_EVT_BUTTON,         /* .button: a passthrough command from the speaker (on press only) */
    BT_SOURCE_EVT_RATE,           /* .rate: end of a rate request (bt_source_request_rate()) */
} bt_source_event_id_t;

typedef struct {
    bt_source_event_id_t id;
    union {
        bt_source_state_t state;
        struct {
            bt_source_codec_t codec;
            uint16_t audio_mtu;        /* from the stack (L2CAP MTU minus RTP header minus 1) */
            uint16_t payload_max;      /* largest payload the stack takes for this codec */
            uint16_t frames_per_packet;/* first entry of the packet plan */
            uint32_t packet_us;        /* nominal packet interval */
            uint8_t  sbc_bitpool;      /* SBC only: bitpool in use */
            uint32_t rate_hz;          /* sampling rate of the configuration */
            uint8_t  enc_bits;         /* sample width the encoder is fed: 16 or 24 */
            uint8_t  ldac_level;       /* LDAC: level in force, 0 = HQ .. 4 = MQ; 0xff: codec without levels */
            uint8_t  ldac_ceil;        /* LDAC: best level the link carries (link ceiling); 0xff otherwise */
        } codec;
        struct {
            uint8_t addr[6];
            char name[BT_SOURCE_NAME_MAX];
        } peer;
        struct {
            uint32_t requested_hz;     /* the rate asked for */
            uint32_t rate_hz;          /* the rate the link runs now; 0: no link (a reconnect in
                                        * progress), which says nothing about the rate asked for */
            bool ok;                   /* rate_hz == requested_hz */
        } rate;
        uint8_t volume;                /* 0..100 */
        bool abs_volume_supported;
        bt_source_button_t button;
    };
} bt_source_event_t;

/* Runs in the bt_source task. Keep it short; do not call blocking bt_source functions from it. */
typedef void (*bt_source_event_cb_t)(const bt_source_event_t *evt, void *ctx);

typedef struct {
    const char *device_name;              /* our name as seen by the speaker */
    const char *target_name;              /* name substring to look for; NULL or "" disables inquiry */
    audio_pipe_t *pipe;                   /* PCM source. NULL: silence */
    uint32_t base_rate_hz;                /* 44100 or 48000: the rate every endpoint offers; 0: the pipe's rate
                                           * (44.1 kHz without a pipe) */
    uint8_t ldac_rates;                   /* LDAC builds: rate bits of the LDAC endpoint (LDAC octet 0, see
                                           * bt_source_set_ldac_rates()); 0: the base rate alone */
    uint32_t ldac_start_rate_hz;          /* LDAC builds: the rate a new LDAC link starts at; 0: 48 kHz */
    const uint8_t *target_addr;           /* 6 octets, or NULL: use the remembered address or inquiry */
    bt_source_codec_pref_t codec_pref;
    bt_source_event_cb_t event_cb;
    void *event_ctx;
    int stream_core;                      /* core of the stream task */
    unsigned stream_priority;             /* must be the highest application priority on that core */
} bt_source_config_t;

#define BT_SOURCE_CONFIG_DEFAULT() {                    \
    .device_name = BT_SOURCE_DEFAULT_DEVICE_NAME,       \
    .target_name = NULL,                                \
    .target_addr = NULL,                                \
    .pipe = NULL,                                       \
    .base_rate_hz = 0,                                  \
    .ldac_rates = 0,                                    \
    .ldac_start_rate_hz = 0,                            \
    .codec_pref = BT_SOURCE_CODEC_PREF_AUTO,            \
    .event_cb = NULL,                                   \
    .event_ctx = NULL,                                  \
    .stream_core = 1,                                   \
    .stream_priority = 20,                              \
}

/*
 * Bring up the controller (Classic only) and Bluedroid, GAP security
 * (Secure Simple Pairing "just works", legacy PIN 0000 as fallback; bonds are
 * kept in NVS by Bluedroid), AVRCP controller and target, the A2DP source with
 * its stream endpoints, and start connecting. NVS must be initialised first.
 * Call once.
 */
esp_err_t bt_source_init(const bt_source_config_t *cfg);

/*
 * Change the target speaker. addr (6 octets) wins over name; both NULL stops
 * connecting. A change drops the current link if it is to another device.
 */
esp_err_t bt_source_set_target(const uint8_t *addr, const char *name);

/* Forget the address remembered from an earlier inquiry and search by name again. */
esp_err_t bt_source_scan(void);

/*
 * Device search for display (bt_disc_list.h): an inquiry that only lists
 * the devices that answer, for the status page. It changes nothing: not the
 * target, the stored address, the bonds or the codec record. Refused while
 * a connection attempt or the target search runs, and while audio streams
 * unless force (the inquiry takes air time from the stream). It ends by
 * itself after about ten seconds, and early when a speaker connects or a
 * stream starts; connection attempts wait meanwhile. The result, or the
 * reason of a refusal, is read with bt_source_disc_get().
 */
esp_err_t bt_source_disc_start(bool force);
void bt_source_disc_get(bt_disc_list_t *out);
/* Whether the last search's list has addr; its name (may be "") into name. */
bool bt_source_disc_find(const uint8_t addr[6], char *name, size_t cap);

/* Whether addr is bonded, from a copy of the stack's list kept by the bt_source task (refreshed every few seconds). */
bool bt_source_bonded(const uint8_t addr[6]);

typedef struct {
    uint8_t  last_disc;            /* how the last link ended: 0 none since boot, 1 normal, 2 link loss */
    uint32_t pairing_window_s;     /* seconds the pairing window stays open; 0 closed */
    uint8_t  bonds;                /* bonded devices (at most 8 counted) */
} bt_source_pair_info_t;

void bt_source_get_pair_info(bt_source_pair_info_t *out);

/* Codecs the current preference allows, best first, as this build ranks them (SBC not listed); returns the count. */
unsigned bt_source_pref_ranking(bt_source_codec_t out[], unsigned max);

/* Be discoverable for `seconds` (0 ends the window), so a speaker can find and pair with us. */
esp_err_t bt_source_pairing_window(uint32_t seconds);

/* Drop the link now; the connection manager reconnects after its back-off. */
esp_err_t bt_source_disconnect(void);

/*
 * Replace the PCM source of the stream task (NULL: the stream sends
 * silence). Returns once the stream task no longer reads the previous pipe,
 * which the caller may then destroy; ESP_ERR_TIMEOUT if the bt_source task
 * did not answer (do not destroy the old pipe then). The stream restarts at
 * once with the new pipe. The pipe's rate (44.1, 48, 88.2 or 96 kHz)
 * changes nothing on the link: a pipe at another rate than the link's is
 * sent as silence, from packet to packet, until it runs at the link's rate.
 * Must not be called from a bt_source event callback.
 */
esp_err_t bt_source_set_pipe(audio_pipe_t *pipe);

/*
 * The base rate, 44100 or 48000 (the "rate" setting): the rate every
 * endpoint offers and the key of the speaker's codec record. A change
 * forgets the record and drops a live link, which connects again with
 * endpoints at the new rate (a few seconds without sound).
 */
esp_err_t bt_source_set_base_rate(uint32_t rate_hz);

/*
 * LDAC builds: rates of the LDAC endpoint as LDAC rate bits (octet 0 of the
 * capability: 0x20 44.1, 0x10 48, 0x08 88.2, 0x04 96 kHz;
 * codec_rate_mask_to_ldac()), and the rate a new LDAC link starts at when
 * the speaker has it (else the highest common rate below it, else the
 * lowest common one). A mask of 0 or of one rate: the base rate alone. The
 * endpoint itself changes
 * only without a link; while an LDAC link runs whose common rates with the
 * speaker the change affects, the link is dropped and connected again (a
 * few seconds without sound), otherwise the change waits for the next
 * disconnect. ESP_ERR_NOT_SUPPORTED without LDAC.
 */
esp_err_t bt_source_set_ldac_rates(uint8_t ldac_sf, uint32_t start_rate_hz);

/*
 * Ask the live link for another rate of the same codec (LDAC: one of its
 * endpoint's rates the speaker has). The stream is suspended, the stack
 * reconfigures the link (or closes and reopens the stream, or, if the
 * speaker refuses, the link reconnects and starts at that rate), and the
 * stream starts again at the new rate. The answer is BT_SOURCE_EVT_RATE,
 * once per request: ok when the link runs at the rate, else the rate it
 * runs at (refused at once when the codec or the speaker cannot run it, or
 * another request is in progress; failed after a few seconds without a
 * configuration). Any task, never blocks.
 */
esp_err_t bt_source_request_rate(uint32_t rate_hz);

/*
 * The application wants audio to flow (start) or not (stop). While wanted,
 * the stream is started whenever the link is up and restarted after it was
 * suspended; an empty pipe is sent as silence so the link cadence never stops.
 */
esp_err_t bt_source_stream_start(void);
esp_err_t bt_source_stream_stop(void);

/*
 * Speaker volume 0..100 through AVRCP absolute volume. ESP_OK: the command was
 * sent (the speaker's answer arrives as BT_SOURCE_EVT_REMOTE_VOLUME);
 * ESP_ERR_NOT_SUPPORTED: the speaker has no absolute volume, use
 * audio_pipe_set_gain() instead; ESP_ERR_INVALID_STATE: AVRCP not connected.
 */
esp_err_t bt_source_set_volume(uint8_t volume);

/*
 * Codec preference. Takes effect on the running link: if the negotiated codec
 * differs, the stream is suspended and the link reconfigured (or, if the
 * speaker refuses, reconnected), and later connections use it too. A codec
 * whose stream endpoint was not offered when the link was opened cannot be
 * reached by reconfiguring it, because the stack never looked at the
 * speaker's matching endpoint; the link is then reconnected.
 */
esp_err_t bt_source_set_codec_pref(bt_source_codec_pref_t pref);

/*
 * LDAC quality, same order as the stored setting. auto: the rate control
 * chooses between its floor and ceiling; the others are fixed levels.
 * Every level is lowered to what the link carries (two frames per packet).
 */
typedef enum {
    BT_SOURCE_LDAC_Q_AUTO = 0,
    BT_SOURCE_LDAC_Q_HQ,
    BT_SOURCE_LDAC_Q_SQ,
    BT_SOURCE_LDAC_Q_MQ,
} bt_source_ldac_quality_t;

/*
 * Applies at once to a running LDAC stream, without a reconnect, and to
 * every later one. May be called before bt_source_init(). ESP_ERR_NOT_SUPPORTED
 * in a build without LDAC (the value has no effect there).
 */
esp_err_t bt_source_set_ldac_quality(bt_source_ldac_quality_t q);

/* Whether this build has LDAC (CODEC_LDAC). */
bool bt_source_has_ldac(void);

/*
 * AAC bit rate wanted (the setting aac_br): 0 for auto (320 kbit/s), else
 * 96000 to 320000; the rule lowers it to what the sink and the link carry
 * (codec_aac_rate.h). Applies to links planned from now on: a
 * running AAC link is replanned at the next stream start. May be called
 * before bt_source_init(). ESP_ERR_NOT_SUPPORTED without AAC,
 * ESP_ERR_INVALID_ARG for a value out of range.
 */
esp_err_t bt_source_set_aac_bitrate(uint32_t bps);

/*
 * SBC link settings (the setting sbc): channel mode 0 joint stereo, 1
 * stereo, 2 dual channel; snr: allocation method SNR instead of loudness;
 * bp_max: upper bitpool limit, 0 for none. All zero leaves the stack's own
 * choice. Otherwise a running SBC link is reconfigured to the nearest
 * configuration the speaker lists (a mode or method it lacks falls back to
 * joint stereo or loudness, logged); new links get it right after they are
 * configured. ESP_ERR_INVALID_ARG for values out of range.
 */
esp_err_t bt_source_set_sbc_tune(uint8_t mode, bool snr, uint8_t bp_max);

/* Whether this build has AAC (CODEC_AAC). */
bool bt_source_has_aac(void);

/*
 * Whether a preference lets a codec that carries 24 bits (aptX HD, LDAC)
 * be negotiated in this build.
 */
bool bt_source_pref_allows_24bit(bt_source_codec_pref_t pref);

/*
 * Whether the stack prints the log lines the congestion counters are taken
 * from (see bt_source_log_tap_start()): a constant of the build. false:
 * cong, txq_overflow and media_drop stay at zero, and the LDAC rate control
 * has only the refused sends (send_fail_full) to go by.
 */
bool bt_source_log_signals(void);

/*
 * What the bridge knows about a speaker's codecs. The stack shows a vendor
 * codec of the speaker only on a link opened while a local endpoint of
 * that codec was registered, and there are two vendor endpoints for up to
 * three vendor codecs; the bridge keeps what each link showed, per speaker
 * and sampling rate, in NVS. Bits: BT_SOURCE_CODEC_BIT() of
 * bt_source_codec_t.
 */
#define BT_SOURCE_CODEC_BIT(c) ((uint8_t)(1u << (c)))

typedef struct {
    bool     valid;            /* a record exists for the speaker below */
    uint8_t  addr[6];
    uint32_t rate_hz;          /* rate the endpoints offered */
    uint8_t  probed;           /* codecs whose endpoint was registered on a link that reported */
    uint8_t  has;              /* of those, the ones the speaker has, usable at rate_hz */
    uint8_t  ldac_value[2];    /* the speaker's LDAC capability octets (valid while has LDAC) */
    uint8_t  ldac_endpoint_sf; /* LDAC rate bits the bridge's LDAC endpoint lists now (0: no LDAC) */
    uint8_t  build;            /* codecs compiled into this build */
    uint8_t  aac_value[6];     /* the speaker's AAC element (valid while has AAC) */
} bt_source_peer_caps_t;

void bt_source_get_peer_caps(bt_source_peer_caps_t *out);

/* Forget the record (it is learned again on the next links). */
esp_err_t bt_source_clear_peer_caps(void);

/*
 * Playback progress, on the esp_timer clock. Derived from the packet
 * schedule, not from when packets actually left: the packet that carries a
 * frame is due at the speaker at its deadline, and frames follow each other
 * at the stream's rate from there. The speaker's own latency is not included;
 * an encoder's look-ahead is (AAC: a frame leaves the encoder 3072 frames
 * after it went in, so it is due that much later).
 *
 * Real frames are PCM frames read from the pipe; silence inserted for an
 * empty pipe is counted separately. A packet the stack refused (queue full)
 * still counts: its time slot has passed and the frames were taken from the
 * pipe, so the timeline moves on as if they had played.
 */
typedef struct {
    uint32_t stream_id;          /* increments at every stream start */
    uint64_t real_frames;        /* real frames handed over since stream start */
    uint64_t silence_frames;     /* silence frames handed over since stream start */
    int64_t  real_end_us;        /* when the last real frame finishes playing; 0 if none yet */
    int64_t  end_us;             /* when the last frame of any kind finishes playing */
} bt_source_progress_t;

/*
 * Called from the stream task after every packet that carried real frames:
 * real_frames of this packet and when the last of them finishes playing.
 * Must be quick and must not block (the stream task is on a deadline).
 */
typedef void (*bt_source_progress_cb_t)(uint32_t real_frames, int64_t real_end_us, void *ctx);

void bt_source_set_progress_cb(bt_source_progress_cb_t cb, void *ctx);
void bt_source_get_progress(bt_source_progress_t *p);

#define BT_SOURCE_LATE_HIST_BINS 8

typedef struct {
    bt_source_state_t state;
    bt_source_codec_t codec;
    bt_source_codec_pref_t codec_pref;
    uint8_t  peer_addr[6];
    bool     peer_valid;
    uint16_t audio_mtu;
    uint16_t payload_max;
    uint16_t frames_per_packet;
    uint32_t packet_us;
    uint8_t  sbc_bitpool;
    uint32_t rate_hz;              /* sampling rate of the link (of the open encoder; the base rate without one) */
    uint32_t base_rate_hz;         /* the base rate: the endpoints offer it */
    uint32_t rate_switches;        /* encoders opened at another rate than the one before, since boot */
    uint8_t  pipe_bits;            /* sample width of the pipe */
    uint8_t  enc_bits;             /* sample width the encoder is fed; 0 without an encoder */
    bool     cfg_valid;
    esp_a2d_mcc_t cfg_mcc;         /* negotiated configuration (when cfg_valid) */
    bool     abs_volume;
    int8_t   rssi_delta;           /* esp_bt_gap_read_rssi_delta(): 0 is inside the golden range */
    bool     rssi_valid;

    /* stream task, since boot */
    uint32_t packets_sent;
    uint32_t send_fail_full;       /* ESP_FAIL: the stack's queue was full; packet dropped */
    uint32_t send_fail_other;      /* any other refusal (stream ended, size) */
    uint32_t alloc_fail;
    uint32_t encode_fail;
    uint32_t late;                 /* woke more than BT_SOURCE_LATE_US after the deadline */
    uint32_t resyncs;              /* deadline base moved after a wake-up later than the resync limit */
    int64_t  slip_us;              /* total time given up by resyncs */
    uint32_t late_hist[BT_SOURCE_LATE_HIST_BINS]; /* see bt_source_late_hist_edges_us */
    uint64_t real_frames;
    uint64_t silence_frames;
    uint32_t stream_starts;

    /* stream task, since the last bt_source_get_stats(.., true) */
    uint32_t win_late_max_us;
    int64_t  win_late_max_at_us;   /* esp_timer time of the deadline that was missed by win_late_max_us */
    uint32_t win_work_max_us;      /* wake-up to next packet ready (send + read + encode) */
    uint32_t win_work_avg_us;
    uint32_t win_packets;
    /* Parts of the work and of the lateness, window maxima (see bt_stream.c):
     * timer: deadline to the timer callback; read: pipe read; enc: encoding;
     * alloc: stack buffer allocation; send: esp_a2d_source_audio_data_send(). */
    uint32_t win_timer_late_max_us;
    uint32_t win_read_max_us;
    uint32_t win_enc_max_us;
    uint32_t win_enc_avg_us;
    uint32_t win_alloc_max_us;
    uint32_t win_send_max_us;
    uint32_t stack_free_min;       /* stream task stack high-water mark, octets */

    /* Working memory of the stream that did not get internal RAM (bt_source_internal_need()) */
    bool     pcm_psram;            /* the PCM buffer fell back to external RAM */
    bool     tables_flash;         /* the encoder reads its tables from flash, its copies found no room */
    bool     enc_split;            /* LDAC: the encoder's memory is not one block (heap parts) */
    uint8_t  ldac_mem;             /* LDAC encoder open: its memory, codec_ldac_mem_t; 0 otherwise */
    uint32_t ldac_reserved;        /* octets held for the LDAC encoder between links (codec_ldac_reserve()) */

    /* Stack log lines counted by the log tap (bt_source_log_tap_start), since boot */
    uint32_t cong;                 /* L2CAP congestion lines (one per packet held back) */
    uint32_t cong_episodes;        /* runs of congestion lines less than 100 ms apart */
    uint32_t cong_episode_max;     /* longest run in lines, since the last get_stats(.., true) */
    uint32_t txq_overflow;         /* stack queue full: one per refused attempt, a held packet's retries included */
    uint32_t media_drop;           /* media packets the stack dropped */
    uint32_t bt_log_errors;        /* other warning/error lines with a BT_ tag */

    /* connection manager, since boot */
    uint32_t connects;
    uint32_t disconnects;
    uint32_t connect_attempts;

    /* Codecs with levels (LDAC); see bt_source_set_ldac_quality() */
    uint8_t  ldac_level;           /* level in force, 0 = HQ .. 4 = MQ; 0xff: the codec has no levels */
    uint8_t  ldac_ceil;            /* link ceiling: best level of which two frames fit a packet; 0xff: none */
    uint16_t ldac_kbps;            /* bit rate of the level in force */
    uint16_t ldac_pkt;             /* frame octets per packet of the level in force (660 or 990); 0: no LDAC encoder */
    uint8_t  ldac_pkt_why;         /* why (codec_ldac_pkt_reason_t, codec_ldac_pkt_reason_name()) */
    uint32_t level_down;           /* level changes to a worse level, since boot */
    uint32_t level_up;             /* level changes to a better level, since boot */
    bool     rate_log_signals;     /* bt_source_log_signals() */

#if CONFIG_BT_SOURCE_LINK_POLICY
    /* Link policy (see bt_source_set_ldac_limit() and the role reconnect) */
    uint8_t  ldac_limit;           /* best LDAC level the radio policy allows; 0: no limit */
    uint8_t  ldac_limit_reason;    /* the caller's reason code with it */
    uint32_t role_reconnects;      /* links dropped and paged again for the master role, since boot */
    uint32_t pages;                /* pages of the target, since boot */
    uint32_t pages_deferred;       /* pages deferred for a time-sync burst, since boot */
#endif

    /* AAC: the bit rate rule's result for the open encoder (codec_aac_rate.h) */
    uint16_t aac_avg_kbps;         /* average; 0: no AAC encoder planned */
    uint16_t aac_peak_kbps;        /* per-frame ceiling */
    uint16_t aac_au_max;           /* largest access unit, octets */
    uint8_t  aac_carrier;          /* codec_aac_carrier_t */
    uint8_t  aac_why;              /* codec_aac_rate_reason_t, codec_aac_rate_reason_name() */
    bool     aac_cbr;              /* constant-rate mode (the configuration has no VBR bit) */
    bool     aac_w_area;           /* its working state lies in the codec work area */
    bool     aac_w_short;          /* ... in external RAM instead: internal RAM was short (floor rule) */
    bool     aac_t_internal;       /* its tables lie in internal RAM */
} bt_source_stats_t;

#define BT_SOURCE_LATE_US 2000u

/* Upper edges of the lateness histogram bins in microseconds; the last bin is open. */
extern const uint32_t bt_source_late_hist_edges_us[BT_SOURCE_LATE_HIST_BINS - 1];

void bt_source_get_stats(bt_source_stats_t *st, bool reset_window);

/*
 * Internal heap the A2DP stream will still take when its link runs at
 * rate_hz: the PCM buffer and the encoder's table copies of that rate,
 * less what they hold now (bt_enc_mem.h). *block (may be NULL) gets the
 * largest piece that must be one block. 0 when no encoder is open. For a
 * caller that allocates internal RAM at a stream's start, before the link
 * has switched to the stream's rate. Any task.
 */
size_t bt_source_internal_need(uint32_t rate_hz, size_t *block);

/*
 * Count the stack's log-only reports (congestion, transmit queue overflow,
 * dropped media packets) by wrapping the log output function; the counts
 * appear in bt_source_stats_t. bt_source_init() keeps the log level of the
 * three stack tags these lines carry at warning or above, so a lower
 * global level set later does not silence them. Quiet suppresses the two lines that repeat
 * once per packet while the link is at its limit (congestion, queue
 * overflow): printing them delays the stack's task and the stream task.
 * Call once, after any other esp_log_set_vprintf() hook was installed.
 */
void bt_source_log_tap_start(bool quiet);
void bt_source_log_set_quiet(bool quiet);
bool bt_source_log_quiet(void);

/*
 * Radio settings of the audio link (see bt_link.c).
 *   tx_power_min/max  BR/EDR transmit power levels (esp_power_level_t,
 *                     0 = -12 dBm .. 7 = +9 dBm); -1 leaves the controller
 *                     default. Applied at once; a running link follows
 *                     through the controller's power control.
 *   acl_pkt_types     HCI packet type mask for the link (ESP_BT_ACL_*);
 *                     0 = everything both controllers support (stack
 *                     default). Applied to the running link and every new one.
 *   afh_bad_first/last  Bluetooth channels (0..78, 2402 + n MHz) marked bad
 *                     in the AFH host classification; first > last = none.
 *   master            ask for the master role on the link (role switch) when
 *                     it comes up, and again a few times while it stays
 *                     slave. On by default: as slave, the speaker schedules
 *                     the link without knowing when coexistence gives this
 *                     device's radio to Wi-Fi, and the audio link loses
 *                     air time to retransmissions.
 */
typedef struct {
    int8_t   tx_power_min;
    int8_t   tx_power_max;
    uint16_t acl_pkt_types;
    uint8_t  afh_bad_first;
    uint8_t  afh_bad_last;
    bool     master;
} bt_source_link_cfg_t;

#define BT_SOURCE_LINK_CFG_DEFAULT() { -1, -1, 0, 1, 0, true }

esp_err_t bt_source_set_link_cfg(const bt_source_link_cfg_t *cfg);
void bt_source_get_link_cfg(bt_source_link_cfg_t *cfg);

typedef struct {
    uint8_t  role;                 /* 0 master, 1 slave, 0xff unknown */
    uint16_t pkt_types;            /* last mask the stack set on request; 0 unknown */
    int8_t   tx_power_min;
    int8_t   tx_power_max;
} bt_source_link_info_t;

void bt_source_get_link_info(bt_source_link_info_t *info);

/* Log role, packet types, features and power of the current link. */
esp_err_t bt_source_log_link(void);

#if CONFIG_BT_SOURCE_LINK_POLICY
/*
 * Link policy for the coexistence policy (decisions in bt_conn_policy.h).
 * Only in a build with CONFIG_BT_SOURCE_LINK_POLICY.
 */

/*
 * Best LDAC level the radio policy allows now (0 = HQ: no limit), with the
 * caller's reason code, which bt_source only stores and reports. The level
 * an LDAC stream plays at is the worse of the user's quality (or the
 * diagnostic hold) and this limit, lowered further to the link ceiling; a
 * running stream follows at the next packet boundary, without a
 * reconnect. ESP_ERR_NOT_SUPPORTED in a build without LDAC.
 */
esp_err_t bt_source_set_ldac_limit(uint8_t level, uint8_t reason);

#define BT_SOURCE_RADIO_LEVELS 5

/*
 * Radio facts of the audio link, refreshed by the bt_source task once per
 * second and at every encoder change. Per level (index 0 only for a codec
 * without levels): nominal packet interval, media packet octets with the
 * RTP and L2CAP headers, and the slots one such packet occupies on the air
 * with its return slot (several baseband packets add up). Entries of
 * levels the link cannot carry are 0.
 */
typedef struct {
    bool     valid;                /* a link with an open encoder */
    uint8_t  sink[6];
    uint8_t  role;                 /* 0 master, 1 slave, 0xff unknown */
    bool     incoming;             /* the speaker opened the link */
    bt_source_codec_t codec;
    uint8_t  levels;               /* 0: the codec has no levels */
    uint8_t  level;                /* in force; 0xff: none */
    uint8_t  level_best;           /* worse of the user's quality (or hold) and the link ceiling */
    uint8_t  level_worst;
    uint32_t rate_hz;
    uint16_t max_bb;               /* largest baseband payload the link's packet types allow; 0 unknown */
    uint8_t  acl_links;            /* ACL links up, the audio link included */
    uint32_t packet_us[BT_SOURCE_RADIO_LEVELS];
    uint16_t packet_octets[BT_SOURCE_RADIO_LEVELS];
    uint8_t  slots[BT_SOURCE_RADIO_LEVELS];
} bt_source_radio_link_t;

void bt_source_get_radio_link(bt_source_radio_link_t *out);

/*
 * Asked before every page of the target (not before the page of a role
 * reconnect, which follows the speaker's own link at once): page_ms is
 * the page's length plus a margin. Returns 0 to page now, else how many
 * milliseconds a time-sync burst of the Wi-Fi stream needs the air for;
 * the page is deferred by that, never longer than 15 s in a row. Runs in
 * the bt_source task; must not block. NULL: no gate.
 */
typedef uint32_t (*bt_source_page_gate_t)(uint32_t page_ms, void *ctx);

void bt_source_set_page_gate(bt_source_page_gate_t fn, void *ctx);

/*
 * Reconnect for the master role (setting bt_role master; off for "ask").
 * On, and with the link setting's master on: a link the speaker opened
 * that is still slave 1.5 s after it came up is dropped and paged again,
 * with its stream start held meanwhile; a link kept as slave is
 * reconnected once no stream runs, or when its stream has been short of
 * air for 10 s. At most twice per speaker within ten minutes. After two
 * pages that gave a slave link the record says "no" and no role reconnect
 * is made; that is lifted by any later link where the bridge is master,
 * after eight further links of the speaker (one try again), or by
 * bt_source_role_forget(). Page scan is switched off while the target is
 * paged. Default on.
 */
void bt_source_set_role_reconnect(bool on);
bool bt_source_role_reconnect(void);

#define BT_SOURCE_ROLE_OUTCOME_UNTRIED 0
#define BT_SOURCE_ROLE_OUTCOME_MASTER  1   /* the page gave master */
#define BT_SOURCE_ROLE_OUTCOME_NO      2   /* the page gave a slave link again */

/*
 * Record of the speaker, kept in NVS next to its codec record: what the
 * coexistence policy learned and what paging gave. One record, for the
 * speaker of the current link (valid is false for another one).
 * bt_source_clear_peer_caps() and a new search remove it too.
 */
typedef struct {
    bool     valid;
    uint8_t  addr[6];
    uint16_t cap_c10;              /* link capacity, tenths of exchanges per second; 0: none */
    bool     cap_exact;            /* exact, else a lower bound */
    uint8_t  level;                /* best level that held for a whole stream; 0xff: none */
    uint8_t  mode;                 /* the policy's table mode it ran at */
    uint8_t  period;               /* period of its own table; 0 with the library's */
    uint32_t rate_hz;
    uint32_t gap_max_us;           /* longest Bluetooth pause that held; 0: the default */
    uint8_t  top_fails;            /* recent streams in which the top level failed */
    uint8_t  role_outcome;         /* BT_SOURCE_ROLE_OUTCOME_*; kept by bt_source */
} bt_source_sink_record_t;

void bt_source_get_sink_record(bt_source_sink_record_t *out);

/*
 * Store the policy's part of the record for the speaker of the current
 * link (addr, valid and role_outcome are ignored). Written to NVS only when
 * a value changed; call it at most once per stream.
 */
esp_err_t bt_source_set_sink_record(const bt_source_sink_record_t *rec);

/* Forget the role outcome of the current speaker (console `bt role
 * forget`): role reconnects are allowed again at once. The rest of the
 * record and the pairing are kept. */
esp_err_t bt_source_role_forget(void);
#endif /* CONFIG_BT_SOURCE_LINK_POLICY */

const char *bt_source_state_name(bt_source_state_t s);
const char *bt_source_codec_name(bt_source_codec_t c);
const char *bt_source_codec_pref_name(bt_source_codec_pref_t p);

#ifdef __cplusplus
}
#endif

#endif /* BT_SOURCE_H */
