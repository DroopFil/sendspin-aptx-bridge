/*
 * Host tests for components/speaker_ctl/drivers/spk_drv_soundcore.c: the
 * device-information reply turned into the uniform state, values out of
 * range, the explanation of unknown fields, unrequested frames, and a
 * request-reply transcript through the sending layer and the driver's frame
 * cutter in several split patterns, the write rows (encoders byte-exact
 * against the documented layout, their bounds, the read-back that confirms
 * them) and the checksummed variant's lack of write rows. Frames are
 * synthetic (fixtures.h and the builders below). Usage: test_spk_drv_soundcore <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fixtures.h"
#include "spk_driver.h"
#include "spk_link.h"

extern const spk_driver_t spk_drv_soundcore;
extern const spk_driver_t spk_drv_soundcore_sum;

static const spk_driver_t *const D = &spk_drv_soundcore;

#define B(c) SPK_CAP_BIT(c)
#define DEVINFO_CAPS                                                                          \
    (B(SPK_CAP_FIRMWARE) | B(SPK_CAP_SERIAL) | B(SPK_CAP_BATTERY) | B(SPK_CAP_VOLUME) | \
     B(SPK_CAP_EQ_PRESET) | B(SPK_CAP_EQ_CURVE))

/* Cuts every frame out of data with the driver's own cutter, decoding each
 * into st; returns the number of frames. */
static unsigned feed(const spk_driver_t *d, spk_rx_t *rx, const uint8_t *data, size_t len, spk_state_t *st,
                     spk_frame_t *last, uint8_t *out)
{
    unsigned n = 0;
    spk_rx_push(rx, data, len);
    for (;;) {
        spk_frame_t f;
        spk_parse_t r = d->next(rx, &f, out, SPK_FRAME_MAX);
        if (r == SPK_PARSE_NEED_MORE) {
            break;
        }
        if (r == SPK_PARSE_OK) {
            d->decode(&f, st);
        }
        if (last) {
            *last = f;
        }
        n++;
    }
    return n;
}

/* A device-information reply with a modified payload. */
static size_t devinfo_with(uint8_t *out, size_t at, uint8_t v)
{
    memcpy(out, fx_reply_devinfo, sizeof(fx_reply_devinfo));
    out[FX_DEVINFO_PAYLOAD_OFF + at] = v;
    return sizeof(fx_reply_devinfo);
}

/* A reply frame with any command and payload, no checksum. */
static size_t make_reply(uint8_t *out, uint16_t cmd, const uint8_t *payload, size_t plen)
{
    static const uint8_t mk[5] = { 0x09, 0xFF, 0x00, 0x00, 0x01 };
    size_t n = 9 + plen;
    memcpy(out, mk, 5);
    out[5] = (uint8_t)cmd;
    out[6] = (uint8_t)(cmd >> 8);
    out[7] = (uint8_t)n;
    out[8] = (uint8_t)(n >> 8);
    memcpy(&out[9], payload, plen);
    return n;
}

static void decode_fixture(spk_state_t *st)
{
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_rx_reset(&rx);
    memset(st, 0, sizeof(*st));
    CHECK_EQ(feed(D, &rx, fx_reply_devinfo, sizeof(fx_reply_devinfo), st, NULL, out), 1);
}

