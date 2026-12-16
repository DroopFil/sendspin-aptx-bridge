/*
 * Host tests for the pairing and codec document (GET /api/speaker), the
 * device search document (GET /api/search) and the search and choose
 * requests of components/web_ui/core/web_json.c.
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

/* Brackets and quotes balance outside strings, no raw control character in
 * a string, nothing after the top-level object. */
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

static const uint8_t SPK[6] = { 0x12, 0x34, 0x56, 0xab, 0xcd, 0xef };

static void sample(web_speaker_t *s)
{
    memset(s, 0, sizeof(*s));
    s->has_addr = true;
    memcpy(s->addr, SPK, 6);
    strcpy(s->name, "Kitchen \"Boom\"\\\x01 \xc3\xa9");
    s->bonded = true;
    s->bonds = 2;
    s->state = "streaming";
    s->link_up = true;
    memcpy(s->link_addr, SPK, 6);
    s->last_disc = 2;
    s->connects = 4;
    s->disconnects = 3;
    s->role_setting = "master";
    s->link_role = 0;
    s->sendspin = "paired";
    s->caps_known = true;
    memcpy(s->caps_addr, SPK, 6);
    s->caps_rate_hz = 48000;
    s->probed = WEB_CODEC_BIT(WEB_CODEC_LDAC) | WEB_CODEC_BIT(WEB_CODEC_APTX_HD) | WEB_CODEC_BIT(WEB_CODEC_APTX) |
                WEB_CODEC_BIT(WEB_CODEC_AAC);
    s->has = WEB_CODEC_BIT(WEB_CODEC_LDAC) | WEB_CODEC_BIT(WEB_CODEC_APTX) | WEB_CODEC_BIT(WEB_CODEC_AAC);
    s->ldac_value[0] = 0x3c;   /* 44.1, 48, 88.2, 96 kHz */
    s->ldac_value[1] = 0x07;   /* mono, dual, stereo */
    s->aac_value[0] = 0x80;
    s->aac_value[1] = 0x01;
    s->aac_value[2] = 0x8c;
    s->aac_value[3] = 0x84;
    s->aac_value[4] = 0xe2;
    s->aac_value[5] = 0x00;
    s->build = WEB_CODEC_BIT(WEB_CODEC_SBC) | WEB_CODEC_BIT(WEB_CODEC_APTX) | WEB_CODEC_BIT(WEB_CODEC_APTX_HD) |
               WEB_CODEC_BIT(WEB_CODEC_LDAC) | WEB_CODEC_BIT(WEB_CODEC_AAC);
    s->ldac_endpoint_sf = 0x14;
    s->pref = "auto";
    s->ranking[0] = WEB_CODEC_LDAC;
    s->ranking[1] = WEB_CODEC_APTX_HD;
    s->ranking[2] = WEB_CODEC_APTX;
    s->n_rank = 3;
    s->in_use = WEB_CODEC_LDAC;
    s->rate_hz = 96000;
    s->bits = 24;
    s->search = true;
}

/* The JSON object of one codec in the list, copied out ("" when missing). */
static const char *codec_obj(const char *doc, const char *id, char *out, size_t cap)
{
    char key[32];
    snprintf(key, sizeof(key), "{\"id\":\"%s\"", id);
    const char *p = strstr(doc, key);
    out[0] = '\0';
    if (p == NULL) {
        return out;
    }
    int depth = 0;
    size_t i = 0;
    for (const char *q = p; *q && i + 1 < cap; q++) {
        out[i++] = *q;
        if (*q == '{' || *q == '[') {
            depth++;
        } else if (*q == '}' || *q == ']') {
            if (--depth == 0) {
                break;
            }
        }
    }
    out[i] = '\0';
    return out;
}

