/*
 * codec.ldac_levels: the level operations of the LDAC back end.
 *   - the quality setting picks the start level of encoders opened later
 *     (auto starts at SQ), the packet size setting likewise;
 *   - set_level() only records the wish; plan_refresh() applies it, lowered
 *     to the link ceiling, and reports a change exactly once;
 *   - renew() gives the encoder fresh state: the stream after renew()
 *     equals the stream of a freshly opened encoder at the same level, and
 *     the next plan_refresh() reports a change;
 *   - reset() between streams allocates nothing and keeps the level.
 */

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "codec.h"
#include "codec_priv.h"

static int16_t s_pcm[6 * 128 * 2];

static void fill(unsigned seed)
{
    uint32_t x = seed * 2654435761u + 7;
    for (size_t i = 0; i < sizeof(s_pcm) / sizeof(s_pcm[0]); i++) {
        x = x * 1664525u + 1013904223u;
        s_pcm[i] = (int16_t)(x >> 17);
    }
}

static codec_enc_t *open48(void)
{
    esp_a2d_mcc_t cfg;
    const esp_a2d_mcc_t *local = codec_local_caps(&codec_ldac_ops, 48000);
    codec_enc_t *enc = NULL;
    CHECK(codec_vendor_select_cfg(local, local, &cfg));
    CHECK_EQ(codec_ldac_ops.open(&cfg, &enc), ESP_OK);
    return enc;
}

/* Encode `packets` packets of the current plan into buf; returns the octets written. */
static size_t stream(codec_enc_t *enc, codec_plan_t *plan, unsigned packets, uint8_t *buf, size_t cap)
{
    size_t pos = 0;
    for (unsigned p = 0; p < packets; p++) {
        uint32_t inc, consumed;
        uint16_t nfr;
        uint32_t frames = codec_plan_next(plan, &inc);
        fill(p);
        int n = codec_ldac_ops.encode(enc, s_pcm, frames, buf + pos, cap - pos, &consumed, &nfr);
        CHECK(n > 0);
        if (n <= 0) {
            break;
        }
        pos += (size_t)n;
    }
    return pos;
}

static void start_levels(void)
{
    static const struct {
        codec_ldac_quality_t q;
        unsigned level;
    } cases[] = {
        { CODEC_LDAC_Q_AUTO, CODEC_LDAC_LEVEL_SQ },
        { CODEC_LDAC_Q_HQ, CODEC_LDAC_LEVEL_HQ },
        { CODEC_LDAC_Q_SQ, CODEC_LDAC_LEVEL_SQ },
        { CODEC_LDAC_Q_MQ, CODEC_LDAC_LEVEL_MQ },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        codec_ldac_set_quality(cases[i].q);
        CHECK_EQ(codec_ldac_quality(), cases[i].q);
        CHECK_EQ(codec_ldac_quality_level(cases[i].q), cases[i].level);
        codec_enc_t *enc = open48();
        codec_plan_t plan;
        unsigned level = 99;
        CHECK_EQ(codec_ldac_ops.packet_plan(enc, 661, &plan), ESP_OK);
        CHECK_EQ(plan.pattern[0], (cases[i].level + 2) * 128);
        codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL);
        CHECK_EQ(level, cases[i].level);
        CHECK_EQ(codec_ldac_ops.levels(enc), CODEC_LDAC_LEVELS);
        codec_ldac_ops.close(enc);
    }
    codec_ldac_set_quality((codec_ldac_quality_t)9);   /* ignored */
    CHECK_EQ(codec_ldac_quality(), CODEC_LDAC_Q_MQ);
    codec_ldac_set_quality(CODEC_LDAC_Q_SQ);
}

