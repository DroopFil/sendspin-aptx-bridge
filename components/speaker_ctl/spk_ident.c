/*
 * spk_ident: see include/spk_ident.h.
 */

#include "spk_ident.h"

#include <string.h>

/*
 * The short delays, in seconds. The first leaves the channel a moment to
 * settle after a failed attempt; each further one doubles, so the attempts
 * of a link that does not answer end within a minute instead of being
 * repeated quickly for good.
 */
static const uint8_t k_soon_s[SPK_SOON_N] = { 3, 6, 12, 24 };

void spk_ident_reset(spk_ident_t *t)
{
    memset(t, 0, sizeof(*t));
}

bool spk_ident_due(const spk_ident_t *t, bool explicit_request)
{
    switch (t->phase) {
    case SPK_IDENT_NONE:
    case SPK_IDENT_PENDING:
        return true;
    default:
        return explicit_request && t->gave_up;
    }
}

spk_ident_phase_t spk_ident_record(spk_ident_t *t, spk_attempt_t a)
{
    if (a == SPK_ATTEMPT_TRANSPORT) {
        if (t->failed < UINT8_MAX) {
            t->failed++;
        }
        t->gave_up = t->failed >= SPK_IDENT_TRIES;
        t->phase = t->gave_up ? SPK_IDENT_DONE : SPK_IDENT_PENDING;
    } else {
        t->gave_up = false;
        t->phase = SPK_IDENT_DONE;
    }
    return (spk_ident_phase_t)t->phase;
}

uint32_t spk_next_query_s(spk_query_outcome_t o, bool have_values, uint8_t *soon, uint32_t refresh_s)
{
    switch (o) {
    case SPK_QUERY_NO_CONTROL:
        return 0;
    case SPK_QUERY_IDENTIFYING:
        break;
    case SPK_QUERY_FAILED:
        if (have_values) {
            return refresh_s;
        }
        break;
    default:
        return refresh_s;
    }
    if (*soon >= SPK_SOON_N) {
        return refresh_s;
    }
    return k_soon_s[(*soon)++];
}

_Static_assert(SPK_IDENT_TRIES == SPK_SOON_N + 1u,
               "the short delays cover the retries of an identification: the last attempt follows the last one");
