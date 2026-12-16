/*
 * Host tests for components/speaker_ctl/drivers/spk_drv_soundcore_earbuds.c:
 * the requests byte-exact with their sum, the state reply in the layout
 * observed on a device and the shorter layouts the references accept turned
 * into the uniform state (battery cells, two firmware versions, equaliser,
 * noise control), the unrequested battery and charging reports, the
 * recognition a probe relies on, a wrong sum, the LDAC switch and the
 * noise-control write byte-exact against frames observed on a device, the
 * refusal of LDAC while dual connections are on, and the choice from the
 * real driver list next to the first driver. Frames are
 * synthetic (fixtures_earbuds.h). Usage: test_spk_drv_soundcore_earbuds <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fixtures.h"
#include "fixtures_earbuds.h"
#include "spk_driver.h"
#include "spk_link.h"
#include "spk_registry.h"
#include "spk_set.h"

extern const spk_driver_t spk_drv_soundcore;
extern const spk_driver_t spk_drv_soundcore_earbuds;

static const spk_driver_t *const E = &spk_drv_soundcore_earbuds;

#define B(c) SPK_CAP_BIT(c)
#define DEVINFO_CAPS (B(SPK_CAP_FIRMWARE) | B(SPK_CAP_FIRMWARE2) | B(SPK_CAP_SERIAL) | B(SPK_CAP_BATTERY))

/* Cuts one frame out of data with the driver's cutter; decodes it into st when its sum is right. */
static spk_parse_t feed_one(const uint8_t *data, size_t len, spk_state_t *st, spk_frame_t *f)
{
    static spk_rx_t rx;
    static uint8_t out[SPK_FRAME_MAX];
    spk_rx_reset(&rx);
    spk_rx_push(&rx, data, len);
    spk_frame_t tmp;
    if (f == NULL) {
        f = &tmp;
    }
    spk_parse_t r = E->next(&rx, f, out, sizeof(out));
    if (r == SPK_PARSE_OK && st != NULL) {
        E->decode(f, st);
    }
    return r;
}

static const spk_battery_cell_t *cell(spk_state_t *st, spk_cell_t c)
{
    return spk_cells_find(&st->v[SPK_CAP_BATTERY], c);
}

/* A transport that records the frame. */
static uint8_t s_tx[64];
static size_t s_tx_len;
static unsigned s_sends;

static int rec_send(const uint8_t *data, size_t len)
{
    memcpy(s_tx, data, len < sizeof(s_tx) ? len : sizeof(s_tx));
    s_tx_len = len;
    s_sends++;
    return 0;
}

static const spk_transport_t k_rec = { .name = "recorder", .send = rec_send };

/* Sends rq (v for a write) with the given notes through the gate; the result of the send. */
static spk_send_t send_row(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note)
{
    spk_link_t l = { .drv = E, .tr = &k_rec };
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

#define FULL_CAPS (DEVINFO_CAPS | B(SPK_CAP_EQ_PRESET) | B(SPK_CAP_EQ_CURVE) | B(SPK_CAP_NOISE_MODE))

/* Recomputes the sum of a frame whose payload a test changed. */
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
    const spk_request_t *rq = spk_link_read_row(E, 0x0101);
    CHECK(rq != NULL);
    uint8_t out[32];
    size_t n = E->build(rq, NULL, 0, out, sizeof(out));
    CHECK_EQ(n, sizeof(fxe_req_devinfo));
    CHECK(memcmp(out, fxe_req_devinfo, sizeof(fxe_req_devinfo)) == 0);
    /* The LDAC state read, as sent to a device. */
    rq = spk_link_read_row(E, 0x7F01);
    CHECK(rq != NULL);
    CHECK_EQ(send_row(rq, NULL, NULL), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxe_req_ldac_state));
    CHECK(memcmp(s_tx, fxe_req_ldac_state, sizeof(fxe_req_ldac_state)) == 0);
    uint32_t sup = 0, set = 0;
    spk_link_caps(E, &sup, &set);
    CHECK_EQ(sup, FULL_CAPS | B(SPK_CAP_HQ_CODEC));
    CHECK_EQ(set, B(SPK_CAP_HQ_CODEC) | B(SPK_CAP_NOISE_MODE));
    /* No other setting has a write row. */
    for (int c = 0; c < SPK_CAP_COUNT; c++) {
        if (c != SPK_CAP_HQ_CODEC && c != SPK_CAP_NOISE_MODE) {
            CHECK(spk_link_write_row(E, (spk_cap_t)c) == NULL);
        }
    }
}

