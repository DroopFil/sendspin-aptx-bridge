/*
 * Stub symbols for the host build of coex_policy_radio.c; see
 * radio_stubs.h. The getters behave as the library's do at the pinned
 * commit (coex_policy_libs.h): under the lock, period count of the active
 * table, pointer to phase i or NULL.
 */

#include "radio_stubs.h"

#include <string.h>

#include "freertos/task.h"

int64_t stub_now_us;
bool stub_lock_fail;
int stub_lock_depth;
unsigned stub_lock_calls;
uint8_t stub_getter_lie;
const char *stub_version = "2.0.0";
const uint8_t *stub_lib_choice;
unsigned stub_status_calls, stub_restart_calls, stub_freed;
void (*stub_in_getter)(void);
wifi_rxcb_t stub_rxcb;
UBaseType_t stub_task_prio = 3;
UBaseType_t stub_lock_prio_min = configMAX_PRIORITIES;

volatile cxr_schm_env_t coex_schm_env;
volatile uint8_t g_pm[CXR_PM_SIZE] __attribute__((aligned(8)));
volatile uint8_t g_pm_cfg[CXR_PM_CFG_SIZE] __attribute__((aligned(8)));

/* Every table carries the pinned streaming image; only the addresses tell
 * them apart. */
#define STUB_TABLE_DEF(n) const uint8_t coex_schm_##n[10] = { 0x02, 0x01, 0x28, 0x03, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x04 };
CXR_LIB_TABLES(STUB_TABLE_DEF)

int64_t esp_timer_get_time(void)
{
    return stub_now_us;
}

int coex_schm_lock(void)
{
    stub_lock_calls++;
    if (stub_task_prio < stub_lock_prio_min) {
        stub_lock_prio_min = stub_task_prio;
    }
    if (stub_lock_fail) {
        return 0x103;
    }
    stub_lock_depth++;
    return 0;
}

void coex_schm_unlock(void)
{
    stub_lock_depth--;
}

uint8_t coex_schm_curr_period_get(void)
{
    if (coex_schm_lock() != 0) {
        return 1;
    }
    const uint8_t *t = coex_schm_env.table;
    uint8_t p = t != NULL ? (uint8_t)(t[1] + stub_getter_lie) : 1;
    coex_schm_unlock();
    if (stub_in_getter != NULL) {
        stub_in_getter();
    }
    return p;
}

void *coex_schm_get_phase_by_idx(int i)
{
    if (coex_schm_lock() != 0) {
        return NULL;
    }
    const uint8_t *t = coex_schm_env.table;
    void *r = (t != NULL && i >= 0 && i < t[0]) ? (void *)(uintptr_t)(t + 2 + 4 * i) : NULL;
    coex_schm_unlock();
    return r;
}

uint32_t coex_schm_interval_get(void)
{
    return coex_schm_env.interval;
}

uint8_t coex_schm_flexible_period_get(void)
{
    return coex_schm_env.rest[58 - 16];
}

const char *coex_version_get(void)
{
    return stub_version;
}

void __real_coex_schm_status_bit_set(uint32_t type, uint32_t status)
{
    (void)type;
    (void)status;
    stub_status_calls++;
    coex_schm_env.table = stub_lib_choice;
}

void __real_coex_schm_status_bit_clear(uint32_t type, uint32_t status)
{
    (void)type;
    (void)status;
    stub_status_calls++;
    coex_schm_env.table = stub_lib_choice;
}

int __real_coex_schm_process_restart(void)
{
    stub_restart_calls++;
    coex_schm_env.phase_idx = 0;
    return 0;
}

esp_err_t __real_esp_wifi_internal_reg_rxcb(wifi_interface_t ifx, wifi_rxcb_t fn)
{
    if (ifx == WIFI_IF_STA) {
        stub_rxcb = fn;
    }
    return ESP_OK;
}

void esp_wifi_internal_free_rx_buffer(void *buffer)
{
    (void)buffer;
    stub_freed++;
}

void stub_assoc(void)
{
    coex_schm_env.table = CXR_STREAM_TABLE;
    coex_schm_env.interval = 1024;
    coex_schm_env.rest[58 - 16] = 1;
    stub_lib_choice = CXR_STREAM_TABLE;
    g_pm[CXR_PM_OPEN] = 1;
    g_pm[CXR_PM_DTIM] = 2;
    stub_wr32(g_pm, CXR_PM_BI, 102400);
    stub_wr32(g_pm, CXR_PM_IDLE, 102400);
    stub_wr32(g_pm, CXR_PM_LEAD, 5000);
    stub_wr32(g_pm_cfg, CXR_CFG_LEAD, 5000);
}
