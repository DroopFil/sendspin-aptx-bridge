/*
 * codec: A2DP source encoders behind one small interface.
 *
 * The A2DP stream task stays codec-agnostic: it picks the back end from the
 * negotiated configuration (ESP_A2D_AUDIO_CFG_EVT), asks it for a packet
 * plan, and then, for every packet, takes the next frame count and deadline
 * increment from the plan, pulls that many PCM frames, encodes them and
 * hands the result to esp_a2d_source_audio_data_send().
 *
 * PCM: interleaved stereo (L R L R ...) at 44100 or 48000 Hz, with LDAC
 * also 88200 or 96000 Hz. A "frame" is
 * one stereo sample pair. Samples are either signed 16-bit (encode()) or
 * 24-bit values in 32-bit integers, sign-extended, range -2^23 .. 2^23 - 1
 * (encode_s24(), only back ends whose codec carries more than 16 bits: aptX
 * HD). The pipeline runs at one rate at a time, chosen by the application;
 * each back end has one endpoint capability per rate (codec_local_caps()),
 * the application registers the one of its rate, and configurations at any
 * other rate or in mono are refused. LDAC's capability may list further
 * rates (codec_ldac_set_local_rates()); a link then runs at one of them.
 *
 * Back ends:
 *
 *   codec_aptx_ops  classic aptX (vendor codec, libfreeaptx). Endpoint
 *                   capability: one rate, stereo (value octet 0x22 at
 *                   44.1 kHz, 0x12 at 48 kHz). 16-bit input.
 *   codec_aptx_hd_ops
 *                   aptX HD (vendor codec, libfreeaptx), only with
 *                   CODEC_APTX_HD_ENABLED. Endpoint capability: one rate,
 *                   stereo (value octets 22 00 00 00 00 or 12 00 00 00 00).
 *                   16- or 24-bit input; 24-bit samples reach the encoder
 *                   unchanged.
 *   codec_sbc_ops   SBC (espressif/esp_audio_codec). Endpoint capability:
 *                   one rate, joint stereo or stereo, 16 blocks, 8 subbands,
 *                   loudness allocation, bitpool 2..53. 16-bit input.
 *   codec_ldac_ops  LDAC (vendor codec, Sony's libldac through
 *                   components/ldac), only with CODEC_LDAC_ENABLED.
 *                   Endpoint capability: one rate, stereo and dual channel
 *                   (value octets 20 03 or 10 03), or several of 44.1, 48,
 *                   88.2 and 96 kHz; it is not single-valued.
 *                   16- or 24-bit input. Five quality levels (frame
 *                   lengths) that change while streaming; see "Codecs with
 *                   levels" below.
 *
 * Register the preferred codec on the lowest SEID (the stack takes the lowest
 * matching SEID when the ESP32 initiates): aptX HD, then aptX, then SBC.
 * Register codec_vendor_ops with esp_a2d_source_register_vendor_codec_ops();
 * the one set of operations serves every vendor endpoint.
 *
 * ---------------------------------------------------------------------------
 * Contract with Bluedroid (ESP-IDF master, external codec mode), per packet:
 *
 *   buf = esp_a2d_audio_buff_alloc(max_payload);
 *       The stack reserves its own headroom in front of buf->data: for SBC
 *       one extra octet for the SBC media payload header, for a vendor codec
 *       none (btc_av.c, btc_av_audio_buff_alloc()). The layout follows the
 *       codec of the configured stream, so allocate only after
 *       ESP_A2D_AUDIO_CFG_EVT; before it the call returns NULL.
 *   n = ops->encode(enc, pcm, frames, buf->data, buf->buff_size,
 *                   &consumed, &number_frame);
 *   buf->data_len     = n;            encoded payload only
 *   buf->number_frame = number_frame;
 *       SBC: number of SBC frames in data (1..15). The stack copies it into
 *       BT_HDR.layer_specific (btc_av.c, btc_a2d_src_audio_data_send()) and
 *       bta_av_co_audio_src_data_path() (bta_av_co.c) writes the 1-octet
 *       SBC payload header from it through bta_av_sbc_bld_hdr()
 *       (bta_av_sbc.c), which keeps 4 bits: hence at most 15 frames.
 *       aptX, aptX HD: ignored by the stack (vendor payloads go out as they
 *       are); the back end reports the codeword count.
 *   buf->timestamp    = rtp_ts;  rtp_ts += consumed;
 *       Goes into the RTP header (bta_av_data_path() -> AVDT_WriteReqOpt()).
 *       Counted in PCM frames, like the stack's own SBC encoder did
 *       (btc_a2dp_source.c: += frames * blocks * subbands). The same holds
 *       for aptX HD: the timestamp counts PCM frames at the stream's rate, as other
 *       aptX HD sources send it. The stack fills the rest of the RTP header
 *       itself (payload type 96 for a vendor codec, sequence number counted
 *       per packet from the stream's open, SSRC). Without an RTP header
 *       (classic aptX, uses_rtp_header == false) the timestamp is not sent.
 *       Keep one rtp_ts per stream (start it anywhere, e.g. 0, when the
 *       stream starts) and let it wrap modulo 2^32.
 *   esp_a2d_source_audio_data_send(conn, buf);
 *       ESP_OK: the stack owns and frees buf. Anything else: buf is still
 *       the caller's. ESP_FAIL means the 27-entry queue was full
 *       (btc_a2dp_source_ext_codec.c); count it, drop the packet, never
 *       stretch the schedule.
 *
 * Payload size limit (esp_a2d_source_audio_data_send() rejects larger ones
 * with ESP_ERR_INVALID_SIZE): with audio_mtu from ESP_A2D_CONNECTION_STATE_EVT
 * (the L2CAP MTU minus the 12-octet RTP header minus 1, btc_av.c BTA_AV_OPEN_EVT)
 *   SBC:     data_len <= audio_mtu       (the stack adds the 1-octet header)
 *   aptX:    data_len <= audio_mtu + 13  (no RTP header, no SBC header octet)
 *   aptX HD: data_len <= audio_mtu + 1   (RTP header, no SBC header octet)
 *   LDAC:    data_len <= audio_mtu + 1   (RTP header; the back end writes
 *                                         the 1-octet LDAC payload header)
 * codec_payload_max() does this sum (btc_av.c, btc_av_vendor_payload_max()).
 * SCMS-T is not enabled in this project; with it the vendor limit would
 * shrink by one, and classic aptX would also carry the RTP header.
 * ---------------------------------------------------------------------------
 *
 * Pacing: external codec mode sends every packet at once, so the stream
 * task alone keeps time. A schedule whose long-run rate is off by any amount
 * makes the speaker's jitter buffer drain or overflow, heard as periodic
 * dropouts. codec_plan_next() returns the PCM frame count of the next packet
 * and the deadline increment in microseconds; the increments carry their
 * rounding remainder forward, so after any number of packets the sum of the
 * increments equals floor(frames_sent * 1e6 / rate) exactly. Keep absolute
 * deadlines (deadline += increment), never "now + increment".
 *
 * Codecs with levels (LDAC): the bit rate, and with it the PCM frames per
 * packet, changes at packet boundaries while a stream runs. The back end
 * has the optional operations renew, levels, set_level and plan_refresh
 * (NULL for the fixed-rate codecs). The plan from packet_plan() covers
 * every level the link can carry in max_frames / max_payload, so the
 * buffers sized from it at the start of a stream fit any later level. Per
 * stream:
 *   bt_source task: set_level(start level), renew() (may fail; on an
 *   error close the encoder), then start the stream task;
 *   stream task: copy the plan, reset(), codec_plan_restart(), and before
 *   every codec_plan_next() (the first one included) plan_refresh(), which
 *   moves encoder and plan to the level wanted, lowered to what the link
 *   carries.
 * set_level() may be called from any task at any time; the change is
 * applied by the next plan_refresh().
 */

