/*
 * Radio part of the coexistence policy: the one file that names symbols of
 * the closed libraries. What it
 * relies on in them, and where that was read, is in coex_policy_libs.h.
 * The build compiles this file only when the archives in use are the ones
 * tools/ci/idf-libs.sha256 records (CMakeLists.txt), and the guards below
 * judge, at run time, whether the layout still behaves as read:
 *
 *   - start-up self-check: the table part when the policy starts,
 *     the Wi-Fi part at the first association, the hooks some seconds
 *     after it; a failed check disables the part it concerns for the boot;
 *   - every installation: the image in the spare one of two buffers
 *     in internal RAM, the pointer swapped under the library's scheme lock
 *     only away from the library's streaming table or the other own
 *     buffer, and read back through the library's getters;
 *   - the lead write only while an own table is in force, after checking
 *     that power management is attached and that the configured and the
 *     running lead hold the library's default; read back; restored on
 *     removal only if the running value is still the one written;
 *   - the behaviour check and the watch are judged by pure functions of
 *     coex_policy_check.c from what this file reports.
 *
 * Link-time wrappers (-Wl,--wrap, CMakeLists.txt) of functions called from
 * ESP-IDF's open sources, so a wrapper sees every call:
 *   coex_schm_status_bit_set / _clear   callers: esp_wifi/esp32/esp_adapter.c,
 *       bt/controller/esp32/bt.c and the library's coexist_api.o; task
 *       context (the library takes a semaphore). After the real call the
 *       library may have put its streaming table back: the own table goes
 *       in again.
 *   coex_schm_process_restart           caller: esp_adapter.c, from the
 *       Wi-Fi library at every beacon time it handles (the start of a
 *       Wi-Fi window); IRAM code path. Time stamp and count only.
 *   esp_wifi_internal_reg_rxcb          caller: esp_wifi/src/wifi_netif.c;
 *       the receive tap goes in front of the station's callback.
 */

#include <string.h>

#include "esp_attr.h"
#include "esp_err.h"
#include "esp_private/wifi.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "coex_policy_libs.h"
#include "coex_policy_radio.h"
#if CONFIG_BRIDGE_COEX_POLICY_TICKTOCK
#include "coex_policy_tt.h"
#endif

/* Sendspin's WebSocket server port (SendspinClientConfig::DEFAULT_SERVER_PORT):
 * the TCP connection that carries the audio and the time-sync messages. */
#define CXR_SENDSPIN_PORT 8928u

/* How often a read-back is repeated when the library changed the table
 * between the getters. */
#define CXR_READBACK_TRIES 3

#if CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS
static volatile uint32_t s_force;
#define FORCED(f) ((s_force >> (f)) & 1u)
#else
#define FORCED(f) 0u
#endif

/* --- State ---------------------------------------------------------------------- */

/* Two own table buffers in internal RAM: the library may read the table
 * from contexts in which flash and external RAM are not accessible. */
static DRAM_ATTR uint8_t s_buf[2][16] __attribute__((aligned(4)));
/* The own buffer to keep in force; NULL while the library's table is to be
 * in force. Written under the scheme lock, read by the wrappers under it. */
static DRAM_ATTR const uint8_t *volatile s_target;
static uint8_t s_stock[CXP_IMAGE_LEN];
static bool s_table_checked;
static volatile uint8_t s_disabled;
static bool s_inited;
static uint32_t s_installs;
static DRAM_ATTR volatile uint32_t s_reinstalls;

/* Lead. s_lead_want: the value the installation in force asked for (0:
 * none); written only while the own table is in force (cxr_tick). */
static bool s_lead_written;
static uint32_t s_lead_val, s_lead_old;
static uint32_t s_lead_want;
static portMUX_TYPE s_lead_mux = portMUX_INITIALIZER_UNLOCKED;
static void lead_restore(void);

/* Observer (diag build). */
static DRAM_ATTR cxr_observer_t s_obs;
static DRAM_ATTR volatile bool s_obs_on;

