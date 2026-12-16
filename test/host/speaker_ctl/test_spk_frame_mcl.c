/*
 * Host tests for components/speaker_ctl/spk_frame_mcl.c: request building
 * with and without a payload, frame parsing with and without the trailing
 * checksum, markers taken from the parameters, and stream reassembly (split, joined,
 * garbage, truncated, oversized frames). Frames are built here from the
 * layout in docs/SPEAKER_PROTOCOL.md, with made-up field values.
 * Usage: test_spk_frame_mcl <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "spk_frame_mcl.h"

/* Test parameters: the markers of the layout in docs/SPEAKER_PROTOCOL.md. */
static const spk_mcl_params_t k_plain = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_NONE,
};
static const spk_mcl_params_t k_summed = {
    .tx_marker = { 0x08, 0xEE, 0x00, 0x00, 0x00 },
    .rx_marker = { 0x09, 0xFF, 0x00, 0x00, 0x01 },
    .csum = SPK_CSUM_SUM8,
};

#define CMD_A 0x0101u
#define CMD_B 0x0105u
#define EQ_BANDS 9u

static uint8_t sum8(const uint8_t *p, size_t n)
{
    uint8_t s = 0;
    for (size_t i = 0; i < n; i++) {
        s = (uint8_t)(s + p[i]);
    }
    return s;
}

/* A reply frame from the speaker: header, payload, optional trailing sum. */
static size_t make_reply(uint8_t *out, uint16_t cmd, const uint8_t *payload, size_t plen, bool with_sum)
{
    size_t n = SPK_MCL_HDR_LEN + plen + (with_sum ? 1 : 0);
    out[0] = 0x09;
    out[1] = 0xFF;
    out[2] = 0x00;
    out[3] = 0x00;
    out[4] = 0x01;
    out[5] = (uint8_t)(cmd & 0xFF);
    out[6] = (uint8_t)(cmd >> 8);
    out[7] = (uint8_t)(n & 0xFF);
    out[8] = (uint8_t)(n >> 8);
    if (plen) {
        memcpy(&out[SPK_MCL_HDR_LEN], payload, plen);
    }
    if (with_sum) {
        out[n - 1] = sum8(out, n - 1);
    }
    return n;
}

/* Device-information payload in the documented layout, made-up values. */
static size_t make_devinfo(uint8_t *p, size_t extra)
{
    size_t n = 0;
    p[n++] = 0x00;            /* unknown */
    p[n++] = 0x03;            /* battery 3 of 5 */
    p[n++] = 0x0A;            /* volume step 10 */
    p[n++] = 0x01;            /* unknown */
    p[n++] = 0x02;            /* unknown */
    memcpy(&p[n], "12.34", 5);
    n += 5;
    memcpy(&p[n], "TESTSERIAL000001", 16);
    n += 16;
    p[n++] = 0xFF;            /* custom preset */
    static const uint8_t bands[EQ_BANDS] = { 0, 3, 6, 9, 12, 6, 7, 5, 6 };
    memcpy(&p[n], bands, sizeof(bands));
    n += sizeof(bands);
    for (size_t i = 0; i < extra; i++) {
        p[n++] = (uint8_t)(0xA0 + i);
    }
    return n;
}

