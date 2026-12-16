/*
 * spk_link: see spk_link.h.
 */

#include "spk_link.h"

#include <string.h>

const char *spk_cap_name(spk_cap_t c)
{
    static const char *const k_names[SPK_CAP_COUNT] = {
        "model", "firmware", "serial", "battery", "volume", "eq_preset", "eq_curve", "hq_codec", "firmware2",
        "noise_mode",
    };
    return (unsigned)c < SPK_CAP_COUNT ? k_names[c] : "?";
}

const char *spk_cell_name(spk_cell_t c)
{
    static const char *const k_names[SPK_CELL_COUNT] = { "battery", "left", "right", "case" };
    return (unsigned)c < SPK_CELL_COUNT ? k_names[c] : "?";
}

spk_battery_cell_t *spk_cells_find(spk_value_t *v, spk_cell_t cell)
{
    if (v == NULL || v->kind != SPK_VAL_CELLS) {
        return NULL;
    }
    for (unsigned i = 0; i < v->n && i < SPK_VAL_CELLS_MAX; i++) {
        if (v->cells[i].cell == (uint8_t)cell) {
            return &v->cells[i];
        }
    }
    return NULL;
}

bool spk_cells_put(spk_value_t *v, spk_cell_t cell, int percent, spk_charging_t charging)
{
    if (v == NULL || (unsigned)cell >= SPK_CELL_COUNT || percent < 0 || percent > 100 ||
        (unsigned)charging > SPK_CHG_YES) {
        return false;
    }
    if (v->kind != SPK_VAL_CELLS) {
        memset(v, 0, sizeof(*v));
        v->kind = SPK_VAL_CELLS;
    }
    spk_battery_cell_t *e = spk_cells_find(v, cell);
    if (e == NULL) {
        if (v->n >= SPK_VAL_CELLS_MAX) {
            return false;
        }
        e = &v->cells[v->n++];
        e->cell = (uint8_t)cell;
    }
    e->percent = (uint8_t)percent;
    e->charging = (uint8_t)charging;
    return true;
}

spk_cap_t spk_cap_by_name(const char *name)
{
    for (int c = 0; name != NULL && c < SPK_CAP_COUNT; c++) {
        if (strcmp(name, spk_cap_name((spk_cap_t)c)) == 0) {
            return (spk_cap_t)c;
        }
    }
    return SPK_CAP_COUNT;
}

const char *spk_set_result_name(spk_set_result_t r)
{
    static const char *const k_names[] = {
        "confirmed", "unconfirmed", "not-supported", "out-of-range", "no-link",
        "no-state", "timeout", "refused", "failed", "restarting", "blocked",
    };
    return (unsigned)r < sizeof(k_names) / sizeof(k_names[0]) ? k_names[r] : "?";
}

const char *spk_setting_choice_name(const spk_setting_t *s, int v)
{
    for (unsigned i = 0; s != NULL && s->kind == SPK_SET_KIND_CHOICE && s->choices != NULL && i < s->n_choices; i++) {
        if (s->choices[i].id == v) {
            return s->choices[i].name;
        }
    }
    return NULL;
}

static bool in_steps(const spk_setting_t *s, int v)
{
    return s->step >= 1 && v >= s->min && v <= s->max && (v - s->min) % s->step == 0;
}

bool spk_setting_check(const spk_setting_t *s, const spk_setval_t *v)
{
    if (s == NULL || v == NULL) {
        return false;
    }
    switch (s->kind) {
    case SPK_SET_KIND_INT:
        return v->n == 1 && in_steps(s, v->v[0]);
    case SPK_SET_KIND_CHOICE:
        for (unsigned i = 0; v->n == 1 && s->choices != NULL && i < s->n_choices; i++) {
            if (s->choices[i].id == v->v[0]) {
                return true;
            }
        }
        return false;
    case SPK_SET_KIND_BANDS:
        if (s->n_bands == 0 || s->n_bands > SPK_VAL_LIST_MAX || v->n != s->n_bands) {
            return false;
        }
        for (unsigned i = 0; i < v->n; i++) {
            if (!in_steps(s, v->v[i])) {
                return false;
            }
        }
        return true;
    default:
        return false;
    }
}