#ifndef CODEC_H
#define CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_a2dp_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * aptX HD support (Kconfig CODEC_APTX_HD). 0: codec_aptx_hd_ops does not
 * exist and the vendor operations refuse aptX HD like any other unknown
 * vendor codec.
 */
#ifdef CONFIG_CODEC_APTX_HD
#define CODEC_APTX_HD_ENABLED  1
#else
#define CODEC_APTX_HD_ENABLED  0
#endif

/*
 * LDAC support (Kconfig CODEC_LDAC). 0: codec_ldac_ops and the LDAC API
 * below do not exist and the vendor operations refuse LDAC like any other
 * unknown vendor codec.
 */
#ifdef CONFIG_CODEC_LDAC
#define CODEC_LDAC_ENABLED     1
#else
#define CODEC_LDAC_ENABLED     0
#endif

/* AAC back end (Kconfig CODEC_AAC, default off). */
#ifdef CONFIG_CODEC_AAC
#define CODEC_AAC_ENABLED      1
#else
#define CODEC_AAC_ENABLED      0
#endif

/* Sampling rates the pipeline runs at; 88.2 and 96 kHz with LDAC only. */
#define CODEC_RATE_44K         44100u
#define CODEC_RATE_48K         48000u
#define CODEC_RATE_88K         88200u
#define CODEC_RATE_96K         96000u
#define CODEC_CHANNELS         2u
#define CODEC_PLAN_PATTERN_MAX 8u

/* Encoder instance; owned by the back end that opened it. */
typedef struct codec_enc codec_enc_t;

/*
 * Packet plan: a cyclic pattern of PCM frame counts per packet plus the
 * pacing state. Filled by ops->packet_plan(), consumed by codec_plan_next().
 */