static void test_parse_device_info(void)
{
    spk_state_t st;
    decode_fixture(&st);
    CHECK_EQ(st.valid, DEVINFO_CAPS);
    /* One battery: a single cell of the device itself, charging not reported. */
    CHECK_EQ(st.v[SPK_CAP_BATTERY].kind, SPK_VAL_CELLS);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 1);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].cells[0].cell, SPK_CELL_MAIN);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].cells[0].percent, 60);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].cells[0].charging, SPK_CHG_UNKNOWN);
    CHECK_EQ(st.v[SPK_CAP_VOLUME].i.v, 9);
    CHECK_EQ(st.v[SPK_CAP_VOLUME].i.min, 0);
    CHECK_EQ(st.v[SPK_CAP_VOLUME].i.max, 16);
    CHECK_EQ(st.v[SPK_CAP_FIRMWARE].kind, SPK_VAL_TEXT);
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "01.23") == 0);
    CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "TESTSERIAL000001") == 0);
    CHECK_EQ(st.v[SPK_CAP_EQ_PRESET].i.v, 0xFF);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].kind, SPK_VAL_LIST);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].n, 9);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].list[0], -30);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].list[3], 0);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].list[8], 50);

    /* The model is not in the reply: it comes from the match rule. */
    CHECK(!(st.valid & B(SPK_CAP_MODEL)));

    /* Text fields: NUL padding ends the text, non-printables become '?'. */
    uint8_t fr[sizeof(fx_reply_devinfo)];
    memcpy(fr, fx_reply_devinfo, sizeof(fr));
    fr[FX_DEVINFO_PAYLOAD_OFF + 10 + 4] = 0x00;
    fr[FX_DEVINFO_PAYLOAD_OFF + 5 + 1] = 0x07;
    spk_frame_t f = { .id = 0x0101, .payload = &fr[9], .payload_len = 36, .frame_len = sizeof(fr) };
    memset(&st, 0, sizeof(st));
    CHECK(D->decode(&f, &st));
    CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "TEST") == 0);
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "0?.23") == 0);

    /* A longer payload (a revision may append fields) still decodes. */
    uint8_t longer[sizeof(fx_reply_devinfo) + 5];
    memcpy(longer, fx_reply_devinfo, sizeof(fx_reply_devinfo));
    memset(&longer[sizeof(fx_reply_devinfo)], 0xA0, 5);
    f.payload = &longer[9];
    f.payload_len = 41;
    memset(&st, 0, sizeof(st));
    CHECK(D->decode(&f, &st));
    CHECK_EQ(st.valid, DEVINFO_CAPS);
}

static void test_short_payload(void)
{
    spk_frame_t f = { .id = 0x0101, .payload = &fx_reply_devinfo[9], .payload_len = 35 };
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    st.valid = B(SPK_CAP_BATTERY);
    st.v[SPK_CAP_BATTERY].i.v = 42;
    CHECK(!D->decode(&f, &st));
    f.payload_len = 0;
    CHECK(!D->decode(&f, &st));
    f.payload = NULL;
    f.payload_len = 36;
    CHECK(!D->decode(&f, &st));
    /* State untouched. */
    CHECK_EQ(st.valid, B(SPK_CAP_BATTERY));
    CHECK_EQ(st.v[SPK_CAP_BATTERY].i.v, 42);
}

static void test_decode_out_of_range(void)
{
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    uint8_t fr[sizeof(fx_reply_devinfo)];
    spk_state_t st;

    /* Battery step above 5. */
    size_t n = devinfo_with(fr, 1, 6);
    decode_fixture(&st);
    spk_rx_reset(&rx);
    feed(D, &rx, fr, n, &st, NULL, out);
    CHECK_EQ(st.valid, DEVINFO_CAPS & ~B(SPK_CAP_BATTERY));

    /* A band above 12. */
    n = devinfo_with(fr, 27 + 4, 13);
    decode_fixture(&st);
    spk_rx_reset(&rx);
    feed(D, &rx, fr, n, &st, NULL, out);
    CHECK_EQ(st.valid, DEVINFO_CAPS & ~B(SPK_CAP_EQ_CURVE));

    /* Volume above 16. */
    n = devinfo_with(fr, 2, 17);
    decode_fixture(&st);
    spk_rx_reset(&rx);
    feed(D, &rx, fr, n, &st, NULL, out);
    CHECK_EQ(st.valid, DEVINFO_CAPS & ~B(SPK_CAP_VOLUME));
}

