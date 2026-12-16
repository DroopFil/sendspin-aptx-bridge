/*
 * What coex_policy_radio.c uses of the closed libraries, read with nm and
 * objdump in the archives of the ESP-IDF commit of tools/ci/idf-version
 * (their SHA-256 in tools/ci/idf-libs.sha256). It holds for those archives
 * only: a build with other archives compiles coex_policy_radio_none.c
 * instead and never includes this file. Included by coex_policy_radio.c
 * and by the host build that links it against stub symbols.
 *
 * libcoexist.a, coexist_scheme.o:
 *   coex_schm_env (data, 0x40 octets): the scheme state. Octets 0-3 the
 *     pointer to the active table; 4 the phase index; 6, 8, 10 the status
 *     words of Wi-Fi, BLE and Bluetooth (16 bits); 12 the scheme interval
 *     (32 bits, the beacon interval in units of 100 us, so interval x
 *     share in percent is microseconds); 16 the lock's semaphore; 58 the
 *     flexible period. coex_schm_change_phase reads the table pointer at
 *     every phase change and arms the phase for period count x interval x
 *     first phase octet; coex_schm_process_restart calls it with the phase
 *     index set back to 0.
 *   coex_schm_lock / coex_schm_unlock: take and give the semaphore at
 *     octet 16 with an unbounded wait; the lock returns 0 on success and
 *     non-zero while the semaphore does not exist (the scheme not started).
 *     Task context only.
 *   coex_schm_curr_period_get: under the lock, octet 1 of the active
 *     table (1 when there is none). coex_schm_get_phase_by_idx(i): under
 *     the lock, a pointer to the four octets of phase i of the active table
 *     (NULL past the phase count or without a table).
 *   coex_schm_interval_get: under the lock, the interval at octet 12.
 *   coex_schm_flexible_period_get: octet 58, without the lock. Declared by
 *     ESP-IDF only with coexistence power management; present always.
 *   coex_schm_<name>: the tables, weak read-only objects, <phase count>
 *     <period count> and four octets per phase (coex_policy_tables.h).
 *     The streaming table for an associated station beside an A2DP stream
 *     is coex_schm_bt_a2dp_wifi_conn, 02 01 28 03 00 00 3c 00 00 04.
 * libcoexist.a, coexist_api.o:
 *   coex_version_get: the library's version string, "2.0.0".
 *
 * libpp.a, pm.o (station power management):
 *   g_pm_cfg (data, 0x38 octets), the configuration block: octet 24 the
 *     phase-end lead and sleep delay, 5000 us by default.
 *   g_pm (bss, 0x248 octets), the running state: pm_attach clears it and
 *     copies the block's octet 24 to 56 (running lead), sets 44 (beacon
 *     interval, us) and 11 (DTIM period), which pm_parse_beacon updates
 *     from the beacons. Octet 13: power management attached (pm_is_open).
 *     Word 48: the idle timer, which pm_update_params sets under
 *     coexistence without coexistence power management to the overall
 *     period (pm_coex_schm_overall_period_get: the larger of the active
 *     table's period count and the flexible period) times word 44. The
 *     running lead at 56 is what the phase-end timer and the sleep delay
 *     use; the library writes it only in pm_attach.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "coex_policy_tables.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *table;
    uint8_t phase_idx;
    uint8_t pad;
    uint16_t st_wifi;
    uint16_t st_ble;
    uint16_t st_bt;
    uint32_t interval;
    uint8_t rest[0x40 - 16];
} cxr_schm_env_t;

/* The layout on the target, where a pointer has four octets. The host
 * build (stub symbols, eight-octet pointers) shares the type, not the
 * offsets. */
#if UINTPTR_MAX == 0xffffffffu
_Static_assert(offsetof(cxr_schm_env_t, phase_idx) == 4, "scheme state layout");
_Static_assert(offsetof(cxr_schm_env_t, st_wifi) == 6, "scheme state layout");
_Static_assert(offsetof(cxr_schm_env_t, interval) == 12, "scheme state layout");
_Static_assert(sizeof(cxr_schm_env_t) == 0x40, "scheme state size");
#endif

extern volatile cxr_schm_env_t coex_schm_env;
int coex_schm_lock(void);
void coex_schm_unlock(void);
uint8_t coex_schm_curr_period_get(void);
void *coex_schm_get_phase_by_idx(int phase_idx);
uint32_t coex_schm_interval_get(void);
uint8_t coex_schm_flexible_period_get(void);
const char *coex_version_get(void);

#define CXR_TABLE_DECL(n) extern const uint8_t coex_schm_##n[];
CXR_LIB_TABLES(CXR_TABLE_DECL)
#undef CXR_TABLE_DECL

#define CXR_STREAM_TABLE coex_schm_bt_a2dp_wifi_conn

#define CXR_PM_SIZE      0x248u
#define CXR_PM_CFG_SIZE  0x38u
extern volatile uint8_t g_pm[];
extern volatile uint8_t g_pm_cfg[];

#define CXR_PM_DTIM      11u
#define CXR_PM_OPEN      13u
#define CXR_PM_BI        44u
#define CXR_PM_IDLE      48u
#define CXR_PM_LEAD      56u
#define CXR_CFG_LEAD     24u

/* Version string of libcoexist.a the layout above was read from; the
 * build passes the value of tools/ci/idf-libs.sha256. */
#ifndef COEX_POLICY_LIB_VERSION
#define COEX_POLICY_LIB_VERSION ""
#endif

#ifdef __cplusplus
}
#endif
