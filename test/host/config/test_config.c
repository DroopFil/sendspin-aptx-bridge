/*
 * Host tests for components/config: cfg_values (parsing, validation,
 * formatting) and cfg_settings (defaults, persistence, validation of stored
 * data, text interface, change notification, storage failures) on the
 * in-memory port in fake_port.c. Usage: test_config <test name>.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_known.h"
#include "cfg_settings.h"
#include "cfg_table.h"
#include "cfg_values.h"
#include "fake_port.h"

void cfg_test_forget(void);

static int s_failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            s_failures++;                                                     \
        }                                                                     \
    } while (0)

#define CHECK_STR(a, b)                                                       \
    do {                                                                      \
        const char *a_ = (a), *b_ = (b);                                      \
        if (strcmp(a_, b_) != 0) {                                            \
            fprintf(stderr, "%s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, a_, b_); \
            s_failures++;                                                     \
        }                                                                     \
    } while (0)

/* Fresh store, fresh module state, cfg_init() done. */
static void boot_clean(void)
{
    cfg_test_forget();
    fake_reset();
    CHECK(cfg_init() == ESP_OK);
}

/* Keeps the store, forgets RAM state: a reboot. */
static void reboot(void)
{
    cfg_test_forget();
    CHECK(cfg_init() == ESP_OK);
}

/* ------------------------------------------------------------------------ */
/* cfg_values */

static void test_bdaddr(void)
{
    uint8_t a[6];
    char s[CFG_BDADDR_STR_LEN];
    const uint8_t want[6] = { 0x12, 0x34, 0x56, 0xab, 0xcd, 0xef };

    CHECK(cfg_bdaddr_parse("12:34:56:ab:cd:ef", a) && memcmp(a, want, 6) == 0);
    CHECK(cfg_bdaddr_parse("12:34:56:AB:CD:EF", a) && memcmp(a, want, 6) == 0);
    CHECK(cfg_bdaddr_parse("12-34-56-ab-cd-ef", a) && memcmp(a, want, 6) == 0);
    CHECK_STR(cfg_bdaddr_format(want, s), "12:34:56:ab:cd:ef");

    /* Round trip of every byte value position. */
    for (int v = 0; v < 256; ++v) {
        uint8_t in[6] = { (uint8_t)v, 0x11, 0x22, 0x33, 0x44, (uint8_t)(255 - v) };
        uint8_t out[6];
        CHECK(cfg_bdaddr_parse(cfg_bdaddr_format(in, s), out) && memcmp(in, out, 6) == 0);
    }

    uint8_t untouched[6] = { 1, 2, 3, 4, 5, 6 };
    memcpy(a, untouched, 6);
    const char *bad[] = {
        "", "12:34:56:ab:cd", "12:34:56:ab:cd:ef:", "12:34:56:ab:cd:e", "123456abcdef",
        "12:34:56:ab:cd:eg", "12:34-56:ab:cd:ef", "12 34 56 ab cd ef", " 12:34:56:ab:cd:ef",
        "12:34:56:ab:cd:ef ", "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff", "FF-FF-FF-FF-FF-FF",
        "0x:34:56:ab:cd:ef",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        if (cfg_bdaddr_parse(bad[i], a)) {
            fprintf(stderr, "accepted bad address \"%s\"\n", bad[i]);
            s_failures++;
        }
    }
    CHECK(!cfg_bdaddr_parse(NULL, a));
    CHECK(memcmp(a, untouched, 6) == 0);
}

static void test_codec(void)
{
    cfg_codec_t c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("auto", &c) && c == CFG_CODEC_AUTO);
    CHECK(cfg_codec_parse("aptx", &c) && c == CFG_CODEC_APTX);
    CHECK(cfg_codec_parse("aptX", &c) && c == CFG_CODEC_APTX);
    CHECK(cfg_codec_parse("SBC", &c) && c == CFG_CODEC_SBC);
    CHECK(cfg_codec_parse("aptxhd", &c) && c == CFG_CODEC_APTXHD);
    c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("aptX-HD", &c) && c == CFG_CODEC_APTXHD);
    c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("aptx_hd", &c) && c == CFG_CODEC_APTXHD);
    c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("HD", &c) && c == CFG_CODEC_APTXHD);
    CHECK(!cfg_codec_parse("", &c));
    c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("AAC", &c) && c == CFG_CODEC_AAC);
    CHECK(!cfg_codec_parse("aac ", &c));
    CHECK(!cfg_codec_parse("aptx hd", &c));
    CHECK(!cfg_codec_parse("aptxhd ", &c));
    CHECK(!cfg_codec_parse("h", &c));
    CHECK(!cfg_codec_parse("sbc ", &c));
    CHECK(!cfg_codec_parse("sb", &c));
    CHECK(!cfg_codec_parse(NULL, &c));
    CHECK_STR(cfg_codec_name(CFG_CODEC_AUTO), "auto");
    CHECK_STR(cfg_codec_name(CFG_CODEC_APTX), "aptx");
    CHECK_STR(cfg_codec_name(CFG_CODEC_SBC), "sbc");
    CHECK_STR(cfg_codec_name(CFG_CODEC_APTXHD), "aptxhd");
    c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("ldac", &c) && c == CFG_CODEC_LDAC);
    c = CFG_CODEC_SBC;
    CHECK(cfg_codec_parse("LDAC", &c) && c == CFG_CODEC_LDAC);
    CHECK(!cfg_codec_parse("ldac ", &c));
    CHECK(!cfg_codec_parse("ld", &c));
    CHECK_STR(cfg_codec_name(CFG_CODEC_LDAC), "ldac");
    /* Stored values keep their meaning: new codecs are appended. */
    CHECK(CFG_CODEC_AUTO == 0 && CFG_CODEC_APTX == 1 && CFG_CODEC_SBC == 2 && CFG_CODEC_APTXHD == 3 &&
          CFG_CODEC_LDAC == 4 && CFG_CODEC_AAC == 5 && CFG_CODEC_MAX == CFG_CODEC_AAC);
    CHECK_STR(cfg_codec_name(CFG_CODEC_AAC), "aac");
    CHECK_STR(cfg_codec_name((cfg_codec_t)6), "?");
    CHECK_STR(cfg_codec_name((cfg_codec_t)7), "?");
}

static void test_transport_values(void)
{
    cfg_transport_t t = CFG_TRANSPORT_PCM;
    CHECK(cfg_transport_parse("auto", &t) && t == CFG_TRANSPORT_AUTO);
    CHECK(cfg_transport_parse("FLAC", &t) && t == CFG_TRANSPORT_FLAC);
    CHECK(cfg_transport_parse("pcm", &t) && t == CFG_TRANSPORT_PCM);
    CHECK(!cfg_transport_parse("", &t));
    CHECK(!cfg_transport_parse("opus", &t));
    CHECK(!cfg_transport_parse("fla", &t));
    CHECK(!cfg_transport_parse("pcm ", &t));
    CHECK(!cfg_transport_parse(NULL, &t));
    CHECK(t == CFG_TRANSPORT_PCM);
    CHECK_STR(cfg_transport_name(CFG_TRANSPORT_AUTO), "auto");
    CHECK_STR(cfg_transport_name(CFG_TRANSPORT_FLAC), "flac");
    CHECK_STR(cfg_transport_name(CFG_TRANSPORT_PCM), "pcm");
    CHECK_STR(cfg_transport_name((cfg_transport_t)7), "?");

    bool b = false;
    CHECK(cfg_parse_bool("on", &b) && b);
    CHECK(cfg_parse_bool("OFF", &b) && !b);
    CHECK(cfg_parse_bool("1", &b) && b);
    CHECK(cfg_parse_bool("0", &b) && !b);
    CHECK(cfg_parse_bool("Yes", &b) && b);
    CHECK(cfg_parse_bool("false", &b) && !b);
    CHECK(!cfg_parse_bool("", &b));
    CHECK(!cfg_parse_bool("o", &b));
    CHECK(!cfg_parse_bool("onn", &b));
    CHECK(!cfg_parse_bool("2", &b));
    CHECK(!cfg_parse_bool(NULL, &b));
    CHECK(!b);
}

static void test_uint(void)
{
    uint32_t v = 42;
    CHECK(cfg_parse_uint("0", 0, 5000, &v) && v == 0);
    CHECK(cfg_parse_uint("5000", 0, 5000, &v) && v == 5000);
    CHECK(cfg_parse_uint("0200", 0, 5000, &v) && v == 200);
    CHECK(cfg_parse_uint("4294967295", 0, UINT32_MAX, &v) && v == UINT32_MAX);
    v = 7;
    CHECK(!cfg_parse_uint("5001", 0, 5000, &v));
    CHECK(!cfg_parse_uint("49", 50, 2000, &v));
    CHECK(!cfg_parse_uint("", 0, 10, &v));
    CHECK(!cfg_parse_uint("-1", 0, 10, &v));
    CHECK(!cfg_parse_uint("+1", 0, 10, &v));
    CHECK(!cfg_parse_uint(" 1", 0, 10, &v));
    CHECK(!cfg_parse_uint("1 ", 0, 10, &v));
    CHECK(!cfg_parse_uint("200ms", 0, 5000, &v));
    CHECK(!cfg_parse_uint("1.5", 0, 10, &v));
    CHECK(!cfg_parse_uint("4294967296", 0, UINT32_MAX, &v));
    CHECK(!cfg_parse_uint("99999999999999999999", 0, UINT32_MAX, &v));
    CHECK(!cfg_parse_uint(NULL, 0, 10, &v));
    CHECK(v == 7);
}

static void test_wifi_values(void)
{
    CHECK(cfg_ssid_valid("a"));
    CHECK(cfg_ssid_valid("My Home Network"));
    CHECK(cfg_ssid_valid("12345678901234567890123456789012"));   /* 32 */
    CHECK(!cfg_ssid_valid("123456789012345678901234567890123")); /* 33 */
    CHECK(!cfg_ssid_valid(""));
    CHECK(!cfg_ssid_valid("tab\there"));
    CHECK(!cfg_ssid_valid(NULL));
    CHECK(cfg_ssid_valid("K\xc3\xa1v\xc3\xa9h\xc3\xa1z")); /* UTF-8 */

    CHECK(cfg_password_valid(""));
    CHECK(!cfg_password_valid("1234567"));
    CHECK(cfg_password_valid("12345678"));
    CHECK(cfg_password_valid("pass with spaces and \"quotes\""));
    CHECK(cfg_password_valid("123456789012345678901234567890123456789012345678901234567890123")); /* 63 */
    CHECK(cfg_password_valid("0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef")); /* 64 hex */
    CHECK(!cfg_password_valid("0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdeg")); /* 64 non-hex */
    CHECK(!cfg_password_valid("0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789abcdef0")); /* 65 */
    CHECK(!cfg_password_valid("passw\xc3\xb6rd")); /* WPA passphrases are ASCII */
    CHECK(!cfg_password_valid("new\nline1"));
    CHECK(!cfg_password_valid(NULL));
}

static void test_names(void)
{
    CHECK(cfg_player_name_valid("Living Room"));
    CHECK(cfg_player_name_valid("x"));
    CHECK(cfg_player_name_valid("Nappali \xe2\x80\x93 hangfal"));
    CHECK(!cfg_player_name_valid(""));
    CHECK(!cfg_player_name_valid(" leading"));
    CHECK(!cfg_player_name_valid("trailing "));
    CHECK(!cfg_player_name_valid("bell\a"));
    CHECK(!cfg_player_name_valid("del\x7f"));
    CHECK(!cfg_player_name_valid(NULL));
    char n63[64], n64[65];
    memset(n63, 'a', 63);
    n63[63] = '\0';
    memset(n64, 'a', 64);
    n64[64] = '\0';
    CHECK(cfg_player_name_valid(n63));
    CHECK(!cfg_player_name_valid(n64));

    CHECK(cfg_speaker_name_valid(""));
    CHECK(cfg_speaker_name_valid("JBL Charge 5"));
    CHECK(!cfg_speaker_name_valid("a\x1b[2J"));
    char s248[249], s249[250];
    memset(s248, 'b', 248);
    s248[248] = '\0';
    memset(s249, 'b', 249);
    s249[249] = '\0';
    CHECK(cfg_speaker_name_valid(s248));
    CHECK(!cfg_speaker_name_valid(s249));

    char out[CFG_PLAYER_NAME_MAX];
    const uint8_t mac[6] = { 0x24, 0x0a, 0xc4, 0x12, 0xAB, 0x0D };
    cfg_default_player_name(mac, out);
    CHECK_STR(out, "aptx-bridge-ab0d");
    CHECK(cfg_player_name_valid(out));
}

static void test_hostname(void)
{
    char h[CFG_HOSTNAME_MAX];
    cfg_hostname_from_name("aptx-bridge-ab0d", h);
    CHECK_STR(h, "aptx-bridge-ab0d");
    cfg_hostname_from_name("Living Room", h);
    CHECK_STR(h, "living-room");
    cfg_hostname_from_name("  --Kitchen  &  Bath!!", h);
    CHECK_STR(h, "kitchen-bath");
    cfg_hostname_from_name("Nappali \xe2\x80\x93 hangfal", h);
    CHECK_STR(h, "nappali-hangfal");
    cfg_hostname_from_name("\xc3\xa9\xc3\xa9\xc3\xa9", h);
    CHECK_STR(h, "aptx-bridge");
    cfg_hostname_from_name("", h);
    CHECK_STR(h, "aptx-bridge");
    cfg_hostname_from_name(NULL, h);
    CHECK_STR(h, "aptx-bridge");
    /* 40 letters: cut to 32. */
    cfg_hostname_from_name("abcdefghijklmnopqrstuvwxyzabcdefghijklmn", h);
    CHECK_STR(h, "abcdefghijklmnopqrstuvwxyzabcdef");
    /* The cut lands right after a separator: no trailing dash. */
    cfg_hostname_from_name("abcdefghijklmnopqrstuvwxyzabcde fgh", h);
    CHECK_STR(h, "abcdefghijklmnopqrstuvwxyzabcde");
    cfg_hostname_from_name("abcdefghijklmnopqrstuvwxyzabcd efgh", h);
    CHECK_STR(h, "abcdefghijklmnopqrstuvwxyzabcd-e");
    CHECK(strlen(h) == 32);
}