/* The reply in the layout observed on a device. */
static void test_full_state(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    spk_frame_t f;
    CHECK_EQ(feed_one(fxe_reply_state, sizeof(fxe_reply_state), &st, &f), SPK_PARSE_OK);
    CHECK_EQ(f.payload_len, 159);
    CHECK(E->recognise(&f));
    /* Equal versions: one firmware. */
    CHECK_EQ(st.valid, FULL_CAPS & ~B(SPK_CAP_FIRMWARE2));
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "07.61") == 0);
    CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "3947TESTADDR0001") == 0);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 3);
    CHECK_EQ(cell(&st, SPK_CELL_LEFT)->percent, 100);
    CHECK_EQ(cell(&st, SPK_CELL_LEFT)->charging, SPK_CHG_NO);
    CHECK_EQ(cell(&st, SPK_CELL_RIGHT)->percent, 80);
    CHECK_EQ(cell(&st, SPK_CELL_RIGHT)->charging, SPK_CHG_YES);
    CHECK(cell(&st, SPK_CELL_CASE) && cell(&st, SPK_CELL_CASE)->percent == 60);
    CHECK_EQ(st.v[SPK_CAP_EQ_PRESET].i.v, 255);
    CHECK(strcmp(E->value_name(SPK_CAP_EQ_PRESET, 255), "custom") == 0);
    static const int16_t k_curve[8] = { 60, 0, 0, 0, 0, 0, 0, -60 };
    CHECK_EQ(st.v[SPK_CAP_EQ_CURVE].n, 8);
    CHECK(memcmp(st.v[SPK_CAP_EQ_CURVE].list, k_curve, sizeof(k_curve)) == 0);
    CHECK_EQ(E->eq_bands, 8);
    CHECK_EQ(E->eq_band_hz[0], 100);
    CHECK_EQ(E->eq_band_hz[7], 12800);
    CHECK_EQ(st.v[SPK_CAP_NOISE_MODE].i.v, 0);
    CHECK(strcmp(E->value_name(SPK_CAP_NOISE_MODE, 0), "cancelling") == 0);
    char line[200];
    CHECK(E->explain(&f, line, sizeof(line)) > 0);
    CHECK(strstr(line, "full layout, versions from octet 6") != NULL);
    CHECK(strstr(line, "dual connections 0") != NULL);
    CHECK(strstr(line, "; 1 octet after the known layout: 5a") != NULL);
    /* Versions that differ: the second, read from right after the first, is firmware2; the serial
     * after it is unchanged. */
    {
        uint8_t fv[sizeof(fxe_reply_state)];
        memcpy(fv, fxe_reply_state, sizeof(fv));
        fv[FXE_PAYLOAD_OFF + 6 + 5 + 4] = '2';   /* second version "07.62" */
        resum(fv, sizeof(fv));
        memset(&st, 0, sizeof(st));
        CHECK_EQ(feed_one(fv, sizeof(fv), &st, NULL), SPK_PARSE_OK);
        CHECK_EQ(st.valid, FULL_CAPS);
        CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "07.61") == 0);
        CHECK(strcmp(st.v[SPK_CAP_FIRMWARE2].text, "07.62") == 0);
        CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "3947TESTADDR0001") == 0);
        /* Equal again: firmware2 is absent, not left over from the earlier reply. */
        CHECK_EQ(feed_one(fxe_reply_state, sizeof(fxe_reply_state), &st, NULL), SPK_PARSE_OK);
        CHECK_EQ(st.valid & B(SPK_CAP_FIRMWARE2), 0);
    }
    /* A preset id the driver does not know, an absent first side, a mode out of range: those left out. */
    uint8_t fr[sizeof(fxe_reply_state)];
    memcpy(fr, fxe_reply_state, sizeof(fr));
    fr[FXE_PAYLOAD_OFF + 37] = 0x40;
    fr[FXE_PAYLOAD_OFF + 39] = 0xFF;
    fr[FXE_PAYLOAD_OFF + FXE_ST_SOUND_MODES] = 7;
    resum(fr, sizeof(fr));
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, NULL), SPK_PARSE_OK);
    CHECK_EQ(st.valid, DEVINFO_CAPS & ~B(SPK_CAP_FIRMWARE2));
}

