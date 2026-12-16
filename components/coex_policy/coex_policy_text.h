/*
 * Text of the coexistence policy's logic, for its readers only (the console,
 * the statistics printer, tools/coex_replay.py's host binary, the tests):
 * the state text and the CXT / CXE lines of the trace records. The logic (coex_policy_logic.h)
 * decides on numbers and formats nothing; the names of its enum codes are
 * const tables in flash (cxp_*_name() in coex_policy_logic.h).
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "coex_policy_logic.h"
#include "coex_policy_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Status text "window/3/12", "stock", "hold/45s", "off(guard)". */
size_t cxp_state_text(cxp_state_t st, uint8_t n, uint8_t pct, uint32_t hold_left_s, coex_reason_t off_reason,
                      char *buf, size_t len);
size_t cxp_status_text(const cxp_t *p, char *buf, size_t len);

/* --- Trace line (CXT) ------------------------------------------------------- */

/*
 * The inputs the policy acted on in the last tick, for the trace line:
 * " in=w:<class>,sat:<pct>,bt:<short>,ref:<refused>,..." and the actions
 * as " act=L<level>,I<n>/<pct>,R". Writes nothing when the tick took no
 * rule and no action. Returns the length written.
 */
size_t cxp_fmt_inputs(const cxp_t *p, const cxp_acts_t *a, char *buf, size_t len);

/* The CXT or CXE line of a trace record (coex_policy_trace.h), as
 * tools/coex_replay.py reads it. A tick's line is up to about 600
 * characters. */
#define CXT_LINE_MAX 640u
size_t cxt_rec_text(const cxt_rec_t *r, char *buf, size_t len);

/* "t=<ms> k=v ..." of one sample; returns the length written. */
size_t cxp_fmt_sample(char *buf, size_t len, uint32_t now_ms, const coex_sample_t *s);
/* Parses what cxp_fmt_sample wrote (missing keys stay 0); false without t=. */
bool cxp_parse_sample(const char *line, uint32_t *now_ms, coex_sample_t *s);

#ifdef __cplusplus
}
#endif
