/*
 * codec.offer: the sampling rates offered to the Sendspin server as a
 * function of the speaker link and the settings (codec_offer.c).
 *
 * A table over the codec of the link (none, SBC, aptX, aptX HD, LDAC), the
 * speaker's LDAC rates (every subset of 44.1, 48, 88.2, 96 kHz), the base
 * rate, rate_max, rate_mode, the sample width and the LDAC quality, checked
 * for: a non-empty list, highest first, no repeats; no rate above the cap;
 * no rate the link cannot run (except the base-rate fallback); nothing
 * above 48 kHz at 16 bits or below SQ; the list of the behaviour before the
 * higher rates (rate_max 48000, rate_mode fixed: the base rate alone);
 * equal inputs give equal lists. Then fixed cases, the endpoint mask, the
 * initial rate, withdrawn rates and the helpers.
 *
 * Built twice: with the LDAC back end (codec.offer) and without it
 * (codec.offer_noldac), where every setting gives the base rate alone and
 * the LDAC endpoint mask is empty.
 */

#include <string.h>

#include "check.h"
#include "codec_offer.h"

static const uint32_t s_rates[4] = { 44100, 48000, 88200, 96000 };

static codec_offer_settings_t settings(uint32_t base, uint32_t max, bool follow, unsigned bits, bool levels)
{
    codec_offer_settings_t s = { .base_rate = base, .rate_max = max, .follow = follow, .bits = bits,
                                 .ldac_high_levels = levels };
    return s;
}

static codec_offer_link_t link_of(codec_id_t codec, uint32_t rate, uint8_t sf)
{
    codec_offer_link_t l = { .up = true, .codec = codec, .rate_hz = rate, .ldac_peer_sf = sf };
    return l;
}

static void check_list(const codec_offer_t *o, const codec_offer_settings_t *s, codec_rate_mask_t link,
                       uint32_t own)
{
    CHECK(o->n >= 1 && o->n <= CODEC_OFFER_MAX);
    CHECK_EQ(o->bits, s->bits);
    uint32_t cap = s->rate_max < 48000 ? 48000 : s->rate_max;
    for (unsigned i = 0; i < o->n; i++) {
        uint32_t r = o->rate[i];
        CHECK(codec_rate_bit(r) != 0);
        if (i > 0) {
            CHECK(o->rate[i - 1] > r);   /* highest first, no repeats */
        }
        CHECK(r <= cap);
        if (r > 48000) {
            /* only where the settings allow it, or as the link's own rate when nothing else is left */
            CHECK((s->bits == 24 && s->ldac_high_levels) || (o->n == 1 && r == own));
        }
        /* a rate the link cannot run only as the base-rate fallback without a link */
        if (!(link & codec_rate_bit(r))) {
            CHECK(o->n == 1 && r == s->base_rate && own == 0);
        }
    }
    if (!s->follow) {
        CHECK_EQ(o->n, 1);
    }
}

