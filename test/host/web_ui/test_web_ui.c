/*
 * Host tests for components/web_ui/core/web_json.c: the state document and
 * the setting-change request.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "web_json.h"

static int failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

static int result(const char *name)
{
    if (failures) {
        fprintf(stderr, "%s: %d check(s) failed\n", name, failures);
        return 1;
    }
    printf("%s: PASS\n", name);
    return 0;
}

/* Brackets and quotes balance, outside strings only, and nothing follows
 * the top-level object: enough to catch a broken writer. */
static int json_balanced(const char *s)
{
    int depth = 0, in_str = 0, closed = 0;
    for (const char *p = s; *p; p++) {
        if (closed) {
            return 0;
        }
        if (in_str) {
            if (*p == '\\') {
                if (!p[1]) {
                    return 0;
                }
                p++;
            } else if (*p == '"') {
                in_str = 0;
            } else if ((unsigned char)*p < 0x20) {
                return 0;
            }
            continue;
        }
        if (*p == '"') {
            in_str = 1;
        } else if (*p == '{' || *p == '[') {
            depth++;
        } else if (*p == '}' || *p == ']') {
            if (--depth < 0) {
                return 0;
            }
            if (depth == 0) {
                closed = 1;
            }
        }
    }
    return depth == 0 && !in_str && closed;
}

static void sample(web_state_t *s)
{
    memset(s, 0, sizeof(*s));
    strcpy(s->name, "Living \"room\"\\\x01 bridge \xc3\xa9");
    strcpy(s->version, "v1.2-3-gabc");
    s->uptime_s = 123456;
    s->wifi_up = true;
    s->rssi = -61;
    s->channel = 11;
    s->speaker_state = "streaming";
    strcpy(s->speaker_name, "JBL Charge 5");
    s->stream = "playing";
    s->codec = "LDAC";
    s->rate_hz = 96000;
    s->bits = 24;
    s->has_level = true;
    s->level = "HQ";
    s->level_kbps = 990;
    s->enc_us = 1380;
    s->enc_max_us = 1790;
    s->enc_mem = "block-held";
    s->underruns = 3;
    s->underrun_ms = 1500;
    s->qfull = 7;
    s->late = 12;
    s->resyncs = 1;
    s->idle_valid = true;
    s->idle_permille[0] = 931;
    s->idle_permille[1] = 405;
    s->heap_free = 17000;
    s->heap_min = 12345;
    s->pref_codec = "auto";
    s->pref_ldac_q = "hq";
    s->pref_rate_max = "96000";
    s->has_ldac = true;
    s->has_aac = true;
}

static int test_state_full(void)
{
    web_state_t s;
    sample(&s);
    char buf[2048];
    size_t n = web_json_state(&s, buf, sizeof(buf));
    CHECK(n > 0);
    CHECK(n == strlen(buf));
    CHECK(json_balanced(buf));
    CHECK(strstr(buf, "\"name\":\"Living \\\"room\\\"\\\\\\u0001 bridge \xc3\xa9\"") != NULL);
    CHECK(strstr(buf, "\"uptime_s\":123456") != NULL);
    CHECK(strstr(buf, "\"wifi\":{\"up\":true,\"rssi\":-61,\"channel\":11}") != NULL);
    CHECK(strstr(buf, "\"in_use\":\"LDAC\",\"rate_hz\":96000,\"bits\":24,\"level\":\"HQ\",\"kbps\":990,\"enc_us\":1380,\"enc_max_us\":1790,\"enc_mem\":\"block-held\"}") != NULL);
    CHECK(strstr(buf, "\"underruns\":3,\"underrun_ms\":1500,\"qfull\":7,\"late\":12,\"resyncs\":1") != NULL);
    CHECK(strstr(buf, "\"idle_pct\":[93.1,40.5]") != NULL);
    CHECK(strstr(buf, "\"heap\":{\"free\":17000,\"min\":12345}") != NULL);
    /* the choices are the settings' own names */
    CHECK(strstr(buf, "\"codec\":[\"auto\",\"aptx\",\"sbc\",\"aptxhd\",\"ldac\",\"aac\"]") != NULL);
    CHECK(strstr(buf, "\"ldac_q\":[\"auto\",\"hq\",\"sq\",\"mq\"]") != NULL);
    CHECK(strstr(buf, "\"rate_max\":[\"48000\",\"96000\",\"auto\"]") != NULL);
    CHECK(strstr(buf, "needs_key") == NULL);
    CHECK(strstr(buf, "password") == NULL);

    /* without levels, without a speaker name, idle unknown, NULL texts */
    s.has_level = false;
    s.idle_valid = false;
    s.speaker_name[0] = '\0';
    s.codec = NULL;
    s.speaker_state = NULL;
    n = web_json_state(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"level\"") == NULL);
    CHECK(strstr(buf, "\"idle_pct\":null") != NULL);
    CHECK(strstr(buf, "\"in_use\":\"none\"") != NULL);
    CHECK(strstr(buf, "\"name\":\"\"}") != NULL);
    return result("state_full");
}

