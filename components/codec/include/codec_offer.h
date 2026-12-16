/*
 * codec_offer: which sampling rates the bridge offers the Sendspin server,
 * as a function of the speaker link. Pure functions, no ESP-IDF dependency
 * beyond the codec table, compiled in every build.
 *
 * The bridge never resamples. The formats it lists in its Sendspin hello
 * are therefore those the speaker link can run:
 *
 *   link rates  = the rates the negotiated codec can run on this link: for
 *                 LDAC the rates of the bridge's LDAC endpoint that the
 *                 speaker's capability also has; for AAC 44.1 and 48 kHz
 *                 as the speaker's AAC element lists them, offered in
 *                 either rate_mode (each source plays at its own rate,
 *                 nothing above 48 kHz); for aptX HD, aptX and SBC,
 *                 and while no link exists, the base rate (the "rate"
 *                 setting) alone;
 *   offer rates = link rates, capped by "rate_max", reduced to one rate by
 *                 "rate_mode fixed".
 *
 * Rates above 48 kHz are offered only at 24 bits and only while the LDAC
 * quality allows HQ or SQ: below SQ a 96 kHz link codes the same band with
 * the same bits as a 48 kHz link, at twice the decoding and Wi-Fi cost.
 *
 * The offer lists the rates highest first. A server that follows the
 * source rate then sends each source at its own rate when it is listed,
 * and converts everything else to a listed rate.
 *
 * With "rate_max" 48000 and "rate_mode" fixed the offer is the base rate
 * alone on every link, and the LDAC endpoint lists the base rate alone:
 * every link runs at the base rate, and the server converts every source
 * to it. A build without the LDAC back end offers the base rate whatever
 * the settings say.
 */

#ifndef CODEC_OFFER_H
#define CODEC_OFFER_H

#include <stdbool.h>
#include <stdint.h>

#include "codec_select.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Rates the bridge can run, one bit each (a rate mask). */
#define CODEC_RATE_BIT_44K   0x01u
#define CODEC_RATE_BIT_48K   0x02u
#define CODEC_RATE_BIT_88K   0x04u
#define CODEC_RATE_BIT_96K   0x08u
#define CODEC_RATE_BITS_ALL  0x0Fu
/* Rates up to 48 kHz. */
#define CODEC_RATE_BITS_LOW  (CODEC_RATE_BIT_44K | CODEC_RATE_BIT_48K)

/* Highest rate the bridge can offer at all (the LDAC rate table ends here). */
#define CODEC_OFFER_RATE_TOP 96000u
/* Highest rate every codec can run. */
#define CODEC_OFFER_RATE_LOW 48000u
/* Entries of an offer: one per rate of the mask. */
#define CODEC_OFFER_MAX      4u

typedef uint8_t codec_rate_mask_t;

/* Bit of a rate; 0 for a rate the bridge cannot run. */
codec_rate_mask_t codec_rate_bit(uint32_t rate_hz);
/* Rate of a single bit; 0 otherwise. */
uint32_t codec_rate_of_bit(codec_rate_mask_t bit);
/* Highest / lowest rate of a mask; 0 for an empty mask. */
uint32_t codec_rate_mask_highest(codec_rate_mask_t mask);
uint32_t codec_rate_mask_lowest(codec_rate_mask_t mask);

/* LDAC capability octet 0 (sampling frequencies) to a rate mask and back;
 * 176.4 and 192 kHz and the reserved bits are not part of a mask. */
codec_rate_mask_t codec_rate_mask_from_ldac(uint8_t sf_octet);
uint8_t codec_rate_mask_to_ldac(codec_rate_mask_t mask);

/* Settings that shape the offer (components/config: rate, rate_max, rate_mode, bits, ldac_q). */
typedef struct {
    uint32_t base_rate;      /* "rate": 44100 or 48000 */
    uint32_t rate_max;       /* highest rate offered: 48000 or 96000 ("auto" is CODEC_OFFER_RATE_TOP) */
    bool follow;             /* "rate_mode follow": every link rate up to the cap; else one rate */
    unsigned bits;           /* sample width of the pipe: 16 or 24 */
    bool ldac_high_levels;   /* the LDAC quality allows HQ or SQ (ldac_q auto, hq or sq) */
} codec_offer_settings_t;

/* The speaker link. Before the first link (up false) codec LDAC with the
 * speaker's LDAC octet, or codec AAC with its AAC rates, from its stored
 * codec record stands for the link the speaker is expected to make;
 * anything else means "not known". */
typedef struct {
    bool up;                 /* a configuration was negotiated */
    codec_id_t codec;        /* its codec */
    uint32_t rate_hz;        /* its rate */
    uint8_t ldac_peer_sf;    /* LDAC: the speaker's capability octet 0 (0: not known) */
    codec_rate_mask_t aac_peer_rates; /* AAC: the rates of the speaker's AAC element (CODEC_RATE_BIT_44K/48K; 0 not known) */
} codec_offer_link_t;

/* Ordered list of rates offered at one sample width (the 16-bit fallback
 * entries the player adds for a 24-bit width are the player's business). */
typedef struct {
    uint8_t n;
    uint8_t bits;
    uint32_t rate[CODEC_OFFER_MAX];   /* highest first */
} codec_offer_t;

/*
 * Rates the LDAC endpoint lists: with a cap of 48 kHz the base rate alone
 * ("fixed", only the base rate is offered) or 44.1 and 48 kHz
 * ("follow"); with a higher cap every rate up to the cap. Every rate the
 * offer can contain is in this mask, so a speaker cannot configure a rate
 * the bridge would not offer. 0 in a build without the LDAC back end.
 */
