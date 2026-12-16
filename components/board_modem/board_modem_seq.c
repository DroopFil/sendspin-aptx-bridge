/*
 * The modem switch-off decision sequence (board_modem.h). No ESP-IDF
 * dependencies: the host tests drive it with a scripted modem.
 */
#include "board_modem.h"

#include <stddef.h>

static int answers(const bm_ops_t *ops, uint32_t timeout_ms)
{
    return ops->cmd(ops->ctx, "AT", timeout_ms) != BM_REPLY_NONE;
}

bm_result_t board_modem_off_sequence(const bm_ops_t *ops)
{
    int alive = 0;
    for (unsigned i = 0; i < BM_PROBE_TRIES && !alive; i++) {
        alive = answers(ops, BM_PROBE_TIMEOUT_MS);
    }
    if (!alive) {
        return BM_SILENT;
    }

    /* Radio off first, so the modem stops transmitting even if the
     * power-down is refused; the power-down is sent whatever the first
     * command answered. */
    (void)ops->cmd(ops->ctx, "AT+CFUN=0", BM_CFUN_TIMEOUT_MS);
    (void)ops->cmd(ops->ctx, "AT+CPOF", BM_POWEROFF_TIMEOUT_MS);

    unsigned silent = 0;
    for (unsigned i = 0; i < BM_CHECK_ROUNDS; i++) {
        ops->sleep_ms(ops->ctx, BM_CHECK_PAUSE_MS);
        if (answers(ops, BM_CHECK_TIMEOUT_MS)) {
            silent = 0;
        } else if (++silent >= BM_CHECK_SILENT_NEEDED) {
            return BM_SWITCHED_OFF;
        }
    }
    return BM_STILL_ON;
}

bm_result_t board_modem_probe(const bm_ops_t *ops, int scan_rates, uint32_t *rate_out)
{
    static const uint32_t rates[] = BM_SCAN_RATES;
    if (rate_out != NULL) {
        *rate_out = BM_RATE_DEFAULT;
    }
    if (ops->set_rate != NULL && ops->set_rate(ops->ctx, BM_RATE_DEFAULT) != 0) {
        return BM_NOT_CHECKED;
    }
    bm_result_t r = board_modem_off_sequence(ops);
    if (r != BM_SILENT || !scan_rates || ops->set_rate == NULL) {
        return r;
    }
    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        if (ops->set_rate(ops->ctx, rates[i]) != 0) {
            continue;
        }
        if (answers(ops, BM_SCAN_TIMEOUT_MS)) {
            if (rate_out != NULL) {
                *rate_out = rates[i];
            }
            return board_modem_off_sequence(ops);
        }
    }
    return BM_SILENT;
}

void bm_history_note(bm_history_t *h, bm_result_t r, uint32_t rate, uint32_t now_ms)
{
    h->last = r;
    h->last_rate = rate;
    h->last_ms = now_ms;
    h->probes++;
    if (r == BM_SWITCHED_OFF || r == BM_STILL_ON) {
        h->answered++;
    }
}

const char *board_modem_result_name(bm_result_t r)
{
    switch (r) {
    case BM_SILENT:
        return "off";
    case BM_SWITCHED_OFF:
        return "was-on,switched-off";
    case BM_STILL_ON:
        return "still-on";
    case BM_NOT_CHECKED:
    default:
        return "not-checked";
    }
}