static int test_state_truncation(void)
{
    web_state_t s;
    sample(&s);
    char full[2048];
    const size_t n = web_json_state(&s, full, sizeof(full));
    CHECK(n > 0);
    enum { GUARD = 16 };
    char *buf = malloc(n + 1 + GUARD);
    for (size_t cap = 0; cap <= n + 1; cap++) {
        memset(buf, 0xA5, n + 1 + GUARD);
        size_t r = web_json_state(&s, buf, cap);
        for (size_t i = cap; i < cap + GUARD && i < n + 1 + GUARD; i++) {
            if ((unsigned char)buf[i] != 0xA5) {
                fprintf(stderr, "cap %zu: wrote at %zu\n", cap, i);
                failures++;
                break;
            }
        }
        if (cap <= n) {
            CHECK(r == 0);
            if (cap > 0) {
                size_t l = strnlen(buf, cap);
                CHECK(l < cap);                         /* terminated inside */
                CHECK(memcmp(buf, full, l) == 0);       /* a prefix of the document */
            }
        } else {
            CHECK(r == n);
            CHECK(strcmp(buf, full) == 0);
        }
    }
    free(buf);
    return result("state_truncation");
}

static int test_str_escape(void)
{
    char buf[64];
    web_jb_t b;
    web_jb_init(&b, buf, sizeof(buf));
    web_jb_str(&b, "a\"b\\c\n\x7f\xc3\xa9");
    CHECK(!b.overflow);
    CHECK(strcmp(buf, "\"a\\\"b\\\\c\\u000a\\u007f\xc3\xa9\"") == 0);

    web_jb_init(&b, buf, sizeof(buf));
    web_jb_str(&b, NULL);
    CHECK(strcmp(buf, "null") == 0);

    /* a string that does not fit leaves nothing of itself */
    web_jb_init(&b, buf, 8);
    web_jb_raw(&b, "[");
    web_jb_str(&b, "abcdefgh");
    CHECK(b.overflow);
    CHECK(strcmp(buf, "[") == 0);
    web_jb_raw(&b, "x");                 /* nothing after an overflow */
    CHECK(strcmp(buf, "[") == 0);

    /* an escape that does not fit */
    web_jb_init(&b, buf, 6);
    web_jb_str(&b, "\x01");
    CHECK(b.overflow);
    CHECK(buf[0] == '\0');
    return result("str_escape");
}

static web_set_result_t parse(const char *body, web_set_t *out)
{
    return web_parse_set(body, strlen(body), out);
}

static int test_parse_ok(void)
{
    web_set_t o;
    CHECK(parse("{\"codec\":\"ldac\"}", &o) == WEB_SET_OK);
    CHECK(strcmp(o.key, "codec") == 0 && strcmp(o.value, "ldac") == 0);
    CHECK(parse(" \r\n{ \"codec\" : \"HD\" }\n", &o) == WEB_SET_OK);
    CHECK(strcmp(o.value, "aptxhd") == 0);
    CHECK(parse("{\"codec\":\"AUTO\"}", &o) == WEB_SET_OK && strcmp(o.value, "auto") == 0);
    CHECK(parse("{\"codec\":\"aac\"}", &o) == WEB_SET_OK && strcmp(o.value, "aac") == 0);
    CHECK(parse("{\"codec\":\"sbc\"}", &o) == WEB_SET_OK && strcmp(o.value, "sbc") == 0);
    CHECK(parse("{\"ldac_q\":\"sq\"}", &o) == WEB_SET_OK);
    CHECK(strcmp(o.key, "ldac_q") == 0 && strcmp(o.value, "sq") == 0);
    CHECK(parse("{\"rate_max\":\"96000\"}", &o) == WEB_SET_OK);
    CHECK(strcmp(o.key, "rate_max") == 0 && strcmp(o.value, "96000") == 0);
    CHECK(parse("{\"rate_max\":\"Auto\"}", &o) == WEB_SET_OK && strcmp(o.value, "auto") == 0);
    return result("parse_ok");
}