codec_rate_mask_t codec_offer_ldac_endpoint_rates(const codec_offer_settings_t *s);

/*
 * Rate a new LDAC link should start at, the "wanted" rate of the LDAC
 * select_cfg (codec_ldac_set_local_rates()): the base rate, except for
 * "fixed" with a cap above 48 kHz, where the one rate offered is the
 * highest the link can run, so the link starts there.
 */
uint32_t codec_offer_initial_rate(const codec_offer_settings_t *s);

/*
 * Rates the link can run (see the file comment). An LDAC link whose
 * speaker octet is not known runs its own rate only. Always contains the
 * link's own rate when it is up and one the bridge can run. Without a link:
 * the expected LDAC link's rates when the record is known (see
 * codec_offer_link_t), else the base rate.
 */
codec_rate_mask_t codec_offer_link_rates(const codec_offer_settings_t *s, const codec_offer_link_t *l);

/*
 * The offer for a link. withdrawn: rates a rate request on this link did
 * not reach (never the link's own rate). With "follow" every link rate not
 * withdrawn, up to the cap; with "fixed" one rate: the base rate when the
 * cap is 48 kHz and the link runs it, else the highest such rate. Rates
 * above 48 kHz need 24 bits and the LDAC levels HQ or SQ. Never empty: when
 * the settings leave no candidate, the offer is the rate the link runs
 * (without a link, the base rate), so the stream never waits for a rate
 * the link cannot reach.
 */
void codec_offer_build(const codec_offer_settings_t *s, const codec_offer_link_t *l, codec_rate_mask_t withdrawn,
                       codec_offer_t *out);

/*
 * Sample width to offer the server: 24 when the stored setting is 24, the
 * preference can reach a codec that carries 24 bits, and the link runs
 * such a codec (aptX HD, LDAC, AAC) or none yet (link_up false); else 16.
 * AAC carries 24 bits into its encoder (encode_s24).
 */
unsigned codec_offer_wanted_bits(unsigned stored_bits, bool pref_allows_24, bool link_up, codec_id_t link);

/* Same entries in the same order at the same width. */
bool codec_offer_equal(const codec_offer_t *a, const codec_offer_t *b);

/* Whether rate_hz is one of the offer's rates. */
bool codec_offer_has(const codec_offer_t *o, uint32_t rate_hz);

/* Highest rate of the offer (sizes the pipe). */
uint32_t codec_offer_highest(const codec_offer_t *o);

/*
 * The rate the link should run under an offer: its own rate when the offer
 * lists it; else, with one rate offered, that rate; else the base rate
 * when listed, else the highest rate listed. The application asks the
 * link for this rate (bt_source_request_rate()) when it differs from the
 * rate the link runs, so that a stream at the offered rate finds the link
 * ready; 0 for an empty offer.
 */
uint32_t codec_offer_link_target(const codec_offer_t *o, uint32_t link_rate_hz, uint32_t base_rate_hz);

/* The pipe and the link under an offer (codec_offer_pipe_plan()). */
typedef struct {
    uint32_t alloc_hz;    /* the pipe's depth is allocated for this rate: the highest offered, or the link's if higher */
    uint32_t pipe_hz;     /* the rate the pipe runs at: the link's; without a link the one the offer wants first */
    uint32_t request_hz;  /* the rate to ask the link for; 0: none (it runs an offered rate, or cannot change) */
} codec_offer_pipe_t;

/*
 * link_hz: the rate the link runs, 0 without a link; link_multi: the
 * link's codec can change rate on the live link (LDAC). The pipe runs at
 * the link's rate even when the offer does not list it: the stream at the
 * offered rate then asks for it (or the request below does), and the pipe
 * is retuned once the link runs it.
 */
void codec_offer_pipe_plan(const codec_offer_t *o, uint32_t link_hz, bool link_multi, uint32_t base_rate_hz,
                           codec_offer_pipe_t *out);

/*
 * Rate requests the application makes for the offer on its own (not for a
 * stream that waits for the answer). A request answered with the link at
 * 0 Hz found no link (a reconnect in progress): asking again at once fails
 * at once, so the next request waits for a link to come up, and after
 * CODEC_OFFER_RETRY_MAX such answers in a row none is made until the
 * settings change or a request succeeds.
 */
#define CODEC_OFFER_RETRY_MAX 3u

typedef struct {
    uint8_t no_link;   /* answers without a link in a row */
    bool wait_link;    /* the last answer found no link: wait for one */
} codec_offer_retry_t;

/* The settings changed: requests are made afresh. */
void codec_offer_retry_reset(codec_offer_retry_t *r);
/* A link configuration was negotiated: a request that waited may be made. */
void codec_offer_retry_link_up(codec_offer_retry_t *r);
/* The answer to a request: ok, and the rate the link runs (0: no link). */
void codec_offer_retry_result(codec_offer_retry_t *r, bool ok, uint32_t link_hz);
/* Whether the application may ask the link for the offer's rate now. */
bool codec_offer_retry_may_request(const codec_offer_retry_t *r);

/* "96000,88200,48000,44100/24" into out; returns out. */
char *codec_offer_text(const codec_offer_t *o, char *out, unsigned len);

#ifdef __cplusplus
}
#endif

#endif /* CODEC_OFFER_H */