static int test_speaker_full(void)
{
    web_speaker_t s;
    sample(&s);
    char buf[4096], o[512];
    size_t n = web_json_speaker(&s, buf, sizeof(buf));
    CHECK(n > 0 && n == strlen(buf));
    CHECK(json_balanced(buf));
    /* the speaker's name escaped, UTF-8 kept */
    CHECK(strstr(buf, "\"name\":\"Kitchen \\\"Boom\\\"\\\\\\u0001 \xc3\xa9\"") != NULL);
    CHECK(strstr(buf, "\"target\":{\"addr\":\"12:34:56:ab:cd:ef\"") != NULL);
    CHECK(strstr(buf, "\"bonded\":true}") != NULL);
    CHECK(strstr(buf, "\"link\":{\"up\":true,\"addr\":\"12:34:56:ab:cd:ef\",\"role\":\"master\"}") != NULL);
    CHECK(strstr(buf, "\"last_disconnect\":\"link loss\"") != NULL);
    CHECK(strstr(buf, "\"sendspin\":\"paired\"") != NULL);
    CHECK(strstr(buf, "\"learned_at_hz\":48000") != NULL);

    codec_obj(buf, "ldac", o, sizeof(o));
    CHECK(strstr(o, "\"speaker\":\"yes\",\"in_use\":true,\"why\":\"in_use\"") != NULL);
    CHECK(strstr(o, "\"rates\":[96000,88200,48000,44100]") != NULL);
    CHECK(strstr(o, "\"channels\":[\"stereo\",\"dual\",\"mono\"]") != NULL);
    codec_obj(buf, "aac", o, sizeof(o));
    CHECK(strstr(o, "\"speaker\":\"yes\",\"in_use\":false,\"why\":\"pref\"") != NULL);   /* auto leaves AAC out */
    CHECK(strstr(o, "\"types\":[\"mpeg2-lc\"],\"rates\":[48000,44100],\"channels\":[\"stereo\",\"mono\"]") != NULL);
    CHECK(strstr(o, "\"vbr\":true,\"max_bps\":320000") != NULL);
    codec_obj(buf, "aptxhd", o, sizeof(o));
    CHECK(strstr(o, "\"speaker\":\"no\"") != NULL);
    CHECK(strstr(o, "\"why\":\"absent\"") != NULL);
    CHECK(strstr(o, "\"rates\"") == NULL);
    codec_obj(buf, "aptx", o, sizeof(o));
    CHECK(strstr(o, "\"why\":\"ranked_below\"") != NULL);
    CHECK(strstr(o, "\"rates\":[48000],\"channels\":[\"stereo\"],\"bits\":[16]") != NULL);
    codec_obj(buf, "sbc", o, sizeof(o));
    CHECK(strstr(o, "\"speaker\":\"yes\"") != NULL && strstr(o, "\"why\":\"fallback\"") != NULL);

    CHECK(strstr(buf, "\"ours\":{\"build\":[\"ldac\",\"aac\",\"aptxhd\",\"aptx\",\"sbc\"],"
                      "\"ranking\":[\"ldac\",\"aptxhd\",\"aptx\",\"sbc\"],\"pref\":\"auto\","
                      "\"ldac_rates\":[96000,48000]}") != NULL);
    CHECK(strstr(buf, "\"link\":{\"codec\":\"ldac\",\"rate_hz\":96000,\"bits\":24}") != NULL);
    CHECK(strstr(buf, "\"features\":{\"search\":true}") != NULL);
    /* nothing secret is in the snapshot to begin with; the document names no key or password */
    CHECK(strstr(buf, "password") == NULL && strstr(buf, "key\":\"") == NULL);
    return result("speaker_full");
}

