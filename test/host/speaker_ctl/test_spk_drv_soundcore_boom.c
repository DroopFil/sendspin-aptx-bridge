/*
 * Host tests for components/speaker_ctl/drivers/spk_drv_soundcore_boom.c:
 * the requests byte-exact with their sum, the state reply turned into the
 * uniform state, its rejection when the layout does not hold, the
 * unrequested volume report, the volume and equaliser writes byte-exact
 * (a built-in preset, the custom preset from the noted curve, a custom
 * curve) and their bounds, and the choice from the real driver list.
 * Frames are synthetic (fixtures_boom.h). Usage: test_spk_drv_soundcore_boom <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fixtures_boom.h"
#include "spk_driver.h"
#include "spk_link.h"
#include "spk_registry.h"

extern const spk_driver_t spk_drv_soundcore_boom;
extern const spk_driver_t spk_drv_soundcore_earbuds;

static const spk_driver_t *const D = &spk_drv_soundcore_boom;

#define B(c) SPK_CAP_BIT(c)
#define STATE_CAPS (B(SPK_CAP_FIRMWARE) | B(SPK_CAP_SERIAL) | B(SPK_CAP_BATTERY) | B(SPK_CAP_VOLUME) | \
                    B(SPK_CAP_EQ_PRESET) | B(SPK_CAP_EQ_CURVE))

static spk_parse_t feed_one(const uint8_t *data, size_t len, spk_state_t *st, bool *decoded)
{
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_rx_reset(&rx);
    spk_rx_push(&rx, data, len);
    spk_frame_t f;
    spk_parse_t r = D->next(&rx, &f, out, sizeof(out));
    bool d = r == SPK_PARSE_OK && D->decode(&f, st);
    if (decoded) {
        *decoded = d;
    }
    return r;
}

static uint8_t s_tx[64];
static size_t s_tx_len;

static int rec_send(const uint8_t *data, size_t len)
{
    memcpy(s_tx, data, len < sizeof(s_tx) ? len : sizeof(s_tx));
    s_tx_len = len;
    return 0;
}

static const spk_transport_t k_rec = { .name = "recorder", .send = rec_send };

static spk_send_t send_row(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note)
{
    spk_link_t l = { .drv = D, .tr = &k_rec };
    if (note) {
        memcpy(l.note, note, sizeof(l.note));
    }
    s_tx_len = 0;
    return spk_link_send(&l, rq, v, NULL);
}

static spk_setval_t one(int x)
{
    spk_setval_t v = { .n = 1 };
    v.v[0] = (int16_t)x;
    return v;
}

static void resum(uint8_t *fr, size_t len)
{
    unsigned sum = 0;
    for (size_t i = 0; i + 1 < len; i++) {
        sum += fr[i];
    }
    fr[len - 1] = (uint8_t)sum;
}

static void test_build_request(void)
{
    const spk_request_t *rq = spk_link_read_row(D, 0x0601);
    CHECK(rq != NULL);
    CHECK_EQ(rq->caps, STATE_CAPS);
    CHECK_EQ(D->probe_op, 0x0601);
    CHECK_EQ(send_row(rq, NULL, NULL), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxb_req_state));
    CHECK(memcmp(s_tx, fxb_req_state, sizeof(fxb_req_state)) == 0);
    /* No other read: these models do not answer the family's usual state read 0x0101. */
    CHECK(spk_link_read_row(D, 0x0101) == NULL);
    uint32_t sup = 0, set = 0;
    spk_link_caps(D, &sup, &set);
    CHECK_EQ(sup, STATE_CAPS);
    CHECK_EQ(set, SPK_WRITE ? B(SPK_CAP_VOLUME) | B(SPK_CAP_EQ_PRESET) | B(SPK_CAP_EQ_CURVE) : 0u);
    CHECK_EQ(sup & B(SPK_CAP_HQ_CODEC), 0);   /* no LDAC on these models */
}