static void test_ldac_read(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fxe_reply_ldac_off, sizeof(fxe_reply_ldac_off), &st, NULL), SPK_PARSE_OK);
    CHECK_EQ(st.valid, B(SPK_CAP_HQ_CODEC));
    CHECK_EQ(st.v[SPK_CAP_HQ_CODEC].i.v, 0);
    CHECK_EQ(feed_one(fxe_reply_ldac_on, sizeof(fxe_reply_ldac_on), &st, NULL), SPK_PARSE_OK);
    CHECK_EQ(st.v[SPK_CAP_HQ_CODEC].i.v, 1);
    CHECK(strcmp(E->value_name(SPK_CAP_HQ_CODEC, 1), "LDAC") == 0);
    /* A value other than 0 or 1 is not decoded. */
    uint8_t p = 2;
    spk_frame_t f = { .id = 0x7F01, .payload = &p, .payload_len = 1 };
    CHECK(!E->decode(&f, &st));
    /* The acknowledgement of the switch is the switch's reply and carries no state. */
    spk_frame_t a;
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fxe_ack_ldac_set, sizeof(fxe_ack_ldac_set), &st, &a), SPK_PARSE_OK);
    CHECK_EQ(a.payload_len, 0);
    CHECK(E->is_reply(spk_link_write_row(E, SPK_CAP_HQ_CODEC), &a));
    CHECK_EQ(st.valid, 0);
}

static void test_ldac_write(void)
{
    const spk_request_t *row = spk_link_write_row(E, SPK_CAP_HQ_CODEC);
    CHECK(row != NULL);
    const spk_setting_t *s = row->setting;
    CHECK_EQ(s->flags, SPK_SET_F_RESTARTS | SPK_SET_F_CODECS | SPK_SET_F_ACK_RESTARTS);
    CHECK_EQ(s->n_choices, 2);
    CHECK_EQ(row->confirm_op, 0x7F01);
    CHECK_EQ(row->guard_op, 0x0101);
    spk_setval_t on = one(1), off = one(0), bad = one(2);
    CHECK_EQ(send_row(row, &on, NULL), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxe_req_ldac_set_on));
    CHECK(memcmp(s_tx, fxe_req_ldac_set_on, sizeof(fxe_req_ldac_set_on)) == 0);
    CHECK_EQ(send_row(row, &off, NULL), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxe_req_ldac_set_off));
    CHECK(memcmp(s_tx, fxe_req_ldac_set_off, sizeof(fxe_req_ldac_set_off)) == 0);
    s_sends = 0;
    CHECK_EQ(send_row(row, &bad, NULL), SPK_SEND_RANGE);
    CHECK_EQ(s_sends, 0);
}

/* Dual connections on: LDAC on is refused with a reason, off is not; not read: refused too. */
static void test_ldac_blocked(void)
{
    const spk_request_t *row = spk_link_write_row(E, SPK_CAP_HQ_CODEC);
    spk_setval_t on = one(1), off = one(0);
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    CHECK(row->blocked(row, &on, st.note) != NULL);   /* nothing read yet */
    CHECK(row->blocked(row, &off, st.note) == NULL);
    feed_one(fxe_reply_state, sizeof(fxe_reply_state), &st, NULL);
    CHECK(row->blocked(row, &on, st.note) == NULL);
    uint8_t fr[sizeof(fxe_reply_state)];
    memcpy(fr, fxe_reply_state, sizeof(fr));
    fr[FXE_PAYLOAD_OFF + FXE_ST_DUAL_CONN] = 1;
    resum(fr, sizeof(fr));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, NULL), SPK_PARSE_OK);
    const char *why = row->blocked(row, &on, st.note);
    CHECK(why != NULL && strstr(why, "dual connections") != NULL);
    CHECK(row->blocked(row, &off, st.note) == NULL);
}

