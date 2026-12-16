/*
 * Host tests for the speaker settings document and request of the status
 * page (GET and POST /api/speaker/ctl) in components/web_ui/core/web_json.c:
 * the document for two different descriptions, its truncation, the image
 * without speaker control, and the parsing and checking of a write against
 * the description the page read; a codec-mode switch whose write restarts
 * the speaker.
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

/* A speaker with a nine-band curve of -6..+6 dB in 1 dB steps, six presets
 * and a volume of 0..16. */
static const uint16_t NINE_HZ[9] = { 80, 150, 300, 500, 700, 1000, 5000, 8000, 12000 };
static const web_spk_choice_t SIX[6] = {
    { 0, "bass-off" }, { 1, "voice" }, { 2, "heavy" }, { 3, "classic" }, { 4, "original" }, { 255, "custom" },
};

static void sample_nine(web_spkctl_t *s)
{
    memset(s, 0, sizeof(*s));
    s->compiled = true;
    s->writes = true;
    s->link_up = true;
    s->driver = "drv-a";
    s->query = WEB_SPK_Q_OK;
    s->query_age_s = 42;
    s->refresh_s = 600;
    web_spk_value_t *v = s->cap;
    v[WEB_SPK_MODEL].valid = true;
    strcpy(v[WEB_SPK_MODEL].text, "Model \"X\"");
    v[WEB_SPK_MODEL].age_s = 42;
    v[WEB_SPK_FIRMWARE].valid = true;
    strcpy(v[WEB_SPK_FIRMWARE].text, "01.23");
    v[WEB_SPK_FIRMWARE].age_s = 42;
    v[WEB_SPK_BATTERY].valid = true;
    v[WEB_SPK_BATTERY].n_cells = 1;
    v[WEB_SPK_BATTERY].cells[0].name = "battery";
    v[WEB_SPK_BATTERY].cells[0].percent = 80;
    v[WEB_SPK_BATTERY].cells[0].charging = -1;
    v[WEB_SPK_BATTERY].age_s = 42;
    v[WEB_SPK_VOLUME].valid = true;
    v[WEB_SPK_VOLUME].v = 9;
    v[WEB_SPK_VOLUME].has_range = true;
    v[WEB_SPK_VOLUME].max = 16;
    v[WEB_SPK_VOLUME].age_s = 42;
    v[WEB_SPK_EQ_PRESET].valid = true;
    v[WEB_SPK_EQ_PRESET].v = 255;
    v[WEB_SPK_EQ_PRESET].name = "custom";
    v[WEB_SPK_EQ_PRESET].age_s = 3;
    v[WEB_SPK_EQ_CURVE].valid = true;
    v[WEB_SPK_EQ_CURVE].n = 9;
    for (int i = 0; i < 9; i++) {
        v[WEB_SPK_EQ_CURVE].list[i] = (int16_t)((i - 4) * 10);
    }
    v[WEB_SPK_EQ_CURVE].age_s = WEB_SPK_AGE_NONE;

    web_spk_setting_t *st = s->set;
    st[WEB_SPK_VOLUME] = (web_spk_setting_t){ .kind = WEB_SPK_KIND_INT, .min = 0, .max = 16, .step = 1, .unit = "step" };
    st[WEB_SPK_EQ_PRESET].kind = WEB_SPK_KIND_CHOICE;
    st[WEB_SPK_EQ_PRESET].n_choices = 6;
    memcpy(st[WEB_SPK_EQ_PRESET].choices, SIX, sizeof(SIX));
    st[WEB_SPK_EQ_CURVE] = (web_spk_setting_t){ .kind = WEB_SPK_KIND_BANDS, .min = -60, .max = 60, .step = 10, .n_bands = 9 };
    memcpy(st[WEB_SPK_EQ_CURVE].band_hz, NINE_HZ, sizeof(NINE_HZ));
    s->has_last = true;
    s->last_cap = WEB_SPK_EQ_PRESET;
    s->last_result = "confirmed";
    s->last_age_s = 3;
}

/* Another model: five bands of -12..+12 dB in 0.5 dB steps, three presets, no volume setting. */
static const uint16_t FIVE_HZ[5] = { 60, 250, 1000, 4000, 16000 };
static const web_spk_choice_t THREE[3] = { { 7, "flat" }, { 8, "night" }, { -1, "user" } };

