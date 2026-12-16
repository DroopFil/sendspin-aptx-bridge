/* Host tests of the application's update trigger (ota_trigger.h): the
 * request parser and the gate decisions. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "ota_trigger.h"

#define KEY "abcd2345ef"
#define SHA "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static ota_trig_req_t s_req;

/* Feeds text in pieces of `step` octets. */
static ota_trig_parse_t feed(const char *text, size_t step)
{
    ota_trig_init(&s_req);
    size_t len = strlen(text), off = 0;
    ota_trig_parse_t p = OTA_TRIG_MORE;
    while (off < len && p == OTA_TRIG_MORE) {
        size_t n = len - off < step ? len - off : step;
        p = ota_trig_feed(&s_req, (const uint8_t *)text + off, n);
        off += n;
    }
    return p;
}

static char s_text[4096];

static const char *post(const char *key, const char *body)
{
    char hk[128] = "";
    if (key) {
        snprintf(hk, sizeof(hk), "X-OTA-Key: %s\r\n", key);
    }
    snprintf(s_text, sizeof(s_text),
             "POST /api/recovery HTTP/1.1\r\nHost: dev\r\n%sContent-Type: application/x-www-form-urlencoded\r\n"
             "Content-Length: %zu\r\n\r\n%s",
             hk, strlen(body), body);
    return s_text;
}

typedef struct {
    bool available, recovery_valid, recovery_unchecked, on_probation, busy, playing;
    const char *stored;
} state_t;

static const state_t OK_STATE = { true, true, false, false, false, false, KEY };

static ota_trig_out_t decide_text(const char *text, size_t step, const state_t *st)
{
    ota_trig_in_t in = { 0 };
    in.parsed = feed(text, step);
    if (in.parsed == OTA_TRIG_MORE) {
        in.parsed = OTA_TRIG_MALFORMED;   /* the connection ended early */
    }
    in.req = &s_req;
    in.stored_key = st->stored;
    in.available = st->available;
    in.recovery_valid = st->recovery_valid;
    in.recovery_unchecked = st->recovery_unchecked;
    in.on_probation = st->on_probation;
    in.busy = st->busy;
    in.playing = st->playing;
    ota_trig_out_t out;
    ota_trig_decide(&in, &out);
    return out;
}

static void test_parse(void)
{
    const char *t = post(KEY, "url=http%3A%2F%2Fpc%3A8000%2Fa.bin&sha=" SHA);
    for (size_t step = 1; step <= strlen(t); step += (step < 20 ? 1 : 37)) {
        CHECK_EQ(feed(t, step), OTA_TRIG_READY);
        CHECK(strcmp(s_req.method, "POST") == 0);
        CHECK(strcmp(s_req.path, "/api/recovery") == 0);
        CHECK(s_req.has_key && strcmp(s_req.key, KEY) == 0);
        size_t bl;
        const char *b = ota_trig_body(&s_req, &bl);
        CHECK_EQ(bl, strlen("url=http%3A%2F%2Fpc%3A8000%2Fa.bin&sha=" SHA));
        CHECK(strncmp(b, "url=", 4) == 0);
    }
    /* No body, no Content-Length; header names in any case; query ignored. */
    CHECK_EQ(feed("POST /api/recovery?x=1 HTTP/1.0\nx-ota-KEY:   " KEY "  \n\n", 5), OTA_TRIG_READY);
    CHECK(strcmp(s_req.path, "/api/recovery") == 0);
    CHECK(strcmp(s_req.key, KEY) == 0);
    /* Octets after the body are ignored. */
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nContent-Length: 3\r\n\r\nabcGARBAGE", 100), OTA_TRIG_READY);
    size_t bl;
    CHECK(strcmp(ota_trig_body(&s_req, &bl), "abc") == 0 && bl == 3);

    /* Malformed and oversize. */
    CHECK_EQ(feed("GARBAGE\r\n\r\n", 64), OTA_TRIG_MALFORMED);
    CHECK_EQ(feed("POST /api/recovery FTP/1.0\r\n\r\n", 64), OTA_TRIG_MALFORMED);
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nContent-Length: x\r\n\r\n", 64), OTA_TRIG_MALFORMED);
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n", 64),
             OTA_TRIG_MALFORMED);
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", 64), OTA_TRIG_MALFORMED);
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nX-OTA-Key: a\r\nX-OTA-Key: b\r\n\r\n", 64), OTA_TRIG_MALFORMED);
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nContent-Length: 513\r\n\r\n", 64), OTA_TRIG_TOO_LARGE);
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nContent-Length: 99999999999\r\n\r\n", 64), OTA_TRIG_TOO_LARGE);
    static char big[OTA_TRIG_HEAD_MAX + 200];
    memset(big, 'a', sizeof(big) - 1);
    memcpy(big, "POST /api/recovery HTTP/1.1\r\nX-Pad: ", 36);
    big[sizeof(big) - 1] = '\0';
    CHECK_EQ(feed(big, 100), OTA_TRIG_TOO_LARGE);
    /* A body shorter than announced stays incomplete. */
    CHECK_EQ(feed("POST /api/recovery HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc", 64), OTA_TRIG_MORE);
}