static void test_noise_write(void)
{
    const spk_request_t *row = spk_link_write_row(E, SPK_CAP_NOISE_MODE);
    CHECK(row != NULL);
    CHECK_EQ(row->setting->flags, 0);
    CHECK_EQ(row->confirm_op, 0x0101);
    spk_setval_t normal = one(2), bad = one(3);
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    /* Nothing noted: the other six octets are unknown, so nothing is built. */
    s_sends = 0;
    CHECK_EQ(send_row(row, &normal, st.note), SPK_SEND_RANGE);
    CHECK_EQ(s_sends, 0);
    feed_one(fxe_reply_state, sizeof(fxe_reply_state), &st, NULL);
    CHECK_EQ(send_row(row, &normal, st.note), SPK_SEND_OK);
    CHECK_EQ(s_tx_len, sizeof(fxe_req_noise_normal));
    CHECK(memcmp(s_tx, fxe_req_noise_normal, sizeof(fxe_req_noise_normal)) == 0);
    CHECK_EQ(send_row(row, &bad, st.note), SPK_SEND_RANGE);
    /* The read-back compares the mode. */
    CHECK_EQ(spk_setting_compare(row->setting, &normal, &st), 0);
    spk_setval_t canc = one(0);
    CHECK_EQ(spk_setting_compare(row->setting, &canc, &st), 1);
}

static void test_layout_offset4(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fxe_reply_devinfo4, sizeof(fxe_reply_devinfo4), &st, NULL), SPK_PARSE_OK);
    CHECK_EQ(st.valid, DEVINFO_CAPS);
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "01.23") == 0);
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE2].text, "01.24") == 0);
    CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "TESTSERIAL000002") == 0);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].kind, SPK_VAL_CELLS);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 2);
    CHECK(cell(&st, SPK_CELL_LEFT) && cell(&st, SPK_CELL_LEFT)->percent == 60);
    CHECK(cell(&st, SPK_CELL_RIGHT) && cell(&st, SPK_CELL_RIGHT)->percent == 100);
    CHECK(cell(&st, SPK_CELL_LEFT)->charging == SPK_CHG_UNKNOWN);
    CHECK(cell(&st, SPK_CELL_CASE) == NULL);   /* not in this reply */
}

static void test_layout_offset6(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    spk_frame_t f;
    CHECK_EQ(feed_one(fxe_reply_devinfo6, sizeof(fxe_reply_devinfo6), &st, &f), SPK_PARSE_OK);
    /* Equal versions: the second is not reported. */
    CHECK_EQ(st.valid, DEVINFO_CAPS & ~B(SPK_CAP_FIRMWARE2));
    CHECK(strcmp(st.v[SPK_CAP_FIRMWARE].text, "02.10") == 0);
    CHECK(strcmp(st.v[SPK_CAP_SERIAL].text, "TESTSERIAL000003") == 0);
    CHECK(cell(&st, SPK_CELL_LEFT) && cell(&st, SPK_CELL_LEFT)->percent == 40);
    CHECK(cell(&st, SPK_CELL_RIGHT) && cell(&st, SPK_CELL_RIGHT)->percent == 80);
    /* The explanation names the layout, the unknown octets and the tail. */
    char line[160];
    CHECK(E->explain(&f, line, sizeof(line)) > 0);
    CHECK(strstr(line, "octet 6") != NULL);
    CHECK(strstr(line, "01 00 aa bb") != NULL);
    CHECK(strstr(line, "; 1 octet after the known layout: 5a") != NULL);
}

