/*
 * Settings and counters of the clock gate and slew (ss_clock_gate.cpp,
 * SENDSPIN_PLAYER_CLOCK_GATE), for the console.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ss_clock_gate.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    ss_clock_gate_cfg_t gate;
    int32_t slew_us_per_s; /* 0: playback sees the filter's offset as it is */
    int32_t slew_pass_us;  /* a change beyond this is taken at once */
} ss_clock_gate_settings_t;

typedef struct {
    uint32_t passed;        /* measurements passed as they were */
    uint32_t weighted;      /* passed with their error scaled up */
    uint32_t rejected;      /* kept out of the filter */
    uint32_t taken_at_once; /* offset changes beyond the pass-through bound */
    uint32_t restarted;     /* filter started again from a far better measurement while young */
    int64_t slew_max_us;    /* largest gap between the offset seen and the filter's */
} ss_clock_gate_counters_t;

/* Gate and slew switched on or off, until the next reboot; off: the
 * library's own clock handling (CONFIG_SENDSPIN_PLAYER_CLOCK_GATE_START_ON
 * gives the state at start). */
void ss_clock_gate_set_active(bool on);
bool ss_clock_gate_active(void);

/* Until the next reboot; false (nothing changed) when out of range. */
bool ss_clock_gate_set(const ss_clock_gate_settings_t *s);
void ss_clock_gate_get(ss_clock_gate_settings_t *s, ss_clock_gate_counters_t *n);

/* Measurements the time filter took since boot (gate on or off; those held
 * by the time window or rejected by the gate not counted). */
uint32_t ss_clock_gate_fed(void);

#ifdef __cplusplus
}
#endif
