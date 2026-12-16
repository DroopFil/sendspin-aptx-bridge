/*
 * codec.aac_bitrate_rule and codec.aac_plan: the AAC bit rate rule
 * (codec_aac_rate_choose()) against a table of links, MTUs, sink rates and
 * settings with the reason of each row; and the packet arithmetic (largest access unit for an
 * MTU, header length) for every MTU from 48 to 1691.
 *
 *   test_codec_aac_rate rule | plan
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "codec_aac_rate.h"

/* The stack's audio MTU for an L2CAP MTU: less the RTP header (12) and the
 * stack's reserve octet (btc_av.c, BTC_AV_AUDIO_MTU_RESERVE). */
static uint16_t audio_mtu(uint16_t l2cap_mtu)
{
    return (uint16_t)(l2cap_mtu - 12u - 1u);
}

static const codec_aac_link_t LINK_3M = { .known = true, .peer_edr3 = true, .peer_edr_5slot = true, .max_bb = 0 };
static const codec_aac_link_t LINK_2M = { .known = true, .peer_edr3 = false, .peer_edr_5slot = true, .max_bb = 0 };
static const codec_aac_link_t LINK_NO5 = { .known = true, .peer_edr3 = true, .peer_edr_5slot = false, .max_bb = 0 };
static const codec_aac_link_t LINK_TYPES = { .known = true, .peer_edr3 = true, .peer_edr_5slot = true, .max_bb = 679 };
static const codec_aac_link_t LINK_DH3 = { .known = true, .peer_edr3 = true, .peer_edr_5slot = true, .max_bb = 367 };
static const codec_aac_link_t LINK_UNKNOWN = { .known = false };

typedef struct {
    const char *what;
    uint32_t wanted, sink;
    uint16_t l2cap_mtu;
    uint32_t rate;
    const codec_aac_link_t *link;
    codec_aac_carrier_t carrier;
    bool ok;
    uint32_t avg, peak;
    uint16_t au;
    codec_aac_carrier_t used;
    codec_aac_rate_reason_t why;
} row_t;

#define C3 CODEC_AAC_CARRIER_3DH5
#define C2 CODEC_AAC_CARRIER_2DH5

