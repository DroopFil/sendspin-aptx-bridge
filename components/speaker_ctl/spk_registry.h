/*
 * spk_registry: chooses the driver for a speaker from what is known about
 * it before any control traffic (layer 2). Pure C, no ESP-IDF headers: the
 * host tests build it as it is. See docs/SPEAKER_PROTOCOL.md.
 *
 * Drivers are tried in list order and each driver's rules in table order;
 * the first rule that matches wins, so more specific drivers and rules come
 * first. A rule matches when every criterion it sets holds:
 *   name_prefix      the name is not empty and starts with it (case-sensitive)
 *   vid_source != 0  a Device ID record was seen and source, vendor and
 *                    product are all equal
 *   service_uuid_be  one of the speaker's 128-bit service classes
 * A rule that sets no criterion never matches. No match means "no control".
 */

#ifndef SPK_REGISTRY_H
#define SPK_REGISTRY_H

#include <stddef.h>

#include "spk_driver.h"

/* The driver for id, or NULL. *rule (may be NULL) receives the matching rule. */
const spk_driver_t *spk_registry_match(const spk_driver_t *const *list, size_t n, const spk_identity_t *id,
                                       const spk_match_t **rule);

/* The driver called name, or NULL. Any driver, including those never chosen automatically. */
const spk_driver_t *spk_registry_by_name(const spk_driver_t *const *list, size_t n, const char *name);

#endif /* SPK_REGISTRY_H */