static void test_layout_rejected(void)
{
    uint8_t p[40];
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    st.valid = B(SPK_CAP_MODEL);
    /* One octet short of the offset-4 layout. */
    memcpy(p, &fxe_reply_devinfo4[FXE_PAYLOAD_OFF], 30);
    spk_frame_t f = { .id = 0x0101, .payload = p, .payload_len = 29 };
    CHECK(!E->decode(&f, &st));
    CHECK(!E->recognise(&f));
    /* A version without its dot. */
    f.payload_len = 30;
    p[4 + 2] = '-';
    CHECK(!E->decode(&f, &st));
    p[4 + 2] = '.';
    p[4 + 5 + 1] = 'x';   /* the second version not a number */
    CHECK(!E->decode(&f, &st));
    CHECK_EQ(st.valid, B(SPK_CAP_MODEL));   /* untouched */
    /* The first driver's device information is in neither layout. */
    spk_frame_t m = { .id = 0x0101, .payload = &fx_reply_devinfo[FX_DEVINFO_PAYLOAD_OFF],
                      .payload_len = sizeof(fx_reply_devinfo) - FX_DEVINFO_PAYLOAD_OFF };
    CHECK(!E->recognise(&m));
    /* Another command with a valid payload. */
    memcpy(p, &fxe_reply_devinfo4[FXE_PAYLOAD_OFF], 30);
    f.id = 0x0105;
    CHECK(!E->recognise(&f));
    f.id = 0x0101;
    CHECK(E->recognise(&f));
    f.payload = NULL;
    CHECK(!E->recognise(&f));
}

static void test_bad_sum(void)
{
    uint8_t fr[sizeof(fxe_reply_devinfo4)];
    memcpy(fr, fxe_reply_devinfo4, sizeof(fr));
    fr[sizeof(fr) - 1] ^= 0x01;
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, NULL), SPK_PARSE_BAD_CSUM);
    CHECK_EQ(st.valid, 0);
}

static void test_notifications(void)
{
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    /* Charging before any battery level: nothing to attach it to. */
    CHECK_EQ(feed_one(fxe_notify_charging, sizeof(fxe_notify_charging), &st, NULL), SPK_PARSE_OK);
    CHECK_EQ(st.valid, 0);
    feed_one(fxe_reply_devinfo4, sizeof(fxe_reply_devinfo4), &st, NULL);
    /* The battery report adds the case. */
    feed_one(fxe_notify_battery, sizeof(fxe_notify_battery), &st, NULL);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 3);
    CHECK(cell(&st, SPK_CELL_LEFT)->percent == 40);
    CHECK(cell(&st, SPK_CELL_RIGHT)->percent == 80);
    CHECK(cell(&st, SPK_CELL_CASE) && cell(&st, SPK_CELL_CASE)->percent == 20);
    /* The charging report marks the earbuds. */
    feed_one(fxe_notify_charging, sizeof(fxe_notify_charging), &st, NULL);
    CHECK_EQ(cell(&st, SPK_CELL_LEFT)->charging, SPK_CHG_YES);
    CHECK_EQ(cell(&st, SPK_CELL_RIGHT)->charging, SPK_CHG_NO);
    CHECK_EQ(cell(&st, SPK_CELL_CASE)->charging, SPK_CHG_UNKNOWN);
    /* The next device information keeps charging and the case. */
    feed_one(fxe_reply_devinfo4, sizeof(fxe_reply_devinfo4), &st, NULL);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 3);
    CHECK_EQ(cell(&st, SPK_CELL_LEFT)->percent, 60);
    CHECK_EQ(cell(&st, SPK_CELL_LEFT)->charging, SPK_CHG_YES);
    CHECK_EQ(cell(&st, SPK_CELL_CASE)->percent, 20);
    /* A level out of range leaves that cell out. */
    uint8_t fr[sizeof(fxe_notify_battery)];
    memcpy(fr, fxe_notify_battery, sizeof(fr));
    fr[FXE_PAYLOAD_OFF] = 6;
    fr[sizeof(fr) - 1] = (uint8_t)(fr[sizeof(fr) - 1] + 4);
    CHECK_EQ(feed_one(fr, sizeof(fr), &st, NULL), SPK_PARSE_OK);
    CHECK(cell(&st, SPK_CELL_LEFT) == NULL);
    CHECK_EQ(st.v[SPK_CAP_BATTERY].n, 2);
}

