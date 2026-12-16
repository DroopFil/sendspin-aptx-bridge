/*
 * Host tests of tick-tock's decisions (coex_policy_ttl.c, pure): the
 * pre-fill count, the window phase, the encoder's and decoder's low-water
 * marks, when it is active, and the network task's priority rule.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "coex_policy_logic.h"
#include "coex_policy_tt.h"

static void test_tcpip_prio(void)
{
    CHECK(cxp_tcpip_raise(true, true, 0));
    CHECK(!cxp_tcpip_raise(true, true, 1));
    CHECK(!cxp_tcpip_raise(true, true, -1));
    CHECK(!cxp_tcpip_raise(true, false, 0));
    CHECK(!cxp_tcpip_raise(false, true, 0));
    CHECK(!cxp_tcpip_raise(false, false, 1));
}

static void test_tt_prefill(void)
{
    /* N=3 at 12 %: 36864 us of window, packets of 5333 us: 7 + 3 */
    CHECK_EQ(ctt_prefill(36864, 5333, 3, 16), 10);
    CHECK_EQ(ctt_prefill(36864, 8000, 3, 16), 8);   /* 4.6 -> 5, + 3 */
    CHECK_EQ(ctt_prefill(49152, 5333, 3, 16), 13);  /* N=4 at 12 % */
    CHECK_EQ(ctt_prefill(102400, 5333, 3, 16), 16); /* capped */
    CHECK_EQ(ctt_prefill(10666, 5333, 0, 16), 2);   /* exact multiple: no extra */
    CHECK_EQ(ctt_prefill(0, 5333, 0, 16), 1);       /* never below one */
    CHECK_EQ(ctt_prefill(36864, 0, 3, 16), 1);
    CHECK_EQ(ctt_prefill(36864, 5333, 3, 0), 0);
}

static void test_tt_phase(void)
{
    uint32_t c, o;
    const int64_t rst = 1000000;
    CHECK(ctt_phase(rst, rst, 36864, 307200, &c, &o));
    CHECK_EQ(c, 36864);
    CHECK_EQ(o, 307200);
    CHECK(ctt_phase(rst + 36863, rst, 36864, 307200, &c, &o));
    CHECK_EQ(c, 1);
    CHECK(!ctt_phase(rst + 36864, rst, 36864, 307200, &c, &o));
    CHECK_EQ(c, 0);
    CHECK_EQ(o, 307200 - 36864);
    /* a missing restart: the phase runs on */
    CHECK(ctt_phase(rst + 307200 + 100, rst, 36864, 307200, &c, &o));
    CHECK_EQ(c, 36764);
    CHECK(!ctt_phase(rst + 2 * 307200 - 10, rst, 36864, 307200, &c, &o));
    CHECK_EQ(o, 10);
    /* nothing known */
    CHECK(!ctt_phase(rst, rst, 0, 307200, &c, &o));
    CHECK_EQ(o, 0);
    CHECK(!ctt_phase(rst, rst, 36864, 0, &c, &o));
    CHECK(!ctt_phase(rst, 0, 36864, 307200, &c, &o));
    CHECK(!ctt_phase(rst - 1, rst, 36864, 307200, &c, &o));
    CHECK(!ctt_phase(rst, rst, 307200, 307200, &c, &o));
}

static void test_tt_lowwater(void)
{
    /* encoder: outside fills up to target, inside waits down to lw */
    CHECK_EQ(ctt_enc(false, 3, 10, 2), CTT_GO);
    CHECK_EQ(ctt_enc(false, 10, 10, 2), CTT_WAIT);
    CHECK_EQ(ctt_enc(false, 12, 10, 2), CTT_WAIT);
    CHECK_EQ(ctt_enc(true, 3, 10, 2), CTT_WAIT);
    CHECK_EQ(ctt_enc(true, 2, 10, 2), CTT_WAIT);
    CHECK_EQ(ctt_enc(true, 1, 10, 2), CTT_LOW);
    CHECK_EQ(ctt_enc(true, 0, 10, 2), CTT_LOW);
    /* decoder */
    CHECK_EQ(ctt_dec(false, 0, 5000), CTT_GO);
    CHECK_EQ(ctt_dec(true, 5000, 5000), CTT_WAIT);
    CHECK_EQ(ctt_dec(true, 4999, 5000), CTT_LOW);
}

static void test_tt_want(void)
{
    /* Active exactly while the proven table is in force, unless forced. */
    CHECK(ctt_want(true, -1));
    CHECK(!ctt_want(false, -1));
    CHECK(ctt_want(false, 1));
    CHECK(!ctt_want(true, 0));
    /* the safety marks of the product */
    CHECK_EQ(ctt_enc(true, CTT_ENC_LW - 1u, 10, CTT_ENC_LW), CTT_LOW);
    CHECK_EQ(ctt_enc(true, CTT_ENC_LW, 10, CTT_ENC_LW), CTT_WAIT);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    static const struct {
        const char *name;
        void (*fn)(void);
    } cases[] = {
        { "tcpip_prio", test_tcpip_prio }, { "tt_prefill", test_tt_prefill }, { "tt_phase", test_tt_phase },
        { "tt_lowwater", test_tt_lowwater }, { "tt_want", test_tt_want },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (strcmp(argv[1], cases[i].name) == 0) {
            cases[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
