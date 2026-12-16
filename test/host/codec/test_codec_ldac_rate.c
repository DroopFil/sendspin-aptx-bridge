/*
 * codec.ldac_rate: the LDAC bit rate controller on synthetic observation
 * sequences: step down on each congestion sign, two steps on heavy loss,
 * slow step up after quiet windows that grow with the penalty, penalty
 * decay, ceiling and floor, a log-only signal source and a send_full-only
 * one.
 */

#include <string.h>

#include "check.h"
#include "codec_ldac_rate.h"

static const codec_ldac_rate_obs_t QUIET = { .packets = 100 };

static uint8_t quiet(codec_ldac_rate_t *r, unsigned n)
{
    uint8_t l = r->level;
    for (unsigned i = 0; i < n; i++) {
        l = codec_ldac_rate_step(r, &QUIET);
    }
    return l;
}

static codec_ldac_rate_obs_t obs(uint32_t send_full, uint32_t txq, uint32_t drop, uint32_t cong)
{
    codec_ldac_rate_obs_t o = { .send_full = send_full, .txq_overflow = txq, .media_drop = drop,
                                .cong_lines = cong, .packets = 100 };
    return o;
}

int main(void)
{
    codec_ldac_rate_t r;
    codec_ldac_rate_obs_t o;

    /* init clamps. */
    codec_ldac_rate_init(&r, 1, 4, 0);
    CHECK_EQ(r.level, 1);
    codec_ldac_rate_init(&r, 0, 3, 4);
    CHECK_EQ(r.level, 3);
    codec_ldac_rate_init(&r, 4, 2, 0);   /* ceiling below the floor: raised to it */
    CHECK_EQ(r.ceiling, 2);
    CHECK_EQ(r.level, 2);

    /* Each sign steps down one level. */
    const codec_ldac_rate_obs_t one[] = { obs(1, 0, 0, 0), obs(0, 1, 0, 0), obs(0, 0, 1, 0), obs(0, 0, 0, 26) };
    for (size_t i = 0; i < sizeof(one) / sizeof(one[0]); i++) {
        codec_ldac_rate_init(&r, 0, 4, 1);
        CHECK_EQ(codec_ldac_rate_step(&r, &one[i]), 2);
        CHECK_EQ(r.penalty, 1);
    }
    /* cong_lines at a quarter of the packets: not quiet, no step. */
    codec_ldac_rate_init(&r, 0, 4, 1);
    o = obs(0, 0, 0, 25);
    CHECK_EQ(codec_ldac_rate_step(&r, &o), 1);
    CHECK_EQ(r.quiet_windows, 0);
    CHECK_EQ(r.penalty, 0);

    /* Heavy loss: two levels at once; at the floor it stays. */
    codec_ldac_rate_init(&r, 0, 4, 0);
    o = obs(3, 2, 0, 0);
    CHECK_EQ(codec_ldac_rate_step(&r, &o), 2);
    o = obs(4, 0, 0, 0);
    CHECK_EQ(codec_ldac_rate_step(&r, &o), 3);
    o = obs(9, 9, 9, 99);
    CHECK_EQ(codec_ldac_rate_step(&r, &o), 4);
    CHECK_EQ(codec_ldac_rate_step(&r, &o), 4);
    CHECK_EQ(r.penalty, 4);   /* capped */
    o = obs(0, 0, 0, 0);
    o.packets = 0;            /* nothing sent at all is quiet */
    CHECK_EQ(codec_ldac_rate_step(&r, &o), 4);
    CHECK_EQ(r.quiet_windows, 1);

    /* Step up: 4 quiet windows without penalty. */
    codec_ldac_rate_init(&r, 0, 4, 3);
    CHECK_EQ(quiet(&r, 3), 3);
    CHECK_EQ(quiet(&r, 1), 2);
    CHECK_EQ(quiet(&r, 4), 1);
    CHECK_EQ(quiet(&r, 4), 0);
    CHECK_EQ(quiet(&r, 100), 0);   /* never above the ceiling */

    /* With penalty 2: 8 quiet windows per step up; a sign restarts the count. */
    codec_ldac_rate_init(&r, 0, 4, 1);
    o = obs(1, 0, 0, 0);
    codec_ldac_rate_step(&r, &o);
    codec_ldac_rate_step(&r, &o);
    CHECK_EQ(r.level, 3);
    CHECK_EQ(r.penalty, 2);
    CHECK_EQ(quiet(&r, 7), 3);
    o = obs(0, 0, 0, 1);   /* a congestion line below the share: count restarts */
    codec_ldac_rate_step(&r, &o);
    CHECK_EQ(quiet(&r, 7), 3);
    CHECK_EQ(quiet(&r, 1), 2);
    CHECK_EQ(r.penalty, 2);

    /* Penalty decays by one per 60 consecutive quiet windows (at the ceiling). */
    codec_ldac_rate_init(&r, 2, 4, 2);
    r.penalty = 3;
    quiet(&r, 59);
    CHECK_EQ(r.penalty, 3);
    quiet(&r, 1);
    CHECK_EQ(r.penalty, 2);
    quiet(&r, 120);
    CHECK_EQ(r.penalty, 0);
    quiet(&r, 600);
    CHECK_EQ(r.penalty, 0);

    /* Link ceiling SQ: never HQ. */
    codec_ldac_rate_init(&r, 1, 4, 0);
    CHECK_EQ(r.level, 1);
    CHECK_EQ(quiet(&r, 1000), 1);

    /* send_full only (no log lines): an oscillating link settles one level below the trouble. */
    codec_ldac_rate_init(&r, 0, 4, 0);
    unsigned downs = 0, ups = 0;
    uint8_t prev = r.level;
    for (unsigned w = 0; w < 2000; w++) {
        /* Levels 0 and 1 overload the link every 3rd window; 2 and worse are clean. */
        o = (r.level <= 1 && w % 3 == 0) ? obs(2, 0, 0, 0) : QUIET;
        uint8_t l = codec_ldac_rate_step(&r, &o);
        downs += l > prev;
        ups += l < prev;
        prev = l;
        CHECK(l <= 4);
    }
    CHECK(downs > 0 && ups > 0);
    CHECK(downs < 200);    /* the penalty keeps the attempts rare */
    printf("  oscillating link: %u steps down, %u up in 2000 windows, ends at level %u, penalty %u\n", downs, ups,
           r.level, r.penalty);

    /* init after use gives the same state as on fresh memory. */
    codec_ldac_rate_t fresh;
    memset(&fresh, 0x5A, sizeof(fresh));
    codec_ldac_rate_init(&fresh, 1, 4, 2);
    codec_ldac_rate_init(&r, 1, 4, 2);
    CHECK_EQ(r.level, fresh.level);
    CHECK_EQ(r.ceiling, fresh.ceiling);
    CHECK_EQ(r.floor, fresh.floor);
    CHECK_EQ(r.penalty, 0);
    CHECK_EQ(r.quiet_windows, 0);
    CHECK_EQ(fresh.penalty, 0);
    CHECK_EQ(fresh.quiet_windows, 0);

    return check_result("codec.ldac_rate");
}
