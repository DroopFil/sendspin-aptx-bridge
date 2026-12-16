/*
 * codec.select / select_noldac / select_nohd: preference rankings (per
 * build), endpoint selection over probe states, and the configuration
 * asked for when a live link is switched to another codec.
 */

#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"
#include "codec_select.h"

#define L CODEC_ID_LDAC
#define H CODEC_ID_APTX_HD
#define A CODEC_ID_APTX

static void check_ranking(unsigned pref, unsigned rank, const codec_id_t *want, unsigned n_want)
{
    codec_id_t full_out[CODEC_ID_COUNT];
    codec_id_t out[CODEC_ID_COUNT];
    unsigned n = 0;
    /* Expected: `want` without what this build lacks. */
    for (unsigned i = 0; i < n_want; i++) {
        if (codec_ops_of_id(want[i]) != NULL) {
            full_out[n++] = want[i];
        }
    }
    unsigned got = codec_pref_ranking(pref, rank, out);
    CHECK_EQ(got, n);
    for (unsigned i = 0; i < n && i < got; i++) {
        if (out[i] != full_out[i]) {
            fprintf(stderr, "pref %u rank %u: entry %u is %d, expected %d\n", pref, rank, i, out[i], full_out[i]);
            check_failures++;
        }
    }
}

static void rankings(void)
{
    const codec_id_t aptx[] = { A }, hd[] = { H, A }, ldac[] = { L, H, A };
    const codec_id_t auto_off[] = { H, A }, auto_first[] = { L, H, A }, auto_after[] = { H, L, A };

    for (unsigned rank = 0; rank < 3; rank++) {
        check_ranking(CODEC_PREF_SBC, rank, NULL, 0);
        check_ranking(CODEC_PREF_APTX, rank, aptx, 1);
        check_ranking(CODEC_PREF_APTX_HD, rank, hd, 2);
        check_ranking(CODEC_PREF_LDAC, rank, ldac, 3);
    }
    check_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_OFF, auto_off, 2);
    check_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_FIRST, auto_first, 3);
    check_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_AFTER_APTX_HD, auto_after, 3);
    check_ranking(99, CODEC_AUTO_LDAC_FIRST, auto_first, 3);   /* unknown: auto */

    /* The ids of this build. */
    CHECK(codec_ops_of_id(CODEC_ID_SBC) == &codec_sbc_ops);
    CHECK(codec_ops_of_id(CODEC_ID_APTX) == &codec_aptx_ops);
    CHECK((codec_ops_of_id(CODEC_ID_APTX_HD) != NULL) == CODEC_APTX_HD_ENABLED);
    CHECK((codec_ops_of_id(CODEC_ID_LDAC) != NULL) == CODEC_LDAC_ENABLED);
    CHECK(codec_ops_of_id(CODEC_ID_COUNT) == NULL);
    /* Preference values are the stored ones (append only). */
    CHECK_EQ(CODEC_PREF_AUTO, 0);
    CHECK_EQ(CODEC_PREF_APTX, 1);
    CHECK_EQ(CODEC_PREF_SBC, 2);
    CHECK_EQ(CODEC_PREF_APTX_HD, 3);
    CHECK_EQ(CODEC_PREF_LDAC, 4);
}

static void expect(const char *what, const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps,
                   const codec_id_t *want, unsigned n_want, bool want_more)
{
    codec_id_t out[CODEC_ID_COUNT];
    bool more = !want_more;
    unsigned got = codec_select_endpoints(ranking, n, caps, 2, out, &more);
    bool ok = got == n_want && more == want_more;
    for (unsigned i = 0; ok && i < got; i++) {
        ok = out[i] == want[i];
    }
    if (!ok) {
        fprintf(stderr, "select_endpoints(%s): %u entries, more=%d\n", what, got, more);
        check_failures++;
    }
}

