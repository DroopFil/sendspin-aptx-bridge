/*
 * Host tests of the radio part of the coexistence policy
 * (components/coex_policy/coex_policy_radio.c), linked against stub symbols
 * of the closed libraries (radio_stubs.c): self-check, installation with
 * read-back, the lead write and its guards, removal, the wrappers'
 * re-installation, the pointer as the watch sees it, the restart
 * distances for the behaviour check, the receive tap, the observer and
 * the test switch. The radio file keeps its state in statics, so every
 * case runs in its own process.
 *
 *   test_coex_radio <case>
 *   test_coex_radio force_<name>     one forced guard failure (cxr_force_name)
 */

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "coex_policy_radio.h"
#include "radio_stubs.h"
#include "freertos/task.h"

/* --- Helpers --------------------------------------------------------------------- */

static void checked(void)
{
    stub_assoc();
    cxr_init();
    cxp_check_result_t res;
    CHECK(cxr_selfcheck_table(&res, NULL));
    CHECK_EQ(res.failed, CXP_CHK_OK);
    CHECK_EQ(cxr_disabled(), 0);
}

static void restarts(unsigned n, uint32_t every_us)
{
    for (unsigned i = 0; i < n; i++) {
        stub_now_us += every_us;
        __wrap_coex_schm_process_restart();
    }
}

static unsigned netif_rx_calls;
static esp_err_t netif_rx(void *buffer, uint16_t len, void *eb)
{
    (void)buffer;
    (void)len;
    (void)eb;
    netif_rx_calls++;
    return ESP_OK;
}

static size_t make_seg(uint8_t *f, uint16_t sport, uint16_t dport, uint32_t seq, uint16_t payload)
{
    memset(f, 0, 54);
    f[12] = 0x08;
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    uint16_t tot = (uint16_t)(40 + payload);
    ip[2] = (uint8_t)(tot >> 8);
    ip[3] = (uint8_t)tot;
    ip[6] = 0x40;
    ip[9] = 6;
    ip[12] = 192;
    ip[15] = 7;
    uint8_t *t = ip + 20;
    t[0] = (uint8_t)(sport >> 8);
    t[1] = (uint8_t)sport;
    t[2] = (uint8_t)(dport >> 8);
    t[3] = (uint8_t)dport;
    t[4] = (uint8_t)(seq >> 24);
    t[5] = (uint8_t)(seq >> 16);
    t[6] = (uint8_t)(seq >> 8);
    t[7] = (uint8_t)seq;
    t[12] = 5 << 4;
    t[13] = 0x10;
    return 54u + payload;
}

static void rx(const uint8_t *f, size_t len)
{
    CHECK(stub_rxcb != NULL);
    if (stub_rxcb != NULL) {
        stub_rxcb((void *)(uintptr_t)f, (uint16_t)len, (void *)1);
    }
}

/* --- Presence and self-check ------------------------------------------------------------ */

static void test_presence(void)
{
    CHECK(cxr_present());
    CHECK(cxr_absent_reason() == NULL);
    /* Before the table part of the self-check nothing is installed. */
    stub_assoc();
    cxr_init();
    CHECK_EQ(cxr_install(3, 12, 0, NULL), CXR_E_ABSENT);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
}

static void test_selfcheck_table(void)
{
    cxr_init();
    cxp_check_result_t res;
    uint8_t stock[CXP_IMAGE_LEN];
    /* No table yet: not judged. */
    CHECK(!cxr_selfcheck_table(&res, stock));
    stub_assoc();
    CHECK(cxr_selfcheck_table(&res, stock));
    CHECK_EQ(res.failed, CXP_CHK_OK);
    CHECK(memcmp(stock, cxp_stock_image_pinned, CXP_IMAGE_LEN) == 0);
    uint8_t w, b;
    cxr_stock_shares(&w, &b);
    CHECK_EQ(w, 40);
    CHECK_EQ(b, 60);
    /* Another library table in force is a library table too. */
    coex_schm_env.table = coex_schm_bt_idle_wifi_conn;
    CHECK(cxr_selfcheck_table(&res, NULL));
    CHECK_EQ(res.failed, CXP_CHK_OK);
    CHECK_EQ(stub_lock_depth, 0);
}