static bool is_own(const uint8_t *t)
{
    return t == s_buf[0] || t == s_buf[1];
}

static const uint8_t *const s_lib_tables[] = {
#define CXR_TABLE_ADDR(n) coex_schm_##n,
    CXR_LIB_TABLES(CXR_TABLE_ADDR)
#undef CXR_TABLE_ADDR
};

static bool is_lib_table(const uint8_t *t)
{
    for (size_t i = 0; i < sizeof(s_lib_tables) / sizeof(s_lib_tables[0]); i++) {
        if (s_lib_tables[i] == t) {
            return true;
        }
    }
    return false;
}

/* The scheme lock is a counting semaphore and so has no priority
 * inheritance. The library takes it from the esp_timer task at every phase
 * change and from the Wi-Fi task at every beacon; apart from the policy only
 * tasks of high priority take it. The policy's own task runs low: preempted while it
 * holds the lock, it would make those tasks wait until it is scheduled
 * again, which delays the phase change and every esp_timer callback of the
 * system. So the policy's task takes the lock, also inside the library's
 * getters, only at the highest priority, and drops back after it. Not used
 * on the wrappers' path: their callers already run high. */
#define CXR_LOCK_PRIO ((UBaseType_t)(configMAX_PRIORITIES - 1))

static UBaseType_t boost(void)
{
    UBaseType_t p = uxTaskPriorityGet(NULL);
    if (p < CXR_LOCK_PRIO) {
        vTaskPrioritySet(NULL, CXR_LOCK_PRIO);
    }
    return p;
}

static void unboost(UBaseType_t p)
{
    if (p < CXR_LOCK_PRIO) {
        vTaskPrioritySet(NULL, p);
    }
}

static uint32_t rd32(volatile uint8_t *base, unsigned off)
{
    return *(volatile uint32_t *)(base + off);
}

static void wr32(volatile uint8_t *base, unsigned off, uint32_t v)
{
    *(volatile uint32_t *)(base + off) = v;
}

/* --- Presence ----------------------------------------------------------------------- */

bool cxr_present(void)
{
    return true;
}

const char *cxr_absent_reason(void)
{
    return NULL;
}

void cxr_init(void)
{
    s_inited = true;
}

uint8_t cxr_disabled(void)
{
    return s_disabled;
}

void cxr_disable(uint8_t dis)
{
    if (dis & CXP_DIS_TABLE) {
        cxr_remove();
    } else if (dis & CXP_DIS_LEAD) {
        /* The lead goes back with the table only when the table goes; a
         * disabled lead part is put back now. */
        s_lead_want = 0;
        lead_restore();
    }
    s_disabled |= dis;
}

/* --- Scheme restarts ---------------------------------------------------------------- */

extern int __real_coex_schm_process_restart(void);

static DRAM_ATTR portMUX_TYPE s_rst_mux = portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR int64_t s_rst_t;
static DRAM_ATTR uint32_t s_rst_seq;
static DRAM_ATTR uint64_t s_rst_dist_sum;
static DRAM_ATTR uint32_t s_rst_dist_n;
/* Distances since the last installation, oldest first, the latest kept. */
static DRAM_ATTR uint32_t s_dist[CXP_BEHAV_DIST_MAX];
static DRAM_ATTR uint32_t s_dist_n;
static uint32_t s_mark_rst, s_mark_rx;

int IRAM_ATTR __wrap_coex_schm_process_restart(void)
{
    int r = __real_coex_schm_process_restart();
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_SAFE(&s_rst_mux);
    if (s_rst_seq != 0) {
        int64_t d = now - s_rst_t;
        uint32_t du = d <= 0 ? 0u : d > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)d;
        s_rst_dist_sum += du;
        s_rst_dist_n++;
        s_dist[s_dist_n % CXP_BEHAV_DIST_MAX] = du;
        s_dist_n++;
    }
    s_rst_t = now;
    s_rst_seq++;
    portEXIT_CRITICAL_SAFE(&s_rst_mux);
    if (s_obs_on && s_obs.restart != NULL) {
        s_obs.restart(s_obs.ctx);
    }
    return r;
}