static void test_eq_helpers(void)
{
    CHECK(strcmp(D->value_name(SPK_CAP_EQ_PRESET, 0), "bass-off") == 0);
    CHECK(strcmp(D->value_name(SPK_CAP_EQ_PRESET, 4), "original") == 0);
    CHECK(strcmp(D->value_name(SPK_CAP_EQ_PRESET, 0xFF), "custom") == 0);
    CHECK(D->value_name(SPK_CAP_EQ_PRESET, 5) == NULL);
    CHECK(D->value_name(SPK_CAP_EQ_PRESET, 0xFE) == NULL);
    CHECK(D->value_name(SPK_CAP_VOLUME, 0) == NULL);

    CHECK_EQ(D->eq_bands, 9);
    CHECK_EQ(D->eq_band_hz[0], 80);
    CHECK_EQ(D->eq_band_hz[8], 12000);

    /* Raw 0, 6 and 12 are -6, 0 and +6 dB (tenths of a dB in the state). */
    uint8_t fr[sizeof(fx_reply_devinfo)];
    memcpy(fr, fx_reply_devinfo, sizeof(fr));
    fr[9 + 27] = 0;
    fr[9 + 28] = 6;
    fr[9 + 29] = 12;
    spk_frame_t f = { .id = 0x0101, .payload = &fr[9], .payload_len = 36 };
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    CHECK(D->decode(&f, &st));
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].list[0], -60);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].list[1], 0);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].list[2], 60);
}

static void test_explain(void)
{
    char line[160];
    spk_frame_t f = { .id = 0x0101, .payload = &fx_reply_devinfo[9], .payload_len = 36 };
    CHECK(D->explain(&f, line, sizeof(line)) > 0);
    CHECK(strcmp(line, "unknown [0]=01 [3]=02 [4]=03") == 0);

    uint8_t longer[36 + 2];
    memcpy(longer, &fx_reply_devinfo[9], 36);
    longer[36] = 0xAB;
    longer[37] = 0xCD;
    f.payload = longer;
    f.payload_len = sizeof(longer);
    D->explain(&f, line, sizeof(line));
    CHECK(strcmp(line, "unknown [0]=01 [3]=02 [4]=03, 2 octets after the known layout: ab cd") == 0);

    f.payload_len = 10;
    D->explain(&f, line, sizeof(line));
    CHECK(strstr(line, "shorter than the known layout") != NULL);

    spk_frame_t e = { .id = 0x0105, .payload = &fx_reply_extinfo[9], .payload_len = 32 };
    D->explain(&e, line, sizeof(line));
    CHECK(strcmp(line, "32 octets, layout unknown") == 0);

    spk_frame_t u = { .id = 0x0301, .payload = &fx_unrequested[9], .payload_len = 1 };
    CHECK_EQ(D->explain(&u, line, sizeof(line)), 0);
    /* A tiny buffer is never overrun. */
    char tiny[8];
    f.payload_len = 36;
    f.payload = &fx_reply_devinfo[9];
    D->explain(&f, tiny, sizeof(tiny));
    CHECK(strlen(tiny) < sizeof(tiny));
}

static void test_ignores_unrequested(void)
{
    spk_state_t st, before;
    decode_fixture(&st);
    before = st;
    static const uint16_t ids[] = { 0x0102, 0x0201, 0x0301 };
    uint8_t fr[32];
    static const uint8_t one[] = { 0x01 };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        size_t n = make_reply(fr, ids[i], one, sizeof(one));
        spk_frame_t f = { .id = ids[i], .payload = &fr[9], .payload_len = 1, .frame_len = n };
        CHECK(!D->decode(&f, &st));
        CHECK(memcmp(&st, &before, sizeof(st)) == 0);
    }
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_rx_reset(&rx);
    CHECK_EQ(feed(D, &rx, fx_unrequested, sizeof(fx_unrequested), &st, NULL, out), 1);
    CHECK(memcmp(&st, &before, sizeof(st)) == 0);
}

