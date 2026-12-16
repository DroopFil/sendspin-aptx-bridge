/*
 * codec.packet_plan_ldac: LDAC packet plans per payload limit, link
 * ceiling, frames per packet of every level, buffer bounds, and pacing
 * that stays exact over a sequence of level changes, at the four rates
 * (frames of 256 PCM frames at 88.2 and 96 kHz: the same packet intervals
 * as at 44.1 and 48 kHz); the choice of the packet size per level from the
 * payload limit and the link's facts, and its diagnostic override.
 */

#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"

static const unsigned OCTETS[CODEC_LDAC_LEVELS] = { 330, 220, 164, 132, 110 };
static const uint32_t RATES[4] = { 44100, 48000, 88200, 96000 };

/* PCM frames per LDAC frame. */
static unsigned fs_of(uint32_t rate)
{
    return rate > 48000 ? 256 : 128;
}

static codec_enc_t *open_ldac(uint32_t rate)
{
    esp_a2d_mcc_t cfg;
    codec_enc_t *enc = NULL;
    const uint8_t sf = rate == 44100 ? CODEC_LDAC_SF_44100 : rate == 48000 ? CODEC_LDAC_SF_48000
                     : rate == 88200 ? CODEC_LDAC_SF_88200 : CODEC_LDAC_SF_96000;
    const uint8_t value[2] = { sf, CODEC_LDAC_CH_STEREO };
    codec_ldac_peer_mcc(value, &cfg);
    CHECK_EQ(codec_cfg_rate(&cfg), rate);
    CHECK_EQ(codec_ldac_ops.open(&cfg, &enc), ESP_OK);
    return enc;
}

/*
 * Plan for payload_max with every wanted level: expected ceiling and frames
 * per packet of each level (0: not usable).
 */
static void check_plans(uint32_t rate, uint16_t payload_max, unsigned ceiling, const unsigned fpp[CODEC_LDAC_LEVELS])
{
    codec_enc_t *enc = open_ldac(rate);
    if (enc == NULL) {
        return;
    }
    const unsigned fs = fs_of(rate);
    /* No plan yet: no packet of any level. */
    CHECK(!codec_ldac_level_packet(enc, CODEC_LDAC_LEVEL_MQ, NULL, NULL));
    unsigned max_frames = 0, max_payload = 0;
    for (unsigned l = ceiling; l < CODEC_LDAC_LEVELS; l++) {
        CHECK(fpp[l] >= CODEC_LDAC_FPP_MIN && fpp[l] <= CODEC_LDAC_FPP_MAX);
        if (fpp[l] * fs > max_frames) max_frames = fpp[l] * fs;
        if (1 + fpp[l] * OCTETS[l] > max_payload) max_payload = 1 + fpp[l] * OCTETS[l];
    }
    for (unsigned want = 0; want < CODEC_LDAC_LEVELS; want++) {
        codec_plan_t plan;
        codec_ldac_ops.set_level(enc, want);
        CHECK_EQ(codec_ldac_ops.packet_plan(enc, payload_max, &plan), ESP_OK);
        CHECK_EQ(codec_ldac_link_ceiling(enc), ceiling);
        unsigned used = want < ceiling ? ceiling : want;
        CHECK_EQ(plan.len, 1);
        CHECK_EQ(plan.pattern[0], fpp[used] * fs);
        CHECK_EQ(plan.rate_hz, rate);
        CHECK_EQ(plan.max_frames, max_frames);
        CHECK_EQ(plan.max_payload, max_payload);
        CHECK(plan.max_payload <= payload_max);
        /* plan_refresh moves the encoder to the level used, with the same frames per packet. */
        unsigned level = 99;
        uint32_t bps = 0;
        codec_ldac_ops.plan_refresh(enc, &plan, &level, &bps);
        CHECK_EQ(level, used);
        CHECK_EQ(plan.pattern[0], fpp[used] * fs);
        CHECK_EQ(bps, (uint32_t)((uint64_t)OCTETS[used] * 8 * rate / fs));
        /* The packet of every level on this link, as the radio facts report it. */
        for (unsigned l = 0; l < CODEC_LDAC_LEVELS; l++) {
            uint16_t fr = 0, pl = 0;
            bool ok = codec_ldac_level_packet(enc, l, &fr, &pl);
            CHECK_EQ(ok, l >= ceiling);
            if (ok) {
                CHECK_EQ(fr, fpp[l] * fs);
                CHECK_EQ(pl, 1 + fpp[l] * OCTETS[l]);
            }
        }
        CHECK(!codec_ldac_level_packet(enc, CODEC_LDAC_LEVELS, NULL, NULL));
    }
    codec_ldac_ops.close(enc);
}

