/*
 * netcon: the serial console over TCP, for boards whose serial port cannot
 * be reached (CONFIG_NETCON, overlay "netcon"; off in the normal build).
 *
 * DEVELOPMENT IMAGES ONLY. There is no password and no command is held
 * back: anyone who can reach the port on the network has the full console,
 * stored secrets included (the Wi-Fi password can be set, the settings
 * erased, the device restarted).
 *
 * Behaviour:
 * - Listens on the TCP port of the setting netcon_port (0: CONFIG_NETCON_PORT)
 *   once Wi-Fi has an address; after a reconnect or a port change it
 *   listens again.
 * - One client at a time; a second connection gets one line saying so and
 *   is closed. A dead client is found by TCP keepalive and by a send that
 *   cannot get rid of its data within a few seconds, and is dropped.
 * - Each received line (CR, LF or CRLF; telnet negotiation ignored) runs
 *   through the same command dispatcher as the serial console; its output
 *   goes to the client only. "quit" or "exit" closes the connection.
 * - The console's output lines (log lines and statistics) are copied to the
 *   client through a ring in external RAM. The copy never waits: a line that
 *   does not fit is dropped, and the client gets one line with the count
 *   once it has caught up. While a stream plays only warnings, errors and
 *   the periodic summary lines go out by default (`netcon log`).
 * - The network work runs in its own low-priority task on core 1.
 * - Console command "netcon" and the status field "netcon=".
 *
 * Needs the picolibc C library (the default of the pinned ESP-IDF): command
 * output is taken from stdout's buffered writer.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Registers the command, the status field and the listeners, and starts the
 * task. Requires cfg_init() and the default event loop; call after
 * wifi_start_sta() and before or after cfg_console_start(). Call once.
 */
esp_err_t netcon_start(void);

/* Whether an audio stream plays (selects the log filter in mode auto). */
void netcon_set_streaming(bool on);

#ifdef __cplusplus
}
#endif