static void test_gate(void)
{
    ota_trig_out_t o;
    state_t st = OK_STATE;

    /* Stay in recovery. */
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK_EQ(o.status, 202);
    CHECK(o.act && !o.forced && !o.auth_failed);

    /* Keys. */
    o = decide_text(post(NULL, ""), 64, &st);
    CHECK(o.status == 403 && o.auth_failed && !o.act);
    CHECK(strcmp(o.text, "access key needed (X-OTA-Key)") == 0);
    o = decide_text(post("abcd2345eF", ""), 64, &st);
    CHECK(o.status == 403 && o.auth_failed && strcmp(o.text, "wrong access key") == 0);
    o = decide_text(post("", ""), 64, &st);
    CHECK(o.status == 403 && o.auth_failed);
    char longkey[100];
    memset(longkey, 'k', 99);
    longkey[99] = '\0';
    o = decide_text(post(longkey, ""), 64, &st);
    CHECK(o.status == 403 && o.auth_failed);
    st.stored = NULL;                      /* no key stored: nothing is accepted */
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 403 && !o.act);
    st.stored = "short";
    o = decide_text(post("short", ""), 64, &st);
    CHECK(o.status == 403 && !o.act);
    CHECK(!ota_trig_should_listen(NULL));
    CHECK(!ota_trig_should_listen(""));
    CHECK(!ota_trig_should_listen("short"));
    CHECK(ota_trig_should_listen(KEY));
    st = OK_STATE;

    /* The key is checked before the device state is told. */
    st.available = false;
    o = decide_text(post("wrong-key-1", ""), 64, &st);
    CHECK_EQ(o.status, 403);
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 503 && !o.act);
    st = OK_STATE;
    st.recovery_valid = false;
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 503 && !o.act && strstr(o.text, "not installed"));
    /* A check that could not run says so, not that recovery is missing. */
    st.recovery_unchecked = true;
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 503 && !o.act && strstr(o.text, "memory") && !strstr(o.text, "not installed"));
    st = OK_STATE;

    /* Playing: refused unless forced. */
    st.playing = true;
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 409 && !o.act && strstr(o.text, "stream is playing") && strstr(o.text, "force=1"));
    o = decide_text(post(KEY, "force=1"), 64, &st);
    CHECK(o.status == 202 && o.act && o.forced);
    o = decide_text(post(KEY, "force=0"), 64, &st);
    CHECK(o.status == 409 && !o.act);
    st = OK_STATE;

    /* Probation: recovery allowed (an image that cannot confirm must still
     * be replaceable); busy refused. */
    st.on_probation = true;
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 202 && o.act);
    st = OK_STATE;
    st.busy = true;
    o = decide_text(post(KEY, ""), 64, &st);
    CHECK(o.status == 409 && !o.act);
    st = OK_STATE;

    /* Bad bodies. */
    o = decide_text(post(KEY, "force=%zz"), 64, &st);
    CHECK(o.status == 400 && !o.act);       /* present but not decodable: never a plain request */
    static char longforce[400];
    strcpy(longforce, "force=");
    memset(longforce + 6, '1', 300);
    longforce[306] = '\0';
    o = decide_text(post(KEY, longforce), 64, &st);
    CHECK(o.status == 400 && !o.act);

    /* Wrong path, method, malformed, oversize. */
    o = decide_text("GET /api/recovery HTTP/1.1\r\nX-OTA-Key: " KEY "\r\n\r\n", 64, &st);
    CHECK_EQ(o.status, 405);
    o = decide_text("POST /api/update HTTP/1.1\r\nX-OTA-Key: " KEY "\r\n\r\n", 64, &st);
    CHECK_EQ(o.status, 404);
    o = decide_text("GET / HTTP/1.1\r\n\r\n", 64, &st);
    CHECK(o.status == 404 && !o.auth_failed);
    o = decide_text("hello\r\n\r\n", 64, &st);
    CHECK_EQ(o.status, 400);
    o = decide_text("POST /api/recovery HTTP/1.1\r\nContent-Length: 4000\r\n\r\n", 64, &st);
    CHECK_EQ(o.status, 413);
    o = decide_text("POST /api/recovery HTTP/1.1\r\nContent-Length: 10\r\n\r\nabc", 64, &st);
    CHECK_EQ(o.status, 400);                /* connection ended before the body */
}

