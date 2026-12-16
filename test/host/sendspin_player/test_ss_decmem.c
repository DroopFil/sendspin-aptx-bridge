/*
 * Host tests of the placement rule for the FLAC decoder's working memory
 * (ss_decmem.h): which buffers go to internal RAM, with the room the
 * Bluetooth stream will still take at the stream's rate, and the tracker that
 * decides what is given back when the decoder goes idle. The allocator and
 * library hooks that apply them are target-only.
 */

#include <string.h>

#include "check.h"
#include "ss_decmem.h"

static const ss_decmem_cfg_t CFG = { .max_internal = 16384, .reserve = 26624 };

/* A heap with `free` bytes free, a largest block of `largest` and no encoder need. */
static ss_decmem_heap_t H(size_t free, size_t largest)
{
    ss_decmem_heap_t h = { .free = free, .largest = largest, .encoder = 0, .encoder_block = 0 };
    return h;
}

static bool in(size_t size, size_t then, ss_decmem_heap_t h)
{
    return ss_decmem_internal(&CFG, size, then, &h);
}

/* Block 2048, 24-bit stereo: block of samples 16384 B, output buffer 12294 B. */
static void test_block_2048_fits(void)
{
    CHECK(in(16384, 0, H(60000, 40000)));
    CHECK(in(12294, 0, H(60000 - 16384, 40000)));
}

/* Block 4096: 32768 B and 24582 B exceed the limit, whatever is free. */
static void test_large_blocks_external(void)
{
    CHECK(!in(32768, 0, H(200000, 100000)));
    CHECK(!in(24582, 0, H(200000, 100000)));
    CHECK(in(16384, 0, H(200000, 100000)));
    CHECK(!in(16385, 0, H(200000, 100000)));
}

/* The reserve must remain after the buffer: exactly at it is allowed. */
static void test_reserve(void)
{
    CHECK(in(8192, 0, H(8192 + 26624, 30000)));
    CHECK(!in(8192, 0, H(8192 + 26623, 30000)));
    CHECK(!in(8192, 0, H(4096, 30000)));
}

/*
 * The encoder's need at the stream's rate comes on top of the reserve: a
 * 96 kHz stream on a link still at 48 kHz (PCM buffer and tables still to
 * grow) gets the block inside only when the heap keeps both.
 */
static void test_encoder_reserve(void)
{
    ss_decmem_heap_t h = H(16384 + 26624 + 8500, 30000);
    h.encoder = 8500;
    CHECK(in(16384, 0, h));
    h.free -= 1;
    CHECK(!in(16384, 0, h));
    /* The same heap with the link already at the stream's rate: nothing more to keep. */
    h.encoder = 0;
    CHECK(in(16384, 0, h));
}

/* The encoder's largest buffer must still find a block after the decoder's is cut. */
static void test_encoder_block(void)
{
    ss_decmem_heap_t h = H(100000, 30000);
    h.encoder = 12800;
    h.encoder_block = 12800;
    CHECK(in(16384, 0, h));             /* 30000 - 16384 = 13616 >= 12800 */
    h.largest = 29000;
    CHECK(!in(16384, 0, h));            /* 12616 left: the PCM buffer would not fit */
    h.encoder_block = 0;
    CHECK(in(16384, 0, h));
}

/* The output buffer leaves room for the block that follows it; when only
 * one fits, the block gets it. */
static void test_block_first(void)
{
    size_t out = 12294, blk = ss_decmem_block_for_output(out);
    CHECK_EQ(blk, 16384);
    CHECK(!in(out, blk, H(26624 + 16384 + 8000, 60000)));
    CHECK(in(16384, 0, H(26624 + 16384 + 8000, 60000)));
    CHECK(in(out, blk, H(26624 + 16400 + out, 60000)));
}

/* With the streaming decoder there is no block in internal RAM: the output
 * buffer keeps no room for one, and goes inside where it alone fits. */
static void test_stream_decoder_no_block(void)
{
    size_t out = 12294;
    CHECK_EQ(ss_decmem_out_then(out, true), 0);
    CHECK_EQ(ss_decmem_out_then(out, false), ss_decmem_block_for_output(out));
    /* room for the output buffer only: inside with the streaming decoder */
    ss_decmem_heap_t h = H(26624 + out + 2000, 60000);
    CHECK(in(out, ss_decmem_out_then(out, true), h));
    CHECK(!in(out, ss_decmem_out_then(out, false), h));
    /* the size limit still applies */
    CHECK(!in(24582, ss_decmem_out_then(24582, true), H(200000, 100000)));
}

/* The largest free block must hold the buffer. */
static void test_fragmented(void)
{
    CHECK(!in(12294, 0, H(80000, 12000)));
    CHECK(in(12000, 0, H(80000, 12000)));
}

