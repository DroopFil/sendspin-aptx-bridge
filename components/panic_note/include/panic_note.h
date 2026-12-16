/*
 * The last panic, kept across the restart it causes.
 *
 * The image has no core dump and the panic output goes to a serial port
 * that may not be connected, so without a record a panic leaves nothing to
 * read afterwards. Every panic (exception, abort(), watchdog) records its
 * reason, the core and task it hit, the exception cause and address and
 * the first frames of the backtrace in RTC memory, which survives the
 * software restart. After the restart panic_note_start() logs the record once and
 * shows it in the console's status line ("panic=...", only after a panic
 * restart); the addresses resolve with xtensa-esp32-elf-addr2line on the
 * image's ELF. A power cycle clears it.
 */
#ifndef PANIC_NOTE_H
#define PANIC_NOTE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* After a panic restart: log the record and add it to the status line. */
void panic_note_start(void);

/*
 * Start the lock-up watch (panic_watch.c): a stopped timer task or a TCP/IP
 * thread that runs no posted call for 30 s ends in a panic restart with a
 * record. After the network stack is up.
 */
void panic_watch_start(void);

/* How the network part of the watch learns that an update runs (it then holds every remedy). */
void panic_watch_set_update_check(bool (*busy)(void));

#ifdef __cplusplus
}
#endif

#endif /* PANIC_NOTE_H */