static void sample_five(web_spkctl_t *s)
{
    memset(s, 0, sizeof(*s));
    s->compiled = true;
    s->writes = true;
    s->link_up = true;
    s->driver = "drv-b";
    s->query = WEB_SPK_Q_OK;
    s->query_age_s = 1;
    s->refresh_s = 600;
    /* a device of three batteries and two firmware versions */
    s->cap[WEB_SPK_FIRMWARE].valid = true;
    strcpy(s->cap[WEB_SPK_FIRMWARE].text, "01.02");
    s->cap[WEB_SPK_FIRMWARE].age_s = 700;
    s->cap[WEB_SPK_FIRMWARE2].valid = true;
    strcpy(s->cap[WEB_SPK_FIRMWARE2].text, "01.03");
    s->cap[WEB_SPK_FIRMWARE2].age_s = 700;
    web_spk_value_t *b = &s->cap[WEB_SPK_BATTERY];
    b->valid = true;
    b->n_cells = 3;
    b->cells[0].name = "left";
    b->cells[0].percent = 40;
    b->cells[0].charging = 1;
    b->cells[1].name = "right";
    b->cells[1].percent = 60;
    b->cells[1].charging = 0;
    b->cells[2].name = "case";
    b->cells[2].percent = 100;
    b->cells[2].charging = -1;
    b->age_s = 700;
    s->cap[WEB_SPK_EQ_CURVE].valid = true;
    s->cap[WEB_SPK_EQ_CURVE].n = 5;
    s->cap[WEB_SPK_EQ_CURVE].age_s = 1;
    web_spk_setting_t *st = s->set;
    st[WEB_SPK_EQ_PRESET].kind = WEB_SPK_KIND_CHOICE;
    st[WEB_SPK_EQ_PRESET].n_choices = 3;
    memcpy(st[WEB_SPK_EQ_PRESET].choices, THREE, sizeof(THREE));
    st[WEB_SPK_EQ_CURVE] = (web_spk_setting_t){ .kind = WEB_SPK_KIND_BANDS, .min = -120, .max = 120, .step = 5, .n_bands = 5 };
    memcpy(st[WEB_SPK_EQ_CURVE].band_hz, FIVE_HZ, sizeof(FIVE_HZ));
}

static int test_doc_nine(void)
{
    web_spkctl_t s;
    sample_nine(&s);
    char buf[4096];
    size_t n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && n == strlen(buf) && json_balanced(buf));
    CHECK(strstr(buf, "{\"compiled\":true,\"writes\":true,\"link\":true,\"driver\":\"drv-a\"") == buf);
    CHECK(strstr(buf, "\"query\":{\"result\":\"ok\",\"running\":false,\"age\":42}") != NULL);
    CHECK(strstr(buf, "\"refresh_s\":600") != NULL);
    CHECK(strstr(buf, "\"model\":{\"v\":\"Model \\\"X\\\"\",\"age\":42}") != NULL);
    CHECK(strstr(buf, "\"firmware\":{\"v\":\"01.23\",\"age\":42}") != NULL);
    CHECK(strstr(buf, "\"battery\":{\"v\":[{\"cell\":\"battery\",\"pct\":80}],\"age\":42}") != NULL);
    CHECK(strstr(buf, "firmware2") == NULL);
    CHECK(strstr(buf, "\"volume\":{\"v\":9,\"min\":0,\"max\":16,\"age\":42}") != NULL);
    CHECK(strstr(buf, "\"eq_preset\":{\"v\":255,\"name\":\"custom\",\"age\":3}") != NULL);
    CHECK(strstr(buf, "\"eq_curve\":{\"v\":[-40,-30,-20,-10,0,10,20,30,40],\"age\":null}") != NULL);
    CHECK(strstr(buf, "\"volume\":{\"kind\":\"int\",\"min\":0,\"max\":16,\"step\":1,\"unit\":\"step\"}") != NULL);
    CHECK(strstr(buf, "\"eq_preset\":{\"kind\":\"choice\",\"choices\":[{\"id\":0,\"name\":\"bass-off\"},") != NULL);
    CHECK(strstr(buf, "{\"id\":255,\"name\":\"custom\"}]}") != NULL);
    CHECK(strstr(buf, "\"eq_curve\":{\"kind\":\"bands\",\"hz\":[80,150,300,500,700,1000,5000,8000,12000],"
                      "\"min\":-60,\"max\":60,\"step\":10,\"unit\":\"dB/10\"}") != NULL);
    CHECK(strstr(buf, "\"last\":{\"cap\":\"eq_preset\",\"result\":\"confirmed\",\"age\":3}}") != NULL);
    CHECK(strstr(buf, "serial") == NULL);
    /* a write still running, no driver name, a query never run */
    s.last_pending = true;
    s.last_age_s = 1;
    s.driver = "";
    s.query = WEB_SPK_Q_NONE;
    s.query_running = true;
    s.query_age_s = WEB_SPK_AGE_NONE;
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"driver\":null") != NULL);
    CHECK(strstr(buf, "\"query\":{\"result\":\"none\",\"running\":true,\"age\":null}") != NULL);
    CHECK(strstr(buf, "\"last\":{\"cap\":\"eq_preset\",\"result\":\"pending\",\"age\":1}}") != NULL);
    return result("spkctl_doc_nine");
}