static void test_selfcheck_table_real(void)
{
    /* Failures from the library's side, not forced. */
    cxp_check_result_t res;
    static const uint8_t foreign[10] = { 2, 1, 40, 3, 0, 0, 60, 0, 0, 4 };
    stub_assoc();
    cxr_init();
    stub_version = "2.0.1";
    CHECK(cxr_selfcheck_table(&res, NULL));
    CHECK_EQ(res.failed, CXP_CHK_VERSION);
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
    CHECK_EQ(cxr_install(3, 12, 0, NULL), CXR_E_ABSENT);
    stub_version = "2.0.0";
    coex_schm_env.table = foreign;
    CHECK(cxr_selfcheck_table(&res, NULL));
    CHECK_EQ(res.failed, CXP_CHK_POINTER);
    coex_schm_env.table = CXR_STREAM_TABLE;
    stub_getter_lie = 1;
    CHECK(cxr_selfcheck_table(&res, NULL));
    CHECK_EQ(res.failed, CXP_CHK_GETTERS);
    CHECK_EQ(stub_lock_depth, 0);
}

static void test_selfcheck_wifi(void)
{
    checked();
    cxp_check_result_t res;
    cxr_selfcheck_wifi(&res);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    CHECK_EQ(res.disable, 0);
    uint32_t bi;
    uint8_t dtim;
    cxr_read_assoc(&bi, &dtim);
    CHECK_EQ(bi, 102400);
    CHECK_EQ(dtim, 2);
    /* The idle timer follows the overall period: a flexible period of 3. */
    coex_schm_env.rest[58 - 16] = 3;
    stub_wr32(g_pm, CXR_PM_IDLE, 3 * 102400);
    cxr_selfcheck_wifi(&res);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    /* A beacon interval other than the scheme's: lead and DTIM off, table on. */
    stub_wr32(g_pm, CXR_PM_BI, 204800);
    stub_wr32(g_pm, CXR_PM_IDLE, 3 * 204800);
    cxr_selfcheck_wifi(&res);
    CHECK_EQ(res.failed, CXP_CHK_INTERVAL_MATCH);
    CHECK_EQ(cxr_disabled(), CXP_DIS_LEAD | CXP_DIS_DTIM);
    cxr_read_assoc(&bi, &dtim);
    CHECK_EQ(dtim, 0);
    bool lead = true;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(!lead);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    cxr_remove();
}

static void test_selfcheck_hooks(void)
{
    checked();
    cxp_check_result_t res;
    /* The netif registers its callback through the wrapper. */
    CHECK_EQ(__wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx), ESP_OK);
    CHECK(stub_rxcb != NULL && stub_rxcb != netif_rx);
    cxr_assoc_mark();
    restarts(5, 102400);
    uint8_t f[64];
    rx(f, make_seg(f, 40000, 8928, 1000, 0));
    CHECK_EQ(netif_rx_calls, 1);
    cxr_selfcheck_hooks(true, &res);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    /* No restart since the mark: the restart hook is dead. */
    cxr_assoc_mark();
    cxr_selfcheck_hooks(true, &res);
    CHECK_EQ(res.failed, CXP_CHK_HOOK_RESTART);
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
}

static void test_hook_rx_dead(void)
{
    checked();
    cxp_check_result_t res;
    /* The registration bypassed the wrapper: the tap never sees a frame. */
    cxr_assoc_mark();
    restarts(5, 102400);
    cxr_selfcheck_hooks(false, &res);
    CHECK_EQ(res.failed, CXP_CHK_OK); /* no address yet: nothing to judge */
    cxr_selfcheck_hooks(true, &res);
    CHECK_EQ(res.failed, CXP_CHK_HOOK_RX);
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
}

/* --- Installation ---------------------------------------------------------------------- */

