/*
 * Radio part of the coexistence policy: the only interface through which the policy touches the closed
 * coexistence and Wi-Fi libraries. Two implementations:
 *
 *   coex_policy_radio.c       the own scheme table, the guarded lead write,
 *                             the association read-out, the receive tap and
 *                             the scheme-restart hook, behind the guards
 *                             described in that file; compiled only when the build-time
 *                             identity check of the archives passed and
 *                             CONFIG_BRIDGE_COEX_POLICY_TABLE is set
 *   coex_policy_radio_none.c  the same calls without any reference to the
 *                             libraries: every installation is refused,
 *                             every counter stays zero
 *
 * Threads: every call below is made from the policy's own task, except the
 * link-time wrappers, which run in their callers' contexts and only count,
 * time-stamp and re-install the own table.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "coex_policy_logic.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Presence ----------------------------------------------------------- */

/* False in coex_policy_radio_none.c. */
bool cxr_present(void);
/* Why the radio part is absent: "libs" (the closed archives are not the
 * verified ones, tools/ci/idf-libs.sha256), "config" (the table part is
 * configured out); NULL when present. */
const char *cxr_absent_reason(void);

/* Idempotent; before it the wrappers pass every call on and count. */
void cxr_init(void);

/* Parts disabled for this boot (CXP_DIS_*), by a failed check here or by
 * the caller (cxr_disable). */
uint8_t cxr_disabled(void);
void cxr_disable(uint8_t dis);

/* --- Start-up self-check --------------------------------------------------- */

/*
 * Table part, when the component starts. False while the scheme has no
 * table in force yet (coexistence not started): call again later. A failed
 * check disables what res->disable names. stock_out receives the image of
 * the library's streaming table as read (may be NULL).
 */
bool cxr_selfcheck_table(cxp_check_result_t *res, uint8_t stock_out[CXP_IMAGE_LEN]);

/* Wi-Fi part, at the first association once the station has an address. */
void cxr_selfcheck_wifi(cxp_check_result_t *res);

/* Marks the association: the hook check counts from here. */
void cxr_assoc_mark(void);
/* Hooks, some seconds after cxr_assoc_mark(). have_address: the station
 * obtained an address meanwhile, so the interface has received frames. */
void cxr_selfcheck_hooks(bool have_address, cxp_check_result_t *res);

/* Beacon interval (from the scheme's interval) and DTIM period (from the
 * Wi-Fi library's running state; 0 when that read-out is disabled) of the
 * association in force. bi_us 0: not known. */
void cxr_read_assoc(uint32_t *bi_us, uint8_t *dtim);

/* Shares of the library's streaming table as read at the self-check. */
void cxr_stock_shares(uint8_t *wifi_pct, uint8_t *bt_pct);

/* --- Installation and removal ----------------------------------------------- */

typedef enum {
    CXR_OK = 0,
    CXR_E_ABSENT,       /* no radio part, or the own table is disabled */
    CXR_E_ARG,          /* no table image for (n, pct) */
    CXR_E_BUSY,         /* the library has another table in force (paging, inquiry): not installed, try later */
    CXR_E_LOCK,         /* the scheme lock was not obtained: not installed */
    CXR_E_READBACK,     /* the getters did not report the image: library table back, own table off for the boot */
} cxr_err_t;

const char *cxr_err_name(cxr_err_t e);

/*
 * Installs the own table (n, pct), or changes the one in force: the image
 * is built in the spare one of two internal-RAM buffers, the pointer is
 * swapped under the library's scheme lock only if it shows the library's
 * streaming table or the other own buffer, and read back through the
 * library's getters. With lead_us non-zero and the lead part enabled, the
 * running phase-end lead is then shortened to lead_us after its guards
 * (*lead_applied tells; a failed lead write leaves the table in force and
 * disables only the lead part for the boot).
 */
cxr_err_t cxr_install(uint8_t n, uint8_t pct, uint16_t lead_us, bool *lead_applied);

/* As cxr_install(), for a change of share alone within the period in
 * force: the distances between Wi-Fi windows the behaviour check reads are
 * kept, since the period, and with it their spacing, stays. */
cxr_err_t cxr_install_share(uint8_t n, uint8_t pct, uint16_t lead_us, bool *lead_applied);

/* The library's streaming table back and the lead restored if it still
 * holds the value written. Safe in every state; first on every exit path. */
void cxr_remove(void);

/* --- Watch and behaviour ---------------------------------------------------- */