static void test_build_requests(void)
{
    uint8_t buf[16];
    static const uint8_t devinfo[] = { 0x08, 0xEE, 0x00, 0x00, 0x00, 0x01, 0x01, 0x09, 0x00 };
    static const uint8_t extinfo[] = { 0x08, 0xEE, 0x00, 0x00, 0x00, 0x05, 0x01, 0x09, 0x00 };

    CHECK_EQ(spk_mcl_build(&k_plain, CMD_A, NULL, 0, buf, sizeof(buf)), 9);
    CHECK(memcmp(buf, devinfo, sizeof(devinfo)) == 0);
    CHECK_EQ(spk_mcl_build(&k_plain, CMD_B, NULL, 0, buf, sizeof(buf)), 9);
    CHECK(memcmp(buf, extinfo, sizeof(extinfo)) == 0);

    /* Checksummed variant: one more octet, counted in the length. */
    CHECK_EQ(spk_mcl_build(&k_summed, CMD_A, NULL, 0, buf, sizeof(buf)), 10);
    CHECK_EQ(buf[7], 10);
    CHECK_EQ(buf[8], 0);
    CHECK_EQ(buf[9], sum8(buf, 9));

    /* Too small an output buffer. */
    CHECK_EQ(spk_mcl_build(&k_plain, CMD_A, NULL, 0, buf, 8), 0);
    CHECK_EQ(spk_mcl_build(&k_summed, CMD_A, NULL, 0, buf, 9), 0);

    /* With a payload: it follows the header and is counted in the length. */
    static const uint8_t pl[] = { 0x01, 0x02, 0x03 };
    static const uint8_t with_pl[] = { 0x08, 0xEE, 0x00, 0x00, 0x00, 0x02, 0x83, 0x0C, 0x00, 0x01, 0x02, 0x03 };
    CHECK_EQ(spk_mcl_build(&k_plain, 0x8302, pl, sizeof(pl), buf, sizeof(buf)), 12);
    CHECK(memcmp(buf, with_pl, sizeof(with_pl)) == 0);
    CHECK_EQ(spk_mcl_build(&k_summed, 0x8302, pl, sizeof(pl), buf, sizeof(buf)), 13);
    CHECK_EQ(buf[7], 13);
    CHECK(memcmp(&buf[9], pl, sizeof(pl)) == 0);
    CHECK_EQ(buf[12], sum8(buf, 12));
    CHECK_EQ(spk_mcl_build(&k_plain, 0x8302, pl, sizeof(pl), buf, 11), 0);
    /* A length without its octets is refused. */
    CHECK_EQ(spk_mcl_build(&k_plain, 0x8302, NULL, 3, buf, sizeof(buf)), 0);
}

static void test_checksum(void)
{
    uint8_t payload[] = { 0x11, 0x22, 0x33 };
    uint8_t frame[32];
    size_t n = make_reply(frame, 0x0301, payload, sizeof(payload), true);
    spk_frame_t f;
    size_t used;

    CHECK_EQ(spk_mcl_parse(frame, n, &k_summed, &f, &used), SPK_PARSE_OK);
    CHECK_EQ(used, n);
    CHECK_EQ(f.payload_len, 3);
    CHECK(f.codec_flags & SPK_MCL_F_TRAILER_SUM);

    /* Read as the unchecksummed layout, the sum is part of the payload but
     * still reported, so a variant shows up in the log. */
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_OK);
    CHECK_EQ(f.payload_len, 4);
    CHECK(f.codec_flags & SPK_MCL_F_TRAILER_SUM);

    /* A wrong sum: the frame is complete and consumed, but flagged. */
    frame[n - 1] ^= 0x5A;
    CHECK_EQ(spk_mcl_parse(frame, n, &k_summed, &f, &used), SPK_PARSE_BAD_CSUM);
    CHECK_EQ(used, n);
    CHECK(!(f.codec_flags & SPK_MCL_F_TRAILER_SUM));
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_OK);

    /* A header-only frame cannot carry a sum. */
    n = make_reply(frame, 0x0105, NULL, 0, false);
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_OK);
    CHECK_EQ(f.payload_len, 0);
    CHECK(!(f.codec_flags & SPK_MCL_F_TRAILER_SUM));
    CHECK_EQ(spk_mcl_parse(frame, n, &k_summed, &f, &used), SPK_PARSE_BAD_LENGTH);
}

static void test_truncated(void)
{
    uint8_t payload[64], frame[128];
    size_t plen = make_devinfo(payload, 0);
    size_t n = make_reply(frame, CMD_A, payload, plen, false);
    spk_frame_t f;
    size_t used;
    for (size_t cut = 1; cut < n; cut++) {
        CHECK_EQ(spk_mcl_parse(frame, cut, &k_plain, &f, &used), SPK_PARSE_NEED_MORE);
        CHECK_EQ(used, 0);
    }
}