typedef struct {
    uint16_t pattern[CODEC_PLAN_PATTERN_MAX]; /* PCM frames per packet, cyclic */
    uint8_t  len;                             /* entries used in pattern */
    uint8_t  pos;                             /* next entry */
    uint16_t max_frames;                      /* largest pattern entry: size the PCM buffer */
    uint16_t max_payload;                     /* largest encoded payload in octets: size the send buffer */
    uint32_t rate_hz;                         /* PCM frames per second */
    uint32_t us_rem;                          /* carried remainder, in units of 1/rate_hz us */
} codec_plan_t;

/* Fills n PCM frames at pcm; returns how many of them were real audio (see encode_pull_s24). */
typedef uint32_t (*codec_pull_fn)(void *arg, int32_t *pcm, uint32_t n);

typedef struct codec_ops {
    const char *name;

    /*
     * Capability to register with esp_a2d_source_register_stream_endpoint(),
     * at 44.1 kHz and at 48 kHz (codec_local_caps() picks by rate). LDAC's
     * two may list further rates (codec_ldac_set_local_rates()).
     */
    const esp_a2d_mcc_t *local_caps;
    const esp_a2d_mcc_t *local_caps_48k;

    /*
     * Whether packets carry the 12-octet RTP header, and with it the
     * timestamp from buf->timestamp (SBC, aptX HD; see the file comment).
     */
    bool uses_rtp_header;

    /* Octets a payload may exceed audio_mtu by; use codec_payload_max(). */
    uint16_t audio_mtu_extra;

    /*
     * Open an encoder for the negotiated configuration (the mcc of
     * ESP_A2D_AUDIO_CFG_EVT). Allocates (aptX: about 6 KB of internal RAM,
     * aptX HD about 9 KB, context and table copies).
     * ESP_ERR_NOT_SUPPORTED: a configuration this pipeline cannot produce;
     * ESP_ERR_NO_MEM; ESP_ERR_INVALID_ARG: not this back end's codec.
     */
    esp_err_t (*open)(const esp_a2d_mcc_t *cfg, codec_enc_t **enc);

    /*
     * Fill *plan for packets of at most payload_max octets
     * (codec_payload_max()). ESP_ERR_INVALID_SIZE if not even one codec unit
     * fits. A codec with levels also records in the encoder which levels
     * the link can carry (the link ceiling).
     */
    esp_err_t (*packet_plan)(codec_enc_t *enc, uint16_t payload_max, codec_plan_t *plan);

    /*
     * Encode up to `frames` PCM frames into out. Only whole codec units are
     * encoded (aptX, aptX HD: 4 frames; SBC: blocks * subbands frames, at most 15 SBC
     * frames per call), limited by out_cap. Feed exactly the plan's frame
     * count and a buffer of at least plan.max_payload octets and everything
     * is consumed. *frames_consumed: PCM frames used; *number_frame: value
     * for esp_a2d_audio_buff_t.number_frame. Returns octets written, or -1 on
     * an encoder error. No allocation, no logging.
     */
    int (*encode)(codec_enc_t *enc, const int16_t *pcm, uint32_t frames,
                  uint8_t *out, size_t out_cap,
                  uint32_t *frames_consumed, uint16_t *number_frame);

    /*
     * As encode(), for 24-bit samples in 32-bit integers (see the file
     * comment). NULL for a codec that carries 16 bits only: reduce the
     * samples with codec_pcm_s24_to_s16() and use encode().
     */
    int (*encode_s24)(codec_enc_t *enc, const int32_t *pcm, uint32_t frames,
                      uint8_t *out, size_t out_cap,
                      uint32_t *frames_consumed, uint16_t *number_frame);

    /*
     * As encode_s24(), with the samples fetched frame by frame through
     * pull() into the encoder's own internal input area instead of read
     * from a packet-sized buffer the caller holds. pull(arg, pcm, n) fills
     * n frames of 24-bit samples (silence for what is missing) and returns
     * the frames that were real audio; the sum over the packet is returned
     * in *frames_real. NULL for a back end without that area;
     * pull_ready() tells whether this encoder has it (false: the caller
     * keeps its own buffer). No allocation, no logging.
     */
    int (*encode_pull_s24)(codec_enc_t *enc, codec_pull_fn pull, void *arg, uint32_t frames,
                           uint8_t *out, size_t out_cap,
                           uint32_t *frames_consumed, uint16_t *number_frame, uint32_t *frames_real);
    bool (*pull_ready)(codec_enc_t *enc);

    /* Start of a new stream: clear the encoder state without reallocating. */
    void (*reset)(codec_enc_t *enc);

    void (*close)(codec_enc_t *enc);

    /* --- Codecs with levels; NULL for the codecs with one fixed rate. --- */

    /*
     * bt_source task, before every bt_stream_start(): fresh encoder state for a
     * new stream. May allocate. On an error the encoder is unusable and the
     * caller closes it. NULL: reset() does all that is needed.
     */
    esp_err_t (*renew)(codec_enc_t *enc);

    /* Number of quality levels, 0 = best. NULL: the codec has one fixed rate. */
    unsigned (*levels)(const codec_enc_t *enc);

    /*
     * Level wanted from now on. Any task. Stored in the encoder; the stream
     * task applies it at the next packet boundary through plan_refresh().
     */
    void (*set_level)(codec_enc_t *enc, unsigned level);

    /*
     * Stream task, before every codec_plan_next(), the first one of a stream
     * included. Brings encoder and plan in line with the level wanted:
     *   target = wanted level, lowered to the link ceiling;
     *   if the level in force differs from target, change the encoder;
     *   if plan->pattern[0] differs from the frames per packet of the level in
     *   force, rewrite plan->pattern / plan->len and set plan->pos to 0.
     * It compares the actual state on every call and keeps no "pending" flag,
     * so a plan copied from another level is corrected before it is used.
     * plan->rate_hz and plan->us_rem are kept (the pacing remainder carries
     * over, so the long-run rate stays exact); max_frames / max_payload do not
     * change. Returns true when the level or the plan changed and on the first
     * call after renew(). Reports the level in force and its bit rate (bit/s).
     */
    bool (*plan_refresh)(codec_enc_t *enc, codec_plan_t *plan, unsigned *level, uint32_t *bitrate_bps);

    /* --- Optional; zero / NULL for the codecs that do not need them. --- */

    /*
     * The send buffer is allocated for the exact payload, after encoding
     * (AAC: the stack writes a header in front of the payload whose length
     * depends on the payload's, sized at allocation; a buffer allocated for
     * a larger payload than the one sent leaves octets of garbage between
     * the header and the payload). The stream task then calls encode() or
     * encode_s24() with out NULL and out_cap 0: the back end keeps the
     * payload and returns its length; take() copies it into the buffer
     * allocated for that length and returns the octets copied, or -1.
     */
    bool alloc_after_encode;
    int (*take)(codec_enc_t *enc, uint8_t *out, size_t out_cap);

    /*
     * PCM frames between a sample entering the encoder and the same sample
     * leaving the decoder (the encoder's look-ahead), for the position
     * reported to the player. NULL: 0.
     */
    uint32_t (*delay_frames)(const codec_enc_t *enc);
} codec_ops_t;

