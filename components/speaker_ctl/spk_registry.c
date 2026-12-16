/*
 * spk_registry: see spk_registry.h.
 */

#include "spk_registry.h"

#include <string.h>

#include "spk_link.h"

static bool uuid_equal(const uint8_t *a, const uint8_t *b, const uint8_t *mask)
{
    for (unsigned i = 0; i < 16; i++) {
        const uint8_t m = mask ? mask[i] : 0xFF;
        if ((a[i] & m) != (b[i] & m)) {
            return false;
        }
    }
    return true;
}

/* True when m matches id; *uuid (may be NULL) receives the speaker's service class that matched, or NULL. */
static bool rule_matches(const spk_match_t *m, const spk_identity_t *id, const uint8_t **uuid)
{
    bool any = false;
    if (uuid) {
        *uuid = NULL;
    }
    if (m->name_prefix != NULL) {
        any = true;
        size_t n = strlen(m->name_prefix);
        if (id->name[0] == '\0' || strncmp(id->name, m->name_prefix, n) != 0) {
            return false;
        }
    }
    if (m->vid_source != 0) {
        any = true;
        if (!id->has_did || id->vid_source != m->vid_source || id->vid != m->vid || id->pid != m->pid) {
            return false;
        }
    }
    if (m->service_uuid_be != NULL) {
        any = true;
        const uint8_t *found = NULL;
        for (unsigned i = 0; i < id->n_uuid && i < SPK_ID_UUIDS && found == NULL; i++) {
            if (uuid_equal(id->uuid_be[i], m->service_uuid_be, m->uuid_mask_be)) {
                found = id->uuid_be[i];
            }
        }
        if (found == NULL) {
            return false;
        }
        if (uuid) {
            *uuid = found;
        }
    }
    return any;
}

static void set_candidate(spk_candidate_t *c, const spk_driver_t *drv, const spk_match_t *rule, const uint8_t *uuid)
{
    memset(c, 0, sizeof(*c));
    c->drv = drv;
    c->rule = rule;
    if (uuid) {
        c->has_uuid = true;
        memcpy(c->uuid_be, uuid, 16);
    }
}

void spk_registry_select(const spk_driver_t *const *list, size_t n, const spk_identity_t *id, spk_reg_result_t *out)
{
    memset(out, 0, sizeof(*out));
    if (list == NULL || id == NULL) {
        return;
    }
    for (int pass = 0; pass < 2; pass++) {   /* 0: direct rules, 1: probe rules */
        for (size_t d = 0; d < n; d++) {
            const spk_driver_t *drv = list[d];
            for (size_t r = 0; drv != NULL && drv->match != NULL && r < drv->n_match; r++) {
                const spk_match_t *m = &drv->match[r];
                const uint8_t *uuid = NULL;
                if (m->probe != (pass == 1) || !rule_matches(m, id, &uuid)) {
                    continue;
                }
                if (pass == 0) {
                    set_candidate(&out->chosen, drv, m, uuid);
                    return;
                }
                bool listed = false;
                for (unsigned k = 0; k < out->n_probe && !listed; k++) {
                    listed = out->probe[k].drv == drv;
                }
                if (!listed && out->n_probe < SPK_PROBE_MAX) {
                    set_candidate(&out->probe[out->n_probe++], drv, m, uuid);
                }
            }
        }
    }
}

const spk_driver_t *spk_registry_match(const spk_driver_t *const *list, size_t n, const spk_identity_t *id,
                                       const spk_match_t **rule)
{
    spk_reg_result_t r;
    spk_registry_select(list, n, id, &r);
    if (rule) {
        *rule = r.chosen.rule;
    }
    return r.chosen.drv;
}

const spk_driver_t *spk_registry_by_name(const spk_driver_t *const *list, size_t n, const char *name)
{
    for (size_t d = 0; list != NULL && name != NULL && d < n; d++) {
        if (list[d] != NULL && strcmp(list[d]->name, name) == 0) {
            return list[d];
        }
    }
    return NULL;
}

const char *spk_probe_outcome_name(spk_probe_outcome_t o)
{
    switch (o) {
    case SPK_PROBE_NOT_OPENED: return "channel not opened";
    case SPK_PROBE_NO_REPLY: return "no reply";
    case SPK_PROBE_UNRECOGNISED: return "reply not recognised";
    case SPK_PROBE_RECOGNISED: return "recognised";
    default: return "?";
    }
}

int spk_registry_probe(const spk_reg_result_t *r, const spk_probe_ops_t *ops)
{
    if (r == NULL || ops == NULL || r->chosen.drv != NULL) {
        return SPK_PROBE_NONE;
    }
    bool opened = false;
    bool unanswered = false;   /* a candidate that decided nothing: its channel or its reply missing */
    for (unsigned i = 0; i < r->n_probe && i < SPK_PROBE_MAX; i++) {
        const spk_candidate_t *c = &r->probe[i];
        const spk_request_t *rq = c->drv && c->drv->probe_op ? spk_link_read_row(c->drv, c->drv->probe_op) : NULL;
        if (rq == NULL || c->drv->recognise == NULL) {
            continue;
        }
        if (opened) {
            ops->close(ops->ctx);
            opened = false;
        }
        if (!ops->open(ops->ctx, c)) {
            unanswered = true;
            continue;
        }
        opened = true;
        const spk_probe_outcome_t o = ops->identify(ops->ctx, c, rq);
        if (o == SPK_PROBE_RECOGNISED) {
            return (int)i;
        }
        unanswered = unanswered || o != SPK_PROBE_UNRECOGNISED;
    }
    if (opened) {
        ops->close(ops->ctx);
    }
    return unanswered ? SPK_PROBE_RETRY : SPK_PROBE_NONE;
}
