/*
 * Which consoles start (header only, host tested).
 *
 * The serial console and the network console are stored settings (serial,
 * netcon: on, off or default). A console that does not start is not
 * created at all: no task, stack, line buffers or listening socket, which
 * a running stream can use instead.
 *
 * The serial console can be switched off only where another console
 * exists: in an image with the network console, the setting serial (its
 * default the build's CONFIG_CFG_SERIAL_CONSOLE_DEFAULT_ON) decides; an
 * image without the network console always starts the serial console,
 * and so does the recovery image, whatever is stored, so that a stored
 * "off" can never leave a module without any console. The network
 * console, where it is built in, is on by default and stays on while the
 * serial console is off: switching it off takes effect only with the
 * serial console on.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CFG_CONSOLE_OFF     0u
#define CFG_CONSOLE_ON      1u
#define CFG_CONSOLE_DEFAULT 2u

typedef struct {
    bool serial;
    bool netcon;
    bool netcon_kept;   /* netcon = off was overridden: it is the only way in */
    bool serial_kept;   /* serial = off was overridden: no other console exists */
} cfg_console_plan_t;

/*
 * serial, netcon: the stored settings; serial_default_on: the build's
 * default for serial (used only with the network console); has_netcon: the
 * image has the network console; serial_always: the image starts the
 * serial console whatever is stored (recovery).
 */
static inline cfg_console_plan_t cfg_console_plan(uint32_t serial, uint32_t netcon, bool serial_default_on,
                                                  bool has_netcon, bool serial_always)
{
    cfg_console_plan_t p = { false, false, false, false };
    if (serial_always || !has_netcon) {
        p.serial = true;   /* the only console, or forced */
        p.serial_kept = serial == CFG_CONSOLE_OFF;
    } else {
        p.serial = serial == CFG_CONSOLE_DEFAULT ? serial_default_on : serial == CFG_CONSOLE_ON;
    }
    if (has_netcon) {
        p.netcon = netcon != CFG_CONSOLE_OFF;
        if (!p.netcon && !p.serial) {
            p.netcon = true;
            p.netcon_kept = true;
        }
    }
    return p;
}