int spk_setting_compare(const spk_setting_t *s, const spk_setval_t *v, const spk_state_t *st)
{
    if (s == NULL || v == NULL || st == NULL || s->cap >= SPK_CAP_COUNT || !(st->valid & SPK_CAP_BIT(s->cap))) {
        return -1;
    }
    const spk_value_t *cur = &st->v[s->cap];
    if (s->kind == SPK_SET_KIND_INT || s->kind == SPK_SET_KIND_CHOICE) {
        if (cur->kind != SPK_VAL_INT || v->n != 1) {
            return -1;
        }
        return cur->i.v == v->v[0];
    }
    if (s->kind == SPK_SET_KIND_BANDS) {
        if (cur->kind != SPK_VAL_LIST || cur->n > SPK_VAL_LIST_MAX) {
            return -1;
        }
        if (cur->n != v->n) {
            return 0;
        }
        for (unsigned i = 0; i < v->n; i++) {
            if (cur->list[i] != v->v[i]) {
                return 0;
            }
        }
        return 1;
    }
    return -1;
}

/* True when rq is the address of an element of d's request table. */
static bool in_table(const spk_driver_t *d, const spk_request_t *rq)
{
    if (d->requests == NULL || d->n_requests == 0 || rq == NULL) {
        return false;
    }
    uintptr_t base = (uintptr_t)d->requests;
    uintptr_t p = (uintptr_t)rq;
    if (p < base || p >= base + (uintptr_t)d->n_requests * sizeof(spk_request_t)) {
        return false;
    }
    return (p - base) % sizeof(spk_request_t) == 0;
}

/* A write row with everything the gate needs: a setting for exactly the capability it names and an encoder. */
static bool write_row_complete(const spk_request_t *rq)
{
    return SPK_WRITE && rq->dir == SPK_REQ_WRITE && rq->setting != NULL && rq->encode != NULL &&
           rq->setting->cap < SPK_CAP_COUNT && rq->caps == SPK_CAP_BIT(rq->setting->cap);
}

spk_send_t spk_link_send(spk_link_t *l, const spk_request_t *rq, const spk_setval_t *v, int *tr_err)
{
    if (tr_err) {
        *tr_err = 0;
    }
    if (l == NULL) {
        return SPK_SEND_REFUSED;
    }
    const spk_driver_t *d = l->drv;
    if (d == NULL || !in_table(d, rq)) {
        l->refused++;
        return SPK_SEND_REFUSED;
    }
    uint8_t payload[SPK_PAYLOAD_MAX];
    size_t plen = 0;
    if (rq->dir == SPK_REQ_READ) {
        if (v != NULL) {
            l->refused++;
            return SPK_SEND_REFUSED;
        }
    } else {
        if (!write_row_complete(rq) || v == NULL) {
            l->refused++;
            return SPK_SEND_REFUSED;
        }
        if (!spk_setting_check(rq->setting, v)) {
            l->refused++;
            return SPK_SEND_RANGE;
        }
        plen = rq->encode(rq, v, l->note, payload, sizeof(payload));
        if (plen == 0 || plen > sizeof(payload)) {
            l->refused++;
            return SPK_SEND_RANGE;
        }
    }
    uint8_t tx[SPK_TX_MAX];
    size_t n = d->build ? d->build(rq, plen ? payload : NULL, plen, tx, sizeof(tx)) : 0;
    if (n == 0 || n > sizeof(tx)) {
        return SPK_SEND_BUILD;
    }
    if (l->tr == NULL || l->tr->send == NULL) {
        if (tr_err) {
            *tr_err = -1;
        }
        return SPK_SEND_IO;
    }
    memcpy(l->last_tx, tx, n);
    l->last_tx_len = n;
    int err = l->tr->send(tx, n);
    if (err != 0) {
        if (tr_err) {
            *tr_err = err;
        }
        return SPK_SEND_IO;
    }
    return SPK_SEND_OK;
}

size_t spk_link_plan(const spk_driver_t *d, uint32_t caps, bool diagnostic, const spk_request_t **out,
                     size_t max)
{
    size_t n = 0;
    if (d == NULL || d->requests == NULL) {
        return 0;
    }
    for (size_t i = 0; i < d->n_requests && n < max; i++) {
        const spk_request_t *rq = &d->requests[i];
        if (rq->dir != SPK_REQ_READ) {
            continue;
        }
        if ((rq->caps & caps) != 0 || (diagnostic && rq->caps == 0)) {
            out[n++] = rq;
        }
    }
    return n;
}

