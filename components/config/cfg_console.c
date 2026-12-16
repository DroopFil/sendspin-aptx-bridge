/* Serial console; see include/cfg_console.h. */

#include "cfg_console.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "sdkconfig.h"
#include "cfg_settings.h"
#include "cfg_restart.h"
#include "heap_low.h"

static const char *TAG = "cfg_console";

#define REPLY_MAX       512
#define STATUS_LINE_MAX 1536
#define PROVIDER_MAX    320

/*
 * The console's text buffers are taken while a command runs and go to
 * external RAM: they are no working memory of the audio path, and taken
 * from the internal heap they lower its free room by their size whenever a
 * command runs, at a stream start too. Internal RAM only if PSRAM has no
 * room.
 */
static void *text_alloc(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

typedef struct {
    cfg_status_fn_t fn;
    void *ctx;
} provider_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_started;
/* Registrations queued until the console starts; the table is in external
 * RAM and given back once the console has taken them over. */
static esp_console_cmd_t *s_pending;
static int s_pending_n;
static provider_t s_providers[CFG_STATUS_MAX_PROVIDERS];
static int s_providers_n;
static volatile bool s_ldac_in_build;
static const char *volatile s_ldac_note;
static volatile bool s_aac_in_build;
static int (*volatile s_aac_diag)(int argc, char **argv);

#define NO_LDAC_NOTE "LDAC is not in this build"
#define NO_AAC_NOTE "AAC is not in this build"
#define NO_HIRES_NOTE "no codec above 48 kHz in this build"

/* ------------------------------------------------------------------------ */

void cfg_console_reply(bool ok, const char *fmt, ...)
{
    char line[REPLY_MAX];
    size_t n = (size_t)snprintf(line, sizeof(line), "%s", ok ? "OK " : "ERR ");
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);
    /* One call per line, so log output from other tasks cannot split it. */
    printf("%s\n", line);
    fflush(stdout);
}

/* Joins argv[from..argc-1] with single spaces. */
static void join_args(int argc, char **argv, int from, char *out, size_t outlen)
{
    size_t n = 0;
    out[0] = '\0';
    for (int i = from; i < argc && n + 1 < outlen; ++i) {
        n += (size_t)snprintf(out + n, outlen - n, "%s%s", i > from ? " " : "", argv[i]);
    }
}

/* Answers a set attempt: "OK key=value" or "ERR reason". */
static int set_and_reply(const char *key, const char *value, const char *note)
{
    char msg[REPLY_MAX - 16];
    esp_err_t err = cfg_set_by_key(key, value, msg, sizeof(msg));
    if (err == ESP_OK) {
        cfg_console_reply(true, "%s%s", msg, note ? note : "");
    } else {
        cfg_console_reply(false, "%s", msg);
    }
    return 0;
}