static void endpoints(void)
{
    const codec_id_t r3[] = { L, H, A };
    codec_peer_caps_t c;

    /* Nothing known: the best two, LDAC and aptX HD; aptX still to probe. */
    expect("unknown", r3, 3, NULL, (const codec_id_t[]){ L, H }, 2, true);
    memset(&c, 0, sizeof(c));
    expect("unknown, zero caps", r3, 3, &c, (const codec_id_t[]){ L, H }, 2, true);

    /* LDAC and aptX HD probed, the speaker has LDAC only: LDAC and aptX. */
    c.probed = CODEC_ID_BIT(L) | CODEC_ID_BIT(H);
    c.has = CODEC_ID_BIT(L);
    expect("ldac, no hd", r3, 3, &c, (const codec_id_t[]){ L, A }, 2, false);

    /* Has both: the best two; aptX unknown but not needed. */
    c.has = CODEC_ID_BIT(L) | CODEC_ID_BIT(H);
    expect("ldac and hd", r3, 3, &c, (const codec_id_t[]){ L, H }, 2, true);

    /* Neither: aptX alone. */
    c.has = 0;
    expect("neither", r3, 3, &c, (const codec_id_t[]){ A }, 1, false);

    /* Everything probed, nothing present: SBC only. */
    c.probed = CODEC_ID_BIT(L) | CODEC_ID_BIT(H) | CODEC_ID_BIT(A);
    expect("nothing", r3, 3, &c, NULL, 0, false);

    /* All known present: best two, nothing more to probe. */
    c.has = c.probed;
    expect("all", r3, 3, &c, (const codec_id_t[]){ L, H }, 2, false);

    /* aptX HD known absent, LDAC unknown: LDAC and aptX. */
    c.probed = CODEC_ID_BIT(H);
    c.has = 0;
    expect("hd absent", r3, 3, &c, (const codec_id_t[]){ L, A }, 2, false);

    /* Two codecs ranked: never more to probe. */
    const codec_id_t r2[] = { H, A };
    expect("two", r2, 2, NULL, (const codec_id_t[]){ H, A }, 2, false);
    expect("none ranked", r2, 0, NULL, NULL, 0, false);

    codec_id_t out[2];
    CHECK_EQ(codec_select_endpoints(r3, 3, NULL, 1, out, NULL), 1);
    CHECK_EQ(out[0], L);

    /* Known absent: probed and not present; nothing known or present is not absent. */
    {
        codec_peer_caps_t k;
        memset(&k, 0, sizeof(k));
        CHECK(!codec_peer_known_absent(NULL, L));
        CHECK(!codec_peer_known_absent(&k, L));            /* never probed */
        k.probed = CODEC_ID_BIT(L);
        CHECK(codec_peer_known_absent(&k, L));             /* probed, not there: no LDAC block held for it */
        CHECK(!codec_peer_known_absent(&k, H));
        k.has = CODEC_ID_BIT(L);
        CHECK(!codec_peer_known_absent(&k, L));
    }

#if CODEC_LDAC_ENABLED
    /* A speaker known from links with aptX HD, aptX and AAC endpoints: no
     * aptX of either kind, AAC present, LDAC never offered. Under "auto"
     * without LDAC every ranked codec is known absent and the link stays on
     * SBC; with LDAC in "auto" it is registered and probed. */
    codec_id_t ra[CODEC_ID_COUNT];
    c.probed = CODEC_ID_BIT(H) | CODEC_ID_BIT(A) | CODEC_ID_BIT(CODEC_ID_AAC);
    c.has = CODEC_ID_BIT(CODEC_ID_AAC);
    unsigned na = codec_pref_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_OFF, ra);
    expect("auto without ldac", ra, na, &c, NULL, 0, false);
    na = codec_pref_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_FIRST, ra);
    expect("auto with ldac", ra, na, &c, (const codec_id_t[]){ L }, 1, false);
    na = codec_pref_ranking(CODEC_PREF_AUTO, CODEC_AUTO_LDAC_AFTER_APTX_HD, ra);
    expect("auto, ldac after hd", ra, na, &c, (const codec_id_t[]){ L }, 1, false);
#endif
}