/* --- Transcript ---------------------------------------------------------- */

static uint8_t s_sent[64];
static size_t s_sent_len;

static int rec_send(const uint8_t *data, size_t len)
{
    memcpy(s_sent, data, len);
    s_sent_len = len;
    return 0;
}

static const spk_transport_t k_rec = { .name = "recorder", .send = rec_send };

static void test_transcript(void)
{
    /* Reply delivered in pieces of 1, 2, 7, 9, 44 and 45 octets, preceded
     * by an unrequested frame. */
    static const size_t pieces[] = { 1, 2, 7, 9, 44, 45 };
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    const spk_request_t *plan[4];
    CHECK_EQ(spk_link_plan(D, B(SPK_CAP_BATTERY), false, plan, 4), 1);
    const spk_request_t *rq = plan[0];

    for (size_t p = 0; p < sizeof(pieces) / sizeof(pieces[0]); p++) {
        spk_link_t l = { .drv = D, .tr = &k_rec };
        spk_state_t st;
        memset(&st, 0, sizeof(st));
        spk_link_caps_avail(D, 0, &st.supported, &st.settable);   /* the optional read has not answered */
        CHECK_EQ(spk_link_send(&l, rq, NULL, NULL), SPK_SEND_OK);
        CHECK_EQ(s_sent_len, sizeof(fx_req_devinfo));
        CHECK(memcmp(s_sent, fx_req_devinfo, s_sent_len) == 0);

        uint8_t stream[sizeof(fx_unrequested) + sizeof(fx_reply_devinfo)];
        memcpy(stream, fx_unrequested, sizeof(fx_unrequested));
        memcpy(&stream[sizeof(fx_unrequested)], fx_reply_devinfo, sizeof(fx_reply_devinfo));
        spk_rx_reset(&rx);
        bool answered = false;
        for (size_t at = 0; at < sizeof(stream); at += pieces[p]) {
            size_t n = sizeof(stream) - at < pieces[p] ? sizeof(stream) - at : pieces[p];
            spk_rx_push(&rx, &stream[at], n);
            for (;;) {
                spk_frame_t f;
                spk_parse_t r = D->next(&rx, &f, out, sizeof(out));
                if (r == SPK_PARSE_NEED_MORE) {
                    break;
                }
                CHECK_EQ(r, SPK_PARSE_OK);
                D->decode(&f, &st);
                if (D->is_reply(rq, &f)) {
                    CHECK(!answered);
                    answered = true;
                } else {
                    CHECK_EQ(f.id, 0x0301);
                }
            }
        }
        CHECK(answered);
        CHECK_EQ(rx.skipped, 0);
        CHECK_EQ(st.valid, DEVINFO_CAPS);
        CHECK_EQ(st.v[SPK_CAP_BATTERY].cells[0].percent, 60);
        CHECK_EQ(st.supported, DEVINFO_CAPS);
        CHECK_EQ(st.settable, B(SPK_CAP_VOLUME) | B(SPK_CAP_EQ_PRESET) | B(SPK_CAP_EQ_CURVE));
    }

    /* The checksummed variant appends the sum to the same request. */
    spk_link_t ls = { .drv = &spk_drv_soundcore_sum, .tr = &k_rec };
    CHECK_EQ(spk_link_send(&ls, rq, NULL, NULL), SPK_SEND_OK);
    CHECK_EQ(s_sent_len, sizeof(fx_req_devinfo) + 1);
    CHECK_EQ(s_sent[7], 10);
    uint8_t sum = 0;
    for (size_t i = 0; i < sizeof(fx_req_devinfo); i++) {
        sum = (uint8_t)(sum + fx_req_devinfo[i]);
    }
    CHECK_EQ(s_sent[9], (uint8_t)(sum + 1));   /* the length octet grew by one */
    CHECK_EQ(spk_drv_soundcore_sum.n_match, 0);
}

