/*
 * Host tests for the page's access check (Basic password, the decision)
 * and its configuration part: the requests that carry secrets, the
 * settings it changes, and the configuration document, which must never
 * hold a secret (checked with marker values in every source).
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

static bool all_zero(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0) {
            return false;
        }
    }
    return true;
}

static int test_auth(void)
{
    web_auth_in_t in = { 0 };
    CHECK(web_auth_decide(&in) == WEB_AUTH_OPEN);            /* no key stored: open (first set-up) */
    in.locked = true;
    CHECK(web_auth_decide(&in) == WEB_AUTH_OPEN);
    in = (web_auth_in_t){ .key_set = true };
    CHECK(web_auth_decide(&in) == WEB_AUTH_ASK);
    in.given = true;
    CHECK(web_auth_decide(&in) == WEB_AUTH_WRONG);
    in.key_ok = true;
    CHECK(web_auth_decide(&in) == WEB_AUTH_OK);
    in.locked = true;                                        /* not even the right key during the wait */
    CHECK(web_auth_decide(&in) == WEB_AUTH_LOCKED);
    in.ap_trusted = true;
    CHECK(web_auth_decide(&in) == WEB_AUTH_OPEN);
    return result("auth");
}

static int test_basic(void)
{
    char k[WEB_KEY_MAX];
    CHECK(web_basic_password("Basic dXNlcjpzZWNyZXQta2V5", k, sizeof(k)) && strcmp(k, "secret-key") == 0);
    CHECK(web_basic_password("basic   OnNlY3JldC1rZXk=", k, sizeof(k)) && strcmp(k, "secret-key") == 0);   /* ":secret-key" */
    CHECK(web_basic_password("Basic YTpiOmM=", k, sizeof(k)) && strcmp(k, "b:c") == 0);   /* "a:b:c" */
    CHECK(web_basic_password("Basic YTpi", k, sizeof(k)) && strcmp(k, "b") == 0);
    CHECK(!web_basic_password("Basic dXNlcjo=", k, sizeof(k)) && k[0] == '\0');   /* "user:" no password */
    CHECK(!web_basic_password("Basic dXNlcg==", k, sizeof(k)));                   /* no colon */
    CHECK(!web_basic_password("Bearer dXNlcjpzZWNyZXQ=", k, sizeof(k)));
    CHECK(!web_basic_password("Basic dXNl*jpz", k, sizeof(k)) && all_zero(k, sizeof(k)));
    CHECK(!web_basic_password("Basic dXNlcjpz=ZWNy", k, sizeof(k)));             /* data after padding */
    CHECK(!web_basic_password("Basic YQBiOmM=", k, sizeof(k)));                   /* a NUL inside */
    CHECK(!web_basic_password(NULL, k, sizeof(k)));
    CHECK(!web_basic_password("", k, sizeof(k)));
    /* a password longer than the buffer */
    char small[4];
    CHECK(!web_basic_password("Basic dXNlcjpzZWNyZXQta2V5", small, sizeof(small)) && all_zero(small, sizeof(small)));
    /* a header far longer than any key */
    char big[600] = "Basic ";
    memset(big + 6, 'Q', sizeof(big) - 7);
    big[sizeof(big) - 1] = '\0';
    CHECK(!web_basic_password(big, k, sizeof(k)) && k[0] == '\0');
    return result("basic");
}

#define PW(b) web_parse_wifi(b, strlen(b), ssid, pass)

