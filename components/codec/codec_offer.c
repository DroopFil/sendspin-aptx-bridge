/*
 * Sampling rates offered to the Sendspin server; see include/codec_offer.h.
 */

#include <stdio.h>
#include <string.h>

#include "codec_offer.h"
#include "codec_priv.h"

static const uint32_t s_rates[CODEC_OFFER_MAX] = { 44100u, 48000u, 88200u, 96000u };

codec_rate_mask_t codec_rate_bit(uint32_t rate_hz)
{
    for (unsigned i = 0; i < CODEC_OFFER_MAX; i++) {
        if (s_rates[i] == rate_hz) {
            return (codec_rate_mask_t)(1u << i);
        }
    }
    return 0;
}

uint32_t codec_rate_of_bit(codec_rate_mask_t bit)
{
    for (unsigned i = 0; i < CODEC_OFFER_MAX; i++) {
        if (bit == (codec_rate_mask_t)(1u << i)) {
            return s_rates[i];
        }
    }
    return 0;
}

uint32_t codec_rate_mask_highest(codec_rate_mask_t mask)
{
    for (unsigned i = CODEC_OFFER_MAX; i-- > 0;) {
        if (mask & (1u << i)) {
            return s_rates[i];
        }
    }
    return 0;
}

uint32_t codec_rate_mask_lowest(codec_rate_mask_t mask)
{
    for (unsigned i = 0; i < CODEC_OFFER_MAX; i++) {
        if (mask & (1u << i)) {
            return s_rates[i];
        }
    }
    return 0;
}

/* LDAC octet 0 bit of each rate, in the order of s_rates. */
static const uint8_t s_ldac_sf[CODEC_OFFER_MAX] = {
    CODEC_LDAC_SF_44100, CODEC_LDAC_SF_48000, CODEC_LDAC_SF_88200, CODEC_LDAC_SF_96000,
};

codec_rate_mask_t codec_rate_mask_from_ldac(uint8_t sf_octet)
{
    codec_rate_mask_t m = 0;
    for (unsigned i = 0; i < CODEC_OFFER_MAX; i++) {
        if (sf_octet & s_ldac_sf[i]) {
            m |= (codec_rate_mask_t)(1u << i);
        }
    }
    return m;
}

uint8_t codec_rate_mask_to_ldac(codec_rate_mask_t mask)
{
    uint8_t v = 0;
    for (unsigned i = 0; i < CODEC_OFFER_MAX; i++) {
        if (mask & (1u << i)) {
            v |= s_ldac_sf[i];
        }
    }
    return v;
}

/* Rates up to the cap. */
static codec_rate_mask_t cap_mask(uint32_t rate_max)
{
    codec_rate_mask_t m = 0;
    for (unsigned i = 0; i < CODEC_OFFER_MAX; i++) {
        if (s_rates[i] <= rate_max) {
            m |= (codec_rate_mask_t)(1u << i);
        }
    }
    return m;
}

/* The cap, never below the rates every codec runs. */
static uint32_t effective_cap(const codec_offer_settings_t *s)
{
    return s->rate_max < CODEC_OFFER_RATE_LOW ? CODEC_OFFER_RATE_LOW : s->rate_max;
}

/* Base rate as a bit; an unknown base rate counts as 48 kHz (the default of the setting). */
static codec_rate_mask_t base_bit(const codec_offer_settings_t *s)
{
    codec_rate_mask_t b = codec_rate_bit(s->base_rate) & CODEC_RATE_BITS_LOW;
    return b != 0 ? b : CODEC_RATE_BIT_48K;
}

/* Rates above 48 kHz are worth offering: 24 bits and an LDAC level that codes above 24 kHz. */
static bool high_rates_allowed(const codec_offer_settings_t *s)
{
    return s->bits == 24 && s->ldac_high_levels;
}

codec_rate_mask_t codec_offer_ldac_endpoint_rates(const codec_offer_settings_t *s)
{
    if (codec_ops_of_id(CODEC_ID_LDAC) == NULL) {
        return 0;
    }
    uint32_t cap = effective_cap(s);
    if (cap <= CODEC_OFFER_RATE_LOW) {
        return s->follow ? CODEC_RATE_BITS_LOW : base_bit(s);
    }
    return cap_mask(cap);
}

