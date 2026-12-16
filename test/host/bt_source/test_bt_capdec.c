/*
 * Host tests of the capability probe's pure part (bt_capdec.c): text of
 * raw codec elements, usability at a rate, the codec choice, endpoint
 * sets, identity profiles and the sweep plan.
 */

#include <stdio.h>
#include <string.h>

#include "bt_capdec.h"
#include "check.h"

#define ALL (CAPDEC_BIT(CAPDEC_SBC) | CAPDEC_BIT(CAPDEC_APTX) | CAPDEC_BIT(CAPDEC_APTX_HD) | \
             CAPDEC_BIT(CAPDEC_LDAC) | CAPDEC_BIT(CAPDEC_AAC))

/* Elements as the stack keeps them: LOSC, media type << 4, codec type, element. */
static const uint8_t SBC[] = { 6, 0x00, 0x00, 0x3F, 0xFF, 2, 53 };
static const uint8_t AAC[] = { 8, 0x00, 0x02, 0x80, 0x01, 0x8C, 0x84, 0xE2, 0x00 };
static const uint8_t AAC_M4[] = { 8, 0x00, 0x02, 0x40, 0x01, 0x80, 0x00, 0x00, 0x00 };
static const uint8_t APTX[] = { 9, 0x00, 0xFF, 0x4F, 0, 0, 0, 0x01, 0x00, 0x32 };
static const uint8_t APTX_HD[] = { 13, 0x00, 0xFF, 0xD7, 0, 0, 0, 0x24, 0x00, 0x32, 0, 0, 0, 0 };
static const uint8_t LDAC[] = { 10, 0x00, 0xFF, 0x2D, 0x01, 0, 0, 0xAA, 0x00, 0x3C, 0x07 };
static const uint8_t OTHER_VND[] = { 9, 0x00, 0xFF, 0x34, 0x12, 0, 0, 0x78, 0x56, 0x01 };
static const uint8_t CUT[] = { 0, 0x00, 0xFF, 0xD7, 0, 0, 0, 0xAD, 0x00 };

static bool has(const char *s, const char *part)
{
    if (strstr(s, part) == NULL) {
        fprintf(stderr, "  \"%s\" lacks \"%s\"\n", s, part);
        return false;
    }
    return true;
}

static void test_kinds(void)
{
    CHECK_EQ(capdec_kind(SBC, sizeof(SBC)), CAPDEC_SBC);
    CHECK_EQ(capdec_kind(AAC, sizeof(AAC)), CAPDEC_AAC);
    CHECK_EQ(capdec_kind(APTX, sizeof(APTX)), CAPDEC_APTX);
    CHECK_EQ(capdec_kind(APTX_HD, sizeof(APTX_HD)), CAPDEC_APTX_HD);
    CHECK_EQ(capdec_kind(LDAC, sizeof(LDAC)), CAPDEC_LDAC);
    CHECK_EQ(capdec_kind(OTHER_VND, sizeof(OTHER_VND)), CAPDEC_VENDOR);
    CHECK_EQ(capdec_kind(CUT, sizeof(CUT)), CAPDEC_BAD);
    CHECK_EQ(capdec_kind(SBC, 3), CAPDEC_BAD);   /* fewer octets than the LOSC claims */
    CHECK_EQ(capdec_kind(NULL, 0), CAPDEC_BAD);
}

static void test_sbc_text(void)
{
    char t[200];
    capdec_codec_text(SBC, sizeof(SBC), t, sizeof(t));
    CHECK(has(t, "SBC rates 44100,48000 "));
    CHECK(has(t, "ch mono,dual,stereo,joint"));
    CHECK(has(t, "blocks 4,8,12,16 subbands 4,8 alloc snr,loudness bitpool 2..53"));
    capdec_hex(SBC, sizeof(SBC), t, sizeof(t));
    CHECK(strcmp(t, "06 00 00 3F FF 02 35") == 0);
}

