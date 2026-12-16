// The "sendspin" console command and the status line of the Sendspin
// player. Each optional subcommand calls only its feature's own control
// functions (ss_*_ctl.h and the feature headers).

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "esp_console.h"
#include "esp_log.h"
#include "nvs.h"
#include "sdkconfig.h"

#include "cfg_console.h"
#include "cfg_settings.h"
#include "sendspin/persistence_keys.h"
#include "sendspin_player.h"
#include "ss_decmem_alloc.h"
#include "ss_player_priv.h"
#include "ss_threads.h"
#include "ss_clock_gate_ctl.h"
#if CONFIG_SENDSPIN_PLAYER_LEAD
#include "ss_lead.h"
#endif
#if CONFIG_SENDSPIN_PLAYER_TIME_WINDOW
#include "ss_time_window_ctl.h"
#endif
#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY
#include "ss_late_ctl.h"
#endif
#include "ss_tcp_pace.h"
#if CONFIG_FASTAEAD_XTENSA_REV1
#include "fastaead.h"
#endif
#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
#include "ss_flacdec.h"
#if CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE
#include "ss_sync_bridge.h"
#endif
#endif

using namespace sendspin;
using namespace ss_player;

namespace {

unsigned count_records()
{
    if (!s_nvs_ok) {
        return 0;
    }
    unsigned n = 0;
    uint8_t blob[persistence_keys::RECORD_SLOT_SIZE];
    for (size_t i = 0; i < MAX_PAIRING_RECORDS; ++i) {
        persistence_keys::RecordSlotKey key(i);
        char k[NVS_KEY_NAME_MAX_SIZE];
        std::string_view v = key.view();
        v.copy(k, v.size());
        k[v.size()] = '\0';
        size_t len = sizeof(blob);
        if (nvs_get_blob(s_nvs, k, blob, &len) != ESP_OK) {
            continue;
        }
        bool any = false;
        for (size_t j = 0; j < len; ++j) {
            any |= blob[j] != 0;
        }
        n += any ? 1 : 0;
    }
    return n;
}

const char *client_state_name()
{
    if (!s_running.load()) {
        return "stopped";
    }
    if (!s_connected.load()) {
        return "listening";
    }
    return s_paired.load() ? "paired" : "guest";
}

void status_provider(char *buf, size_t len, void *ctx)
{
    (void)ctx;
    char mem[220];
    ss_decmem_status(mem, sizeof(mem));
#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
    size_t ml = strlen(mem);
    mem[ml++] = ' ';
    ss_flacdec_status(mem + ml, sizeof(mem) - ml);
#endif
#if CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE
    ml = strlen(mem);
    mem[ml++] = ' ';
    ss_sync_bridge::status(mem + ml, sizeof(mem) - ml);
#endif
#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY
    {
        ss_late_t n;
        ss_late_get(nullptr, &n);
        const size_t ll = strlen(mem);
        snprintf(mem + ll, sizeof(mem) - ll, " late=%s/%lu/%lu/%lums", ss_late_active() ? "on" : "off",
                 (unsigned long)n.detected, (unsigned long)ss_late_restarts(), (unsigned long)(n.last_us / 1000));
    }
#endif
    snprintf(buf, len, "sendspin=%s sync=%s stream=%s audio=%s avail=%s records=%u guest_access=%s vol=%u%s %s",
             client_state_name(), s_time_synced.load() ? "yes" : "no", s_lib_stream.load() ? "yes" : "no",
             s_discarding.load() ? "discarded" : "speaker", s_available.load() ? "yes" : "no", count_records(),
             cfg_get_sendspin_guest() ? "on" : "off", s_volume.load(), s_muted.load() ? "(muted)" : "", mem);
}

// --- The sendspin command ----------------------------------------------------------
//
// One handler per subcommand. A handler checks its own argument count and
// returns -1 when the arguments do not fit, which gives the general usage
// line; otherwise it replies itself and returns 0. An optional subcommand
// is one guarded block below that holds its handler, its table row
// (SS_SUB_*) and its part of the usage hint (SS_HINT_*); the table and the
// hint list every block once.

int sub_status(int argc, char **argv)
{
    (void)argv;
    if (argc > 2) {
        return -1;
    }
    char line[320];
    status_provider(line, sizeof(line), nullptr);
#if CONFIG_SENDSPIN_PLAYER_SYNC_COUNTERS
    sendspin_player_sync_counters_t sc;
    sendspin_player_get_sync_counters(&sc);
    if (sc.counting) {
        cfg_console_reply(true, "%s delay=%u buffer=%u bursts=%lu unanswered=%lu lost=%lu", line,
                          (unsigned)s_delay_ms.load(), (unsigned)s_buffer_bytes.load(),
                          (unsigned long)sc.bursts, (unsigned long)sc.unanswered, (unsigned long)sc.lost_sync);
    } else {
        cfg_console_reply(true, "%s delay=%u buffer=%u ts=off", line, (unsigned)s_delay_ms.load(),
                          (unsigned)s_buffer_bytes.load());
    }
#else
    cfg_console_reply(true, "%s delay=%u buffer=%u", line, (unsigned)s_delay_ms.load(),
                      (unsigned)s_buffer_bytes.load());
#endif
    return 0;
}

int sub_token(int argc, char **argv)
{
    (void)argv;
    if (argc != 2) {
        return -1;
    }
    char token[sizeof(s_token)];
    portENTER_CRITICAL(&s_token_mux);
    bool ok = s_token_valid;
    std::memcpy(token, s_token, sizeof(token));
    portEXIT_CRITICAL(&s_token_mux);
    if (ok) {
        cfg_console_reply(true, "token=%s", token);
    } else {
        cfg_console_reply(false, "the Sendspin client is not running");
    }
    return 0;
}

int sub_guest(int argc, char **argv)
{
    if (argc > 3) {
        return -1;
    }
    if (argc == 3) {
        bool on;
        if (!cfg_parse_bool(argv[2], &on)) {
            cfg_console_reply(false, "usage: sendspin guest [on|off]");
            return 0;
        }
        esp_err_t err = cfg_set_sendspin_guest(on);
        if (err != ESP_OK) {
            cfg_console_reply(false, "storage error: %s", esp_err_to_name(err));
            return 0;
        }
    }
    cfg_console_reply(true, "sendspin_guest=%s", cfg_get_sendspin_guest() ? "on" : "off");
    return 0;
}

int sub_unpair(int argc, char **argv)
{
    if (argc > 3) {
        return -1;
    }
    if (argc != 3 || std::strcmp(argv[2], "confirm") != 0) {
        cfg_console_reply(false, "forgets every paired server and changes the pairing token, then reboots; "
                                 "type: sendspin unpair confirm");
        return 0;
    }
    xSemaphoreTake(s_unpair_done, 0);
    post(Msg::UNPAIR, 0);
    if (xSemaphoreTake(s_unpair_done, pdMS_TO_TICKS(15000)) != pdTRUE) {
        cfg_console_reply(false, "the player task did not answer");
        return 0;
    }
    esp_err_t err = s_unpair_result.load();
    if (err == ESP_OK) {
        cfg_console_reply(true, "pairings erased, rebooting");
    } else {
        cfg_console_reply(false, "storage error: %s", esp_err_to_name(err));
    }
    return 0;
}

int sub_threads(int argc, char **argv)
{
    if (argc != 2 && argc != 6 && argc != 7 && argc != 8) {
        return -1;
    }
    // Core and priority of the decode (SsSync) and protocol (SsProto)
    // threads and the core and priority of the WebSocket server task,
    // until the next reboot; they apply at the next client start.
    ss_thread_layout_t l;
    ss_threads_get(&l);
    if (argc >= 6) {
        l.sync.core = atoi(argv[2]);
        l.sync.prio = atoi(argv[3]);
        l.proto.core = atoi(argv[4]);
        l.proto.prio = atoi(argv[5]);
        if (argc >= 7) {
            l.httpd_core = atoi(argv[6]);
        }
        if (argc == 8) {
            l.httpd_prio = atoi(argv[7]);
        }
        if (!ss_threads_set(&l)) {
            cfg_console_reply(false, "core -1..1, priority 0 (library's) or 1..%d", SS_THREAD_PRIO_MAX);
            return 0;
        }
    }
    cfg_console_reply(true, "threads SsSync=%d/%d SsProto=%d/%d httpd=%d/%d (core/prio, -1 either, 0 library's)",
                      l.sync.core, l.sync.prio, l.proto.core, l.proto.prio, l.httpd_core, l.httpd_prio);
    return 0;
}

int sub_cmd(int argc, char **argv)
{
    if (argc != 3) {
        return -1;
    }
    // The commands the speaker's keys send, from the console: the same
    // controller commands to the server for this player.
    static const struct {
        const char *name;
        SendspinControllerCommand c;
    } cmds[] = {
        {"play", SendspinControllerCommand::PLAY},
        {"pause", SendspinControllerCommand::PAUSE},
        {"next", SendspinControllerCommand::NEXT},
        {"previous", SendspinControllerCommand::PREVIOUS},
    };
    for (const auto &k : cmds) {
        if (std::strcmp(argv[2], k.name) == 0) {
            post(Msg::CONSOLE_CMD, (uint32_t)k.c);
            cfg_console_reply(true, "cmd %s sent=%lu", k.name, (unsigned long)s_commands_sent.load());
            return 0;
        }
    }
    cfg_console_reply(false, "usage: sendspin cmd play|pause|next|previous");
    return 0;
}

int sub_restart(int argc, char **argv)
{
    (void)argv;
    if (argc != 2) {
        return -1;
    }
    post(Msg::RESTART, 0);
    cfg_console_reply(true, "restarting the Sendspin client");
    return 0;
}

#if CONFIG_SENDSPIN_PLAYER_FLAC_STREAM
int sub_flacdec(int argc, char **argv)
{
    if (argc > 3) {
        return -1;
    }
    // Which decoder decodes FLAC frames, from the next frame on, until
    // the next reboot (for comparing the two in one session).
    if (argc == 3) {
        if (std::strcmp(argv[2], "stream") == 0) {
            ss_flacdec_select(true);
        } else if (std::strcmp(argv[2], "lib") == 0) {
            ss_flacdec_select(false);
        } else {
            cfg_console_reply(false, "usage: sendspin flacdec [stream|lib]");
            return 0;
        }
    }
    char st[100];
    ss_flacdec_status(st, sizeof(st));
    cfg_console_reply(true, "%s", st);
    return 0;
}
#define SS_SUB_FLACDEC {"flacdec", sub_flacdec},
#define SS_HINT_FLACDEC "|flacdec [stream|lib]"
#else
#define SS_SUB_FLACDEC
#define SS_HINT_FLACDEC ""
#endif

#if CONFIG_SENDSPIN_PLAYER_SYNC_OVERRIDE
int sub_syncwin(int argc, char **argv)
{
    if (argc > 3) {
        return -1;
    }
    // Windowed hand-off of FLAC chunks, from the next chunk on, until
    // the next reboot (for comparing the two in one session).
    if (argc == 3) {
        if (std::strcmp(argv[2], "on") == 0 || std::strcmp(argv[2], "off") == 0) {
            ss_sync_bridge::set_enabled(std::strcmp(argv[2], "on") == 0);
        } else {
            cfg_console_reply(false, "usage: sendspin syncwin [on|off]");
            return 0;
        }
    }
    char st[80];
    ss_sync_bridge::status(st, sizeof(st));
    cfg_console_reply(true, "%s", st);
    return 0;
}
#define SS_SUB_SYNCWIN {"syncwin", sub_syncwin},
#define SS_HINT_SYNCWIN "|syncwin [on|off]"
#else
#define SS_SUB_SYNCWIN
#define SS_HINT_SYNCWIN ""
#endif

#if CONFIG_SENDSPIN_PLAYER_LEAD
int sub_startlead(int argc, char **argv)
{
    if (argc > 3) {
        return -1;
    }
    // The start lead added while the link needs it, until the next reboot.
    if (argc == 3) {
        int v = atoi(argv[2]);
        if (v < 0 || v > 5000) {
            cfg_console_reply(false, "usage: sendspin startlead [MS 0..5000]");
            return 0;
        }
        s_start_lead_ms.store((uint16_t)v);
        sendspin_player_set_start_lead_high(s_start_lead_high.load());
    }
    cfg_console_reply(true, "startlead +%u ms when needed (%s), now +%u ms", (unsigned)s_start_lead_ms.load(),
                      s_start_lead_high.load() ? "needed" : "not needed", (unsigned)ss_lead_extra());
    return 0;
}
#define SS_SUB_STARTLEAD {"startlead", sub_startlead},
#define SS_HINT_STARTLEAD "|startlead [MS]"
#else
#define SS_SUB_STARTLEAD
#define SS_HINT_STARTLEAD ""
#endif

#if CONFIG_SENDSPIN_PLAYER_TIME_WINDOW
int sub_tw(int argc, char **argv)
{
    if (argc > 4) {
        return -1;
    }
    // Time-sync exchange inside the Wi-Fi window, until the next reboot.
    if (argc == 3 && (std::strcmp(argv[2], "on") == 0 || std::strcmp(argv[2], "off") == 0)) {
        ss_tw_set(std::strcmp(argv[2], "on") == 0);
    } else if (argc == 4 && std::strcmp(argv[2], "log") == 0 &&
               (std::strcmp(argv[3], "on") == 0 || std::strcmp(argv[3], "off") == 0)) {
        ss_tw_set_log(std::strcmp(argv[3], "on") == 0);
    } else if (argc != 2) {
        cfg_console_reply(false, "usage: sendspin tw [on|off|log on|off]");
        return 0;
    }
    char t[320];
    ss_tw_text(t, sizeof(t));
    cfg_console_reply(true, "%s", t);
    return 0;
}
#define SS_SUB_TW {"tw", sub_tw},
#define SS_HINT_TW "|tw [on|off|log on|off]"
#else
#define SS_SUB_TW
#define SS_HINT_TW ""
#endif

#if CONFIG_SENDSPIN_PLAYER_CLOCK_GATE
int sub_clock(int argc, char **argv)
{
    if (argc != 2 && argc != 3 && argc != 5) {
        return -1;
    }
    // Clock gate and slew, until the next reboot (diagnostics).
    ss_clock_gate_settings_t c;
    ss_clock_gate_counters_t n;
    ss_clock_gate_get(&c, &n);
    if (argc == 3) {
        if (std::strcmp(argv[2], "on") != 0 && std::strcmp(argv[2], "off") != 0) {
            cfg_console_reply(false, "usage: sendspin clock [on|off|RATIO RELAX SLEW]");
            return 0;
        }
        ss_clock_gate_set_active(std::strcmp(argv[2], "on") == 0);
    } else if (argc == 5) {
        c.gate.ratio_pct = atoi(argv[2]);
        c.gate.relax_us_per_s = atoi(argv[3]);
        c.slew_us_per_s = atoi(argv[4]);
        if (!ss_clock_gate_set(&c)) {
            cfg_console_reply(false, "ratio >= 100 %%, relax and slew >= 0");
            return 0;
        }
        ss_clock_gate_get(&c, &n);
    }
    cfg_console_reply(true,
                      "clock %s ratio=%d%% relax=%ldus/s slew=%ldus/s pass=%ldus passed=%lu weighted=%lu "
                      "rejected=%lu restarted=%lu at_once=%lu slew_max=%lldus",
                      ss_clock_gate_active() ? "on" : "off", c.gate.ratio_pct, (long)c.gate.relax_us_per_s, (long)c.slew_us_per_s, (long)c.slew_pass_us,
                      (unsigned long)n.passed, (unsigned long)n.weighted, (unsigned long)n.rejected,
                      (unsigned long)n.restarted, (unsigned long)n.taken_at_once, (long long)n.slew_max_us);
    return 0;
}
#define SS_SUB_CLOCK {"clock", sub_clock},
#define SS_HINT_CLOCK "|clock [on|off|RATIO RELAX SLEW]"
#else
#define SS_SUB_CLOCK
#define SS_HINT_CLOCK ""
#endif

#if CONFIG_SENDSPIN_PLAYER_LATE_RECOVERY
int sub_late(int argc, char **argv)
{
    if (argc != 2 && argc != 3 && argc != 5) {
        return -1;
    }
    // Late-stream recovery, until the next reboot (ss_late.h).
    ss_late_cfg_t c;
    ss_late_t n;
    ss_late_get(&c, &n);
    if (argc == 3) {
        if (std::strcmp(argv[2], "on") != 0 && std::strcmp(argv[2], "off") != 0) {
            cfg_console_reply(false, "usage: sendspin late [on|off|LATE_MS HOLDOFF_MS HOLDOFF_MAX_MS]");
            return 0;
        }
        ss_late_set_active(std::strcmp(argv[2], "on") == 0);
    } else if (argc == 5) {
        c.late_ms = atoi(argv[2]);
        c.holdoff_ms = atoi(argv[3]);
        c.holdoff_max_ms = atoi(argv[4]);
        if (!ss_late_set(&c)) {
            cfg_console_reply(false, "late >= 1000 ms, hold-off >= 1000 ms, its maximum >= the hold-off");
            return 0;
        }
        ss_late_get(&c, &n);
    }
    cfg_console_reply(true,
                      "late %s after=%ldms holdoff=%ld..%ldms next=%lldms restarts=%lu detected=%lu "
                      "decided=%lu held_off=%lu clock=%lu sent_normal=%lu episodes=%lu last=%lldms "
                      "longest=%lldms lead=%lldms",
                      ss_late_active() ? "on" : "off", (long)c.late_ms, (long)c.holdoff_ms,
                      (long)c.holdoff_max_ms, (long long)(n.next_holdoff_us / 1000),
                      (unsigned long)ss_late_restarts(), (unsigned long)n.detected, (unsigned long)n.actions,
                      (unsigned long)n.held_off, (unsigned long)n.clock, (unsigned long)n.sent_normal,
                      (unsigned long)n.episodes, (long long)(n.last_us / 1000), (long long)(n.longest_us / 1000),
                      (long long)(n.lead_us / 1000));
    return 0;
}
#define SS_SUB_LATE {"late", sub_late},
#define SS_HINT_LATE "|late [on|off|LATE HOLD MAX]"
#else
#define SS_SUB_LATE
#define SS_HINT_LATE ""
#endif

#if CONFIG_SENDSPIN_PLAYER_TCP_PACING
int sub_tcpwnd(int argc, char **argv)
{
    (void)argv;
    if (argc != 2) {
        return -1;
    }
    // Receive window of the audio connection since the last read.
    uint32_t wmax, mn, lt, n, acks;
    ss_tcp_pace_wnd_stats(&wmax, &mn, &lt, &n, &acks);
    cfg_console_reply(true, "tcpwnd max=%lu min=%lu lt16k=%lu samples=%lu acks=%lu", (unsigned long)wmax,
                      (unsigned long)(mn == UINT32_MAX ? 0 : mn), (unsigned long)lt, (unsigned long)n,
                      (unsigned long)acks);
    return 0;
}

int sub_tcp(int argc, char **argv)
{
    if (argc != 2 && argc != 6) {
        return -1;
    }
    // Pacing of our TCP transmissions on the audio connection, until
    // the next reboot (diagnostics; the defaults come from sdkconfig).
    ss_tcp_pace_cfg_t c;
    ss_tcp_pace_get(&c);
    if (argc == 6) {
        c.ack_every = atoi(argv[2]);
        c.hold_ms = atoi(argv[3]);
        c.wnd_update = (uint32_t)strtoul(argv[4], nullptr, 10);
        c.wnd_low = (uint32_t)strtoul(argv[5], nullptr, 10);
        if (!ss_tcp_pace_set(&c)) {
            cfg_console_reply(false, "ACK every 0..%d (2 or less: lwIP's), hold 1..%d ms",
                              SS_TCP_PACE_ACK_EVERY_MAX, SS_TCP_PACE_HOLD_MS_MAX);
            return 0;
        }
    }
    sendspin_player_tcp_pace_t t;
    sendspin_player_get_tcp_pace(&t);
    cfg_console_reply(true,
                      "tcp ack_every=%d hold=%dms wnd_update=%lu wnd_low=%lu held=%lu timer=%lu wupd=%lu "
                      "wlow=%lu wskip=%lu",
                      c.ack_every, c.hold_ms, (unsigned long)c.wnd_update, (unsigned long)c.wnd_low,
                      (unsigned long)t.held, (unsigned long)t.timer_acks, (unsigned long)t.wnd_updates,
                      (unsigned long)t.wnd_low, (unsigned long)t.wnd_skipped);
    return 0;
}
#define SS_SUB_TCP {"tcpwnd", sub_tcpwnd}, {"tcp", sub_tcp},
#define SS_HINT_TCP "|tcp [N HOLD UPD LOW]|tcpwnd"
#else
#define SS_SUB_TCP
#define SS_HINT_TCP ""
#endif

#if CONFIG_FASTAEAD_XTENSA_REV1
int sub_chacha(int argc, char **argv)
{
    if (argc > 3) {
        return -1;
    }
    // The transport's ChaCha20 under the guard of fa_chacha_guard.h:
    // the Xtensa kernel or the portable C form, until the next reboot;
    // with the blocks each one took.
    if (argc == 3) {
        if (std::strcmp(argv[2], "kernel") == 0) {
            fa_chacha_rev1_set(true);
        } else if (std::strcmp(argv[2], "c") == 0) {
            fa_chacha_rev1_set(false);
        } else {
            cfg_console_reply(false, "usage: sendspin chacha [kernel|c]");
            return 0;
        }
    }
    bool on;
    uint32_t kb, cb;
    fa_chacha_rev1_get(&on, &kb, &cb);
    cfg_console_reply(true, "chacha %s kernel_blocks=%" PRIu32 " c_blocks=%" PRIu32, on ? "kernel" : "c", kb, cb);
    return 0;
}
#define SS_SUB_CHACHA {"chacha", sub_chacha},
#define SS_HINT_CHACHA "|chacha [kernel|c]"
#else
#define SS_SUB_CHACHA
#define SS_HINT_CHACHA ""
#endif

#define SS_CMD_HINT                                                                                              \
    "[status|token|guest [on|off]|unpair confirm|threads [SC SP PC PP [HC [HP]]]|cmd play|pause|next|previous" \
    SS_HINT_FLACDEC SS_HINT_SYNCWIN SS_HINT_STARTLEAD SS_HINT_TW SS_HINT_CLOCK SS_HINT_LATE SS_HINT_TCP          \
    SS_HINT_CHACHA "|restart]"

struct Sub {
    const char *name;
    int (*fn)(int argc, char **argv);
};

const Sub s_subs[] = {
    {"status", sub_status},
    {"token", sub_token},
    {"guest", sub_guest},
    {"unpair", sub_unpair},
    {"threads", sub_threads},
    {"cmd", sub_cmd},
    SS_SUB_FLACDEC SS_SUB_SYNCWIN SS_SUB_STARTLEAD SS_SUB_TW SS_SUB_CLOCK SS_SUB_LATE SS_SUB_TCP SS_SUB_CHACHA
    {"restart", sub_restart},
};

int cmd_sendspin(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "status";
    for (const Sub &s : s_subs) {
        if (std::strcmp(sub, s.name) == 0) {
            if (s.fn(argc, argv) == 0) {
                return 0;
            }
            break;
        }
    }
    cfg_console_reply(false, "usage: sendspin " SS_CMD_HINT);
    return 0;
}

const esp_console_cmd_t s_cmd = {
    .command = "sendspin",
    .help = "Sendspin player: status, pairing token, unpaired (guest) access, forget pairings, client restart",
    .hint = SS_CMD_HINT,
    .func = cmd_sendspin,
    .argtable = nullptr,
    .func_w_context = nullptr,
    .context = nullptr,
};

} // namespace

void ss_player::ss_console_register()
{
    cfg_console_register(&s_cmd);
    cfg_status_register(status_provider, nullptr);
}