/* No target, no link, no record, no names: every field still well formed. */
static int test_speaker_unknown(void)
{
    web_speaker_t s;
    memset(&s, 0, sizeof(s));
    s.link_role = 0xff;
    s.build = WEB_CODEC_BIT(WEB_CODEC_SBC) | WEB_CODEC_BIT(WEB_CODEC_APTX);
    char buf[4096], o[512];
    size_t n = web_json_speaker(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"target\":{\"addr\":null,\"name\":\"\",\"bonded\":null}") != NULL);
    CHECK(strstr(buf, "\"state\":\"?\"") != NULL);
    CHECK(strstr(buf, "\"link\":{\"up\":false,\"addr\":null,\"role\":null}") != NULL);
    CHECK(strstr(buf, "\"last_disconnect\":null") != NULL);
    CHECK(strstr(buf, "\"codecs\":{\"known\":false,\"stale\":false,\"addr\":null,\"learned_at_hz\":0") != NULL);
    codec_obj(buf, "ldac", o, sizeof(o));
    CHECK(strstr(o, "\"in_build\":false,\"speaker\":\"unknown\"") != NULL && strstr(o, "\"why\":\"not_built\"") != NULL);
    codec_obj(buf, "aptx", o, sizeof(o));
    CHECK(strstr(o, "\"speaker\":\"unknown\"") != NULL);
    CHECK(strstr(o, "\"why\":\"pref\"") != NULL);   /* empty ranking */
    codec_obj(buf, "sbc", o, sizeof(o));
    CHECK(strstr(o, "\"why\":\"no_link\"") != NULL);
    CHECK(strstr(buf, "\"ranking\":[\"sbc\"]") != NULL);
    CHECK(strstr(buf, "\"ldac_rates\":[]") != NULL);
    CHECK(strstr(buf, "\"link\":{\"codec\":\"none\",\"rate_hz\":0,\"bits\":0}") != NULL);

    /* a record written by an image with other codecs is shown as such and not used */
    sample(&s);
    s.caps_stale = true;
    n = web_json_speaker(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"stale\":true") != NULL);
    codec_obj(buf, "aptxhd", o, sizeof(o));
    CHECK(strstr(o, "\"speaker\":\"unknown\"") != NULL);
    CHECK(strstr(buf, "\"channels\"") == NULL);   /* no details from a stale record */
    return result("speaker_unknown");
}

static int test_speaker_truncation(void)
{
    web_speaker_t s;
    sample(&s);
    char full[4096];
    const size_t n = web_json_speaker(&s, full, sizeof(full));
    CHECK(n > 0);
    enum { GUARD = 16 };
    char *buf = malloc(n + 1 + GUARD);
    for (size_t cap = 0; cap <= n + 1; cap++) {
        memset(buf, 0xA5, n + 1 + GUARD);
        size_t r = web_json_speaker(&s, buf, cap);
        for (size_t i = cap; i < cap + GUARD; i++) {
            if ((unsigned char)buf[i] != 0xA5) {
                fprintf(stderr, "cap %zu: wrote at %zu\n", cap, i);
                failures++;
                break;
            }
        }
        if (cap <= n) {
            CHECK(r == 0);
            if (cap > 0) {
                CHECK(strnlen(buf, cap) < cap);
            }
        } else {
            CHECK(r == n && strcmp(buf, full) == 0);
        }
    }
    free(buf);
    return result("speaker_truncation");
}