static void test_aac_text(void)
{
    char t[200];
    capdec_codec_text(AAC, sizeof(AAC), t, sizeof(t));
    CHECK(has(t, "AAC objects MPEG-2 LC rates 44100,48000 channels 1,2 vbr yes bitrate 320000"));
    capdec_codec_text(AAC_M4, sizeof(AAC_M4), t, sizeof(t));
    CHECK(has(t, "objects MPEG-4 LC rates 44100,48000 channels - vbr no bitrate 0 (not given)"));
}

static void test_vendor_text(void)
{
    char t[200];
    capdec_codec_text(APTX, sizeof(APTX), t, sizeof(t));
    CHECK(has(t, "aptX vendor 0x0000004F codec 0x0001 rates 44100,48000 ch stereo value 32"));
    capdec_codec_text(APTX_HD, sizeof(APTX_HD), t, sizeof(t));
    CHECK(has(t, "aptX HD vendor 0x000000D7 codec 0x0024"));
    capdec_codec_text(LDAC, sizeof(LDAC), t, sizeof(t));
    CHECK(has(t, "LDAC vendor 0x0000012D codec 0x00AA rates 44100,48000,88200,96000 ch mono,dual,stereo"));
    capdec_codec_text(OTHER_VND, sizeof(OTHER_VND), t, sizeof(t));
    CHECK(has(t, "vendor vendor 0x00001234 codec 0x5678 value 01"));
    capdec_codec_text(CUT, sizeof(CUT), t, sizeof(t));
    CHECK(has(t, "cut"));
    capdec_hex(CUT, sizeof(CUT), t, sizeof(t));
    CHECK(strcmp(t, "00 00 FF D7 00 00 00 AD 00") == 0);   /* every octet kept is shown */
    /* small output buffers stay terminated */
    char s[8];
    capdec_codec_text(LDAC, sizeof(LDAC), s, sizeof(s));
    CHECK_EQ(strlen(s), 7);
}

static void test_protect_psc(void)
{
    char t[100];
    static const uint8_t scms[] = { 2, 0x02, 0x00 };
    capdec_protect_text(scms, sizeof(scms), 1, t, sizeof(t));
    CHECK(has(t, "SCMS-T (type 0x0002, 1 element)"));
    capdec_protect_text(scms, sizeof(scms), 0, t, sizeof(t));
    CHECK(strcmp(t, "none") == 0);
    capdec_psc_text((1u << 1) | (1u << 8), t, sizeof(t));
    CHECK(strcmp(t, "transport,delay-reporting") == 0);
    capdec_psc_text(0, t, sizeof(t));
    CHECK(strcmp(t, "-") == 0);
}

static void test_rate_ok(void)
{
    CHECK(capdec_rate_ok(SBC, sizeof(SBC), 44100));
    CHECK(capdec_rate_ok(SBC, sizeof(SBC), 48000));
    CHECK(!capdec_rate_ok(SBC, sizeof(SBC), 96000));
    CHECK(capdec_rate_ok(AAC, sizeof(AAC), 48000));
    CHECK(!capdec_rate_ok(AAC_M4, sizeof(AAC_M4), 48000));   /* MPEG-4 LC only, no channels */
    CHECK(capdec_rate_ok(APTX, sizeof(APTX), 44100));
    CHECK(!capdec_rate_ok(APTX, sizeof(APTX), 96000));
    CHECK(capdec_rate_ok(LDAC, sizeof(LDAC), 96000));
    CHECK(!capdec_rate_ok(OTHER_VND, sizeof(OTHER_VND), 48000));
    CHECK(!capdec_rate_ok(CUT, sizeof(CUT), 48000));
}

