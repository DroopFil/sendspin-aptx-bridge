/*
 * spk_registry: see spk_registry.h.
 */

#include "spk_registry.h"

#include <string.h>

static bool rule_matches(const spk_match_t *m, const spk_identity_t *id)
{
    bool any = false;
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
        bool found = false;
        for (unsigned i = 0; i < id->n_uuid && i < SPK_ID_UUIDS && !found; i++) {
            found = memcmp(id->uuid_be[i], m->service_uuid_be, 16) == 0;
        }
        if (!found) {
            return false;
        }
    }
    return any;
}

const spk_driver_t *spk_registry_match(const spk_driver_t *const *list, size_t n, const spk_identity_t *id,
                                       const spk_match_t **rule)
{
    if (rule) {
        *rule = NULL;
    }
    if (list == NULL || id == NULL) {
        return NULL;
    }
    for (size_t d = 0; d < n; d++) {
        const spk_driver_t *drv = list[d];
        for (size_t r = 0; drv != NULL && drv->match != NULL && r < drv->n_match; r++) {
            if (rule_matches(&drv->match[r], id)) {
                if (rule) {
                    *rule = &drv->match[r];
                }
                return drv;
            }
        }
    }
    return NULL;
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
