/*
 * Host tests of the pure parts of the network console
 * (components/netcon/netcon_text.c): the line assembler, the ring with its
 * drop count and catch-up line, the log filter and tap, the CRLF copy.
 */
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "netcon_text.h"

/* Feeds a string; collects the READY lines joined with '|' and counts the
 * TOO_LONG events. */
typedef struct {
    char out[512];
    int lines;
    int too_long;
} feed_t;

static void feed(nc_line_t *l, const char *data, size_t n, feed_t *f)
{
    for (size_t i = 0; i < n; i++) {
        nc_line_ev_t ev = nc_line_feed(l, (uint8_t)data[i]);
        if (ev == NC_LINE_READY) {
            size_t o = strlen(f->out);
            snprintf(f->out + o, sizeof(f->out) - o, "%s%s", f->lines ? "|" : "", nc_line_text(l));
            f->lines++;
        } else if (ev == NC_LINE_TOO_LONG) {
            f->too_long++;
        }
    }
}

#define FEED(l, lit, f) feed((l), (lit), sizeof(lit) - 1, (f))

static int test_line_endings(void)
{
    char buf[64];
    nc_line_t l;
    nc_line_init(&l, buf, sizeof(buf));
    feed_t f = { 0 };
    FEED(&l, "status\nget delay\r\nset ring 300\rnetcon\r\n", &f);
    CHECK(strcmp(f.out, "status|get delay|set ring 300|netcon") == 0);
    CHECK_EQ(f.lines, 4);

    /* CR NUL (telnet) is one line end; an empty line is a READY with "". */
    feed_t g = { 0 };
    FEED(&l, "a\r\0b\n\nc\r\r\n", &g);
    CHECK(strcmp(g.out, "a|b||c|") == 0);
    CHECK_EQ(g.lines, 5);

    /* A line split over several reads, CRLF split between them. */
    feed_t h = { 0 };
    FEED(&l, "hel", &h);
    FEED(&l, "p\r", &h);
    FEED(&l, "\nx\n", &h);
    CHECK(strcmp(h.out, "help|x") == 0);
    return check_result("line_endings");
}

static int test_line_telnet(void)
{
    char buf[64];
    nc_line_t l;
    nc_line_init(&l, buf, sizeof(buf));
    feed_t f = { 0 };
    /* WILL/DO negotiation, a subnegotiation with an escaped IAC inside, a
     * NOP, an escaped data 0xFF, and the line around them. */
    static const char in[] = "\xff\xfb\x01\xff\xfd\x03st\xff\xfa\x18\x00x\xff\xffy\xff\xf0"
                             "at\xff\xf1us\xff\xff\r\n";
    feed(&l, in, sizeof(in) - 1, &f);
    CHECK(strcmp(f.out, "status") == 0);
    CHECK_EQ(f.lines, 1);

    /* Backspace and DEL edit; tab becomes a space; other control bytes go. */
    feed_t g = { 0 };
    FEED(&l, "gexx\b\x7ft\tdel\x01\x1b" "ay\n", &g);
    CHECK(strcmp(g.out, "get delay") == 0);
    /* A backspace on an empty line does nothing. */
    feed_t h = { 0 };
    FEED(&l, "\b\bok\n", &h);
    CHECK(strcmp(h.out, "ok") == 0);
    return check_result("line_telnet");
}

static int test_line_too_long(void)
{
    char buf[8];   /* 7 characters at most */
    nc_line_t l;
    nc_line_init(&l, buf, sizeof(buf));
    feed_t f = { 0 };
    FEED(&l, "1234567\n", &f);
    CHECK(strcmp(f.out, "1234567") == 0);
    CHECK_EQ(f.too_long, 0);

    feed_t g = { 0 };
    FEED(&l, "12345678901234567890\r\nnext\n", &g);
    CHECK_EQ(g.too_long, 1);
    CHECK_EQ(g.lines, 1);
    CHECK(strcmp(g.out, "next") == 0);

    /* Backspace inside an overflowing line does not bring it back. */
    feed_t h = { 0 };
    FEED(&l, "12345678\b\b\b\n", &h);
    CHECK_EQ(h.too_long, 1);
    CHECK_EQ(h.lines, 0);
    return check_result("line_too_long");
}

