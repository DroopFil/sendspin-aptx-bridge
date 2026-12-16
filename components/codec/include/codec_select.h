/*
 * Endpoint selection with more vendor codecs than stream endpoints: pure
 * functions, used by bt_source.
 *
 * The stack allows three stream endpoints: two for vendor codecs and the
 * mandatory SBC one. A speaker's vendor codec is only visible on a link
 * opened while a local endpoint of the same codec is registered, so with
 * three vendor codecs (LDAC, aptX HD, aptX) the bridge learns what a
 * speaker has by probing: it registers the best codecs whose presence is
 * unknown or known, skips the ones known to be absent, and reconnects once
 * with the next selection when an allowed codec could not be offered.
 */

#ifndef CODEC_SELECT_H
#define CODEC_SELECT_H

#include <stdbool.h>
#include <stdint.h>

#include "codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stored in the caps record as bits: append only. */
typedef enum { CODEC_ID_SBC = 0, CODEC_ID_APTX, CODEC_ID_APTX_HD, CODEC_ID_LDAC, CODEC_ID_AAC, CODEC_ID_COUNT } codec_id_t;

/*
 * Codec preference; the values are those of the stored setting and of
 * bt_source_codec_pref_t (append only).
 */
typedef enum {
    CODEC_PREF_AUTO = 0,
    CODEC_PREF_APTX,
    CODEC_PREF_SBC,
    CODEC_PREF_APTX_HD,
    CODEC_PREF_LDAC,
    CODEC_PREF_AAC,
    CODEC_PREF_COUNT
} codec_pref_t;

/* Position of LDAC in the "auto" ranking (a build-time decision of bt_source). */
typedef enum {
    CODEC_AUTO_LDAC_OFF = 0,       /* not in auto: aptX HD, aptX */
    CODEC_AUTO_LDAC_FIRST,         /* LDAC, aptX HD, aptX */
    CODEC_AUTO_LDAC_AFTER_APTX_HD, /* aptX HD, LDAC, aptX */
} codec_auto_ldac_rank_t;

typedef struct {
    uint8_t probed;        /* bit per codec_id_t: a link was opened with this endpoint registered */
    uint8_t has;           /* bit per codec_id_t: the speaker reported a matching endpoint usable at our rate */
    uint8_t ldac_value[2]; /* the speaker's LDAC capability octets; valid while the LDAC bit of `has` is set */
    uint8_t aac_value[6];  /* the speaker's AAC element; valid while the AAC bit of `has` is set */
} codec_peer_caps_t;

#define CODEC_ID_BIT(id) ((uint8_t)(1u << (id)))

/* Back end of a codec in this build, or NULL (compiled out). */
const codec_ops_t *codec_ops_of_id(codec_id_t id);

/*
 * Ranking of the vendor codecs a preference allows, best first; returns the
 * count. auto_ldac_rank: position of LDAC in "auto" (codec_auto_ldac_rank_t).
 * Codecs compiled out of this build are left out; in a build without LDAC
 * the preference "ldac" gives the ranking of "aptxhd", in a build without
 * AAC the preference "aac" that of "auto". "aac": AAC, then the "ldac"
 * ranking in a build with LDAC, else the "auto" ranking; "auto" does not list
 * AAC until the encoder has been checked with real sinks. SBC is never listed:
 * it fills the remaining endpoints. An unknown preference gives the ranking
 * of "auto".
 */
unsigned codec_pref_ranking(unsigned pref, unsigned auto_ldac_rank, codec_id_t out[CODEC_ID_COUNT]);

/* The speaker is known not to have codec id at our rate (probed, not has); NULL caps: nothing known. */
bool codec_peer_known_absent(const codec_peer_caps_t *caps, codec_id_t id);

/*
 * ranking: vendor codecs the preference allows, best first (n entries).
 * Writes up to max_vendor codecs to register, best first, and returns the
 * count. Known-absent codecs (probed, not has) are skipped; unknown ones are
 * kept in ranking order. *more_to_probe: an allowed codec is still unknown
 * and did not fit. caps may be NULL (nothing known).
 */
unsigned codec_select_endpoints(const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps,
                                unsigned max_vendor, codec_id_t *out, bool *more_to_probe);

/*
 * Configuration to ask for when a live link is switched to `target`: the
 * local capability where that is single-valued (aptX, aptX HD), otherwise
 * the result of the codec's select_cfg against the speaker's capability
 * `peer` (LDAC: one rate bit, stereo if the speaker has it, else dual
 * channel). false: peer missing or no common configuration, or a codec
 * whose configuration the caller builds itself (SBC).
 */