static const row_t rows[] = {
    /* The rule for auto at each carrier, MTU and sink limit (the 1017 row: see below) */
    { "3-DH5, full MTU, 48 kHz", 0, 0, 1018, 48000, &LINK_3M, 0, true, 320000, 372000, 992, C3, CODEC_AAC_RATE_R_OK },
    { "3-DH5, full MTU, 44.1 kHz", 0, 0, 1018, 44100, &LINK_3M, 0, true, 320000, 341775, 992, C3, CODEC_AAC_RATE_R_OK },
    { "3-DH5, MTU 895, 48 kHz", 0, 0, 895, 48000, &LINK_3M, 0, true, 310000, 325875, 869, C3, CODEC_AAC_RATE_R_MTU },
    { "3-DH5, MTU 895, 44.1 kHz", 0, 0, 895, 44100, &LINK_3M, 0, true, 285000, 299397, 869, C3, CODEC_AAC_RATE_R_MTU },
    { "3-DH5, sink 256000, 48 kHz", 0, 256000, 1018, 48000, &LINK_3M, 0, true, 256000, 372000, 992, C3, CODEC_AAC_RATE_R_SINK },
    { "3-DH5, sink 256000, 44.1 kHz", 0, 256000, 1018, 44100, &LINK_3M, 0, true, 256000, 341775, 992, C3, CODEC_AAC_RATE_R_SINK },
    { "no 3 Mbit/s, 48 kHz", 0, 0, 1018, 48000, &LINK_2M, 0, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_NO_EDR3 },
    { "no 3 Mbit/s, 44.1 kHz", 0, 0, 1018, 44100, &LINK_2M, 0, true, 213000, 224289, 651, C2, CODEC_AAC_RATE_R_NO_EDR3 },
    { "MTU 672, 48 kHz", 0, 0, 672, 48000, &LINK_3M, 0, true, 231000, 242625, 647, C3, CODEC_AAC_RATE_R_MTU },
    { "MTU 672, 44.1 kHz", 0, 0, 672, 44100, &LINK_3M, 0, true, 212000, 222911, 647, C3, CODEC_AAC_RATE_R_MTU },
    /* An L2CAP MTU of 1017 leaves an
     * audio MTU of 1004, one octet short of 992 + 13; 1018 is the least
     * MTU for a full 3-DH5 unit. */
    { "MTU 1017, 48 kHz", 0, 0, 1017, 48000, &LINK_3M, 0, true, 320000, 371625, 991, C3, CODEC_AAC_RATE_R_OK },
    { "MTU 1017, 44.1 kHz", 0, 0, 1017, 44100, &LINK_3M, 0, true, 320000, 341430, 991, C3, CODEC_AAC_RATE_R_OK },
    /* The least MTU that gives the rule its room at 320 kbit/s, and one below */
    { "MTU 922, 48 kHz", 0, 0, 922, 48000, &LINK_3M, 0, true, 320000, 336000, 896, C3, CODEC_AAC_RATE_R_OK },
    { "MTU 921, 48 kHz", 0, 0, 921, 48000, &LINK_3M, 0, true, 319000, 335625, 895, C3, CODEC_AAC_RATE_R_MTU },
    { "MTU 1002, 44.1 kHz", 0, 0, 1002, 44100, &LINK_3M, 0, true, 320000, 336262, 976, C3, CODEC_AAC_RATE_R_OK },
    { "MTU 1001, 44.1 kHz", 0, 0, 1001, 44100, &LINK_3M, 0, true, 319000, 335917, 975, C3, CODEC_AAC_RATE_R_MTU },
    /* other carriers and reasons */
    { "features unknown", 0, 0, 1018, 48000, &LINK_UNKNOWN, 0, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_FEAT },
    { "no link facts", 0, 0, 1018, 48000, NULL, 0, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_FEAT },
    { "no 5-slot EDR", 0, 0, 1018, 48000, &LINK_NO5, 0, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_NO_5SLOT },
    { "packet types to 2-DH5", 0, 0, 1018, 48000, &LINK_TYPES, 0, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_TYPES },
    { "packet types to 3-DH3", 0, 0, 1018, 48000, &LINK_DH3, 0, true, 121000, 127500, 340, C2, CODEC_AAC_RATE_R_TYPES },
    /* settings */
    { "setting 256", 256000, 0, 1018, 48000, &LINK_3M, 0, true, 256000, 372000, 992, C3, CODEC_AAC_RATE_R_SET },
    { "setting 256, sink 192000", 256000, 192000, 1018, 48000, &LINK_3M, 0, true, 192000, 372000, 992, C3, CODEC_AAC_RATE_R_SINK },
    { "setting 256 on 2-DH5", 256000, 0, 1018, 48000, &LINK_2M, 0, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_NO_EDR3 },
    { "setting 200 on 2-DH5", 200000, 0, 1018, 48000, &LINK_2M, 0, true, 200000, 244125, 651, C2, CODEC_AAC_RATE_R_SET },
    { "setting 320 is auto", 320000, 0, 1018, 48000, &LINK_3M, 0, true, 320000, 372000, 992, C3, CODEC_AAC_RATE_R_OK },
    { "sink 0 is no limit", 0, 0, 1018, 48000, &LINK_3M, 0, true, 320000, 372000, 992, C3, CODEC_AAC_RATE_R_OK },
    { "sink above ours", 0, 400000, 1018, 48000, &LINK_3M, 0, true, 320000, 372000, 992, C3, CODEC_AAC_RATE_R_OK },
    { "sink 64000 accepted", 0, 64000, 1018, 48000, &LINK_3M, 0, true, 64000, 372000, 992, C3, CODEC_AAC_RATE_R_SINK },
    { "sink 128000", 0, 128000, 1018, 48000, &LINK_3M, 0, true, 128000, 372000, 992, C3, CODEC_AAC_RATE_R_SINK },
    /* carrier fixed by the diagnostic setting */
    { "pkt 2dh5 on a 3-DH5 link", 0, 0, 1018, 48000, &LINK_3M, C2, true, 232000, 244125, 651, C2, CODEC_AAC_RATE_R_CARRIER },
    { "pkt 3dh5 on a 2 Mbit/s link", 0, 0, 1018, 48000, &LINK_2M, C3, true, 320000, 372000, 992, C3, CODEC_AAC_RATE_R_OK },
    { "pkt any, MTU 1691: format limit", 0, 0, 1691, 48000, &LINK_3M, CODEC_AAC_CARRIER_ANY, true, 320000, 576000, 1536, CODEC_AAC_CARRIER_ANY, CODEC_AAC_RATE_R_OK },
    { "pkt any, MTU 895", 0, 0, 895, 48000, &LINK_2M, CODEC_AAC_CARRIER_ANY, true, 310000, 325875, 869, CODEC_AAC_CARRIER_ANY, CODEC_AAC_RATE_R_MTU },
    /* too small for AAC */
    { "MTU 290", 0, 0, 290, 48000, &LINK_3M, 0, false, 95000, 99750, 266, C3, CODEC_AAC_RATE_R_MTU },
    { "MTU 300", 0, 0, 300, 48000, &LINK_3M, 0, true, 98000, 103500, 276, C3, CODEC_AAC_RATE_R_MTU },
};