static void switch_cfg(void)
{
    esp_a2d_mcc_t cfg;

    /* aptX: the local capability. */
    CHECK(codec_switch_cfg(&codec_aptx_ops, 48000, NULL, &cfg));
    CHECK(memcmp(&cfg, codec_local_caps(&codec_aptx_ops, 48000), sizeof(cfg)) == 0);
    CHECK(codec_switch_cfg(&codec_aptx_ops, 44100, NULL, &cfg));
    CHECK(memcmp(&cfg, codec_local_caps(&codec_aptx_ops, 44100), sizeof(cfg)) == 0);
#if CODEC_APTX_HD_ENABLED
    CHECK(codec_switch_cfg(&codec_aptx_hd_ops, 48000, NULL, &cfg));
    CHECK(memcmp(&cfg, codec_local_caps(&codec_aptx_hd_ops, 48000), sizeof(cfg)) == 0);
#endif
    /* SBC: built by the caller. Bad arguments. */
    CHECK(!codec_switch_cfg(&codec_sbc_ops, 48000, NULL, &cfg));
    CHECK(!codec_switch_cfg(NULL, 48000, NULL, &cfg));
    CHECK(!codec_switch_cfg(&codec_aptx_ops, 48000, NULL, NULL));
    CHECK(!codec_switch_cfg(&codec_aptx_ops, 96000, NULL, &cfg));

#if CODEC_LDAC_ENABLED
    esp_a2d_mcc_t peer;
    const uint8_t all[2] = { 0x3F, 0x07 }, dual[2] = { 0x3C, 0x02 }, mono[2] = { 0x3C, 0x04 };
    codec_ldac_peer_mcc(all, &peer);
    CHECK(codec_ldac_is_ldac(&peer));
    CHECK(codec_switch_cfg(&codec_ldac_ops, 48000, &peer, &cfg));
    CHECK_EQ(cfg.cie.vendor_info.value[0], 0x10);
    CHECK_EQ(cfg.cie.vendor_info.value[1], 0x01);
    CHECK(codec_switch_cfg(&codec_ldac_ops, 44100, &peer, &cfg));
    CHECK_EQ(cfg.cie.vendor_info.value[0], 0x20);
    codec_ldac_peer_mcc(dual, &peer);
    CHECK(codec_switch_cfg(&codec_ldac_ops, 48000, &peer, &cfg));
    CHECK_EQ(cfg.cie.vendor_info.value[1], 0x02);
    CHECK(codec_vendor_cfg_in_caps(codec_local_caps(&codec_ldac_ops, 48000), &cfg));
    /* The local LDAC capability itself is not a configuration. */
    CHECK(!codec_vendor_cfg_in_caps(codec_local_caps(&codec_ldac_ops, 48000), codec_local_caps(&codec_ldac_ops, 48000)));
    /* Round trip of the stored octets. */
    CHECK_EQ(peer.cie.vendor_info.value_len, 2);
    CHECK_EQ(peer.cie.vendor_info.value[0], 0x3C);
    CHECK_EQ(peer.cie.vendor_info.value[1], 0x02);
    /* A peer without our rate. */
    const uint8_t no48[2] = { 0x20, 0x03 };
    codec_ldac_peer_mcc(no48, &peer);
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 48000, &peer, &cfg));
    CHECK(codec_switch_cfg(&codec_ldac_ops, 44100, &peer, &cfg));
    codec_ldac_peer_mcc(mono, &peer);
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 48000, &peer, &cfg));
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 48000, NULL, &cfg));
    /* aptX capability as the LDAC peer: no configuration. */
    CHECK(!codec_switch_cfg(&codec_ldac_ops, 48000, codec_aptx_ops.local_caps, &cfg));
#endif
}

#define BIT(id) CODEC_ID_BIT(id)

static void expect_target(const char *what, const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps,
                          uint8_t offered, codec_id_t current, uint8_t skip, uint8_t tried, codec_id_t want,
                          codec_id_t want_reconnect)
{
    codec_id_t rc = CODEC_ID_SBC;
    codec_id_t got = codec_link_target(ranking, n, caps, offered, current, skip, tried, &rc);
    if (got != want || rc != want_reconnect) {
        fprintf(stderr, "link_target(%s): %d (want %d), reconnect for %d (want %d)\n", what, got, want, rc,
                want_reconnect);
        check_failures++;
    }
}