static void test_install(void)
{
    checked();
    bool lead = false;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(lead);
    const uint8_t *a = coex_schm_env.table;
    static const uint8_t want3[10] = { 2, 3, 12, 3, 0, 0, 88, 0, 0, 4 };
    CHECK(a != CXR_STREAM_TABLE);
    CHECK(memcmp(a, want3, 10) == 0);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 2500);
    CHECK_EQ(stub_rd32(g_pm_cfg, CXR_CFG_LEAD), 5000); /* the configuration is never written */

    /* A change goes into the other buffer; the lead may be written again. */
    CHECK_EQ(cxr_install(4, 10, 2000, &lead), CXR_OK);
    CHECK(lead);
    const uint8_t *b = coex_schm_env.table;
    static const uint8_t want4[10] = { 2, 4, 10, 3, 0, 0, 90, 0, 0, 4 };
    CHECK(b != a && b != CXR_STREAM_TABLE);
    CHECK(memcmp(b, want4, 10) == 0);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 2000);
    /* The buffer no longer in force is the spare one. */
    coex_schm_env.table = a;
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN_SPARE);
    coex_schm_env.table = b;

    /* Without a lead the library's value comes back. */
    CHECK_EQ(cxr_install(4, 11, 0, &lead), CXR_OK);
    CHECK(!lead);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);

    cxr_counters_t c;
    cxr_counters(&c);
    CHECK_EQ(c.installs, 4);
    CHECK(c.lead_written);
    CHECK_EQ(c.lead_us, 2500);

    cxr_remove();
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    /* Removal again changes nothing. */
    cxr_remove();
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    /* Out of range: no image. */
    CHECK_EQ(cxr_install(5, 12, 0, NULL), CXR_E_ARG);
    CHECK_EQ(cxr_install(3, CXP_IMAGE_PCT_MAX + 1, 0, NULL), CXR_E_ARG);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_lock_depth, 0);
}

/* The policy's task takes the scheme lock only at the highest priority
 * (the lock has no priority inheritance) and drops back after it; the
 * wrappers' callers keep their own. */
static void test_lock_priority(void)
{
    checked();
    cxp_check_result_t res;
    stub_task_prio = 3;
    stub_lock_prio_min = configMAX_PRIORITIES;
    CHECK(cxr_selfcheck_table(&res, NULL));
    cxr_selfcheck_wifi(&res);
    uint32_t bi;
    uint8_t dtim;
    cxr_read_assoc(&bi, &dtim);
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_OK);
    coex_schm_env.table = CXR_STREAM_TABLE;
    cxr_reinstall();
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    coex_schm_env.table = coex_schm_bt_page_wifi_conn;
    CHECK_EQ(cxr_install(4, 10, 0, NULL), CXR_E_BUSY);
    cxr_remove();
    CHECK(stub_lock_calls > 0);
    CHECK_EQ(stub_lock_prio_min, configMAX_PRIORITIES - 1);
    CHECK_EQ(stub_task_prio, 3);
    /* The wrapper path does not change its caller's priority. */
    stub_lib_choice = CXR_STREAM_TABLE;
    stub_task_prio = 23;
    __wrap_coex_schm_status_bit_set(2, 1);
    CHECK_EQ(stub_task_prio, 23);
    /* A caller already at the top stays there. */
    stub_task_prio = configMAX_PRIORITIES - 1;
    cxr_remove();
    CHECK_EQ(stub_task_prio, configMAX_PRIORITIES - 1);
    CHECK_EQ(stub_lock_depth, 0);
}

static void change_to_inquiry(void)
{
    coex_schm_env.table = coex_schm_bt_inq_wifi_conn;
}

static void test_install_busy(void)
{
    checked();
    /* Paging: the library has another table; nothing is armed. */
    coex_schm_env.table = coex_schm_bt_page_wifi_conn;
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_E_BUSY);
    CHECK(coex_schm_env.table == coex_schm_bt_page_wifi_conn);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_OTHER);
    stub_lib_choice = CXR_STREAM_TABLE;
    __wrap_coex_schm_status_bit_clear(2, 1);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);

    /* The library changes the table between the read-back's getters. */
    stub_in_getter = change_to_inquiry;
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_E_BUSY);
    stub_in_getter = NULL;
    CHECK(coex_schm_env.table == coex_schm_bt_inq_wifi_conn);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_disabled(), 0);
    /* Not armed: the streaming table stays the library's. */
    stub_lib_choice = CXR_STREAM_TABLE;
    __wrap_coex_schm_status_bit_set(2, 1);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);

    /* An own table in force, then a change refused while the library pages:
     * the earlier own table does not come back when paging ends. */
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_OK);
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    __wrap_coex_schm_status_bit_set(2, 0x20);
    CHECK_EQ(cxr_install(4, 10, 2500, NULL), CXR_E_BUSY);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    stub_lib_choice = CXR_STREAM_TABLE;
    __wrap_coex_schm_status_bit_clear(2, 0x20);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK_EQ(stub_lock_depth, 0);
}