/* The battery as any driver reports it: one cell for one battery, a cell each for several. */
static void test_cells_uniform(void)
{
    spk_value_t v;
    memset(&v, 0, sizeof(v));
    v.kind = SPK_VAL_INT;
    v.i.v = 5;
    CHECK(spk_cells_put(&v, SPK_CELL_MAIN, 70, SPK_CHG_UNKNOWN));
    CHECK_EQ(v.kind, SPK_VAL_CELLS);
    CHECK_EQ(v.n, 1);
    CHECK(spk_cells_put(&v, SPK_CELL_MAIN, 50, SPK_CHG_YES));   /* replaces */
    CHECK_EQ(v.n, 1);
    CHECK_EQ(v.cells[0].percent, 50);
    CHECK(spk_cells_put(&v, SPK_CELL_LEFT, 0, SPK_CHG_NO));
    CHECK(spk_cells_put(&v, SPK_CELL_RIGHT, 100, SPK_CHG_NO));
    CHECK(spk_cells_put(&v, SPK_CELL_CASE, 100, SPK_CHG_NO));
    CHECK_EQ(v.n, SPK_VAL_CELLS_MAX);
    CHECK(!spk_cells_put(&v, SPK_CELL_COUNT, 10, SPK_CHG_NO));
    CHECK(!spk_cells_put(&v, SPK_CELL_LEFT, 101, SPK_CHG_NO));
    CHECK(!spk_cells_put(&v, SPK_CELL_LEFT, -1, SPK_CHG_NO));
    CHECK(strcmp(spk_cell_name(SPK_CELL_CASE), "case") == 0);
    CHECK(strcmp(spk_cell_name(SPK_CELL_COUNT), "?") == 0);
    CHECK(strcmp(spk_cap_name(SPK_CAP_FIRMWARE2), "firmware2") == 0);
    CHECK_EQ(spk_cap_by_name("firmware2"), SPK_CAP_FIRMWARE2);
    v.kind = SPK_VAL_INT;
    CHECK(spk_cells_find(&v, SPK_CELL_LEFT) == NULL);
}

/* The model's own service picks the driver directly, the first driver keeps
 * its own, and another model of the family is only a probe candidate. */
static void test_match_real_list(void)
{
    spk_identity_t id;
    memset(&id, 0, sizeof(id));
    memcpy(id.uuid_be[0], E->service_uuid_be, 16);
    id.n_uuid = 1;
    spk_reg_result_t r;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == E);
    CHECK(r.chosen.rule != NULL && !r.chosen.rule->probe);
    CHECK(r.chosen.has_uuid && memcmp(r.chosen.uuid_be, E->service_uuid_be, 16) == 0);
    CHECK_EQ(r.n_probe, 0);

    /* The first driver's service, next to the earbuds' family: the first driver, no probe. */
    memcpy(id.uuid_be[1], spk_drv_soundcore.service_uuid_be, 16);
    uint8_t other[16];
    memcpy(other, E->service_uuid_be, 16);
    other[15] ^= 0x10;   /* another model number */
    memcpy(id.uuid_be[0], other, 16);
    id.n_uuid = 2;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == &spk_drv_soundcore);
    CHECK_EQ(r.n_probe, 0);

    /* Only another model of the family: the speaker-family probe, then the earbuds driver as a
     * candidate, both on that service. */
    id.n_uuid = 1;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == NULL);
    CHECK_EQ(r.n_probe, 2);
    CHECK(r.probe[1].drv == E && r.probe[1].rule->probe);
    CHECK(memcmp(r.probe[1].uuid_be, other, 16) == 0);
    CHECK(r.probe[0].drv != E && r.probe[0].rule->probe);
    CHECK(memcmp(r.probe[0].uuid_be, other, 16) == 0);
    CHECK(spk_registry_match(spk_drivers, spk_drivers_n, &id, NULL) == NULL);

    /* A different vendor base: nothing. */
    other[0] ^= 0x01;
    memcpy(id.uuid_be[0], other, 16);
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == NULL);
    CHECK_EQ(r.n_probe, 0);
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "build_request", test_build_request },
    { "full_state", test_full_state },
    { "ldac_read", test_ldac_read },
    { "ldac_write", test_ldac_write },
    { "ldac_blocked", test_ldac_blocked },
    { "noise_write", test_noise_write },
    { "layout_offset4", test_layout_offset4 },
    { "layout_offset6", test_layout_offset6 },
    { "layout_rejected", test_layout_rejected },
    { "bad_sum", test_bad_sum },
    { "notifications", test_notifications },
    { "cells_uniform", test_cells_uniform },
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