/* --- Writes ---------------------------------------------------------------- */

static uint8_t w_sent[64];
static size_t w_sent_len;
static unsigned w_sends;

static int w_send(const uint8_t *data, size_t len)
{
    w_sends++;
    memcpy(w_sent, data, len);
    w_sent_len = len;
    return 0;
}

static const spk_transport_t k_wrec = { .name = "recorder", .send = w_send };

static spk_setval_t one(int v)
{
    spk_setval_t x;
    memset(&x, 0, sizeof(x));
    x.n = 1;
    x.v[0] = (int16_t)v;
    return x;
}

static spk_setval_t bands(const int *db10, unsigned n)
{
    spk_setval_t x;
    memset(&x, 0, sizeof(x));
    x.n = (uint8_t)n;
    for (unsigned i = 0; i < n; i++) {
        x.v[i] = (int16_t)db10[i];
    }
    return x;
}

/* Sends v through the gate with the write row of cap; returns the gate's result. */
static spk_send_t send_set(const spk_driver_t *d, spk_cap_t cap, const spk_setval_t *v)
{
    spk_link_t l = { .drv = d, .tr = &k_wrec };
    w_sends = 0;
    w_sent_len = 0;
    return spk_link_send(&l, spk_link_write_row(d, cap), v, NULL);
}

static void test_encode_writes(void)
{
    spk_setval_t v = one(9);
    CHECK_EQ(send_set(D, SPK_CAP_VOLUME, &v), SPK_SEND_OK);
    CHECK_EQ(w_sent_len, sizeof(fx_req_set_volume9));
    CHECK(memcmp(w_sent, fx_req_set_volume9, sizeof(fx_req_set_volume9)) == 0);

    v = one(1);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_PRESET, &v), SPK_SEND_OK);
    CHECK_EQ(w_sent_len, sizeof(fx_req_set_preset1));
    CHECK(memcmp(w_sent, fx_req_set_preset1, sizeof(fx_req_set_preset1)) == 0);

    v = one(0xFF);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_PRESET, &v), SPK_SEND_OK);
    CHECK(memcmp(w_sent, fx_req_set_custom, sizeof(fx_req_set_custom)) == 0);

    static const int curve[9] = { -60, -30, 0, 10, 20, 30, 40, 50, 60 };
    v = bands(curve, 9);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_CURVE, &v), SPK_SEND_OK);
    CHECK_EQ(w_sent_len, sizeof(fx_req_set_curve));
    CHECK(memcmp(w_sent, fx_req_set_curve, sizeof(fx_req_set_curve)) == 0);

    /* Every write row names the device-information read as its confirmation. */
    for (size_t i = 0; i < D->n_requests; i++) {
        const spk_request_t *rq = &D->requests[i];
        if (rq->dir == SPK_REQ_WRITE) {
            CHECK(rq->encode != NULL);
            CHECK(rq->setting != NULL);
            CHECK_EQ(rq->caps, B(rq->setting->cap));
            CHECK_EQ(rq->confirm_op, rq->op == 0xFF01 ? 0x7F01 : 0x0101);
            CHECK(spk_link_read_row(D, rq->confirm_op) != NULL);
        }
    }
    /* Writes are not in the table under any other code: power-off, pairing, reset. */
    for (size_t i = 0; i < D->n_requests; i++) {
        uint16_t op = D->requests[i].op;
        CHECK(op == 0x0101 || op == 0x0105 || op == 0x7F01 || op == 0x8101 || op == 0x8102 || op == 0x8302 ||
              op == 0xFF01);
    }
}