static void table(void)
{
    const codec_id_t codecs[] = { CODEC_ID_SBC, CODEC_ID_APTX, CODEC_ID_APTX_HD, CODEC_ID_LDAC };
    const bool ldac_built = codec_ops_of_id(CODEC_ID_LDAC) != NULL;
    unsigned cases = 0;

    for (unsigned base_i = 0; base_i < 2; base_i++) {
        uint32_t base = s_rates[base_i];
        for (unsigned max_i = 0; max_i < 2; max_i++) {
            uint32_t max = max_i ? 96000 : 48000;
            for (unsigned follow = 0; follow < 2; follow++) {
                for (unsigned bits = 16; bits <= 24; bits += 8) {
                    for (unsigned lv = 0; lv < 2; lv++) {
                        codec_offer_settings_t s = settings(base, max, follow, bits, lv);
                        const bool preplan = max == 48000 && !follow;
                        codec_rate_mask_t ep = codec_offer_ldac_endpoint_rates(&s);
                        if (!ldac_built) {
                            CHECK_EQ(ep, 0);
                        } else if (preplan) {
                            CHECK_EQ(ep, codec_rate_bit(base));
                        }

                        /* no link yet */
                        codec_offer_t o, o2;
                        codec_offer_build(&s, NULL, 0, &o);
                        check_list(&o, &s, codec_rate_bit(base), 0);
                        CHECK(o.n == 1 && o.rate[0] == base);
                        cases++;

                        for (unsigned c = 0; c < sizeof(codecs) / sizeof(codecs[0]); c++) {
                            if (codecs[c] != CODEC_ID_LDAC) {
                                /* single-rate codecs run at the base rate */
                                codec_offer_link_t l = link_of(codecs[c], base, 0);
                                codec_offer_build(&s, &l, 0, &o);
                                check_list(&o, &s, codec_offer_link_rates(&s, &l), base);
                                CHECK(o.n == 1 && o.rate[0] == base);
                                cases++;
                                continue;
                            }
                            if (!ldac_built) {
                                continue;
                            }
                            for (unsigned sub = 1; sub < 16; sub++) {
                                uint8_t sf = codec_rate_mask_to_ldac((codec_rate_mask_t)sub);
                                codec_rate_mask_t common = (codec_rate_mask_t)(sub & ep);
                                if (common == 0) {
                                    continue;   /* no LDAC configuration on this link */
                                }
                                for (unsigned r = 0; r < 4; r++) {
                                    if (!(common & (1u << r))) {
                                        continue;
                                    }
                                    codec_offer_link_t l = link_of(CODEC_ID_LDAC, s_rates[r], sf);
                                    codec_rate_mask_t lr = codec_offer_link_rates(&s, &l);
                                    CHECK_EQ(lr, common);
                                    codec_offer_build(&s, &l, 0, &o);
                                    codec_offer_build(&s, &l, 0, &o2);
                                    check_list(&o, &s, lr, s_rates[r]);
                                    CHECK(codec_offer_equal(&o, &o2));
                                    if (preplan) {
                                        CHECK(o.n == 1 && o.rate[0] == base);
                                    }
                                    if (follow) {
                                        /*
                                         * Every link rate that may be offered is offered; with
                                         * none, the rate the link runs (it can run no other).
                                         */
                                        bool any = false, may[4];
                                        for (unsigned k = 0; k < 4; k++) {
                                            may[k] = (lr & (1u << k)) && s_rates[k] <= max &&
                                                     (s_rates[k] <= 48000 || (bits == 24 && lv));
                                            any = any || may[k];
                                        }
                                        for (unsigned k = 0; k < 4; k++) {
                                            bool want = any ? may[k] : k == r;
                                            CHECK_EQ(codec_offer_has(&o, s_rates[k]), want);
                                        }
                                    }
                                    cases++;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    printf("table: %u cases\n", cases);
}

static void fixed_cases(void)
{
    codec_offer_t o;
    char txt[48];
    const uint8_t all = 0x3C, low = 0x30;

    /* rate_max at the base rate: the base rate alone, whatever the link */
    codec_offer_settings_t pre = settings(48000, 48000, false, 24, true);
    codec_offer_link_t aptxhd = link_of(CODEC_ID_APTX_HD, 48000, 0);
    codec_offer_build(&pre, &aptxhd, 0, &o);
    CHECK(o.n == 1 && o.rate[0] == 48000 && o.bits == 24);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "48000/24") == 0);

    /* aptX HD with every high-rate setting: still the base rate */
    codec_offer_settings_t hi = settings(48000, 96000, true, 24, true);
    codec_offer_build(&hi, &aptxhd, 0, &o);
    CHECK(o.n == 1 && o.rate[0] == 48000);

    if (codec_ops_of_id(CODEC_ID_LDAC) == NULL) {
        codec_offer_link_t l = link_of(CODEC_ID_LDAC, 48000, all);
        codec_offer_build(&hi, &l, 0, &o);
        CHECK(o.n == 1 && o.rate[0] == 48000);   /* the link's own rate only */
        CHECK_EQ(codec_offer_initial_rate(&hi), 48000);
        return;
    }

    /* LDAC sink with every rate: the literal request, highest first */
    codec_offer_link_t ldac = link_of(CODEC_ID_LDAC, 48000, all);
    codec_offer_build(&hi, &ldac, 0, &o);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "96000,88200,48000,44100/24") == 0);
    CHECK_EQ(codec_offer_highest(&o), 96000);
    CHECK_EQ(codec_offer_initial_rate(&hi), 48000);   /* follow: the base rate first */

    /* a rate request that failed withdraws that rate, never the link's own */
    codec_offer_build(&hi, &ldac, CODEC_RATE_BIT_96K | CODEC_RATE_BIT_48K, &o);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "88200,48000,44100/24") == 0);

    /* fixed above 48 kHz: the highest rate the link runs */
    codec_offer_settings_t fx = settings(48000, 96000, false, 24, true);
    codec_offer_build(&fx, &ldac, 0, &o);
    CHECK(o.n == 1 && o.rate[0] == 96000);
    CHECK_EQ(codec_offer_initial_rate(&fx), 96000);
    codec_offer_link_t ldac88 = link_of(CODEC_ID_LDAC, 88200, 0x38);   /* 44.1, 48, 88.2 */
    codec_offer_build(&fx, &ldac88, 0, &o);
    CHECK(o.n == 1 && o.rate[0] == 88200);

    /* fixed above 48 kHz at 16 bits: 48 kHz family only; the link starts at 48 kHz */
    codec_offer_settings_t fx16 = settings(44100, 96000, false, 16, true);
    CHECK_EQ(codec_offer_initial_rate(&fx16), 48000);
    codec_offer_build(&fx16, &ldac, 0, &o);
    CHECK(o.n == 1 && o.rate[0] == 48000 && o.bits == 16);

    /* sink limited to 48 kHz */
    codec_offer_link_t ldac_low = link_of(CODEC_ID_LDAC, 48000, low);
    codec_offer_build(&hi, &ldac_low, 0, &o);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "48000,44100/24") == 0);

    /* 16 bits, or a quality below SQ: nothing above 48 kHz */
    codec_offer_settings_t s16 = settings(48000, 96000, true, 16, true);
    codec_offer_build(&s16, &ldac, 0, &o);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "48000,44100/16") == 0);
    codec_offer_settings_t mq = settings(48000, 96000, true, 24, false);
    codec_offer_build(&mq, &ldac, 0, &o);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "48000,44100/24") == 0);

    /* follow under a 48 kHz cap: both low rates, the endpoint lists both */
    codec_offer_settings_t f48 = settings(48000, 48000, true, 24, true);
    CHECK_EQ(codec_offer_ldac_endpoint_rates(&f48), CODEC_RATE_BITS_LOW);
    codec_offer_build(&f48, &ldac, 0, &o);
    CHECK(strcmp(codec_offer_text(&o, txt, sizeof(txt)), "48000,44100/24") == 0);
    CHECK_EQ(codec_offer_ldac_endpoint_rates(&hi), CODEC_RATE_BITS_ALL);
    CHECK_EQ(codec_offer_ldac_endpoint_rates(&pre), CODEC_RATE_BIT_48K);

    /* speaker octet not known: the link's own rate */
    codec_offer_link_t unknown = link_of(CODEC_ID_LDAC, 96000, 0);
    CHECK_EQ(codec_offer_link_rates(&hi, &unknown), CODEC_RATE_BIT_96K);

    /* an offer differs from another one by order, width or entries */
    codec_offer_t a = { .n = 2, .bits = 24, .rate = { 48000, 44100 } };
    codec_offer_t b = a;
    CHECK(codec_offer_equal(&a, &b));
    b.bits = 16;
    CHECK(!codec_offer_equal(&a, &b));
    b = a;
    b.rate[1] = 48000;
    b.rate[0] = 44100;
    CHECK(!codec_offer_equal(&a, &b));
}

