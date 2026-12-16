/*
 * Host tests for components/speaker_ctl/drivers/spk_drv_soundcore_earbuds.c:
 * the identification request byte-exact with its sum, both documented
 * device-information layouts turned into the uniform state (battery cells,
 * two firmware versions), the unrequested battery and charging reports, the
 * recognition a probe relies on, a wrong sum, the lack of write rows, and
 * the choice from the real driver list next to the first driver. Frames are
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

static void test_build_request(void)
{
    const spk_request_t *rq = spk_link_read_row(E, 0x0101);
    CHECK(rq != NULL);
    uint8_t out[32];
    size_t n = E->build(rq, NULL, 0, out, sizeof(out));
    CHECK_EQ(n, sizeof(fxe_req_devinfo));
    CHECK(memcmp(out, fxe_req_devinfo, sizeof(fxe_req_devinfo)) == 0);
    /* The table holds this one read row and nothing else. */
    CHECK_EQ(E->n_requests, 1);
    uint32_t sup = 0, set = 1;
    spk_link_caps(E, &sup, &set);
    CHECK_EQ(sup, DEVINFO_CAPS);
    CHECK_EQ(set, 0);
    for (int c = 0; c < SPK_CAP_COUNT; c++) {
        CHECK(spk_link_write_row(E, (spk_cap_t)c) == NULL);
    }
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
    CHECK(strstr(line, "1 octets after") != NULL);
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

    /* Only another model of the family: the earbuds driver as a candidate, on that service. */
    id.n_uuid = 1;
    spk_registry_select(spk_drivers, spk_drivers_n, &id, &r);
    CHECK(r.chosen.drv == NULL);
    CHECK_EQ(r.n_probe, 1);
    CHECK(r.probe[0].drv == E && r.probe[0].rule->probe);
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