int64_t IRAM_ATTR cxr_last_restart_us(void)
{
    return s_rst_t; /* one 64-bit read; a torn value only misplaces one sample */
}

/* Restart count and time since the last restart; false before the first. */
static bool rst_now(uint32_t *seq, uint32_t *since_us)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_rst_mux);
    uint32_t q = s_rst_seq;
    int64_t t = s_rst_t;
    portEXIT_CRITICAL(&s_rst_mux);
    *seq = q;
    int64_t d = now - t;
    *since_us = d < 0 ? 0u : d > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)d;
    return q != 0;
}

static void dist_reset(void)
{
    portENTER_CRITICAL(&s_rst_mux);
    s_dist_n = 0;
    portEXIT_CRITICAL(&s_rst_mux);
}

unsigned cxr_restart_dists(uint32_t *out, unsigned max)
{
    uint32_t tmp[CXP_BEHAV_DIST_MAX];
    portENTER_CRITICAL(&s_rst_mux);
    uint32_t n = s_dist_n;
    memcpy(tmp, s_dist, sizeof(tmp));
    portEXIT_CRITICAL(&s_rst_mux);
    unsigned have = n < CXP_BEHAV_DIST_MAX ? (unsigned)n : CXP_BEHAV_DIST_MAX;
    unsigned take = have < max ? have : max;
    /* The last `take` distances, oldest first. */
    for (unsigned i = 0; i < take; i++) {
        uint32_t idx = (n - take + i) % CXP_BEHAV_DIST_MAX;
        out[i] = tmp[idx] * (FORCED(CXR_FORCE_BEHAVIOUR) ? 2u : 1u);
    }
    return take;
}

/* --- Table in force ------------------------------------------------------------------- */

/* Puts the own table in if the library has its streaming table in force.
 * Task context; takes the scheme lock. */
static void reinstall(void)
{
    if (s_target == NULL || coex_schm_lock() != 0) {
        return;
    }
    const uint8_t *t = s_target;
    if (t != NULL && coex_schm_env.table == CXR_STREAM_TABLE) {
        coex_schm_env.table = t;
        s_reinstalls++;
    }
    coex_schm_unlock();
}

void cxr_reinstall(void)
{
    UBaseType_t p = boost();
    reinstall();
    unboost(p);
}

extern void __real_coex_schm_status_bit_set(uint32_t type, uint32_t status);
extern void __real_coex_schm_status_bit_clear(uint32_t type, uint32_t status);

static void after_status(uint32_t type, uint32_t status, bool set)
{
    reinstall();
    if (s_obs_on && s_obs.status != NULL) {
        s_obs.status(type, status, set, s_obs.ctx);
    }
}

void __wrap_coex_schm_status_bit_set(uint32_t type, uint32_t status)
{
    __real_coex_schm_status_bit_set(type, status);
    after_status(type, status, true);
}

void __wrap_coex_schm_status_bit_clear(uint32_t type, uint32_t status)
{
    __real_coex_schm_status_bit_clear(type, status);
    after_status(type, status, false);
}

cxp_ptr_t cxr_pointer(void)
{
    const uint8_t *t = coex_schm_env.table;
    const uint8_t *own = s_target;
    if (FORCED(CXR_FORCE_WATCH)) {
        return CXP_PTR_UNKNOWN;
    }
    if (t == NULL) {
        return CXP_PTR_NONE;
    }
    if (t == CXR_STREAM_TABLE) {
        return CXP_PTR_LIB_STREAM;
    }
    if (own != NULL && t == own) {
        return CXP_PTR_OWN;
    }
    if (is_own(t)) {
        return CXP_PTR_OWN_SPARE;
    }
    return is_lib_table(t) ? CXP_PTR_LIB_OTHER : CXP_PTR_UNKNOWN;
}

/* --- Self-check -------------------------------------------------------------------------- */

