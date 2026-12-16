/* Logic of the completion record of the Bluetooth send path (bt_ackwin.h). */

#include "bt_ackwin.h"

#include <string.h>

static const uint16_t s_lat_edge[ACKW_LAT_BINS] = { 0, 1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192 };

static uint32_t clamp_bin(uint32_t v, uint32_t n)
{
    return v < n ? v : n - 1u;
}

uint32_t ackw_lat_edge_ms(unsigned i)
{
    return i < ACKW_LAT_BINS ? s_lat_edge[i] : 0u;
}

static unsigned lat_bin(uint32_t lat_us)
{
    uint32_t ms = lat_us / 1000u;
    unsigned b = 0;
    while (b + 1u < ACKW_LAT_BINS && ms >= s_lat_edge[b + 1u]) {
        b++;
    }
    return b;
}

void ackw_init(ackw_t *a, uint32_t edge_ms)
{
    memset(a, 0, sizeof(*a));
    a->handle = 0xffffu;
    a->edge_ms = edge_ms;
}

void ackw_forget(ackw_t *a)
{
    a->head = 0;
    a->count = 0;
}

void ackw_clear(ackw_t *a)
{
    memset(&a->st, 0, sizeof(a->st));
    a->win_bt_open_us = 0;
    a->win_done = 0;
    a->win_last_backlog = false;
}

unsigned ackw_where_done(uint32_t pos_us, uint32_t win_us, uint32_t per_us, uint32_t lat_us)
{
    uint64_t end = (uint64_t)pos_us + lat_us; /* position of the completion, unwrapped */
    if (end < per_us) {
        return 0u;
    }
    if (end < (uint64_t)per_us + win_us) {
        return 1u;
    }
    return 2u;
}

void ackw_sent(ackw_t *a, uint16_t handle, uint16_t len, uint32_t t_us, bool have_pos, uint32_t pos_us,
               uint32_t win_us, uint32_t per_us)
{
    bool media = len >= ACKW_MEDIA_MIN;
    if (media) {
        a->handle = handle; /* the audio link */
    }
    if (handle != a->handle) {
        return;
    }
    a->st.sent++;
    if (media) {
        a->st.sent_media++;
    }
    if (media) {
        a->st.depth[clamp_bin(a->count, ACKW_DEPTH_BINS)]++;
    }
    if (a->count >= ACKW_FIFO) {
        a->st.fifo_full++;
        return;
    }
    ackw_ent_t *e = &a->fifo[(a->head + a->count) % ACKW_FIFO];
    a->count++;
    e->t_us = t_us;
    e->len = len;
    if (have_pos && per_us > 0 && win_us < per_us && pos_us < per_us) {
        e->pos_us = pos_us;
        e->win_us = win_us;
        e->per_us = per_us;
    } else {
        e->pos_us = e->win_us = e->per_us = 0;
        if (media) {
            a->st.no_pos++;
        }
    }
}

/* The Bluetooth part that held the previous completions is over: its counts. */
static void close_window(ackw_t *a)
{
    ackw_stats_t *st = &a->st;
    st->windows++;
    st->perwin[clamp_bin(a->win_done, ACKW_PERWIN)]++;
    uint32_t last = a->win_last_t_us - a->win_bt_open_us;
    uint32_t gap = a->win_bt_len_us > last ? (a->win_bt_len_us - last) / 1000u : 0u;
    if (a->win_last_backlog) {
        st->end_gap_backlog[clamp_bin(gap, ACKW_GAP_BINS)]++;
    } else {
        st->end_gap_empty[clamp_bin(gap, ACKW_GAP_BINS)]++;
    }
    /* By the part's length (rounded to ms): the share in force then. */
    uint32_t len_ms = (a->win_bt_len_us + 500u) / 1000u;
    ackw_len_t *l = NULL;
    for (unsigned i = 0; i < ACKW_LENS; i++) {
        if (st->lens[i].parts != 0 && st->lens[i].len_ms == len_ms) {
            l = &st->lens[i];
            break;
        }
        if (st->lens[i].parts == 0) {
            l = &st->lens[i];
            l->len_ms = len_ms;
            break;
        }
    }
    if (l == NULL) {
        st->lens_other++;
        return;
    }
    l->parts++;
    l->done += a->win_done;
    if (a->win_last_backlog) {
        l->busy_parts++;
        l->busy_done += a->win_done;
    }
}