static int test_parse_bad(void)
{
    web_set_t o;
    CHECK(web_parse_set(NULL, 0, &o) == WEB_SET_BAD_JSON);
    CHECK(parse("", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("codec=ldac", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ldac\",}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ldac\",\"ldac_q\":\"hq\"}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ldac\"}x", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ld\\u0061c\"}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":4}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ldac\"", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ldac", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"ld\nac\"}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"codec\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}", &o) == WEB_SET_BAD_JSON);
    CHECK(parse("{\"wifi_password\":\"x\"}", &o) == WEB_SET_UNKNOWN_KEY);
    CHECK(parse("{\"speaker\":\"x\"}", &o) == WEB_SET_UNKNOWN_KEY);
    CHECK(parse("{\"ota_key\":\"x\"}", &o) == WEB_SET_UNKNOWN_KEY);
    CHECK(parse("{\"codec\":\"mp3\"}", &o) == WEB_SET_BAD_VALUE);
    CHECK(o.key == NULL);
    CHECK(parse("{\"codec\":\"\"}", &o) == WEB_SET_BAD_VALUE);
    CHECK(parse("{\"ldac_q\":\"best\"}", &o) == WEB_SET_BAD_VALUE);
    CHECK(parse("{\"rate_max\":\"192000\"}", &o) == WEB_SET_BAD_VALUE);
    {
        const char nul[] = "{\"codec\":\"ldac\"}\0";
        CHECK(web_parse_set(nul, sizeof(nul), &o) == WEB_SET_BAD_JSON);
    }
    {
        char big[WEB_SET_BODY_MAX + 2];
        memset(big, ' ', sizeof(big));
        memcpy(big, "{\"codec\":\"ldac\"}", 16);
        CHECK(web_parse_set(big, WEB_SET_BODY_MAX, &o) == WEB_SET_OK);
        CHECK(web_parse_set(big, WEB_SET_BODY_MAX + 1, &o) == WEB_SET_BAD_JSON);
    }
    for (int r = WEB_SET_OK; r <= WEB_SET_BAD_VALUE; r++) {
        CHECK(web_set_result_text((web_set_result_t)r)[0] != '?');
    }
    return result("parse_bad");
}

static int test_content_type(void)
{
    CHECK(web_content_type_json("application/json"));
    CHECK(web_content_type_json("Application/JSON; charset=utf-8"));
    CHECK(web_content_type_json(" application/json "));
    CHECK(web_content_type_json("application/json;charset=UTF-8"));
    CHECK(!web_content_type_json(NULL));
    CHECK(!web_content_type_json(""));
    CHECK(!web_content_type_json("application/jso"));
    CHECK(!web_content_type_json("application/jsonx"));
    CHECK(!web_content_type_json("text/plain"));
    CHECK(!web_content_type_json("application/x-www-form-urlencoded"));
    CHECK(!web_content_type_json("multipart/form-data; boundary=x"));
    return result("content_type");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "state_full", test_state_full }, { "state_truncation", test_state_truncation },
        { "str_escape", test_str_escape }, { "parse_ok", test_parse_ok },
        { "parse_bad", test_parse_bad },   { "content_type", test_content_type },
    };
    int rc = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (argc < 2 || strcmp(argv[1], tests[i].name) == 0) {
            failures = 0;
            rc |= tests[i].fn();
            if (argc >= 2) {
                return rc;
            }
        }
    }
    return argc < 2 ? rc : 2;
}