static int test_codec_why(void)
{
    web_speaker_t s;
    sample(&s);
    CHECK(web_codec_why(&s, WEB_CODEC_LDAC) == WEB_WHY_IN_USE);
    CHECK(web_codec_why(&s, WEB_CODEC_APTX_HD) == WEB_WHY_ABSENT);
    CHECK(web_codec_why(&s, WEB_CODEC_APTX) == WEB_WHY_RANKED_BELOW);
    CHECK(web_codec_why(&s, WEB_CODEC_AAC) == WEB_WHY_PREF);
    CHECK(web_codec_why(&s, WEB_CODEC_SBC) == WEB_WHY_FALLBACK);
    CHECK(web_codec_why(&s, WEB_CODEC_NONE) == WEB_WHY_UNKNOWN);
    CHECK(web_codec_why(&s, 99) == WEB_WHY_UNKNOWN);

    /* aptX in use although LDAC is offered and ranked higher */
    s.in_use = WEB_CODEC_APTX;
    CHECK(web_codec_why(&s, WEB_CODEC_LDAC) == WEB_WHY_NOT_CHOSEN);
    /* ... with LDAC never probed: unknown */
    s.probed &= (uint8_t)~WEB_CODEC_BIT(WEB_CODEC_LDAC);
    CHECK(web_codec_why(&s, WEB_CODEC_LDAC) == WEB_WHY_UNKNOWN);
    /* no link */
    s.in_use = WEB_CODEC_NONE;
    CHECK(web_codec_why(&s, WEB_CODEC_APTX) == WEB_WHY_NO_LINK);
    CHECK(web_codec_why(&s, WEB_CODEC_SBC) == WEB_WHY_NO_LINK);
    /* the preference names SBC only */
    s.n_rank = 0;
    s.in_use = WEB_CODEC_SBC;
    CHECK(web_codec_why(&s, WEB_CODEC_SBC) == WEB_WHY_IN_USE);
    CHECK(web_codec_why(&s, WEB_CODEC_LDAC) == WEB_WHY_PREF);
    /* not in this image comes first */
    s.build &= (uint8_t)~WEB_CODEC_BIT(WEB_CODEC_LDAC);
    CHECK(web_codec_why(&s, WEB_CODEC_LDAC) == WEB_WHY_NOT_BUILT);
    for (int w = WEB_WHY_IN_USE; w <= WEB_WHY_FALLBACK; w++) {
        CHECK(web_codec_why_text((web_codec_why_t)w)[0] != '?');
    }
    return result("codec_why");
}

static void search_sample(web_search_t *s, unsigned devices, const char *name)
{
    memset(s, 0, sizeof(*s));
    bt_disc_req_t r = { .ready = true };
    CHECK(bt_disc_begin(&s->list, &r) == BT_DISC_WHY_NONE);
    for (unsigned i = 0; i < devices; i++) {
        uint8_t a[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, (uint8_t)i };
        bt_disc_add(&s->list, a, name, (int8_t)(-40 - (int)i), i % 2 ? 0x240404u : 0x5a020cu);
    }
    bt_disc_end(&s->list, BT_DISC_WHY_NONE);
    s->has_target = true;
    memcpy(s->target, (const uint8_t[6]){ 0x10, 0x20, 0x30, 0x40, 0x50, 0x01 }, 6);
    s->bonded = 0x2;
}

static int test_search_doc(void)
{
    web_search_t s;
    char buf[8192];
    /* never searched */
    memset(&s, 0, sizeof(s));
    size_t n = web_json_search(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strcmp(buf, "{\"state\":\"idle\",\"why\":\"\",\"seq\":0,\"dropped\":0,\"target\":null,"
                      "\"devices\":[],\"truncated\":false}") == 0);

    /* a name with quotes, backslash and control characters */
    search_sample(&s, 2, "Box \"A\"\\\x02\n");
    n = web_json_search(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"name\":\"Box \\\"A\\\"\\\\\\u0002\\u000a\"") != NULL);
    CHECK(strstr(buf, "{\"addr\":\"10:20:30:40:50:01\",\"name\":\"Box \\\"A\\\"\\\\\\u0002\\u000a\",\"rssi\":-41,"
                      "\"cod\":\"0x240404\",\"sink\":true,\"target\":true,\"bonded\":true}") != NULL);
    CHECK(strstr(buf, "\"cod\":\"0x5a020c\",\"sink\":false,\"target\":false,\"bonded\":false") != NULL);
    CHECK(strstr(buf, "\"state\":\"finished\"") != NULL);

    /* unknown signal and class */
    memset(&s, 0, sizeof(s));
    bt_disc_req_t r = { .ready = true };
    bt_disc_begin(&s.list, &r);
    bt_disc_add(&s.list, (const uint8_t[6]){ 1, 2, 3, 4, 5, 6 }, NULL, -128, 0);
    n = web_json_search(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"name\":\"\",\"rssi\":null,\"cod\":null,\"sink\":false") != NULL);
    CHECK(strstr(buf, "\"state\":\"searching\"") != NULL);

    /* refused, with the reason */
    r.streaming = true;
    bt_disc_end(&s.list, BT_DISC_WHY_NONE);
    bt_disc_begin(&s.list, &r);
    n = web_json_search(&s, buf, sizeof(buf));
    CHECK(strstr(buf, "\"state\":\"refused\",\"why\":\"audio is streaming; a search disturbs playback\"") != NULL);
    return result("search_doc");
}