bool cxr_selfcheck_table(cxp_check_result_t *res, uint8_t stock_out[CXP_IMAGE_LEN])
{
    cxp_check_table_t r;
    memset(&r, 0, sizeof(r));
    const uint8_t *ptr = NULL;
    UBaseType_t prio = boost();
    for (int i = 0; i < CXR_READBACK_TRIES; i++) {
        ptr = coex_schm_env.table;
        if (ptr == NULL) {
            unboost(prio);
            return false;
        }
        r.getter_period = coex_schm_curr_period_get();
        const uint8_t *p0 = coex_schm_get_phase_by_idx(0);
        if (p0 != NULL) {
            memcpy(r.getter_phase0, p0, 4);
        } else {
            memset(r.getter_phase0, 0, 4);
        }
        if (coex_schm_env.table == ptr) {
            break;
        }
    }
    unboost(prio);
    const char *v = coex_version_get();
    r.version_matches = v != NULL && strcmp(v, COEX_POLICY_LIB_VERSION) == 0 && !FORCED(CXR_FORCE_VERSION);
    memcpy(r.stock, CXR_STREAM_TABLE, CXP_IMAGE_LEN);
    if (FORCED(CXR_FORCE_IMAGE)) {
        r.stock[2] ^= 0x01u;
    }
    r.pointer_is_library_table = is_lib_table(ptr) && !FORCED(CXR_FORCE_POINTER);
    r.pointer_image = ptr;
    if (FORCED(CXR_FORCE_GETTERS)) {
        r.getter_period++;
    }
    *res = cxp_check_table(&r);
    if (res->failed == CXP_CHK_OK) {
        memcpy(s_stock, r.stock, CXP_IMAGE_LEN);
        s_table_checked = true;
    }
    if (stock_out != NULL) {
        memcpy(stock_out, r.stock, CXP_IMAGE_LEN);
    }
    if (res->disable != 0) {
        cxr_disable(res->disable);
    }
    return true;
}

void cxr_selfcheck_wifi(cxp_check_result_t *res)
{
    cxp_check_wifi_t r;
    memset(&r, 0, sizeof(r));
    UBaseType_t prio = boost();
    r.schm_interval = coex_schm_interval_get();
    r.bi_us = rd32(g_pm, CXR_PM_BI);
    r.pm_attached = g_pm[CXR_PM_OPEN] != 0 && !FORCED(CXR_FORCE_PM);
    r.idle_timer_us = rd32(g_pm, CXR_PM_IDLE);
    uint8_t per = coex_schm_curr_period_get();
    uint8_t flex = coex_schm_flexible_period_get();
    unboost(prio);
    r.overall_period = per > flex ? per : flex;
    r.lead_cfg_us = rd32(g_pm_cfg, CXR_CFG_LEAD);
    r.lead_run_us = rd32(g_pm, CXR_PM_LEAD);
    if (s_lead_written && r.lead_run_us == s_lead_val) {
        /* Our own write: the library's value is the one it replaced. */
        r.lead_run_us = s_lead_old;
    }
    r.dtim = g_pm[CXR_PM_DTIM];
    if (FORCED(CXR_FORCE_INTERVAL)) {
        r.bi_us += 1024u;
    }
    if (FORCED(CXR_FORCE_IDLE)) {
        r.idle_timer_us += 1u;
    }
    if (FORCED(CXR_FORCE_LEAD_DEFAULT)) {
        r.lead_cfg_us += 1u;
    }
    if (FORCED(CXR_FORCE_DTIM)) {
        r.dtim = 0;
    }
    *res = cxp_check_wifi(&r);
    if (res->disable != 0) {
        cxr_disable(res->disable);
    }
}

/* --- Receive tap ------------------------------------------------------------------------- */

extern esp_err_t __real_esp_wifi_internal_reg_rxcb(wifi_interface_t ifx, wifi_rxcb_t fn);