/* Ranking of a preference in this build. */
static unsigned rank_of(unsigned pref, codec_id_t out[CODEC_ID_COUNT])
{
    return codec_pref_ranking(pref, CODEC_AUTO_LDAC_OFF, out);
}

/* Endpoints registered for a ranking and what is known, as an offered mask. */
static uint8_t offered_for(const codec_id_t *ranking, unsigned n, const codec_peer_caps_t *caps)
{
    codec_id_t out[CODEC_ID_COUNT];
    unsigned m = codec_select_endpoints(ranking, n, caps, 2, out, NULL);
    uint8_t mask = 0;
    for (unsigned i = 0; i < m; i++) {
        mask |= BIT(out[i]);
    }
    return mask;
}

/*
 * The probe as bt_source runs it, against speakers with different codec
 * sets: register, learn from the speaker's report, decide, reconnect with
 * the next selection. A known speaker connects without a probe.
 */
static void probe(void)
{
    codec_id_t r[CODEC_ID_COUNT];
    unsigned n = rank_of(CODEC_PREF_LDAC, r);
    codec_peer_caps_t c;
    const uint8_t no_ldac[2] = { 0, 0 };
    const bool hd = CODEC_APTX_HD_ENABLED, ldac = CODEC_LDAC_ENABLED;

    /* Speaker with aptX HD, aptX and SBC, preference ldac. */
    memset(&c, 0, sizeof(c));
    uint8_t off = offered_for(r, n, &c);
    uint8_t want_off = (uint8_t)((ldac ? BIT(L) : 0) | (hd ? BIT(H) : 0) | (ldac && hd ? 0 : BIT(A)));
    CHECK_EQ(off, want_off);
    /* It reports what it has of what was registered. */
    uint8_t has_hd_a = (uint8_t)(BIT(H) | BIT(A));
    CHECK(codec_peer_caps_note(&c, off, has_hd_a & off, no_ldac));
    CHECK(!codec_peer_caps_note(&c, off, has_hd_a & off, no_ldac));   /* nothing new */
    codec_id_t best = hd ? H : A;
    expect_target("hd speaker", r, n, &c, off, best, 0, 0, best, CODEC_ID_COUNT);
    /* Next connection: LDAC known absent, no probe. */
    off = offered_for(r, n, &c);
    CHECK_EQ(off, (uint8_t)((hd ? BIT(H) : 0) | BIT(A)));
    expect_target("hd speaker again", r, n, &c, off, best, 0, 0, best, CODEC_ID_COUNT);

    /* Speaker with aptX only: the first link lacks it, one probe reconnect. */
    memset(&c, 0, sizeof(c));
    off = offered_for(r, n, &c);
    codec_peer_caps_note(&c, off, BIT(A) & off, no_ldac);
    if (ldac && hd) {
        expect_target("aptx speaker", r, n, &c, off, CODEC_ID_SBC, 0, 0, CODEC_ID_SBC, A);
        off = offered_for(r, n, &c);
        CHECK_EQ(off, BIT(A));
        codec_peer_caps_note(&c, off, BIT(A), no_ldac);
    }
    expect_target("aptx speaker, probed", r, n, &c, off, A, 0, 0, A, CODEC_ID_COUNT);
    CHECK_EQ(c.probed & BIT(A), BIT(A));
    CHECK_EQ(c.has, BIT(A));

#if CODEC_LDAC_ENABLED
    /* Speaker with LDAC (stereo and dual channel at 44.1 and 48 kHz) and aptX HD. */
    const uint8_t lv[2] = { 0x30, 0x03 };
    memset(&c, 0, sizeof(c));
    off = offered_for(r, n, &c);
    CHECK(codec_peer_caps_note(&c, off, (uint8_t)(BIT(L) | BIT(H)), lv));
    CHECK_EQ(c.ldac_value[0], 0x30);
    CHECK_EQ(c.ldac_value[1], 0x03);
    expect_target("ldac speaker on aptX HD", r, n, &c, off, H, 0, 0, L, CODEC_ID_COUNT);
    expect_target("ldac speaker", r, n, &c, off, L, 0, 0, L, CODEC_ID_COUNT);
    /* The LDAC encoder failed on this link: the next codec. */
    expect_target("ldac failed", r, n, &c, off, L, BIT(L), 0, H, CODEC_ID_COUNT);
    /* A later link without LDAC in the report drops the octets. */
    CHECK(codec_peer_caps_note(&c, off, BIT(H), lv));
    CHECK_EQ(c.has & BIT(L), 0);
    CHECK_EQ(c.ldac_value[0], 0);

    /* Known to have LDAC, link opened without it (preference was aptxhd): reconnect once. */
    c.probed = BIT(L) | BIT(H);
    c.has = BIT(L) | BIT(H);
    expect_target("ldac not offered", r, n, &c, BIT(H) | BIT(A), H, 0, 0, H, L);
    expect_target("ldac not offered, tried", r, n, &c, BIT(H) | BIT(A), H, 0, BIT(L), H, CODEC_ID_COUNT);
#endif

    /* A connection without a report (the speaker connected and configured
     * by itself): nothing learned; the best unknown codec above the one in
     * use is reached by one reconnect, each codec once. */
    memset(&c, 0, sizeof(c));
    codec_id_t top = r[0];
    expect_target("no report", r, n, &c, offered_for(r, n, &c), CODEC_ID_SBC, 0, 0, CODEC_ID_SBC, top);
    uint8_t all_tried = 0;
    for (unsigned i = 0; i < n; i++) {
        all_tried |= BIT(r[i]);
    }
    expect_target("no report, all tried", r, n, &c, offered_for(r, n, &c), CODEC_ID_SBC, 0, all_tried,
                  CODEC_ID_SBC, CODEC_ID_COUNT);
    /* The speaker chose the best codec itself: kept, nothing to probe. */
    expect_target("no report, best", r, n, &c, offered_for(r, n, &c), top, 0, 0, top, CODEC_ID_COUNT);
    /* Known from an earlier link: a switch on this link, no reconnect. */
    if (hd) {
        const codec_id_t rh[] = { H, A };
        c.probed = BIT(H) | BIT(A);
        c.has = BIT(H) | BIT(A);
        expect_target("no report, known", rh, 2, &c, BIT(H) | BIT(A), CODEC_ID_SBC, 0, 0, H, CODEC_ID_COUNT);
    }

    /* Preference aptx, speaker without aptX: SBC, nothing to probe. */
    n = rank_of(CODEC_PREF_APTX, r);
    c.probed = BIT(A);
    c.has = 0;
    expect_target("aptx absent", r, n, &c, BIT(A), CODEC_ID_SBC, 0, 0, CODEC_ID_SBC, CODEC_ID_COUNT);
    /* Preference sbc: always SBC. */
    n = rank_of(CODEC_PREF_SBC, r);
    expect_target("sbc", r, n, NULL, 0, A, 0, 0, CODEC_ID_SBC, CODEC_ID_COUNT);
}

