/*
 * Host tests of the TCP pacing decisions of components/sendspin_player
 * (ss_tcp_pace.h, header only): which immediate ACK may be held back and
 * when reading sends a window update. The lwIP wrappers that apply them
 * are target-only.
 */

#include <string.h>

#include "check.h"
#include "ss_tcp_pace.h"

#define LWIP_THR 5760u

static const ss_tcp_pace_cfg_t CFG = { .ack_every = 4, .hold_ms = 5, .wnd_update = 0, .wnd_low = 16384 };

/* An in-order data segment after which lwIP wants an immediate ACK. */
static ss_tcp_pace_seg_t data_seg(int segs)
{
    ss_tcp_pace_seg_t s = {
        .advanced = true,
        .ack_now = true,
        .has_unsent = false,
        .out_of_order = false,
        .fin = false,
        .rcv_wnd = 65536,
        .segs = segs,
    };
    return s;
}

static void test_every_nth(void)
{
    for (int n = 1; n < CFG.ack_every; n++) {
        ss_tcp_pace_seg_t s = data_seg(n);
        CHECK(ss_tcp_pace_hold_ack(&CFG, &s));
    }
    ss_tcp_pace_seg_t s = data_seg(CFG.ack_every);
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
    s = data_seg(CFG.ack_every + 3);
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
}

static void test_off(void)
{
    for (int n = 0; n <= 2; n++) {
        ss_tcp_pace_cfg_t c = CFG;
        c.ack_every = n;
        ss_tcp_pace_seg_t s = data_seg(1);
        CHECK(!ss_tcp_pace_on(&c));
        CHECK(!ss_tcp_pace_hold_ack(&c, &s));
    }
}

static void test_never_held(void)
{
    ss_tcp_pace_seg_t s = data_seg(1);
    s.advanced = false; /* a duplicate or a pure window probe */
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
    s = data_seg(1);
    s.ack_now = false; /* lwIP itself delays it already */
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
    s = data_seg(1);
    s.out_of_order = true; /* a gap: the sender needs the duplicate ACK */
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
    s = data_seg(1);
    s.has_unsent = true; /* the ACK rides on our data */
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
    s = data_seg(1);
    s.fin = true;
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
}

static void test_low_window(void)
{
    ss_tcp_pace_seg_t s = data_seg(1);
    s.rcv_wnd = CFG.wnd_low - 1;
    CHECK(!ss_tcp_pace_hold_ack(&CFG, &s));
    s.rcv_wnd = CFG.wnd_low;
    CHECK(ss_tcp_pace_hold_ack(&CFG, &s));
}

static void test_window_update(void)
{
    /* lwIP's threshold when none is set */
    CHECK(!ss_tcp_pace_window_update(&CFG, 65536, LWIP_THR - 1, LWIP_THR));
    CHECK(ss_tcp_pace_window_update(&CFG, 65536, LWIP_THR, LWIP_THR));
    /* an own threshold */
    ss_tcp_pace_cfg_t c = CFG;
    c.wnd_update = 16384;
    CHECK(!ss_tcp_pace_window_update(&c, 65536, LWIP_THR, LWIP_THR));
    CHECK(ss_tcp_pace_window_update(&c, 65536, 16384, LWIP_THR));
    /* the low-window guard: any opening goes out at once */
    CHECK(ss_tcp_pace_window_update(&c, c.wnd_low - 1, 1, LWIP_THR));
    CHECK(!ss_tcp_pace_window_update(&c, c.wnd_low, 1, LWIP_THR));
    /* nothing to announce */
    CHECK(!ss_tcp_pace_window_update(&c, 0, 0, LWIP_THR));
}

static void test_ranges(void)
{
    ss_tcp_pace_cfg_t c = CFG;
    CHECK(ss_tcp_pace_cfg_valid(&c));
    c.ack_every = SS_TCP_PACE_ACK_EVERY_MAX + 1;
    CHECK(!ss_tcp_pace_cfg_valid(&c));
    c = CFG;
    c.ack_every = -1;
    CHECK(!ss_tcp_pace_cfg_valid(&c));
    c = CFG;
    c.hold_ms = 0;
    CHECK(!ss_tcp_pace_cfg_valid(&c));
    c.hold_ms = SS_TCP_PACE_HOLD_MS_MAX + 1;
    CHECK(!ss_tcp_pace_cfg_valid(&c));
    c.hold_ms = SS_TCP_PACE_HOLD_MS_MAX;
    CHECK(ss_tcp_pace_cfg_valid(&c));
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    const char *t = argv[1];
    if (strcmp(t, "every_nth") == 0) {
        test_every_nth();
    } else if (strcmp(t, "off") == 0) {
        test_off();
    } else if (strcmp(t, "never_held") == 0) {
        test_never_held();
    } else if (strcmp(t, "low_window") == 0) {
        test_low_window();
    } else if (strcmp(t, "window_update") == 0) {
        test_window_update();
    } else if (strcmp(t, "ranges") == 0) {
        test_ranges();
    } else {
        return 2;
    }
    return check_result(t);
}