/* The shortened lead only while the own table is in force. */
static void test_lead_follows_table(void)
{
    checked();
    bool lead = false;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(lead);
    cxr_tick();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 2500);
    /* Paging: the library's table, with the library's lead. */
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    __wrap_coex_schm_status_bit_set(2, 0x20);
    cxr_tick();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    cxr_counters_t c;
    cxr_counters(&c);
    CHECK(!c.lead_written);
    /* The own table back: the shortened lead with it. */
    stub_lib_choice = CXR_STREAM_TABLE;
    __wrap_coex_schm_status_bit_clear(2, 0x20);
    cxr_tick();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 2500);
    /* A foreign value meanwhile (a new association's default is the
     * library's): written again only over the library's default. */
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    __wrap_coex_schm_status_bit_set(2, 0x20);
    cxr_tick();
    stub_wr32(g_pm, CXR_PM_LEAD, 4000);
    stub_lib_choice = CXR_STREAM_TABLE;
    __wrap_coex_schm_status_bit_clear(2, 0x20);
    cxr_tick();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 4000);
    CHECK(cxr_disabled() & CXP_DIS_LEAD);
    stub_wr32(g_pm, CXR_PM_LEAD, 5000);
    cxr_tick();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    /* Removed: nothing is written any more. */
    cxr_remove();
    cxr_tick();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(stub_lock_depth, 0);
}

static void test_lock_fail(void)
{
    checked();
    stub_lock_fail = true;
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_E_LOCK);
    stub_lock_fail = false;
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(cxr_disabled(), 0);
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_OK);
    cxr_remove();
    CHECK_EQ(stub_lock_depth, 0);
}

static void test_readback(void)
{
    checked();
    stub_getter_lie = 1;
    bool lead = true;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_E_READBACK);
    CHECK(!lead);
    stub_getter_lie = 0;
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK(cxr_disabled() & CXP_DIS_TABLE);
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_E_ABSENT);
    /* Not armed after it. */
    __wrap_coex_schm_status_bit_set(2, 1);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_lock_depth, 0);
}

/* --- Wrappers --------------------------------------------------------------------------- */

static void test_reinstall(void)
{
    checked();
    CHECK_EQ(cxr_install(3, 12, 0, NULL), CXR_OK);
    const uint8_t *own = coex_schm_env.table;
    /* A status change: the library puts its streaming table back, the
     * wrapper the own one. */
    __wrap_coex_schm_status_bit_set(2, 0x10);
    CHECK(coex_schm_env.table == own);
    CHECK_EQ(stub_status_calls, 1);
    /* Paging: the library's other table stays. */
    stub_lib_choice = coex_schm_bt_page_wifi_conn;
    __wrap_coex_schm_status_bit_set(2, 0x20);
    CHECK(coex_schm_env.table == coex_schm_bt_page_wifi_conn);
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_OTHER);
    coex_sample_t s;
    memset(&s, 0, sizeof(s));
    cxr_fill_sample(&s);
    CHECK(s.lib_other_table);
    /* Paging over: the own table again. */
    stub_lib_choice = CXR_STREAM_TABLE;
    __wrap_coex_schm_status_bit_clear(2, 0x20);
    CHECK(coex_schm_env.table == own);
    /* A status change the wrapper did not see: the watch's repair. */
    coex_schm_env.table = CXR_STREAM_TABLE;
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    cxr_reinstall();
    CHECK(coex_schm_env.table == own);
    cxr_counters_t c;
    cxr_counters(&c);
    CHECK_EQ(c.installs, 1);
    CHECK_EQ(c.reinstalls, 3);
    /* Removed: the wrapper leaves the library's table alone. */
    cxr_remove();
    __wrap_coex_schm_status_bit_set(2, 0x10);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    cxr_reinstall();
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_lock_depth, 0);
}

