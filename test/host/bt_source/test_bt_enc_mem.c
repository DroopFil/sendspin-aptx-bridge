/*
 * Host tests of the A2DP stream's memory need at a link rate (bt_enc_mem.h):
 * what a stream at another rate than the link runs will still take from
 * the internal heap once the link has switched.
 */

#include <stdio.h>
#include <string.h>

#include "bt_enc_mem.h"
#include "check.h"

/* LDAC plan at 48 kHz: 768 frames per packet at the level in force, 24-bit pipe (8 octets per frame). */
static bt_enc_mem_t at48(void)
{
    bt_enc_mem_t m = { .rate_hz = 48000, .max_frames = 768, .frame_bytes = 8, .pcm_internal = true,
                       .pcm_held = 768 * 8, .tables_held = 3700, .open = true, .ctx_bytes = 9000 };
    return m;
}

/* 48 kHz link, 96 kHz stream: the PCM buffer doubles and the tables grow. */
static void test_up_to_96(void)
{
    bt_enc_mem_t m = at48();
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 96000, 5800);
    CHECK_EQ(n.bytes, 768 * 8 + 2100);
    CHECK_EQ(n.block, 768 * 2 * 8);
}

/* The link already at the stream's rate: nothing more. */
static void test_same_rate(void)
{
    bt_enc_mem_t m = at48();
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 48000, 3700);
    CHECK_EQ(n.bytes, 0);
    CHECK_EQ(n.block, 0);
}

/* First stream after the link came up: the PCM buffer is not allocated yet. */
static void test_first_stream(void)
{
    bt_enc_mem_t m = at48();
    m.pcm_held = 0;
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 48000, 3700);
    CHECK_EQ(n.bytes, 768 * 8);
    CHECK_EQ(n.block, 768 * 8);
}

/* Down from 96 to 48 kHz: smaller buffers count as nothing. */
static void test_down(void)
{
    bt_enc_mem_t m = { .rate_hz = 96000, .max_frames = 1536, .frame_bytes = 8, .pcm_internal = true,
                       .pcm_held = 1536 * 8, .tables_held = 5800, .open = true };
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 48000, 3700);
    CHECK_EQ(n.bytes, 0);
    CHECK_EQ(n.block, 0);
}

/* 44.1 kHz link to 96 kHz: frames scale with the rate, rounded up (a little more than the codec's doubling). */
static void test_rounding(void)
{
    bt_enc_mem_t m = { .rate_hz = 44100, .max_frames = 768, .frame_bytes = 8, .pcm_internal = true,
                       .pcm_held = 0, .tables_held = 0, .open = true };
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 96000, 0);
    CHECK_EQ(n.bytes, (size_t)((768u * 96000u + 44099u) / 44100u) * 8u);
    CHECK(n.bytes >= 768 * 2 * 8);
}

/*
 * The link switches 48 -> 96 kHz: the 48 kHz encoder is closed (context and
 * tables given back, the PCM buffer still held by the stream task) while
 * the decoder decides. Everything the 96 kHz encoder takes counts: its
 * context, its tables in full and the PCM buffer's growth.
 */
static void test_closed_for_switch(void)
{
    bt_enc_mem_t m = at48();
    m.open = false;
    m.tables_held = 0;
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 96000, 5800);
    CHECK_EQ(n.bytes, 9000 + 5800 + 768 * 8);
    CHECK_EQ(n.block, 768 * 2 * 8);
    /* the same rate again after a close: context and tables, no PCM growth */
    n = bt_enc_mem_extra(&m, 48000, 3700);
    CHECK_EQ(n.bytes, 9000 + 3700);
    CHECK_EQ(n.block, 0);
}

/* PCM buffer in external RAM by configuration, no encoder open, or no rate: only the tables, or nothing. */
static void test_other(void)
{
    bt_enc_mem_t m = at48();
    m.pcm_internal = false;
    bt_enc_mem_need_t n = bt_enc_mem_extra(&m, 96000, 5800);
    CHECK_EQ(n.bytes, 2100);
    CHECK_EQ(n.block, 0);
    m = at48();
    m.rate_hz = 0;
    n = bt_enc_mem_extra(&m, 96000, 5800);
    CHECK_EQ(n.bytes, 0);
    n = bt_enc_mem_extra(NULL, 96000, 5800);
    CHECK_EQ(n.bytes, 0);
    m = at48();
    n = bt_enc_mem_extra(&m, 0, 5800);
    CHECK_EQ(n.bytes, 0);
    /* Tables that could not be copied at 48 kHz are wanted in full at 96 kHz. */
    m.tables_held = 0;
    n = bt_enc_mem_extra(&m, 96000, 5800);
    CHECK_EQ(n.bytes, 768 * 8 + 5800);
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
        { "up_to_96", test_up_to_96 },   { "same_rate", test_same_rate }, { "first_stream", test_first_stream },
        { "down", test_down },           { "rounding", test_rounding },   { "other", test_other },
        { "closed_for_switch", test_closed_for_switch },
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