static void wanted_and_ceiling(void)
{
    codec_ldac_set_quality(CODEC_LDAC_Q_HQ);
    codec_enc_t *enc = open48();
    codec_plan_t plan;
    unsigned level;
    uint32_t bps;

    /* Payload limit 441: the link ceiling is SQ, HQ is lowered to it. */
    CHECK_EQ(codec_ldac_ops.packet_plan(enc, 441, &plan), ESP_OK);
    CHECK_EQ(codec_ldac_link_ceiling(enc), CODEC_LDAC_LEVEL_SQ);
    CHECK(codec_ldac_ops.plan_refresh(enc, &plan, &level, &bps));
    CHECK_EQ(level, CODEC_LDAC_LEVEL_SQ);
    CHECK_EQ(bps, 660000);
    CHECK_EQ(plan.pattern[0], 256);
    /* Nothing changed: no report. */
    CHECK(!codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL));

    /* The wish is applied by plan_refresh only. */
    codec_ldac_ops.set_level(enc, CODEC_LDAC_LEVEL_MQ);
    CHECK_EQ(plan.pattern[0], 256);
    CHECK(codec_ldac_ops.plan_refresh(enc, &plan, &level, &bps));
    CHECK_EQ(level, CODEC_LDAC_LEVEL_MQ);
    CHECK_EQ(bps, 330000);
    CHECK_EQ(plan.pattern[0], 4 * 128);
    CHECK_EQ(plan.pos, 0);
    CHECK(!codec_ldac_ops.plan_refresh(enc, &plan, NULL, NULL));

    /* Above the ceiling: held at the ceiling. Out of range: worst level. */
    codec_ldac_ops.set_level(enc, CODEC_LDAC_LEVEL_HQ);
    CHECK(codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL));
    CHECK_EQ(level, CODEC_LDAC_LEVEL_SQ);
    codec_ldac_ops.set_level(enc, 77);
    CHECK(codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL));
    CHECK_EQ(level, CODEC_LDAC_LEVEL_MQ);

    /* Every packet after a change holds frames of the new level only. */
    static uint8_t buf[8192];
    codec_ldac_ops.set_level(enc, CODEC_LDAC_LEVEL_Q0);
    codec_ldac_ops.plan_refresh(enc, &plan, &level, NULL);
    size_t n = stream(enc, &plan, 3, buf, sizeof(buf));
    CHECK_EQ(n, 3 * (1 + 2 * 164));
    codec_ldac_ops.close(enc);
    codec_ldac_set_quality(CODEC_LDAC_Q_SQ);
}

static void renew_equals_open(void)
{
    static uint8_t a[16384], b[16384];
    for (unsigned lvl = 0; lvl < CODEC_LDAC_LEVELS; lvl++) {
        codec_enc_t *fresh = open48();
        codec_plan_t pf;
        CHECK_EQ(codec_ldac_ops.packet_plan(fresh, 661, &pf), ESP_OK);
        codec_ldac_ops.set_level(fresh, lvl);
        codec_ldac_ops.plan_refresh(fresh, &pf, NULL, NULL);
        size_t na = stream(fresh, &pf, 12, a, sizeof(a));

        /* A used encoder: other levels, other audio, then renew and the same level. */
        codec_enc_t *used = open48();
        codec_plan_t pu;
        CHECK_EQ(codec_ldac_ops.packet_plan(used, 661, &pu), ESP_OK);
        codec_ldac_ops.set_level(used, (lvl + 2) % CODEC_LDAC_LEVELS);
        codec_ldac_ops.plan_refresh(used, &pu, NULL, NULL);
        stream(used, &pu, 7, b, sizeof(b));
        CHECK_EQ(codec_ldac_ops.renew(used), ESP_OK);
        codec_ldac_ops.set_level(used, lvl);
        CHECK(codec_ldac_ops.plan_refresh(used, &pu, NULL, NULL));   /* renew is reported */
        codec_plan_restart(&pu);
        size_t nb = stream(used, &pu, 12, b, sizeof(b));
        CHECK_EQ(na, nb);
        CHECK(memcmp(a, b, na) == 0);

        /* renew at the level in force is reported too. */
        CHECK_EQ(codec_ldac_ops.renew(used), ESP_OK);
        CHECK(codec_ldac_ops.plan_refresh(used, &pu, NULL, NULL));
        CHECK(!codec_ldac_ops.plan_refresh(used, &pu, NULL, NULL));

        /* reset keeps the level and the plan. */
        uint16_t before = pu.pattern[0];
        codec_ldac_ops.reset(used);
        unsigned level = 99;
        CHECK(!codec_ldac_ops.plan_refresh(used, &pu, &level, NULL));
        CHECK_EQ(level, lvl);
        CHECK_EQ(pu.pattern[0], before);

        codec_ldac_ops.close(fresh);
        codec_ldac_ops.close(used);
    }
}

int main(void)
{
    start_levels();
    wanted_and_ceiling();
    renew_equals_open();
    codec_ldac_ops.close(NULL);
    return check_result("codec.ldac_levels");
}