static int test_doc_five(void)
{
    web_spkctl_t s;
    sample_five(&s);
    char buf[2048];
    size_t n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"caps\":{\"firmware\":{\"v\":\"01.02\",\"age\":700},"
                      "\"battery\":{\"v\":[{\"cell\":\"left\",\"pct\":40,\"charging\":true},"
                      "{\"cell\":\"right\",\"pct\":60,\"charging\":false},{\"cell\":\"case\",\"pct\":100}],"
                      "\"age\":700},\"eq_curve\":{\"v\":[0,0,0,0,0],\"age\":1},"
                      "\"firmware2\":{\"v\":\"01.03\",\"age\":700}}") != NULL);
    CHECK(strstr(buf, "\"set\":{\"eq_preset\":{\"kind\":\"choice\",\"choices\":[{\"id\":7,\"name\":\"flat\"},"
                      "{\"id\":8,\"name\":\"night\"},{\"id\":-1,\"name\":\"user\"}]},\"eq_curve\":{\"kind\":\"bands\","
                      "\"hz\":[60,250,1000,4000,16000],\"min\":-120,\"max\":120,\"step\":5,\"unit\":\"dB/10\"}}") != NULL);
    CHECK(strstr(buf, "\"volume\"") == NULL);   /* not described: no volume control */
    CHECK(strstr(buf, "\"last\":null}") != NULL);
    /* no driver matched: no capability, no setting */
    memset(&s, 0, sizeof(s));
    s.compiled = true;
    s.link_up = true;
    s.query = WEB_SPK_Q_NO_DRIVER;
    s.query_age_s = 5;
    s.refresh_s = 600;
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strcmp(buf, "{\"compiled\":true,\"writes\":false,\"link\":true,\"driver\":null,\"query\":{\"result\":\"no-driver\","
                      "\"running\":false,\"age\":5},\"refresh_s\":600,\"caps\":{},\"set\":{},\"last\":null}") == 0);
    /* not identified yet: asked again soon, a retry running */
    s.query = WEB_SPK_Q_IDENTIFYING;
    s.query_running = true;
    s.query_age_s = 3;
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"query\":{\"result\":\"identifying\",\"running\":true,\"age\":3}") != NULL);
    return result("spkctl_doc_five");
}

static int test_not_compiled(void)
{
    web_spkctl_t s;
    sample_nine(&s);
    s.compiled = false;   /* nothing else is written */
    char buf[64];
    CHECK(web_json_spkctl(&s, buf, sizeof(buf)) == strlen("{\"compiled\":false}"));
    CHECK(strcmp(buf, "{\"compiled\":false}") == 0);
    CHECK(web_json_spkctl(&s, buf, 10) == 0);
    return result("spkctl_not_compiled");
}

