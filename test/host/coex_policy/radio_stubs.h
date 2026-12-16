/*
 * Stub symbols of the closed libraries and of ESP-IDF for the host build of
 * coex_policy_radio.c (radio_stubs.c): the scheme state, the lock, the
 * getters, the tables, the power-management state, the __real_ functions
 * behind the link-time wrappers and the clock. The tests set the variables
 * below to play the library's part.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "coex_policy_libs.h"
#include "esp_private/wifi.h"

extern int64_t stub_now_us;
extern bool stub_lock_fail;        /* coex_schm_lock() fails (no semaphore) */
extern int stub_lock_depth;        /* taken minus given */
extern unsigned stub_lock_calls;
extern uint8_t stub_getter_lie;    /* added to the period the getter reports */
extern const char *stub_version;
/* The table the library selects at a status-bit call. */
extern const uint8_t *stub_lib_choice;
extern unsigned stub_status_calls, stub_restart_calls, stub_freed;
/* Called inside coex_schm_curr_period_get(), to let a test change the table
 * between the getters. */
extern void (*stub_in_getter)(void);
/* The callback the real registration received. */
extern wifi_rxcb_t stub_rxcb;

/* A plausible associated state: beacon interval 102.4 ms, DTIM 2, power
 * management attached, lead at its default, the streaming table in force. */
void stub_assoc(void);

/* The wrappers, as the linker would route the callers to them. */
void __wrap_coex_schm_status_bit_set(uint32_t type, uint32_t status);
void __wrap_coex_schm_status_bit_clear(uint32_t type, uint32_t status);
int __wrap_coex_schm_process_restart(void);
esp_err_t __wrap_esp_wifi_internal_reg_rxcb(wifi_interface_t ifx, wifi_rxcb_t fn);

static inline uint32_t stub_rd32(volatile uint8_t *b, unsigned off)
{
    return *(volatile uint32_t *)(b + off);
}

static inline void stub_wr32(volatile uint8_t *b, unsigned off, uint32_t v)
{
    *(volatile uint32_t *)(b + off) = v;
}