/* A full list with the longest names: devices that do not fit are left out
 * whole, the document stays valid at every buffer size from the minimum. */
static int test_search_many(void)
{
    web_search_t s;
    char name[BT_DISC_NAME_MAX];
    memset(name, '"', sizeof(name) - 1);   /* every byte escaped */
    name[sizeof(name) - 1] = '\0';
    search_sample(&s, BT_DISC_LIST_MAX + 5, name);
    CHECK(s.list.n == BT_DISC_LIST_MAX && s.list.dropped == 5);
    static char full[16384];
    const size_t n = web_json_search(&s, full, sizeof(full));
    CHECK(n > 0 && json_balanced(full));
    CHECK(strstr(full, "\"dropped\":5") != NULL);
    CHECK(strstr(full, "\"truncated\":false") != NULL);
    unsigned count = 0;
    for (const char *p = full; (p = strstr(p, "{\"addr\":")) != NULL; p++) {
        count++;
    }
    CHECK(count == BT_DISC_LIST_MAX);

    enum { GUARD = 16 };
    char *buf = malloc(n + 1 + GUARD);
    unsigned last = 0;
    for (size_t cap = WEB_SEARCH_MIN; cap <= n + 1; cap++) {
        memset(buf, 0xA5, n + 1 + GUARD);
        size_t r = web_json_search(&s, buf, cap);
        for (size_t i = cap; i < cap + GUARD; i++) {
            if ((unsigned char)buf[i] != 0xA5) {
                fprintf(stderr, "cap %zu: wrote at %zu\n", cap, i);
                failures++;
                break;
            }
        }
        CHECK(r > 0 && r < cap && json_balanced(buf));
        unsigned k = 0;
        for (const char *p = buf; (p = strstr(p, "{\"addr\":")) != NULL; p++) {
            k++;
        }
        CHECK(k >= last);   /* more room never lists fewer */
        last = k;
        CHECK((strstr(buf, "\"truncated\":true") != NULL) == (k < BT_DISC_LIST_MAX));
        if (failures) {
            fprintf(stderr, "cap %zu: %s\n", cap, buf);
            break;
        }
    }
    CHECK(last == BT_DISC_LIST_MAX);
    /* below the minimum: 0 or a valid document, never more than cap */
    for (size_t cap = 0; cap < WEB_SEARCH_MIN; cap++) {
        size_t r = web_json_search(&s, buf, cap);
        CHECK(r == 0 || (r < cap && json_balanced(buf)));
    }
    free(buf);
    return result("search_many");
}

static int test_parse_search(void)
{
    bool f = true;
#define PS(b) web_parse_search(b, strlen(b), &f)
    CHECK(PS("{}") == WEB_SET_OK && !f);
    CHECK(PS(" { } ") == WEB_SET_OK && !f);
    CHECK(PS("{\"force\":true}") == WEB_SET_OK && f);
    CHECK(PS("{ \"force\" : false }") == WEB_SET_OK && !f);
    CHECK(PS("{\"force\":\"true\"}") == WEB_SET_BAD_VALUE && !f);
    CHECK(PS("{\"force\":1}") == WEB_SET_BAD_VALUE);
    CHECK(PS("{\"force\":tru}") == WEB_SET_BAD_VALUE);
    CHECK(PS("{\"force\":truex}") == WEB_SET_BAD_JSON);
    CHECK(PS("{\"go\":true}") == WEB_SET_UNKNOWN_KEY);
    CHECK(PS("{\"force\":true,\"x\":1}") == WEB_SET_BAD_JSON);
    CHECK(PS("{}x") == WEB_SET_BAD_JSON);
    CHECK(PS("") == WEB_SET_BAD_JSON);
    CHECK(PS("[]") == WEB_SET_BAD_JSON);
    CHECK(web_parse_search(NULL, 0, &f) == WEB_SET_BAD_JSON);
    {
        const char nul[] = "{}\0";
        CHECK(web_parse_search(nul, sizeof(nul), &f) == WEB_SET_BAD_JSON);
    }
#undef PS
    return result("parse_search");
}