static void test_write_bounds(void)
{
    static const int ok[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const int too_high[9] = { 0, 0, 0, 0, 70, 0, 0, 0, 0 };
    static const int half_step[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 25 };
    static const int too_low[9] = { -70, 0, 0, 0, 0, 0, 0, 0, 0 };
    spk_setval_t v;

    v = one(17);
    CHECK_EQ(send_set(D, SPK_CAP_VOLUME, &v), SPK_SEND_RANGE);
    v = one(-1);
    CHECK_EQ(send_set(D, SPK_CAP_VOLUME, &v), SPK_SEND_RANGE);
    v = one(16);
    CHECK_EQ(send_set(D, SPK_CAP_VOLUME, &v), SPK_SEND_OK);
    v = one(0);
    CHECK_EQ(send_set(D, SPK_CAP_VOLUME, &v), SPK_SEND_OK);
    v = one(5);
    v.n = 2;   /* an integer setting takes one value */
    CHECK_EQ(send_set(D, SPK_CAP_VOLUME, &v), SPK_SEND_RANGE);

    v = one(5);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_PRESET, &v), SPK_SEND_RANGE);
    v = one(0xFE);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_PRESET, &v), SPK_SEND_RANGE);
    v = one(-1);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_PRESET, &v), SPK_SEND_RANGE);

    v = bands(ok, 8);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_CURVE, &v), SPK_SEND_RANGE);
    v = bands(ok, 9);
    v.n = 10;
    CHECK_EQ(send_set(D, SPK_CAP_EQ_CURVE, &v), SPK_SEND_RANGE);
    v = bands(too_high, 9);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_CURVE, &v), SPK_SEND_RANGE);
    v = bands(too_low, 9);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_CURVE, &v), SPK_SEND_RANGE);
    v = bands(half_step, 9);
    CHECK_EQ(send_set(D, SPK_CAP_EQ_CURVE, &v), SPK_SEND_RANGE);
    CHECK_EQ(w_sends, 0);

    /* The encoders check on their own too, called directly. */
    uint8_t pl[16];
    const spk_request_t *row = spk_link_write_row(D, SPK_CAP_EQ_CURVE);
    v = bands(too_high, 9);
    CHECK_EQ(row->encode(row, &v, NULL, pl, sizeof(pl)), 0);
    v = bands(ok, 9);
    CHECK_EQ(row->encode(row, &v, NULL, pl, sizeof(pl)), 9);
    CHECK_EQ(row->encode(row, &v, NULL, pl, 8), 0);   /* no room */
    CHECK_EQ(pl[0], 6);
    row = spk_link_write_row(D, SPK_CAP_VOLUME);
    v = one(17);
    CHECK_EQ(row->encode(row, &v, NULL, pl, sizeof(pl)), 0);
}

static void test_presets_described(void)
{
    const spk_request_t *row = spk_link_write_row(D, SPK_CAP_EQ_PRESET);
    CHECK(row != NULL);
    const spk_setting_t *s = row->setting;
    CHECK_EQ(s->kind, SPK_SET_KIND_CHOICE);
    CHECK_EQ(s->n_choices, 6);
    for (unsigned i = 0; i < s->n_choices; i++) {
        /* The names the read side uses are the names the write side offers. */
        CHECK(strcmp(D->value_name(SPK_CAP_EQ_PRESET, s->choices[i].id), s->choices[i].name) == 0);
    }
    const spk_setting_t *c = spk_link_write_row(D, SPK_CAP_EQ_CURVE)->setting;
    CHECK_EQ(c->kind, SPK_SET_KIND_BANDS);
    CHECK_EQ(c->n_bands, 9);
    CHECK(c->band_hz == D->eq_band_hz);
    CHECK_EQ(c->min, -60);
    CHECK_EQ(c->max, 60);
    CHECK_EQ(c->step, 10);
    const spk_setting_t *vol = spk_link_write_row(D, SPK_CAP_VOLUME)->setting;
    CHECK_EQ(vol->kind, SPK_SET_KIND_INT);
    CHECK_EQ(vol->min, 0);
    CHECK_EQ(vol->max, 16);
    CHECK(spk_link_write_row(D, SPK_CAP_BATTERY) == NULL);
}