static void plans_2dh5(void)
{
    static const unsigned full[CODEC_LDAC_LEVELS] = { 2, 3, 4, 5, 6 };
    static const unsigned b659[CODEC_LDAC_LEVELS] = { 0, 2, 4, 4, 5 };
    static const unsigned b440[CODEC_LDAC_LEVELS] = { 0, 2, 2, 3, 4 };
    static const unsigned b220[CODEC_LDAC_LEVELS] = { 0, 0, 0, 0, 2 };
    static const unsigned b328[CODEC_LDAC_LEVELS] = { 0, 0, 2, 2, 2 };
    static const unsigned b264[CODEC_LDAC_LEVELS] = { 0, 0, 0, 2, 2 };

    for (int r = 0; r < 4; r++) {
        uint32_t rate = RATES[r];
        check_plans(rate, 996, CODEC_LDAC_LEVEL_HQ, full);   /* largest Bluedroid payload limit */
        check_plans(rate, 674, CODEC_LDAC_LEVEL_HQ, full);
        check_plans(rate, 661, CODEC_LDAC_LEVEL_HQ, full);
        check_plans(rate, 660, CODEC_LDAC_LEVEL_SQ, b659);   /* budget 659: two HQ frames do not fit */
        check_plans(rate, 441, CODEC_LDAC_LEVEL_SQ, b440);
        check_plans(rate, 329, CODEC_LDAC_LEVEL_Q0, b328);
        check_plans(rate, 265, CODEC_LDAC_LEVEL_Q1, b264);
        check_plans(rate, 221, CODEC_LDAC_LEVEL_MQ, b220);

        codec_enc_t *enc = open_ldac(rate);
        codec_plan_t plan;
        CHECK_EQ(codec_ldac_ops.packet_plan(enc, 220, &plan), ESP_ERR_INVALID_SIZE);
        CHECK_EQ(codec_ldac_ops.packet_plan(enc, 1, &plan), ESP_ERR_INVALID_SIZE);
        CHECK_EQ(codec_ldac_ops.packet_plan(enc, 0, &plan), ESP_ERR_INVALID_SIZE);
        codec_ldac_ops.close(enc);
    }
}

static void plans_3dh5(void)
{
    static const unsigned large[CODEC_LDAC_LEVELS] = { 3, 4, 6, 6, 6 };
    static const unsigned full[CODEC_LDAC_LEVELS] = { 2, 3, 4, 5, 6 };

    CHECK_EQ(codec_ldac_set_packet_octets(990), 990);
    check_plans(48000, 996, CODEC_LDAC_LEVEL_HQ, large);
    check_plans(48000, 1009, CODEC_LDAC_LEVEL_HQ, large);
    /* A link whose payload limit is the 2-DH5 one keeps the 2-DH5 plan with the larger packet size set. */
    check_plans(48000, 661, CODEC_LDAC_LEVEL_HQ, full);
    CHECK_EQ(codec_ldac_set_packet_octets(123), 990);   /* ignored */
    CHECK_EQ(codec_ldac_set_packet_octets(0), CODEC_LDAC_PKT_AUTO);
    check_plans(48000, 996, CODEC_LDAC_LEVEL_HQ, full);
    CHECK_EQ(codec_ldac_set_packet_octets(990), 990);
    check_plans(96000, 996, CODEC_LDAC_LEVEL_HQ, large);   /* six MQ frames: 1536 PCM frames */
    codec_ldac_set_packet_octets(0);

    /* The setting applies to encoders opened from now on, not to an open one. */
    codec_enc_t *enc = open_ldac(48000);
    codec_plan_t plan;
    codec_ldac_set_packet_octets(990);
    codec_ldac_ops.set_level(enc, CODEC_LDAC_LEVEL_HQ);
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, 996, &plan), ESP_OK);
    CHECK_EQ(plan.pattern[0], 256);
    codec_ldac_ops.close(enc);
    codec_ldac_set_packet_octets(0);
}