static void test_choose(void)
{
    const uint8_t rank[] = { CAPDEC_AAC, CAPDEC_LDAC, CAPDEC_APTX_HD, CAPDEC_APTX };
    uint8_t offered = CAPDEC_BIT(CAPDEC_AAC) | CAPDEC_BIT(CAPDEC_SBC);
    CHECK_EQ(capdec_choose(rank, 4, offered, CAPDEC_BIT(CAPDEC_AAC) | CAPDEC_BIT(CAPDEC_SBC)), CAPDEC_AAC);
    CHECK_EQ(capdec_choose(rank, 4, offered, CAPDEC_BIT(CAPDEC_SBC)), CAPDEC_SBC);
    /* listed but not offered does not count */
    CHECK_EQ(capdec_choose(rank, 4, offered, CAPDEC_BIT(CAPDEC_LDAC)), CAPDEC_SBC);
    CHECK_EQ(capdec_choose(rank, 4, ALL, CAPDEC_BIT(CAPDEC_APTX) | CAPDEC_BIT(CAPDEC_LDAC)), CAPDEC_LDAC);
}

static void test_sets(void)
{
    uint8_t s[CAPDEC_SLOTS];
    char t[40];
    CHECK(capdec_set_parse("aac", ALL, s));
    capdec_set_text(s, t, sizeof(t));
    CHECK(strcmp(t, "aac,sbc,sbc") == 0);
    CHECK(capdec_set_parse("sbc,aac,aptx", ALL, s));
    capdec_set_text(s, t, sizeof(t));
    CHECK(strcmp(t, "sbc,aac,aptx") == 0);
    CHECK(capdec_set_parse("aac,ldac,aptxhd", ALL, s));   /* SBC is mandatory: on the last slot */
    capdec_set_text(s, t, sizeof(t));
    CHECK(strcmp(t, "aac,ldac,sbc") == 0);
    CHECK(!capdec_set_parse("aac,sbc,sbc,sbc", ALL, s));
    CHECK(!capdec_set_parse("aac,", ALL, s));
    CHECK(!capdec_set_parse("mp3", ALL, s));
    CHECK(!capdec_set_parse("", ALL, s));
    CHECK(!capdec_set_parse("ldac", ALL & ~CAPDEC_BIT(CAPDEC_LDAC), s));
}

static void test_ident(void)
{
    capdec_ident_t id;
    char t[200];
    CHECK(capdec_ident_preset("default", ALL, &id));
    CHECK_EQ(id.cod, CAPDEC_COD_BRIDGE);
    CHECK(!id.di);
    CHECK(!id.has_order);
    CHECK(capdec_ident_preset("android", ALL, &id));
    CHECK_EQ(id.cod, 0x5A020C);
    CHECK_EQ((id.cod >> 8) & 0x1f, 2);      /* major: phone */
    CHECK_EQ((id.cod >> 2) & 0x3f, 3);      /* minor: smartphone */
    capdec_set_text(id.order, t, sizeof(t));
    CHECK(strcmp(t, "sbc,aac,aptx") == 0);
    CHECK(capdec_ident_preset("ios", ALL, &id));
    CHECK(id.cod & (1u << 21));             /* audio service */
    capdec_set_text(id.order, t, sizeof(t));
    CHECK(strcmp(t, "aac,sbc,sbc") == 0);
    CHECK(capdec_ident_preset("android", CAPDEC_BIT(CAPDEC_SBC) | CAPDEC_BIT(CAPDEC_APTX), &id));
    capdec_set_text(id.order, t, sizeof(t));
    CHECK(strcmp(t, "sbc,aptx,sbc") == 0);  /* without AAC */
    CHECK(!capdec_ident_preset("phone", ALL, &id));

    CHECK(capdec_ident_preset("ios", ALL, &id));
    CHECK(capdec_ident_set(&id, "cod=0x5a020c", ALL));
    CHECK(capdec_ident_set(&id, "name=Test phone", ALL));
    CHECK(capdec_ident_set(&id, "eir=name,txpwr", ALL));
    CHECK(capdec_ident_set(&id, "flags=0x06", ALL));
    CHECK(capdec_ident_set(&id, "di=1:0x1234:7:0x0200", ALL));
    CHECK(capdec_ident_set(&id, "order=ldac,aac", ALL));
    CHECK_EQ(id.profile, CAPDEC_ID_CUSTOM);
    capdec_ident_text(&id, t, sizeof(t));
    CHECK(has(t, "custom name=\"Test phone\" cod=0x5A020C eir=name,txpwr flags=0x06 "
                 "di=0x0001:0x1234:0x0007:0x0200 order=ldac,aac,sbc"));
    capdec_ident_t keep = id;
    CHECK(!capdec_ident_set(&id, "cod=0x1000000", ALL));
    CHECK(!capdec_ident_set(&id, "di=1:2:3", ALL));
    CHECK(!capdec_ident_set(&id, "di=1:2:3:4:5", ALL));
    CHECK(!capdec_ident_set(&id, "eir=name,bogus", ALL));
    CHECK(!capdec_ident_set(&id, "color=red", ALL));
    CHECK(!capdec_ident_set(&id, "name", ALL));
    CHECK(memcmp(&keep, &id, sizeof(id)) == 0);   /* a refused value changes nothing */
    CHECK(capdec_ident_set(&id, "di=none", ALL));
    CHECK(!id.di);
    CHECK(capdec_ident_set(&id, "order=default", ALL));
    CHECK(!id.has_order);
}

