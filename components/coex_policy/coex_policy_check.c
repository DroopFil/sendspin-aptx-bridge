/*
 * Coexistence policy's pure logic: the table image, the evaluation of the
 * start-up self-check, the behaviour check and the watch of the pointer in
 * force; see coex_policy_logic.h.
 */

#include "coex_policy_logic_int.h"

#include <string.h>

/* --- Table image -------------------------------------------------------------- */

const uint8_t cxp_stock_image_pinned[CXP_IMAGE_LEN] = { 0x02, 0x01, 0x28, 0x03, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x04 };

cxp_img_check_t cxp_stock_image_check(const uint8_t img[CXP_IMAGE_LEN])
{
    if (img[0] != 2) {
        return CXP_IMG_PHASES;
    }
    if (img[1] != 1) {
        return CXP_IMG_PERIOD;
    }
    if (img[3] == 0) {
        return CXP_IMG_WIFI_FLAG;
    }
    if (img[9] == 0) {
        return CXP_IMG_BT_FLAG;
    }
    if (img[2] + img[6] != 100) {
        return CXP_IMG_SUM;
    }
    if (memcmp(img, cxp_stock_image_pinned, CXP_IMAGE_LEN) != 0) {
        return CXP_IMG_DIFFERS;
    }
    return CXP_IMG_OK;
}

bool cxp_table_image(const uint8_t stock[CXP_IMAGE_LEN], uint8_t n, uint8_t wifi_pct, uint8_t out[CXP_IMAGE_LEN])
{
    if (cxp_stock_image_check(stock) != CXP_IMG_OK || n < CXP_N_MIN || n > CXP_N_MAX || wifi_pct < CXP_PCT_MIN ||
        wifi_pct > CXP_IMAGE_PCT_MAX) {
        return false;
    }
    memcpy(out, stock, CXP_IMAGE_LEN);
    out[1] = n;
    out[2] = wifi_pct;
    out[6] = (uint8_t)(100u - wifi_pct);
    return true;
}

/* --- Self-check --------------------------------------------------------------- */

static void chk_fail(cxp_check_result_t *r, cxp_check_t c, uint8_t dis)
{
    if (r->failed == CXP_CHK_OK) {
        r->failed = c;
    }
    r->disable |= dis;
}

cxp_check_result_t cxp_check_table(const cxp_check_table_t *r)
{
    cxp_check_result_t res = { CXP_CHK_OK, 0 };
    if (!r->version_matches) {
        chk_fail(&res, CXP_CHK_VERSION, CXP_DIS_TABLE);
    }
    if (cxp_stock_image_check(r->stock) != CXP_IMG_OK) {
        chk_fail(&res, CXP_CHK_IMAGE, CXP_DIS_TABLE);
    }
    if (!r->pointer_is_library_table) {
        chk_fail(&res, CXP_CHK_POINTER, CXP_DIS_TABLE);
    }
    if (r->pointer_image == NULL || r->getter_period != r->pointer_image[1] ||
        memcmp(r->getter_phase0, r->pointer_image + 2, 4) != 0) {
        chk_fail(&res, CXP_CHK_GETTERS, CXP_DIS_TABLE);
    }
    return res;
}

#define BI_MIN_US 20000u
#define BI_MAX_US 1000000u

cxp_check_result_t cxp_check_wifi(const cxp_check_wifi_t *r)
{
    cxp_check_result_t res = { CXP_CHK_OK, 0 };
    uint64_t schm_us = (uint64_t)r->schm_interval * 100u;
    if (schm_us < BI_MIN_US || schm_us > BI_MAX_US) {
        /* The scheme's own interval sizes the table: without a plausible one
         * no own table can be computed. */
        chk_fail(&res, CXP_CHK_INTERVAL, CXP_DIS_TABLE | CXP_DIS_LEAD | CXP_DIS_DTIM);
    } else if (r->bi_us < BI_MIN_US || r->bi_us > BI_MAX_US || schm_us != r->bi_us) {
        chk_fail(&res, CXP_CHK_INTERVAL_MATCH, CXP_DIS_LEAD | CXP_DIS_DTIM);
    }
    if (!r->pm_attached) {
        chk_fail(&res, CXP_CHK_PM_ATTACHED, CXP_DIS_LEAD | CXP_DIS_DTIM);
    }
    if ((uint64_t)r->overall_period * r->bi_us != r->idle_timer_us || r->overall_period == 0) {
        chk_fail(&res, CXP_CHK_IDLE_TIMER, CXP_DIS_LEAD | CXP_DIS_DTIM);
    }
    if (r->lead_cfg_us != CXP_LEAD_LIB_US || r->lead_run_us != CXP_LEAD_LIB_US) {
        chk_fail(&res, CXP_CHK_LEAD_DEFAULT, CXP_DIS_LEAD | CXP_DIS_DTIM);
    }
    if (r->dtim < 1 || r->dtim > 10) {
        chk_fail(&res, CXP_CHK_DTIM, CXP_DIS_LEAD | CXP_DIS_DTIM);
    }
    return res;
}