/* A link that carries 3-DH5 packets: 3 Mbit/s EDR, 5-slot EDR, packet types up to 3-DH5. */
static codec_ldac_link_t link_capable(void)
{
    codec_ldac_link_t l = { .known = true, .peer_edr3 = true, .peer_edr_5slot = true, .max_bb = 1021 };
    return l;
}

/* The pure choice: each input at the edge that decides it. */
static void pkt_choose(void)
{
    const codec_ldac_link_t cap = link_capable();
    codec_ldac_pkt_reason_t why = CODEC_LDAC_PKT_R_SET;

    /* Three HQ frames and the header octet: 991 octets of payload. */
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 991, &cap, CODEC_LDAC_PKT_AUTO, &why), 990);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_OK);
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &cap, CODEC_LDAC_PKT_AUTO, &why), 990);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_OK);
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 1009, &cap, CODEC_LDAC_PKT_AUTO, &why), 990);
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 990, &cap, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_MTU);
    /* The payload limit of a sink that offers the 2-DH5 MTU (679). */
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 667, &cap, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_MTU);

    /* Each fact of the link missing. */
    codec_ldac_link_t l = cap;
    l.known = false;
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_FEAT);
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, NULL, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_FEAT);
    l = cap;
    l.peer_edr3 = false;
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_NO_EDR3);
    l = cap;
    l.peer_edr_5slot = false;
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_NO_5SLOT);
    l = cap;
    l.max_bb = 679;   /* packet types restricted to 2 Mbit/s */
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_TYPES);
    l.max_bb = 1006;  /* one octet short of 991 + RTP + L2CAP */
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_TYPES);
    l.max_bb = 1007;
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 990);
    l.max_bb = 0;     /* not known: the feature bits decide */
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &l, CODEC_LDAC_PKT_AUTO, &why), 990);

    /* The other levels stay small on any link. */
    for (unsigned lv = CODEC_LDAC_LEVEL_SQ; lv < CODEC_LDAC_LEVELS; lv++) {
        CHECK_EQ(codec_ldac_pkt_choose(lv, 1009, &cap, CODEC_LDAC_PKT_AUTO, &why), 660);
        CHECK_EQ(why, CODEC_LDAC_PKT_R_LEVEL);
    }

    /* The override fixes the size for every level, whatever the link. */
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_HQ, 996, &cap, CODEC_LDAC_PKT_SMALL, &why), 660);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_SET);
    CHECK_EQ(codec_ldac_pkt_choose(CODEC_LDAC_LEVEL_SQ, 667, NULL, CODEC_LDAC_PKT_LARGE, &why), 990);
    CHECK_EQ(why, CODEC_LDAC_PKT_R_SET);
    CHECK(strcmp(codec_ldac_pkt_reason_name(CODEC_LDAC_PKT_R_NO_EDR3), "no3M") == 0);
    CHECK(strcmp(codec_ldac_pkt_reason_name(CODEC_LDAC_PKT_R_MTU), "mtu") == 0);
}