static void test_pointer(void)
{
    static const uint8_t foreign[10];
    CHECK_EQ(cxr_pointer(), CXP_PTR_NONE);
    checked();
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    coex_schm_env.table = coex_schm_bt_a2dp_paused_wifi_conn;
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_OTHER);
    coex_schm_env.table = foreign;
    CHECK_EQ(cxr_pointer(), CXP_PTR_UNKNOWN);
    coex_schm_env.table = CXR_STREAM_TABLE;
    CHECK_EQ(cxr_install(3, 12, 0, NULL), CXR_OK);
    const uint8_t *own = coex_schm_env.table;
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    cxr_remove();
    /* An own buffer in force while none is wanted. */
    coex_schm_env.table = own;
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN_SPARE);
    cxp_watch_t w = { 0, 0 };
    CHECK_EQ(cxp_watch_step(&w, false, cxr_pointer()), CXP_WATCH_FAIL);
    cxr_disable(CXP_DIS_TABLE);
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(cxr_install(3, 12, 0, NULL), CXR_E_ABSENT);
}

static void test_dists(void)
{
    checked();
    uint32_t d[CXP_BEHAV_DIST_MAX];
    restarts(4, 102400);
    CHECK_EQ(cxr_restart_dists(d, CXP_BEHAV_DIST_MAX), 3);
    CHECK_EQ(cxr_install(3, 12, 0, NULL), CXR_OK);
    /* The installation starts a new series. */
    CHECK_EQ(cxr_restart_dists(d, CXP_BEHAV_DIST_MAX), 0);
    restarts(1, 102400);
    restarts(6, 307200);
    unsigned n = cxr_restart_dists(d, CXP_BEHAV_DIST_MAX);
    CHECK_EQ(n, 7);
    CHECK_EQ(d[0], 102400);
    CHECK_EQ(d[6], 307200);
    CHECK_EQ(cxp_behaviour_eval(d, n, 3, 102400, true), CXP_BEHAV_OK);
    /* Only the latest are kept, oldest first. */
    restarts(20, 300000);
    n = cxr_restart_dists(d, 4);
    CHECK_EQ(n, 4);
    CHECK_EQ(d[0], 300000);
    cxr_counters_t c;
    cxr_counters(&c);
    CHECK_EQ(c.restarts, 31);
    CHECK_EQ(c.dist_n, 30);
    /* A share move within the period keeps the series; another period, or
     * a full installation, starts a new one. */
    CHECK_EQ(cxr_install_share(3, 16, 0, NULL), CXR_OK);
    CHECK_EQ(coex_schm_env.table[2], 16);
    CHECK_EQ(cxr_restart_dists(d, CXP_BEHAV_DIST_MAX), CXP_BEHAV_DIST_MAX);
    CHECK_EQ(cxr_install_share(1, 16, 0, NULL), CXR_OK);
    CHECK_EQ(cxr_restart_dists(d, CXP_BEHAV_DIST_MAX), 0);
    restarts(3, 102400);
    CHECK_EQ(cxr_install(1, 18, 0, NULL), CXR_OK);
    CHECK_EQ(cxr_restart_dists(d, CXP_BEHAV_DIST_MAX), 0);
    cxr_remove();
}

/* --- Lead guards -------------------------------------------------------------------------- */

static void test_lead_pm_closed(void)
{
    checked();
    g_pm[CXR_PM_OPEN] = 0;
    bool lead = true;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(!lead);
    CHECK(cxr_pointer() == CXP_PTR_OWN); /* the table does not need the lead */
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_disabled(), CXP_DIS_LEAD);
    g_pm[CXR_PM_OPEN] = 1;
    CHECK_EQ(cxr_install(3, 13, 2500, &lead), CXR_OK);
    CHECK(!lead); /* off for the boot */
    cxr_remove();
}