static int show_key(const char *key)
{
    char buf[REPLY_MAX - 8];
    if (cfg_get_by_key(key, buf, sizeof(buf)) != ESP_OK) {
        cfg_console_reply(false, "unknown key '%s' (keys: hostname %s)", key, cfg_key_list());
    } else {
        cfg_console_reply(true, "%s", buf);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Commands */

/* Why the chip last started, one word for the status line. */
static const char *reset_word(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_EXT: return "pin";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    default: return "other";
    }
}

static void core_status(char *buf, size_t len, void *ctx)
{
    char name[CFG_PLAYER_NAME_MAX];
    char q[2 * CFG_PLAYER_NAME_MAX + 3];
    cfg_get_player_name(name);
    snprintf(buf, len, "name=%s codec=%s rate=%lu bits=%lu delay=%lu uptime=%llus reset=%s heap=%u heap_min=%u heap_low=%u "
             "psram=%u",
             cfg_quote(name, q, sizeof(q)), cfg_codec_name(cfg_get_codec()), (unsigned long)cfg_get_rate(),
             (unsigned long)cfg_get_bits(), (unsigned long)cfg_get_output_delay_ms(),
             (unsigned long long)(esp_timer_get_time() / 1000000), reset_word(esp_reset_reason()),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_low_get(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static int cmd_status(int argc, char **argv)
{
    provider_t list[CFG_STATUS_MAX_PROVIDERS];
    int n;
    taskENTER_CRITICAL(&s_mux);
    n = s_providers_n;
    memcpy(list, s_providers, sizeof(list));
    taskEXIT_CRITICAL(&s_mux);

    char *line = text_alloc(STATUS_LINE_MAX);
    char *part = text_alloc(PROVIDER_MAX);
    if (line == NULL || part == NULL) {
        free(line);
        free(part);
        cfg_console_reply(false, "out of memory");
        return 0;
    }
    size_t used = (size_t)snprintf(line, STATUS_LINE_MAX, "OK");
    core_status(part, PROVIDER_MAX, NULL);
    used += (size_t)snprintf(line + used, STATUS_LINE_MAX - used, " %s", part);
    for (int i = 0; i < n && used + 1 < STATUS_LINE_MAX; ++i) {
        part[0] = '\0';
        list[i].fn(part, PROVIDER_MAX, list[i].ctx);
        if (part[0]) {
            used += (size_t)snprintf(line + used, STATUS_LINE_MAX - used, " %s", part);
        }
    }
    printf("%s\n", line);
    fflush(stdout);
    free(line);
    free(part);
    return 0;
}

static int cmd_get(int argc, char **argv)
{
    if (argc > 2) {
        cfg_console_reply(false, "usage: get [key]");
        return 0;
    }
    if (argc == 2) {
        return show_key(argv[1]);
    }
    char *buf = text_alloc(STATUS_LINE_MAX);
    if (buf == NULL) {
        cfg_console_reply(false, "out of memory");
        return 0;
    }
    cfg_format_all(buf, STATUS_LINE_MAX);
    printf("OK %s\n", buf);
    fflush(stdout);
    free(buf);
    return 0;
}

static int cmd_set(int argc, char **argv)
{
    /* A value is required; "" (an empty quoted argument) clears. */
    if (argc < 3) {
        cfg_console_reply(false, "usage: set <key> <value>, \"\" clears (keys: %s)", cfg_key_list());
        return 0;
    }
    char value[CFG_SPEAKER_NAME_MAX];
    join_args(argc, argv, 2, value, sizeof(value));
    /* rate_max and rate_mode are stored in every image; only LDAC runs above 48 kHz. */
    const bool hires_key = strcmp(argv[1], "rate_max") == 0 || strcmp(argv[1], "rate_mode") == 0;
    return set_and_reply(argv[1], value, hires_key && !s_ldac_in_build ? " (" NO_HIRES_NOTE ")" : NULL);
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc == 1) {
        char a[128], b[32];
        cfg_get_by_key("wifi_ssid", a, sizeof(a));
        cfg_get_by_key("wifi_password", b, sizeof(b));
        cfg_console_reply(true, "%s %s", a, b);
        return 0;
    }
    if (argc > 3) {
        cfg_console_reply(false, "usage: wifi <ssid> [password]; quote values with spaces: wifi \"My Net\" \"my pass\"");
        return 0;
    }
    const char *ssid = argv[1];
    const char *pass = argc == 3 ? argv[2] : "";
    if (!cfg_ssid_valid(ssid)) {
        cfg_console_reply(false, "SSID must be 1..32 bytes without control characters");
        return 0;
    }
    if (!cfg_password_valid(pass)) {
        cfg_console_reply(false, "password must be empty, 8..63 printable ASCII characters or 64 hex digits");
        return 0;
    }
    esp_err_t err = cfg_set_wifi(ssid, pass);
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s: %s", cfg_store_fail_text(err), esp_err_to_name(err));
        return 0;
    }
    char a[128], b[32];
    cfg_get_by_key("wifi_ssid", a, sizeof(a));
    cfg_get_by_key("wifi_password", b, sizeof(b));
    cfg_console_reply(true, "%s %s (connecting)", a, b);
    return 0;
}

static int cmd_speaker(int argc, char **argv)
{
    char a[64], n[2 * CFG_SPEAKER_NAME_MAX + 32];
    if (argc == 1) {
        cfg_get_by_key("speaker_addr", a, sizeof(a));
        cfg_get_by_key("speaker_name", n, sizeof(n));
        cfg_console_reply(true, "%s %s", a, n);
        return 0;
    }
    char arg[CFG_SPEAKER_NAME_MAX];
    join_args(argc, argv, 1, arg, sizeof(arg));
    uint8_t addr[6];
    esp_err_t err;
    if (argc == 2 && strcmp(arg, "clear") == 0) {
        err = cfg_set_speaker(NULL, NULL);
    } else if (argc == 2 && cfg_bdaddr_parse(arg, addr)) {
        /* An address keeps the stored name (informative only once an
         * address is known). */
        err = cfg_set_speaker_addr(addr);
    } else if (cfg_speaker_name_valid(arg)) {
        /* A name replaces the target: drop the old speaker's address so the
         * connection manager searches for the name. */
        err = cfg_set_speaker(NULL, arg);
    } else {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_ERR_INVALID_ARG) {
        cfg_console_reply(false, "usage: speaker <aa:bb:cc:dd:ee:ff>|<name>|clear (name at most 248 bytes)");
        return 0;
    }
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s: %s", cfg_store_fail_text(err), esp_err_to_name(err));
        return 0;
    }
    cfg_get_by_key("speaker_addr", a, sizeof(a));
    cfg_get_by_key("speaker_name", n, sizeof(n));
    cfg_console_reply(true, "%s %s", a, n);
    return 0;
}

void cfg_console_set_ldac(bool in_build, const char *note)
{
    s_ldac_in_build = in_build;
    s_ldac_note = note;
}

void cfg_console_set_aac(bool in_build, int (*diag)(int argc, char **argv))
{
    s_aac_in_build = in_build;
    s_aac_diag = diag;
}

/* Note for a codec preference that the image cannot follow. */
static const char *codec_note(void)
{
    cfg_codec_t c = cfg_get_codec();
    if (!s_ldac_in_build && c == CFG_CODEC_LDAC) {
        return " (" NO_LDAC_NOTE "; using the aptxhd ranking)";
    }
    if (!s_aac_in_build && c == CFG_CODEC_AAC) {
        return " (" NO_AAC_NOTE "; using the auto ranking)";
    }
    return NULL;
}

static int cmd_codec(int argc, char **argv)
{
    if (argc == 1) {
        char buf[64];
        cfg_get_by_key("codec", buf, sizeof(buf));
        const char *note = codec_note();
        cfg_console_reply(true, "%s%s", buf, note ? note : "");
        return 0;
    }
    if (argc != 2) {
        cfg_console_reply(false, "usage: codec auto|ldac|aac|aptxhd|aptx|sbc");
        return 0;
    }
    char msg[REPLY_MAX - 16];
    esp_err_t err = cfg_set_by_key("codec", argv[1], msg, sizeof(msg));
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s", msg);
        return 0;
    }
    const char *note = codec_note();
    cfg_console_reply(true, "%s%s", msg, note ? note : "");
    return 0;
}