static int test_truncation(void)
{
    web_spkctl_t s;
    sample_nine(&s);
    char full[4096];
    const size_t len = web_json_spkctl(&s, full, sizeof(full));
    CHECK(len > 0);
    char *buf = malloc(len + 16);
    for (size_t cap = 0; cap <= len + 1; cap++) {
        memset(buf, 'x', len + 16);
        size_t r = web_json_spkctl(&s, buf, cap);
        if (cap <= len) {
            CHECK(r == 0);
        } else {
            CHECK(r == len && strcmp(buf, full) == 0);
        }
        if (cap > 0) {
            CHECK(strlen(buf) < cap);   /* terminated inside the buffer */
        }
        CHECK(buf[cap] == 'x' || cap == 0);   /* nothing written past cap */
        if (failures) {
            fprintf(stderr, "cap %zu\n", cap);
            break;
        }
    }
    free(buf);
    return result("spkctl_truncation");
}

static int test_check(void)
{
    web_spk_setting_t s = { .kind = WEB_SPK_KIND_INT, .min = -5, .max = 7, .step = 3 };
    web_spk_req_t r = { .n = 1 };
    r.v[0] = -5;
    CHECK(web_spk_check(&s, &r));
    r.v[0] = 7;
    CHECK(web_spk_check(&s, &r));
    r.v[0] = 6;
    CHECK(!web_spk_check(&s, &r));   /* not min plus a multiple of step */
    r.v[0] = 10;
    CHECK(!web_spk_check(&s, &r));
    r.v[0] = -8;
    CHECK(!web_spk_check(&s, &r));
    r.v[0] = 1;
    r.n = 2;
    CHECK(!web_spk_check(&s, &r));
    r.n = 1;
    s.step = 0;
    CHECK(!web_spk_check(&s, &r));   /* a broken description allows nothing */
    s.step = 1;
    s.min = 8;
    CHECK(!web_spk_check(&s, &r));
    s.kind = WEB_SPK_KIND_NONE;
    CHECK(!web_spk_check(&s, &r));
    CHECK(!web_spk_check(NULL, &r));
    web_spk_setting_t b = { .kind = WEB_SPK_KIND_BANDS, .min = -60, .max = 60, .step = 10, .n_bands = 0 };
    r.n = 0;
    CHECK(!web_spk_check(&b, &r));   /* no bands described */
    return result("spkctl_check");
}