/* What the pointer shows now. */
cxp_ptr_t cxr_pointer(void);
/* Puts the own table in again if the library has its streaming table in
 * force while an own table is wanted (the watch's REINSTALL). */
void cxr_reinstall(void);

/* Distances of the scheme restarts since the last installation, oldest
 * first; the latest `max` (at most CXP_BEHAV_DIST_MAX) of them. Returns
 * the count. */
unsigned cxr_restart_dists(uint32_t *out, unsigned max);

/* --- Counters ------------------------------------------------------------ */

typedef struct {
    bool tap_registered;        /* the receive tap sits in front of the station's callback */
    uint32_t restarts;          /* scheme restarts */
    uint64_t dist_sum_us;       /* summed distance of consecutive restarts */
    uint32_t dist_n;
    uint32_t rx_frames;         /* frames the tap saw */
    uint32_t rx_windows, rx_sat;
    uint32_t burst_n, burst_first_us, burst_frames, burst_us;
    uint32_t rx_octets;         /* TCP payload of the Sendspin connection */
    uint32_t tcp_repairs;       /* its retransmissions and holes */
    uint32_t installs;          /* swaps by cxr_install */
    uint32_t reinstalls;        /* swaps by the wrappers and cxr_reinstall */
    uint32_t lead_us;           /* running phase-end lead (0: not read) */
    bool lead_written;
} cxr_counters_t;

/* Once per second from the policy's task: closes the receive window the
 * scheme has moved past and updates the saturation threshold from the
 * table and lead in force. */
void cxr_tick(void);
void cxr_counters(cxr_counters_t *out);
/* The radio part of the once-per-second sample: rx_windows, rx_sat,
 * rx_octets, tcp_repairs, the burst sums, restarts, lib_other_table. */
void cxr_fill_sample(coex_sample_t *s);

/* --- Observer ---------------------------------------------------------------- */

/*
 * The diag build sees the wrapped calls through these instead of wrapping
 * the same functions itself. restart runs where the library restarts the
 * scheme (Wi-Fi task, IRAM code path): the callback must be in IRAM and
 * only count. status runs after each status-bit call in task context;
 * rx_frame for every frame the station receives, in the Wi-Fi task.
 */
typedef struct {
    void (*status)(uint32_t type, uint32_t bits, bool set, void *ctx);
    void (*restart)(void *ctx);
    void (*rx_frame)(const void *buf, uint16_t len, void *ctx);
    void *ctx;
} cxr_observer_t;

void cxr_set_observer(const cxr_observer_t *obs);

/* --- Test switch (CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS) --------------------- */

/* Each value makes one guard see a failing reading, so that a board test
 * can show that every failure path ends on the library's table. */
typedef enum {
    CXR_FORCE_NONE = 0,
    CXR_FORCE_VERSION,          /* table self-check: version string */
    CXR_FORCE_IMAGE,            /* table self-check: streaming table image */
    CXR_FORCE_POINTER,          /* table self-check: pointer not a library table */
    CXR_FORCE_GETTERS,          /* table self-check: getters disagree */
    CXR_FORCE_INTERVAL,         /* Wi-Fi self-check: scheme interval against the beacon interval */
    CXR_FORCE_PM,               /* Wi-Fi self-check: power management not attached */
    CXR_FORCE_IDLE,             /* Wi-Fi self-check: idle timer */
    CXR_FORCE_LEAD_DEFAULT,     /* Wi-Fi self-check and lead write: lead not the default */
    CXR_FORCE_DTIM,             /* Wi-Fi self-check: DTIM period */
    CXR_FORCE_HOOK_RESTART,     /* hook check: no restarts counted */
    CXR_FORCE_HOOK_RX,          /* hook check: no frames counted */
    CXR_FORCE_READBACK,         /* installation: read-back differs */
    CXR_FORCE_BEHAVIOUR,        /* behaviour: restart distances doubled */
    CXR_FORCE_WATCH,            /* watch: the pointer reported as unknown */
    CXR_FORCE_COUNT,
} cxr_force_t;

const char *cxr_force_name(cxr_force_t f);
/* Sets (on) or clears one forced failure; false when the build has no test
 * switch. CXR_FORCE_NONE with on == false clears all. */
bool cxr_test_force(cxr_force_t f, bool on);

/* The audio connection's peer for the receive tap (cxp_tcp_want): IPv4
 * address in network order as on the wire, port in host order; port 0:
 * none known. */
void cxr_audio_peer(uint32_t addr, uint16_t port);

#ifdef __cplusplus
}
#endif