/* The device-information reply read back after a write confirms it or not. */
static void test_confirm_by_readback(void)
{
    spk_state_t st;
    decode_fixture(&st);   /* preset custom, curve -3..+5 dB, volume 9 */
    const spk_setting_t *ps = spk_link_write_row(D, SPK_CAP_EQ_PRESET)->setting;
    const spk_setting_t *cs = spk_link_write_row(D, SPK_CAP_EQ_CURVE)->setting;
    const spk_setting_t *vs = spk_link_write_row(D, SPK_CAP_VOLUME)->setting;

    spk_setval_t v = one(0xFF);
    CHECK_EQ(spk_setting_compare(ps, &v, &st), 1);
    v = one(1);
    CHECK_EQ(spk_setting_compare(ps, &v, &st), 0);
    v = one(9);
    CHECK_EQ(spk_setting_compare(vs, &v, &st), 1);
    static const int fx_curve[9] = { -30, -20, -10, 0, 10, 20, 30, 40, 50 };
    v = bands(fx_curve, 9);
    CHECK_EQ(spk_setting_compare(cs, &v, &st), 1);
    v.v[4] = 0;
    CHECK_EQ(spk_setting_compare(cs, &v, &st), 0);

    /* A reply whose curve is out of the known layout confirms nothing. */
    uint8_t fr[sizeof(fx_reply_devinfo)];
    devinfo_with(fr, 27 + 4, 13);
    spk_frame_t f = { .id = 0x0101, .payload = &fr[9], .payload_len = 36 };
    memset(&st, 0, sizeof(st));
    CHECK(D->decode(&f, &st));
    v = bands(fx_curve, 9);
    CHECK_EQ(spk_setting_compare(cs, &v, &st), -1);

    /* An echo of the write code counts as the write's reply; the read-back does not. */
    const spk_request_t *row = spk_link_write_row(D, SPK_CAP_EQ_PRESET);
    spk_frame_t echo = { .id = 0x8102 };
    spk_frame_t rb = { .id = 0x0101 };
    CHECK(D->is_reply(row, &echo));
    CHECK(!D->is_reply(row, &rb));
}

/* The checksummed variant serves other models of the family, whose setting
 * codes and layouts differ: it has the read rows only. */