static int test_parse_nine(void)
{
    web_spkctl_t s;
    sample_nine(&s);
    web_spk_req_t r;
#define P(b) web_parse_spk_set(b, strlen(b), s.set, &r)
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":255}") == WEB_SPK_REQ_OK && r.cap == WEB_SPK_EQ_PRESET && r.n == 1 &&
          r.v[0] == 255);
    CHECK(P(" { \"value\" : 2 , \"cap\" : \"eq_preset\" } ") == WEB_SPK_REQ_OK && r.v[0] == 2);
    CHECK(P("{\"cap\":\"volume\",\"value\":16}") == WEB_SPK_REQ_OK && r.cap == WEB_SPK_VOLUME && r.v[0] == 16);
    CHECK(P("{\"cap\":\"volume\",\"value\":0}") == WEB_SPK_REQ_OK && r.v[0] == 0);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[-60,-30,0,10,20,30,40,50,60]}") == WEB_SPK_REQ_OK &&
          r.cap == WEB_SPK_EQ_CURVE && r.n == 9 && r.v[0] == -60 && r.v[8] == 60);
    /* values the description does not allow */
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":5}") == WEB_SPK_REQ_BAD_VALUE && r.n == 0);
    CHECK(P("{\"cap\":\"volume\",\"value\":17}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":-1}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":[9]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":5}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,0,0,0,0,0,0]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,0,0,0,0,0,0,0,0]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,0,0,5,0,0,0,0]}") == WEB_SPK_REQ_BAD_VALUE);   /* off the step */
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,0,0,70,0,0,0,0]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,0,0,0,0,0,0,0,0,0,0,0]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":9.0}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":9e0}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":09}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":\"9\"}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":-}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":40000}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":99999999999}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"value\":true,\"cap\":\"volume\"}") == WEB_SPK_REQ_BAD_VALUE);
    /* capabilities */
    CHECK(P("{\"cap\":\"battery\",\"value\":50}") == WEB_SPK_REQ_NOT_SETTABLE);
    CHECK(P("{\"cap\":\"firmware\",\"value\":1}") == WEB_SPK_REQ_NOT_SETTABLE);
    CHECK(P("{\"cap\":\"serial\",\"value\":1}") == WEB_SPK_REQ_UNKNOWN_CAP);
    CHECK(P("{\"cap\":\"bass\",\"value\":1}") == WEB_SPK_REQ_UNKNOWN_CAP);
    CHECK(P("{\"cap\":\"bass\",\"value\":\"x\"}") == WEB_SPK_REQ_UNKNOWN_CAP);
    /* structure */
    CHECK(P("{\"cap\":\"volume\"}") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"value\":9}") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"cap\":\"volume\",\"value\":9,\"x\":1}") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"cap\":\"volume\",\"cap\":\"volume\"}") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"cap\":\"volume\",\"value\":9}x") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"cap\":\"volume\" \"value\":9}") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"cap\":\"vol\\u0075me\",\"value\":9}") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,0,0,0,0,0,0,0}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("") == WEB_SPK_REQ_BAD_JSON);
    CHECK(P("[]") == WEB_SPK_REQ_BAD_JSON);
    CHECK(web_parse_spk_set(NULL, 0, s.set, &r) == WEB_SPK_REQ_BAD_JSON);
    {
        const char nul[] = "{\"cap\":\"volume\",\"value\":9}\0";
        CHECK(web_parse_spk_set(nul, sizeof(nul), s.set, &r) == WEB_SPK_REQ_BAD_JSON);
    }
    {
        char big[WEB_SET_BODY_MAX + 8];
        memset(big, ' ', sizeof(big));
        memcpy(big + sizeof(big) - 28, "{\"cap\":\"volume\",\"value\":9}", 27);
        CHECK(web_parse_spk_set(big, sizeof(big) - 1, s.set, &r) == WEB_SPK_REQ_BAD_JSON);
    }
    /* nothing identified: every setting is refused */
    memset(s.set, 0, sizeof(s.set));
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":255}") == WEB_SPK_REQ_NOT_SETTABLE);
    CHECK(P("{\"cap\":\"volume\",\"value\":9}") == WEB_SPK_REQ_NOT_SETTABLE);
    CHECK(strcmp(web_spk_req_text(WEB_SPK_REQ_OK), "ok") == 0 && strlen(web_spk_req_text(WEB_SPK_REQ_BAD_VALUE)) > 10);
#undef P
    return result("spkctl_parse_nine");
}

/* The same requests against the other model's description. */
static int test_parse_five(void)
{
    web_spkctl_t s;
    sample_five(&s);
    web_spk_req_t r;
#define P(b) web_parse_spk_set(b, strlen(b), s.set, &r)
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[-120,-5,0,115,120]}") == WEB_SPK_REQ_OK && r.n == 5 && r.v[1] == -5 &&
          r.v[4] == 120);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[-60,-30,0,10,20,30,40,50,60]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,3,0,0]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_curve\",\"value\":[0,0,125,0,0]}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":-1}") == WEB_SPK_REQ_OK && r.v[0] == -1);
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":8}") == WEB_SPK_REQ_OK);
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":255}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"eq_preset\",\"value\":0}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"volume\",\"value\":9}") == WEB_SPK_REQ_NOT_SETTABLE);
#undef P
    return result("spkctl_parse_five");
}

/* A codec-mode switch with three choices whose write restarts the speaker,
 * and the result of such a write after the link went down and up again. */
static const web_spk_choice_t MODES[3] = { { 0, "standard" }, { 2, "hq-a" }, { 5, "hq-b" } };