static int test_parse_wifi(void)
{
    char ssid[WEB_SSID_MAX], pass[WEB_PASS_MAX];
    CHECK(PW("{\"ssid\":\"Flat 2\",\"password\":\"correct horse\"}") == WEB_SET_OK);
    CHECK(strcmp(ssid, "Flat 2") == 0 && strcmp(pass, "correct horse") == 0);
    CHECK(PW("{ \"password\" : \"\" , \"ssid\" : \"Open\" }") == WEB_SET_OK && pass[0] == '\0');   /* open network */
    CHECK(PW("{\"ssid\":\"say \\\"hi\\\" \\\\ \\u00e9\",\"password\":\"p\\\"ss\\\\word\"}") == WEB_SET_OK);
    CHECK(strcmp(ssid, "say \"hi\" \\ \xc3\xa9") == 0 && strcmp(pass, "p\"ss\\word") == 0);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}") ==
          WEB_SET_OK);   /* 64 hex digits */

    /* refusals wipe both outputs */
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"short\"}") == WEB_SET_BAD_VALUE);
    CHECK(all_zero(ssid, sizeof(ssid)) && all_zero(pass, sizeof(pass)));
    CHECK(PW("{\"ssid\":\"\",\"password\":\"long enough\"}") == WEB_SET_BAD_VALUE);
    CHECK(PW("{\"ssid\":\"0123456789abcdef0123456789abcdef0\",\"password\":\"long enough\"}") == WEB_SET_BAD_VALUE);
    CHECK(all_zero(ssid, sizeof(ssid)) && all_zero(pass, sizeof(pass)));
    CHECK(PW("{\"ssid\":\"x\"}") == WEB_SET_BAD_VALUE);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\",\"ssid\":\"y\"}") == WEB_SET_BAD_JSON);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\",\"key\":\"y\"}") == WEB_SET_UNKNOWN_KEY);
    CHECK(all_zero(ssid, sizeof(ssid)) && all_zero(pass, sizeof(pass)));
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long\nenough\"}") == WEB_SET_BAD_VALUE);   /* raw control character */
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\\u0000\"}") == WEB_SET_BAD_VALUE);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\\ud800\"}") == WEB_SET_BAD_VALUE);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\\q\"}") == WEB_SET_BAD_VALUE);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\"") == WEB_SET_BAD_JSON);
    CHECK(PW("{\"ssid\":\"x\",\"password\":\"long enough\"}{}") == WEB_SET_BAD_JSON);
    CHECK(PW("{\"ssid\":\"x\" \"password\":\"long enough\"}") == WEB_SET_BAD_JSON);
    CHECK(PW("{}") == WEB_SET_BAD_VALUE);
    CHECK(all_zero(ssid, sizeof(ssid)) && all_zero(pass, sizeof(pass)));
    {
        char big[WEB_SET_BODY_MAX + 8];
        memset(big, ' ', sizeof(big));
        memcpy(big, "{\"ssid\":\"x\",\"password\":\"long enough\"}", 37);
        CHECK(web_parse_wifi(big, WEB_SET_BODY_MAX, ssid, pass) == WEB_SET_OK);
        CHECK(web_parse_wifi(big, WEB_SET_BODY_MAX + 1, ssid, pass) == WEB_SET_BAD_JSON);
    }
    return result("parse_wifi");
}

#define PK(b, e) web_parse_new_key(b, strlen(b), e, key)

static int test_parse_key(void)
{
    char key[WEB_KEY_MAX];
    CHECK(PK("{\"key\":\"new-key-123\",\"confirm\":\"new-key-123\"}", false) == WEB_SET_OK);
    CHECK(strcmp(key, "new-key-123") == 0);
    CHECK(PK("{\"confirm\":\"new-key-123\",\"key\":\"new-key-124\"}", false) == WEB_SET_MISMATCH);
    CHECK(all_zero(key, sizeof(key)));
    CHECK(PK("{\"key\":\"short\",\"confirm\":\"short\"}", false) == WEB_SET_BAD_VALUE && all_zero(key, sizeof(key)));
    CHECK(PK("{\"key\":\"\",\"confirm\":\"\"}", false) == WEB_SET_BAD_VALUE);
    CHECK(PK("{\"key\":\"\",\"confirm\":\"\"}", true) == WEB_SET_OK && key[0] == '\0');   /* an open access point */
    CHECK(PK("{\"key\":\"caf\\u00e9-key-1\",\"confirm\":\"caf\\u00e9-key-1\"}", false) == WEB_SET_BAD_VALUE);   /* ASCII only */
    CHECK(PK("{\"key\":\"new-key-123\"}", false) == WEB_SET_BAD_VALUE);
    {
        char k64[200];
        char v[65];
        memset(v, 'k', 64);
        v[64] = '\0';
        snprintf(k64, sizeof(k64), "{\"key\":\"%s\",\"confirm\":\"%s\"}", v, v);
        CHECK(PK(k64, false) == WEB_SET_BAD_VALUE && all_zero(key, sizeof(key)));   /* 64 characters: too long */
        v[63] = '\0';
        snprintf(k64, sizeof(k64), "{\"key\":\"%s\",\"confirm\":\"%s\"}", v, v);
        CHECK(PK(k64, false) == WEB_SET_OK && strlen(key) == 63);
    }
    return result("parse_key");
}