static int cmd_ldac(int argc, char **argv)
{
    char msg[REPLY_MAX - 96];
    if (argc == 2) {
        if (cfg_set_by_key("ldac_q", argv[1], msg, sizeof(msg)) != ESP_OK) {
            cfg_console_reply(false, "%s", msg);
            return 0;
        }
    } else if (argc == 1) {
        cfg_get_by_key("ldac_q", msg, sizeof(msg));
    } else {
        cfg_console_reply(false, "usage: ldac auto|hq|sq|mq");
        return 0;
    }
    const char *note = s_ldac_note;
    if (!s_ldac_in_build) {
        cfg_console_reply(true, "%s (" NO_LDAC_NOTE ")", msg);
    } else if (note != NULL && note[0] != '\0') {
        cfg_console_reply(true, "%s; %s", msg, note);
    } else {
        cfg_console_reply(true, "%s", msg);
    }
    return 0;
}

static int cmd_aac(int argc, char **argv)
{
    char msg[REPLY_MAX - 96];
    if (argc == 3 && strcmp(argv[1], "br") == 0) {
        if (cfg_set_by_key("aac_br", argv[2], msg, sizeof(msg)) != ESP_OK) {
            cfg_console_reply(false, "%s", msg);
            return 0;
        }
    } else if (argc == 1) {
        cfg_get_by_key("aac_br", msg, sizeof(msg));
    } else if (argc >= 2 && strcmp(argv[1], "br") != 0 && s_aac_in_build && s_aac_diag != NULL) {
        return s_aac_diag(argc, argv);
    } else {
        cfg_console_reply(false, "usage: aac [br auto|96..320]%s", s_aac_diag != NULL ? " | aac pkt|tables|mem ..." : "");
        return 0;
    }
    cfg_console_reply(true, "%s%s", msg, s_aac_in_build ? "" : " (" NO_AAC_NOTE ")");
    return 0;
}

