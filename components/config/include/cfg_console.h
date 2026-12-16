/*
 * cfg_console: serial console on the ESP-IDF stdio console (UART0 on this
 * board), built on the esp_console REPL.
 *
 * The console shares the UART with ESP_LOG output: log lines may appear
 * between a typed command and its answer. Every command answers with exactly
 * one line that starts with "OK" or "ERR" (log lines start with a level
 * letter and a timestamp, e.g. "I (1234) tag: ..."), so a script can send a
 * line and wait for the first line starting with "OK" or "ERR". Commands
 * always return 0 to the REPL, so it adds no second error line of its own;
 * only an unknown command produces the REPL's "Unrecognized command".
 * Arguments containing spaces are quoted ("My Network") or escaped (My\ Net);
 * inside quotes \" and \\ stand for a quote and a backslash.
 *
 * Built-in commands:
 *   status                     one line from every status provider
 *   get [key]                  one key or all keys (password shown as <set>)
 *   set <key> <value>          see cfg_key_list(); "" clears or restores default;
 *                              rate_max and rate_mode are stored in every image,
 *                              an image without LDAC answers that it has no
 *                              codec above 48 kHz
 *   wifi [<ssid> [password]]   show, or store credentials and reconnect
 *   speaker [<addr>|<name>|clear]
 *   codec [auto|ldac|aac|aptxhd|aptx|sbc]
 *   aac [br auto|<kbit/s>]     AAC bit rate (stored in every image); in
 *                              development images also the AAC switches
 *                              (cfg_console_set_aac())
 *   sbc [mode ..|alloc ..|bp ..]  SBC channel mode, allocation, bitpool limit
 *   ldac [auto|hq|sq|mq]       LDAC quality (stored in every image)
 *   delay [ms]                 Sendspin output delay, 0..5000
 *   wifi_ch [0..13]            the Wi-Fi channel the station may join
 *   transport [auto|flac|pcm]  audio formats offered to the Sendspin server
 *   rate [44100|48000]         base sampling rate
 *   bits [16|24]               sample width taken from Sendspin
 *   name [<player name>]       also sets the host name derived from it
 *   factory-reset confirm      erases the bridge settings namespace, reboots
 *   reboot [force]
 *   help                       (esp_console built-in)
 *
 * Other components add commands with cfg_console_register() and add their
 * part of the status line with cfg_status_register(); both may be called
 * before or after cfg_console_start(). Their commands should answer through
 * cfg_console_reply() to keep the one-line OK/ERR contract.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_console.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Upper bounds; command registration beyond them returns ESP_ERR_NO_MEM. */
#define CFG_CONSOLE_MAX_PENDING_CMDS 16
/* Status line parts one image can register: the Wi-Fi station, the
 * Bluetooth source, the Sendspin player, the panic record, the network
 * watch, the coexistence policy, the network console, speaker control and
 * the board's modem, with room for a few more. A registration beyond it
 * is a build that outgrew the table: cfg_status_register() stops the
 * device instead of dropping a part of the line unseen. */
#define CFG_STATUS_MAX_PROVIDERS     12

/*
 * Starts the REPL task on the stdio console and registers the built-in
 * commands and any commands registered earlier. prompt is shown followed by
 * a space ("bridge>" in the application, "recovery>" in the recovery
 * image, so a script or a person can tell which image answers); NULL
 * means "bridge>". The text is copied. cfg_init() must have run. Call
 * once; a second call returns ESP_ERR_INVALID_STATE.
 */
esp_err_t cfg_console_start(const char *prompt);

/*
 * Registers a command. Before cfg_console_start() the descriptor is copied
 * and registered at start; in that case everything it points to (strings,
 * argtable) must stay valid until then. After start this is
 * esp_console_cmd_register().
 */
esp_err_t cfg_console_register(const esp_console_cmd_t *cmd);

/*
 * Status provider: writes one or more "key=value" fields separated by
 * spaces (no newline) into buf. Called from the console task, so it must
 * not block for long; reading state the component already keeps is the
 * intended use.
 */
typedef void (*cfg_status_fn_t)(char *buf, size_t len, void *ctx);

/* Providers are printed in registration order. More than
 * CFG_STATUS_MAX_PROVIDERS registrations abort (see there). */
esp_err_t cfg_status_register(cfg_status_fn_t fn, void *ctx);

/*
 * What the codec and ldac commands say about LDAC. The settings component
 * does not depend on the codecs; the application tells it whether the
 * image has LDAC (in_build) and, optionally, a note that the ldac command
 * appends to its answers (for example how the bit rate is controlled; NULL
 * for none, the string must stay valid). Without LDAC, "codec ldac" and
 * "ldac ..." are stored and answered with a note that LDAC is not in this
 * build. Default before the first call: LDAC not in the build.
 */
void cfg_console_set_ldac(bool in_build, const char *note);

/*
 * Tells the console whether the image has AAC, and the handler of the
 * `aac` subcommands other than `br` (the measurement switches of a
 * development image, such as `aac pkt`; NULL for none; it answers with
 * cfg_console_reply()). Without AAC, "codec aac"
 * and "aac br ..." are stored and answered with a note that AAC is not in
 * this build. Default before the first call: AAC not in the build.
 */
void cfg_console_set_aac(bool in_build, int (*diag)(int argc, char **argv));

/* Prints one answer line, "OK <text>" or "ERR <text>", and flushes stdout.
 * Text longer than the internal buffer (512 bytes) is cut. */
void cfg_console_reply(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

#ifdef __cplusplus
}
#endif