static int test_parse_settings(void)
{
    web_set_t o;
#define PS(b) web_parse_set(b, strlen(b), &o)
    CHECK(PS("{\"wifi_ch\":\"6\"}") == WEB_SET_OK && strcmp(o.key, "wifi_ch") == 0 && strcmp(o.value, "6") == 0);
    CHECK(PS("{\"wifi_ch\":\"0\"}") == WEB_SET_OK && strcmp(o.value, "0") == 0);
    CHECK(PS("{\"wifi_ch\":\"13\"}") == WEB_SET_OK);
    CHECK(PS("{\"wifi_ch\":\"14\"}") == WEB_SET_BAD_VALUE);
    CHECK(PS("{\"wifi_ch\":\"-1\"}") == WEB_SET_BAD_VALUE);
    CHECK(PS("{\"wifi_ch\":\"06x\"}") == WEB_SET_BAD_VALUE);
    CHECK(PS("{\"name\":\"Kitchen \\\"left\\\" \\u00e9\"}") == WEB_SET_OK);
    CHECK(strcmp(o.key, "name") == 0 && strcmp(o.value, "Kitchen \"left\" \xc3\xa9") == 0);
    CHECK(PS("{\"name\":\" padded\"}") == WEB_SET_BAD_VALUE);   /* the settings' rule */
    CHECK(PS("{\"name\":\"\"}") == WEB_SET_BAD_VALUE);
    CHECK(PS("{\"name\":\"tab\\there\"}") == WEB_SET_BAD_VALUE);
    {
        char b[200], v[80];
        memset(v, 'n', 64);
        v[64] = '\0';
        snprintf(b, sizeof(b), "{\"name\":\"%s\"}", v);
        CHECK(PS(b) == WEB_SET_BAD_VALUE);   /* 64 bytes */
        v[63] = '\0';
        snprintf(b, sizeof(b), "{\"name\":\"%s\"}", v);
        CHECK(PS(b) == WEB_SET_OK && strlen(o.value) == 63);
    }
    /* the secrets have their own requests */
    CHECK(PS("{\"wifi_password\":\"x\"}") == WEB_SET_UNKNOWN_KEY);
    CHECK(PS("{\"ap_key\":\"x\"}") == WEB_SET_UNKNOWN_KEY);
    CHECK(PS("{\"ota_key\":\"x\"}") == WEB_SET_UNKNOWN_KEY);
#undef PS
    return result("parse_settings");
}

/* --- No secret in any document ------------------------------------------- */

#define M_PASS  "MARKER-WIFI-PASSWORD-7d1"
#define M_APKEY "MARKER-AP-KEY-93c"
#define M_KEY   "MARKER-ACCESS-KEY-5aa"

static bool fake_wifi(char ssid[WEB_SSID_MAX], char pass[WEB_PASS_MAX])
{
    strcpy(ssid, "Home net");
    strcpy(pass, M_PASS);
    return true;
}

static bool fake_ap_key(char key[WEB_KEY_MAX])
{
    strcpy(key, M_APKEY);
    return true;
}

static bool fake_key_set(void)
{
    return true;
}

static void fake_name(char n[WEB_SET_VALUE_MAX])
{
    strcpy(n, "Living \"room\"");
}

static void fake_host(char h[33])
{
    strcpy(h, "living-room");
}

static void fake_link(web_config_t *c)
{
    c->wifi_up = true;
    c->ip = 0x2a0200c0;   /* 192.0.2.42 */
    c->rssi = -58;
    c->channel = 6;
    c->wifi_ch = 6;
    cfg_wifi_trial_begin(&c->trial, "Flat \"2\"");
    cfg_wifi_trial_disconnected(&c->trial, 202);
    cfg_wifi_trial_disconnected(&c->trial, 202);
    c->ap_on = true;
    strcpy(c->ap_ssid, "living-room-setup");
    c->port = 8928;
}

static const web_config_src_t FAKE = { fake_wifi, fake_ap_key, fake_key_set, fake_name, fake_host, fake_link };