static void test_bad_header(void)
{
    uint8_t frame[32];
    spk_frame_t f;
    size_t used;

    /* Our own request (host marker) is not a reply. */
    size_t n = spk_mcl_build(&k_plain, CMD_A, NULL, 0, frame, sizeof(frame));
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_BAD_SYNC);
    CHECK_EQ(used, 1);

    /* Wrong direction octet. */
    n = make_reply(frame, 0x0101, NULL, 0, false);
    frame[4] = 0x00;
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_BAD_SYNC);

    /* Length shorter than a header, and longer than accepted. */
    n = make_reply(frame, 0x0101, NULL, 0, false);
    frame[7] = 5;
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_BAD_LENGTH);
    CHECK_EQ(used, 1);
    frame[7] = 0xFF;
    frame[8] = 0xFF;
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_BAD_LENGTH);

    /* A partial marker that is already wrong is rejected before more arrives. */
    static const uint8_t partial[] = { 0x09, 0x00 };
    CHECK_EQ(spk_mcl_parse(partial, sizeof(partial), &k_plain, &f, &used), SPK_PARSE_BAD_SYNC);
    static const uint8_t partial_ok[] = { 0x09, 0xFF, 0x00 };
    CHECK_EQ(spk_mcl_parse(partial_ok, sizeof(partial_ok), &k_plain, &f, &used), SPK_PARSE_NEED_MORE);
}

static void test_unknown_frame(void)
{
    /* A command the decoder does not know still comes out as a frame. */
    uint8_t payload[] = { 1, 2, 3, 4, 5, 6, 7 };
    uint8_t frame[32];
    size_t n = make_reply(frame, 0x0910, payload, sizeof(payload), false);
    spk_frame_t f;
    size_t used;
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_OK);
    CHECK_EQ(f.id, 0x0910);
    CHECK_EQ(f.payload_len, sizeof(payload));
    CHECK(memcmp(f.payload, payload, sizeof(payload)) == 0);
}

static void test_rx_split_and_joined(void)
{
    uint8_t payload[64], a[128], b[32], out[SPK_FRAME_MAX];
    size_t alen = make_reply(a, CMD_A, payload, make_devinfo(payload, 0), false);
    uint8_t small[] = { 0x04 };
    size_t blen = make_reply(b, 0x0301, small, sizeof(small), false);
    spk_rx_t rx;
    spk_frame_t f;

    /* One octet at a time. */
    spk_rx_reset(&rx);
    for (size_t i = 0; i < alen; i++) {
        CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_NEED_MORE);
        spk_rx_push(&rx, &a[i], 1);
    }
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK_EQ(f.id, CMD_A);
    CHECK_EQ(f.frame_len, alen);
    CHECK(memcmp(out, a, alen) == 0);
    CHECK_EQ(rx.len, 0);
    CHECK_EQ(rx.skipped, 0);

    /* Two frames joined, with garbage before, between and after. */
    uint8_t joined[256];
    size_t n = 0;
    static const uint8_t junk[] = { 0x00, 0x09, 0x09, 0xFF, 0x00, 0x13 };
    memcpy(&joined[n], junk, sizeof(junk));
    n += sizeof(junk);
    memcpy(&joined[n], a, alen);
    n += alen;
    joined[n++] = 0x55;
    memcpy(&joined[n], b, blen);
    n += blen;
    joined[n++] = 0x09;   /* start of a frame that has not arrived yet */
    spk_rx_reset(&rx);
    spk_rx_push(&rx, joined, n);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK_EQ(f.id, CMD_A);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK_EQ(f.id, 0x0301);
    CHECK_EQ(f.payload_len, 1);
    CHECK_EQ(f.payload[0], 0x04);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_NEED_MORE);
    CHECK_EQ(rx.skipped, sizeof(junk) + 1);
    CHECK_EQ(rx.len, 1);
}