static void helpers(void)
{
    for (unsigned i = 0; i < 4; i++) {
        codec_rate_mask_t b = codec_rate_bit(s_rates[i]);
        CHECK_EQ(b, 1u << i);
        CHECK_EQ(codec_rate_of_bit(b), s_rates[i]);
    }
    CHECK_EQ(codec_rate_bit(32000), 0);
    CHECK_EQ(codec_rate_bit(192000), 0);
    CHECK_EQ(codec_rate_of_bit(0x03), 0);
    CHECK_EQ(codec_rate_mask_from_ldac(0x20), CODEC_RATE_BIT_44K);
    CHECK_EQ(codec_rate_mask_from_ldac(0x10), CODEC_RATE_BIT_48K);
    CHECK_EQ(codec_rate_mask_from_ldac(0x08), CODEC_RATE_BIT_88K);
    CHECK_EQ(codec_rate_mask_from_ldac(0x04), CODEC_RATE_BIT_96K);
    CHECK_EQ(codec_rate_mask_from_ldac(0xC3), 0);   /* 176.4, 192 and reserved bits */
    for (unsigned m = 0; m < 16; m++) {
        CHECK_EQ(codec_rate_mask_from_ldac(codec_rate_mask_to_ldac((codec_rate_mask_t)m)), m);
    }
    CHECK_EQ(codec_rate_mask_highest(CODEC_RATE_BITS_LOW), 48000);
    CHECK_EQ(codec_rate_mask_lowest(CODEC_RATE_BIT_88K | CODEC_RATE_BIT_96K), 88200);
    CHECK_EQ(codec_rate_mask_highest(0), 0);
}

