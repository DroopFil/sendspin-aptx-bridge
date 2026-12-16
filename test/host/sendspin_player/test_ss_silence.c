/*
 * Host tests of the silence pieces of components/sendspin_player
 * (ss_silence.h, header only): long silence goes out in whole frames from
 * a small scratch. The sync task that writes them is target-only.
 */

#include <string.h>

#include "check.h"
#include "ss_silence.h"

#define SCRATCH 256u

/* Sums the pieces until nothing is owed; every piece is whole frames and
 * fits the scratch. Returns the number of pieces. */
static int drain(size_t owed, size_t frame)
{
    int pieces = 0;
    size_t sent = 0;
    while (owed > 0 && pieces < 100000) {
        size_t p = ss_silence_piece(owed, SCRATCH, frame);
        CHECK(p > 0);
        CHECK(p <= SCRATCH);
        if (frame) {
            CHECK_EQ(p % frame, 0);
        }
        if (p == 0) {
            break;
        }
        owed -= p;
        sent += p;
        pieces++;
    }
    CHECK_EQ(owed, 0);
    (void)sent;
    return pieces;
}

static void test_whole_frames(void)
{
    /* 24-bit stereo: 6 octets, the scratch is not a multiple of it. */
    CHECK_EQ(ss_silence_piece(48000u * 6u, SCRATCH, 6), 252);
    CHECK_EQ(drain(48000u * 6u / 10u, 6), (int)((48000u * 6u / 10u + 251u) / 252u));
    /* 16-bit stereo: 4 octets, a multiple. */
    CHECK_EQ(ss_silence_piece(4000, SCRATCH, 4), 256);
    CHECK_EQ(drain(4000, 4), 16);
    /* 32-bit stereo and 24-bit mono. */
    CHECK_EQ(ss_silence_piece(8000, SCRATCH, 8), 256);
    CHECK_EQ(ss_silence_piece(8000, SCRATCH, 3), 255);
}

static void test_last_piece(void)
{
    CHECK_EQ(ss_silence_piece(60, SCRATCH, 6), 60);
    CHECK_EQ(ss_silence_piece(6, SCRATCH, 6), 6);
    CHECK_EQ(ss_silence_piece(258, SCRATCH, 6), 252);
    CHECK_EQ(ss_silence_piece(6, SCRATCH, 6), 6);
    /* Less than a frame owed: sent as it is. */
    CHECK_EQ(ss_silence_piece(4, SCRATCH, 6), 4);
}

static void test_edges(void)
{
    CHECK_EQ(ss_silence_piece(0, SCRATCH, 6), 0);
    /* No frame size: plain bound. */
    CHECK_EQ(ss_silence_piece(1000, SCRATCH, 0), 256);
    CHECK_EQ(ss_silence_piece(100, SCRATCH, 0), 100);
    /* A frame exactly as wide as the scratch fits; a wider one does not. */
    CHECK_EQ(ss_silence_piece(1024, SCRATCH, 256), 256);
    CHECK_EQ(ss_silence_piece(1020, SCRATCH, 255u * 4u), 0);
    CHECK_EQ(ss_silence_piece(4096, SCRATCH, 257), 0);
}

/* One call of the sync task: a quota of the library's size, sent in pieces
 * of the small scratch; the pieces add up to the quota and stay whole
 * frames, so the pause after each call follows the same amount of audio. */
static void test_call_quota(void)
{
    const size_t frames[] = { 4, 6, 8, 3, 0 };
    for (size_t f = 0; f < sizeof(frames) / sizeof(frames[0]); f++) {
        const size_t fb = frames[f];
        for (size_t owed = 1; owed <= 5000; owed += (fb ? fb : 1)) {
            size_t quota = ss_silence_piece(owed, 1024, fb);
            const size_t want = quota;
            size_t sent = 0;
            int pieces = 0;
            while (quota > 0) {
                size_t p = ss_silence_piece(quota, SCRATCH, fb);
                CHECK(p > 0 && p <= SCRATCH);
                if (p == 0) {
                    break;
                }
                if (fb && quota >= fb) {
                    CHECK_EQ(p % fb, 0);
                }
                sent += p;
                quota -= p;
                pieces++;
            }
            CHECK_EQ(sent, want);
            CHECK(pieces <= 5);
        }
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    const char *t = argv[1];
    if (strcmp(t, "whole_frames") == 0) {
        test_whole_frames();
    } else if (strcmp(t, "last_piece") == 0) {
        test_last_piece();
    } else if (strcmp(t, "call_quota") == 0) {
        test_call_quota();
    } else if (strcmp(t, "edges") == 0) {
        test_edges();
    } else {
        return 2;
    }
    return check_result(t);
}
