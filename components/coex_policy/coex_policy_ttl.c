/*
 * Tick-tock, pure part (coex_policy_tt.h): no ESP-IDF, tested on the host.
 */

#include "coex_policy_tt.h"

uint32_t ctt_prefill(uint32_t win_us, uint32_t pkt_us, uint32_t margin, uint32_t cap)
{
    if (cap == 0) {
        return 0;
    }
    if (pkt_us == 0) {
        return 1;
    }
    uint64_t n = ((uint64_t)win_us + pkt_us - 1u) / pkt_us + margin;
    if (n < 1) {
        n = 1;
    }
    return n > cap ? cap : (uint32_t)n;
}

bool ctt_phase(int64_t now, int64_t rst, uint32_t wend, uint32_t period, uint32_t *to_close, uint32_t *to_open)
{
    *to_close = 0;
    *to_open = 0;
    if (wend == 0 || period == 0 || wend >= period || rst <= 0 || now < rst) {
        return false;
    }
    uint32_t el = (uint32_t)((uint64_t)(now - rst) % period);
    *to_open = period - el;
    if (el < wend) {
        *to_close = wend - el;
        return true;
    }
    return false;
}

ctt_dec_t ctt_enc(bool open, uint32_t have, uint32_t target, uint32_t lw)
{
    if (!open) {
        return have < target ? CTT_GO : CTT_WAIT;
    }
    return have < lw ? CTT_LOW : CTT_WAIT;
}

ctt_dec_t ctt_dec(bool open, uint32_t fill, uint32_t lw)
{
    if (!open) {
        return CTT_GO;
    }
    return fill < lw ? CTT_LOW : CTT_WAIT;
}

bool ctt_want(bool proven_in_force, int force)
{
    if (force >= 0) {
        return force > 0;
    }
    return proven_in_force;
}