uint32_t codec_offer_initial_rate(const codec_offer_settings_t *s)
{
    if (s->follow || effective_cap(s) <= CODEC_OFFER_RATE_LOW) {
        return codec_rate_of_bit(base_bit(s));
    }
    /* "fixed" above 48 kHz: the highest rate the link runs (select_cfg takes the highest common one at or below). */
    return high_rates_allowed(s) ? codec_rate_mask_highest(cap_mask(effective_cap(s))) : CODEC_OFFER_RATE_LOW;
}

codec_rate_mask_t codec_offer_link_rates(const codec_offer_settings_t *s, const codec_offer_link_t *l)
{
    if (l == NULL) {
        return base_bit(s);
    }
    if (!l->up) {
        /* No link yet, but the speaker's LDAC record is known: the rates the link it will make can run,
         * so that the first offer is already the one the link brings (no change, no client restart). */
        if (l->codec == CODEC_ID_AAC && codec_ops_of_id(CODEC_ID_AAC) != NULL &&
            (l->aac_peer_rates & CODEC_RATE_BITS_LOW) != 0) {
            return (codec_rate_mask_t)(l->aac_peer_rates & CODEC_RATE_BITS_LOW);
        }
        if (l->codec == CODEC_ID_LDAC && l->ldac_peer_sf != 0 && codec_ops_of_id(CODEC_ID_LDAC) != NULL) {
            codec_rate_mask_t m = codec_rate_mask_from_ldac(l->ldac_peer_sf) & codec_offer_ldac_endpoint_rates(s);
            if (m != 0) {
                return m;
            }
        }
        return base_bit(s);
    }
    codec_rate_mask_t own = codec_rate_bit(l->rate_hz);
    if (l->codec == CODEC_ID_LDAC && codec_ops_of_id(CODEC_ID_LDAC) != NULL) {
        codec_rate_mask_t m = codec_rate_mask_from_ldac(l->ldac_peer_sf) & codec_offer_ldac_endpoint_rates(s);
        return (codec_rate_mask_t)(m | own);
    }
    if (l->codec == CODEC_ID_AAC && codec_ops_of_id(CODEC_ID_AAC) != NULL) {
        return (codec_rate_mask_t)((l->aac_peer_rates & CODEC_RATE_BITS_LOW) | own);
    }
    /* aptX HD, aptX, SBC: one rate, the one the link runs (the base rate). */
    return own != 0 ? own : base_bit(s);
}

void codec_offer_build(const codec_offer_settings_t *s, const codec_offer_link_t *l, codec_rate_mask_t withdrawn,
                       codec_offer_t *out)
{
    memset(out, 0, sizeof(*out));
    out->bits = (uint8_t)(s->bits == 24 ? 24 : 16);

    const codec_rate_mask_t link = codec_offer_link_rates(s, l);
    const codec_rate_mask_t own = (l != NULL && l->up) ? codec_rate_bit(l->rate_hz) : 0;
    codec_rate_mask_t cand = (codec_rate_mask_t)(link & ~(withdrawn & ~own) & cap_mask(effective_cap(s)));
    if (!high_rates_allowed(s)) {
        cand &= CODEC_RATE_BITS_LOW;
    }
    /* An AAC link runs both of its rates in either rate mode (no rate above 48 kHz is in its mask). */
    const bool aac = l != NULL && l->codec == CODEC_ID_AAC && codec_ops_of_id(CODEC_ID_AAC) != NULL;
    if (!s->follow && cand != 0 && !aac) {
        codec_rate_mask_t base = base_bit(s);
        if (effective_cap(s) <= CODEC_OFFER_RATE_LOW && (cand & base)) {
            cand = base;
        } else {
            cand = codec_rate_bit(codec_rate_mask_highest(cand));
        }
    }
    if (cand == 0) {
        /* Nothing the settings allow: the rate the link runs, else the base rate. */
        cand = own != 0 ? own : base_bit(s);
    }
    for (unsigned i = CODEC_OFFER_MAX; i-- > 0;) {
        if (cand & (1u << i)) {
            out->rate[out->n++] = s_rates[i];
        }
    }
}