void spk_link_caps(const spk_driver_t *d, uint32_t *supported, uint32_t *settable)
{
    uint32_t r = 0, w = 0;
    for (size_t i = 0; d != NULL && d->requests != NULL && i < d->n_requests; i++) {
        const spk_request_t *rq = &d->requests[i];
        if (rq->dir == SPK_REQ_READ) {
            r |= rq->caps;
        } else if (write_row_complete(rq)) {
            w |= rq->caps;
        }
    }
    if (supported) {
        *supported = r;
    }
    if (settable) {
        *settable = w;
    }
}

const spk_request_t *spk_link_write_row(const spk_driver_t *d, spk_cap_t cap)
{
    for (size_t i = 0; d != NULL && d->requests != NULL && i < d->n_requests; i++) {
        const spk_request_t *rq = &d->requests[i];
        if (write_row_complete(rq) && rq->setting->cap == (uint8_t)cap) {
            return rq;
        }
    }
    return NULL;
}

int spk_link_row_index(const spk_driver_t *d, const spk_request_t *rq)
{
    return d != NULL && in_table(d, rq) ? (int)(rq - d->requests) : -1;
}

static bool opt_answered(const spk_driver_t *d, const spk_request_t *rq, uint32_t opt_ok)
{
    const int i = spk_link_row_index(d, rq);
    return i < 0 || !rq->optional || rq->dir != SPK_REQ_READ || (unsigned)i >= SPK_ROWS_MAX ||
           (opt_ok & (1u << i)) != 0;
}

bool spk_link_available(const spk_driver_t *d, const spk_request_t *rq, uint32_t opt_ok)
{
    if (d == NULL || !in_table(d, rq)) {
        return false;
    }
    if (rq->dir == SPK_REQ_READ) {
        return opt_answered(d, rq, opt_ok);
    }
    const spk_request_t *rd = rq->confirm_op ? spk_link_read_row(d, rq->confirm_op) : NULL;
    return rd == NULL || opt_answered(d, rd, opt_ok);
}

void spk_link_caps_avail(const spk_driver_t *d, uint32_t opt_ok, uint32_t *supported, uint32_t *settable)
{
    uint32_t r = 0, w = 0;
    for (size_t i = 0; d != NULL && d->requests != NULL && i < d->n_requests; i++) {
        const spk_request_t *rq = &d->requests[i];
        if (!spk_link_available(d, rq, opt_ok)) {
            continue;
        }
        if (rq->dir == SPK_REQ_READ) {
            r |= rq->caps;
        } else if (write_row_complete(rq)) {
            w |= rq->caps;
        }
    }
    if (supported) {
        *supported = r;
    }
    if (settable) {
        *settable = w;
    }
}

const spk_request_t *spk_link_write_row_avail(const spk_driver_t *d, spk_cap_t cap, uint32_t opt_ok)
{
    const spk_request_t *rq = spk_link_write_row(d, cap);
    return rq != NULL && spk_link_available(d, rq, opt_ok) ? rq : NULL;
}

static uint32_t opt_bit(const spk_driver_t *d, const spk_request_t *rq)
{
    const int i = spk_link_row_index(d, rq);
    return i >= 0 && rq->optional && rq->dir == SPK_REQ_READ && (unsigned)i < SPK_ROWS_MAX ? 1u << i : 0;
}

spk_opt_step_t spk_opt_step(const spk_driver_t *d, const spk_request_t *rq, const spk_opt_t *o)
{
    const uint32_t bit = opt_bit(d, rq);
    if (bit == 0 || (o->ok & bit) != 0) {
        return SPK_OPT_SEND;
    }
    return (o->tried & bit) != 0 ? SPK_OPT_SKIP : SPK_OPT_FIRST;
}

void spk_opt_record(const spk_driver_t *d, const spk_request_t *rq, spk_opt_t *o, bool answered)
{
    const uint32_t bit = opt_bit(d, rq);
    o->tried |= bit;
    o->ok |= answered ? bit : 0;
}

const spk_request_t *spk_link_read_row(const spk_driver_t *d, uint16_t op)
{
    for (size_t i = 0; d != NULL && d->requests != NULL && i < d->n_requests; i++) {
        if (d->requests[i].dir == SPK_REQ_READ && d->requests[i].op == op) {
            return &d->requests[i];
        }
    }
    return NULL;
}