static void test_quote(void)
{
    char q[64];
    CHECK_STR(cfg_quote("plain", q, sizeof(q)), "\"plain\"");
    CHECK_STR(cfg_quote("", q, sizeof(q)), "\"\"");
    CHECK_STR(cfg_quote(NULL, q, sizeof(q)), "\"\"");
    CHECK_STR(cfg_quote("a \"b\" c\\d", q, sizeof(q)), "\"a \\\"b\\\" c\\\\d\"");
    /* Truncation keeps the closing quote and never splits an escape. */
    char small[8];
    CHECK_STR(cfg_quote("abcdefghij", small, sizeof(small)), "\"abcde\"");
    CHECK_STR(cfg_quote("abcd\"ef", small, sizeof(small)), "\"abcd\"");
    CHECK_STR(cfg_quote("abc\"ef", small, sizeof(small)), "\"abc\\\"\"");
    char tiny[3];
    CHECK_STR(cfg_quote("abc", tiny, sizeof(tiny)), "\"\"");
    char two[2] = { 'x', 'x' };
    CHECK_STR(cfg_quote("abc", two, sizeof(two)), "");
}

/* ------------------------------------------------------------------------ */
/* cfg_settings */

static void test_defaults(void)
{
    const uint8_t mac[6] = { 0x24, 0x0a, 0xc4, 0x12, 0x34, 0x56 };
    fake_set_mac(mac);
    boot_clean();

    char ssid[CFG_SSID_MAX] = "x", pass[CFG_PASSWORD_MAX] = "x";
    CHECK(!cfg_get_wifi(ssid, pass));
    CHECK_STR(ssid, "");
    CHECK_STR(pass, "");
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    CHECK_STR(name, "aptx-bridge-3456");
    char host[CFG_HOSTNAME_MAX];
    cfg_get_hostname(host);
    CHECK_STR(host, "aptx-bridge-3456");
    uint8_t a[6];
    CHECK(!cfg_get_speaker_addr(a));
    char spk[CFG_SPEAKER_NAME_MAX] = "x";
    cfg_get_speaker_name(spk);
    CHECK_STR(spk, "");
    CHECK(cfg_get_codec() == CFG_CODEC_AUTO);
    CHECK(cfg_get_output_delay_ms() == CFG_DEFAULT_OUTPUT_DELAY_MS);
    CHECK(cfg_get_ring_ms() == CFG_DEFAULT_RING_MS);
    CHECK(cfg_get_volume() == CFG_DEFAULT_VOLUME);
    CHECK(cfg_get_transport() == CFG_TRANSPORT_AUTO);
    CHECK(cfg_get_sendspin_buf_kb() == 0);
    CHECK(!cfg_get_sendspin_guest());
    CHECK(cfg_get_bt_afh_auto());
    CHECK(cfg_get_bt_master());
    CHECK(cfg_get_rate() == 48000);
    CHECK(cfg_get_bits() == 24);
    CHECK(cfg_get_ldac_q() == CFG_LDAC_Q_HQ);
    CHECK(!cfg_get_coex_stock());
    CHECK(cfg_get_rate_max() == CFG_RATE_MAX_96K);
    CHECK(cfg_get_rate_mode() == CFG_RATE_MODE_FIXED);
    CHECK(fake_write_count() == 0); /* loading defaults writes nothing */

    char all[1024];
    cfg_format_all(all, sizeof(all));
    CHECK_STR(all, "wifi_ssid=\"\" wifi_password=<none> name=\"aptx-bridge-3456\" "
                   "hostname=aptx-bridge-3456 speaker_addr=<none> speaker_name=\"\" codec=auto "
                   "delay=200 ring=200 volume=50 transport=auto sendspin_buf=0 sendspin_guest=off "
                   "bt_afh=auto bt_role=master rate=48000 bits=24 ldac_q=hq coex=auto rate_max=96000 rate_mode=fixed netcon_port=0 ota_port=0 ap=auto ap_key=<none> "
                   "aac_br=auto sbc=joint,loudness,auto wifi_ch=0 serial=default netcon=default");
    CHECK(cfg_get_aac_br_kbps() == 0);
    CHECK(cfg_get_sbc() == 0);

    /* A second cfg_init() is a no-op. */
    CHECK(cfg_init() == ESP_OK);
}

static void test_persist(void)
{
    boot_clean();
    const uint8_t addr[6] = { 0x12, 0x34, 0x56, 0xab, 0xcd, 0xef };
    CHECK(cfg_set_wifi("Home Net", "secret pass 1") == ESP_OK);
    CHECK(cfg_set_player_name("Living Room") == ESP_OK);
    CHECK(cfg_set_speaker(addr, "JBL Charge 5") == ESP_OK);
    CHECK(cfg_set_codec(CFG_CODEC_SBC) == ESP_OK);
    CHECK(cfg_set_output_delay_ms(350) == ESP_OK);
    CHECK(cfg_set_ring_ms(300) == ESP_OK);
    CHECK(cfg_set_volume(0) == ESP_OK);

    reboot();
    char ssid[CFG_SSID_MAX], pass[CFG_PASSWORD_MAX];
    CHECK(cfg_get_wifi(ssid, pass));
    CHECK_STR(ssid, "Home Net");
    CHECK_STR(pass, "secret pass 1");
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    CHECK_STR(name, "Living Room");
    char host[CFG_HOSTNAME_MAX];
    cfg_get_hostname(host);
    CHECK_STR(host, "living-room");
    uint8_t a[6];
    CHECK(cfg_get_speaker_addr(a) && memcmp(a, addr, 6) == 0);
    char spk[CFG_SPEAKER_NAME_MAX];
    cfg_get_speaker_name(spk);
    CHECK_STR(spk, "JBL Charge 5");
    CHECK(cfg_get_codec() == CFG_CODEC_SBC);
    CHECK(cfg_get_output_delay_ms() == 350);
    CHECK(cfg_get_ring_ms() == 300);
    CHECK(cfg_get_volume() == 0);

    /* aptX HD is stored as its own value and survives a reboot. */
    CHECK(cfg_set_codec(CFG_CODEC_APTXHD) == ESP_OK);
    reboot();
    CHECK(cfg_get_codec() == CFG_CODEC_APTXHD);

    /* Open network, then back to the default name: both survive a reboot. */
    CHECK(cfg_set_wifi("Cafe", "") == ESP_OK);
    CHECK(cfg_set_player_name("") == ESP_OK);
    CHECK(!fake_has("name"));
    CHECK(!fake_has("wifi_pass"));
    reboot();
    CHECK(cfg_get_wifi(ssid, pass));
    CHECK_STR(ssid, "Cafe");
    CHECK_STR(pass, "");
    cfg_get_player_name(name);
    CHECK_STR(name, "aptx-bridge-3456");

    CHECK(cfg_clear_wifi() == ESP_OK);
    reboot();
    CHECK(!cfg_get_wifi(ssid, pass));
}

static void test_invalid_stored(void)
{
    cfg_test_forget();
    fake_reset();
    fake_put_str("wifi_ssid", "");               /* invalid SSID: empty */
    fake_put_str("wifi_pass", "short");          /* ignored with the SSID */
    fake_put_str("name", " bad name");           /* leading space */
    fake_put_blob("spk_addr", "\x01\x02\x03", 3); /* wrong size */
    fake_put_str("spk_name", "esc\x1b");         /* control character */
    fake_put_u32("codec", 7);
    fake_put_u32("delay_ms", 5001);
    fake_put_str("ring_ms", "300");              /* wrong type */
    fake_put_u32("volume", 101);
    CHECK(cfg_init() == ESP_OK);

    char ssid[CFG_SSID_MAX], pass[CFG_PASSWORD_MAX];
    CHECK(!cfg_get_wifi(ssid, pass));
    CHECK_STR(pass, "");
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    CHECK_STR(name, "aptx-bridge-3456");
    uint8_t a[6];
    CHECK(!cfg_get_speaker_addr(a));
    char spk[CFG_SPEAKER_NAME_MAX];
    cfg_get_speaker_name(spk);
    CHECK_STR(spk, "");
    CHECK(cfg_get_codec() == CFG_CODEC_AUTO);
    CHECK(cfg_get_output_delay_ms() == CFG_DEFAULT_OUTPUT_DELAY_MS);
    CHECK(cfg_get_ring_ms() == CFG_DEFAULT_RING_MS);
    CHECK(cfg_get_volume() == CFG_DEFAULT_VOLUME);

    /* The last codec values (ldac 4, aac 5) load; one past them falls back to auto. */
    cfg_test_forget();
    fake_reset();
    fake_put_u32("codec", CFG_CODEC_APTXHD);
    CHECK(cfg_init() == ESP_OK);
    CHECK(cfg_get_codec() == CFG_CODEC_APTXHD);
    cfg_test_forget();
    fake_reset();
    fake_put_u32("codec", 4);
    CHECK(cfg_init() == ESP_OK);
    CHECK(cfg_get_codec() == CFG_CODEC_LDAC);
    char cv[32];
    CHECK(cfg_get_by_key("codec", cv, sizeof(cv)) == ESP_OK);
    CHECK_STR(cv, "codec=ldac");
    cfg_test_forget();
    fake_reset();
    fake_put_u32("codec", 5);
    CHECK(cfg_init() == ESP_OK);
    CHECK(cfg_get_codec() == CFG_CODEC_AAC);
    cfg_test_forget();
    fake_reset();
    fake_put_u32("codec", CFG_CODEC_MAX + 1);
    CHECK(cfg_init() == ESP_OK);
    CHECK(cfg_get_codec() == CFG_CODEC_AUTO);
    /* aac_br: 0 (auto) and 96..320 load; anything else falls back to auto. */
    static const struct { uint32_t stored, loaded; } brs[] = { { 0, 0 }, { 96, 96 }, { 320, 320 }, { 95, 0 },
                                                              { 1, 0 }, { 321, 0 } };
    for (size_t i = 0; i < sizeof(brs) / sizeof(brs[0]); i++) {
        cfg_test_forget();
        fake_reset();
        fake_put_u32("aac_br", brs[i].stored);
        CHECK(cfg_init() == ESP_OK);
        CHECK(cfg_get_aac_br_kbps() == brs[i].loaded);
    }

    /* An all-zero address blob is "none", a too-long name falls back. */
    cfg_test_forget();
    fake_reset();
    fake_put_blob("spk_addr", "\0\0\0\0\0\0", 6);
    char longname[100];
    memset(longname, 'n', 99);
    longname[99] = '\0';
    fake_put_str("name", longname);
    fake_put_str("wifi_ssid", "Net");
    fake_put_str("wifi_pass", "1234567");        /* too short: password dropped */
    CHECK(cfg_init() == ESP_OK);
    CHECK(!cfg_get_speaker_addr(a));
    cfg_get_player_name(name);
    CHECK_STR(name, "aptx-bridge-3456");
    CHECK(cfg_get_wifi(ssid, pass));
    CHECK_STR(ssid, "Net");
    CHECK_STR(pass, "");
}

