/*
 * Host tests of the PCM buffer's size and place (bt_pcm_place.h).
 */

#include <string.h>

#include "bt_pcm_place.h"
#include "check.h"

#define R BT_PCM_INT_RESERVE

/* Room for one level down with the reserve kept: one and a half packets of the level in force. */
static void test_start_max(void)
{
    CHECK_EQ(bt_pcm_start_bytes(4096, 12288, 6144 + R, 16384, R), 6144);
    /* never more than the largest packet any level needs */
    CHECK_EQ(bt_pcm_start_bytes(4096, 5120, 64 * 1024, 16384, R), 5120);
}

/* Not enough free heap for it and the reserve: the level in force. */
static void test_start_in_force(void)
{
    CHECK_EQ(bt_pcm_start_bytes(4096, 12288, 6144 + R - 1, 16384, R), 4096);
}

/* Enough free heap in total but no single block of that size. */
static void test_start_fragmented(void)
{
    CHECK_EQ(bt_pcm_start_bytes(4096, 12288, 64 * 1024, 6143, R), 4096);
}

/* A codec without levels: the plan's largest packet is the one in force. */
static void test_start_fixed(void)
{
    CHECK_EQ(bt_pcm_start_bytes(4096, 4096, 64 * 1024, 32768, R), 4096);
}

/* Growth with a block of its size and the reserve kept after it: internal. */
static void test_grow_inside(void)
{
    CHECK(bt_pcm_fits_internal(6144, 6144 + R, 18432, R));
}

/* Growth that would eat into the reserve: external RAM. */
static void test_grow_short(void)
{
    CHECK(!bt_pcm_fits_internal(6144, 6144 + R - 1, 18432, R));
}

/* Growth without a block of its size: external RAM. */
static void test_grow_no_block(void)
{
    CHECK(!bt_pcm_fits_internal(6144, 64 * 1024, 6143, R));
}

/* A stream that starts at a low level (large packets) on a tight heap: sized
 * for the level in force, and that size does not fit with the reserve, so it
 * goes to external RAM. */
static void test_start_low_level(void)
{
    const size_t n = bt_pcm_start_bytes(12288, 12288, 31627, 13824, R);
    CHECK_EQ(n, 12288);
    CHECK(!bt_pcm_fits_internal(n, 31627, 13824, R));
    /* the same start with room to spare stays inside */
    CHECK(bt_pcm_fits_internal(n, 12288 + R, 16384, R));
}

/* Nothing to place, and a free heap smaller than the buffer. */
static void test_edges(void)
{
    CHECK(!bt_pcm_fits_internal(0, 64 * 1024, 32768, R));
    CHECK(!bt_pcm_fits_internal(6144, 4096, 4096, 0));
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "start_max") == 0) test_start_max();
    else if (strcmp(t, "start_in_force") == 0) test_start_in_force();
    else if (strcmp(t, "start_fragmented") == 0) test_start_fragmented();
    else if (strcmp(t, "start_fixed") == 0) test_start_fixed();
    else if (strcmp(t, "grow_inside") == 0) test_grow_inside();
    else if (strcmp(t, "grow_short") == 0) test_grow_short();
    else if (strcmp(t, "grow_no_block") == 0) test_grow_no_block();
    else if (strcmp(t, "start_low_level") == 0) test_start_low_level();
    else if (strcmp(t, "edges") == 0) test_edges();
    else {
        fprintf(stderr, "unknown test %s\n", t);
        return 2;
    }
    return check_result(t);
}