static void caps_record(void)
{
    const uint8_t addr[6] = { 1, 2, 3, 4, 5, 6 }, other[6] = { 1, 2, 3, 4, 5, 7 };
    uint8_t mask = codec_build_mask();
    CHECK_EQ(mask & (BIT(CODEC_ID_SBC) | BIT(A)), BIT(CODEC_ID_SBC) | BIT(A));
    CHECK_EQ((mask & BIT(H)) != 0, CODEC_APTX_HD_ENABLED);
    CHECK_EQ((mask & BIT(L)) != 0, CODEC_LDAC_ENABLED);

    codec_caps_record_t rec;
    codec_caps_record_init(&rec, addr, 48000);
    CHECK_EQ(rec.caps.probed, 0);
    CHECK_EQ(rec.caps.has, 0);
    CHECK(codec_caps_record_valid(&rec, addr, 48000));
    CHECK(!codec_caps_record_valid(&rec, other, 48000));
    CHECK(!codec_caps_record_valid(&rec, addr, 44100));
    rec.build_mask ^= BIT(L);   /* written by an image with another codec set */
    CHECK(!codec_caps_record_valid(&rec, addr, 48000));
    rec.build_mask ^= BIT(L);
    rec.version++;
    CHECK(!codec_caps_record_valid(&rec, addr, 48000));
}