static int cmd_sbc(int argc, char **argv)
{
    char msg[REPLY_MAX - 96];
    if (argc >= 2) {
        /* sbc mode X | sbc alloc X | sbc bp X: one field; or the words of the setting over the current value */
        const char *v = (argc == 3 && (strcmp(argv[1], "mode") == 0 || strcmp(argv[1], "alloc") == 0 ||
                                       strcmp(argv[1], "bp") == 0)) ? argv[2] : (argc == 2 ? argv[1] : NULL);
        uint32_t packed = 0;
        bool field_ok = v != NULL;
        if (field_ok && argc == 3) {
            /* the word must belong to the field named */
            bool is_mode = strcasecmp(v, "joint") == 0 || strcasecmp(v, "stereo") == 0 || strcasecmp(v, "dual") == 0;
            bool is_alloc = strcasecmp(v, "loudness") == 0 || strcasecmp(v, "snr") == 0;
            field_ok = strcmp(argv[1], "mode") == 0 ? is_mode : strcmp(argv[1], "alloc") == 0 ? is_alloc
                                                                                             : !is_mode && !is_alloc;
        }
        if (!field_ok || !cfg_sbc_parse(v, cfg_get_sbc(), &packed)) {
            cfg_console_reply(false, "usage: sbc [mode joint|stereo|dual | alloc loudness|snr | bp auto|2..53]");
            return 0;
        }
        char t[32];
        if (cfg_set_by_key("sbc", cfg_sbc_text(packed, t, sizeof(t)), msg, sizeof(msg)) != ESP_OK) {
            cfg_console_reply(false, "%s", msg);
            return 0;
        }
    } else {
        cfg_get_by_key("sbc", msg, sizeof(msg));
    }
    cfg_console_reply(true, "%s", msg);
    return 0;
}

/* A command that shows or sets one setting: its key, the answer to a wrong
 * number of words, and what a change does. */
typedef struct {
    const char *key;
    const char *usage;
    const char *note;
} key_cmd_t;

static int cmd_key(void *context, int argc, char **argv)
{
    const key_cmd_t *c = context;
    if (argc == 1) {
        return show_key(c->key);
    }
    if (argc != 2) {
        cfg_console_reply(false, "%s", c->usage);
        return 0;
    }
    return set_and_reply(c->key, argv[1], c->note);
}

static const key_cmd_t s_cmd_delay = { "delay", "usage: delay <0..5000 ms>", NULL };
static const key_cmd_t s_cmd_wifi_ch = { "wifi_ch", "usage: wifi_ch 0..13 (0: any channel)",
                                         " (the station reconnects)" };
static const key_cmd_t s_cmd_rate = { "rate", "usage: rate 44100|48000",
                                      " (Sendspin client restarts, speaker link reconnects)" };
static const key_cmd_t s_cmd_bits = { "bits", "usage: bits 16|24", " (Sendspin client restarts)" };
/* The Sendspin client offers its formats when a server connects, so the
 * player restarts its client to apply the change (see sendspin_player.h). */
static const key_cmd_t s_cmd_transport = { "transport", "usage: transport auto|flac|pcm",
                                           " (Sendspin client restarts)" };

static int cmd_name(int argc, char **argv)
{
    if (argc == 1) {
        char a[2 * CFG_PLAYER_NAME_MAX + 16], h[48];
        cfg_get_by_key("name", a, sizeof(a));
        cfg_get_by_key("hostname", h, sizeof(h));
        cfg_console_reply(true, "%s %s", a, h);
        return 0;
    }
    char value[CFG_PLAYER_NAME_MAX + 64];
    join_args(argc, argv, 1, value, sizeof(value));
    char msg[REPLY_MAX - 16];
    if (cfg_set_by_key("name", value, msg, sizeof(msg)) != ESP_OK) {
        cfg_console_reply(false, "%s", msg);
        return 0;
    }
    char h[48];
    cfg_get_by_key("hostname", h, sizeof(h));
    cfg_console_reply(true, "%s %s", msg, h);
    return 0;
}

/* A refused restart (an update still on probation, cfg_restart.h) is
 * reported; "reboot force" restarts anyway, and the bootloader then treats
 * a fresh install as failed. */
static void reboot_soon(bool force)
{
    if (cfg_restart(force) != ESP_OK) {
        cfg_console_reply(false, "update not confirmed yet: retry in a minute, or use reboot force "
                          "(goes back to the recovery image)");
    }
}