static void test_image(void)
{
    /* Head and the first body octets in one read; the rest is the caller's. */
    static char t[2048];
    int n = snprintf(t, sizeof(t), "POST /api/recovery-image HTTP/1.1\r\nX-OTA-Key: " KEY "\r\nX-SHA256: %s\r\n"
                     "X-Force: 1\r\nContent-Length: 800000\r\n\r\n", SHA);
    size_t head = (size_t)n;
    memset(t + n, 'B', 1500);
    ota_trig_init(&s_req);
    CHECK_EQ(ota_trig_feed(&s_req, (const uint8_t *)t, head + 1500), OTA_TRIG_IMAGE_HEAD);
    size_t bl;
    ota_trig_body(&s_req, &bl);
    CHECK_EQ(s_req.head_len, head);
    CHECK_EQ(bl + (head + 1500 - s_req.taken), 1500);      /* nothing lost, nothing twice */
    CHECK(s_req.is_image && s_req.has_sha && !s_req.sha_bad && s_req.force);
    CHECK(s_req.sha256[0] == 0x01 && s_req.sha256[31] == 0xef);
    CHECK_EQ(s_req.content_len, 800000);
    /* Byte by byte. */
    CHECK_EQ(feed(t, 1), OTA_TRIG_IMAGE_HEAD);
    CHECK_EQ(s_req.head_len, head);

    ota_trig_img_in_t in = { .req = &s_req, .stored_key = KEY, .part_size = 917504, .available = true };
    ota_trig_out_t o;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 200 && o.act && o.forced);
    in.playing = true;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 200 && o.act);                         /* X-Force given */
    s_req.force = false;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 409 && !o.act && strstr(o.text, "X-Force"));
    in.playing = false;
    in.busy = true;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 409 && !o.act);
    in.busy = false;
    in.part_size = 700000;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 413 && !o.act);
    in.part_size = 917504;
    in.available = false;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 503 && !o.act);
    in.available = true;
    in.stored_key = "another-key-1";
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 403 && o.auth_failed && !o.act);
    in.stored_key = KEY;
    s_req.sha_bad = true;
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 400 && !o.act);
    CHECK_EQ(feed("POST /api/recovery-image HTTP/1.1\r\nX-OTA-Key: " KEY "\r\nX-SHA256: 12\r\n"
                  "Content-Length: 10\r\n\r\n", 64), OTA_TRIG_IMAGE_HEAD);
    CHECK(s_req.sha_bad);
    CHECK_EQ(feed("POST /api/recovery-image HTTP/1.1\r\nX-OTA-Key: " KEY "\r\n\r\n", 64), OTA_TRIG_IMAGE_HEAD);
    ota_trig_decide_image(&in, &o);
    CHECK(o.status == 411 && !o.act);
    CHECK_EQ(feed("GET /api/recovery-image HTTP/1.1\r\n\r\n", 64), OTA_TRIG_IMAGE_HEAD);
    ota_trig_decide_image(&in, &o);
    CHECK_EQ(o.status, 405);
}