static int test_codec_mode(void)
{
    web_spkctl_t s;
    sample_five(&s);
    s.cap[WEB_SPK_HQ_CODEC].valid = true;
    s.cap[WEB_SPK_HQ_CODEC].v = 2;
    s.cap[WEB_SPK_HQ_CODEC].name = "hq-a";
    s.cap[WEB_SPK_HQ_CODEC].age_s = 4;
    web_spk_setting_t *m = &s.set[WEB_SPK_HQ_CODEC];
    m->kind = WEB_SPK_KIND_CHOICE;
    m->restarts = true;
    m->n_choices = 3;
    memcpy(m->choices, MODES, sizeof(MODES));
    s.has_last = true;
    s.last_cap = WEB_SPK_HQ_CODEC;
    s.last_result = "restarting";
    s.last_age_s = 30;
    char buf[2048];
    size_t n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"hq_codec\":{\"v\":2,\"name\":\"hq-a\",\"age\":4}") != NULL);
    CHECK(strstr(buf, "\"hq_codec\":{\"kind\":\"choice\",\"choices\":[{\"id\":0,\"name\":\"standard\"},"
                      "{\"id\":2,\"name\":\"hq-a\"},{\"id\":5,\"name\":\"hq-b\"}],\"restarts\":true}") != NULL);
    /* the flag is written only where it is set */
    CHECK(strstr(buf, "\"eq_preset\":{\"kind\":\"choice\",\"choices\":[{\"id\":7,\"name\":\"flat\"},"
                      "{\"id\":8,\"name\":\"night\"},{\"id\":-1,\"name\":\"user\"}]}") != NULL);
    CHECK(strstr(buf, "\"last\":{\"cap\":\"hq_codec\",\"result\":\"restarting\",\"age\":30}}") != NULL);
    m->kind = WEB_SPK_KIND_INT;   /* the flag on another kind */
    m->min = 0;
    m->max = 1;
    m->step = 1;
    m->unit = NULL;
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"hq_codec\":{\"kind\":\"int\",\"min\":0,\"max\":1,\"step\":1,\"unit\":null,"
                      "\"restarts\":true}") != NULL);
    m->kind = WEB_SPK_KIND_CHOICE;
    web_spk_req_t r;
#define P(b) web_parse_spk_set(b, strlen(b), s.set, &r)
    CHECK(P("{\"cap\":\"hq_codec\",\"value\":5}") == WEB_SPK_REQ_OK && r.cap == WEB_SPK_HQ_CODEC && r.v[0] == 5);
    CHECK(P("{\"cap\":\"hq_codec\",\"value\":0}") == WEB_SPK_REQ_OK && r.v[0] == 0);
    CHECK(P("{\"cap\":\"hq_codec\",\"value\":1}") == WEB_SPK_REQ_BAD_VALUE);
    CHECK(P("{\"cap\":\"hq_codec\",\"value\":[2]}") == WEB_SPK_REQ_BAD_VALUE);
    s.set[WEB_SPK_HQ_CODEC].kind = WEB_SPK_KIND_NONE;   /* a driver without the switch */
    CHECK(P("{\"cap\":\"hq_codec\",\"value\":2}") == WEB_SPK_REQ_NOT_SETTABLE);
#undef P
    CHECK(strcmp(web_spk_cap_name(WEB_SPK_HQ_CODEC), "hq_codec") == 0);
    /* A write the speaker's state does not allow, with the driver's reason. */
    s.last_result = "blocked";
    s.last_reason = "a \"reason\"";
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(n > 0 && json_balanced(buf));
    CHECK(strstr(buf, "\"last\":{\"cap\":\"hq_codec\",\"result\":\"blocked\",\"reason\":\"a \\\"reason\\\"\",\"age\":30}}") != NULL);
    s.last_pending = true;   /* no reason while pending */
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(strstr(buf, "reason") == NULL);
    /* Noise control: a choice like any other. */
    memset(&s, 0, sizeof(s));
    s.compiled = true;
    s.cap[WEB_SPK_NOISE_MODE].valid = true;
    s.cap[WEB_SPK_NOISE_MODE].v = 1;
    s.cap[WEB_SPK_NOISE_MODE].name = "transparency";
    s.cap[WEB_SPK_NOISE_MODE].age_s = 2;
    n = web_json_spkctl(&s, buf, sizeof(buf));
    CHECK(strstr(buf, "\"noise_mode\":{\"v\":1,\"name\":\"transparency\",\"age\":2}") != NULL);
    CHECK(strcmp(web_spk_cap_name(WEB_SPK_NOISE_MODE), "noise_mode") == 0);
    return result("spkctl_codec_mode");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "doc_nine", test_doc_nine },     { "doc_five", test_doc_five },   { "not_compiled", test_not_compiled },
        { "truncation", test_truncation }, { "check", test_check },         { "parse_nine", test_parse_nine },
        { "parse_five", test_parse_five }, { "codec_mode", test_codec_mode },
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