bool codec_switch_cfg(const codec_ops_t *target, uint32_t rate_hz, const esp_a2d_mcc_t *peer, esp_a2d_mcc_t *cfg);

/*
 * Whether a negotiated configuration can be streamed by a bridge whose base
 * rate (the "rate" setting, the rate of the single-rate endpoints) is
 * base_rate_hz: its rate is the base rate, or, for LDAC, one of the rates
 * the LDAC endpoint at that base rate lists (codec_ldac_set_local_rates()),
 * or, for AAC, 44.1 or 48 kHz (both endpoints list both).
 * A configuration at any other rate would play at the wrong speed, since
 * nothing on the device resamples.
 */
bool codec_cfg_rate_usable(const esp_a2d_mcc_t *cfg, uint32_t base_rate_hz);

/* Codecs compiled into this build, as CODEC_ID_BIT()s (SBC and aptX always). */
uint8_t codec_build_mask(void);

/*
 * A link reported the speaker's endpoints (ESP_A2D_REPORT_SNK_ALL_CODEC_CAPS_EVT).
 * registered: CODEC_ID_BIT()s of the codecs whose endpoint was registered
 * when the link was opened (the stack reports a vendor codec only then);
 * reported: those of them the speaker has, usable at the stream's rate;
 * ldac_value: the speaker's LDAC octets, read when LDAC is in reported.
 * The registered codecs become probed, their `has` bits follow the report,
 * the others keep what an earlier link found. Returns true when caps
 * changed.
 */
bool codec_peer_caps_note(codec_peer_caps_t *caps, uint8_t registered, uint8_t reported,
                          const uint8_t ldac_value[2]);

/*
 * AAC (an AAC build reports a speaker's AAC endpoint on every link, with
 * or without a local one): value is the speaker's element, or NULL when
 * the link's report had none. The AAC bit becomes probed; `has` follows
 * codec_aac_peer_usable() at rate_hz. Returns true when caps changed. A
 * build without AAC leaves caps as they are.
 */
bool codec_peer_caps_note_aac(codec_peer_caps_t *caps, const uint8_t value[6], uint32_t rate_hz);

/*
 * Codec a live link should end on, and whether a reconnect is needed first.
 *   ranking, n   vendor codecs the preference allows, best first
 *   caps         what is known of the speaker (may be NULL)
 *   offered      CODEC_ID_BIT()s of the endpoints registered when the link
 *                was opened
 *   current      the negotiated codec
 *   skip         codecs not to use on this link (their encoder failed, or no
 *                configuration could be built)
 *   tried        codecs a reconnect was already made for
 * Walks the ranking: the current codec, or an offered codec the speaker
 * has, is the answer. A codec that is not known to be absent but was not
 * offered, or whose presence is unknown (no report: the speaker opened the
 * link and configured it itself), can only be reached by a link the bridge
 * opens with its endpoint registered, so its id goes to *reconnect_for
 * (once: not when it is in tried) and current is returned. Without a
 * match: CODEC_ID_SBC. *reconnect_for is CODEC_ID_COUNT when no reconnect
 * is wanted. A caller that expects a report for the link should wait for
 * it before acting on *reconnect_for.
 */
codec_id_t codec_link_target(const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps, uint8_t offered,
                             codec_id_t current, uint8_t skip, uint8_t tried, codec_id_t *reconnect_for);

/*
 * What is known of one speaker's codecs, as bt_source keeps it in NVS. It
 * applies only to the speaker, the codecs of the build and the sampling
 * rate it was learned with: `has` means "usable at this rate", and a codec
 * compiled into a later image was never probed.
 */
#define CODEC_CAPS_RECORD_VERSION 2   /* 2: the AAC element */

typedef struct {
    uint8_t  version;      /* CODEC_CAPS_RECORD_VERSION */
    uint8_t  addr[6];      /* speaker address */
    uint8_t  build_mask;   /* codec_build_mask() of the firmware that wrote it */
    uint32_t rate_hz;      /* sampling rate of the endpoints */
    codec_peer_caps_t caps;
} codec_caps_record_t;

/* An empty record (nothing probed) for a speaker at a rate. */
void codec_caps_record_init(codec_caps_record_t *r, const uint8_t addr[6], uint32_t rate_hz);

/* Whether a stored record applies to this speaker, build and rate. */
bool codec_caps_record_valid(const codec_caps_record_t *r, const uint8_t addr[6], uint32_t rate_hz);

#ifdef __cplusplus
}
#endif

#endif /* CODEC_SELECT_H */