/* Limit 0 turns internal placement off; no config, no heap or no size means no. */
static void test_off(void)
{
    const ss_decmem_cfg_t off = { .max_internal = 0, .reserve = 0 };
    ss_decmem_heap_t h = H(100000, 100000);
    CHECK(!ss_decmem_internal(&off, 1, 0, &h));
    CHECK(!ss_decmem_internal(NULL, 1024, 0, &h));
    CHECK(!ss_decmem_internal(&CFG, 1024, 0, NULL));
    CHECK(!in(0, 0, h));
}

static int s_blk, s_side;

/* A stream's end with both buffers held: the decoder is replaced and the output buffer given back. */
static void test_release_stream_end(void)
{
    ss_decmem_track_t t;
    ss_decmem_track_reset(&t);
    CHECK(!ss_decmem_track_need_new_decoder(&t));
    CHECK(!ss_decmem_track_need_out_release(&t));
    ss_decmem_track_out(&t, true, true);
    ss_decmem_track_flac_alloc(&t, &s_blk, true);
    CHECK_EQ(t.block_at, SS_DECMEM_INTERNAL);
    CHECK_EQ(t.out_at, SS_DECMEM_INTERNAL);
    /* the decoder reset when the task goes idle: */
    CHECK(ss_decmem_track_need_out_release(&t));
    ss_decmem_track_out_released(&t);
    CHECK(ss_decmem_track_need_new_decoder(&t));
    /* the replaced decoder's destructor frees its block: */
    ss_decmem_track_flac_free(&t, &s_blk);
    CHECK(!ss_decmem_track_need_new_decoder(&t));
    CHECK(!ss_decmem_track_need_out_release(&t));
    CHECK_EQ(t.block_at, SS_DECMEM_NONE);
    CHECK_EQ(t.out_at, SS_DECMEM_NONE);
}

/* A header that failed before the block (format change to an undecodable stream, an error): only the
 * output buffer is held, and only it is given back; a failed allocation holds nothing. */
static void test_release_header_only(void)
{
    ss_decmem_track_t t;
    ss_decmem_track_reset(&t);
    ss_decmem_track_out(&t, true, false);
    CHECK(!ss_decmem_track_need_new_decoder(&t));
    CHECK(ss_decmem_track_need_out_release(&t));
    ss_decmem_track_out_released(&t);
    ss_decmem_track_out(&t, false, false);
    CHECK(!ss_decmem_track_need_out_release(&t));
    ss_decmem_track_flac_alloc(&t, NULL, true);
    CHECK(!ss_decmem_track_need_new_decoder(&t));
}

/* The side channel's buffer (some 32-bit streams) is tracked beside the block; small frees are ignored;
 * a block freed and allocated again within a stream (a larger stream) stays tracked. */
static void test_release_side_and_regrow(void)
{
    ss_decmem_track_t t;
    ss_decmem_track_reset(&t);
    ss_decmem_track_flac_alloc(&t, &s_blk, false);
    ss_decmem_track_flac_alloc(&t, &s_side, true);
    CHECK_EQ(t.block_at, SS_DECMEM_PSRAM);
    int other;
    ss_decmem_track_flac_free(&t, &other);
    ss_decmem_track_flac_free(&t, &s_blk);
    CHECK(ss_decmem_track_need_new_decoder(&t));      /* the side buffer is still held */
    CHECK_EQ(t.block_at, SS_DECMEM_NONE);
    ss_decmem_track_flac_alloc(&t, &s_blk, true);     /* the block again, larger */
    CHECK_EQ(t.block_at, SS_DECMEM_INTERNAL);
    ss_decmem_track_flac_free(&t, &s_side);
    ss_decmem_track_flac_free(&t, &s_blk);
    CHECK(!ss_decmem_track_need_new_decoder(&t));
}

/* A client restart: the old task's destructors free both buffers (the block through the tracked free,
 * the output buffer through its own destructor); configuring the new task forgets the output buffer
 * (it is not given back a second time), and nothing stays counted. */
static void test_release_client_restart(void)
{
    ss_decmem_track_t t;
    ss_decmem_track_reset(&t);
    ss_decmem_track_out(&t, true, true);
    ss_decmem_track_flac_alloc(&t, &s_blk, true);
    ss_decmem_track_flac_free(&t, &s_blk);            /* decoder destroyed with the task */
    /* new task configured (ss_decmem_decoder_task_new): */
    CHECK(!ss_decmem_track_need_new_decoder(&t));
    CHECK(ss_decmem_track_need_out_release(&t));
    ss_decmem_track_out_released(&t);
    CHECK(!ss_decmem_track_need_out_release(&t));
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
        { "block_2048_fits", test_block_2048_fits },
        { "large_blocks_external", test_large_blocks_external },
        { "reserve", test_reserve },
        { "fragmented", test_fragmented },
        { "block_first", test_block_first },
        { "stream_decoder_no_block", test_stream_decoder_no_block },
        { "off", test_off },
        { "encoder_reserve", test_encoder_reserve },
        { "encoder_block", test_encoder_block },
        { "release_stream_end", test_release_stream_end },
        { "release_header_only", test_release_header_only },
        { "release_side_and_regrow", test_release_side_and_regrow },
        { "release_client_restart", test_release_client_restart },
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
