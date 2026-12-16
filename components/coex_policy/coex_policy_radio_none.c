/*
 * Radio part of the coexistence policy without the radio: the interface of
 * coex_policy_radio.h with no reference to the closed libraries and no
 * link-time wrapper. Compiled instead of coex_policy_radio.c when the
 * archives of the ESP-IDF in use are not the ones tools/ci/idf-libs.sha256
 * records, or when CONFIG_BRIDGE_COEX_POLICY_TABLE is off. Every
 * installation is refused and every counter stays zero, so the policy can
 * only keep the library's table and limit the level (reason `guard`).
 *
 * COEX_POLICY_NONE_WHY is set by CMakeLists.txt: "libs" or "config".
 */

#include <string.h>

#include "coex_policy_radio.h"

#ifndef COEX_POLICY_NONE_WHY
#define COEX_POLICY_NONE_WHY "libs"
#endif

bool cxr_present(void)
{
    return false;
}

const char *cxr_absent_reason(void)
{
    return COEX_POLICY_NONE_WHY;
}

void cxr_init(void)
{
}

uint8_t cxr_disabled(void)
{
    return CXP_DIS_TABLE | CXP_DIS_LEAD | CXP_DIS_DTIM;
}

void cxr_disable(uint8_t dis)
{
    (void)dis;
}

bool cxr_selfcheck_table(cxp_check_result_t *res, uint8_t stock_out[CXP_IMAGE_LEN])
{
    res->failed = CXP_CHK_VERSION;
    res->disable = CXP_DIS_TABLE | CXP_DIS_LEAD | CXP_DIS_DTIM;
    if (stock_out != NULL) {
        memset(stock_out, 0, CXP_IMAGE_LEN);
    }
    return true;
}

void cxr_selfcheck_wifi(cxp_check_result_t *res)
{
    res->failed = CXP_CHK_OK;
    res->disable = 0;
}

void cxr_assoc_mark(void)
{
}

void cxr_selfcheck_hooks(bool have_address, cxp_check_result_t *res)
{
    (void)have_address;
    res->failed = CXP_CHK_OK;
    res->disable = 0;
}

void cxr_read_assoc(uint32_t *bi_us, uint8_t *dtim)
{
    /* Without the library's interval the beacon interval is not known; the
     * policy then has nothing to decide and keeps the library's table. */
    *bi_us = 0;
    *dtim = 0;
}

void cxr_stock_shares(uint8_t *wifi_pct, uint8_t *bt_pct)
{
    *wifi_pct = 0;
    *bt_pct = 0;
}

const char *cxr_err_name(cxr_err_t e)
{
    return e == CXR_OK ? "ok" : "absent";
}

cxr_err_t cxr_install(uint8_t n, uint8_t pct, uint16_t lead_us, bool *lead_applied)
{
    (void)n;
    (void)pct;
    (void)lead_us;
    if (lead_applied != NULL) {
        *lead_applied = false;
    }
    return CXR_E_ABSENT;
}

cxr_err_t cxr_install_share(uint8_t n, uint8_t pct, uint16_t lead_us, bool *lead_applied)
{
    return cxr_install(n, pct, lead_us, lead_applied);
}

void cxr_remove(void)
{
}

cxp_ptr_t cxr_pointer(void)
{
    return CXP_PTR_NONE;
}

void cxr_reinstall(void)
{
}

unsigned cxr_restart_dists(uint32_t *out, unsigned max)
{
    (void)out;
    (void)max;
    return 0;
}

void cxr_audio_peer(uint32_t addr, uint16_t port)
{
    (void)addr;
    (void)port;
}

void cxr_tick(void)
{
}

void cxr_counters(cxr_counters_t *out)
{
    memset(out, 0, sizeof(*out));
}

void cxr_fill_sample(coex_sample_t *s)
{
    s->rx_windows = s->rx_sat = s->rx_octets = s->tcp_repairs = 0;
    s->burst_n = s->burst_first_us = s->burst_frames = s->burst_us = 0;
    s->restarts = 0;
    s->lib_other_table = false;
}

void cxr_set_observer(const cxr_observer_t *obs)
{
    (void)obs;
}

const char *cxr_force_name(cxr_force_t f)
{
    (void)f;
    return "?";
}

bool cxr_test_force(cxr_force_t f, bool on)
{
    (void)f;
    (void)on;
    return false;
}

int64_t cxr_last_restart_us(void)
{
    return 0;
}