static int cmd_factory_reset(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[1], "confirm") != 0) {
        cfg_console_reply(false, "erases all bridge settings (Wi-Fi, name, speaker, codec, delay, volume, "
                          "Sendspin options; not the Sendspin pairings); "
                          "type: factory-reset confirm");
        return 0;
    }
    esp_err_t err = cfg_factory_reset();
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s: %s", cfg_store_fail_text(err), esp_err_to_name(err));
        return 0;
    }
    cfg_console_reply(true, "settings erased, rebooting");
    reboot_soon(false);
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    bool force = argc == 2 && strcmp(argv[1], "force") == 0;
    if (argc > 2 || (argc == 2 && !force)) {
        cfg_console_reply(false, "usage: reboot [force]");
        return 0;
    }
    cfg_console_reply(true, "rebooting");
    reboot_soon(force);
    return 0;
}

static const esp_console_cmd_t s_builtin[] = {
    { .command = "status", .help = "One-line status of every component", .func = cmd_status },
    { .command = "get", .help = "Show one setting or all (password masked)", .hint = "[key]", .func = cmd_get },
    { .command = "set", .help = "Set a setting; \"\" clears it or restores the default. "
                                "Without a value it lists the keys",
      .hint = "<key> <value>", .func = cmd_set },
    { .command = "wifi", .help = "Show, or store Wi-Fi credentials and reconnect (quote values with spaces)",
      .hint = "[<ssid> [password]]", .func = cmd_wifi },
    { .command = "speaker", .help = "Show or set the target speaker: Bluetooth address, name to search for, or clear",
      .hint = "[<addr>|<name>|clear]", .func = cmd_speaker },
    { .command = "codec", .help = "Show or set the codec preference (auto: LDAC, aptX HD, aptX, then SBC; "
                                  "ldac: LDAC first; aac: AAC first)",
      .hint = "[auto|ldac|aac|aptxhd|aptx|sbc]", .func = cmd_codec },
    { .command = "aac", .help = "Show or set the AAC bit rate: auto (320 kbit/s where the link carries it) or "
                                "96..320 kbit/s; for links planned from now on",
      .hint = "[br auto|<kbit/s>]", .func = cmd_aac },
    { .command = "sbc", .help = "Show or set the SBC link: channel mode (joint: the default; stereo; dual: each "
                                "channel its own bitpool, about twice the bit rate), allocation (loudness|snr) "
                                "and an upper bitpool limit (auto|2..53); applied to the running link, within "
                                "what the speaker lists",
      .hint = "[mode joint|stereo|dual | alloc loudness|snr | bp auto|2..53]", .func = cmd_sbc },
    { .command = "ldac", .help = "Show or set the LDAC quality: auto (rate control), hq 990, sq 660, mq 330 kbit/s",
      .hint = "[auto|hq|sq|mq]", .func = cmd_ldac },
    { .command = "delay", .help = "Show or set the output delay in ms (0..5000)", .hint = "[ms]",
      .func_w_context = cmd_key, .context = (void *)&s_cmd_delay },
    { .command = "wifi_ch", .help = "Show or set the Wi-Fi channel the station may join (0: any; N: only access "
                                    "points on channel N, any channel after a few scans without one)",
      .hint = "[0..13]", .func_w_context = cmd_key, .context = (void *)&s_cmd_wifi_ch },
    { .command = "transport", .help = "Show or set the audio formats offered to Sendspin: FLAC and PCM, FLAC only, "
                                      "PCM only",
      .hint = "[auto|flac|pcm]", .func_w_context = cmd_key, .context = (void *)&s_cmd_transport },
    { .command = "rate", .help = "Show or set the base sampling rate, offered on every link (rates above 48 kHz: "
                                 "rate_max and rate_mode, with LDAC)",
      .hint = "[44100|48000]", .func_w_context = cmd_key, .context = (void *)&s_cmd_rate },
    { .command = "bits", .help = "Show or set the sample width taken from Sendspin (24 reaches LDAC and aptX HD only)",
      .hint = "[16|24]", .func_w_context = cmd_key, .context = (void *)&s_cmd_bits },
    { .command = "name", .help = "Show or set the player name (also the host name); \"\" restores the default",
      .hint = "[<player name>]", .func = cmd_name },
    { .command = "factory-reset", .help = "Erase the bridge settings and reboot", .hint = "confirm",
      .func = cmd_factory_reset },
    { .command = "reboot", .help = "Restart the device; refused while a fresh update is unconfirmed unless forced",
      .hint = "[force]", .func = cmd_reboot },
};

/* ------------------------------------------------------------------------ */