static bool has_marker(const char *s)
{
    return strstr(s, "MARKER") != NULL;
}

static int test_no_secrets(void)
{
    web_config_t c;
    web_config_collect(&c, &FAKE);
    CHECK(c.wifi_set && c.ap_key_set && c.key_set);
    CHECK(!has_marker((const char *)&c) && memmem(&c, sizeof(c), "MARKER", 6) == NULL);   /* not even in the snapshot */
    char buf[2048];
    size_t n = web_json_config(&c, buf, sizeof(buf));
    CHECK(n > 0 && !has_marker(buf));
    CHECK(strstr(buf, "\"ssid\":\"Home net\"") != NULL);
    CHECK(strstr(buf, "\"ip\":\"192.0.2.42\"") != NULL);
    CHECK(strstr(buf, "\"trial\":{\"state\":\"failed\",\"seq\":1,\"ssid\":\"Flat \\\"2\\\"\","
                      "\"why\":\"the network refused the password\",\"ip\":null,\"limit_s\":30}") != NULL);
    CHECK(strstr(buf, "\"ap\":{\"ssid\":\"living-room-setup\",\"on\":true,\"key_set\":true") != NULL);
    CHECK(strstr(buf, "\"access\":{\"key_set\":true,\"via_ap\":false,\"open\":false}") != NULL);
    CHECK(strstr(buf, "\"name\":\"Living \\\"room\\\"\"") != NULL);
    CHECK(strstr(buf, "\"hostname\":\"living-room\",\"port\":8928}") != NULL);

    /* every answer text of the requests that carry secrets */
    for (int r = WEB_SET_OK; r <= WEB_SET_MISMATCH; r++) {
        CHECK(!has_marker(web_set_result_text((web_set_result_t)r)));
    }
    /* a refused request leaves no marker in its outputs */
    char ssid[WEB_SSID_MAX], pass[WEB_PASS_MAX], key[WEB_KEY_MAX];
    const char *b1 = "{\"ssid\":\"x\",\"password\":\"" M_PASS "\",\"extra\":\"1\"}";
    CHECK(web_parse_wifi(b1, strlen(b1), ssid, pass) == WEB_SET_UNKNOWN_KEY);
    CHECK(all_zero(pass, sizeof(pass)));
    const char *b2 = "{\"key\":\"" M_KEY "\",\"confirm\":\"" M_KEY "x\"}";
    CHECK(web_parse_new_key(b2, strlen(b2), false, key) == WEB_SET_MISMATCH && all_zero(key, sizeof(key)));
    return result("no_secrets");
}

static int test_config_doc(void)
{
    web_config_t c;
    memset(&c, 0, sizeof(c));
    char full[2048];
    size_t n = web_json_config(&c, full, sizeof(full));
    CHECK(n > 0);
    CHECK(strstr(full, "\"access\":{\"key_set\":false,\"via_ap\":false,\"open\":true}") != NULL);   /* first set-up */
    CHECK(strstr(full, "\"wifi\":{\"ssid\":null,\"up\":false,\"ip\":null") != NULL);
    CHECK(strstr(full, "\"trial\":{\"state\":\"idle\"") != NULL);

    web_config_collect(&c, &FAKE);
    n = web_json_config(&c, full, sizeof(full));
    enum { GUARD = 16 };
    char *buf = malloc(n + 1 + GUARD);
    for (size_t cap = 0; cap <= n + 1; cap++) {
        memset(buf, 0xA5, n + 1 + GUARD);
        size_t r = web_json_config(&c, buf, cap);
        for (size_t i = cap; i < cap + GUARD; i++) {
            if ((unsigned char)buf[i] != 0xA5) {
                fprintf(stderr, "cap %zu: wrote at %zu\n", cap, i);
                failures++;
                break;
            }
        }
        CHECK(cap <= n ? r == 0 : (r == n && strcmp(buf, full) == 0));
    }
    free(buf);
    return result("config_doc");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "auth", test_auth },           { "basic", test_basic },
        { "parse_wifi", test_parse_wifi }, { "parse_key", test_parse_key },
        { "parse_settings", test_parse_settings }, { "no_secrets", test_no_secrets },
        { "config_doc", test_config_doc },
    };
    if (argc != 2) {
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            return tests[i].fn();
        }
    }
    return 2;
}
