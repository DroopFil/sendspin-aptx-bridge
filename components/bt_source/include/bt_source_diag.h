/*
 * bt_source development interface: switches and figures for measurements
 * and diagnosis, meant for the development console. Nothing here is
 * stored, and none of it is needed to run the bridge; the product
 * interface is bt_source.h.
 */

#ifndef BT_SOURCE_DIAG_H
#define BT_SOURCE_DIAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

#include "bt_source.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Diagnostics, not stored: the AAC carrier (0 auto, 1 2-DH5, 2 3-DH5,
 * 3 the MTU alone: codec_aac_carrier_t) and the shared tables in internal
 * RAM; for links planned from now on. ESP_ERR_NOT_SUPPORTED without AAC.
 */
esp_err_t bt_source_set_aac_diag(int carrier, int tables_internal);

/*
 * Diagnostics: hold the LDAC level by number (0 = HQ, 1 = SQ, 2 = Q0,
 * 3 = Q1, 4 = MQ; lowered to the link ceiling), also the levels without a
 * stored setting; a negative value returns to the stored quality. Not
 * stored. ESP_ERR_NOT_SUPPORTED without LDAC.
 */
esp_err_t bt_source_ldac_hold_level(int level);

#if CONFIG_BT_SOURCE_STANDIN
/*
 * Stand-in stream (CONFIG_BT_SOURCE_STANDIN): the audio path as with a
 * speaker that configured LDAC at 96 kHz, its packets counted and freed
 * instead of sent. on: refused with ESP_ERR_INVALID_STATE while a speaker
 * link is up, ESP_ERR_NOT_SUPPORTED while the LDAC endpoint does not list
 * 96 kHz (setting rate_max); otherwise it starts at the next moment
 * between connection attempts, and the attempts pause until it is
 * switched off. A speaker that opens a link meanwhile ends it. off: the
 * stream stops and the reconnect resumes. Not stored.
 */
esp_err_t bt_source_standin(bool on);

typedef struct {
    bool wanted;          /* switched on */
    bool running;         /* the stand-in link is up (its stream may be stopped) */
    uint32_t packets;     /* packets counted instead of sent, since boot */
    uint64_t octets;      /* their payload octets */
} bt_source_standin_info_t;

void bt_source_standin_info(bt_source_standin_info_t *out);
#endif

/*
 * Sender task: the stream task queues each packet and a task of its own
 * makes the stack's send call, which can wait for tens of milliseconds on
 * a lock the stack's task holds. info reads the state and clears the
 * maxima.
 */
typedef struct {
    bool running;
    uint32_t send_max_us, qfull, depth_max, stack_free;
} bt_source_sendtask_info_t;
/*
 * A packet the stack refuses on a full queue is held by the sender and
 * offered again when the stack takes one; the sender's queue may hold up
 * to depth packets, beyond that the packet held is dropped (overflow).
 * wait_info clears the maxima.
 */
typedef struct {
    uint32_t depth, waits, wakes, saved, overflow;
    uint32_t wait_max_us;   /* longest hold of one packet */
    uint32_t hwm;           /* deepest sender queue while holding */
} bt_source_sendtask_wait_t;
void bt_source_sendtask_wait_info(bt_source_sendtask_wait_t *out);
void bt_source_sendtask_info(bt_source_sendtask_info_t *out);
/* Packets waiting in the sender's queue now (with the one held back), plus
 * those prepared ahead beyond the first; 0 before the first stream. For
 * diagnostics. */
uint32_t bt_source_sendq_depth(void);

/*
 * Page scan while a stream runs. BT_SOURCE_PSCAN_AUTO (the default): off
 * while the stream runs, on again when it stops, when the link goes and
 * during a pairing window. BT_SOURCE_PSCAN_ON: stays on. Not stored.
 * info: whether the mode keeps it on, and whether it is off now by this
 * policy.
 */
typedef enum {
    BT_SOURCE_PSCAN_AUTO = 0,
    BT_SOURCE_PSCAN_ON,
} bt_source_pscan_t;
esp_err_t bt_source_set_pscan(bt_source_pscan_t mode);
void bt_source_pscan_info(bool *keep_on, bool *off);