/*
 * The rate the link is asked for under an offer: its own when listed (no
 * request), the single rate of a fixed offer, else the base rate, else the
 * highest listed.
 */
static void link_target(void)
{
    codec_offer_t o = { .n = 1, .bits = 24, .rate = { 96000 } };
    CHECK_EQ(codec_offer_link_target(&o, 96000, 48000), 96000);
    CHECK_EQ(codec_offer_link_target(&o, 48000, 48000), 96000);
    o.rate[0] = 48000;
    CHECK_EQ(codec_offer_link_target(&o, 96000, 48000), 48000);
    codec_offer_t f = { .n = 4, .bits = 24, .rate = { 96000, 88200, 48000, 44100 } };
    CHECK_EQ(codec_offer_link_target(&f, 88200, 48000), 88200);
    CHECK_EQ(codec_offer_link_target(&f, 32000, 44100), 44100);
    codec_offer_t h = { .n = 2, .bits = 24, .rate = { 96000, 88200 } };
    CHECK_EQ(codec_offer_link_target(&h, 48000, 48000), 96000);
    codec_offer_t e = { .n = 0, .bits = 24 };
    CHECK_EQ(codec_offer_link_target(&e, 48000, 48000), 0);
}

/* Pipe and link under an offer: allocation, the pipe's rate, the request. */
static void pipe_plan(void)
{
    codec_offer_pipe_t pp;
    const codec_offer_t f96 = { .n = 1, .bits = 24, .rate = { 96000 } };
    const codec_offer_t f48 = { .n = 1, .bits = 24, .rate = { 48000 } };
    const codec_offer_t fol = { .n = 4, .bits = 24, .rate = { 96000, 88200, 48000, 44100 } };
    /* rate_max 96000 fixed, LDAC link still at 48 kHz: the pipe at the link's rate, the link asked for 96. */
    codec_offer_pipe_plan(&f96, 48000, true, 48000, &pp);
    CHECK_EQ(pp.alloc_hz, 96000);
    CHECK_EQ(pp.pipe_hz, 48000);
    CHECK_EQ(pp.request_hz, 96000);
    /* At 96 kHz: nothing to ask. */
    codec_offer_pipe_plan(&f96, 96000, true, 48000, &pp);
    CHECK_EQ(pp.alloc_hz, 96000);
    CHECK_EQ(pp.pipe_hz, 96000);
    CHECK_EQ(pp.request_hz, 0);
    /* The policy's cap: offer 48 kHz, link still at 96: the pipe still holds the link's rate. */
    codec_offer_pipe_plan(&f48, 96000, true, 48000, &pp);
    CHECK_EQ(pp.alloc_hz, 96000);
    CHECK_EQ(pp.pipe_hz, 96000);
    CHECK_EQ(pp.request_hz, 48000);
    /* A codec that cannot change rate on the link: no request. */
    codec_offer_pipe_plan(&f48, 44100, false, 48000, &pp);
    CHECK_EQ(pp.request_hz, 0);
    CHECK_EQ(pp.pipe_hz, 44100);
    /* Follow: every link rate is listed, the link stays where it is. */
    codec_offer_pipe_plan(&fol, 44100, true, 48000, &pp);
    CHECK_EQ(pp.alloc_hz, 96000);
    CHECK_EQ(pp.pipe_hz, 44100);
    CHECK_EQ(pp.request_hz, 0);
    /* No link: the pipe at the rate the offer wants first. */
    codec_offer_pipe_plan(&f96, 0, false, 48000, &pp);
    CHECK_EQ(pp.pipe_hz, 96000);
    CHECK_EQ(pp.request_hz, 0);
    codec_offer_pipe_plan(&fol, 0, false, 44100, &pp);
    CHECK_EQ(pp.pipe_hz, 44100);
    CHECK_EQ(pp.alloc_hz, 96000);
}