static void test_plan(void)
{
    capdec_pass_t p[40];
    unsigned n = capdec_plan(ALL, p, 40);
    CHECK_EQ(n, 3 * 2 * 4 + 2);
    uint8_t seen = 0;
    unsigned aac_first = 0, ldac_hi = 0;
    for (unsigned i = 0; i < n; i++) {
        bool sbc = false;
        for (unsigned k = 0; k < CAPDEC_SLOTS; k++) {
            seen |= CAPDEC_BIT(p[i].set[k]);
            sbc = sbc || p[i].set[k] == CAPDEC_SBC;
        }
        CHECK(sbc);
        aac_first += p[i].set[0] == CAPDEC_AAC;
        if (p[i].rate_hz > 48000) {
            CHECK_EQ(p[i].set[0], CAPDEC_LDAC);
            ldac_hi++;
        }
    }
    CHECK_EQ(seen, ALL);       /* every codec of the build registered in at least one pass */
    CHECK(aac_first >= 6);     /* AAC first at every identity and rate */
    CHECK_EQ(ldac_hi, 2);
    CHECK_EQ(p[0].ident, CAPDEC_ID_DEFAULT);
    CHECK_EQ(p[n - 3].ident, CAPDEC_ID_IOS);

    /* A build without LDAC and aptX HD: no duplicate sets, no high rates. */
    uint8_t small = CAPDEC_BIT(CAPDEC_SBC) | CAPDEC_BIT(CAPDEC_APTX) | CAPDEC_BIT(CAPDEC_AAC);
    n = capdec_plan(small, p, 40);
    for (unsigned i = 0; i < n; i++) {
        CHECK(p[i].rate_hz <= 48000);
        for (unsigned j = 0; j < i; j++) {
            CHECK(!(p[j].ident == p[i].ident && p[j].rate_hz == p[i].rate_hz &&
                    memcmp(p[j].set, p[i].set, CAPDEC_SLOTS) == 0));
        }
    }
    CHECK_EQ(capdec_plan(ALL, p, 5), 5);   /* bounded by max */
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        { "kinds", test_kinds },     { "sbc_text", test_sbc_text },       { "aac_text", test_aac_text },
        { "vendor_text", test_vendor_text }, { "protect_psc", test_protect_psc }, { "rate_ok", test_rate_ok },
        { "choose", test_choose },   { "sets", test_sets },               { "ident", test_ident },
        { "plan", test_plan },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            return check_result(tests[i].name);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