/*
 * A negotiated configuration is streamed only at the base rate, or for LDAC
 * at a rate its endpoint lists: a configuration at a higher rate (a sink
 * that picks 96 kHz from a multi-rate endpoint) must not be refused just
 * because it is not the base rate, and nothing else may pass.
 */
static void rate_usable(void)
{
    esp_a2d_mcc_t sbc;
    memset(&sbc, 0, sizeof(sbc));
    sbc.type = ESP_A2D_MCT_SBC;
    sbc.cie.sbc_info.samp_freq = ESP_A2D_SBC_CIE_SF_48K;
    CHECK(codec_cfg_rate_usable(&sbc, 48000));
    CHECK(!codec_cfg_rate_usable(&sbc, 44100));
    CHECK(!codec_cfg_rate_usable(NULL, 48000));
    const esp_a2d_mcc_t *ax = codec_local_caps(&codec_aptx_ops, 44100);
    CHECK(codec_cfg_rate_usable(ax, 44100));
    CHECK(!codec_cfg_rate_usable(ax, 48000));
#if CODEC_LDAC_ENABLED
    esp_a2d_mcc_t peer, c96, c48, c44;
    const uint8_t all[2] = { 0x3C, 0x01 };
    codec_ldac_peer_mcc(all, &peer);
    codec_ldac_set_local_rates(0x3C, 48000);
    CHECK(codec_switch_cfg(&codec_ldac_ops, 96000, &peer, &c96));
    CHECK(codec_switch_cfg(&codec_ldac_ops, 48000, &peer, &c48));
    CHECK(codec_switch_cfg(&codec_ldac_ops, 44100, &peer, &c44));
    CHECK(codec_cfg_rate_usable(&c96, 48000));
    CHECK(codec_cfg_rate_usable(&c48, 48000));
    CHECK(codec_cfg_rate_usable(&c44, 48000));
    CHECK(codec_cfg_rate_usable(&c96, 44100));
    /* The endpoint at the base rate decides: 48 and 96 kHz listed only at 48 kHz. */
    codec_ldac_set_local_rates(0x14, 48000);
    CHECK(codec_cfg_rate_usable(&c96, 48000));
    CHECK(!codec_cfg_rate_usable(&c44, 48000));
    CHECK(!codec_cfg_rate_usable(&c96, 44100));
    CHECK(codec_cfg_rate_usable(&c44, 44100));
    /* Single-rate endpoints (no local rates above the base): the base rate only. */
    codec_ldac_set_local_rates(0, 0);
    CHECK(!codec_cfg_rate_usable(&c96, 48000));
    CHECK(codec_cfg_rate_usable(&c48, 48000));
    CHECK(!codec_cfg_rate_usable(&c44, 48000));
#endif
}

/* Argument: pref_ranking, select_endpoints, switch_cfg, probe, caps_record or rate_usable (the part to run); none: all. */
int main(int argc, char **argv)
{
    const char *part = argc > 1 ? argv[1] : "";
    bool all = part[0] == '\0';
    if (all || strcmp(part, "pref_ranking") == 0) {
        rankings();
    }
    if (all || strcmp(part, "select_endpoints") == 0) {
        endpoints();
    }
    if (all || strcmp(part, "switch_cfg") == 0) {
        switch_cfg();
    }
    if (all || strcmp(part, "probe") == 0) {
        probe();
    }
    if (all || strcmp(part, "caps_record") == 0) {
        caps_record();
    }
    if (all || strcmp(part, "rate_usable") == 0) {
        rate_usable();
    }
    printf("build: aptX HD %s, LDAC %s\n", CODEC_APTX_HD_ENABLED ? "on" : "off", CODEC_LDAC_ENABLED ? "on" : "off");
    return check_result(all ? "codec.select" : part);
}
