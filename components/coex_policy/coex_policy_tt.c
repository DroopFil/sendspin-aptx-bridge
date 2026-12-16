/*
 * Tick-tock, radio side (CONFIG_BRIDGE_COEX_POLICY_TICKTOCK; coex_policy_tt.h).
 *
 * The policy's task says once a step whether tick-tock is active
 * (ctt_follow()); the radio part publishes the window of the own table in
 * force once a second (ctt_window()). The encoder (bt_source, core 1) and
 * the decoder's hand-off (the Sendspin player) ask coex_tt_enc() and
 * coex_tt_gate(), which read the phase of the window from the last scheme
 * restart. The network task's core is changed by a FreeRTOS hook while the
 * task is switched out (coex_policy_tt_trace.h).
 *
 * Static internal RAM: the state below, a few dozen octets. The encoder's
 * ring of packets prepared ahead is allocated by bt_source for a stream
 * above 48 kHz.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "coex_policy.h"
#include "coex_policy_tt.h"

#define TT_CORE 1   /* the network task's core while active */

typedef struct {                /* 64-bit member first: no padding */
    uint64_t dec_wait_us;
    uint32_t starts;            /* times it became active */
    uint32_t enc_in;            /* packets prepared inside a window (all) */
    uint32_t enc_low;           /* of which below the encoder's low-water mark */
    uint32_t dec_wait;          /* waits of the decoder's hand-off begun */
    uint32_t dec_low;           /* hand-offs inside the window below the pipe's mark */
    uint32_t target;            /* last pre-fill target */
} tt_cnt_t;

static volatile bool s_active;
static volatile uint32_t s_end, s_period;   /* own table's window and period, us (0: none) */
static int s_force = -1;
static int s_home = -1;                     /* the network task's own core (-1: not read yet) */
static tt_cnt_t s_c;

/* Core request of the network task (the hook reads these). */
static DRAM_ATTR void *volatile s_core_tcb;
static DRAM_ATTR volatile int8_t s_core_want;

static bool phase(int64_t now, uint32_t *to_close, uint32_t *wend)
{
    uint32_t e = s_end, per = s_period, to_open;
    *wend = e;
    return ctt_phase(now, cxr_last_restart_us(), e, per, to_close, &to_open);
}

int coex_tt_enc(int64_t now_us, uint32_t have, uint32_t pkt_us, uint32_t cap, uint32_t *target)
{
    uint32_t to_close, wend;
    if (!s_active || s_period == 0) {
        *target = 1;
        return have < 1 ? CTT_GO : CTT_WAIT;
    }
    bool open = phase(now_us, &to_close, &wend);
    uint32_t tg = ctt_prefill(wend, pkt_us, CTT_MARGIN, cap);
    s_c.target = tg;
    *target = tg;
    ctt_dec_t d = ctt_enc(open, have, tg, CTT_ENC_LW);
    if (have == 0 && d == CTT_WAIT) {
        d = open ? CTT_LOW : CTT_GO; /* never without a packet for the next slot */
    }
    if (open && d != CTT_WAIT) {
        s_c.enc_in++;
        if (d == CTT_LOW) {
            s_c.enc_low++;
        }
    }
    return (int)d;
}

uint32_t coex_tt_gate(unsigned who, uint32_t fill, uint32_t lw, bool again)
{
    if (!s_active || who != 0) {
        return 0;
    }
    uint32_t to_close, wend;
    bool open = phase(esp_timer_get_time(), &to_close, &wend);
    ctt_dec_t d = ctt_dec(open, fill, lw);
    if (d == CTT_GO) {
        return 0;
    }
    if (d == CTT_LOW) {
        s_c.dec_low++;
        return 0;
    }
    uint32_t w = to_close < CTT_WAIT_MAX_US ? to_close : CTT_WAIT_MAX_US;
    if (!again) {
        s_c.dec_wait++;
    }
    s_c.dec_wait_us += w;
    return w;
}

