/*
 * Capability probe: the parts that reach into the Bluetooth host stack's
 * internals (bt_capwrap.c), behind an interface without its types.
 *
 * The stack's A2DP layer asks a speaker for its stream endpoints (AVDTP
 * Discover) and then for the capabilities of each sink endpoint not in
 * use (Get (All) Capabilities), but keeps and reports to the application
 * only SBC, AAC and the vendor codecs registered locally. bt_capwrap.c
 * wraps the three AVDTP requests at link time (--wrap, see CMakeLists.txt)
 * and hands every answer, unfiltered, to bt_capprobe.c while a capture is
 * on.
 */

#ifndef BT_CAPWRAP_H
#define BT_CAPWRAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Implemented in bt_capprobe.c, called from the stack's task. */
bool bt_probe_capturing(void);
/* Discover answer: n endpoints (seid, in use, media type, 0 source / 1 sink); err 0 = answered. */
void bt_probe_cap_discover(const uint8_t bda[6], uint8_t err, unsigned n, const uint8_t *seid, const uint8_t *in_use,
                           const uint8_t *media, const uint8_t *tsep);
/* Capability answer for seid: codec element and content protection as the stack keeps them. */
void bt_probe_cap_getcap(const uint8_t bda[6], uint8_t seid, uint8_t err, const uint8_t *ci, size_t ci_len,
                         unsigned num_codec, const uint8_t *pi, size_t pi_len, unsigned num_protect, uint16_t psc);

/*
 * A Device ID record in the local SDP database (the stack's own DI
 * function; the public SDP API is not in this configuration). Called from
 * the bt_source task while no SDP search of ours runs.
 */
bool bt_capwrap_di_add(uint16_t source, uint16_t vendor, uint16_t product, uint16_t version, uint32_t *handle);
void bt_capwrap_di_remove(uint32_t handle);

/*
 * Close every A2DP and AVRCP channel to bda (the stack's AV disconnect;
 * the application API closes the stream but keeps AVRCP, and with it the
 * ACL). With no channel left the ACL goes, so the next link is a fresh
 * page with a discovery of ours. Thread-safe: it posts to the stack.
 */
void bt_capwrap_av_disconnect(const uint8_t bda[6]);

#endif /* BT_CAPWRAP_H */