static volatile wifi_rxcb_t s_sta_rx;
static volatile bool s_tap_registered;
static portMUX_TYPE s_wx_mux = portMUX_INITIALIZER_UNLOCKED;
static cxp_tap_win_t s_win;
static cxp_tap_cnt_t s_tap;
static uint32_t s_rx_frames;
static volatile uint32_t s_sat_from_us = UINT32_MAX;
static cxp_tcp_flow_t s_flow;
static cxp_tcp_cnt_t s_tcp;

void cxr_audio_peer(uint32_t addr, uint16_t port)
{
    portENTER_CRITICAL(&s_wx_mux);
    cxp_tcp_want(&s_flow, addr, port);
    portEXIT_CRITICAL(&s_wx_mux);
}

static void frame_seen(const void *buffer, uint16_t len)
{
    uint32_t seq, since;
    bool have = rst_now(&seq, &since);
    cxp_tcp_seg_t seg;
    bool parsed = cxp_tcp_parse_eth(buffer, len, &seg);
    bool tcp = parsed && seg.dport == CXR_SENDSPIN_PORT;
    portENTER_CRITICAL(&s_wx_mux);
    s_rx_frames++;
    if (have) {
        cxp_tap_frame(&s_win, &s_tap, seq, since, s_sat_from_us);
    }
    if (tcp) {
        cxp_tcp_rx(&s_flow, &s_tcp, &seg);
    }
    portEXIT_CRITICAL(&s_wx_mux);
}

/* The station's receive callback, in the Wi-Fi task. */
static esp_err_t sta_rx(void *buffer, uint16_t len, void *eb)
{
    frame_seen(buffer, len);
    if (s_obs_on && s_obs.rx_frame != NULL) {
        s_obs.rx_frame(buffer, len, s_obs.ctx);
    }
    wifi_rxcb_t fn = s_sta_rx;
    if (fn == NULL) {
        esp_wifi_internal_free_rx_buffer(eb);
        return ESP_OK;
    }
    return fn(buffer, len, eb);
}

esp_err_t __wrap_esp_wifi_internal_reg_rxcb(wifi_interface_t ifx, wifi_rxcb_t fn)
{
    if (ifx == WIFI_IF_STA) {
        s_sta_rx = fn;
        s_tap_registered = fn != NULL;
        return __real_esp_wifi_internal_reg_rxcb(ifx, fn != NULL ? sta_rx : NULL);
    }
    return __real_esp_wifi_internal_reg_rxcb(ifx, fn);
}

void cxr_assoc_mark(void)
{
    uint32_t seq, since;
    rst_now(&seq, &since);
    s_mark_rst = seq;
    portENTER_CRITICAL(&s_wx_mux);
    s_mark_rx = s_rx_frames;
    portEXIT_CRITICAL(&s_wx_mux);
}

void cxr_selfcheck_hooks(bool have_address, cxp_check_result_t *res)
{
    uint32_t seq, since;
    rst_now(&seq, &since);
    portENTER_CRITICAL(&s_wx_mux);
    uint32_t rx = s_rx_frames - s_mark_rx;
    portEXIT_CRITICAL(&s_wx_mux);
    cxp_check_hooks_t r = {
        .restarts_since_assoc = FORCED(CXR_FORCE_HOOK_RESTART) ? 0u : seq - s_mark_rst,
        .rx_frames_tap = s_tap_registered && !FORCED(CXR_FORCE_HOOK_RX) ? rx : 0u,
        /* An address was obtained by frames the interface received. */
        .rx_frames_if = have_address ? 1u : 0u,
    };
    *res = cxp_check_hooks(&r);
    if (res->disable != 0) {
        cxr_disable(res->disable);
    }
}

void cxr_read_assoc(uint32_t *bi_us, uint8_t *dtim)
{
    UBaseType_t prio = boost();
    *bi_us = coex_schm_interval_get() * 100u;
    unboost(prio);
    uint8_t d = 0;
    if (!(s_disabled & CXP_DIS_DTIM)) {
        d = g_pm[CXR_PM_DTIM];
        if (d < 1 || d > 10) {
            d = 0;
        }
    }
    *dtim = d;
}

