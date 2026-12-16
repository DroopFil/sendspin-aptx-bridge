/*
 * The Bluetooth part of the console's "bt" command: speaker search,
 * pairing, the link and its settings, the speaker's codec record, the
 * stand-in stream and, in development images (CONFIG_BRIDGE_DEV_COMMANDS),
 * the measurement switches. The application registers "bt" and passes
 * every subcommand it does not handle itself to bt_source_console_cmd()
 * (bt_source_diag.h).
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_gap_bt_api.h"
#include "sdkconfig.h"

#include "bt_source.h"
#include "bt_source_diag.h"
#include "cfg_console.h"
#include "cfg_settings.h"
#include "codec.h"
#include "codec_offer.h"

const char *bt_source_ldac_level_name(uint8_t l)
{
    static const char *const names[] = { "HQ", "SQ", "Q0", "Q1", "MQ" };
    return l < sizeof(names) / sizeof(names[0]) ? names[l] : "-";
}

size_t bt_source_rate_mask_text(uint8_t m, char *out, size_t len)
{
    size_t o = 0;
    out[0] = '\0';
    for (int i = 3; i >= 0 && o + 8 < len; i--) {
        const codec_rate_mask_t bit = (codec_rate_mask_t)(1u << i);
        if (m & bit) {
            o += (size_t)snprintf(out + o, len - o, "%s%" PRIu32, o ? "," : "", codec_rate_of_bit(bit));
        }
    }
    return o;
}

/* Codec names of a CODEC bit mask (bt_source_peer_caps_t). */
static void codec_mask_text(uint8_t mask, char *out, size_t len)
{
    static const bt_source_codec_t order[] = { BT_SOURCE_CODEC_LDAC, BT_SOURCE_CODEC_AAC, BT_SOURCE_CODEC_APTX_HD,
                                               BT_SOURCE_CODEC_APTX };
    size_t o = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(order) / sizeof(order[0]) && o + 12 < len; i++) {
        if (mask & BT_SOURCE_CODEC_BIT(order[i])) {
            o += (size_t)snprintf(out + o, len - o, "%s%s", o ? "," : "", bt_source_codec_name(order[i]));
        }
    }
    if (o == 0) {
        snprintf(out, len, "-");
    }
}

/* "96000,48000" from LDAC rate bits; "-" for none. */
static void ldac_rates_text(uint8_t sf, char *out, size_t len)
{
    if (bt_source_rate_mask_text(codec_rate_mask_from_ldac(sf), out, len) == 0) {
        snprintf(out, len, "-");
    }
}

static int cmd_bt_caps(int argc, char **argv)
{
    if (argc == 3) {
        if (strcmp(argv[2], "clear") != 0) {
            cfg_console_reply(false, "usage: bt caps [clear]");
            return 0;
        }
        esp_err_t err = bt_source_clear_peer_caps();
        cfg_console_reply(err == ESP_OK, "%s", err == ESP_OK ? "speaker's codec record cleared" : esp_err_to_name(err));
        return 0;
    }
    bt_source_peer_caps_t c;
    bt_source_get_peer_caps(&c);
    char probed[48], has[48], build[48];
    codec_mask_text(c.probed, probed, sizeof(probed));
    codec_mask_text(c.has, has, sizeof(has));
    codec_mask_text(c.build, build, sizeof(build));
    if (c.addr[0] == 0 && c.addr[1] == 0 && c.addr[2] == 0 && c.addr[3] == 0 && c.addr[4] == 0 && c.addr[5] == 0) {
        char ep_rates[40];
        ldac_rates_text(c.ldac_endpoint_sf, ep_rates, sizeof(ep_rates));
        cfg_console_reply(true, "caps none (endpoint=%s build: %s)", ep_rates, build);
        return 0;
    }
    char spk_rates[40], ep_rates[40];
    ldac_rates_text(c.ldac_value[0], spk_rates, sizeof(spk_rates));
    ldac_rates_text(c.ldac_endpoint_sf, ep_rates, sizeof(ep_rates));
    cfg_console_reply(true,
                      "caps %02x:%02x:%02x:%02x:%02x:%02x rate=%" PRIu32 " probed=%s present=%s ldac=%02X %02X "
                      "(rates %s) endpoint=%s build=%s%s",
                      c.addr[0], c.addr[1], c.addr[2], c.addr[3], c.addr[4], c.addr[5], c.rate_hz, probed, has,
                      c.ldac_value[0], c.ldac_value[1],
                      (c.has & BT_SOURCE_CODEC_BIT(BT_SOURCE_CODEC_LDAC)) ? spk_rates : "-", ep_rates, build,
                      c.valid ? "" : " (written by a build with other codecs: not used)");
#if CODEC_AAC_ENABLED
    if (c.has & BT_SOURCE_CODEC_BIT(BT_SOURCE_CODEC_AAC)) {
        /* The speaker's AAC element, decoded: object types, rates, channels, VBR, bit rate. */
        const uint8_t *v = c.aac_value;
        uint32_t br = ((uint32_t)(v[3] & 0x7f) << 16) | ((uint32_t)v[4] << 8) | v[5];
        cfg_console_reply(true, "caps aac=%02X %02X %02X %02X %02X %02X:%s%s%s%s%s%s%s%s br=%" PRIu32, v[0], v[1],
                          v[2], v[3], v[4], v[5], (v[0] & 0x80) ? " mpeg2-lc" : "", (v[0] & 0x40) ? " mpeg4-lc" : "",
                          (v[0] & 0x3e) ? " other-types" : "", (v[1] & 0x01) ? " 44100" : "",
                          (v[2] & 0x80) ? " 48000" : "", (v[2] & 0x08) ? " mono" : "", (v[2] & 0x04) ? " stereo" : "",
                          (v[3] & 0x80) ? " vbr" : "", br);
    }
#endif
    return 0;
}