static void test_state(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    bool dec = false;
    CHECK_EQ(feed_one(fxb_reply_state, sizeof(fxb_reply_state), &st, &dec), SPK_PARSE_OK);
    CHECK(dec);
    CHECK_EQ(st.valid, STATE_CAPS);
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "01.23") == 0);
    CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "3129TESTSERIAL01") == 0);
    const spk_battery_cell_t *c = spk_cells_find(&st.v[SPK_CAP_BATTERY], SPK_CELL_MAIN);
    CHECK(c != NULL);
    CHECK_EQ(c->percent, 80);
    CHECK_EQ(c->charging, SPK_CHG_YES);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 1);
    CHECK_EQ(st.v[SPK_CAP_VOLUME].i.v, 13);
    CHECK_EQ(st.v[SPK_CAP_VOLUME].i.max, 31);
    CHECK_EQ(st.v[SPK_CAP_EQ_PRESET].i.v, 0xFE);
    CHECK(strcmp(D->value_name(SPK_CAP_EQ_PRESET, 0xFE), "custom") == 0);
    CHECK(strcmp(D->value_name(SPK_CAP_EQ_PRESET, 2), "treble-boost") == 0);
    CHECK(D->value_name(SPK_CAP_EQ_PRESET, 4) == NULL);
    static const int16_t curve[9] = { 20, 0, -20, -40, 0, 40, 80, -80, 10 };
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].kind, SPK_VAL_LIST);
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].n, 9);
    CHECK(memcmp(st.v[SPK_CAP_EQ_CURVE].list, curve, sizeof(curve)) == 0);
    CHECK_EQ(D->eq_bands, 9);
    CHECK_EQ(D->eq_band_hz[0], 80);
    CHECK_EQ(D->eq_band_hz[8], 13000);
    /* The curve is noted for selecting the custom preset again. */
    CHECK_EQ(st.note[0], 0x01);
    CHECK(memcmp(&st.note[1], &fxb_reply_state[FXB_HDR + FXB_ST_CURVE], 9) == 0);
    /* explain names the octets that are not capabilities. */
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_rx_reset(&rx);
    spk_rx_push(&rx, fxb_reply_state, sizeof(fxb_reply_state));
    spk_frame_t f;
    CHECK_EQ(D->next(&rx, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK(D->recognise(&f));
    char text[160];
    CHECK(D->explain(&f, text, sizeof(text)) > 0);
    CHECK(strstr(text, "bass boost 1") != NULL);
    CHECK(strstr(text, "after the known layout") == NULL);

    /* One octet more than the known layout, as one model sends it: decoded the same, recognised; only
     * explain mentions the octet. */
    uint8_t fr[sizeof(fxb_reply_state) + 1];
    memcpy(fr, fxb_reply_state, sizeof(fxb_reply_state) - 1);
    fr[7] = (uint8_t)(fr[7] + 1);
    fr[sizeof(fr) - 2] = 0x00;
    resum(fr, sizeof(fr));
    spk_state_t st2;
    memset(&st2, 0, sizeof(st2));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st2, &dec), SPK_PARSE_OK);
    CHECK(dec);
    CHECK_EQ(st2.valid, st.valid);
    CHECK(memcmp(st2.v, st.v, sizeof(st.v)) == 0);
    spk_rx_reset(&rx);
    spk_rx_push(&rx, fr, sizeof(fr));
    CHECK_EQ(D->next(&rx, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK_EQ(f.payload_len, 39);
    CHECK(D->recognise(&f));
    CHECK(D->explain(&f, text, sizeof(text)) > 0);
    CHECK(strstr(text, "; 1 octet after the known layout: 00") != NULL);
}

static void test_layout_rejected(void)
{
    uint8_t fr[sizeof(fxb_reply_state)];
    spk_state_t st;
    bool dec = true;

    /* No version where the layout has it: nothing decoded, not recognised. */
    memcpy(fr, fxb_reply_state, sizeof(fr));
    fr[FXB_HDR + FXB_ST_FIRMWARE + 2] = 'x';
    resum(fr, sizeof(fr));
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, &dec), SPK_PARSE_OK);
    CHECK(!dec);
    CHECK_EQ(st.valid, 0);

    /* Out-of-range octets leave their capability out, the rest stays. */
    memcpy(fr, fxb_reply_state, sizeof(fr));
    fr[FXB_HDR + FXB_ST_VOLUME] = 32;
    fr[FXB_HDR + FXB_ST_PRESET] = 4;
    fr[FXB_HDR + FXB_ST_CURVE + 3] = 161;
    fr[FXB_HDR + FXB_ST_CHARGING] = 7;
    resum(fr, sizeof(fr));
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, &dec), SPK_PARSE_OK);
    CHECK(dec);
    CHECK_EQ(st.valid, B(SPK_CAP_FIRMWARE) | B(SPK_CAP_SERIAL) | B(SPK_CAP_BATTERY));
    CHECK_EQ(spk_cells_find(&st.v[SPK_CAP_BATTERY], SPK_CELL_MAIN)->charging, SPK_CHG_UNKNOWN);
    CHECK_EQ(st.note[0], 0);   /* no curve noted */

    /* One octet short: rejected. A wrong sum: not decoded. */
    static const uint8_t hdr_short[] = { 0x09, 0xFF, 0x00, 0x00, 0x01, 0x01, 0x06, 0x2F, 0x00 };
    uint8_t sh[sizeof(fxb_reply_state) - 1];
    memcpy(sh, hdr_short, sizeof(hdr_short));
    memcpy(&sh[9], &fxb_reply_state[9], 37);
    resum(sh, sizeof(sh));
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(sh, sizeof(sh), &st, &dec), SPK_PARSE_OK);
    CHECK(!dec);
    memcpy(fr, fxb_reply_state, sizeof(fr));
    fr[sizeof(fr) - 1] ^= 0x01;
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, NULL), SPK_PARSE_BAD_CSUM);
    CHECK_EQ(st.valid, 0);
}