void cxr_stock_shares(uint8_t *wifi_pct, uint8_t *bt_pct)
{
    *wifi_pct = s_table_checked ? s_stock[2] : 0;
    *bt_pct = s_table_checked ? s_stock[6] : 0;
}

/* --- Lead ------------------------------------------------------------------------------ */

/* Shortens the running lead to `value`. Allowed only while power
 * management is attached and the configured lead is the library's default;
 * the running value must be that default or the value written before. */
static bool lead_write(uint32_t value)
{
    if (g_pm[CXR_PM_OPEN] == 0 || rd32(g_pm_cfg, CXR_CFG_LEAD) != CXP_LEAD_LIB_US ||
        FORCED(CXR_FORCE_LEAD_DEFAULT)) {
        return false;
    }
    bool ok;
    portENTER_CRITICAL(&s_lead_mux);
    uint32_t cur = rd32(g_pm, CXR_PM_LEAD);
    ok = cur == CXP_LEAD_LIB_US || (s_lead_written && cur == s_lead_val);
    if (ok) {
        if (!s_lead_written) {
            s_lead_old = cur;
        }
        wr32(g_pm, CXR_PM_LEAD, value);
        ok = rd32(g_pm, CXR_PM_LEAD) == value;
        s_lead_written = true;
        s_lead_val = value;
    }
    portEXIT_CRITICAL(&s_lead_mux);
    return ok;
}

static void lead_restore(void)
{
    portENTER_CRITICAL(&s_lead_mux);
    if (s_lead_written && rd32(g_pm, CXR_PM_LEAD) == s_lead_val) {
        wr32(g_pm, CXR_PM_LEAD, s_lead_old);
    }
    s_lead_written = false;
    portEXIT_CRITICAL(&s_lead_mux);
}

/* --- Installation and removal ------------------------------------------------------------- */

const char *cxr_err_name(cxr_err_t e)
{
    switch (e) {
    case CXR_OK: return "ok";
    case CXR_E_ABSENT: return "absent";
    case CXR_E_ARG: return "arg";
    case CXR_E_BUSY: return "busy";
    case CXR_E_LOCK: return "lock";
    case CXR_E_READBACK: return "readback";
    }
    return "?";
}

/* The library's streaming table back if the pointer shows an own buffer;
 * the target cleared first so no wrapper installs it again. */
static void swap_back(void)
{
    s_target = NULL;
    UBaseType_t prio = boost();
    if (coex_schm_lock() != 0) {
        /* No lock without the scheme's semaphore: the scheme is not running
         * and no own table can be in force. */
        unboost(prio);
        return;
    }
    if (is_own(coex_schm_env.table)) {
        coex_schm_env.table = CXR_STREAM_TABLE;
    }
    coex_schm_unlock();
    unboost(prio);
}

void cxr_remove(void)
{
    swap_back();
    s_lead_want = 0;
    lead_restore();
}