static int test_rule(void)
{
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const row_t *r = &rows[i];
        codec_aac_rate_t o;
        memset(&o, 0xA5, sizeof(o));
        bool ok = codec_aac_rate_choose(r->wanted, r->sink, audio_mtu(r->l2cap_mtu), r->rate, r->link, r->carrier, &o);
        int bad = ok != r->ok || o.avg_bps != r->avg || o.peak_bps != r->peak || o.au_max != r->au ||
                  o.carrier != r->used || o.why != r->why;
        printf("%-30s abr=%u/%u/%s/%s au %u%s\n", r->what, o.avg_bps / 1000, o.peak_bps / 1000,
               o.carrier == C3 ? "3dh5" : o.carrier == C2 ? "2dh5" : "any", codec_aac_rate_reason_name(o.why), o.au_max,
               bad ? "   <-- expected different" : "");
        if (bad) {
            printf("    expected ok=%d avg %u peak %u au %u carrier %d why %s\n", r->ok, r->avg, r->peak, r->au, r->used,
                   codec_aac_rate_reason_name(r->why));
        }
        CHECK(!bad);
        /* Every unit with its headers fits the MTU, and on the auto
         * carriers one baseband packet. */
        CHECK(o.au_max + codec_aac_latm_hdr_len(o.au_max) <= audio_mtu(r->l2cap_mtu));
        if (o.carrier == C3 || o.carrier == C2) {
            uint32_t bb = o.carrier == C3 ? CODEC_AAC_BB_3DH5 : CODEC_AAC_BB_2DH5;
            if (r->link != NULL && r->link->max_bb != 0 && r->link->max_bb < bb && r->carrier == 0) {
                bb = r->link->max_bb;
            }
            CHECK(o.au_max + codec_aac_latm_hdr_len(o.au_max) + CODEC_AAC_PKT_OVERHEAD <= bb);
        }
        /* Room above the mean: the rule's 5 %. */
        CHECK((uint64_t)o.avg_bps * CODEC_AAC_ROOM_PERMILLE <= (uint64_t)o.peak_bps * 1000u || o.why == CODEC_AAC_RATE_R_SINK ||
              o.why == CODEC_AAC_RATE_R_SET || o.why == CODEC_AAC_RATE_R_OK);
    }
    return check_result("codec.aac_bitrate_rule");
}

static int test_plan(void)
{
    /* Header length at the boundaries where payloadLengthInfo grows. */
    static const struct { size_t au, hdr; } h[] = {
        { 1, 10 }, { 254, 10 }, { 255, 11 }, { 509, 11 }, { 510, 12 }, { 764, 12 }, { 765, 13 }, { 992, 13 },
        { 1019, 13 }, { 1020, 14 }, { 1536, 16 },
    };
    for (size_t i = 0; i < sizeof(h) / sizeof(h[0]); i++) {
        CHECK_EQ(codec_aac_latm_hdr_len(h[i].au), h[i].hdr);
    }
    /* For every audio MTU: the unit fits, and one octet more does not. */
    unsigned steps = 0;
    for (uint32_t m = 48; m <= 1691; m++) {
        uint16_t l = codec_aac_au_max(m);
        CHECK(l > 0);
        CHECK(l + codec_aac_latm_hdr_len(l) <= m);
        CHECK(l + 1u + codec_aac_latm_hdr_len(l + 1u) > m);
        if (m > 48 && codec_aac_au_max(m) == codec_aac_au_max(m - 1)) {
            steps++;   /* an MTU where the header grew by an octet */
        }
    }
    CHECK_EQ(codec_aac_au_max(10), 0);
    CHECK_EQ(codec_aac_au_max(11), 1);
    /* The carriers' largest units. */
    CHECK_EQ(codec_aac_au_max(CODEC_AAC_BB_3DH5 - CODEC_AAC_PKT_OVERHEAD), 992);
    CHECK_EQ(codec_aac_au_max(CODEC_AAC_BB_2DH5 - CODEC_AAC_PKT_OVERHEAD), 651);
    /* The ceiling as a rate gives back the unit: FAAC turns peak_bit_rate
     * into peak * 1024 / rate bits per frame (rounded down), and a frame
     * of that many bits takes exactly the unit's octets, never more. */
    for (uint32_t rate = 44100; rate <= 48000; rate += 3900) {
        for (uint32_t l = 100; l <= 1536; l++) {
            uint64_t peak = (uint64_t)l * 8u * rate / 1024u;
            uint64_t bits = peak * 1024u / rate;
            CHECK_EQ((bits + 7u) / 8u, l);
        }
    }
    printf("header grew at %u MTUs between 48 and 1691\n", steps);
    return check_result("codec.aac_plan");
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s rule|plan\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "rule") == 0) {
        return test_rule();
    }
    if (strcmp(argv[1], "plan") == 0) {
        return test_plan();
    }
    return 2;
}