static void test_lead_cfg(void)
{
    checked();
    stub_wr32(g_pm_cfg, CXR_CFG_LEAD, 6000);
    bool lead = true;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(!lead);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_disabled(), CXP_DIS_LEAD);
}

static void test_lead_running(void)
{
    checked();
    stub_wr32(g_pm, CXR_PM_LEAD, 4000);
    bool lead = true;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(!lead);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 4000);
    CHECK_EQ(cxr_disabled(), CXP_DIS_LEAD);
}

static void test_lead_restore_foreign(void)
{
    checked();
    bool lead = false;
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(lead);
    /* A new association: the library attached again and wrote its value. */
    stub_wr32(g_pm, CXR_PM_LEAD, 5000);
    cxr_remove();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    /* The library left something else: not touched either. */
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    CHECK(lead);
    stub_wr32(g_pm, CXR_PM_LEAD, 4321);
    cxr_remove();
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 4321);
    /* The Wi-Fi self-check does not mistake the own write for a foreign one. */
    stub_wr32(g_pm, CXR_PM_LEAD, 5000);
    CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
    cxp_check_result_t res;
    stub_wr32(g_pm, CXR_PM_IDLE, 3 * 102400);
    cxr_selfcheck_wifi(&res);
    CHECK_EQ(res.failed, CXP_CHK_OK);
    /* Disabling the lead part puts the value back at once. */
    cxr_disable(CXP_DIS_LEAD);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(cxr_pointer(), CXP_PTR_OWN);
    cxr_remove();
}

/* --- Receive tap ---------------------------------------------------------------------------- */

static void test_tap(void)
{
    checked();
    CHECK_EQ(__wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx), ESP_OK);
    /* Another interface goes straight through. */
    CHECK_EQ(__wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_AP, netif_rx), ESP_OK);
    CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_OK);
    /* Phase end 3 x 1024 x 12 = 36864 us, lead 2500, margin 3000: a window
     * whose last frame comes at or after 31364 us is saturated. */
    cxr_tick();
    uint8_t f[64];
    uint32_t seq = 1000;
    stub_now_us = 1000000;
    __wrap_coex_schm_process_restart();
    /* Window 1: three segments of 1400 octets, the last at 10 ms. */
    for (int i = 0; i < 3; i++) {
        stub_now_us += i == 0 ? 3000 : 3500;
        rx(f, make_seg(f, 40000, 8928, seq, 1400));
        seq += 1400;
    }
    stub_now_us = 1000000 + 307200;
    __wrap_coex_schm_process_restart();
    /* Window 2: up to 33 ms, one segment repeated, one other port. */
    stub_now_us += 4000;
    rx(f, make_seg(f, 40000, 8928, seq - 1400, 1400));
    stub_now_us += 29000;
    rx(f, make_seg(f, 40000, 8928, seq, 1400));
    seq += 1400;
    rx(f, make_seg(f, 40000, 80, 5, 100));
    stub_now_us = 1000000 + 2 * 307200;
    __wrap_coex_schm_process_restart();
    cxr_tick();
    cxr_counters_t c;
    cxr_counters(&c);
    CHECK(c.tap_registered);
    CHECK_EQ(c.rx_frames, 6);
    CHECK_EQ(c.rx_windows, 2);
    CHECK_EQ(c.rx_sat, 1);
    CHECK_EQ(c.burst_n, 2);
    CHECK_EQ(c.burst_frames, 6);
    CHECK_EQ(c.rx_octets, 5 * 1400);
    CHECK_EQ(c.tcp_repairs, 1);
    CHECK_EQ(netif_rx_calls, 6);
    coex_sample_t s;
    memset(&s, 0, sizeof(s));
    cxr_fill_sample(&s);
    CHECK_EQ(s.rx_windows, 2);
    CHECK_EQ(s.rx_sat, 1);
    CHECK_EQ(s.tcp_repairs, 1);
    CHECK_EQ(s.restarts, 3);
    CHECK(!s.lib_other_table);
    /* Unregistered: frames go to nobody, the buffer is freed. */
    CHECK_EQ(__wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, NULL), ESP_OK);
    CHECK(stub_rxcb == NULL);
    cxr_counters(&c);
    CHECK(!c.tap_registered);
    cxr_remove();
}