static cxr_err_t install(uint8_t n, uint8_t pct, uint16_t lead_us, bool keep_dists, bool *lead_applied)
{
    if (lead_applied != NULL) {
        *lead_applied = false;
    }
    if (!s_inited || !s_table_checked || (s_disabled & CXP_DIS_TABLE)) {
        return CXR_E_ABSENT;
    }
    const uint8_t *cur_own = s_target;
    uint8_t *img = (cur_own == s_buf[0]) ? s_buf[1] : s_buf[0];
    if (!cxp_table_image(s_stock, n, pct, img)) {
        return CXR_E_ARG;
    }
    UBaseType_t prio = boost();
    if (coex_schm_lock() != 0) {
        unboost(prio);
        return CXR_E_LOCK;
    }
    const uint8_t *t = coex_schm_env.table;
    bool swap = t == CXR_STREAM_TABLE || (cur_own != NULL && t == cur_own);
    if (swap) {
        coex_schm_env.table = img;
        s_target = img;
        s_installs++;
    }
    coex_schm_unlock();
    if (!swap) {
        unboost(prio);
        /* The library has another table in force. Nothing of an earlier
         * own table may come back while this installation waits: with the
         * target left set, the wrappers would put the earlier buffer in
         * again as soon as the library returns to its streaming table,
         * and the watch would see an own table where none is expected. */
        cxr_remove();
        return CXR_E_BUSY;
    }
    if (!keep_dists) {
        dist_reset();
    }

    /* Read-back through the library's getters; they take the lock, so the
     * pointer is compared again after them. */
    bool ours = false, match = false;
    for (int i = 0; i < CXR_READBACK_TRIES && !ours; i++) {
        uint8_t per = coex_schm_curr_period_get();
        const uint8_t *p0 = coex_schm_get_phase_by_idx(0);
        ours = coex_schm_env.table == img;
        if (FORCED(CXR_FORCE_READBACK)) {
            per++;
        }
        match = p0 != NULL && per == img[1] && memcmp(p0, img + 2, 4) == 0;
    }
    unboost(prio);
    if (!ours) {
        /* The library selected another table meanwhile: not installed. */
        cxr_remove();
        return CXR_E_BUSY;
    }
    if (!match) {
        cxr_remove();
        s_disabled |= CXP_DIS_TABLE;
        return CXR_E_READBACK;
    }

    s_lead_want = 0;
    if (lead_us != 0 && !(s_disabled & CXP_DIS_LEAD)) {
        if (lead_write(lead_us)) {
            s_lead_want = lead_us;
            if (lead_applied != NULL) {
                *lead_applied = true;
            }
        } else {
            lead_restore();
            s_disabled |= CXP_DIS_LEAD;
        }
    } else if (s_lead_written) {
        lead_restore();
    }
    return CXR_OK;
}

cxr_err_t cxr_install(uint8_t n, uint8_t pct, uint16_t lead_us, bool *lead_applied)
{
    return install(n, pct, lead_us, false, lead_applied);
}

cxr_err_t cxr_install_share(uint8_t n, uint8_t pct, uint16_t lead_us, bool *lead_applied)
{
    return install(n, pct, lead_us, s_target != NULL && s_target[1] == n, lead_applied);
}

/* --- Counters --------------------------------------------------------------------------- */

/* The shortened lead belongs to the own table: while the library has
 * another table in force (a scan, a connection, paging) the station runs
 * with the library's lead, and the shortened one comes back with the own
 * table. */
static void lead_follow(const uint8_t *t)
{
    if (s_lead_want == 0) {
        return;
    }
    bool own = t != NULL && t == s_target;
    if (!own) {
        if (s_lead_written) {
            lead_restore();
        }
    } else if (!s_lead_written && !(s_disabled & CXP_DIS_LEAD)) {
        if (!lead_write(s_lead_want)) {
            lead_restore();
            s_disabled |= CXP_DIS_LEAD;
            s_lead_want = 0;
        }
    }
}

void cxr_tick(void)
{
    /* Saturation threshold: the station's phase-end timer, lead before the
     * end of the Wi-Fi phase of the table in force, minus the margin. */
    const uint8_t *t = coex_schm_env.table;
    lead_follow(t);
    uint32_t from = UINT32_MAX;
    if (t != NULL && (t == CXR_STREAM_TABLE || is_own(t))) {
        uint64_t end = (uint64_t)t[1] * coex_schm_env.interval * t[2];
        uint32_t lead = s_lead_written ? s_lead_val : CXP_LEAD_LIB_US;
        from = end > (uint64_t)lead + CXP_SAT_MARGIN_US ? (uint32_t)(end - lead - CXP_SAT_MARGIN_US) : 0u;
    }
    s_sat_from_us = from;
#if CONFIG_BRIDGE_COEX_POLICY_TICKTOCK
    {
        /* The Wi-Fi window and the period of an own table in force, for
         * tick-tock's phase (both 0 on any other table). */
        uint32_t wend = 0, own_end = 0, own_period = 0;
        if (t != NULL && (t == CXR_STREAM_TABLE || is_own(t))) {
            uint64_t e = (uint64_t)t[1] * coex_schm_env.interval * t[2];
            wend = e > UINT32_MAX ? UINT32_MAX : (uint32_t)e;
            if (is_own(t)) {
                uint64_t per = (uint64_t)t[1] * coex_schm_env.interval * 100u;
                own_end = wend;
                own_period = per > UINT32_MAX ? 0u : (uint32_t)per;
            }
        }
        ctt_window(own_end, own_period);
    }
#endif
    uint32_t seq, since;
    if (!rst_now(&seq, &since)) {
        return;
    }
    portENTER_CRITICAL(&s_wx_mux);
    cxp_tap_flush(&s_win, &s_tap, seq, from);
    portEXIT_CRITICAL(&s_wx_mux);
}