extern const codec_ops_t codec_aptx_ops;
extern const codec_ops_t codec_sbc_ops;
#if CODEC_APTX_HD_ENABLED
extern const codec_ops_t codec_aptx_hd_ops;

/*
 * aptX HD packet size in octets for encoders opened from now on (rounded
 * down to whole codewords, capped by the link's payload limit). 0 restores
 * the default, CODEC_APTX_HD_PKT. Returns the value in force.
 */
uint16_t codec_aptx_hd_set_packet_octets(uint16_t octets);
uint16_t codec_aptx_hd_packet_octets(void);
#endif

#if CODEC_LDAC_ENABLED
extern const codec_ops_t codec_ldac_ops;

typedef enum {                      /* stored setting values: append only */
    CODEC_LDAC_Q_AUTO = 0,          /* rate controller between the floor and the ceiling */
    CODEC_LDAC_Q_HQ,                /* fixed 990 / 909 kbit/s */
    CODEC_LDAC_Q_SQ,                /* fixed 660 / 606 */
    CODEC_LDAC_Q_MQ,                /* fixed 330 / 303 */
} codec_ldac_quality_t;

/* LDAC levels, the values of set_level() / plan_refresh(): best first. */
#define CODEC_LDAC_LEVEL_HQ  0u     /* 990 kbit/s at 48 kHz, 909 at 44.1 kHz */
#define CODEC_LDAC_LEVEL_SQ  1u     /* 660 / 606 */
#define CODEC_LDAC_LEVEL_Q0  2u     /* 492 / 452 */
#define CODEC_LDAC_LEVEL_Q1  3u     /* 396 / 363 */
#define CODEC_LDAC_LEVEL_MQ  4u     /* 330 / 303 */
#define CODEC_LDAC_LEVELS    5u

/*
 * Quality for encoders opened from now on: their first level (auto: SQ).
 * The running encoder follows through set_level(), which the caller issues.
 */
void codec_ldac_set_quality(codec_ldac_quality_t q);
codec_ldac_quality_t codec_ldac_quality(void);

/* Level a quality starts at (auto: SQ). */
unsigned codec_ldac_quality_level(codec_ldac_quality_t q);

/* The speaker's LDAC capability element from its two value octets (stored record). */
void codec_ldac_peer_mcc(const uint8_t value[2], esp_a2d_mcc_t *out);