/* GET /api/speaker/known: the current one marked, the link, codec and control as given. */
static int test_known_doc(void)
{
    web_known_list_t k;
    char buf[4096];
    memset(&k, 0, sizeof(k));
    size_t n = web_json_known(&k, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strcmp(buf, "{\"max\":15,\"state\":\"?\",\"target\":null,\"list\":[],\"truncated\":false}") == 0);

    k.has_target = true;
    memcpy(k.target, SPK, 6);
    k.state = "connecting";
    k.n = 3;
    memcpy(k.e[0].addr, SPK, 6);
    strcpy(k.e[0].name, "Kitchen \"Boom\"");
    k.e[0].codec = WEB_CODEC_APTX_HD;
    k.e[0].control = WEB_KNOWN_CTL_MATCHED;
    k.e[0].order = 9;
    memcpy(k.e[1].addr, (const uint8_t[6]){ 1, 2, 3, 4, 5, 6 }, 6);
    k.e[1].codec = 77;     /* not a codec: shown as unknown */
    k.e[1].control = 9;    /* not a value: shown as unknown */
    k.e[1].order = 4;
    memcpy(k.e[2].addr, (const uint8_t[6]){ 1, 2, 3, 4, 5, 7 }, 6);
    memset(k.e[2].name, 'x', sizeof(k.e[2].name));   /* no NUL: cut at the field */
    k.e[2].codec = WEB_CODEC_LDAC;
    k.e[2].control = WEB_KNOWN_CTL_NONE;
    k.e[2].order = 1;
    n = web_json_known(&k, buf, sizeof(buf));
    CHECK(n > 0 && n == strlen(buf) && json_balanced(buf));
    CHECK(strstr(buf, "\"state\":\"connecting\",\"target\":\"12:34:56:ab:cd:ef\"") != NULL);
    CHECK(strstr(buf, "{\"addr\":\"12:34:56:ab:cd:ef\",\"name\":\"Kitchen \\\"Boom\\\"\",\"codec\":\"aptxhd\","
                      "\"control\":\"yes\",\"order\":9,\"target\":true,\"link\":false}") != NULL);
    CHECK(strstr(buf, "{\"addr\":\"01:02:03:04:05:06\",\"name\":\"\",\"codec\":null,\"control\":null,\"order\":4,"
                      "\"target\":false,\"link\":false}") != NULL);
    CHECK(strstr(buf, "\"codec\":\"ldac\",\"control\":\"no\",\"order\":1") != NULL);
    CHECK(strstr(buf, "xxx\",") != NULL && strstr(buf, "\"truncated\":false}") != NULL);

    /* the link with another known speaker than the target */
    k.link_up = true;
    memcpy(k.link_addr, k.e[1].addr, 6);
    n = web_json_known(&k, buf, sizeof(buf));
    CHECK(strstr(buf, "\"order\":9,\"target\":true,\"link\":false") != NULL);
    CHECK(strstr(buf, "\"order\":4,\"target\":false,\"link\":true") != NULL);
    return result("known_doc");
}

/* A full list with the longest names: entries that do not fit are left out
 * whole, the document stays valid at every buffer size from the minimum;
 * a full list fits the page's answer buffer. */