esp_err_t cfg_console_register(const esp_console_cmd_t *cmd)
{
    if (cmd == NULL || cmd->command == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started && s_pending == NULL) {
        esp_console_cmd_t *t = heap_caps_calloc(CFG_CONSOLE_MAX_PENDING_CMDS, sizeof(*t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (t == NULL) {
            t = calloc(CFG_CONSOLE_MAX_PENDING_CMDS, sizeof(*t));
        }
        taskENTER_CRITICAL(&s_mux);
        if (s_pending == NULL) {
            s_pending = t;
            t = NULL;
        }
        taskEXIT_CRITICAL(&s_mux);
        free(t);
    }
    taskENTER_CRITICAL(&s_mux);
    bool started = s_started;
    esp_err_t err = ESP_OK;
    if (!started) {
        if (s_pending != NULL && s_pending_n < CFG_CONSOLE_MAX_PENDING_CMDS) {
            s_pending[s_pending_n++] = *cmd;
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (started) {
        err = esp_console_cmd_register(cmd);
    }
    return err;
}

esp_err_t cfg_status_register(cfg_status_fn_t fn, void *ctx)
{
    if (fn == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bool full = true;
    taskENTER_CRITICAL(&s_mux);
    if (s_providers_n < CFG_STATUS_MAX_PROVIDERS) {
        s_providers[s_providers_n].fn = fn;
        s_providers[s_providers_n].ctx = ctx;
        s_providers_n++;
        full = false;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (full) {
        /* Every image registers the same parts at every start: this is a
         * build fault, found at its first start rather than as a status
         * field that is silently missing. */
        ESP_LOGE(TAG, "status line: more than %d parts; raise CFG_STATUS_MAX_PROVIDERS", CFG_STATUS_MAX_PROVIDERS);
        abort();
    }
    return ESP_OK;
}

/* The image starts the serial console whatever is stored (cfg_console_serial_always()). */
static bool s_serial_always;

void cfg_console_serial_always(void)
{
    s_serial_always = true;
}

cfg_console_plan_t cfg_console_plan_now(void)
{
#if CONFIG_CFG_SERIAL_CONSOLE_DEFAULT_ON
    const bool serial_default_on = true;
#else
    const bool serial_default_on = false;
#endif
#if CONFIG_NETCON
    const bool has_netcon = true;
#else
    const bool has_netcon = false;
#endif
    return cfg_console_plan(cfg_get_serial(), cfg_get_netcon(), serial_default_on, has_netcon, s_serial_always);
}

esp_err_t cfg_console_start(const char *prompt)
{
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = prompt != NULL ? prompt : "bridge>";
    /* Internal (commands write NVS); the deepest commands use under 2.8 KB. */
    rc.task_stack_size = 3584;
    /* Longest useful line: "speaker" plus a quoted 248-byte name. */
    rc.max_cmdline_length = 512;
    rc.max_history_len = 16;

    esp_console_repl_t *repl = NULL;
    esp_err_t err;
    /* Serial console off (setting serial, cfg_console_plan.h): the commands
     * stay registered for the network console; the serial console's task,
     * stack and line buffers are not created. */
    const cfg_console_plan_t plan = cfg_console_plan_now();
    if (plan.serial_kept) {
        ESP_LOGW(TAG, "serial console kept on: this image has no other console");
    }
    if (plan.serial) {
        err = esp_console_new_repl_stdio(&rc, &repl);
    } else {
        esp_console_config_t cc = ESP_CONSOLE_CONFIG_DEFAULT();
        cc.max_cmdline_length = rc.max_cmdline_length;
        err = esp_console_init(&cc);
        if (err == ESP_OK) {
            err = esp_console_register_help_command();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console REPL: %s", esp_err_to_name(err));
        return err;
    }
    for (size_t i = 0; i < sizeof(s_builtin) / sizeof(s_builtin[0]); ++i) {
        err = esp_console_cmd_register(&s_builtin[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "command '%s': %s", s_builtin[i].command, esp_err_to_name(err));
            return err;
        }
    }

    /* Hand over queued registrations; later ones go straight through. */
    taskENTER_CRITICAL(&s_mux);
    s_started = true;
    int n = s_pending_n;
    esp_console_cmd_t *pending = s_pending;
    s_pending_n = 0;
    s_pending = NULL;
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < n; ++i) {
        err = esp_console_cmd_register(&pending[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "command '%s': %s", pending[i].command, esp_err_to_name(err));
        }
    }
    free(pending);

    if (repl == NULL) {
        ESP_LOGI(TAG, "serial console off (setting serial)");
        return ESP_OK;
    }
    err = esp_console_start_repl(repl);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "console ready; type 'help' for commands");
    }
    return err;
}