#if CONFIG_BT_SOURCE_STANDIN
/* "bt standin [on|off]": the stand-in stream (bt_source_standin()); without an argument its state and counters. */
static int cmd_bt_standin(int argc, char **argv)
{
    if (argc == 3 && (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
        const bool on = strcmp(argv[2], "on") == 0;
        esp_err_t err = bt_source_standin(on);
        if (err == ESP_ERR_INVALID_STATE) {
            cfg_console_reply(false, "standin refused: a speaker link is up");
        } else if (err == ESP_ERR_NOT_SUPPORTED) {
            cfg_console_reply(false, "standin refused: the LDAC endpoint does not list 96 kHz (rate_max 96000)");
        } else if (err != ESP_OK) {
            cfg_console_reply(false, "standin: %s", esp_err_to_name(err));
        } else {
            cfg_console_reply(true, "standin %s%s", argv[2],
                              on ? " (LDAC 96 kHz without a speaker; connection attempts pause; not stored)"
                                 : " (connection attempts resume)");
        }
        return 0;
    }
    if (argc != 2) {
        cfg_console_reply(false, "usage: bt standin [on|off]");
        return 0;
    }
    bt_source_standin_info_t si;
    bt_source_standin_info(&si);
    bt_source_stats_t st;
    bt_source_get_stats(&st, false);
    cfg_console_reply(true, "standin %s st=%s codec=%s rate=%" PRIu32 " lvl=%s/%u pkts=%" PRIu32 " octets=%" PRIu64,
                      si.running ? "on" : si.wanted ? "waiting" : "off", bt_source_state_name(st.state),
                      bt_source_codec_name(st.codec), st.rate_hz, bt_source_ldac_level_name(st.ldac_level), st.ldac_kbps,
                      si.packets, si.octets);
    return 0;
}
#endif

#if CONFIG_BRIDGE_DEV_COMMANDS
/*
 * Development subcommands of "bt" (CONFIG_BRIDGE_DEV_COMMANDS): switches
 * for measurements, not stored. -1 when sub is none of them.
 */
static int cmd_bt_dev(int argc, char **argv)
{
    const char *sub = argv[1];
    esp_err_t err = ESP_OK;
    if (strcmp(sub, "ldacpkt") == 0 && argc == 3) {
#if CODEC_LDAC_ENABLED
        uint32_t v = 1;
        if (!cfg_parse_uint(argv[2], 0, 990, &v) || (v != 0 && v != 660 && v != 990)) {
            cfg_console_reply(false, "usage: bt ldacpkt 660|990|0 (0 = automatic; next encoder open)");
            return 0;
        }
        uint16_t pk = codec_ldac_set_packet_octets((uint16_t)v);
        if (pk == CODEC_LDAC_PKT_AUTO) {
            cfg_console_reply(true, "LDAC packet size automatic (large for HQ where the link carries it)");
        } else {
            cfg_console_reply(true, "LDAC packet %u frame octets at every level", pk);
        }
#else
        cfg_console_reply(false, "LDAC is not in this build");
#endif
        return 0;
    } else if (strcmp(sub, "ldaclvl") == 0 && argc == 3) {
        uint32_t v = 0;
        bool off = strcmp(argv[2], "off") == 0;
        if (!off && !cfg_parse_uint(argv[2], 0, 4, &v)) {
            cfg_console_reply(false, "usage: bt ldaclvl 0..4|off (0 = HQ, 1 = SQ, 2 = Q0, 3 = Q1, 4 = MQ)");
            return 0;
        }
        err = bt_source_ldac_hold_level(off ? -1 : (int)v);
        if (err == ESP_ERR_NOT_SUPPORTED) {
            cfg_console_reply(false, "LDAC is not in this build");
        } else if (err != ESP_OK) {
            cfg_console_reply(false, "%s", esp_err_to_name(err));
        } else if (off) {
            cfg_console_reply(true, "LDAC level from ldac_q");
        } else {
            cfg_console_reply(true, "LDAC level held at %s (lowered to the link ceiling; not stored)",
                              bt_source_ldac_level_name((uint8_t)v));
        }
        return 0;
    } else if (strcmp(sub, "txpwr") == 0 && (argc == 3 || argc == 4)) {
        bt_source_link_cfg_t lc;
        bt_source_get_link_cfg(&lc);
        uint32_t lo = 0, hi = 0;
        if (argc == 3 && strcmp(argv[2], "default") == 0) {
            lc.tx_power_min = lc.tx_power_max = -1;
        } else if (argc == 4 && cfg_parse_uint(argv[2], 0, 7, &lo) && cfg_parse_uint(argv[3], 0, 7, &hi) && lo <= hi) {
            lc.tx_power_min = (int8_t)lo;
            lc.tx_power_max = (int8_t)hi;
        } else {
            cfg_console_reply(false, "usage: bt txpwr MIN MAX (0..7, 7 = +9 dBm) | default");
            return 0;
        }
        err = bt_source_set_link_cfg(&lc);
    } else if (strcmp(sub, "pkt") == 0 && argc == 3) {
        bt_source_link_cfg_t lc;
        bt_source_get_link_cfg(&lc);
        char *end = NULL;
        unsigned long v = strtoul(argv[2], &end, 16);
        if (strcmp(argv[2], "default") == 0) {
            v = 0;
        } else if (end == argv[2] || *end != '\0' || v > 0xffff) {
            cfg_console_reply(false, "usage: bt pkt HEXMASK | default");
            return 0;
        }
        lc.acl_pkt_types = (uint16_t)v;
        err = bt_source_set_link_cfg(&lc);
#if CODEC_APTX_HD_ENABLED
    } else if (strcmp(sub, "hdpkt") == 0 && argc == 3) {
        uint32_t v = 0;
        if (!cfg_parse_uint(argv[2], 0, 1200, &v)) {
            cfg_console_reply(false, "usage: bt hdpkt OCTETS (0 = default; next encoder open)");
            return 0;
        }
        cfg_console_reply(true, "aptX HD packet %u octets", codec_aptx_hd_set_packet_octets((uint16_t)v));
        return 0;
#endif
    } else if (strcmp(sub, "sendtask") == 0 && argc == 2) {
        bt_source_sendtask_info_t ti;
        bt_source_sendtask_info(&ti);
        cfg_console_reply(true, "bt sendtask %s send_max=%" PRIu32 "us qfull=%" PRIu32 " depth_max=%" PRIu32
                          " stack_free=%" PRIu32,
                          ti.running ? "running" : "not started", ti.send_max_us, ti.qfull, ti.depth_max,
                          ti.stack_free);
        return 0;
    } else if (strcmp(sub, "sendtask") == 0 && argc == 3 && strcmp(argv[2], "wait") == 0) {
        bt_source_sendtask_wait_t w;
        bt_source_sendtask_wait_info(&w);
        cfg_console_reply(true, "bt sendtask wait depth=%" PRIu32 " waits=%" PRIu32 " wakes=%" PRIu32 " saved=%" PRIu32
                          " overflow=%" PRIu32 " wait_max=%" PRIu32 "us hwm=%" PRIu32,
                          w.depth, w.waits, w.wakes, w.saved, w.overflow, w.wait_max_us, w.hwm);
        return 0;
#if CONFIG_BT_SOURCE_ACKWIN
    } else if (strcmp(sub, "ackwin") == 0) {
        return bt_source_ackwin_cmd(argc, argv);
#endif
    } else if (strcmp(sub, "pscan") == 0 && argc <= 3) {
        /* Page scan while a stream runs (not stored): auto = off while the
           stream runs (the default), on = stays on. */
        if (argc == 3) {
            bt_source_pscan_t mode = strcmp(argv[2], "on") == 0 ? BT_SOURCE_PSCAN_ON : BT_SOURCE_PSCAN_AUTO;
            if (mode == BT_SOURCE_PSCAN_AUTO && strcmp(argv[2], "auto") != 0) {
                cfg_console_reply(false, "usage: bt pscan [auto|on]");
                return 0;
            }
            err = bt_source_set_pscan(mode);
            if (err != ESP_OK) {
                cfg_console_reply(false, "bt pscan %s: %s", argv[2], esp_err_to_name(err));
                return 0;
            }
        }
        bool keep_on, off;
        bt_source_pscan_info(&keep_on, &off);
        cfg_console_reply(true, "bt pscan mode=%s now=%s", keep_on ? "on" : "auto", off ? "off" : "on");
        return 0;
    } else {
        return -1;
    }
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s", esp_err_to_name(err));
    } else {
        cfg_console_reply(true, "bt %s", sub);
    }
    return 0;
}
#endif

