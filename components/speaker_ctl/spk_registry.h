/*
 * spk_registry: chooses the driver for a speaker (layer 2). Pure C, no
 * ESP-IDF headers: the host tests build it as it is. See
 * docs/SPEAKER_PROTOCOL.md.
 *
 * First from what is known before any control traffic. Drivers are tried
 * in list order and each driver's rules in table order; the first rule
 * that matches wins, so more specific drivers and rules come first. A rule
 * matches when every criterion it sets holds:
 *   name_prefix      the name is not empty and starts with it (case-sensitive)
 *   vid_source != 0  a Device ID record was seen and source, vendor and
 *                    product are all equal
 *   service_uuid_be  one of the speaker's 128-bit service classes, compared
 *                    under uuid_mask_be when the rule gives one
 * A rule that sets no criterion never matches.
 *
 * Probe rules (spk_match_t.probe) take part only when no other rule
 * matched. They name candidates, at most SPK_PROBE_MAX, each a different
 * driver; spk_registry_probe() then sends each candidate's identification
 * read (a read row of its own table, never a write) on the service that
 * matched, and takes the first driver that recognises the reply. No match,
 * and replies that no candidate recognises, mean "no control". A candidate
 * whose channel did not open or that sent no reply in time decides
 * nothing: without a recognised reply the probe then ends as "not
 * identified yet", and the service tries again later (spk_ident.h).
 */

#ifndef SPK_REGISTRY_H
#define SPK_REGISTRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "spk_driver.h"

#define SPK_PROBE_MAX 2u   /* candidates probed per link; one identification read each */

typedef struct {
    const spk_driver_t *drv;
    const spk_match_t *rule;
    bool has_uuid;          /* the rule matched on a service class: uuid_be is the speaker's */
    uint8_t uuid_be[16];
} spk_candidate_t;

typedef struct {
    spk_candidate_t chosen;               /* drv NULL: none matched directly */
    uint8_t n_probe;                      /* with chosen.drv NULL: candidates to probe */
    spk_candidate_t probe[SPK_PROBE_MAX];
} spk_reg_result_t;

/* The direct match (probe rules left out), or NULL. *rule (may be NULL) receives the matching rule. */
const spk_driver_t *spk_registry_match(const spk_driver_t *const *list, size_t n, const spk_identity_t *id,
                                       const spk_match_t **rule);

/* The direct match, or else the probe candidates, into out. */
void spk_registry_select(const spk_driver_t *const *list, size_t n, const spk_identity_t *id, spk_reg_result_t *out);

/* The driver called name, or NULL. Any driver, including those never chosen automatically. */
const spk_driver_t *spk_registry_by_name(const spk_driver_t *const *list, size_t n, const char *name);

/* What one candidate's identification read gave. */
typedef enum {
    SPK_PROBE_NOT_OPENED = 0,   /* the channel did not open: nothing was sent */
    SPK_PROBE_NO_REPLY,         /* sent; no reply within the wait, or the channel closed first */
    SPK_PROBE_UNRECOGNISED,     /* a reply the driver's recognise() does not accept */
    SPK_PROBE_RECOGNISED,       /* a reply in the driver's layout */
} spk_probe_outcome_t;

/* "channel not opened", "no reply", "reply not recognised", "recognised"; "?" otherwise. */
const char *spk_probe_outcome_name(spk_probe_outcome_t o);

#define SPK_PROBE_NONE   (-1)   /* every candidate asked answered unrecognised, or none could be asked */
#define SPK_PROBE_RETRY  (-2)   /* none recognised, and at least one gave no answer: not identified yet */

/* What the service does for a probe. Each returns at once or after its own bounded wait. */
typedef struct {
    void *ctx;
    /* Opens the control channel for c (its driver, on c->uuid_be). False: not opened. */
    bool (*open)(void *ctx, const spk_candidate_t *c);
    /* Sends the read row rq of c's driver and waits for its reply: SPK_PROBE_NO_REPLY,
     * SPK_PROBE_UNRECOGNISED or SPK_PROBE_RECOGNISED. */
    spk_probe_outcome_t (*identify)(void *ctx, const spk_candidate_t *c, const spk_request_t *rq);
    /* Closes the channel (no-op when closed). */
    void (*close)(void *ctx);
} spk_probe_ops_t;

/*
 * Probes r's candidates in order: open, one identification read, and on
 * no recognised reply close before the next. Returns the index of the
 * driver that recognised its reply (the channel stays open for it), or,
 * with the channel closed, SPK_PROBE_RETRY when a candidate's channel did
 * not open or its read got no reply, else SPK_PROBE_NONE. A candidate
 * without a probe_op that is a read row of its own table, or without
 * recognise(), is skipped unopened.
 */
int spk_registry_probe(const spk_reg_result_t *r, const spk_probe_ops_t *ops);

#endif /* SPK_REGISTRY_H */