/*
 * Link ceiling the last packet_plan() of this LDAC encoder found: the best
 * level of which two frames fit one packet. CODEC_LDAC_LEVELS if none.
 */
unsigned codec_ldac_link_ceiling(const codec_enc_t *enc);

/*
 * Where the last LDAC encoder opened keeps its memory: one internal block
 * of *block_bytes (the size it needs at that rate), parts from the heap
 * because no block of that size was free (the table copies may then stay
 * in flash), or nothing (the open failed).
 */
typedef enum {
    CODEC_LDAC_MEM_NONE = 0,
    CODEC_LDAC_MEM_BLOCK,
    CODEC_LDAC_MEM_PARTS,
    CODEC_LDAC_MEM_RESERVED,   /* one internal block, the one held between links (codec_ldac_reserve()) */
} codec_ldac_mem_t;
codec_ldac_mem_t codec_ldac_last_mem(uint32_t *block_bytes);
/* The same for an open encoder. */
codec_ldac_mem_t codec_ldac_mem(const codec_enc_t *enc);

/*
 * The encoder's block held between links. The internal heap's largest free
 * block shrinks once a link is up (the stack's connection buffers come out
 * of it), often below what the encoder needs, so a block taken only at the
 * open after the configuration often does not fit and the encoder then
 * runs from parts. codec_ldac_reserve() takes the block beforehand, at the
 * size the highest rate of the local LDAC endpoints needs in either channel
 * mode; the next open uses it and its close keeps it for the next link.
 * codec_ldac_reserve_release() gives it back (another codec is in use, or
 * no link is wanted); the block of an open encoder is freed at its close.
 * Both from the one task that opens and closes encoders.
 * codec_ldac_reserve() returns whether a block is held or in use now.
 */
bool codec_ldac_reserve(void);
void codec_ldac_reserve_release(void);
/* Octets held for the encoder between links (0: none). */
uint32_t codec_ldac_reserved_bytes(void);

/*
 * Working memory of the LDAC encoder in internal RAM: whether this
 * encoder reads its per-frame tables from internal copies, what the copies
 * take for an encoder at rate_hz, and what all open encoders' copies take
 * now (ldac_enc.h).
 */
bool codec_ldac_tables_internal(const codec_enc_t *enc);
size_t codec_ldac_tables_bytes(uint32_t rate_hz);
size_t codec_ldac_tables_held(void);

/*
 * Packet of `level` on the link the last packet_plan() of this LDAC encoder
 * was made for: PCM frames per packet and payload octets (the LDAC header
 * octet included, the RTP header not). false: no plan yet, or the level is
 * not usable on the link (fewer than two frames fit).
 */
bool codec_ldac_level_packet(const codec_enc_t *enc, unsigned level, uint16_t *frames, uint16_t *payload);

/*
 * Rates of the LDAC endpoint capability, as LDAC rate bits (CODEC_LDAC_SF_*
 * values of value octet 0, codec_rate_mask_to_ldac()), and the rate a new
 * link starts at. The capability at each base rate (codec_local_caps() at
 * 44.1 and 48 kHz) lists its own rate plus `sf_mask` when the mask holds
 * that rate, else its own rate alone; a mask of 0 or of one rate restores
 * the single-rate capabilities. Call only while no link exists and before
 * the endpoints are registered: the stack reads the capability during a
 * link. `want_rate_hz` (0: 48 kHz) is the rate select_cfg picks for a new
 * link when both sides have it (else the highest common rate below it,
 * else the lowest common rate).
 */
void codec_ldac_set_local_rates(uint8_t sf_mask, uint32_t want_rate_hz);

/*
 * Only the rate select_cfg picks for a new LDAC configuration (the
 * `want_rate_hz` of codec_ldac_set_local_rates()), leaving the capability
 * alone: allowed on a live link. A reconnect after a rate request then
 * lands on the requested rate when both sides have it. 0: 48 kHz.
 */
void codec_ldac_set_want_rate(uint32_t want_rate_hz);

/* LDAC rate bits the endpoint at base_rate_hz (44.1 or 48 kHz) would list
 * after codec_ldac_set_local_rates(sf_mask, ...); 0 for other base rates.
 * Changes nothing. */
uint8_t codec_ldac_endpoint_rates(uint8_t sf_mask, uint32_t base_rate_hz);

/* LDAC rate bits of the endpoint capability at base_rate_hz (44.1 or 48 kHz); 0 for other rates. */
uint8_t codec_ldac_local_rates(uint32_t base_rate_hz);

/*
 * The LDAC endpoint capability that lists rate_hz, any of the four rates:
 * the one of that base rate at 44.1 and 48 kHz, else the 48 kHz one if it
 * lists the rate, else the 44.1 kHz one if it does; NULL if none does.
 */
const esp_a2d_mcc_t *codec_ldac_local_caps_at(uint32_t rate_hz);