static bool match_key(const char *given)
{
    return strcmp(given, KEY) == 0;
}

/* The listener compares through a digest (key_match), never a stored key. */
static void test_key_match(void)
{
    ota_trig_in_t in = { 0 };
    ota_trig_out_t o;
    in.parsed = feed(post(KEY, ""), 64);
    in.req = &s_req;
    in.key_match = match_key;
    in.available = true;
    in.recovery_valid = true;
    ota_trig_decide(&in, &o);
    CHECK(o.status == 202 && o.act);
    in.parsed = feed(post("abcd2345eF", ""), 64);
    ota_trig_decide(&in, &o);
    CHECK(o.status == 403 && o.auth_failed && strcmp(o.text, "wrong access key") == 0);
    in.parsed = feed(post(NULL, ""), 64);
    ota_trig_decide(&in, &o);
    CHECK(o.status == 403 && o.auth_failed && strcmp(o.text, "access key needed (X-OTA-Key)") == 0);

    ota_trig_img_in_t im = { 0 };
    CHECK_EQ(feed("POST /api/recovery-image HTTP/1.1\r\nX-OTA-Key: " KEY "\r\nX-SHA256: " SHA "\r\n"
                  "Content-Length: 10\r\n\r\n", 64), OTA_TRIG_IMAGE_HEAD);
    im.req = &s_req;
    im.key_match = match_key;
    im.part_size = 917504;
    im.available = true;
    ota_trig_decide_image(&im, &o);
    CHECK(o.status == 200 && o.act);
    im.key_match = NULL;                  /* neither a matcher nor a stored key: nothing matches */
    ota_trig_decide_image(&im, &o);
    CHECK(o.status == 403 && o.auth_failed);
}

/* A step that found no memory is answered as such, never as a refusal of another kind. */
static void test_fail_answer(void)
{
    ota_trig_out_t o;
    ota_trig_fail_answer(OTA_TRIG_FAIL_NO_MEMORY, false, &o);
    CHECK(o.status == 503 && !o.act && strstr(o.text, "no memory") && strstr(o.text, "select"));
    ota_trig_fail_answer(OTA_TRIG_FAIL_NO_MEMORY, true, &o);
    CHECK(o.status == 503 && strstr(o.text, "no memory") && strstr(o.text, "image"));
    ota_trig_fail_answer(OTA_TRIG_FAIL_BUSY, false, &o);
    CHECK(o.status == 409 && strstr(o.text, "already") && !strstr(o.text, "memory"));
    ota_trig_fail_answer(OTA_TRIG_FAIL_TIMEOUT, false, &o);
    CHECK(o.status == 503 && !strstr(o.text, "memory"));
    ota_trig_fail_answer(OTA_TRIG_FAIL_OTHER, false, &o);
    CHECK(o.status == 500 && strcmp(o.text, "recovery not selected") == 0);
}

static void test_penalty(void)
{
    CHECK_EQ(ota_trig_penalty_ms(0), 0);
    CHECK_EQ(ota_trig_penalty_ms(1), 1000);
    CHECK_EQ(ota_trig_penalty_ms(2), 2000);
    CHECK_EQ(ota_trig_penalty_ms(6), 32000);
    CHECK_EQ(ota_trig_penalty_ms(100), 32000);
}

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    { "trigger_parse", test_parse },
    { "trigger_gate", test_gate },
    { "trigger_penalty", test_penalty },
    { "trigger_image", test_image },
    { "trigger_key_match", test_key_match },
    { "trigger_fail_answer", test_fail_answer },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test name>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test '%s'\n", argv[1]);
    return 2;
}