/* --- Observer, disable, test switch --------------------------------------------------------- */

static unsigned obs_status, obs_restart, obs_rx;
static void o_status(uint32_t type, uint32_t bits, bool set, void *ctx)
{
    (void)type;
    (void)bits;
    (void)set;
    (void)ctx;
    obs_status++;
}
static void o_restart(void *ctx)
{
    (void)ctx;
    obs_restart++;
}
static void o_rx(const void *buf, uint16_t len, void *ctx)
{
    (void)buf;
    (void)len;
    (void)ctx;
    obs_rx++;
}

static void test_observer(void)
{
    checked();
    cxr_observer_t o = { o_status, o_restart, o_rx, NULL };
    cxr_set_observer(&o);
    __wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx);
    __wrap_coex_schm_status_bit_set(2, 1);
    __wrap_coex_schm_status_bit_clear(2, 1);
    restarts(2, 102400);
    uint8_t f[64];
    rx(f, make_seg(f, 1, 2, 3, 0));
    CHECK_EQ(obs_status, 2);
    CHECK_EQ(obs_restart, 2);
    CHECK_EQ(obs_rx, 1);
    cxr_set_observer(NULL);
    restarts(1, 102400);
    CHECK_EQ(obs_restart, 2);
}

static void test_force_api(void)
{
    CHECK(strcmp(cxr_force_name(CXR_FORCE_READBACK), "readback") == 0);
    CHECK(strcmp(cxr_force_name(CXR_FORCE_COUNT), "?") == 0);
    CHECK(cxr_test_force(CXR_FORCE_WATCH, true));
    checked();
    CHECK_EQ(cxr_pointer(), CXP_PTR_UNKNOWN);
    CHECK(cxr_test_force(CXR_FORCE_NONE, false));
    CHECK_EQ(cxr_pointer(), CXP_PTR_LIB_STREAM);
    CHECK(!cxr_test_force(CXR_FORCE_COUNT, true));
    CHECK(strcmp(cxr_err_name(CXR_E_READBACK), "readback") == 0);
}

/*
 * One forced guard failure: the path it takes ends with the library's
 * streaming table in force and the part concerned disabled, as a board
 * test of the test switch expects it.
 */