static void test_notifications(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    bool dec = false;
    CHECK_EQ(feed_one(fxb_notify_volume7, sizeof(fxb_notify_volume7), &st, &dec), SPK_PARSE_OK);
    CHECK(dec);
    CHECK_EQ(st.valid, B(SPK_CAP_VOLUME));
    CHECK_EQ(st.v[SPK_CAP_VOLUME].i.v, 7);
    /* An empty frame under the write's code is its echo, and changes nothing. */
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_rx_reset(&rx);
    spk_rx_push(&rx, fxb_ack_eq, sizeof(fxb_ack_eq));
    spk_frame_t f;
    CHECK_EQ(D->next(&rx, &f, out, sizeof(out)), SPK_PARSE_OK);
    CHECK(!D->decode(&f, &st));
    if (SPK_WRITE) {
        CHECK(D->is_reply(spk_link_write_row(D, SPK_CAP_EQ_PRESET), &f));
    }
}

static void test_writes(void)
{
    if (!SPK_WRITE) {
        CHECK(spk_link_write_row(D, SPK_CAP_VOLUME) == NULL);
        return;
    }
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    feed_one(fxb_reply_state, sizeof(fxb_reply_state), &st, NULL);

    const spk_request_t *vol = spk_link_write_row(D, SPK_CAP_VOLUME);
    CHECK(vol != NULL && vol->confirm_op == 0x0601);
    spk_setval_t v = one(13);
    CHECK_EQ(send_row(vol, &v, NULL), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxb_req_volume13));
    CHECK(memcmp(s_tx, fxb_req_volume13, sizeof(fxb_req_volume13)) == 0);
    v = one(32);
    CHECK_EQ(send_row(vol, &v, NULL), SPK_SEND_RANGE);

    const spk_request_t *pre = spk_link_write_row(D, SPK_CAP_EQ_PRESET);
    CHECK(pre != NULL && pre->op == 0x8201 && pre->confirm_op == 0x0601);
    v = one(1);
    CHECK_EQ(send_row(pre, &v, st.note), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxb_req_preset1));
    CHECK(memcmp(s_tx, fxb_req_preset1, sizeof(fxb_req_preset1)) == 0);
    v = one(0xFE);
    CHECK_EQ(send_row(pre, &v, st.note), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxb_req_custom));
    CHECK(memcmp(s_tx, fxb_req_custom, sizeof(fxb_req_custom)) == 0);
    /* The custom preset without a noted curve: nothing sent. */
    CHECK_EQ(send_row(pre, &v, NULL), SPK_SEND_RANGE);
    CHECK_EQ(s_tx_len, 0);
    v = one(4);
    CHECK_EQ(send_row(pre, &v, st.note), SPK_SEND_RANGE);

    const spk_request_t *cur = spk_link_write_row(D, SPK_CAP_EQ_CURVE);
    CHECK(cur != NULL && cur->op == 0x8201 && cur->confirm_op == 0x0601);
    CHECK_EQ(cur->setting->min, -80);
    CHECK_EQ(cur->setting->max, 80);
    CHECK_EQ(cur->setting->step, 1);
    static const int16_t db10[9] = { -80, -40, 0, 15, 30, 45, 60, 75, 80 };
    spk_setval_t c = { .n = 9 };
    memcpy(c.v, db10, sizeof(db10));
    CHECK_EQ(send_row(cur, &c, NULL), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxb_req_curve));
    CHECK(memcmp(s_tx, fxb_req_curve, sizeof(fxb_req_curve)) == 0);
    c.v[8] = 81;
    CHECK_EQ(send_row(cur, &c, NULL), SPK_SEND_RANGE);
    c.v[8] = 80;
    c.n = 8;
    CHECK_EQ(send_row(cur, &c, NULL), SPK_SEND_RANGE);

    /* Power-off and the settings only listed have no row. */
    for (size_t i = 0; i < D->n_requests; i++) {
        const uint16_t op = D->requests[i].op;
        CHECK(op == 0x0601 || op == 0x8201 || op == 0x8801);
    }
}

