/*
 * Host test of coex_policy_radio_none.c, the radio part a build gets when
 * the closed archives are not the verified ones: every installation is
 * refused, every counter is zero, the self-check reports the libraries.
 *
 *   test_coex_radio_none
 */

#include <string.h>

#include "check.h"
#include "coex_policy_radio.h"

int main(void)
{
    CHECK(!cxr_present());
    CHECK(strcmp(cxr_absent_reason(), "libs") == 0);
    cxr_init();
    CHECK_EQ(cxr_disabled(), CXP_DIS_TABLE | CXP_DIS_LEAD | CXP_DIS_DTIM);

    cxp_check_result_t res;
    uint8_t stock[CXP_IMAGE_LEN];
    memset(stock, 0xff, sizeof(stock));
    CHECK(cxr_selfcheck_table(&res, stock));
    CHECK_EQ(res.failed, CXP_CHK_VERSION);
    CHECK(strcmp(cxp_check_name(res.failed), "libs") == 0);
    CHECK(res.disable & CXP_DIS_TABLE);
    CHECK_EQ(stock[0], 0);

    bool lead = true;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_E_ABSENT);
    CHECK(!lead);
    cxr_remove();
    CHECK_EQ(cxr_pointer(), CXP_PTR_NONE);

    uint32_t bi = 1;
    uint8_t dtim = 1;
    cxr_read_assoc(&bi, &dtim);
    CHECK_EQ(bi, 0);
    CHECK_EQ(dtim, 0);

    cxr_counters_t c;
    memset(&c, 0xff, sizeof(c));
    cxr_counters(&c);
    CHECK_EQ(c.restarts, 0);
    CHECK_EQ(c.rx_frames, 0);
    CHECK(!c.tap_registered);
    coex_sample_t s;
    memset(&s, 0xff, sizeof(s));
    cxr_fill_sample(&s);
    CHECK_EQ(s.rx_windows, 0);
    CHECK_EQ(s.restarts, 0);
    CHECK(!s.lib_other_table);
    /* bt_packets and the others belong to the application: untouched. */
    CHECK_EQ(s.bt_packets, 0xffffffffu);
    uint32_t d[4];
    CHECK_EQ(cxr_restart_dists(d, 4), 0);
    CHECK(!cxr_test_force(CXR_FORCE_READBACK, true));
    return check_result("radio_none");
}
