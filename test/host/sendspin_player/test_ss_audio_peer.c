/*
 * sendspin_player.audio_peer_*: which connection is the audio connection
 * (ss_audio_peer.h): full peer comparison, and the hand-over between
 * sessions.
 */
#include <stdio.h>
#include <string.h>

#include "ss_audio_peer.h"

static int s_fail;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);     \
            s_fail++;                                                    \
        }                                                                \
    } while (0)

static ss_peer_addr_t v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    const uint8_t ip[4] = { a, b, c, d };
    ss_peer_addr_t r;
    ss_peer_addr_v4(&r, ip, port);
    return r;
}

static ss_peer_addr_t mapped(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
    const uint8_t ip[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, a, b, c, d };
    ss_peer_addr_t r;
    ss_peer_addr_v6(&r, ip, port);
    return r;
}

/* Same remote port from another host, other port of the same host, and the server port. */
static void test_match(void)
{
    const ss_peer_addr_t holder = v4(192, 0, 2, 10, 50000);
    ss_peer_addr_t other_host = v4(192, 0, 2, 11, 50000);
    ss_peer_addr_t other_port = v4(192, 0, 2, 10, 50001);
    ss_peer_addr_t same = v4(192, 0, 2, 10, 50000);
    CHECK(ss_audio_peer_is_audio(&holder, 8927, 8927, &same));
    CHECK(!ss_audio_peer_is_audio(&holder, 8927, 8927, &other_host));   /* the port alone matched before */
    CHECK(!ss_audio_peer_is_audio(&holder, 8927, 8927, &other_port));
    CHECK(!ss_audio_peer_is_audio(&holder, 8927, 80, &same));            /* another local port */
    CHECK(!ss_audio_peer_is_audio(&holder, 0, 0, &same));                /* no server port */
    /* An IPv4 peer seen through a dual-stack socket compares as IPv4. */
    ss_peer_addr_t m = mapped(192, 0, 2, 10, 50000);
    CHECK(m.family == 4 && ss_audio_peer_is_audio(&m, 8927, 8927, &same));
    /* A real IPv6 peer differs from an IPv4 one with the same low octets. */
    const uint8_t ip6[16] = { 0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 192, 0, 2, 10 };
    ss_peer_addr_t six;
    ss_peer_addr_v6(&six, ip6, 50000);
    CHECK(six.family == 6 && !ss_audio_peer_is_audio(&six, 8927, 8927, &same));
    CHECK(ss_audio_peer_is_audio(&six, 8927, 8927, &six));
    /* No holder: nothing is the audio connection. */
    ss_peer_addr_t none;
    memset(&none, 0, sizeof(none));
    CHECK(!ss_audio_peer_is_audio(&none, 8927, 8927, &none));
    CHECK(!ss_audio_peer_is_audio(&none, 8927, 8927, &same));
}

/* The newest session holds it; an older one does not take it back; only the holder's close releases it. */
static void test_handover(void)
{
    ss_audio_peer_t s;
    ss_audio_peer_init(&s);
    const ss_peer_addr_t a = v4(192, 0, 2, 10, 50000), b = v4(192, 0, 2, 20, 50000);
    CHECK(ss_audio_peer_is_new(&s, 5));
    ss_audio_peer_take(&s, 5, &a);
    CHECK(s.owner == 5 && ss_peer_addr_eq(&s.peer, &a));
    CHECK(!ss_audio_peer_is_new(&s, 5));            /* later frames: nothing to do */
    CHECK(ss_audio_peer_is_new(&s, 7));             /* a new session */
    ss_audio_peer_take(&s, 7, &b);
    CHECK(s.owner == 7 && ss_peer_addr_eq(&s.peer, &b));
    CHECK(!ss_audio_peer_is_new(&s, 5));            /* the old one's frames do not take it back */
    CHECK(s.owner == 7);
    CHECK(!ss_audio_peer_close(&s, 5));             /* the old one's close releases nothing */
    CHECK(s.owner == 7 && ss_peer_addr_eq(&s.peer, &b));
    CHECK(ss_audio_peer_close(&s, 7));              /* the holder's close releases it */
    CHECK(s.owner == -1 && s.peer.family == 0);
    /* A descriptor reused after its close is a new session again. */
    CHECK(ss_audio_peer_is_new(&s, 5));
    ss_audio_peer_take(&s, 5, &a);
    CHECK(s.owner == 5);
    /* An unknown close and a negative descriptor change nothing. */
    CHECK(!ss_audio_peer_close(&s, 9));
    CHECK(!ss_audio_peer_is_new(&s, -1));
    CHECK(s.owner == 5);
}

/* More sessions than slots: the holder stays the newest. */
static void test_many(void)
{
    ss_audio_peer_t s;
    ss_audio_peer_init(&s);
    for (int fd = 3; fd < 3 + 3 * SS_PEER_SESSIONS; fd++) {
        ss_peer_addr_t p = v4(10, 0, 0, (uint8_t)fd, 40000);
        CHECK(ss_audio_peer_is_new(&s, fd));
        ss_audio_peer_take(&s, fd, &p);
        CHECK(s.owner == fd);
    }
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "match") == 0) {
        test_match();
    } else if (strcmp(t, "handover") == 0) {
        test_handover();
    } else if (strcmp(t, "many") == 0) {
        test_many();
    } else {
        fprintf(stderr, "unknown test %s\n", t);
        return 2;
    }
    return s_fail != 0;
}