static int test_known_truncation(void)
{
    web_known_list_t k;
    memset(&k, 0, sizeof(k));
    k.state = "streaming";
    k.n = WEB_KNOWN_MAX + 3;   /* more than the bound: only the bound is read */
    for (unsigned i = 0; i < WEB_KNOWN_MAX; i++) {
        memcpy(k.e[i].addr, (const uint8_t[6]){ 9, 9, 9, 9, 9, (uint8_t)i }, 6);
        memset(k.e[i].name, '"', WEB_KNOWN_NAME_MAX - 1);   /* every byte escaped */
        k.e[i].codec = WEB_CODEC_LDAC;
        k.e[i].control = WEB_KNOWN_CTL_MATCHED;
        k.e[i].order = 0xffffffffu - i;
    }
    static char full[8192];
    const size_t nf = web_json_known(&k, full, sizeof(full));
    CHECK(nf > 0 && nf < 4096 && json_balanced(full));
    CHECK(strstr(full, "\"truncated\":false}") != NULL);
    unsigned entries = 0;
    for (const char *p = full; (p = strstr(p, "{\"addr\"")) != NULL; p++) {
        entries++;
    }
    CHECK(entries == WEB_KNOWN_MAX);
    static char buf[8192];
    size_t min_ok = 0;
    for (size_t cap = 1; cap <= nf + 1; cap++) {
        const size_t n = web_json_known(&k, buf, cap);
        if (n == 0) {
            CHECK(min_ok == 0);   /* once it fits, every larger buffer fits */
            continue;
        }
        if (min_ok == 0) {
            min_ok = cap;
        }
        CHECK(n < cap && n == strlen(buf) && json_balanced(buf));
        CHECK(cap > nf ? strcmp(buf, full) == 0 : strstr(buf, "\"truncated\":true}") != NULL);
    }
    CHECK(min_ok > 0);
    return result("known_truncation");
}

static int test_parse_choose(void)
{
    uint8_t a[6];
#define PC(b) web_parse_choose(b, strlen(b), a)
    CHECK(PC("{\"addr\":\"12:34:56:AB:cd:ef\"}") == WEB_SET_OK);
    CHECK(memcmp(a, SPK, 6) == 0);
    CHECK(PC(" {\"addr\" : \"ff:ff:ff:ff:ff:ff\"} ") == WEB_SET_OK && a[0] == 0xff && a[5] == 0xff);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd\"}") == WEB_SET_BAD_VALUE);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd:eg\"}") == WEB_SET_BAD_VALUE);
    CHECK(PC("{\"addr\":\"12-34-56-ab-cd-ef\"}") == WEB_SET_BAD_VALUE);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd:ef:\"}") == WEB_SET_BAD_VALUE);
    CHECK(a[0] == 0 && a[5] == 0);   /* nothing left from a refused request */
    CHECK(PC("{\"name\":\"x\"}") == WEB_SET_UNKNOWN_KEY);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd:ef\",\"name\":\"x\"}") == WEB_SET_BAD_JSON);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd:ef\"") == WEB_SET_BAD_JSON);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd:ef:00:00:00:00:00:00\"}") == WEB_SET_BAD_JSON);
    CHECK(PC("{\"addr\":\"12:34:56:ab:cd:\\u0065\"}") == WEB_SET_BAD_JSON);
#undef PC
    return result("parse_choose");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "speaker_full", test_speaker_full },         { "speaker_unknown", test_speaker_unknown },
        { "speaker_truncation", test_speaker_truncation }, { "codec_why", test_codec_why },
        { "search_doc", test_search_doc },             { "search_many", test_search_many },
        { "parse_search", test_parse_search },         { "parse_choose", test_parse_choose },
        { "known_doc", test_known_doc },               { "known_truncation", test_known_truncation },
    };
    if (argc != 2) {
        fprintf(stderr, "usage: %s TEST\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            return tests[i].fn();
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