static void run_force(cxr_force_t f)
{
    stub_assoc();
    cxr_init();
    CHECK(cxr_test_force(f, true));
    cxp_check_result_t res;
    bool table_check = f == CXR_FORCE_VERSION || f == CXR_FORCE_IMAGE || f == CXR_FORCE_POINTER ||
                       f == CXR_FORCE_GETTERS;
    CHECK(cxr_selfcheck_table(&res, NULL));
    if (table_check) {
        CHECK(res.failed != CXP_CHK_OK);
        CHECK(res.disable & CXP_DIS_TABLE);
        CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_E_ABSENT);
        CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
        return;
    }
    CHECK_EQ(res.failed, CXP_CHK_OK);

    cxr_selfcheck_wifi(&res);
    bool wifi_check = f == CXR_FORCE_INTERVAL || f == CXR_FORCE_PM || f == CXR_FORCE_IDLE ||
                      f == CXR_FORCE_LEAD_DEFAULT || f == CXR_FORCE_DTIM;
    if (wifi_check) {
        CHECK(res.failed != CXP_CHK_OK);
        CHECK(res.disable & CXP_DIS_LEAD);
        CHECK(!(res.disable & CXP_DIS_TABLE));
        /* The table still installs; the lead is never written. */
        bool lead = true;
        CHECK_EQ(cxr_install(3, 12, 2500, &lead), CXR_OK);
        CHECK(!lead);
        CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
        uint32_t bi;
        uint8_t dtim;
        cxr_read_assoc(&bi, &dtim);
        CHECK_EQ(dtim, 0);
        cxr_remove();
        CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
        return;
    }
    CHECK_EQ(res.failed, CXP_CHK_OK);

    __wrap_esp_wifi_internal_reg_rxcb(WIFI_IF_STA, netif_rx);
    cxr_assoc_mark();
    restarts(5, 102400);
    uint8_t fr[64];
    rx(fr, make_seg(fr, 1, 2, 3, 0));
    cxr_selfcheck_hooks(true, &res);
    if (f == CXR_FORCE_HOOK_RESTART || f == CXR_FORCE_HOOK_RX) {
        CHECK_EQ(res.failed, f == CXR_FORCE_HOOK_RESTART ? CXP_CHK_HOOK_RESTART : CXP_CHK_HOOK_RX);
        CHECK_EQ(cxr_install(3, 12, 2500, NULL), CXR_E_ABSENT);
        CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
        return;
    }
    CHECK_EQ(res.failed, CXP_CHK_OK);

    bool lead = false;
    cxr_err_t e = cxr_install(3, 12, 2500, &lead);
    if (f == CXR_FORCE_READBACK) {
        CHECK_EQ(e, CXR_E_READBACK);
        CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
        CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
        CHECK(cxr_disabled() & CXP_DIS_TABLE);
        return;
    }
    CHECK_EQ(e, CXR_OK);
    CHECK(lead);
    restarts(8, 307200);
    uint32_t d[CXP_BEHAV_DIST_MAX];
    unsigned n = cxr_restart_dists(d, CXP_BEHAV_DIST_MAX);
    cxp_behav_t b = cxp_behaviour_eval(d, n, 3, 102400, true);
    cxp_watch_t w = { 0, 0 };
    cxp_watch_res_t wr = cxp_watch_step(&w, true, cxr_pointer());
    if (f == CXR_FORCE_BEHAVIOUR) {
        CHECK_EQ(b, CXP_BEHAV_PERIOD);
        /* The caller removes; the stream goes on on the library's table. */
        cxr_remove();
    } else if (f == CXR_FORCE_WATCH) {
        CHECK_EQ(b, CXP_BEHAV_OK);
        CHECK_EQ(wr, CXP_WATCH_FAIL);
        cxr_disable(CXP_DIS_TABLE);
        CHECK(cxr_disabled() & CXP_DIS_TABLE);
    } else {
        CHECK(0); /* every value is handled above */
    }
    CHECK(coex_schm_env.table == CXR_STREAM_TABLE);
    CHECK_EQ(stub_rd32(g_pm, CXR_PM_LEAD), 5000);
    CHECK_EQ(stub_lock_depth, 0);
}

typedef struct {
    const char *name;
    void (*fn)(void);
} tcase_t;

static const tcase_t cases[] = {
    { "presence", test_presence },
    { "selfcheck_table", test_selfcheck_table },
    { "selfcheck_table_real", test_selfcheck_table_real },
    { "selfcheck_wifi", test_selfcheck_wifi },
    { "selfcheck_hooks", test_selfcheck_hooks },
    { "hook_rx_dead", test_hook_rx_dead },
    { "install", test_install },
    { "install_busy", test_install_busy },
    { "lock_priority", test_lock_priority },
    { "lead_follows_table", test_lead_follows_table },
    { "lock_fail", test_lock_fail },
    { "readback", test_readback },
    { "reinstall", test_reinstall },
    { "pointer", test_pointer },
    { "dists", test_dists },
    { "lead_pm_closed", test_lead_pm_closed },
    { "lead_cfg", test_lead_cfg },
    { "lead_running", test_lead_running },
    { "lead_restore_foreign", test_lead_restore_foreign },
    { "tap", test_tap },
    { "observer", test_observer },
    { "force_api", test_force_api },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <case>\n", argv[0]);
        return 2;
    }
    if (strncmp(argv[1], "force_", 6) == 0) {
        for (int f = CXR_FORCE_NONE + 1; f < CXR_FORCE_COUNT; f++) {
            if (strcmp(argv[1] + 6, cxr_force_name((cxr_force_t)f)) == 0) {
                run_force((cxr_force_t)f);
                return check_result(argv[1]);
            }
        }
    }
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (strcmp(argv[1], cases[i].name) == 0) {
            cases[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