/* Before the first link: the offer the expected LDAC link brings, so it does not change when it comes up. */
static void expected_link(void)
{
    const bool ldac = codec_ops_of_id(CODEC_ID_LDAC) != NULL;
    codec_offer_settings_t f96 = settings(48000, 96000, false, 24, true);
    codec_offer_settings_t f48 = settings(48000, 48000, false, 24, true);
    codec_offer_link_t exp = { .up = false, .codec = CODEC_ID_LDAC, .rate_hz = 0, .ldac_peer_sf = 0x3C };
    codec_offer_t pre, up;
    for (unsigned k = 0; k < 2; k++) {
        const codec_offer_settings_t *s = k ? &f48 : &f96;
        codec_offer_build(s, &exp, 0, &pre);
        /* The link comes up at the rate a new LDAC link starts at. */
        codec_offer_link_t l = link_of(CODEC_ID_LDAC, codec_offer_initial_rate(s), 0x3C);
        codec_offer_build(s, &l, 0, &up);
        if (ldac) {
            CHECK(codec_offer_equal(&pre, &up));
        }
    }
    codec_offer_build(&f96, &exp, 0, &pre);
    CHECK_EQ(pre.n, 1);
    CHECK_EQ(pre.rate[0], ldac ? 96000u : 48000u);
    /* rate_max 48000: the base rate alone. */
    codec_offer_build(&f48, &exp, 0, &pre);
    CHECK_EQ(pre.n, 1);
    CHECK_EQ(pre.rate[0], 48000);
    /* Unknown record, another codec, or a speaker without the higher rates: the base rate. */
    codec_offer_link_t unk = exp;
    unk.ldac_peer_sf = 0;
    codec_offer_build(&f96, &unk, 0, &pre);
    CHECK_EQ(pre.rate[0], 48000);
    codec_offer_link_t hd = exp;
    hd.codec = CODEC_ID_APTX_HD;
    codec_offer_build(&f96, &hd, 0, &pre);
    CHECK_EQ(pre.rate[0], 48000);
    codec_offer_link_t low = exp;
    low.ldac_peer_sf = 0x30;   /* 44.1 and 48 kHz only */
    codec_offer_build(&f96, &low, 0, &pre);
    CHECK_EQ(pre.n, 1);
    CHECK_EQ(pre.rate[0], 48000);
    /* 16 bits: nothing above 48 kHz even with the record. */
    codec_offer_settings_t f96_16 = settings(48000, 96000, false, 16, true);
    codec_offer_build(&f96_16, &exp, 0, &pre);
    CHECK(pre.rate[0] <= 48000);
    /* The pipe before the link runs at the offered rate. */
    codec_offer_pipe_t pp;
    codec_offer_build(&f96, &exp, 0, &pre);
    codec_offer_pipe_plan(&pre, 0, false, 48000, &pp);
    CHECK_EQ(pp.pipe_hz, ldac ? 96000u : 48000u);
    CHECK_EQ(pp.request_hz, 0);
}