/*
 * Packet size of LDAC. A packet's frames fit either one 2-DH5 baseband
 * packet (CODEC_LDAC_PKT_SMALL frame octets) or one 3-DH5 packet
 * (CODEC_LDAC_PKT_LARGE). The large packet is chosen for HQ only, and only
 * on a link that can carry it: three HQ frames per packet instead of two
 * make HQ a third fewer packets, the same packet rate as SQ. The other
 * levels already fit the stock coexistence table with small packets,
 * which go at 2 Mbit/s, the more robust modulation, and lose less audio
 * per lost packet; they stay small.
 */
#define CODEC_LDAC_PKT_AUTO   0u
#define CODEC_LDAC_PKT_SMALL  660u
#define CODEC_LDAC_PKT_LARGE  990u

/* What the packet size choice knows of the link (codec_ldac_set_link()). */
typedef struct {
    bool     known;            /* the peer's LMP features have been read */
    bool     peer_edr3;        /* 3 Mbit/s EDR ACL (features page 0, octet 3 bit 2) */
    bool     peer_edr_5slot;   /* 5-slot EDR ACL packets (octet 5 bit 0) */
    uint16_t max_bb;           /* largest baseband payload the link's packet types allow; 0 unknown */
} codec_ldac_link_t;

typedef enum {
    CODEC_LDAC_PKT_R_OK = 0,      /* large: the level, the MTU and the link allow it */
    CODEC_LDAC_PKT_R_SET,         /* fixed by codec_ldac_set_packet_octets() */
    CODEC_LDAC_PKT_R_LEVEL,       /* small: not HQ */
    CODEC_LDAC_PKT_R_MTU,         /* small: three HQ frames exceed the payload limit (the sink's MTU) */
    CODEC_LDAC_PKT_R_FEAT,        /* small: the peer's features are not known */
    CODEC_LDAC_PKT_R_NO_EDR3,     /* small: the peer has no 3 Mbit/s EDR ACL */
    CODEC_LDAC_PKT_R_NO_5SLOT,    /* small: the peer has no 5-slot EDR packets */
    CODEC_LDAC_PKT_R_TYPES,       /* small: the link's packet types exclude a packet that size */
} codec_ldac_pkt_reason_t;

const char *codec_ldac_pkt_reason_name(codec_ldac_pkt_reason_t r);

/*
 * Frame octets per packet for `level` (pure). `setting` is
 * CODEC_LDAC_PKT_AUTO, or SMALL / LARGE to fix the size for every level.
 * Auto: LARGE for HQ when three HQ frames fit `payload_max` (with the
 * header octet), the peer has 3 Mbit/s EDR ACL and 5-slot EDR packets, and
 * the link's packet types allow the packet; else SMALL. *why (may be NULL)
 * gets the reason, the first check that failed.
 */
uint16_t codec_ldac_pkt_choose(unsigned level, uint16_t payload_max, const codec_ldac_link_t *link, uint16_t setting,
                               codec_ldac_pkt_reason_t *why);

/* Link facts for encoders opened from now on (bt_source, before opening). NULL: unknown. */
void codec_ldac_set_link(const codec_ldac_link_t *link);

/*
 * Frame octets per packet of the level in force of this encoder, after its
 * packet_plan(), and why; 0 before a plan.
 */
uint16_t codec_ldac_pkt_in_force(const codec_enc_t *enc, codec_ldac_pkt_reason_t *why);

/*
 * Diagnostics: fixes the frame octets per packet of encoders opened from
 * now on: CODEC_LDAC_PKT_SMALL or _LARGE for every level; 0
 * (CODEC_LDAC_PKT_AUTO, the default) returns to the automatic choice;
 * other values are ignored. Returns the value in force.
 */
uint16_t codec_ldac_set_packet_octets(uint16_t octets);
#endif

#if CODEC_AAC_ENABLED
/*
 * AAC LC (codec_aac.c). Endpoint
 * capability per base rate: MPEG-2 and MPEG-4 AAC LC, 44.1 and 48 kHz,
 * two channels, VBR, the wanted bit rate (codec_aac_set_bitrate()). One
 * access unit of 1024 PCM frames per packet behind the stack's LATM
 * header; the average and the per-frame ceiling come from
 * codec_aac_rate_choose() (codec_aac_rate.h) at packet_plan().
 */
extern const codec_ops_t codec_aac_ops;

#include "codec_aac_rate.h"

/* Settings for encoders planned from now on (any task; read at packet_plan()). */
void codec_aac_set_bitrate(uint32_t wanted_bps);   /* 0: auto (CODEC_AAC_BR_DEFAULT); else 96000..320000 */
uint32_t codec_aac_bitrate(void);                  /* the setting, 0 for auto */
void codec_aac_set_carrier(codec_aac_carrier_t c); /* diagnostics: `aac pkt` */
codec_aac_carrier_t codec_aac_carrier(void);
void codec_aac_set_link(const codec_aac_link_t *link);   /* NULL: unknown */
/*
 * Width of the samples the next streams feed (16: encode(), 24:
 * encode_s24(); bt_stream_enc_bits()). bt_source sets it before
 * packet_plan() and renew(); renew() sets the encoder up for it.
 */