static int test_ring_wrap(void)
{
    char store[64];
    nc_ring_t r;
    CHECK(!nc_ring_init(&r, store, 48));     /* not a power of two */
    CHECK(!nc_ring_init(&r, store, 32));     /* too small */
    CHECK(nc_ring_init(&r, store, 64));

    char out[128];
    /* Move the indexes along so that lines wrap at the end of the storage. */
    for (int round = 0; round < 50; round++) {
        char line[32];
        int n = snprintf(line, sizeof(line), "line %d of the test\n", round);
        CHECK(nc_ring_put(&r, line, (size_t)n));
        char line2[32];
        int n2 = snprintf(line2, sizeof(line2), "second %d\n", round);
        CHECK(nc_ring_put(&r, line2, (size_t)n2));
        CHECK_EQ(nc_ring_used(&r), n + n2);
        /* Read in odd pieces. */
        char got[64];
        size_t g = 0;
        while (g < (size_t)(n + n2)) {
            size_t k = nc_ring_read(&r, got + g, 7);
            CHECK(k > 0);
            if (k == 0) {
                break;
            }
            g += k;
        }
        CHECK(memcmp(got, line, (size_t)n) == 0);
        CHECK(memcmp(got + n, line2, (size_t)n2) == 0);
        CHECK_EQ(nc_ring_read(&r, out, sizeof(out)), 0);
    }
    CHECK_EQ(nc_ring_dropped(&r), 0);
    /* Exactly full is allowed. */
    char full[64];
    memset(full, 'x', sizeof(full));
    CHECK(nc_ring_put(&r, full, 64));
    CHECK(!nc_ring_put(&r, "y", 1));
    CHECK_EQ(nc_ring_read(&r, out, sizeof(out)), 64);
    return check_result("ring_wrap");
}

static int test_ring_drops(void)
{
    char store[128];
    nc_ring_t r;
    CHECK(nc_ring_init(&r, store, 128));
    char line[50];
    memset(line, 'a', sizeof(line));
    line[49] = '\n';
    CHECK(nc_ring_put(&r, line, 50));
    CHECK(nc_ring_put(&r, line, 50));
    /* No room for a third: dropped whole and counted, nothing partial. */
    CHECK(!nc_ring_put(&r, line, 50));
    CHECK(!nc_ring_put(&r, line, 50));
    nc_ring_count_drop(&r);
    CHECK_EQ(nc_ring_dropped(&r), 3);
    CHECK_EQ(nc_ring_used(&r), 100);

    /* The reader gets the buffered lines first, then one notice. */
    char out[256];
    CHECK_EQ(nc_ring_read(&r, out, sizeof(out)), 100);
    /* Too small a buffer for the notice: nothing, and it stays pending. */
    CHECK_EQ(nc_ring_read(&r, out, 20), 0);
    size_t n = nc_ring_read(&r, out, sizeof(out));
    out[n] = '\0';
    CHECK(strcmp(out, "W netcon: 3 log lines dropped (client too slow)\n") == 0);
    /* Once. */
    CHECK_EQ(nc_ring_read(&r, out, sizeof(out)), 0);

    /* A line that arrives before the reader caught up delays the notice. */
    CHECK(nc_ring_put(&r, line, 50));
    CHECK(nc_ring_put(&r, line, 50));
    CHECK(!nc_ring_put(&r, line, 50));
    CHECK_EQ(nc_ring_read(&r, out, 60), 60);
    CHECK(nc_ring_put(&r, "z\n", 2));
    n = nc_ring_read(&r, out, sizeof(out));
    CHECK_EQ(n, 42);
    CHECK(out[n - 1] == '\n' && out[n - 2] == 'z');
    n = nc_ring_read(&r, out, sizeof(out));
    out[n] = '\0';
    CHECK(strcmp(out, "W netcon: 1 log lines dropped (client too slow)\n") == 0);

    /* Discard: what is buffered and a pending notice are gone. */
    CHECK(nc_ring_put(&r, line, 50));
    CHECK(nc_ring_put(&r, line, 50));
    CHECK(!nc_ring_put(&r, line, 50));
    nc_ring_discard(&r);
    CHECK_EQ(nc_ring_used(&r), 0);
    CHECK_EQ(nc_ring_read(&r, out, sizeof(out)), 0);
    CHECK_EQ(nc_ring_dropped(&r), 5);
    return check_result("ring_drops");
}