bool codec_offer_equal(const codec_offer_t *a, const codec_offer_t *b)
{
    if (a->n != b->n || a->bits != b->bits) {
        return false;
    }
    for (unsigned i = 0; i < a->n; i++) {
        if (a->rate[i] != b->rate[i]) {
            return false;
        }
    }
    return true;
}

bool codec_offer_has(const codec_offer_t *o, uint32_t rate_hz)
{
    for (unsigned i = 0; i < o->n; i++) {
        if (o->rate[i] == rate_hz) {
            return true;
        }
    }
    return false;
}

uint32_t codec_offer_highest(const codec_offer_t *o)
{
    uint32_t r = 0;
    for (unsigned i = 0; i < o->n; i++) {
        if (o->rate[i] > r) {
            r = o->rate[i];
        }
    }
    return r;
}

uint32_t codec_offer_link_target(const codec_offer_t *o, uint32_t link_rate_hz, uint32_t base_rate_hz)
{
    if (o->n == 0) {
        return 0;
    }
    if (codec_offer_has(o, link_rate_hz)) {
        return link_rate_hz;
    }
    if (o->n == 1) {
        return o->rate[0];
    }
    if (codec_offer_has(o, base_rate_hz)) {
        return base_rate_hz;
    }
    return codec_offer_highest(o);
}

void codec_offer_pipe_plan(const codec_offer_t *o, uint32_t link_hz, bool link_multi, uint32_t base_rate_hz,
                           codec_offer_pipe_t *out)
{
    out->alloc_hz = codec_offer_highest(o);
    if (link_hz > out->alloc_hz) {
        out->alloc_hz = link_hz;
    }
    out->pipe_hz = link_hz != 0 ? link_hz : codec_offer_link_target(o, base_rate_hz, base_rate_hz);
    out->request_hz = 0;
    if (link_hz != 0 && link_multi && !codec_offer_has(o, link_hz)) {
        uint32_t t = codec_offer_link_target(o, link_hz, base_rate_hz);
        out->request_hz = t != link_hz ? t : 0;
    }
}

void codec_offer_retry_reset(codec_offer_retry_t *r)
{
    r->no_link = 0;
    r->wait_link = false;
}

void codec_offer_retry_link_up(codec_offer_retry_t *r)
{
    r->wait_link = false;
}

void codec_offer_retry_result(codec_offer_retry_t *r, bool ok, uint32_t link_hz)
{
    if (ok) {
        codec_offer_retry_reset(r);
    } else if (link_hz == 0) {
        r->wait_link = true;
        if (r->no_link < CODEC_OFFER_RETRY_MAX) {
            r->no_link++;
        }
    }
    /* Refused on a running link: the rate is withdrawn for the link, which ends the requests. */
}

bool codec_offer_retry_may_request(const codec_offer_retry_t *r)
{
    return !r->wait_link && r->no_link < CODEC_OFFER_RETRY_MAX;
}

unsigned codec_offer_wanted_bits(unsigned stored_bits, bool pref_allows_24, bool link_up, codec_id_t link)
{
    if (stored_bits != 24 || !pref_allows_24) {
        return 16;
    }
    if (!link_up) {
        return 24;
    }
    return (link == CODEC_ID_APTX_HD || link == CODEC_ID_LDAC || link == CODEC_ID_AAC) ? 24 : 16;
}

char *codec_offer_text(const codec_offer_t *o, char *out, unsigned len)
{
    unsigned pos = 0;
    if (len == 0) {
        return out;
    }
    out[0] = '\0';
    for (unsigned i = 0; i < o->n && pos < len; i++) {
        int w = snprintf(out + pos, len - pos, "%s%u", i ? "," : "", (unsigned)o->rate[i]);
        if (w < 0) {
            break;
        }
        pos += (unsigned)w;
    }
    if (pos < len) {
        snprintf(out + pos, len - pos, "/%u", (unsigned)o->bits);
    }
    return out;
}