/* Plans with the automatic choice: large packets for HQ only, on a link that carries them. */
static void plans_auto(void)
{
    static const unsigned hq3[CODEC_LDAC_LEVELS] = { 3, 3, 4, 5, 6 };
    static const unsigned full[CODEC_LDAC_LEVELS] = { 2, 3, 4, 5, 6 };
    const codec_ldac_link_t cap = link_capable();
    codec_ldac_link_t no3 = cap;
    no3.peer_edr3 = false;

    CHECK_EQ(codec_ldac_set_packet_octets(0), CODEC_LDAC_PKT_AUTO);
    codec_ldac_set_link(&cap);
    for (int r = 0; r < 4; r++) {
        check_plans(RATES[r], 996, CODEC_LDAC_LEVEL_HQ, hq3);
        check_plans(RATES[r], 991, CODEC_LDAC_LEVEL_HQ, hq3);
        check_plans(RATES[r], 990, CODEC_LDAC_LEVEL_HQ, full);   /* one octet short of three HQ frames */
        check_plans(RATES[r], 667, CODEC_LDAC_LEVEL_HQ, full);   /* the 2-DH5 MTU */
    }
    codec_ldac_set_link(&no3);
    check_plans(48000, 996, CODEC_LDAC_LEVEL_HQ, full);
    codec_ldac_set_link(NULL);
    check_plans(48000, 996, CODEC_LDAC_LEVEL_HQ, full);

    /* The override wins over a capable link, and auto comes back. */
    codec_ldac_set_link(&cap);
    CHECK_EQ(codec_ldac_set_packet_octets(660), 660);
    check_plans(48000, 996, CODEC_LDAC_LEVEL_HQ, full);
    CHECK_EQ(codec_ldac_set_packet_octets(0), CODEC_LDAC_PKT_AUTO);
    check_plans(48000, 996, CODEC_LDAC_LEVEL_HQ, hq3);

    /* The link facts are captured at open: a later change does not reach an open encoder. */
    codec_enc_t *enc = open_ldac(48000);
    codec_ldac_set_link(&no3);
    codec_plan_t plan;
    codec_ldac_ops.set_level(enc, CODEC_LDAC_LEVEL_HQ);
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, 996, &plan), ESP_OK);
    CHECK_EQ(plan.pattern[0], 384);
    codec_ldac_ops.close(enc);
    codec_ldac_set_link(NULL);
}

/* Level changes on a running stream change the packet size with the level. */
static void level_changes_auto(void)
{
    const codec_ldac_link_t cap = link_capable();
    codec_ldac_set_link(&cap);
    codec_enc_t *enc = open_ldac(48000);
    codec_plan_t plan;
    codec_ldac_pkt_reason_t why = CODEC_LDAC_PKT_R_SET;
    CHECK_EQ(codec_ldac_pkt_in_force(enc, &why), 0);   /* no plan yet */
    codec_ldac_ops.set_level(enc, CODEC_LDAC_LEVEL_HQ);
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, 996, &plan), ESP_OK);
    CHECK_EQ(plan.max_payload, 991);
    CHECK_EQ(plan.max_frames, 768);

    static const struct {
        unsigned level;
        uint16_t frames, octets;
        uint32_t us;
        codec_ldac_pkt_reason_t why;
    } steps[] = {
        { CODEC_LDAC_LEVEL_HQ, 384, 990, 8000, CODEC_LDAC_PKT_R_OK },
        { CODEC_LDAC_LEVEL_SQ, 384, 660, 8000, CODEC_LDAC_PKT_R_LEVEL },
        { CODEC_LDAC_LEVEL_Q0, 512, 660, 10666, CODEC_LDAC_PKT_R_LEVEL },
        { CODEC_LDAC_LEVEL_HQ, 384, 990, 8000, CODEC_LDAC_PKT_R_OK },
        { CODEC_LDAC_LEVEL_MQ, 768, 660, 16000, CODEC_LDAC_PKT_R_LEVEL },
        { CODEC_LDAC_LEVEL_HQ, 384, 990, 8000, CODEC_LDAC_PKT_R_OK },
    };
    codec_plan_restart(&plan);
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        codec_ldac_ops.set_level(enc, steps[i].level);
        unsigned level = 99;
        codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL);
        CHECK_EQ(level, steps[i].level);
        CHECK_EQ(plan.pattern[0], steps[i].frames);
        CHECK_EQ(codec_ldac_pkt_in_force(enc, &why), steps[i].octets);
        CHECK_EQ(why, steps[i].why);
        uint16_t fr = 0, pl = 0;
        CHECK(codec_ldac_level_packet(enc, steps[i].level, &fr, &pl));
        CHECK_EQ(fr, steps[i].frames);
        CHECK(pl <= plan.max_payload);
        uint32_t inc = 0;
        (void)codec_plan_next(&plan, &inc);
        CHECK_EQ(inc, steps[i].us);
        codec_plan_restart(&plan);
    }
    codec_ldac_ops.close(enc);
    codec_ldac_set_link(NULL);
}