static void test_rx_bad_csum_and_overflow(void)
{
    uint8_t frame[32], out[SPK_FRAME_MAX];
    uint8_t payload[] = { 0x01 };
    size_t n = make_reply(frame, 0x0401, payload, sizeof(payload), true);
    frame[n - 1] ^= 1;
    spk_rx_t rx;
    spk_frame_t f;
    spk_rx_reset(&rx);
    spk_rx_push(&rx, frame, n);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_summed, &f, out, sizeof(out)), SPK_PARSE_BAD_CSUM);
    CHECK_EQ(f.id, 0x0401);
    CHECK_EQ(rx.len, 0);

    /* More than the buffer holds: the excess is counted, nothing overruns,
     * and a buffer full of a frame that can never complete is resynced. */
    static uint8_t big[SPK_RX_BUF + 100];
    memset(big, 0x09, sizeof(big));
    spk_rx_reset(&rx);
    spk_rx_push(&rx, big, sizeof(big));
    CHECK_EQ(rx.len, SPK_RX_BUF);
    CHECK_EQ(rx.overflow, 100);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_NEED_MORE);
    CHECK(rx.len < SPK_RX_BUF);

    /* A header announcing the largest accepted frame, then the rest. */
    static uint8_t largest[SPK_FRAME_MAX], fill[SPK_FRAME_MAX];
    memset(fill, 0x77, sizeof(fill));
    n = make_reply(largest, 0x0105, fill, SPK_FRAME_MAX - SPK_MCL_HDR_LEN, false);
    CHECK_EQ(n, SPK_FRAME_MAX);
    spk_rx_reset(&rx);
    spk_rx_push(&rx, largest, 100);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_NEED_MORE);
    spk_rx_push(&rx, &largest[100], n - 100);
    CHECK_EQ(spk_mcl_rx_next(&rx, &k_plain, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK_EQ(f.payload_len, SPK_FRAME_MAX - SPK_MCL_HDR_LEN);
}

static void test_markers_from_params(void)
{
    /* Another marker pair: the codec uses what the parameters say. */
    static const spk_mcl_params_t other = {
        .tx_marker = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5 },
        .rx_marker = { 0xB1, 0xB2, 0xB3, 0xB4, 0xB5 },
        .csum = SPK_CSUM_NONE,
    };
    uint8_t buf[16];
    CHECK_EQ(spk_mcl_build(&other, 0x0203, NULL, 0, buf, sizeof(buf)), 9);
    static const uint8_t want[] = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0x03, 0x02, 0x09, 0x00 };
    CHECK(memcmp(buf, want, sizeof(want)) == 0);

    uint8_t frame[32];
    static const uint8_t pl[] = { 0x42 };
    size_t n = make_reply(frame, 0x0203, pl, sizeof(pl), false);
    spk_frame_t f;
    size_t used;
    /* The test layout's reply marker is not the other codec's. */
    CHECK_EQ(spk_mcl_parse(frame, n, &other, &f, &used), SPK_PARSE_BAD_SYNC);
    memcpy(frame, other.rx_marker, sizeof(other.rx_marker));
    CHECK_EQ(spk_mcl_parse(frame, n, &other, &f, &used), SPK_PARSE_OK);
    CHECK_EQ(f.id, 0x0203);
    CHECK_EQ(f.payload_len, 1);
    CHECK_EQ(spk_mcl_parse(frame, n, &k_plain, &f, &used), SPK_PARSE_BAD_SYNC);
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "build_requests", test_build_requests },
    { "checksum", test_checksum },
    { "truncated", test_truncated },
    { "bad_header", test_bad_header },
    { "unknown_frame", test_unknown_frame },
    { "rx_split_and_joined", test_rx_split_and_joined },
    { "rx_bad_csum_and_overflow", test_rx_bad_csum_and_overflow },
    { "markers_from_params", test_markers_from_params },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(s_tests) / sizeof(s_tests[0]); ++i) {
        if (strcmp(argv[1], s_tests[i].name) == 0) {
            s_tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