bool coex_tt_phase(int64_t now_us, bool *open, uint32_t *since_open_us, uint32_t *to_open_us, uint32_t *win_us)
{
    uint32_t to_close, wend, to_open;
    *open = false;
    *since_open_us = 0;
    *to_open_us = 0;
    *win_us = 0;
    if (!s_active || s_period == 0) {
        return false;
    }
    wend = s_end;
    bool o = ctt_phase(now_us, cxr_last_restart_us(), wend, s_period, &to_close, &to_open);
    if (to_open == 0) {
        return false; /* no restart seen yet */
    }
    *open = o;
    *since_open_us = o ? wend - to_close : 0;
    *to_open_us = to_open;
    *win_us = wend;
    return true;
}

#if CONFIG_BT_SOURCE_ACKWIN
bool coex_tt_where(int64_t now_us, uint32_t *pos_us, uint32_t *win_us, uint32_t *period_us)
{
    uint32_t wend = s_end, per = s_period, to_close, to_open;
    if (!s_active || per == 0 || wend >= per) {
        return false;
    }
    bool o = ctt_phase(now_us, cxr_last_restart_us(), wend, per, &to_close, &to_open);
    if (to_open == 0 || to_open > per) {
        return false; /* no restart seen yet */
    }
    *pos_us = o ? wend - to_close : per - to_open;
    *win_us = wend;
    *period_us = per;
    return true;
}
#endif

void ctt_window(uint32_t own_end_us, uint32_t own_period_us)
{
    s_end = own_end_us;
    s_period = own_period_us;
}

void IRAM_ATTR ctt_core_req(void *tcb, void *core_id)
{
    if (tcb != NULL && tcb == s_core_tcb) {
        *(BaseType_t *)core_id = (BaseType_t)s_core_want;
        s_core_tcb = NULL;
    }
}

bool ctt_tcpip_core(int c)
{
    TaskHandle_t h = xTaskGetHandle("tcpip");
    if (h == NULL) {
        return false;
    }
    if (s_home < 0) {
        BaseType_t home = xTaskGetCoreID(h);
        s_home = home == tskNO_AFFINITY ? 0 : (int)home;
    }
    if ((int)xTaskGetCoreID(h) == c) {
        return true;
    }
    s_core_want = (int8_t)c;
    s_core_tcb = h;
    /* Applied at the task's next switch-out; it blocks often. */
    for (int i = 0; i < 50 && s_core_tcb != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return true;
}

void ctt_follow(bool proven_in_force)
{
    bool want = ctt_want(proven_in_force, s_force);
    if (want == s_active) {
        return;
    }
    if (want) {
        s_c.starts++;
        (void)ctt_tcpip_core(TT_CORE);
        s_active = true;
    } else {
        s_active = false;
        if (s_home >= 0) {
            (void)ctt_tcpip_core(s_home);
        }
    }
}

bool ctt_active(void)
{
    return s_active;
}

bool ctt_ever(void)
{
    return s_c.starts > 0;
}

void ctt_force(int force)
{
    s_force = force < 0 ? -1 : force > 0 ? 1 : 0;
}

void ctt_text(char *buf, size_t len)
{
    TaskHandle_t h = xTaskGetHandle("tcpip");
    snprintf(buf, len,
             "act=%d%s starts=%" PRIu32 " end=%" PRIu32 " period=%" PRIu32 " target=%" PRIu32 " enc_in=%" PRIu32
             " enc_low=%" PRIu32 " dec_wait=%" PRIu32 "/%" PRIu32 "ms dec_low=%" PRIu32 " tcpip=core%d",
             (int)s_active, s_force < 0 ? "" : s_force > 0 ? "(forced on)" : "(forced off)", s_c.starts, s_end,
             s_period, s_c.target, s_c.enc_in, s_c.enc_low, s_c.dec_wait, (uint32_t)(s_c.dec_wait_us / 1000u),
             s_c.dec_low, h != NULL ? (int)xTaskGetCoreID(h) : -1);
}
