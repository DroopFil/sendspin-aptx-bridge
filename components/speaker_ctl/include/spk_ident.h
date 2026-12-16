/*
 * spk_ident: how often the speaker of one link is identified and queried
 * when the radio does not answer. Pure C, no ESP-IDF headers: the host
 * tests build it as it is. See docs/SPEAKER_PROTOCOL.md, "How a speaker is
 * recognised", and for the page's queries components/web_ui/README.md.
 *
 * An identification attempt (the service listing, the registry and, when
 * only probe rules matched, the probe) ends in one of three ways. A driver
 * chosen, or a verdict of "no control" (no rule matched, or every probe
 * candidate answered in a layout its driver does not recognise), settles
 * the link. An attempt that failed for a transport reason (the listing
 * failed, a channel did not open, a read got no reply in time) decides
 * nothing: the speaker is "not identified yet" and the next query tries
 * again. After SPK_IDENT_TRIES such attempts on one link the result is "no
 * control" for the rest of the link; a request a person makes (the console,
 * a write from the page) still tries once more each time.
 *
 * The automatic queries of a link follow spk_next_query_s(): after one that
 * left the speaker not identified, or identified without any value read
 * yet, the next comes after a short, growing delay, at most SPK_SOON_N
 * times per link; otherwise after the normal refresh time.
 */

#ifndef SPK_IDENT_H
#define SPK_IDENT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SPK_IDENT_TRIES 5u   /* attempts per link that may fail for a transport reason */

typedef enum {
    SPK_IDENT_NONE = 0,   /* not tried on this link */
    SPK_IDENT_PENDING,    /* tried, failed for a transport reason: not identified yet */
    SPK_IDENT_DONE,       /* settled: a driver, or no control */
} spk_ident_phase_t;

typedef enum {
    SPK_ATTEMPT_DRIVER = 0,   /* a driver was chosen */
    SPK_ATTEMPT_NO_CONTROL,   /* no rule matched, or no probe candidate recognised its reply */
    SPK_ATTEMPT_TRANSPORT,    /* the listing failed, a channel did not open or a read got no reply */
} spk_attempt_t;

typedef struct {
    uint8_t phase;      /* spk_ident_phase_t */
    uint8_t failed;     /* attempts that failed for a transport reason */
    bool gave_up;       /* settled because the attempts ran out */
} spk_ident_t;

/* For a new link. */
void spk_ident_reset(spk_ident_t *t);

/* Whether an attempt is to run now; explicit: a person asked (console, a write from the page). */
bool spk_ident_due(const spk_ident_t *t, bool explicit_request);

/* Records an attempt's outcome and returns the phase after it. */
spk_ident_phase_t spk_ident_record(spk_ident_t *t, spk_attempt_t a);

/* --- Automatic queries ---------------------------------------------------------------------- */

#define SPK_SOON_N 4u   /* short delays per link */

typedef enum {
    SPK_QUERY_OK = 0,        /* answered */
    SPK_QUERY_IDENTIFYING,   /* the speaker is not identified yet */
    SPK_QUERY_FAILED,        /* identified, but no reply, no service or no channel */
    SPK_QUERY_NO_CONTROL,    /* no driver for this speaker */
} spk_query_outcome_t;

/*
 * Seconds until the next automatic query of a link after one that ended
 * with o; 0: none for the rest of the link. have_values: a query of this
 * link has returned values. *soon counts the short delays given on this
 * link (zero at link-up) and is advanced here. refresh_s: the normal time.
 */
uint32_t spk_next_query_s(spk_query_outcome_t o, bool have_values, uint8_t *soon, uint32_t refresh_s);

#ifdef __cplusplus
}
#endif

#endif /* SPK_IDENT_H */