#if CONFIG_BT_SOURCE_CAPPROBE || CONFIG_BT_SOURCE_SBC_SELFTEST
/* Answer of a development console command. */
typedef void (*bt_source_probe_reply_t)(bool ok, const char *fmt, ...);
#endif

#if CONFIG_BT_SOURCE_CAPPROBE
/*
 * Capability probe (development images): console command "probe" with its
 * arguments (argv[0] is the command); answers through reply. Run-time
 * only, nothing stored; see bt_capprobe.c.
 */
int bt_source_probe_cmd(int argc, char **argv, bt_source_probe_reply_t reply);
#endif

#if CONFIG_BT_SOURCE_SBC_SELFTEST
/*
 * SBC self-test (development images): console command "sbctest" with its
 * arguments; see bt_sbctest.c.
 */
int bt_source_sbctest_cmd(int argc, char **argv, bt_source_probe_reply_t reply);
#endif

#if CONFIG_BT_SOURCE_ACKWIN
/*
 * Completion record of the send path (development images, bt_ackwin.c):
 * the "bt ackwin" subcommand with the arguments of "bt" (argv[1] is
 * "ackwin"): on, off, clear, or without an argument the record. Answers
 * through the console (cfg_console.h). Returns 0.
 */
int bt_source_ackwin_cmd(int argc, char **argv);
#endif

/* LDAC level by number (0 = HQ, 1 = SQ, 2 = Q0, 3 = Q1, 4 = MQ); "-" for any other value. */
const char *bt_source_ldac_level_name(uint8_t level);

/*
 * "96000,48000": the rates of a rate mask (bit 0 44.1, 1 48, 2 88.2, 3 96
 * kHz: codec_rate_mask_t), highest first. Returns the length, 0 for an
 * empty mask.
 */
size_t bt_source_rate_mask_text(uint8_t mask, char *out, size_t len);

/*
 * The Bluetooth part of the console's "bt" command (bt_console.c), with
 * its arguments (argv[0] is the command): speaker search, pairing, the
 * link and the stored link settings, the speaker's codec record, the
 * stand-in stream, and in development images (CONFIG_BRIDGE_DEV_COMMANDS)
 * the measurement switches. Answers through the console (cfg_console.h).
 * An unknown subcommand is answered "usage: bt <usage>". Returns 0.
 * The application registers the command, handles its own subcommands
 * first and lists them after BT_SOURCE_CONSOLE_HINT in its hint.
 */
int bt_source_console_cmd(int argc, char **argv, const char *usage);

#if CONFIG_BT_SOURCE_STANDIN
#define BT_SOURCE_CONSOLE_STANDIN_HINT "|standin [on|off]"
#else
#define BT_SOURCE_CONSOLE_STANDIN_HINT ""
#endif
#if CONFIG_BT_SOURCE_ACKWIN
#define BT_SOURCE_CONSOLE_ACKWIN_HINT "|ackwin [on|off|clear]"
#else
#define BT_SOURCE_CONSOLE_ACKWIN_HINT ""
#endif
#if CONFIG_BRIDGE_DEV_COMMANDS
#define BT_SOURCE_CONSOLE_DEV_HINT                                                                              \
    "|txpwr|pkt|hdpkt|ldacpkt|ldaclvl|sendtask [wait]|pscan [auto|on]" BT_SOURCE_CONSOLE_ACKWIN_HINT
#else
#define BT_SOURCE_CONSOLE_DEV_HINT ""
#endif
/* The subcommands bt_source_console_cmd() handles, for the command's hint. */
#define BT_SOURCE_CONSOLE_HINT                                                                                  \
    "scan|pair [s]|disc|unpair|log quiet|show|role master|ask|any|forget|link|afh auto|off|caps [clear]"        \
    BT_SOURCE_CONSOLE_STANDIN_HINT BT_SOURCE_CONSOLE_DEV_HINT

#ifdef __cplusplus
}
#endif

#endif /* BT_SOURCE_DIAG_H */