void codec_aac_set_input_bits(unsigned bits);
/* Diagnostics: the shared tables in internal RAM (true) or external RAM (false, the default). */
void codec_aac_set_tables_internal(bool internal);
bool codec_aac_tables_internal(void);

/*
 * Placement of the working state (class W) of encoders opened from now on,
 * as the aac_enc_cfg_t.place bits of the parts of W inside
 * (AAC_ENC_PLACE_STATE, _SPEC_L, _SPEC_R, _XFORM, _CODE; AAC_ENC_PLACE_W
 * all, 0 none). The default keeps inside what the placement benchmark
 * chose within the size of the LDAC encoder's block, so that the two
 * codecs need internal blocks of about the same size; the work block
 * (codec_area.h) holds it. Diagnostics: `aac mem`.
 */
void codec_aac_set_w_place(uint32_t place);
uint32_t codec_aac_w_place(void);
uint32_t codec_aac_w_place_default(void);
uint32_t codec_aac_w_place_all(void);      /* all of W inside */
/* Octets of the encoder's internal block at the default placement
 * (codec_area.c): the head (the encoder's structure, the helper task's
 * control block and semaphores), the helper's stack, and the library's
 * handle with the inside part of W. */
size_t codec_aac_area_need(void);
/* Of it, the head and the helper's stack: the block an encoder keeps when
 * none of W is inside. */
size_t codec_aac_head_bytes(void);

/*
 * The core and priority of the task that feeds the encoder (the stream
 * task). Every call into the library (open, reset, encode) runs on a helper
 * task of that core and priority, created at the back end's open with a
 * stack for the library's need (CODEC_AAC_TASK_STACK, in the encoder's
 * block) and deleted at close, so neither the stream task nor bt_source's
 * task carries that stack.
 */
void codec_aac_set_task(int core, unsigned priority);
/* The deepest path through the encoder library's calls needs about
 * 3.9 KB of stack; the size adds about 40 %. */
#define CODEC_AAC_TASK_STACK 5632u

/* The rule's result of this encoder's plan; false before packet_plan(). */
bool codec_aac_rate_in_force(const codec_enc_t *enc, codec_aac_rate_t *out);

/* Memory of the open encoder (codec_aac_mem_t); false when none is open. */
typedef struct {
    size_t t_bytes, w_bytes, b_bytes;
    bool   t_internal;
    bool   w_in_area;      /* W lies in the codec work area */
    bool   w_internal;
    size_t x_bytes;        /* of W, the arrays kept in external RAM */
    uint32_t w_place;      /* the placement this encoder was opened with */
    size_t task_stack_free; /* octets of the helper task's stack never used so far; 0 on the host */
    bool   w_short;        /* the inside part went outside: internal RAM below the floor or exhausted */
} codec_aac_mem_t;
bool codec_aac_mem(const codec_enc_t *enc, codec_aac_mem_t *m);

/*
 * The floor rule for internal RAM: true if, after `more` further octets
 * are taken from it, the free internal heap stays at or above
 * CONFIG_CODEC_AAC_INTERNAL_FLOOR and the largest free block at or above
 * CONFIG_CODEC_AAC_INTERNAL_BLOCK_FLOOR (the block is judged as if taken
 * from the largest one). `free_out` and `largest_out` (may be NULL) get the
 * figures before. The encoder's open applies it with its block already
 * taken (`more` 0); the benchmark before it takes one.
 */
bool codec_aac_internal_room(size_t more, size_t *free_out, size_t *largest_out);
#ifndef ESP_PLATFORM
/* Host tests: the internal heap the rule sees (SIZE_MAX, SIZE_MAX: room). */
void codec_aac_host_internal_heap(size_t free_bytes, size_t largest_block);
#endif

/*
 * The speaker's AAC element (six octets) can carry this pipeline at
 * rate_hz: MPEG-2 AAC LC, the rate, two channels.
 */
bool codec_aac_peer_usable(const uint8_t value[6], uint32_t rate_hz);

/*
 * The configuration the stack would choose for a link at rate_hz with the
 * speaker's element: MPEG-2 AAC LC if both have it (else MPEG-4 AAC LC),
 * the rate, two channels, VBR if both have it, the lower bit rate (0
 * counts as not known). false if the speaker cannot take it.
 */
bool codec_aac_switch_cfg(uint32_t rate_hz, const uint8_t peer_value[6], esp_a2d_mcc_t *cfg);