static void test_set_by_key(void)
{
    boot_clean();
    char msg[256];

    CHECK(cfg_set_by_key("delay", "250", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "delay=250");
    CHECK(cfg_set_by_key("delay", "5000", msg, sizeof(msg)) == ESP_OK);
    CHECK(cfg_set_by_key("delay", "0", msg, sizeof(msg)) == ESP_OK);
    CHECK(cfg_set_by_key("delay", "5001", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(strstr(msg, "0..5000") != NULL);
    CHECK(cfg_set_by_key("delay", "-5", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("delay", "", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_get_output_delay_ms() == 0);

    CHECK(cfg_set_by_key("ring", "49", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("ring", "2001", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("ring", "50", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ring=50");

    CHECK(cfg_set_by_key("volume", "100", msg, sizeof(msg)) == ESP_OK);
    CHECK(cfg_set_by_key("volume", "101", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_get_volume() == 100);

    CHECK(cfg_set_by_key("codec", "APTX", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "codec=aptx");
    CHECK(cfg_set_by_key("codec", "aptx-hd", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "codec=aptxhd");
    CHECK(cfg_get_codec() == CFG_CODEC_APTXHD);
    CHECK(cfg_set_by_key("codec", "APTX", msg, sizeof(msg)) == ESP_OK);
    CHECK(cfg_set_by_key("codec", "opus", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "codec must be auto, ldac, aac, aptxhd, aptx or sbc");
    CHECK(cfg_set_by_key("codec", "aac", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "codec=aac");
    CHECK(cfg_set_by_key("codec", "APTX", msg, sizeof(msg)) == ESP_OK);

    CHECK(cfg_set_by_key("aac_br", "256", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "aac_br=256");
    CHECK(cfg_get_aac_br_kbps() == 256);
    CHECK(cfg_set_by_key("aac_br", "95", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "aac_br must be auto or an integer 96..320 (kbit/s)");
    CHECK(cfg_set_by_key("aac_br", "321", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("aac_br", "AUTO", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "aac_br=auto");
    CHECK(cfg_get_aac_br_kbps() == 0);
    CHECK(cfg_set_aac_br_kbps(50) == ESP_ERR_INVALID_ARG);

    CHECK(cfg_set_by_key("name", "Kitchen \"Main\"", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "name=\"Kitchen \\\"Main\\\"\"");
    CHECK(cfg_set_by_key("name", "", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "name=\"aptx-bridge-3456\"");

    CHECK(cfg_set_by_key("speaker_addr", "AA:BB:CC:DD:EE:01", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "speaker_addr=aa:bb:cc:dd:ee:01");
    CHECK(cfg_set_by_key("speaker_addr", "AA:BB:CC:DD:EE", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("speaker_addr", "", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "speaker_addr=<none>");
    CHECK(cfg_set_by_key("speaker_name", "Bose Mini", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "speaker_name=\"Bose Mini\"");

    /* Password before SSID is refused; then SSID, then password. */
    CHECK(cfg_set_by_key("wifi_password", "abcdefgh", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(strstr(msg, "wifi_ssid first") != NULL);
    CHECK(cfg_set_by_key("wifi_ssid", "Net 5", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "wifi_ssid=\"Net 5\"");
    CHECK(cfg_set_by_key("wifi_password", "abcdefgh", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "wifi_password=<set>");
    CHECK(cfg_set_by_key("wifi_password", "abc", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    /* Changing the SSID keeps the password. */
    CHECK(cfg_set_by_key("wifi_ssid", "Net 6", msg, sizeof(msg)) == ESP_OK);
    char ssid[CFG_SSID_MAX], pass[CFG_PASSWORD_MAX];
    CHECK(cfg_get_wifi(ssid, pass));
    CHECK_STR(ssid, "Net 6");
    CHECK_STR(pass, "abcdefgh");
    /* Empty SSID clears both. */
    CHECK(cfg_set_by_key("wifi_ssid", "", msg, sizeof(msg)) == ESP_OK);
    CHECK(!cfg_get_wifi(ssid, pass));
    CHECK_STR(pass, "");

    CHECK(cfg_set_by_key("nope", "1", msg, sizeof(msg)) == ESP_ERR_NOT_FOUND);
    CHECK_STR(msg, "unknown key");
    CHECK(cfg_set_by_key("hostname", "x", msg, sizeof(msg)) == ESP_ERR_NOT_FOUND);
    CHECK(cfg_set_by_key(NULL, "x", msg, sizeof(msg)) == ESP_ERR_NOT_FOUND);
    CHECK(cfg_set_by_key("volume", "5", NULL, 0) == ESP_OK);

    char out[128];
    CHECK(cfg_get_by_key("volume", out, sizeof(out)) == ESP_OK);
    CHECK_STR(out, "volume=5");
    CHECK(cfg_get_by_key("hostname", out, sizeof(out)) == ESP_OK);
    CHECK_STR(out, "hostname=aptx-bridge-3456");
    CHECK(cfg_get_by_key("bogus", out, sizeof(out)) == ESP_ERR_NOT_FOUND);
    CHECK_STR(out, "");

    /* Every listed key is accepted by get. */
    char keys[256];
    snprintf(keys, sizeof(keys), "%s", cfg_key_list());
    for (char *k = strtok(keys, " "); k; k = strtok(NULL, " ")) {
        CHECK(cfg_get_by_key(k, out, sizeof(out)) == ESP_OK);
    }

    /* A small output buffer truncates without overrun. */
    char small[10];
    memset(small, 'z', sizeof(small));
    cfg_format_all(small, sizeof(small));
    CHECK(strlen(small) == sizeof(small) - 1);
}

static void test_secrets(void)
{
    boot_clean();
    const char *secret = "TopSecret-Passw0rd";
    CHECK(cfg_set_wifi("Net", secret) == ESP_OK);
    char buf[1024], msg[256];
    cfg_format_all(buf, sizeof(buf));
    CHECK(strstr(buf, secret) == NULL);
    CHECK(strstr(buf, "wifi_password=<set>") != NULL);
    CHECK(cfg_get_by_key("wifi_password", buf, sizeof(buf)) == ESP_OK);
    CHECK(strstr(buf, "Secret") == NULL);
    CHECK(cfg_set_by_key("wifi_password", "another-secret-1", msg, sizeof(msg)) == ESP_OK);
    CHECK(strstr(msg, "another") == NULL);
    CHECK(cfg_set_by_key("wifi_password", "bad", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(strstr(msg, "bad") == NULL);

    /* No key's text shows a stored secret, and no secret is the page's. */
    const char *wifi_secret = "Sentinel-Wifi-7f3a", *ap_secret = "Sentinel-Ap-7f3a";
    CHECK(cfg_set_wifi("Net", wifi_secret) == ESP_OK);
    CHECK(cfg_set_ap_key(ap_secret) == ESP_OK);
    cfg_format_all(buf, sizeof(buf));
    CHECK(strstr(buf, "Sentinel") == NULL);
    for (int k = 0; k < K_COUNT; ++k) {
        CHECK(cfg_get_by_key(cfg_desc[k].text, buf, sizeof(buf)) == ESP_OK);
        CHECK(strstr(buf, "Sentinel") == NULL);
        CHECK(!(cfg_desc[k].type == CFG_T_SECRET && (cfg_desc[k].flags & CFG_F_WEB)));
    }
    CHECK(cfg_set_by_key("ap_key", "Sentinel-Ap-8f3a", msg, sizeof(msg)) == ESP_OK);
    CHECK(strstr(msg, "Sentinel") == NULL);
}

static int s_events[CFG_KEY_ALL + 1];
static int s_events_b;

static void count_cb(cfg_key_t key, void *ctx)
{
    CHECK(ctx == &s_events);
    s_events[key]++;
}

/* A listener may call getters and setters (the lock is not held). */
static void reentrant_cb(cfg_key_t key, void *ctx)
{
    (void)ctx;
    s_events_b++;
    if (key == CFG_KEY_CODEC) {
        CHECK(cfg_get_codec() == CFG_CODEC_SBC);
        CHECK(cfg_set_volume(11) == ESP_OK);
    }
}

static void test_notify(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    s_events_b = 0;
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_on_change(reentrant_cb, NULL) == ESP_OK);
    CHECK(cfg_on_change(NULL, NULL) == ESP_ERR_INVALID_ARG);

    const uint8_t addr[6] = { 1, 2, 3, 4, 5, 6 };
    CHECK(cfg_set_wifi("Net", "12345678") == ESP_OK);
    CHECK(cfg_set_player_name("P") == ESP_OK);
    CHECK(cfg_set_speaker_addr(addr) == ESP_OK);
    CHECK(cfg_set_speaker_name("S") == ESP_OK);
    CHECK(cfg_set_codec(CFG_CODEC_SBC) == ESP_OK); /* reentrant_cb sets volume */
    CHECK(cfg_set_output_delay_ms(1) == ESP_OK);
    CHECK(cfg_set_ring_ms(100) == ESP_OK);
    CHECK(s_events[CFG_KEY_WIFI] == 1);
    CHECK(s_events[CFG_KEY_PLAYER_NAME] == 1);
    CHECK(s_events[CFG_KEY_SPEAKER] == 2);
    CHECK(s_events[CFG_KEY_CODEC] == 1);
    CHECK(s_events[CFG_KEY_VOLUME] == 1);
    CHECK(s_events[CFG_KEY_OUTPUT_DELAY] == 1);
    CHECK(s_events[CFG_KEY_RING] == 1);
    CHECK(s_events_b == 8);
    CHECK(cfg_get_volume() == 11);

    /* Rejected values notify nobody. */
    CHECK(cfg_set_ring_ms(10) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_codec((cfg_codec_t)9) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_codec((cfg_codec_t)6) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_wifi("", "12345678") == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_wifi("Net", "short") == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_player_name("bad\n") == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_output_delay_ms(5001) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_volume(101) == ESP_ERR_INVALID_ARG);
    const uint8_t zero[6] = { 0 };
    CHECK(cfg_set_speaker_addr(zero) == ESP_ERR_INVALID_ARG);
    CHECK(s_events_b == 8);

    /* The table fills up. */
    for (int i = 2; i < CFG_MAX_LISTENERS; ++i) {
        CHECK(cfg_on_change(reentrant_cb, NULL) == ESP_OK);
    }
    CHECK(cfg_on_change(reentrant_cb, NULL) == ESP_ERR_NO_MEM);
}

static void test_unchanged_no_write(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    const uint8_t addr[6] = { 1, 2, 3, 4, 5, 6 };
    CHECK(cfg_set_volume(30) == ESP_OK);
    CHECK(cfg_set_wifi("Net", "12345678") == ESP_OK);
    CHECK(cfg_set_speaker(addr, "S") == ESP_OK);
    CHECK(cfg_set_player_name("P") == ESP_OK);
    unsigned w = fake_write_count();
    int before = s_events[CFG_KEY_VOLUME] + s_events[CFG_KEY_WIFI] + s_events[CFG_KEY_SPEAKER] +
                 s_events[CFG_KEY_PLAYER_NAME] + s_events[CFG_KEY_CODEC] + s_events[CFG_KEY_OUTPUT_DELAY];

    CHECK(cfg_set_volume(30) == ESP_OK);
    CHECK(cfg_set_wifi("Net", "12345678") == ESP_OK);
    CHECK(cfg_set_speaker(addr, "S") == ESP_OK);
    CHECK(cfg_set_speaker_addr(addr) == ESP_OK);
    CHECK(cfg_set_speaker_name("S") == ESP_OK);
    CHECK(cfg_set_player_name("P") == ESP_OK);
    CHECK(cfg_set_codec(CFG_CODEC_AUTO) == ESP_OK);
    CHECK(cfg_set_output_delay_ms(CFG_DEFAULT_OUTPUT_DELAY_MS) == ESP_OK);
    CHECK(fake_write_count() == w);
    int after = s_events[CFG_KEY_VOLUME] + s_events[CFG_KEY_WIFI] + s_events[CFG_KEY_SPEAKER] +
                s_events[CFG_KEY_PLAYER_NAME] + s_events[CFG_KEY_CODEC] + s_events[CFG_KEY_OUTPUT_DELAY];
    CHECK(after == before);

    /* Default name when already default, clearing what is clear. */
    CHECK(cfg_set_player_name(NULL) == ESP_OK);
    w = fake_write_count();
    CHECK(cfg_set_player_name("") == ESP_OK);
    CHECK(fake_write_count() == w);
    CHECK(cfg_clear_wifi() == ESP_OK);
    w = fake_write_count();
    CHECK(cfg_clear_wifi() == ESP_OK);
    CHECK(fake_write_count() == w);
    CHECK(cfg_set_speaker(NULL, NULL) == ESP_OK);
    w = fake_write_count();
    CHECK(cfg_set_speaker(NULL, "") == ESP_OK);
    CHECK(cfg_set_speaker_addr(NULL) == ESP_OK);
    CHECK(fake_write_count() == w);
}

static void test_write_failure(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_set_output_delay_ms(300) == ESP_OK);
    fake_fail_writes(0x1105); /* some NVS error */
    CHECK(cfg_set_output_delay_ms(400) == 0x1105);
    CHECK(cfg_get_output_delay_ms() == 300);
    CHECK(cfg_set_wifi("Net", "12345678") == 0x1105);
    CHECK(!cfg_get_wifi(NULL, NULL));
    char msg[128];
    CHECK(cfg_set_by_key("volume", "9", msg, sizeof(msg)) == 0x1105);
    CHECK(strncmp(msg, "storage error", 13) == 0);
    CHECK(cfg_get_volume() == CFG_DEFAULT_VOLUME);
    CHECK(cfg_factory_reset() == 0x1105);
    CHECK(cfg_get_output_delay_ms() == 300);
    CHECK(s_events[CFG_KEY_OUTPUT_DELAY] == 1);
    CHECK(s_events[CFG_KEY_WIFI] == 0);
    CHECK(s_events[CFG_KEY_ALL] == 0);
    /* A store that finds no memory says so, not "storage error". */
    fake_fail_writes(ESP_ERR_NO_MEM);
    CHECK(cfg_set_by_key("volume", "9", msg, sizeof(msg)) == ESP_ERR_NO_MEM);
    CHECK(strncmp(msg, "no memory", 9) == 0);
    CHECK(strstr(msg, "storage") == NULL);
    CHECK(strcmp(cfg_store_fail_text(ESP_ERR_NO_MEM), "no memory") == 0);
    CHECK(strcmp(cfg_store_fail_text(0x1105), "storage error") == 0);
    fake_fail_writes(ESP_OK);
}

static void test_open_failure(void)
{
    cfg_test_forget();
    fake_reset();
    fake_put_u32("delay_ms", 900);
    fake_fail_open(0x1101);
    CHECK(cfg_init() == 0x1101);
    /* Defaults, nothing read from the unopened store. */
    CHECK(cfg_get_output_delay_ms() == CFG_DEFAULT_OUTPUT_DELAY_MS);
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    CHECK_STR(name, "aptx-bridge-3456");
    CHECK(cfg_set_output_delay_ms(100) == 0x1101);
    CHECK(cfg_get_output_delay_ms() == CFG_DEFAULT_OUTPUT_DELAY_MS);

    /* Setters before cfg_init() refuse. */
    cfg_test_forget();
    fake_reset();
    CHECK(cfg_set_volume(3) == ESP_ERR_INVALID_STATE);
}

static void test_speaker(void)
{
    boot_clean();
    const uint8_t a1[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01 };
    uint8_t a[6];
    char n[CFG_SPEAKER_NAME_MAX];

    /* Address only, then a name for information: both kept. */
    CHECK(cfg_set_speaker_addr(a1) == ESP_OK);
    CHECK(cfg_set_speaker_name("Old Speaker") == ESP_OK);
    CHECK(cfg_get_speaker_addr(a) && memcmp(a, a1, 6) == 0);

    /* Choosing a speaker by name drops the old address. */
    CHECK(cfg_set_speaker(NULL, "New Speaker") == ESP_OK);
    CHECK(!cfg_get_speaker_addr(a));
    cfg_get_speaker_name(n);
    CHECK_STR(n, "New Speaker");
    CHECK(!fake_has("spk_addr"));

    /* The connection manager stores the address it found; name kept. */
    CHECK(cfg_set_speaker_addr(a1) == ESP_OK);
    cfg_get_speaker_name(n);
    CHECK_STR(n, "New Speaker");

    /* Clear both. */
    CHECK(cfg_set_speaker(NULL, NULL) == ESP_OK);
    CHECK(!cfg_get_speaker_addr(a));
    cfg_get_speaker_name(n);
    CHECK_STR(n, "");
    CHECK(!fake_has("spk_addr") && !fake_has("spk_name"));

    /* A 248-byte name round-trips through storage. */
    char longn[CFG_SPEAKER_NAME_MAX];
    memset(longn, 'q', CFG_SPEAKER_NAME_MAX - 1);
    longn[CFG_SPEAKER_NAME_MAX - 1] = '\0';
    CHECK(cfg_set_speaker_name(longn) == ESP_OK);
    reboot();
    cfg_get_speaker_name(n);
    CHECK_STR(n, longn);
}

static void test_factory_reset(void)
{
    boot_clean();
    CHECK(cfg_set_wifi("Net", "12345678") == ESP_OK);
    CHECK(cfg_set_player_name("P") == ESP_OK);
    CHECK(cfg_set_volume(1) == ESP_OK);
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(s_events[CFG_KEY_ALL] == 1);
    CHECK(!cfg_get_wifi(NULL, NULL));
    CHECK(cfg_get_volume() == CFG_DEFAULT_VOLUME);
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    CHECK_STR(name, "aptx-bridge-3456");
    CHECK(!fake_has("wifi_ssid") && !fake_has("name") && !fake_has("volume"));
    reboot();
    CHECK(!cfg_get_wifi(NULL, NULL));
    CHECK(cfg_get_volume() == CFG_DEFAULT_VOLUME);
}

/* ------------------------------------------------------------------------ */

/* Transport, Sendspin buffer and unpaired access: validation, the text
 * interface, persistence, notification. */
static void test_sendspin_settings(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);

    CHECK(cfg_set_transport(CFG_TRANSPORT_PCM) == ESP_OK);
    CHECK(cfg_set_transport(CFG_TRANSPORT_PCM) == ESP_OK); /* unchanged: no event */
    CHECK(cfg_set_transport((cfg_transport_t)3) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_sendspin_buf_kb(64) == ESP_OK);
    CHECK(cfg_set_sendspin_buf_kb(15) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_sendspin_buf_kb(4097) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_sendspin_guest(true) == ESP_OK);
    CHECK(s_events[CFG_KEY_TRANSPORT] == 1);
    CHECK(s_events[CFG_KEY_SENDSPIN_BUF] == 1);
    CHECK(s_events[CFG_KEY_SENDSPIN_GUEST] == 1);

    char msg[128];
    CHECK(cfg_set_by_key("transport", "flac", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "transport=flac");
    CHECK(cfg_set_by_key("transport", "mp3", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "transport must be auto, flac or pcm");
    CHECK(cfg_set_by_key("sendspin_buf", "0", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "sendspin_buf=0");
    CHECK(cfg_set_by_key("sendspin_buf", "8", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("sendspin_buf", "2048", msg, sizeof(msg)) == ESP_OK);
    CHECK(cfg_set_by_key("sendspin_guest", "off", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "sendspin_guest=off");
    CHECK(cfg_set_by_key("sendspin_guest", "maybe", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("sendspin_guest", "on", msg, sizeof(msg)) == ESP_OK);

    reboot();
    CHECK(cfg_get_transport() == CFG_TRANSPORT_FLAC);
    CHECK(cfg_get_sendspin_buf_kb() == 2048);
    CHECK(cfg_get_sendspin_guest());

    /* Out-of-range stored values fall back to the defaults. */
    fake_put_u32("transport", 3);
    fake_put_u32("ss_buf_kb", 5);
    fake_put_u32("ss_guest", 2);
    reboot();
    CHECK(cfg_get_transport() == CFG_TRANSPORT_AUTO);
    CHECK(cfg_get_sendspin_buf_kb() == 0);
    CHECK(!cfg_get_sendspin_guest());

    /* A factory reset turns unpaired access off again. */
    CHECK(cfg_set_sendspin_guest(true) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(!cfg_get_sendspin_guest());
}

static void test_bt_link_settings(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);

    CHECK(cfg_set_bt_afh_auto(true) == ESP_OK); /* default: no write, no event */
    CHECK(cfg_set_bt_master(true) == ESP_OK);
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_BT_AFH] == 0);
    CHECK(s_events[CFG_KEY_BT_ROLE] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("bt_afh", "off", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "bt_afh=off");
    CHECK(cfg_set_by_key("bt_afh", "on", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "bt_afh must be auto or off");
    CHECK(cfg_set_by_key("bt_role", "ANY", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "bt_role=any");
    CHECK(cfg_set_by_key("bt_role", "slave", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "bt_role must be master, ask or any");
    CHECK(s_events[CFG_KEY_BT_AFH] == 1);
    CHECK(s_events[CFG_KEY_BT_ROLE] == 1);

    reboot();
    CHECK(!cfg_get_bt_afh_auto());
    CHECK(!cfg_get_bt_master());

    /* Out-of-range stored values fall back to the defaults. */
    fake_put_u32("bt_afh", 7);
    fake_put_u32("bt_master", 2);
    reboot();
    CHECK(cfg_get_bt_afh_auto());
    CHECK(cfg_get_bt_master());

    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_MASTER);

    /* ask: the master role asked for, no reconnect for it. */
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    int ev = s_events[CFG_KEY_BT_ROLE];
    CHECK(cfg_set_by_key("bt_role", "ask", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "bt_role=ask");
    CHECK(s_events[CFG_KEY_BT_ROLE] == ev + 1);
    CHECK(cfg_get_bt_master());
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_ASK);
    CHECK(cfg_set_bt_role(CFG_BT_ROLE_ASK) == ESP_OK);
    CHECK(s_events[CFG_KEY_BT_ROLE] == ev + 1);
    reboot();
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_ASK);
    CHECK(cfg_get_by_key("bt_role", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "bt_role=ask");
    /* master clears it; any as well; a stored ask without master is any. */
    CHECK(cfg_set_bt_master(true) == ESP_OK);
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_MASTER);
    reboot();
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_MASTER);
    fake_put_u32("bt_master", 0);
    fake_put_u32("bt_ask", 1);
    reboot();
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_ANY);
    CHECK(cfg_set_bt_role((cfg_bt_role_t)7) == ESP_ERR_INVALID_ARG);

    CHECK(cfg_set_bt_role(CFG_BT_ROLE_ASK) == ESP_OK);
    CHECK(cfg_set_bt_afh_auto(false) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(cfg_get_bt_afh_auto());
    CHECK(cfg_get_bt_master());
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_MASTER);
}

/* rate and bits: values, persistence, events, defaults. */
/*
 * LDAC settings: the codec value and the quality are plain stored values,
 * the same in every image (the settings component knows no codec).
 */
static void test_ldac_settings(void)
{
    cfg_ldac_q_t q = CFG_LDAC_Q_MQ;
    CHECK(cfg_ldac_q_parse("auto", &q) && q == CFG_LDAC_Q_AUTO);
    CHECK(cfg_ldac_q_parse("HQ", &q) && q == CFG_LDAC_Q_HQ);
    CHECK(cfg_ldac_q_parse("sq", &q) && q == CFG_LDAC_Q_SQ);
    CHECK(cfg_ldac_q_parse("Mq", &q) && q == CFG_LDAC_Q_MQ);
    CHECK(!cfg_ldac_q_parse("q0", &q));
    CHECK(!cfg_ldac_q_parse("", &q));
    CHECK(!cfg_ldac_q_parse("hq ", &q));
    CHECK(!cfg_ldac_q_parse(NULL, &q));
    CHECK_STR(cfg_ldac_q_name(CFG_LDAC_Q_AUTO), "auto");
    CHECK_STR(cfg_ldac_q_name(CFG_LDAC_Q_HQ), "hq");
    CHECK_STR(cfg_ldac_q_name(CFG_LDAC_Q_SQ), "sq");
    CHECK_STR(cfg_ldac_q_name(CFG_LDAC_Q_MQ), "mq");
    CHECK_STR(cfg_ldac_q_name((cfg_ldac_q_t)4), "?");
    /* Stored values: append only. */
    CHECK(CFG_LDAC_Q_AUTO == 0 && CFG_LDAC_Q_HQ == 1 && CFG_LDAC_Q_SQ == 2 && CFG_LDAC_Q_MQ == 3 &&
          CFG_LDAC_Q_MAX == CFG_LDAC_Q_MQ);

    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_set_ldac_q(CFG_LDAC_Q_HQ) == ESP_OK); /* default: no write, no event */
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_LDAC_Q] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("ldac_q", "sq", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ldac_q=sq");
    CHECK(cfg_set_by_key("ldac_q", "q1", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "ldac_q must be auto, hq, sq or mq");
    CHECK(cfg_set_ldac_q((cfg_ldac_q_t)4) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_LDAC_Q] == 1);
    CHECK(cfg_get_by_key("ldac_q", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ldac_q=sq");
    CHECK(fake_has("ldac_q"));

    CHECK(cfg_set_by_key("codec", "LDAC", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "codec=ldac");
    CHECK(s_events[CFG_KEY_CODEC] == 1);

    reboot();
    CHECK(cfg_get_ldac_q() == CFG_LDAC_Q_SQ);
    CHECK(cfg_get_codec() == CFG_CODEC_LDAC);
    CHECK(cfg_set_ldac_q(CFG_LDAC_Q_AUTO) == ESP_OK);
    reboot();
    CHECK(cfg_get_ldac_q() == CFG_LDAC_Q_AUTO);

    /* A stored value outside the enum falls back to the default. */
    fake_put_u32("ldac_q", 4);
    reboot();
    CHECK(cfg_get_ldac_q() == CFG_LDAC_Q_HQ);

    CHECK(cfg_set_ldac_q(CFG_LDAC_Q_MQ) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(cfg_get_ldac_q() == CFG_LDAC_Q_HQ);
    CHECK(cfg_get_codec() == CFG_CODEC_AUTO);

    boot_clean();
}

/* coex: auto | stock, stored in every image (only an image with the
 * coexistence policy applies it). */
static void test_coex_setting(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(!cfg_get_coex_stock());
    CHECK(cfg_set_coex_stock(false) == ESP_OK); /* default: no write, no event */
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_COEX] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("coex", "STOCK", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "coex=stock");
    CHECK(cfg_set_by_key("coex", "off", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "coex must be auto or stock");
    CHECK(s_events[CFG_KEY_COEX] == 1);
    CHECK(cfg_get_by_key("coex", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "coex=stock");
    CHECK(fake_has("coex"));

    reboot();
    CHECK(cfg_get_coex_stock());

    /* A stored value outside the range falls back to the default. */
    fake_put_u32("coex", 2);
    reboot();
    CHECK(!cfg_get_coex_stock());

    CHECK(cfg_set_coex_stock(true) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(!cfg_get_coex_stock());

    boot_clean();
}

/*
 * rate_max and rate_mode: parse and names, stored values append only,
 * defaults (48000, fixed: the offer before these settings), store, load,
 * a value outside the enum falls back to the default, one event per key.
 */
static void test_rate_settings(void)
{
    cfg_rate_max_t m = CFG_RATE_MAX_AUTO;
    CHECK(cfg_rate_max_parse("48000", &m) && m == CFG_RATE_MAX_48K);
    CHECK(cfg_rate_max_parse("96000", &m) && m == CFG_RATE_MAX_96K);
    CHECK(cfg_rate_max_parse("AUTO", &m) && m == CFG_RATE_MAX_AUTO);
    CHECK(!cfg_rate_max_parse("44100", &m));
    CHECK(!cfg_rate_max_parse("88200", &m));
    CHECK(!cfg_rate_max_parse("", &m));
    CHECK(!cfg_rate_max_parse(NULL, &m));
    CHECK_STR(cfg_rate_max_name(CFG_RATE_MAX_48K), "48000");
    CHECK_STR(cfg_rate_max_name(CFG_RATE_MAX_96K), "96000");
    CHECK_STR(cfg_rate_max_name(CFG_RATE_MAX_AUTO), "auto");
    CHECK_STR(cfg_rate_max_name((cfg_rate_max_t)3), "?");
    CHECK(cfg_rate_max_hz(CFG_RATE_MAX_48K) == 48000 && cfg_rate_max_hz(CFG_RATE_MAX_96K) == 96000 &&
          cfg_rate_max_hz(CFG_RATE_MAX_AUTO) == 96000);
    cfg_rate_mode_t r = CFG_RATE_MODE_FOLLOW;
    CHECK(cfg_rate_mode_parse("fixed", &r) && r == CFG_RATE_MODE_FIXED);
    CHECK(cfg_rate_mode_parse("Follow", &r) && r == CFG_RATE_MODE_FOLLOW);
    CHECK(!cfg_rate_mode_parse("auto", &r));
    CHECK(!cfg_rate_mode_parse(NULL, &r));
    CHECK_STR(cfg_rate_mode_name(CFG_RATE_MODE_FIXED), "fixed");
    CHECK_STR(cfg_rate_mode_name(CFG_RATE_MODE_FOLLOW), "follow");
    CHECK_STR(cfg_rate_mode_name((cfg_rate_mode_t)2), "?");
    /* Stored values: append only. */
    CHECK(CFG_RATE_MAX_48K == 0 && CFG_RATE_MAX_96K == 1 && CFG_RATE_MAX_AUTO == 2 &&
          CFG_RATE_MAX_MAX == CFG_RATE_MAX_AUTO);
    CHECK(CFG_RATE_MODE_FIXED == 0 && CFG_RATE_MODE_FOLLOW == 1 && CFG_RATE_MODE_MAX == CFG_RATE_MODE_FOLLOW);

    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_set_rate_max(CFG_RATE_MAX_96K) == ESP_OK);   /* defaults: no write, no event */
    CHECK(cfg_set_rate_mode(CFG_RATE_MODE_FIXED) == ESP_OK);
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_RATE_MAX] == 0 && s_events[CFG_KEY_RATE_MODE] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("rate_max", "auto", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "rate_max=auto");
    CHECK(cfg_set_by_key("rate_max", "192000", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "rate_max must be 48000, 96000 or auto");
    CHECK(cfg_set_by_key("rate_mode", "follow", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "rate_mode=follow");
    CHECK(cfg_set_by_key("rate_mode", "both", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "rate_mode must be fixed or follow");
    CHECK(cfg_set_rate_max((cfg_rate_max_t)3) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_rate_mode((cfg_rate_mode_t)2) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_RATE_MAX] == 1 && s_events[CFG_KEY_RATE_MODE] == 1);
    CHECK(s_events[CFG_KEY_RATE] == 0 && s_events[CFG_KEY_LDAC_Q] == 0);
    CHECK(cfg_get_by_key("rate_max", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "rate_max=auto");
    CHECK(cfg_get_by_key("rate_mode", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "rate_mode=follow");
    CHECK(fake_has("rate_max") && fake_has("rate_mode"));

    reboot();
    CHECK(cfg_get_rate_max() == CFG_RATE_MAX_AUTO);
    CHECK(cfg_get_rate_mode() == CFG_RATE_MODE_FOLLOW);
    CHECK(cfg_set_rate_max(CFG_RATE_MAX_96K) == ESP_OK);
    reboot();
    CHECK(cfg_get_rate_max() == CFG_RATE_MAX_96K);

    /* Stored values outside the enums fall back to the defaults. */
    fake_put_u32("rate_max", 3);
    fake_put_u32("rate_mode", 7);
    reboot();
    CHECK(cfg_get_rate_max() == CFG_RATE_MAX_96K);
    CHECK(cfg_get_rate_mode() == CFG_RATE_MODE_FIXED);

    CHECK(cfg_set_rate_max(CFG_RATE_MAX_AUTO) == ESP_OK);
    CHECK(cfg_set_rate_mode(CFG_RATE_MODE_FOLLOW) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(cfg_get_rate_max() == CFG_RATE_MAX_96K);
    CHECK(cfg_get_rate_mode() == CFG_RATE_MODE_FIXED);

    boot_clean();
}

/* netcon_port: 0 (the build's default) or 1..65535, stored, reset by a
 * factory reset. */
static void test_netcon_port(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_get_netcon_port() == 0);
    CHECK(cfg_set_netcon_port(0) == ESP_OK);   /* default: no write, no event */
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_NETCON_PORT] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("netcon_port", "2424", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "netcon_port=2424");
    CHECK(cfg_set_by_key("netcon_port", "65536", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "netcon_port must be 0 (the build's default) or an integer 1..65535");
    CHECK(cfg_set_by_key("netcon_port", "-1", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_netcon_port(65536) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_NETCON_PORT] == 1);
    CHECK(cfg_get_by_key("netcon_port", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "netcon_port=2424");

    reboot();
    CHECK(cfg_get_netcon_port() == 2424);
    fake_put_u32("netcon_port", 70000);
    reboot();
    CHECK(cfg_get_netcon_port() == 0);
    CHECK(cfg_set_netcon_port(65535) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(cfg_get_netcon_port() == 0);

    boot_clean();
}

/* wifi_ch: 0 (any) or a channel 1..13. */
static void test_wifi_ch(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_get_wifi_ch() == 0);
    CHECK(cfg_set_wifi_ch(0) == ESP_OK);   /* default: no write, no event */
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_WIFI_CH] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("wifi_ch", "1", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "wifi_ch=1");
    CHECK(cfg_set_by_key("wifi_ch", "14", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "wifi_ch must be 0 (any channel) or a channel 1..13");
    CHECK(cfg_set_wifi_ch(14) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_WIFI_CH] == 1);
    CHECK(s_events[CFG_KEY_WIFI] == 0);

    reboot();
    CHECK(cfg_get_wifi_ch() == 1);
    fake_put_u32("wifi_ch", 40);
    reboot();
    CHECK(cfg_get_wifi_ch() == 0);
}

/* serial and netcon: on, off or default, stored and read back at the next start. */
static void test_consoles(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_get_serial() == CFG_CONSOLE_DEFAULT);
    CHECK(cfg_get_netcon() == CFG_CONSOLE_DEFAULT);
    CHECK(cfg_set_serial(CFG_CONSOLE_DEFAULT) == ESP_OK);   /* default: no write */
    CHECK(fake_write_count() == 0);

    char msg[160];
    CHECK(cfg_set_by_key("serial", "off", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "serial=off");
    CHECK(cfg_set_by_key("netcon", "on", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "netcon=on");
    CHECK(cfg_set_by_key("serial", "maybe", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_serial(3) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_SERIAL] == 1);
    CHECK(s_events[CFG_KEY_NETCON] == 1);

    reboot();
    CHECK(cfg_get_serial() == CFG_CONSOLE_OFF);
    CHECK(cfg_get_netcon() == CFG_CONSOLE_ON);
    CHECK(cfg_set_by_key("serial", "", msg, sizeof(msg)) == ESP_OK);   /* back to the build's default */
    CHECK_STR(msg, "serial=default");
    fake_put_u32("netcon", 7);
    reboot();
    CHECK(cfg_get_serial() == CFG_CONSOLE_DEFAULT);
    CHECK(cfg_get_netcon() == CFG_CONSOLE_DEFAULT);   /* a bad stored value is ignored */
}

/* The boot decision: the build's defaults, and a console kept on where it is the only way in. */
static void test_console_plan(void)
{
    const uint32_t D = CFG_CONSOLE_DEFAULT, ON = CFG_CONSOLE_ON, OFF = CFG_CONSOLE_OFF;
    cfg_console_plan_t p;
    /* development image (network console built in, serial on by default) */
    p = cfg_console_plan(D, D, true, true, false);
    CHECK(p.serial && p.netcon && !p.netcon_kept && !p.serial_kept);
    p = cfg_console_plan(OFF, D, true, true, false);        /* serial off: netcon carries on */
    CHECK(!p.serial && p.netcon && !p.netcon_kept && !p.serial_kept);
    p = cfg_console_plan(ON, OFF, true, true, false);       /* netcon off with serial on: honoured */
    CHECK(p.serial && !p.netcon);
    p = cfg_console_plan(OFF, OFF, true, true, false);      /* both off: netcon kept, the only way in */
    CHECK(!p.serial && p.netcon && p.netcon_kept);
    /* a network console image built with serial off by default */
    p = cfg_console_plan(D, D, false, true, false);
    CHECK(!p.serial && p.netcon);
    p = cfg_console_plan(ON, D, false, true, false);
    CHECK(p.serial && p.netcon);
    /* application image without the network console: serial always on, whatever is stored or built */
    for (int def = 0; def < 2; def++) {
        p = cfg_console_plan(D, D, def != 0, false, false);
        CHECK(p.serial && !p.netcon && !p.serial_kept);
        p = cfg_console_plan(ON, ON, def != 0, false, false);
        CHECK(p.serial && !p.netcon && !p.serial_kept);
        p = cfg_console_plan(OFF, D, def != 0, false, false);
        CHECK(p.serial && !p.netcon && p.serial_kept);
        p = cfg_console_plan(OFF, OFF, def != 0, false, false);
        CHECK(p.serial && !p.netcon && p.serial_kept);
    }
    /* recovery image (no network console, serial forced): on whatever is stored */
    for (uint32_t st = 0; st <= 2; st++) {
        p = cfg_console_plan(st, OFF, false, false, true);
        CHECK(p.serial && !p.netcon && p.serial_kept == (st == OFF));
        p = cfg_console_plan(st, D, true, false, true);
        CHECK(p.serial && !p.netcon);
    }
    /* forced serial in an image that also has the network console: serial on, netcon by its setting */
    p = cfg_console_plan(OFF, OFF, true, true, true);
    CHECK(p.serial && p.serial_kept && !p.netcon);
}

/* ota_port: the same rules as netcon_port. */
static void test_ota_port(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_get_ota_port() == 0);
    char msg[128];
    CHECK(cfg_set_by_key("ota_port", "3333", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ota_port=3333");
    CHECK(cfg_set_by_key("ota_port", "65536", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "ota_port must be 0 (the build's default) or an integer 1..65535");
    CHECK(cfg_set_ota_port(65536) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_OTA_PORT] == 1);
    reboot();
    CHECK(cfg_get_ota_port() == 3333);
    fake_put_u32("ota_port", 70000);
    reboot();
    CHECK(cfg_get_ota_port() == 0);
    CHECK(cfg_set_ota_port(4000) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(cfg_get_ota_port() == 0);
    boot_clean();
}

/* ap and ap_key: the set-up access point (cfg_ap.h). The key is never
 * shown, only whether one is set. */
static void test_ap_settings(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(!cfg_get_ap_on());
    CHECK(!cfg_get_ap_key(NULL));
    char msg[128], key[CFG_AP_KEY_MAX];
    CHECK(cfg_set_by_key("ap", "on", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ap=on");
    CHECK(cfg_set_by_key("ap", "yes", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "ap must be auto (up only while no network is usable) or on (always)");
    CHECK(cfg_set_by_key("ap_key", "short", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "ap_key must be empty (open access point) or 8..63 printable ASCII characters");
    CHECK(cfg_set_by_key("ap_key", "set-up key 1", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ap_key=<set>");
    CHECK(cfg_get_by_key("ap_key", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ap_key=<set>");
    CHECK(cfg_get_ap_key(key) && strcmp(key, "set-up key 1") == 0);
    CHECK(s_events[CFG_KEY_AP] == 2);
    CHECK(cfg_set_ap_key("set-up key 1") == ESP_OK);      /* unchanged: no event */
    CHECK(s_events[CFG_KEY_AP] == 2);
    reboot();
    CHECK(cfg_get_ap_on());
    CHECK(cfg_get_ap_key(key) && strcmp(key, "set-up key 1") == 0);
    CHECK(cfg_set_by_key("ap_key", "", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "ap_key=<none>");
    CHECK(cfg_set_by_key("ap", "auto", msg, sizeof(msg)) == ESP_OK);
    reboot();
    CHECK(!cfg_get_ap_on() && !cfg_get_ap_key(NULL));
    /* A damaged stored key falls back to open; a factory reset opens it. */
    fake_put_str("ap_key", "bad");
    reboot();
    CHECK(!cfg_get_ap_key(NULL));
    CHECK(cfg_set_ap_key("another-key") == ESP_OK && cfg_set_ap_on(true) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(!cfg_get_ap_on() && !cfg_get_ap_key(NULL));
    /* Key rule. */
    CHECK(cfg_ap_key_valid(""));
    CHECK(cfg_ap_key_valid("12345678"));
    CHECK(!cfg_ap_key_valid("1234567"));
    char k63[64], k64[65];
    memset(k63, 'k', 63);
    k63[63] = '\0';
    memset(k64, 'a', 64);
    k64[64] = '\0';
    CHECK(cfg_ap_key_valid(k63));
    CHECK(!cfg_ap_key_valid(k64));        /* no 64-digit key for the soft-AP */
    CHECK(!cfg_ap_key_valid("tab\tinside"));
    CHECK(!cfg_ap_key_valid(NULL));
    boot_clean();
}

static void test_sbc_setting(void)
{
    char msg[160];
    cfg_test_forget();
    fake_reset();
    CHECK(cfg_init() == ESP_OK);
    CHECK(cfg_set_by_key("sbc", "dual", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "sbc=dual,loudness,auto");
    CHECK(CFG_SBC_MODE(cfg_get_sbc()) == 2);
    CHECK(cfg_set_by_key("sbc", "dual,snr,45", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "sbc=dual,snr,45");
    CHECK(cfg_get_sbc() == CFG_SBC_PACK(2, 1, 45));
    /* words not given take their default in set */
    CHECK(cfg_set_by_key("sbc", "stereo", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "sbc=stereo,loudness,auto");
    CHECK(cfg_set_by_key("sbc", "joint 38", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "sbc=joint,loudness,38");
    static const char *const bad[] = { "", "mono", "1", "54", "dual,x", "fast", "dual,stereo,snr,loudness,99" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(cfg_set_by_key("sbc", bad[i], msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    }
    CHECK(cfg_get_sbc() == CFG_SBC_PACK(0, 0, 38));
    /* parse over a base keeps what is not named */
    uint32_t v = 0;
    CHECK(cfg_sbc_parse("snr", CFG_SBC_PACK(2, 0, 45), &v));
    CHECK(v == CFG_SBC_PACK(2, 1, 45));
    CHECK(cfg_sbc_parse("auto", CFG_SBC_PACK(2, 1, 45), &v));
    CHECK(v == CFG_SBC_PACK(2, 1, 0));
    CHECK(cfg_set_sbc(CFG_SBC_PACK(3, 0, 0)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_sbc(CFG_SBC_PACK(0, 0, 1)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_sbc(0x10000u) == ESP_ERR_INVALID_ARG);
    /* stored values: valid ones load, others fall back to the default */
    static const struct { uint32_t stored, loaded; } k[] = {
        { 0, 0 }, { CFG_SBC_PACK(2, 1, 49), CFG_SBC_PACK(2, 1, 49) }, { CFG_SBC_PACK(3, 0, 0), 0 },
        { CFG_SBC_PACK(1, 0, 54), 0 }, { 0x20u, 0 },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        cfg_test_forget();
        fake_reset();
        fake_put_u32("sbc", k[i].stored);
        CHECK(cfg_init() == ESP_OK);
        CHECK(cfg_get_sbc() == k[i].loaded);
    }
}

static void test_audio_format(void)
{
    boot_clean();
    memset(s_events, 0, sizeof(s_events));
    CHECK(cfg_on_change(count_cb, &s_events) == ESP_OK);
    CHECK(cfg_set_rate(48000) == ESP_OK); /* default: no write, no event */
    CHECK(cfg_set_bits(24) == ESP_OK);
    CHECK(fake_write_count() == 0);
    CHECK(s_events[CFG_KEY_RATE] == 0);

    char msg[128];
    CHECK(cfg_set_by_key("rate", "44100", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "rate=44100");
    CHECK(cfg_set_by_key("rate", "32000", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "rate must be 44100 or 48000");
    CHECK(cfg_set_by_key("rate", "44101", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_by_key("bits", "16", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "bits=16");
    CHECK(cfg_set_by_key("bits", "20", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK_STR(msg, "bits must be 16 or 24");
    CHECK(cfg_set_by_key("bits", "32", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_rate(96000) == ESP_ERR_INVALID_ARG);
    CHECK(cfg_set_bits(8) == ESP_ERR_INVALID_ARG);
    CHECK(s_events[CFG_KEY_RATE] == 1);
    CHECK(s_events[CFG_KEY_BITS] == 1);
    CHECK(cfg_get_by_key("rate", msg, sizeof(msg)) == ESP_OK);
    CHECK_STR(msg, "rate=44100");

    reboot();
    CHECK(cfg_get_rate() == 44100);
    CHECK(cfg_get_bits() == 16);

    /* Stored values that are not allowed fall back to the default. */
    fake_put_u32("rate_hz", 46000);
    fake_put_u32("bits", 20);
    reboot();
    CHECK(cfg_get_rate() == 48000);
    CHECK(cfg_get_bits() == 24);

    CHECK(cfg_set_rate(44100) == ESP_OK);
    CHECK(cfg_factory_reset() == ESP_OK);
    CHECK(cfg_get_rate() == 48000);

    boot_clean();
}

/* ------------------------------------------------------------------------ */
/* Stored names and encodings: the on-flash format that modules already in
 * use carry. Every setting at a value other than its default, written through
 * the typed setters, must leave exactly these entries; the same entries,
 * stored directly, must read back as those values. */

typedef struct {
    const char *key;
    char type;          /* 's' string, 'u' u32, 'b' blob (the address), 'k' blob (the known speakers) */
    uint32_t u;
    const char *s;
} golden_t;

static const uint8_t s_golden_addr[6] = { 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01 };

static const golden_t s_golden[] = {
    { "wifi_ssid", 's', 0, "Golden Net" },
    { "wifi_pass", 's', 0, "golden-pass-1" },
    { "name", 's', 0, "Golden Room" },
    { "spk_addr", 'b', 0, NULL },          /* s_golden_addr */
    { "spk_name", 's', 0, "Golden Speaker" },
    { "codec", 'u', 4, NULL },             /* ldac */
    { "delay_ms", 'u', 250, NULL },
    { "ring_ms", 'u', 300, NULL },
    { "volume", 'u', 40, NULL },
    { "transport", 'u', 1, NULL },         /* flac */
    { "ss_buf_kb", 'u', 64, NULL },
    { "ss_guest", 'u', 1, NULL },
    { "bt_afh", 'u', 0, NULL },            /* off */
    { "bt_master", 'u', 1, NULL },
    { "bt_ask", 'u', 1, NULL },            /* bt_role=ask */
    { "rate_hz", 'u', 44100, NULL },
    { "bits", 'u', 16, NULL },
    { "ldac_q", 'u', 2, NULL },            /* sq */
    { "coex", 'u', 1, NULL },              /* stock */
    { "rate_max", 'u', 0, NULL },          /* 48000 */
    { "rate_mode", 'u', 1, NULL },         /* follow */
    { "netcon_port", 'u', 2323, NULL },
    { "ota_port", 'u', 3232, NULL },
    { "wifi_ch", 'u', 6, NULL },
    { "serial", 'u', 1, NULL },            /* on */
    { "netcon", 'u', 0, NULL },            /* off */
    { "ap_on", 'u', 1, NULL },
    { "ap_key", 's', 0, "golden-ap-key" },
    { "aac_br", 'u', 256, NULL },
    { "sbc", 'u', 0x2D12, NULL },          /* dual (2), snr (bit 4), bitpool 45 (bits 8..15) */
    { "spk_known", 'k', 0, NULL },         /* s_golden_known */
};

/* The known speakers of the golden store: two entries, the target most
 * recent, then another speaker with LDAC last and a control driver. The
 * stored form, record by record; the remaining records are zero. */
static const uint8_t s_golden_other[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
static const uint8_t s_golden_known_head[CFG_KNOWN_HDR_LEN + 2 * CFG_KNOWN_REC_LEN] = {
    0x01, 0x02, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,                   /* version 1, 2 entries, order 7 */
    0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0x01, 0x03, 0x00, 0x07, 0x00, 0x00, 0x00,   /* aptX HD, control unknown, order 7 */
    'G', 'o', 'l', 'd', 'e', 'n', ' ', 'S', 'p', 'e', 'a', 'k', 'e', 'r', 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x04, 0x02, 0x06, 0x00, 0x00, 0x00,   /* LDAC, driver matched, order 6 */
    'O', 't', 'h', 'e', 'r', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static void golden_known(cfg_known_list_t *l)
{
    memset(l, 0, sizeof(*l));
    l->order = 5;
    CHECK(cfg_known_connected(l, s_golden_other, "Other"));   /* order 6 */
    cfg_known_set_codec(l, s_golden_other, CFG_KNOWN_CODEC_LDAC);
    cfg_known_set_control(l, s_golden_other, CFG_KNOWN_CTL_MATCHED);
    CHECK(cfg_known_connected(l, s_golden_addr, "Golden Speaker"));   /* order 7 */
    cfg_known_set_codec(l, s_golden_addr, CFG_KNOWN_CODEC_APTX_HD);
}

static bool golden_known_matches(const uint8_t *data, size_t len)
{
    if (len != CFG_KNOWN_BLOB_LEN || memcmp(data, s_golden_known_head, sizeof(s_golden_known_head)) != 0) {
        return false;
    }
    for (size_t i = sizeof(s_golden_known_head); i < len; i++) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}
#define GOLDEN_N (sizeof(s_golden) / sizeof(s_golden[0]))

static const char *const s_golden_all =
    "wifi_ssid=\"Golden Net\" wifi_password=<set> name=\"Golden Room\" hostname=golden-room "
    "speaker_addr=aa:bb:cc:dd:ee:01 speaker_name=\"Golden Speaker\" codec=ldac delay=250 ring=300 volume=40 "
    "transport=flac sendspin_buf=64 sendspin_guest=on bt_afh=off bt_role=ask rate=44100 bits=16 ldac_q=sq "
    "coex=stock rate_max=48000 rate_mode=follow netcon_port=2323 ota_port=3232 ap=on ap_key=<set> aac_br=256 "
    "sbc=dual,snr,45 wifi_ch=6 serial=on netcon=off";

static bool golden_entry_matches(const golden_t *g, const fake_entry_t *e)
{
    if (e->type != (g->type == 'k' ? 'b' : g->type)) {
        return false;
    }
    switch (g->type) {
    case 's':
        return e->len == strlen(g->s) + 1 && memcmp(e->data, g->s, e->len) == 0;
    case 'u': {
        uint32_t v;
        memcpy(&v, e->data, sizeof(v));
        return e->len == sizeof(v) && v == g->u;
    }
    case 'k':
        return e->type == 'b' && golden_known_matches(e->data, e->len);
    default:
        return e->len == sizeof(s_golden_addr) && memcmp(e->data, s_golden_addr, e->len) == 0;
    }
}

/* The store holds exactly the golden entries, less those named in skip. */
static void check_store_golden(const char *const *skip, size_t nskip)
{
    fake_entry_t e[40];
    unsigned n = fake_dump(e, 40);
    CHECK(n <= 40);
    size_t want = 0;
    for (size_t i = 0; i < GOLDEN_N; ++i) {
        bool skipped = false;
        for (size_t j = 0; j < nskip; ++j) {
            skipped = skipped || strcmp(skip[j], s_golden[i].key) == 0;
        }
        bool found = false;
        for (unsigned k = 0; k < n && k < 40; ++k) {
            if (strcmp(e[k].key, s_golden[i].key) == 0) {
                found = true;
                if (!golden_entry_matches(&s_golden[i], &e[k])) {
                    fprintf(stderr, "stored entry %s differs from the golden one\n", s_golden[i].key);
                    s_failures++;
                }
            }
        }
        if (found == skipped) {
            fprintf(stderr, "stored entry %s: %s\n", s_golden[i].key, found ? "still present" : "missing");
            s_failures++;
        }
        want += skipped ? 0 : 1;
    }
    if (n != want) {
        fprintf(stderr, "store holds %u entries, want %zu\n", n, want);
        s_failures++;
    }
}

static void golden_write(void)
{
    CHECK(cfg_set_wifi("Golden Net", "golden-pass-1") == ESP_OK);
    CHECK(cfg_set_player_name("Golden Room") == ESP_OK);
    CHECK(cfg_set_speaker(s_golden_addr, "Golden Speaker") == ESP_OK);
    CHECK(cfg_set_codec(CFG_CODEC_LDAC) == ESP_OK);
    CHECK(cfg_set_output_delay_ms(250) == ESP_OK);
    CHECK(cfg_set_ring_ms(300) == ESP_OK);
    CHECK(cfg_set_volume(40) == ESP_OK);
    CHECK(cfg_set_transport(CFG_TRANSPORT_FLAC) == ESP_OK);
    CHECK(cfg_set_sendspin_buf_kb(64) == ESP_OK);
    CHECK(cfg_set_sendspin_guest(true) == ESP_OK);
    CHECK(cfg_set_bt_afh_auto(false) == ESP_OK);
    CHECK(cfg_set_bt_role(CFG_BT_ROLE_ASK) == ESP_OK);
    CHECK(cfg_set_rate(44100) == ESP_OK);
    CHECK(cfg_set_bits(16) == ESP_OK);
    CHECK(cfg_set_ldac_q(CFG_LDAC_Q_SQ) == ESP_OK);
    CHECK(cfg_set_coex_stock(true) == ESP_OK);
    CHECK(cfg_set_rate_max(CFG_RATE_MAX_48K) == ESP_OK);
    CHECK(cfg_set_rate_mode(CFG_RATE_MODE_FOLLOW) == ESP_OK);
    CHECK(cfg_set_netcon_port(2323) == ESP_OK);
    CHECK(cfg_set_ota_port(3232) == ESP_OK);
    CHECK(cfg_set_wifi_ch(6) == ESP_OK);
    CHECK(cfg_set_serial(CFG_CONSOLE_ON) == ESP_OK);
    CHECK(cfg_set_netcon(CFG_CONSOLE_OFF) == ESP_OK);
    CHECK(cfg_set_ap_on(true) == ESP_OK);
    CHECK(cfg_set_ap_key("golden-ap-key") == ESP_OK);
    CHECK(cfg_set_aac_br_kbps(256) == ESP_OK);
    CHECK(cfg_set_sbc(CFG_SBC_PACK(2, 1, 45)) == ESP_OK);
    cfg_known_list_t l;
    golden_known(&l);
    uint8_t buf[CFG_KNOWN_BLOB_LEN];
    CHECK(cfg_known_store(&l, buf) == ESP_OK);
}

static void check_getters_golden(void)
{
    char ssid[CFG_SSID_MAX], pass[CFG_PASSWORD_MAX];
    CHECK(cfg_get_wifi(ssid, pass));
    CHECK_STR(ssid, "Golden Net");
    CHECK_STR(pass, "golden-pass-1");
    char name[CFG_PLAYER_NAME_MAX];
    cfg_get_player_name(name);
    CHECK_STR(name, "Golden Room");
    uint8_t a[6];
    CHECK(cfg_get_speaker_addr(a) && memcmp(a, s_golden_addr, 6) == 0);
    char spk[CFG_SPEAKER_NAME_MAX];
    cfg_get_speaker_name(spk);
    CHECK_STR(spk, "Golden Speaker");
    CHECK(cfg_get_codec() == CFG_CODEC_LDAC);
    CHECK(cfg_get_output_delay_ms() == 250);
    CHECK(cfg_get_ring_ms() == 300);
    CHECK(cfg_get_volume() == 40);
    CHECK(cfg_get_transport() == CFG_TRANSPORT_FLAC);
    CHECK(cfg_get_sendspin_buf_kb() == 64);
    CHECK(cfg_get_sendspin_guest());
    CHECK(!cfg_get_bt_afh_auto());
    CHECK(cfg_get_bt_master());
    CHECK(cfg_get_bt_role() == CFG_BT_ROLE_ASK);
    CHECK(cfg_get_rate() == 44100);
    CHECK(cfg_get_bits() == 16);
    CHECK(cfg_get_ldac_q() == CFG_LDAC_Q_SQ);
    CHECK(cfg_get_coex_stock());
    CHECK(cfg_get_rate_max() == CFG_RATE_MAX_48K);
    CHECK(cfg_get_rate_mode() == CFG_RATE_MODE_FOLLOW);
    CHECK(cfg_get_netcon_port() == 2323);
    CHECK(cfg_get_ota_port() == 3232);
    CHECK(cfg_get_wifi_ch() == 6);
    CHECK(cfg_get_serial() == CFG_CONSOLE_ON);
    CHECK(cfg_get_netcon() == CFG_CONSOLE_OFF);
    CHECK(cfg_get_ap_on());
    char key[CFG_AP_KEY_MAX];
    CHECK(cfg_get_ap_key(key));
    CHECK_STR(key, "golden-ap-key");
    CHECK(cfg_get_aac_br_kbps() == 256);
    CHECK(cfg_get_sbc() == CFG_SBC_PACK(2, 1, 45));
    char all[1024];
    cfg_format_all(all, sizeof(all));
    CHECK_STR(all, s_golden_all);
    cfg_known_list_t l, want;
    uint8_t buf[CFG_KNOWN_BLOB_LEN];
    CHECK(cfg_known_load(&l, buf) == ESP_OK);
    golden_known(&want);
    CHECK(memcmp(&l, &want, sizeof(l)) == 0);
}

/* What the text interface answers, key by key: the canonical text of an
 * accepted value and the message for a refused one. */
typedef struct {
    const char *key;
    const char *value;
    esp_err_t err;
    const char *msg;
} text_case_t;

static const text_case_t s_text_cases[] = {
    { "wifi_ssid", "Net 7", ESP_OK, "wifi_ssid=\"Net 7\"" },
    { "wifi_ssid", "123456789012345678901234567890123", ESP_ERR_INVALID_ARG,
      "SSID must be 1..32 bytes without control characters" },
    { "wifi_password", "secret-pass", ESP_OK, "wifi_password=<set>" },
    { "wifi_password", "", ESP_OK, "wifi_password=<none>" },
    { "wifi_password", "short", ESP_ERR_INVALID_ARG,
      "password must be empty, 8..63 printable ASCII characters or 64 hex digits" },
    { "name", "Den", ESP_OK, "name=\"Den\"" },
    { "name", " Den", ESP_ERR_INVALID_ARG,
      "name must be 1..63 bytes, no control characters, no leading/trailing space" },
    { "name", "", ESP_OK, "name=\"aptx-bridge-3456\"" },
    { "hostname", "x", ESP_ERR_NOT_FOUND, "hostname is derived from name and cannot be set" },
    { "speaker_addr", "AA:BB:CC:DD:EE:02", ESP_OK, "speaker_addr=aa:bb:cc:dd:ee:02" },
    { "speaker_addr", "zz", ESP_ERR_INVALID_ARG, "speaker_addr must look like aa:bb:cc:dd:ee:ff" },
    { "speaker_addr", "", ESP_OK, "speaker_addr=<none>" },
    { "speaker_name", "Box", ESP_OK, "speaker_name=\"Box\"" },
    { "speaker_name", "a\x01", ESP_ERR_INVALID_ARG,
      "speaker_name must be at most 248 bytes without control characters" },
    { "speaker_name", "", ESP_OK, "speaker_name=\"\"" },
    { "codec", "LDAC", ESP_OK, "codec=ldac" },
    { "codec", "opus", ESP_ERR_INVALID_ARG, "codec must be auto, ldac, aac, aptxhd, aptx or sbc" },
    { "delay", "0", ESP_OK, "delay=0" },
    { "delay", "5001", ESP_ERR_INVALID_ARG, "delay must be an integer 0..5000 (ms)" },
    { "ring", "2000", ESP_OK, "ring=2000" },
    { "ring", "49", ESP_ERR_INVALID_ARG, "ring must be an integer 50..2000 (ms)" },
    { "volume", "0", ESP_OK, "volume=0" },
    { "volume", "101", ESP_ERR_INVALID_ARG, "volume must be an integer 0..100" },
    { "transport", "pcm", ESP_OK, "transport=pcm" },
    { "transport", "mp3", ESP_ERR_INVALID_ARG, "transport must be auto, flac or pcm" },
    { "sendspin_buf", "4096", ESP_OK, "sendspin_buf=4096" },
    { "sendspin_buf", "8", ESP_ERR_INVALID_ARG, "sendspin_buf must be 0 (automatic) or an integer 16..4096 (KiB)" },
    { "sendspin_buf", "4097", ESP_ERR_INVALID_ARG,
      "sendspin_buf must be 0 (automatic) or an integer 16..4096 (KiB)" },
    { "sendspin_guest", "YES", ESP_OK, "sendspin_guest=on" },
    { "sendspin_guest", "0", ESP_OK, "sendspin_guest=off" },
    { "sendspin_guest", "maybe", ESP_ERR_INVALID_ARG, "sendspin_guest must be on or off" },
    { "bt_afh", "OFF", ESP_OK, "bt_afh=off" },
    { "bt_afh", "Auto", ESP_OK, "bt_afh=auto" },
    { "bt_afh", "on", ESP_ERR_INVALID_ARG, "bt_afh must be auto or off" },
    { "bt_role", "ANY", ESP_OK, "bt_role=any" },
    { "bt_role", "ask", ESP_OK, "bt_role=ask" },
    { "bt_role", "slave", ESP_ERR_INVALID_ARG, "bt_role must be master, ask or any" },
    { "rate", "44100", ESP_OK, "rate=44100" },
    { "rate", "44101", ESP_ERR_INVALID_ARG, "rate must be 44100 or 48000" },
    { "bits", "16", ESP_OK, "bits=16" },
    { "bits", "20", ESP_ERR_INVALID_ARG, "bits must be 16 or 24" },
    { "ldac_q", "MQ", ESP_OK, "ldac_q=mq" },
    { "ldac_q", "lq", ESP_ERR_INVALID_ARG, "ldac_q must be auto, hq, sq or mq" },
    { "coex", "STOCK", ESP_OK, "coex=stock" },
    { "coex", "auto", ESP_OK, "coex=auto" },
    { "coex", "off", ESP_ERR_INVALID_ARG, "coex must be auto or stock" },
    { "rate_max", "auto", ESP_OK, "rate_max=auto" },
    { "rate_max", "192000", ESP_ERR_INVALID_ARG, "rate_max must be 48000, 96000 or auto" },
    { "rate_mode", "follow", ESP_OK, "rate_mode=follow" },
    { "rate_mode", "x", ESP_ERR_INVALID_ARG, "rate_mode must be fixed or follow" },
    { "netcon_port", "65535", ESP_OK, "netcon_port=65535" },
    { "netcon_port", "65536", ESP_ERR_INVALID_ARG,
      "netcon_port must be 0 (the build's default) or an integer 1..65535" },
    { "ota_port", "0", ESP_OK, "ota_port=0" },
    { "ota_port", "65536", ESP_ERR_INVALID_ARG, "ota_port must be 0 (the build's default) or an integer 1..65535" },
    { "ap", "on", ESP_OK, "ap=on" },
    { "ap", "auto", ESP_OK, "ap=auto" },
    { "ap", "ON", ESP_ERR_INVALID_ARG, "ap must be auto (up only while no network is usable) or on (always)" },
    { "ap_key", "12345678", ESP_OK, "ap_key=<set>" },
    { "ap_key", "", ESP_OK, "ap_key=<none>" },
    { "ap_key", "short", ESP_ERR_INVALID_ARG,
      "ap_key must be empty (open access point) or 8..63 printable ASCII characters" },
    { "aac_br", "96", ESP_OK, "aac_br=96" },
    { "aac_br", "Auto", ESP_OK, "aac_br=auto" },
    { "aac_br", "0", ESP_ERR_INVALID_ARG, "aac_br must be auto or an integer 96..320 (kbit/s)" },
    { "sbc", "stereo snr 2", ESP_OK, "sbc=stereo,snr,2" },
    { "sbc", "mono", ESP_ERR_INVALID_ARG,
      "sbc must be MODE[,ALLOC][,BP]: joint|stereo|dual, loudness|snr, auto|2..53" },
    { "wifi_ch", "13", ESP_OK, "wifi_ch=13" },
    { "wifi_ch", "14", ESP_ERR_INVALID_ARG, "wifi_ch must be 0 (any channel) or a channel 1..13" },
    { "serial", "", ESP_OK, "serial=default" },
    { "serial", "off", ESP_OK, "serial=off" },
    { "serial", "x", ESP_ERR_INVALID_ARG,
      "serial and netcon must be on, off or default (\"\"); they take effect at the next start" },
    { "netcon", "on", ESP_OK, "netcon=on" },
    { "netcon", "default", ESP_OK, "netcon=default" },
    { "netcon", "OFF", ESP_ERR_INVALID_ARG,
      "serial and netcon must be on, off or default (\"\"); they take effect at the next start" },
    { "bogus", "1", ESP_ERR_NOT_FOUND, "unknown key" },
};

static void test_stored_golden(void)
{
    /* 1. Golden write. */
    boot_clean();
    golden_write();
    check_store_golden(NULL, 0);
    check_getters_golden();

    /* 2. Golden read. */
    cfg_test_forget();
    fake_reset();
    for (size_t i = 0; i < GOLDEN_N; ++i) {
        const golden_t *g = &s_golden[i];
        if (g->type == 's') {
            fake_put_str(g->key, g->s);
        } else if (g->type == 'u') {
            fake_put_u32(g->key, g->u);
        } else if (g->type == 'k') {
            uint8_t blob[CFG_KNOWN_BLOB_LEN];
            memset(blob, 0, sizeof(blob));
            memcpy(blob, s_golden_known_head, sizeof(s_golden_known_head));
            fake_put_blob(g->key, blob, sizeof(blob));
        } else {
            fake_put_blob(g->key, s_golden_addr, sizeof(s_golden_addr));
        }
    }
    CHECK(cfg_init() == ESP_OK);
    check_getters_golden();
    CHECK(fake_write_count() == 0);

    /* 3. Erase rules: clearing a value erases its entry and nothing else. */
    static const char *const erased[] = { "wifi_ssid", "wifi_pass", "name", "spk_addr", "spk_name",
                                          "ap_key", "ap_on", "bt_ask" };
    CHECK(cfg_clear_wifi() == ESP_OK);
    check_store_golden(erased, 2);
    CHECK(cfg_set_player_name("") == ESP_OK);
    check_store_golden(erased, 3);
    CHECK(cfg_set_speaker_addr(NULL) == ESP_OK);
    check_store_golden(erased, 4);
    CHECK(cfg_set_speaker_name("") == ESP_OK);
    check_store_golden(erased, 5);
    CHECK(cfg_set_ap_key("") == ESP_OK);
    check_store_golden(erased, 6);
    CHECK(cfg_set_ap_on(false) == ESP_OK);
    check_store_golden(erased, 7);
    CHECK(cfg_set_bt_role(CFG_BT_ROLE_MASTER) == ESP_OK);
    check_store_golden(erased, 8);
    /* A password without an SSID is not kept apart: clearing Wi-Fi above
     * erased both. bt_role=any keeps bt_master as 0. */
    CHECK(cfg_set_bt_role(CFG_BT_ROLE_ANY) == ESP_OK);
    CHECK(fake_has("bt_master") && !fake_has("bt_ask"));

    /* 4. Text names. */
    CHECK_STR(cfg_key_list(), "wifi_ssid wifi_password name speaker_addr speaker_name codec delay ring volume "
                              "transport sendspin_buf sendspin_guest bt_afh bt_role rate bits ldac_q coex "
                              "rate_max rate_mode netcon_port ota_port ap ap_key aac_br sbc wifi_ch serial netcon");
    boot_clean();
    char msg[256];
    for (size_t i = 0; i < sizeof(s_text_cases) / sizeof(s_text_cases[0]); ++i) {
        const text_case_t *t = &s_text_cases[i];
        memset(msg, 'z', sizeof(msg));
        esp_err_t err = cfg_set_by_key(t->key, t->value, msg, sizeof(msg));
        if (err != t->err || strcmp(msg, t->msg) != 0) {
            fprintf(stderr, "set %s \"%s\": 0x%x \"%s\", want 0x%x \"%s\"\n", t->key, t->value, (unsigned)err, msg,
                    (unsigned)t->err, t->msg);
            s_failures++;
        }
    }
    boot_clean();
}


/* --- Known speakers (cfg_known.h) ------------------------------------------ */

static void kaddr(uint8_t a[6], unsigned i)
{
    const uint8_t b[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, (uint8_t)(i + 1) };
    memcpy(a, b, 6);
}

/* Add, move to the front, no store for the front again, eviction of the least recent. */
static void test_known_list(void)
{
    cfg_known_list_t l;
    memset(&l, 0, sizeof(l));
    uint8_t a[6], b[6];
    kaddr(a, 0);
    kaddr(b, 1);
    CHECK(cfg_known_connected(&l, a, "A"));
    CHECK(l.n == 1 && l.e[0].order == 1 && strcmp(l.e[0].name, "A") == 0);
    CHECK(!cfg_known_connected(&l, a, NULL));           /* a reconnect of the most recent: no write */
    CHECK(!cfg_known_connected(&l, a, "A renamed"));    /* a new name: RAM only */
    CHECK(strcmp(l.e[0].name, "A renamed") == 0 && l.order == 1);
    CHECK(!cfg_known_connected(&l, a, ""));             /* no name: the old one stays */
    CHECK(strcmp(l.e[0].name, "A renamed") == 0);
    CHECK(cfg_known_connected(&l, b, NULL));
    CHECK(l.n == 2 && memcmp(l.e[0].addr, b, 6) == 0 && l.e[0].name[0] == '\0' && l.e[0].order == 2);
    CHECK(cfg_known_connected(&l, a, NULL));            /* back to a: the order changes */
    CHECK(l.n == 2 && memcmp(l.e[0].addr, a, 6) == 0 && l.e[0].order == 3 && memcmp(l.e[1].addr, b, 6) == 0);
    CHECK(strcmp(l.e[0].name, "A renamed") == 0);
    /* codec and control: RAM only, for a listed address */
    cfg_known_set_codec(&l, b, CFG_KNOWN_CODEC_LDAC);
    cfg_known_set_control(&l, b, CFG_KNOWN_CTL_NONE);
    cfg_known_set_codec(&l, b, 200);                    /* not a codec: ignored */
    cfg_known_set_control(&l, b, 9);
    CHECK(l.e[1].codec == CFG_KNOWN_CODEC_LDAC && l.e[1].control == CFG_KNOWN_CTL_NONE);
    uint8_t c[6];
    kaddr(c, 40);
    cfg_known_set_codec(&l, c, CFG_KNOWN_CODEC_SBC);    /* not listed: nothing */
    CHECK(cfg_known_find(&l, c) < 0 && l.n == 2);
    /* not an address */
    static const uint8_t zero[6];
    CHECK(!cfg_known_connected(&l, zero, "x") && l.n == 2);
    CHECK(!cfg_known_connected(&l, NULL, "x") && !cfg_known_connected(NULL, a, "x"));

    /* Full: the least recently connected leaves. */
    memset(&l, 0, sizeof(l));
    for (unsigned i = 0; i < CFG_KNOWN_MAX; i++) {
        kaddr(a, i);
        CHECK(cfg_known_connected(&l, a, NULL));
    }
    CHECK(l.n == CFG_KNOWN_MAX);
    kaddr(a, 0);
    CHECK(cfg_known_connected(&l, a, NULL));            /* the oldest becomes the newest */
    kaddr(a, CFG_KNOWN_MAX);
    CHECK(cfg_known_connected(&l, a, NULL));            /* a new one: entry 1 (now the oldest) leaves */
    CHECK(l.n == CFG_KNOWN_MAX);
    kaddr(b, 1);
    CHECK(cfg_known_find(&l, b) < 0);
    kaddr(b, 0);
    CHECK(cfg_known_find(&l, b) == 1);
    CHECK(cfg_known_find(&l, a) == 0);
    for (unsigned i = 1; i < l.n; i++) {
        CHECK(l.e[i - 1].order > l.e[i].order);
    }
    /* A long name is cut at a character boundary. */
    char longname[100];
    memset(longname, 'x', sizeof(longname));
    memcpy(&longname[62], "\xc3\xa9", 2);               /* a two-byte character across the cut */
    longname[99] = '\0';
    kaddr(a, 60);
    CHECK(cfg_known_connected(&l, a, longname));
    CHECK(strlen(l.e[0].name) == 62);
    /* The counter's wrap renumbers. */
    l.order = UINT32_MAX;
    kaddr(a, 61);
    CHECK(cfg_known_connected(&l, a, NULL));
    CHECK(l.e[0].order == l.order && l.order <= CFG_KNOWN_MAX + 1);
    for (unsigned i = 1; i < l.n; i++) {
        CHECK(l.e[i - 1].order > l.e[i].order && l.e[i].order >= 1);
    }
}

/* The current target becomes the first entry once, and only when it has reached a link. */
static void test_known_migrate(void)
{
    cfg_known_list_t l;
    memset(&l, 0, sizeof(l));
    uint8_t a[6];
    kaddr(a, 3);
    CHECK(!cfg_known_migrate(&l, false, a, "T", true));   /* no address */
    CHECK(!cfg_known_migrate(&l, true, a, "T", false));   /* never bonded: never connected */
    CHECK(l.n == 0);
    CHECK(cfg_known_migrate(&l, true, a, "T", true));
    CHECK(l.n == 1 && memcmp(l.e[0].addr, a, 6) == 0 && strcmp(l.e[0].name, "T") == 0);
    uint8_t b[6];
    kaddr(b, 4);
    CHECK(!cfg_known_migrate(&l, true, b, "U", true));    /* a list already there is left alone */
    CHECK(l.n == 1);
}

/* The stored form: round trip, bad input, entries out of order or repeated, load and store. */
static void test_known_stored(void)
{
    cfg_known_list_t l, back;
    memset(&l, 0, sizeof(l));
    uint8_t a[6];
    for (unsigned i = 0; i < 4; i++) {
        kaddr(a, i);
        char nm[8];
        snprintf(nm, sizeof(nm), "S%u", i);
        CHECK(cfg_known_connected(&l, a, nm));
        cfg_known_set_codec(&l, a, (uint8_t)(i + 1));
    }
    uint8_t blob[CFG_KNOWN_BLOB_LEN];
    cfg_known_encode(&l, blob);
    CHECK(blob[0] == 1 && blob[1] == 4 && blob[4] == 4);
    CHECK(cfg_known_decode(blob, sizeof(blob), &back));
    CHECK(memcmp(&l, &back, sizeof(l)) == 0);

    uint8_t bad[CFG_KNOWN_BLOB_LEN];
    memcpy(bad, blob, sizeof(bad));
    bad[0] = 2;
    CHECK(!cfg_known_decode(bad, sizeof(bad), &back) && back.n == 0);   /* another version */
    memcpy(bad, blob, sizeof(bad));
    bad[1] = CFG_KNOWN_MAX + 1;
    CHECK(!cfg_known_decode(bad, sizeof(bad), &back));
    CHECK(!cfg_known_decode(blob, sizeof(blob) - 1, &back));
    CHECK(!cfg_known_decode(NULL, sizeof(blob), &back));

    /* Records out of order, a repeated and an empty address, a name without its NUL, odd codes. */
    memcpy(bad, blob, sizeof(bad));
    uint8_t *r0 = &bad[CFG_KNOWN_HDR_LEN], *r1 = r0 + CFG_KNOWN_REC_LEN, *r2 = r1 + CFG_KNOWN_REC_LEN,
            *r3 = r2 + CFG_KNOWN_REC_LEN;
    uint8_t tmp[CFG_KNOWN_REC_LEN];
    memcpy(tmp, r0, sizeof(tmp));
    memcpy(r0, r3, sizeof(tmp));   /* the oldest first */
    memcpy(r3, tmp, sizeof(tmp));
    memcpy(r1, r0, 6);             /* repeats the address of r0 */
    memset(r2, 0, 6);              /* no address */
    memset(&r3[12], 'n', CFG_KNOWN_NAME_MAX);
    r3[6] = 99;
    r3[7] = 99;
    bad[4] = 0;                    /* a counter behind the entries */
    CHECK(cfg_known_decode(bad, sizeof(bad), &back));
    CHECK(back.n == 2);
    CHECK(back.e[0].order == 4 && back.e[1].order == 1);
    CHECK(back.order == 4);
    CHECK(strlen(back.e[0].name) == CFG_KNOWN_NAME_MAX - 1);
    CHECK(back.e[0].codec == CFG_KNOWN_CODEC_NONE && back.e[0].control == CFG_KNOWN_CTL_UNKNOWN);

    /* Load and store through the settings' storage. */
    boot_clean();
    uint8_t buf[CFG_KNOWN_BLOB_LEN];
    CHECK(cfg_known_load(&back, buf) == ESP_ERR_NOT_FOUND && back.n == 0);
    unsigned w = fake_write_count();
    CHECK(cfg_known_store(&l, buf) == ESP_OK);
    CHECK(fake_write_count() == w + 1);
    reboot();
    CHECK(cfg_known_load(&back, buf) == ESP_OK);
    CHECK(memcmp(&l, &back, sizeof(l)) == 0);
    /* The single target is untouched by the list. */
    uint8_t t[6];
    CHECK(!cfg_get_speaker_addr(t));
    fake_put_blob("spk_known", blob, 10);
    CHECK(cfg_known_load(&back, buf) == ESP_ERR_INVALID_SIZE && back.n == 0);
    fake_put_str("spk_known", "x");   /* another type reads as absent */
    CHECK(cfg_known_load(&back, buf) == ESP_ERR_NOT_FOUND && back.n == 0);
    fake_fail_writes(ESP_FAIL);
    CHECK(cfg_known_store(&l, buf) != ESP_OK);
    fake_fail_writes(ESP_OK);
    cfg_test_forget();
    CHECK(cfg_known_store(&l, buf) == ESP_ERR_INVALID_STATE);   /* before cfg_init() */
    CHECK(cfg_known_load(&back, buf) == ESP_ERR_INVALID_STATE);
    boot_clean();
}

/* Each row of the settings table against what the text interface does:
 * order, default, the words and bounds it accepts, its message. */
static void test_table_rows(void)
{
    boot_clean();
    CHECK(K_COUNT == 30);
    char canon[64];
    CHECK(cfg_canon_by_key("codec", "APTX-HD", canon, sizeof(canon)) && strcmp(canon, "aptxhd") == 0);
    CHECK(cfg_canon_by_key("wifi_ch", "07", canon, sizeof(canon)) && strcmp(canon, "7") == 0);
    CHECK(!cfg_canon_by_key("wifi_ch", "14", canon, sizeof(canon)));
    CHECK(cfg_canon_by_key("name", "Den", canon, sizeof(canon)) && strcmp(canon, "Den") == 0);
    CHECK(!cfg_canon_by_key("name", " Den", canon, sizeof(canon)));
    CHECK(!cfg_canon_by_key("wifi_password", "abcdefgh", canon, sizeof(canon)));
    CHECK(!cfg_canon_by_key("bogus", "1", canon, sizeof(canon)));
    CHECK(cfg_canon_by_key("aac_br", "AUTO", canon, sizeof(canon)) && strcmp(canon, "auto") == 0);
    CHECK(!cfg_canon_by_key("codec", "aac", canon, 3));
    CHECK(strcmp(cfg_choice_by_key("ldac_q", 3), "mq") == 0 && cfg_choice_by_key("ldac_q", 4) == NULL);
    CHECK(strcmp(cfg_choice_by_key("ap", 0), "auto") == 0 && cfg_choice_by_key("delay", 0) == NULL);
    CHECK(fake_write_count() == 0);   /* none of these stores anything */
    char all[1024], out[300], want[300], buf[64], msg[256];
    cfg_format_all(all, sizeof(all));
    const char *p = all;
    for (int k = 0; k < K_COUNT; ++k) {
        const cfg_desc_t *d = &cfg_desc[k];
        CHECK(d->text != NULL && d->reason != NULL);
        /* Row order is the order of "get". */
        CHECK(p != NULL && strncmp(p, d->text, strlen(d->text)) == 0 && p[strlen(d->text)] == '=');
        p = p ? strchr(p, '=') : NULL;
        while (p != NULL && *p != '\0' && *p != ' ') {
            p += *p == '"' ? strcspn(p + 1, "\"") + 2 : 1;   /* names in the defaults hold no quote */
        }
        p = p && *p ? p + 1 : p;
        CHECK(cfg_get_by_key(d->text, out, sizeof(out)) == ESP_OK);
        CHECK(!(d->type == CFG_T_SECRET && (d->flags & CFG_F_WEB)));
        /* The page changes these five and no other. */
        bool free_text = false;
        const char *web = cfg_web_key(d->text, &free_text);
        const bool want_web = strcmp(d->text, "name") == 0 || strcmp(d->text, "wifi_ch") == 0 ||
                              strcmp(d->text, "codec") == 0 || strcmp(d->text, "ldac_q") == 0 ||
                              strcmp(d->text, "rate_max") == 0;
        CHECK((web != NULL) == want_web);
        CHECK(web == NULL || (strcmp(web, d->text) == 0 && free_text == (d->type == CFG_T_STR)));

        if (d->type == CFG_T_STR) {
            CHECK(cfg_set_by_key(d->text, "\x01", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
            CHECK_STR(msg, d->reason);
        }
        if (d->type != CFG_T_U32 && d->type != CFG_T_ENUM && d->type != CFG_T_BOOL) {
            continue;
        }
        /* Default. */
        snprintf(buf, sizeof(buf), "%lu", (unsigned long)d->dflt);
        snprintf(want, sizeof(want), "%s=%s", d->text, d->name ? d->name(d->dflt, buf, sizeof(buf)) : buf);
        CHECK_STR(out, want);
        /* Refused text. */
        CHECK(cfg_set_by_key(d->text, "\x01", msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
        CHECK_STR(msg, d->reason);
        if (d->type == CFG_T_U32) {
            const uint32_t edge[2] = { d->min, d->max };
            bool changed = false;
            for (int i = 0; i < 2; ++i) {
                if (d->valid != NULL && !d->valid(edge[i])) {
                    continue;
                }
                snprintf(buf, sizeof(buf), "%lu", (unsigned long)edge[i]);
                const char *w = d->name ? d->name(edge[i], buf, sizeof(buf)) : buf;
                snprintf(want, sizeof(want), "%s=%s", d->text, w);
                CHECK(cfg_set_by_key(d->text, w, msg, sizeof(msg)) == ESP_OK);
                CHECK_STR(msg, want);
                changed = changed || edge[i] != d->dflt;
            }
            CHECK(fake_has(d->nvs) == changed);
            snprintf(buf, sizeof(buf), "%lu", (unsigned long)d->max + 1);
            CHECK(cfg_set_by_key(d->text, buf, msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
            CHECK_STR(msg, d->reason);
            if (d->min > 0) {
                snprintf(buf, sizeof(buf), "%lu", (unsigned long)d->min - 1);
                CHECK(cfg_set_by_key(d->text, buf, msg, sizeof(msg)) == ESP_ERR_INVALID_ARG);
                CHECK_STR(msg, d->reason);
            }
            continue;
        }
        /* ENUM and BOOL: every value by its word. */
        CHECK(d->name != NULL && d->parse != NULL);
        for (uint32_t v = d->min; v <= d->max; ++v) {
            const char *w = d->name(v, buf, sizeof(buf));
            uint32_t back = ~0u;
            CHECK(d->parse(w, &back) && back == v);
            snprintf(want, sizeof(want), "%s=%s", d->text, w);
            CHECK(cfg_set_by_key(d->text, w, msg, sizeof(msg)) == ESP_OK);
            CHECK_STR(msg, want);
            if (v != d->dflt) {
                CHECK(fake_has(d->nvs) == !((d->flags & CFG_F_ERASE_OFF) && v == 0));
            }
        }
    }
    boot_clean();
}

typedef struct {
    const char *name;
    void (*fn)(void);
} test_t;

static const test_t s_tests[] = {
    { "bdaddr", test_bdaddr },
    { "codec", test_codec },
    { "transport_values", test_transport_values },
    { "uint", test_uint },
    { "wifi_values", test_wifi_values },
    { "names", test_names },
    { "hostname", test_hostname },
    { "quote", test_quote },
    { "defaults", test_defaults },
    { "persist", test_persist },
    { "invalid_stored", test_invalid_stored },
    { "set_by_key", test_set_by_key },
    { "sbc_setting", test_sbc_setting },
    { "secrets", test_secrets },
    { "notify", test_notify },
    { "unchanged_no_write", test_unchanged_no_write },
    { "write_failure", test_write_failure },
    { "open_failure", test_open_failure },
    { "speaker", test_speaker },
    { "factory_reset", test_factory_reset },
    { "sendspin_settings", test_sendspin_settings },
    { "bt_link_settings", test_bt_link_settings },
    { "audio_format", test_audio_format },
    { "ldac_settings", test_ldac_settings },
    { "coex_setting", test_coex_setting },
    { "rate_settings", test_rate_settings },
    { "netcon_port", test_netcon_port },
    { "wifi_ch", test_wifi_ch },
    { "consoles", test_consoles },
    { "console_plan", test_console_plan },
    { "ota_port", test_ota_port },
    { "ap_settings", test_ap_settings },
    { "stored_golden", test_stored_golden },
    { "table_rows", test_table_rows },
    { "known_list", test_known_list },
    { "known_migrate", test_known_migrate },
    { "known_stored", test_known_stored },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    /* Fixed MAC for every test (test_defaults uses its own). */
    const uint8_t mac[6] = { 0x24, 0x0a, 0xc4, 0x12, 0x34, 0x56 };
    fake_set_mac(mac);
    for (size_t i = 0; i < sizeof(s_tests) / sizeof(s_tests[0]); ++i) {
        if (strcmp(argv[1], s_tests[i].name) == 0) {
            s_tests[i].fn();
            if (s_failures) {
                fprintf(stderr, "%s: %d check(s) failed\n", argv[1], s_failures);
                return 1;
            }
            printf("%s: ok\n", argv[1]);
            return 0;
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