cxp_check_result_t cxp_check_hooks(const cxp_check_hooks_t *r)
{
    cxp_check_result_t res = { CXP_CHK_OK, 0 };
    if (r->restarts_since_assoc == 0) {
        chk_fail(&res, CXP_CHK_HOOK_RESTART, CXP_DIS_TABLE);
    }
    if (r->rx_frames_if > 0 && r->rx_frames_tap == 0) {
        chk_fail(&res, CXP_CHK_HOOK_RX, CXP_DIS_TABLE);
    }
    return res;
}

/* --- Behaviour check and watch ------------------------------------------------ */

uint32_t cxp_median_u32(const uint32_t *v, unsigned n)
{
    uint32_t s[CXP_BEHAV_DIST_MAX];
    if (n == 0) {
        return 0;
    }
    if (n > CXP_BEHAV_DIST_MAX) {
        v += n - CXP_BEHAV_DIST_MAX;
        n = CXP_BEHAV_DIST_MAX;
    }
    for (unsigned i = 0; i < n; i++) {
        uint32_t x = v[i];
        unsigned j = i;
        while (j > 0 && s[j - 1] > x) {
            s[j] = s[j - 1];
            j--;
        }
        s[j] = x;
    }
    /* Lower median for an even count: one early restart does not move it up. */
    return s[(n - 1) / 2];
}

const char *cxp_behav_name(cxp_behav_t b)
{
    switch (b) {
    case CXP_BEHAV_OK: return "ok";
    case CXP_BEHAV_WAIT: return "wait";
    case CXP_BEHAV_PERIOD: return "period";
    case CXP_BEHAV_BT: return "bt";
    }
    return "?";
}

cxp_behav_t cxp_behaviour_eval(const uint32_t *dist_us, unsigned n, uint8_t period, uint32_t bi_us, bool final)
{
    if (n < CXP_BEHAV_DIST_MIN) {
        return final ? CXP_BEHAV_PERIOD : CXP_BEHAV_WAIT;
    }
    uint64_t expect = (uint64_t)period * bi_us;
    uint64_t med = (uint64_t)cxp_median_u32(dist_us, n) * 1000u;
    if (expect == 0 || med < expect * CXP_BEHAV_LO_PERMILLE || med > expect * CXP_BEHAV_HI_PERMILLE) {
        return CXP_BEHAV_PERIOD;
    }
    return CXP_BEHAV_OK;
}

cxp_behav_t cxp_behaviour_bt(uint32_t pkts, unsigned secs, uint32_t expect_pps_m, uint32_t before_pps_m)
{
    if (secs < CXP_BEHAV_BT_S) {
        return CXP_BEHAV_WAIT;
    }
    if (expect_pps_m == 0) {
        return CXP_BEHAV_OK;
    }
    /* mean x 1000 < reference x (100 - tol) / 100, without dividing */
    uint64_t mean_x = (uint64_t)pkts * 1000u * 100u;
    _Static_assert(CXP_BEHAV_BT_TOL_PCT <= 90u, "the Bluetooth tolerance must leave a share to expect");
    uint64_t lim = (uint64_t)secs * (100u - CXP_BEHAV_BT_TOL_PCT);
    if (mean_x >= (uint64_t)expect_pps_m * lim) {
        return CXP_BEHAV_OK;
    }
    if (before_pps_m != 0 && mean_x >= (uint64_t)before_pps_m * lim) {
        /* Below the expectation, but not below what the previous table
         * carried: the expectation (the capacity in use) was high, not
         * the table wrong. */
        return CXP_BEHAV_OK;
    }
    return CXP_BEHAV_BT;
}

const char *cxp_ptr_name(cxp_ptr_t p)
{
    switch (p) {
    case CXP_PTR_NONE: return "none";
    case CXP_PTR_LIB_STREAM: return "stream";
    case CXP_PTR_LIB_OTHER: return "other";
    case CXP_PTR_OWN: return "own";
    case CXP_PTR_OWN_SPARE: return "spare";
    case CXP_PTR_UNKNOWN: return "unknown";
    }
    return "?";
}

cxp_watch_res_t cxp_watch_step(cxp_watch_t *w, bool own_expected, cxp_ptr_t shows)
{
    if (!own_expected) {
        w->other_s = w->stream_s = 0;
        return shows == CXP_PTR_OWN || shows == CXP_PTR_OWN_SPARE || shows == CXP_PTR_UNKNOWN ? CXP_WATCH_FAIL
                                                                                              : CXP_WATCH_OK;
    }
    switch (shows) {
    case CXP_PTR_OWN:
        w->other_s = w->stream_s = 0;
        return CXP_WATCH_OK;
    case CXP_PTR_LIB_OTHER:
        w->stream_s = 0;
        /* The policy suspends once the library has kept another table for
         * longer than CXP_OTHER_TABLE_S; one second more is the margin for
         * the order of the calls within one tick. */
        return ++w->other_s > CXP_OTHER_TABLE_S + 1u ? CXP_WATCH_FAIL : CXP_WATCH_OK;
    case CXP_PTR_LIB_STREAM:
        w->other_s = 0;
        return ++w->stream_s > 1u ? CXP_WATCH_FAIL : CXP_WATCH_REINSTALL;
    case CXP_PTR_NONE:
    case CXP_PTR_OWN_SPARE:
    case CXP_PTR_UNKNOWN:
        break;
    }
    return CXP_WATCH_FAIL;
}
