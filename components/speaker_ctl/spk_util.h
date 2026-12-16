/*
 * spk_util: text helpers of the speaker control channel (hex output, UUID
 * input). Pure C, no ESP-IDF headers: the host tests build it as it is.
 */

#ifndef SPK_UTIL_H
#define SPK_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Writes data as space-separated hex pairs into out (always terminated).
 * Returns the number of input octets written; fewer than len when out was
 * too small.
 */
size_t spk_hex(const uint8_t *data, size_t len, char *out, size_t cap);

/*
 * Parses a service UUID typed on the console into 16 octets in network
 * (big-endian) order: 4 hex digits (16-bit UUID) or 8 (32-bit), both
 * expanded with the Bluetooth base UUID, or 32 hex digits with or without
 * the usual dashes. Returns false for anything else.
 */
bool spk_parse_uuid(const char *text, uint8_t out[16]);

#endif /* SPK_UTIL_H */
