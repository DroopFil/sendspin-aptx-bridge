/*
 * The station's channel pin (components/config/cfg_wifi_pin.c): which access
 * point of a scan is joined, and when the pin gives way to any channel.
 */

#include <stdio.h>
#include <string.h>

#include "cfg_wifi_pin.h"

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail = 1; } } while (0)

static void test_pick(void)
{
    /* Two access points of the network, channel 6 the stronger one. */
    const uint8_t ch[] = { 6, 1, 6, 0 };     /* 0: a record of another network */
    const int8_t rssi[] = { -40, -45, -70, -30 };
    CHECK(cfg_wifi_pin_pick(ch, rssi, 4, 1) == 1);
    CHECK(cfg_wifi_pin_pick(ch, rssi, 4, 6) == 0);
    CHECK(cfg_wifi_pin_pick(ch, rssi, 4, 11) == -1);
    CHECK(cfg_wifi_pin_pick(ch, rssi, 0, 1) == -1);
    /* Any channel: the strongest of all. */
    CHECK(cfg_wifi_pin_pick(ch, rssi, 3, 0) == 0);
}

static void test_fallback(void)
{
    cfg_wifi_pin_t p;
    memset(&p, 0, sizeof(p));
    CHECK(!cfg_wifi_pin_active(&p, 0));   /* no channel set: never pinned */
    CHECK(cfg_wifi_pin_active(&p, 1));
    for (unsigned i = 1; i < CFG_WIFI_PIN_SCANS; i++) {
        CHECK(!cfg_wifi_pin_miss(&p));
        CHECK(cfg_wifi_pin_active(&p, 1));
    }
    CHECK(cfg_wifi_pin_miss(&p));          /* gives way with the last scan */
    CHECK(!cfg_wifi_pin_active(&p, 1));
    CHECK(!cfg_wifi_pin_miss(&p));         /* reported once */
    cfg_wifi_pin_reset(&p);                /* a join on the channel, or a new setting */
    CHECK(cfg_wifi_pin_active(&p, 1));
    CHECK(p.misses == 0);
    /* A scan that finds the network on its channel in between: misses
     * start over only with a successful join. */
    CHECK(!cfg_wifi_pin_miss(&p));
    cfg_wifi_pin_reset(&p);
    for (unsigned i = 1; i < CFG_WIFI_PIN_SCANS; i++) {
        CHECK(!cfg_wifi_pin_miss(&p));
    }
    CHECK(cfg_wifi_pin_active(&p, 1));
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    if (strcmp(argv[1], "pick") == 0) {
        test_pick();
    } else if (strcmp(argv[1], "fallback") == 0) {
        test_fallback();
    } else {
        return 2;
    }
    return s_fail;
}