void cxr_counters(cxr_counters_t *o)
{
    memset(o, 0, sizeof(*o));
    o->tap_registered = s_tap_registered;
    portENTER_CRITICAL(&s_rst_mux);
    o->restarts = s_rst_seq;
    o->dist_sum_us = s_rst_dist_sum;
    o->dist_n = s_rst_dist_n;
    portEXIT_CRITICAL(&s_rst_mux);
    portENTER_CRITICAL(&s_wx_mux);
    o->rx_frames = s_rx_frames;
    o->rx_windows = s_tap.windows;
    o->rx_sat = s_tap.sat;
    o->burst_n = s_tap.burst_n;
    o->burst_first_us = s_tap.burst_first_us;
    o->burst_frames = s_tap.burst_frames;
    o->burst_us = s_tap.burst_us;
    o->rx_octets = s_tcp.octets;
    o->tcp_repairs = s_tcp.retx + s_tcp.holes;
    portEXIT_CRITICAL(&s_wx_mux);
    o->installs = s_installs;
    o->reinstalls = s_reinstalls;
    o->lead_written = s_lead_written;
    o->lead_us = s_lead_written ? s_lead_val : 0u;
}

void cxr_fill_sample(coex_sample_t *s)
{
    cxr_counters_t c;
    cxr_counters(&c);
    s->rx_windows = c.rx_windows;
    s->rx_sat = c.rx_sat;
    s->rx_octets = c.rx_octets;
    s->tcp_repairs = c.tcp_repairs;
    s->burst_n = c.burst_n;
    s->burst_first_us = c.burst_first_us;
    s->burst_frames = c.burst_frames;
    s->burst_us = c.burst_us;
    s->restarts = c.restarts;
    s->lib_other_table = cxr_pointer() == CXP_PTR_LIB_OTHER;
}

/* --- Observer --------------------------------------------------------------------------- */

void cxr_set_observer(const cxr_observer_t *obs)
{
    s_obs_on = false;
    if (obs != NULL) {
        s_obs = *obs;
        s_obs_on = true;
    }
}

/* --- Test switch ---------------------------------------------------------------------------- */

const char *cxr_force_name(cxr_force_t f)
{
    static const char *const names[CXR_FORCE_COUNT] = {
        "none", "version", "image", "pointer", "getters", "interval", "pm", "idle",
        "lead", "dtim", "hook-restart", "hook-rx", "readback", "behaviour", "watch",
    };
    return (unsigned)f < CXR_FORCE_COUNT ? names[f] : "?";
}

bool cxr_test_force(cxr_force_t f, bool on)
{
#if CONFIG_BRIDGE_COEX_POLICY_TEST_GUARDS
    if ((unsigned)f >= CXR_FORCE_COUNT) {
        return false;
    }
    if (f == CXR_FORCE_NONE) {
        if (!on) {
            s_force = 0;
        }
        return true;
    }
    if (on) {
        s_force |= 1u << f;
    } else {
        s_force &= ~(1u << f);
    }
    return true;
#else
    (void)f;
    (void)on;
    return false;
#endif
}