/* The six element octets of an M24 capability or configuration, and back. */
void codec_aac_mcc_octets(const esp_a2d_mcc_t *mcc, uint8_t value[6]);
void codec_aac_peer_mcc(const uint8_t value[6], esp_a2d_mcc_t *out);
#endif

/* ops' endpoint capability at rate_hz (CODEC_RATE_44K or _48K), else NULL. */
static inline const esp_a2d_mcc_t *codec_local_caps(const codec_ops_t *ops, uint32_t rate_hz)
{
    return rate_hz == CODEC_RATE_48K ? ops->local_caps_48k : rate_hz == CODEC_RATE_44K ? ops->local_caps : NULL;
}

/*
 * Sampling rate of a single-valued configuration of one of the back ends
 * (SBC, aptX, aptX HD, LDAC): 44100 or 48000, for LDAC also 88200 or 96000;
 * 0 for anything else.
 */
uint32_t codec_cfg_rate(const esp_a2d_mcc_t *cfg);

/*
 * Reduce `samples` 24-bit samples (in 32-bit integers) to 16 bits in place:
 * the result is an int16_t array at the start of the same buffer. Rounded
 * to the nearest 16-bit value (halves away from minus infinity: add 2^7,
 * shift right by 8) and saturated at +32767; no dither, so the reduction
 * error is the plain rounding error, below the 16-bit noise floor of SBC
 * and classic aptX.
 */
void codec_pcm_s24_to_s16(void *buf, size_t samples);

/*
 * Back end for a configuration or capability, by codec type and, for vendor
 * codecs, vendor and codec ID. NULL if none. Does not check the
 * configuration's parameters; ops->open() does.
 */
const codec_ops_t *codec_for_mcc(const esp_a2d_mcc_t *mcc);

/* Largest payload esp_a2d_source_audio_data_send() accepts for this codec. */
static inline uint16_t codec_payload_max(const codec_ops_t *ops, uint16_t audio_mtu)
{
    uint32_t m = (uint32_t)audio_mtu + ops->audio_mtu_extra;
    return (uint16_t)(m > UINT16_MAX ? UINT16_MAX : m);
}

/*
 * Next packet: returns its PCM frame count and sets *deadline_inc_us to the
 * time that packet covers. Exact in the long run (see the file comment).
 */
uint32_t codec_plan_next(codec_plan_t *plan, uint32_t *deadline_inc_us);

/* Restart the pattern and drop the carried remainder (new stream). */
void codec_plan_restart(codec_plan_t *plan);

/*
 * Vendor codec operations for esp_a2d_source_register_vendor_codec_ops().
 * They run in the Bluetooth stack task: quick, stateless, re-entrant. They
 * dispatch on vendor ID and codec ID: classic aptX and, with
 * CODEC_APTX_HD_ENABLED, aptX HD and, with CODEC_LDAC_ENABLED, LDAC are
 * accepted; any other vendor or codec ID (or a codec that is compiled out)
 * is refused, so the stack falls back to another endpoint. Local
 * capability, peer capability and configuration must all be the same codec.
 *
 *   select_cfg   stereo at the local capability's rate if the peer has
 *                both (the local capability has one rate; with both, 48 kHz
 *                wins); anything else is refused (no mono). LDAC's rate is
 *                below.
 *                aptX HD: the peer capability must have exactly the 5 value
 *                octets of aptX HD; the configuration written is
 *                22 00 00 00 00 or 12 00 00 00 00 (reserved octets zero).
 *                LDAC: local and peer have exactly 2 value octets; one of
 *                the local rates must be among the peer's rates: the rate
 *                of the cfg input when that input is an LDAC
 *                configuration naming exactly one rate both sides have
 *                (the stack passes the current or preferred configuration
 *                there), else the rate codec_ldac_set_local_rates() wants,
 *                else the highest common rate below it, else the lowest
 *                common one; stereo if the peer has it, else dual channel,
 *                never mono; the configuration written is { rate bit,
 *                channel bit }.
 *                Reserved bits of the peer are ignored.
 *   cfg_in_caps  true for a single-valued configuration inside local with
 *                the codec's exact value length (aptX 1, aptX HD 5, LDAC
 *                2; the aptX HD reserved octets zero; the LDAC reserved
 *                bits ignored).
 *   no_rtp_hdr   true for classic aptX, false for aptX HD and LDAC (they
 *                carry the RTP header) and everything else.
 */
bool codec_vendor_select_cfg(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *peer_caps,
                             esp_a2d_mcc_t *cfg);
bool codec_vendor_cfg_in_caps(const esp_a2d_mcc_t *local_caps, const esp_a2d_mcc_t *cfg);
bool codec_vendor_no_rtp_hdr(const esp_a2d_mcc_t *cfg);

extern const esp_a2d_vendor_codec_ops_t codec_vendor_ops;

#ifdef __cplusplus
}
#endif

#endif /* CODEC_H */