int bt_source_console_cmd(int argc, char **argv, const char *usage)
{
    const char *sub = argc > 1 ? argv[1] : "";
    esp_err_t err = ESP_OK;
    if (strcmp(sub, "scan") == 0 && argc == 2) {
        /* A stored address would win over the name: drop it. */
        err = cfg_set_speaker_addr(NULL);
        if (err == ESP_OK) {
            err = bt_source_scan();
        }
    } else if (strcmp(sub, "pair") == 0 && argc <= 3) {
        uint32_t s = 120;
        if (argc == 3 && !cfg_parse_uint(argv[2], 0, 3600, &s)) {
            cfg_console_reply(false, "usage: bt pair [seconds 0..3600]");
            return 0;
        }
        err = bt_source_pairing_window(s);
    } else if (strcmp(sub, "disc") == 0 && argc == 2) {
        err = bt_source_disconnect();
    } else if (strcmp(sub, "unpair") == 0 && argc == 2) {
        /* The next connection pairs anew, which needs the speaker in pairing mode. */
        bt_source_stats_t st;
        bt_source_get_stats(&st, false);
        if (st.peer_valid) {
            esp_bd_addr_t a;
            memcpy(a, st.peer_addr, sizeof(a));
            esp_bt_gap_remove_bond_device(a);
        }
        err = cfg_set_speaker_addr(NULL);
        if (err == ESP_OK) {
            err = bt_source_scan();
        }
    } else if (strcmp(sub, "caps") == 0 && argc <= 3) {
        return cmd_bt_caps(argc, argv);
#if CONFIG_BT_SOURCE_STANDIN
    } else if (strcmp(sub, "standin") == 0 && argc <= 3) {
        return cmd_bt_standin(argc, argv);
#endif
    } else if (strcmp(sub, "log") == 0 && argc == 3 &&
               (strcmp(argv[2], "quiet") == 0 || strcmp(argv[2], "show") == 0)) {
        bt_source_log_set_quiet(strcmp(argv[2], "quiet") == 0);
    } else if (strcmp(sub, "afh") == 0 && argc == 3 && (strcmp(argv[2], "auto") == 0 || strcmp(argv[2], "off") == 0)) {
        /* stored; applied through the change notification */
        err = cfg_set_bt_afh_auto(strcmp(argv[2], "auto") == 0);
        cfg_console_reply(err == ESP_OK, "bt_afh=%s%s", argv[2], err == ESP_OK ? " (stored)" : "");
        return 0;
    } else if (strcmp(sub, "role") == 0 && argc == 3 &&
               (strcmp(argv[2], "master") == 0 || strcmp(argv[2], "ask") == 0 || strcmp(argv[2], "any") == 0)) {
        cfg_bt_role_t role = strcmp(argv[2], "master") == 0 ? CFG_BT_ROLE_MASTER
                             : strcmp(argv[2], "ask") == 0  ? CFG_BT_ROLE_ASK
                                                            : CFG_BT_ROLE_ANY;
        err = cfg_set_bt_role(role);
        cfg_console_reply(err == ESP_OK, "bt_role=%s%s", argv[2], err == ESP_OK ? " (stored)" : "");
        return 0;
    } else if (strcmp(sub, "role") == 0 && argc == 3 && strcmp(argv[2], "forget") == 0) {
#if CONFIG_BT_SOURCE_LINK_POLICY
        err = bt_source_role_forget();
#else
        err = ESP_ERR_NOT_SUPPORTED;
#endif
    } else if (strcmp(sub, "link") == 0 && argc == 2) {
        err = bt_source_log_link();
    } else {
#if CONFIG_BRIDGE_DEV_COMMANDS
        if (argc > 1) {
            int r = cmd_bt_dev(argc, argv);
            if (r >= 0) {
                return r;
            }
        }
#endif
        cfg_console_reply(false, "usage: bt %s", usage);
        return 0;
    }
    if (err != ESP_OK) {
        cfg_console_reply(false, "%s", esp_err_to_name(err));
    } else {
        cfg_console_reply(true, "bt %s", sub);
    }
    return 0;
}