static void test_match_real_list(void)
{
    static const uint8_t a3118[16] = { 0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53,
                                       0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x7b, 0x31, 0x18 };
    static const uint8_t a3129[16] = { 0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53,
                                       0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x7b, 0x31, 0x29 };
    spk_identity_t id;
    spk_reg_result_t r;
    memset(&id, 0, sizeof(id));

    /* The Motion Boom by its own service: chosen directly. */
    memcpy(id.uuid_be[0], a3118, 16);
    id.n_uuid = 1;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == D);
    CHECK(strcmp(r.chosen.rule->model, "Motion Boom") == 0);
    CHECK_EQ(r.n_probe, 0);

    /* The Motion Boom Plus with its two services: chosen directly on its own service (the one that
     * answers), not on the second one. */
    uint8_t second[16];
    memcpy(second, a3129, 16);
    second[13] = 0x7c;
    memcpy(id.uuid_be[0], second, 16);
    memcpy(id.uuid_be[1], a3129, 16);
    id.n_uuid = 2;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == D);
    CHECK(strcmp(r.chosen.rule->model, "Motion Boom Plus") == 0);
    CHECK(!r.chosen.rule->probe);
    CHECK(r.chosen.has_uuid && memcmp(r.chosen.uuid_be, a3129, 16) == 0);
    CHECK_EQ(r.n_probe, 0);

    /* Another model of the family: this driver first as a candidate, then the earbuds' family probe. */
    uint8_t other[16];
    memcpy(other, a3129, 16);
    other[15] = 0x38;
    memcpy(id.uuid_be[0], other, 16);
    id.n_uuid = 1;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == NULL);
    CHECK_EQ(r.n_probe, 2);
    CHECK(r.probe[0].drv == D);
    CHECK(strcmp(r.probe[0].rule->model, "Boom (family)") == 0);
    CHECK(memcmp(r.probe[0].uuid_be, other, 16) == 0);
    CHECK(r.probe[1].drv == &spk_drv_soundcore_earbuds);
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "build_request", test_build_request },
    { "state", test_state },
    { "layout_rejected", test_layout_rejected },
    { "notifications", test_notifications },
    { "writes", test_writes },
    { "match_real_list", test_match_real_list },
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