static int test_filter(void)
{
    nc_log_mode_t m = NC_LOG_OFF;
    CHECK(nc_log_mode_parse("summary", &m) && m == NC_LOG_SUMMARY);
    CHECK(nc_log_mode_parse("ALL", &m) && m == NC_LOG_ALL);
    CHECK(nc_log_mode_parse("off", &m) && m == NC_LOG_OFF);
    CHECK(nc_log_mode_parse("auto", &m) && m == NC_LOG_AUTO);
    CHECK(!nc_log_mode_parse("some", &m));
    CHECK(!nc_log_mode_parse(NULL, &m));
    CHECK(strcmp(nc_log_mode_name(NC_LOG_SUMMARY), "summary") == 0);
    CHECK(strcmp(nc_log_mode_name((nc_log_mode_t)9), "?") == 0);

    static const struct {
        const char *line;
        bool summary;
    } cases[] = {
        { "I (12345) bridge: STATS t=12 st=streaming codec=ldac/ldac\n", true },
        { "I (12345) bridge: LATE hist(<=250)=[1,2]\n", true },
        { "I (12345) bridge: BT cong=0/0ep\n", true },
        { "I (12345) bridge: SS conn=paired sync=yes\n", true },
        { "I (12345) coex_policy: CX auto tcpip=22\n", true },
        { "I (12345) coex_policy: CXD x\n", true },
        { "I (12345) bridge: TASKS % of one core\n", true },
        { "W (12345) bt_source: link congested\n", true },
        { "E (12345) wifi: something failed\n", true },
        { "W log: 3 lines dropped (console too slow)\n", true },
        { "\033[0;33mW (1) tag: coloured warning\033[0m\n", true },
        { "\033[0;32mI (1) bridge: STATS t=1\033[0m\n", true },
        { "I (12345) bridge: speaker link: streaming\n", false },
        { "I (12345) bridge: STATSX t=1\n", false },
        { "I (12345) bridge: BTX\n", false },
        { "I (12345) bridge: BT\n", false },
        { "I (12345) SS: not the message\n", false },
        { "D (12345) bridge: STATS\n", false },
        { "OK name=\"x\"\n", false },
        { "", false },
        { "W", false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char *s = cases[i].line;
        size_t n = strlen(s);
        bool sum = nc_log_pass(s, n, NC_LOG_SUMMARY, false);
        if (sum != cases[i].summary) {
            fprintf(stderr, "summary case %zu: %s\n", i, s);
        }
        CHECK(sum == cases[i].summary);
        CHECK(nc_log_pass(s, n, NC_LOG_AUTO, true) == cases[i].summary);
        CHECK(nc_log_pass(s, n, NC_LOG_AUTO, false));
        CHECK(nc_log_pass(s, n, NC_LOG_ALL, true));
        CHECK(!nc_log_pass(s, n, NC_LOG_OFF, false));
    }
    return check_result("filter");
}

static int test_tap(void)
{
    char store[1024];
    nc_ring_t r;
    CHECK(nc_ring_init(&r, store, sizeof(store)));
    char tl[32];
    nc_tap_t t;
    nc_tap_init(&t, tl, sizeof(tl));

    /* Chunks that split lines; CR removed; in summary mode the info line goes. */
    static const char a[] = "I (1) x: chat";
    static const char b[] = "ter\r\nW (2) x: warn\r\nI (3) bridge: STATS t=3\n";
    nc_tap_feed(&t, a, sizeof(a) - 1, &r, NC_LOG_AUTO, true);
    CHECK_EQ(nc_ring_used(&r), 0);
    nc_tap_feed(&t, b, sizeof(b) - 1, &r, NC_LOG_AUTO, true);
    char out[512];
    size_t n = nc_ring_read(&r, out, sizeof(out));
    out[n] = '\0';
    CHECK(strcmp(out, "W (2) x: warn\nI (3) bridge: STATS t=3\n") == 0);

    /* Idle: everything. */
    nc_tap_feed(&t, b, sizeof(b) - 1, &r, NC_LOG_AUTO, false);
    n = nc_ring_read(&r, out, sizeof(out));
    out[n] = '\0';
    CHECK(strcmp(out, "ter\nW (2) x: warn\nI (3) bridge: STATS t=3\n") == 0);

    /* A line longer than the tap buffer goes out in pieces that each end
     * with a newline, with the decision of its start. */
    static const char lng[] = "W (4) tag: 0123456789012345678901234567890123456789 end\n"
                              "I (5) tag: 0123456789012345678901234567890123456789 end\n";
    nc_tap_feed(&t, lng, sizeof(lng) - 1, &r, NC_LOG_SUMMARY, true);
    n = nc_ring_read(&r, out, sizeof(out));
    out[n] = '\0';
    CHECK(strcmp(out, "W (4) tag: 01234567890123456789\n01234567890123456789 end\n") == 0);

    /* Lines that do not fit are counted as drops. */
    char big[2048];
    size_t o = 0;
    for (int i = 0; i < 100; i++) {
        o += (size_t)snprintf(big + o, sizeof(big) - o, "W (%d) t: m\n", i);
    }
    nc_tap_feed(&t, big, o, &r, NC_LOG_ALL, false);
    CHECK(nc_ring_dropped(&r) > 0);
    CHECK(nc_ring_used(&r) <= sizeof(store));
    return check_result("tap");
}

static int test_crlf(void)
{
    char out[16];
    size_t used = 0;
    bool cr = false;
    size_t n = nc_crlf("a\nb\r\nc", 6, out, sizeof(out), &used, &cr);
    CHECK_EQ(used, 6);
    CHECK_EQ(n, 7);
    CHECK(memcmp(out, "a\r\nb\r\nc", 7) == 0);

    /* The copy stops before a byte that does not fit (no half CRLF). */
    n = nc_crlf("ab\ncd", 5, out, 3, &used, NULL);
    CHECK_EQ(n, 2);
    CHECK_EQ(used, 2);
    /* A CR at the end of one call and LF at the start of the next. */
    cr = false;
    n = nc_crlf("x\r", 2, out, sizeof(out), &used, &cr);
    CHECK(cr);
    n = nc_crlf("\ny", 2, out, sizeof(out), &used, &cr);
    CHECK_EQ(n, 2);
    CHECK(memcmp(out, "\ny", 2) == 0);
    return check_result("crlf");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "line_endings", test_line_endings }, { "line_telnet", test_line_telnet },
        { "line_too_long", test_line_too_long }, { "ring_wrap", test_ring_wrap },
        { "ring_drops", test_ring_drops },       { "filter", test_filter },
        { "tap", test_tap },                     { "crlf", test_crlf },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (argc < 2 || strcmp(argv[1], tests[i].name) == 0) {
            int r = tests[i].fn();
            if (argc >= 2) {
                return r;
            }
        }
    }
    return argc < 2 ? 0 : 2;
}