/* Rate requests for the offer: no request while no link answers, bounded. */
static void retry(void)
{
    codec_offer_retry_t r;
    codec_offer_retry_reset(&r);
    CHECK(codec_offer_retry_may_request(&r));
    /* Answered without a link: no new request until a link comes up. */
    codec_offer_retry_result(&r, false, 0);
    CHECK(!codec_offer_retry_may_request(&r));
    codec_offer_retry_result(&r, false, 0);   /* another answer of the same kind changes nothing */
    CHECK(!codec_offer_retry_may_request(&r));
    codec_offer_retry_link_up(&r);
    CHECK(codec_offer_retry_may_request(&r));
    /* A success starts the count again. */
    codec_offer_retry_result(&r, true, 96000);
    for (unsigned i = 0; i + 1 < CODEC_OFFER_RETRY_MAX; i++) {
        codec_offer_retry_result(&r, false, 0);
        codec_offer_retry_link_up(&r);
        CHECK(codec_offer_retry_may_request(&r));
    }
    /* The bound: after CODEC_OFFER_RETRY_MAX answers without a link in a row, none even with a link. */
    codec_offer_retry_result(&r, false, 0);
    codec_offer_retry_link_up(&r);
    CHECK(!codec_offer_retry_may_request(&r));
    /* A storm of answers cannot overflow the count. */
    for (unsigned i = 0; i < 300; i++) {
        codec_offer_retry_result(&r, false, 0);
    }
    codec_offer_retry_link_up(&r);
    CHECK(!codec_offer_retry_may_request(&r));
    /* New settings: asked afresh. */
    codec_offer_retry_reset(&r);
    CHECK(codec_offer_retry_may_request(&r));
    /* Refused on a running link: not a reason to wait (the rate is withdrawn instead). */
    codec_offer_retry_result(&r, false, 48000);
    CHECK(codec_offer_retry_may_request(&r));
}

/* The width offered: 24 for every link codec that carries it, AAC included. */
static void wanted_bits(void)
{
    CHECK_EQ(codec_offer_wanted_bits(24, true, false, CODEC_ID_SBC), 24u);    /* no link yet */
    CHECK_EQ(codec_offer_wanted_bits(24, true, true, CODEC_ID_AAC), 24u);
    CHECK_EQ(codec_offer_wanted_bits(24, true, true, CODEC_ID_LDAC), 24u);
    CHECK_EQ(codec_offer_wanted_bits(24, true, true, CODEC_ID_APTX_HD), 24u);
    CHECK_EQ(codec_offer_wanted_bits(24, true, true, CODEC_ID_APTX), 16u);
    CHECK_EQ(codec_offer_wanted_bits(24, true, true, CODEC_ID_SBC), 16u);
    CHECK_EQ(codec_offer_wanted_bits(16, true, true, CODEC_ID_AAC), 16u);    /* the stored setting */
    CHECK_EQ(codec_offer_wanted_bits(24, false, true, CODEC_ID_AAC), 16u);   /* preference without 24-bit codecs */
    CHECK_EQ(codec_offer_wanted_bits(24, false, false, CODEC_ID_SBC), 16u);
}

int main(void)
{
    wanted_bits();
    retry();
    expected_link();
    helpers();
    pipe_plan();
    link_target();
    table();
    fixed_cases();
    return check_result(codec_ops_of_id(CODEC_ID_LDAC) != NULL ? "codec.offer" : "codec.offer_noldac");
}