/* One audio completion at t_us, with the packets still in the controller after it. */
static void count_window(ackw_t *a, uint32_t t_us, bool have_pos, uint32_t pos_us, uint32_t win_us, uint32_t per_us)
{
    if (!have_pos) {
        return;
    }
    if (pos_us < win_us) {
        a->st.done_in_wifi++;
        return;
    }
    uint32_t opened = t_us - (pos_us - win_us);
    /* The same Bluetooth part within a millisecond of jitter of the restart time. */
    uint32_t d = opened - a->win_bt_open_us;
    bool same = a->win_bt_open_us != 0 && (d < 1000u || d > 0xffffffffu - 1000u);
    if (!same) {
        if (a->win_bt_open_us != 0) {
            close_window(a);
        }
        a->win_bt_open_us = opened != 0 ? opened : 1u;
        a->win_bt_len_us = per_us - win_us;
        a->win_done = 0;
        a->st.first_gap[clamp_bin((pos_us - win_us) / 1000u, ACKW_GAP_BINS)]++;
    }
    uint32_t k = clamp_bin(a->win_done, ACKW_K);
    a->st.k_n[k]++;
    a->st.k_int_us[k] += a->win_done == 0 ? pos_us - win_us : t_us - a->win_last_t_us;
    a->st.k_depth[k] += a->count;
    a->win_done++;
    a->win_last_t_us = t_us;
    a->win_last_backlog = a->count > 0;
}

void ackw_done(ackw_t *a, uint16_t handle, uint16_t n, uint32_t t_us, bool have_pos, uint32_t pos_us,
               uint32_t win_us, uint32_t per_us)
{
    if (handle != a->handle) {
        return;
    }
    for (uint16_t i = 0; i < n; i++) {
        /* A hand-over left without its completion (a link that went, a
         * report lost) would shift every later match: dropped once old. */
        while (a->count > 0 && t_us - a->fifo[a->head].t_us > ACKW_STALE_US) {
            a->head = (a->head + 1u) % ACKW_FIFO;
            a->count--;
            a->st.stale++;
        }
        if (a->count == 0) {
            a->st.unmatched++;
            continue;
        }
        ackw_ent_t *e = &a->fifo[a->head];
        a->head = (a->head + 1u) % ACKW_FIFO;
        a->count--;
        a->st.done++;
        if (e->len < ACKW_MEDIA_MIN) {
            continue;
        }
        a->st.done_media++;
        count_window(a, t_us, have_pos, pos_us, win_us, per_us);
        uint32_t lat = t_us - e->t_us;
        a->st.lat_hist[lat_bin(lat)]++;
        if (lat > a->st.lat_max_us) {
            a->st.lat_max_us = lat;
        }
        if (e->per_us == 0) {
            continue;
        }
        uint32_t bin_ms = (e->per_us / 1000u + ACKW_POS_BINS - 1u) / ACKW_POS_BINS;
        if (bin_ms == 0) {
            bin_ms = 1;
        }
        a->st.pos_bin_ms = bin_ms;
        ackw_bin_t *b = &a->st.pos[clamp_bin(e->pos_us / (bin_ms * 1000u), ACKW_POS_BINS)];
        b->n++;
        b->lat_ms_sum += (lat + 500u) / 1000u;
        if (e->pos_us < e->win_us) {
            a->st.in_wifi_n++;
            continue;
        }
        unsigned w = ackw_where_done(e->pos_us, e->win_us, e->per_us, lat);
        if (w >= 1u) {
            b->after_open++;
        }
        if (w == 2u) {
            b->into_next_bt++;
        }
        uint32_t bt_len = e->per_us - e->win_us;
        uint32_t left = e->per_us - e->pos_us;
        uint32_t into = e->pos_us - e->win_us;
        if (left <= a->edge_ms * 1000u) {
            a->st.edge_n++;
            a->st.edge_after += w >= 1u;
            a->st.edge_next_bt += w == 2u;
        } else if (into >= bt_len / 4u && into < bt_len - bt_len / 4u) {
            a->st.mid_n++;
            a->st.mid_after += w >= 1u;
            a->st.mid_next_bt += w == 2u;
        }
    }
}