/* The LDAC switch by analogy: an optional read, and a switch offered only once that read has answered. */
static void test_ldac_optional(void)
{
    const spk_request_t *rd = spk_link_read_row(D, 0x7F01);
    CHECK(rd != NULL && rd->optional && rd->dir == SPK_REQ_READ);
    CHECK_EQ(rd->caps, B(SPK_CAP_HQ_CODEC));
    spk_link_t l = { .drv = D, .tr = &k_wrec };
    w_sends = 0;
    CHECK_EQ(spk_link_send(&l, rd, NULL, NULL), SPK_SEND_OK);
    CHECK_EQ(w_sent_len, sizeof(fx_req_ldac_state));
    CHECK(memcmp(w_sent, fx_req_ldac_state, sizeof(fx_req_ldac_state)) == 0);
    /* Its reply in the one-octet layout decodes; anything else does not. */
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    spk_rx_reset(&rx);
    CHECK_EQ(feed(D, &rx, fx_reply_ldac_on, sizeof(fx_reply_ldac_on), &st, NULL, out), 1);
    CHECK_EQ(st.valid, B(SPK_CAP_HQ_CODEC));
    CHECK_EQ(st.v[SPK_CAP_HQ_CODEC].i.v, 1);
    CHECK(strcmp(D->value_name(SPK_CAP_HQ_CODEC, 1), "LDAC") == 0);
    static const uint8_t two[2] = { 0x01, 0x00 };
    spk_frame_t f = { .id = 0x7F01, .payload = two, .payload_len = 2 };
    CHECK(!D->decode(&f, &st));
    f.payload_len = 0;
    CHECK(!D->decode(&f, &st));
    /* Not offered until the read answered; then the switch. */
    uint32_t sup = 0, set = 0;
    spk_link_caps_avail(D, 0, &sup, &set);
    CHECK_EQ(sup & B(SPK_CAP_HQ_CODEC), 0);
    CHECK_EQ(set & B(SPK_CAP_HQ_CODEC), 0);
    CHECK(spk_link_write_row_avail(D, SPK_CAP_HQ_CODEC, 0) == NULL);
    const uint32_t ok = 1u << spk_link_row_index(D, rd);
    spk_link_caps_avail(D, ok, &sup, &set);
    CHECK(sup & B(SPK_CAP_HQ_CODEC));
    const spk_request_t *row = spk_link_write_row_avail(D, SPK_CAP_HQ_CODEC, ok);
    CHECK(row != NULL);
    CHECK_EQ(row->setting->flags, SPK_SET_F_RESTARTS | SPK_SET_F_CODECS | SPK_SET_F_ACK_RESTARTS);
    CHECK_EQ(row->confirm_op, 0x7F01);
    spk_setval_t v = one(1);
    CHECK_EQ(send_set(D, SPK_CAP_HQ_CODEC, &v), SPK_SEND_OK);
    CHECK_EQ(w_sent_len, sizeof(fx_req_set_ldac_on));
    CHECK(memcmp(w_sent, fx_req_set_ldac_on, sizeof(fx_req_set_ldac_on)) == 0);
    v = one(0);
    CHECK_EQ(send_set(D, SPK_CAP_HQ_CODEC, &v), SPK_SEND_OK);
    CHECK(memcmp(w_sent, fx_req_set_ldac_off, sizeof(fx_req_set_ldac_off)) == 0);
    v = one(2);
    CHECK_EQ(send_set(D, SPK_CAP_HQ_CODEC, &v), SPK_SEND_RANGE);
    /* The checksummed variant has no such row: other models use other codes. */
    CHECK(spk_link_read_row(&spk_drv_soundcore_sum, 0x7F01) == NULL);
}

static void test_sum_variant_reads_only(void)
{
    const spk_driver_t *S = &spk_drv_soundcore_sum;
    uint32_t sup = 0, set = 1;
    spk_link_caps(S, &sup, &set);
    CHECK_EQ(set, 0);
    CHECK(sup != 0);
    for (size_t i = 0; i < S->n_requests; i++) {
        CHECK_EQ(S->requests[i].dir, SPK_REQ_READ);
    }
    for (int c = 0; c < SPK_CAP_COUNT; c++) {
        CHECK(spk_link_write_row(S, (spk_cap_t)c) == NULL);
    }
    /* The plain driver's write row is not a row of this table. */
    spk_link_t l = { .drv = S, .tr = &k_wrec };
    spk_setval_t v = one(1);
    w_sends = 0;
    CHECK_EQ(spk_link_send(&l, spk_link_write_row(D, SPK_CAP_EQ_PRESET), &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(w_sends, 0);
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "parse_device_info", test_parse_device_info },
    { "short_payload", test_short_payload },
    { "decode_out_of_range", test_decode_out_of_range },
    { "eq_helpers", test_eq_helpers },
    { "explain", test_explain },
    { "ignores_unrequested", test_ignores_unrequested },
    { "transcript", test_transcript },
    { "encode_writes", test_encode_writes },
    { "write_bounds", test_write_bounds },
    { "presets_described", test_presets_described },
    { "confirm_by_readback", test_confirm_by_readback },
    { "sum_variant_reads_only", test_sum_variant_reads_only },
    { "ldac_optional", test_ldac_optional },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(s_tests) / sizeof(s_tests[0]); ++i) {
        if (strcmp(argv[1], s_tests[i].name) == 0) {
            s_tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