/*
 * Packet intervals of the reference table at 48 kHz, and 48 / 44.1 times
 * longer at 44.1 kHz; the same at 96 and 88.2 kHz.
 */
static void intervals(void)
{
    static const uint32_t us48[CODEC_LDAC_LEVELS] = { 5333, 8000, 10666, 13333, 16000 };
    for (int r = 0; r < 4; r++) {
        uint32_t rate = RATES[r];
        codec_enc_t *enc = open_ldac(rate);
        for (unsigned l = 0; l < CODEC_LDAC_LEVELS; l++) {
            codec_plan_t plan;
            codec_ldac_ops.set_level(enc, l);
            CHECK_EQ(codec_ldac_ops.packet_plan(enc, 661, &plan), ESP_OK);
            codec_ldac_ops.plan_refresh(enc, &plan, NULL, NULL);
            uint32_t inc;
            uint32_t frames = codec_plan_next(&plan, &inc);
            CHECK_EQ(frames, (l + 2) * fs_of(rate));
            if (rate == 48000 || rate == 96000) {
                CHECK_EQ(inc, us48[l]);
            } else {
                CHECK_EQ(inc, (uint32_t)((uint64_t)(l + 2) * 128 * 1000000u / 44100u));
            }
        }
        codec_ldac_ops.close(enc);
    }
}

/*
 * Ten simulated minutes with a level change every 37 packets (all levels,
 * up and down, and requests above the link ceiling): after every packet the
 * summed increments equal floor(frames * 1e6 / rate).
 */
static void pacing_over_level_changes(uint32_t rate, uint16_t payload_max)
{
    codec_enc_t *enc = open_ldac(rate);
    codec_plan_t plan;
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, payload_max, &plan), ESP_OK);
    codec_plan_restart(&plan);
    uint64_t frames = 0, us = 0, packets = 0;
    unsigned changes = 0, seq = 0;
    unsigned last = 99;
    int reported = 0;
    while (frames < (uint64_t)rate * 600u) {
        if (packets % 37 == 0) {
            static const unsigned walk[] = { 0, 4, 1, 3, 2, 0, 2, 4, 3, 1 };
            codec_ldac_ops.set_level(enc, walk[seq++ % 10]);
        }
        unsigned level;
        codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL);
        if (level != last) {
            changes++;
            last = level;
        }
        CHECK(level >= codec_ldac_link_ceiling(enc));
        uint32_t inc;
        uint32_t f = codec_plan_next(&plan, &inc);
        const unsigned fs = fs_of(rate);
        if ((f == 0 || f % fs != 0 || f > plan.max_frames || f / fs < CODEC_LDAC_FPP_MIN) && !reported++) {
            fprintf(stderr, "bad packet of %u frames\n", f);
            check_failures++;
        }
        frames += f;
        us += inc;
        packets++;
        if (us != frames * 1000000u / rate && !reported++) {
            fprintf(stderr, "drift after %llu packets\n", (unsigned long long)packets);
            check_failures++;
        }
    }
    CHECK(changes > 100);
    printf("  LDAC %u Hz, limit %u: %llu packets, %u level changes, pacing exact\n", (unsigned)rate,
           (unsigned)payload_max, (unsigned long long)packets, changes);
    codec_ldac_ops.close(enc);
}

int main(void)
{
    plans_2dh5();
    plans_3dh5();
    pkt_choose();
    plans_auto();
    level_changes_auto();
    intervals();
    pacing_over_level_changes(48000, 661);
    pacing_over_level_changes(44100, 661);
    pacing_over_level_changes(48000, 441);
    pacing_over_level_changes(96000, 661);
    pacing_over_level_changes(88200, 661);
    pacing_over_level_changes(96000, 441);
    {
        const codec_ldac_link_t cap = link_capable();
        codec_ldac_set_link(&cap);
        pacing_over_level_changes(48000, 996);
        pacing_over_level_changes(96000, 996);
        codec_ldac_set_link(NULL);
    }
    return check_result("codec.packet_plan_ldac");
}
