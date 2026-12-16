/*
 * Host tests for components/speaker_ctl/spk_link.c, the sending layer, with
 * a transport that records what it is given. The gate tests prove the
 * sending rule: a request is transmitted only if it is a row of the
 * driver's own table, a write only built by that row's encoder from a value
 * inside the row's setting. They run over every row of every registered
 * driver, over forged rows of a synthetic driver and over descriptors that
 * do not come from a driver's table. uniform_interface drives two drivers
 * with differently shaped equalisers through the same calls.
 * Usage: test_spk_link <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "fixtures.h"
#include "spk_driver.h"
#include "spk_link.h"

extern const spk_driver_t spk_drv_soundcore;

#define B(c) SPK_CAP_BIT(c)

/* --- Recording transport ------------------------------------------------- */

static uint8_t s_sent[256];
static size_t s_sent_len;
static unsigned s_sends;
static int s_send_result;

static int rec_send(const uint8_t *data, size_t len)
{
    s_sends++;
    if (s_sent_len + len <= sizeof(s_sent)) {
        memcpy(&s_sent[s_sent_len], data, len);
        s_sent_len += len;
    }
    return s_send_result;
}

static const spk_transport_t k_rec = { .name = "recorder", .send = rec_send };

static void rec_reset(void)
{
    s_sent_len = 0;
    s_sends = 0;
    s_send_result = 0;
}

/* A value inside s: its minimum, the first choice, or every band at its minimum. */
static spk_setval_t valid_value(const spk_setting_t *s)
{
    spk_setval_t v;
    memset(&v, 0, sizeof(v));
    v.n = 1;
    if (s->kind == SPK_SET_KIND_CHOICE) {
        v.v[0] = s->choices[0].id;
    } else if (s->kind == SPK_SET_KIND_INT) {
        v.v[0] = s->min;
    } else {
        v.n = s->n_bands;
        for (unsigned i = 0; i < s->n_bands; i++) {
            v.v[i] = s->min;
        }
    }
    return v;
}

/* --- Synthetic driver: forged and incomplete rows ------------------------- */

static size_t fake_build(const spk_request_t *rq, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    if (rq->op == 0xBAD0 || cap < 2 + plen) {
        return 0;
    }
    out[0] = (uint8_t)(rq->op >> 8);
    out[1] = (uint8_t)rq->op;
    if (plen) {
        memcpy(&out[2], payload, plen);
    }
    return 2 + plen;
}

static const spk_setting_t k_fake_vol = {
    .cap = SPK_CAP_VOLUME, .kind = SPK_SET_KIND_INT, .min = 0, .max = 30, .step = 2,
};

static size_t fake_encode(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (cap < 1 || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    out[0] = (uint8_t)v->v[0];
    return 1;
}

/* An encoder that claims more octets than its buffer holds. */
static size_t lying_encode(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    (void)rq;
    (void)v;
    (void)out;
    return cap + 1;
}

/* An encoder that checks nothing: the gate's own check must hold the bounds. */
static size_t careless_encode(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    (void)rq;
    (void)cap;
    out[0] = (uint8_t)v->v[0];
    return 1;
}

/* An encoder whose own check is stricter than the description: odd steps above 20 refused. */
static size_t strict_encode(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (v->v[0] > 20) {
        return 0;
    }
    return fake_encode(rq, v, note, out, cap);
}

static const spk_request_t k_fake_rows[] = {
    { .op = 0x0001, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_BATTERY) | B(SPK_CAP_VOLUME), .label = "a" },
    { .op = 0x0002, .dir = SPK_REQ_READ, .caps = 0, .label = "diag" },
    { .op = 0x0003, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "set",
      .setting = &k_fake_vol, .encode = fake_encode, .confirm_op = 0x0001 },
    { .op = 0x0004, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_FIRMWARE), .label = "b" },
    { .op = 0x0005, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_EQ_CURVE), .label = "no encoder",
      .setting = &k_fake_vol },
    { .op = 0xBAD0, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_SERIAL), .label = "unbuildable" },
    { .op = 0x0006, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "no setting", .encode = fake_encode },
    { .op = 0x0007, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_BATTERY), .label = "caps differ from setting",
      .setting = &k_fake_vol, .encode = fake_encode },
    { .op = 0x0008, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "lying encoder",
      .setting = &k_fake_vol, .encode = lying_encode },
    { .op = 0x0009, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "strict encoder",
      .setting = &k_fake_vol, .encode = strict_encode },
    { .op = 0x000A, .dir = 0 /* direction left out */, .caps = B(SPK_CAP_VOLUME), .label = "no direction" },
    { .op = 0x000B, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "careless encoder",
      .setting = &k_fake_vol, .encode = careless_encode },
};

#define ROW_SET          2
#define ROW_NO_ENCODER   4
#define ROW_UNBUILDABLE  5
#define ROW_NO_SETTING   6
#define ROW_CAPS_DIFFER  7
#define ROW_LYING        8
#define ROW_STRICT       9
#define ROW_NO_DIR       10
#define ROW_CARELESS     11

static const spk_driver_t k_fake = {
    .name = "fake",
    .requests = k_fake_rows,
    .n_requests = sizeof(k_fake_rows) / sizeof(k_fake_rows[0]),
    .build = fake_build,
};

/* --- Tests ------------------------------------------------------------------ */

/* Every row of every registered driver: reads go out alone, writes only with a valid value. */
static void test_gate_table_rows(void)
{
    unsigned writes_sent = 0, reads_sent = 0;
    for (size_t d = 0; d < spk_drivers_n; d++) {
        const spk_driver_t *drv = spk_drivers[d];
        spk_link_t l = { .drv = drv, .tr = &k_rec };
        for (size_t i = 0; i < drv->n_requests; i++) {
            const spk_request_t *rq = &drv->requests[i];
            spk_setval_t any;
            memset(&any, 0, sizeof(any));
            any.n = 1;
            rec_reset();
            uint32_t refused = l.refused;
            if (rq->dir == SPK_REQ_READ) {
                CHECK_EQ(spk_link_send(&l, rq, &any, NULL), SPK_SEND_REFUSED);   /* a read carries no value */
                CHECK_EQ(s_sends, 0);
                CHECK_EQ(spk_link_send(&l, rq, NULL, NULL), SPK_SEND_OK);
                CHECK_EQ(s_sends, 1);
                CHECK(s_sent_len > 0);
                CHECK_EQ(l.refused, refused + 1);
                reads_sent++;
            } else {
                CHECK(rq->setting != NULL && rq->encode != NULL);
                CHECK_EQ(spk_link_send(&l, rq, NULL, NULL), SPK_SEND_REFUSED);   /* a write needs a value */
                CHECK_EQ(s_sends, 0);
                spk_setval_t v = valid_value(rq->setting);
                spk_send_t sr = spk_link_send(&l, rq, &v, NULL);
                if (sr == SPK_SEND_RANGE) {
                    /* An encoder that carries fields over from the state's notes builds nothing
                     * without them (the link holds none here): refused, never sent. */
                    CHECK_EQ(s_sends, 0);
                    continue;
                }
                CHECK_EQ(sr, SPK_SEND_OK);
                CHECK_EQ(s_sends, 1);
                /* The frame carries the code and a payload. */
                CHECK(s_sent_len > 9);
                CHECK_EQ(s_sent[5] | (s_sent[6] << 8), rq->op);
                CHECK_EQ(l.refused, refused + 1);
                writes_sent++;
            }
        }
    }
    CHECK(reads_sent > 0);
    CHECK(SPK_WRITE ? writes_sent >= 4 : writes_sent == 0);

    /* The read rows of the first driver send exactly the fixture octets. */
    spk_link_t l = { .drv = &spk_drv_soundcore, .tr = &k_rec };
    for (size_t i = 0; i < spk_drv_soundcore.n_requests; i++) {
        const spk_request_t *rq = &spk_drv_soundcore.requests[i];
        if (rq->dir != SPK_REQ_READ) {
            continue;
        }
        rec_reset();
        CHECK_EQ(spk_link_send(&l, rq, NULL, NULL), SPK_SEND_OK);
        if (rq->op == 0x0101) {
            CHECK_EQ(s_sent_len, sizeof(fx_req_devinfo));
            CHECK(memcmp(s_sent, fx_req_devinfo, sizeof(fx_req_devinfo)) == 0);
        } else if (rq->op == 0x0105) {
            CHECK_EQ(s_sent_len, sizeof(fx_req_extinfo));
            CHECK(memcmp(s_sent, fx_req_extinfo, sizeof(fx_req_extinfo)) == 0);
        } else if (rq->op == 0x7F01) {
            CHECK_EQ(s_sent_len, sizeof(fx_req_ldac_state));
            CHECK(memcmp(s_sent, fx_req_ldac_state, sizeof(fx_req_ldac_state)) == 0);
        } else {
            CHECK(0);   /* a read row the fixtures do not cover */
        }
        CHECK_EQ(l.last_tx_len, s_sent_len);
        CHECK(memcmp(l.last_tx, s_sent, s_sent_len) == 0);
    }

    /* Descriptors that are not elements of the driver's table. */
    const spk_request_t *read_row = spk_link_read_row(&spk_drv_soundcore, 0x0101);
    CHECK(read_row != NULL);
    rec_reset();
    l.refused = 0;
    spk_request_t copy = *read_row;   /* a copy of a read row, on the stack */
    CHECK_EQ(spk_link_send(&l, &copy, NULL, NULL), SPK_SEND_REFUSED);
    const spk_request_t *past = spk_drv_soundcore.requests + spk_drv_soundcore.n_requests;
    CHECK_EQ(spk_link_send(&l, past, NULL, NULL), SPK_SEND_REFUSED);
    const spk_request_t *misaligned = (const spk_request_t *)((const uint8_t *)read_row + 1);
    CHECK_EQ(spk_link_send(&l, misaligned, NULL, NULL), SPK_SEND_REFUSED);
    spk_request_t zero;
    memset(&zero, 0, sizeof(zero));
    CHECK_EQ(spk_link_send(&l, &zero, NULL, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(spk_link_send(&l, NULL, NULL, NULL), SPK_SEND_REFUSED);
    spk_link_t none = { .drv = NULL, .tr = &k_rec };
    CHECK_EQ(spk_link_send(&none, read_row, NULL, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(l.refused, 5);
    CHECK_EQ(none.refused, 1);
}

/* Forged rows: copies of a write row, rows missing what a write needs, encoders that misbehave. */
static void test_gate_forged_rows(void)
{
    spk_link_t l = { .drv = &k_fake, .tr = &k_rec };
    spk_setval_t v = valid_value(&k_fake_vol);
    rec_reset();

    /* A copy of a complete write row, with a valid value, and one with another code. */
    spk_request_t copy = k_fake_rows[ROW_SET];
    CHECK_EQ(spk_link_send(&l, &copy, &v, NULL), SPK_SEND_REFUSED);
    copy.op = 0x8901;
    CHECK_EQ(spk_link_send(&l, &copy, &v, NULL), SPK_SEND_REFUSED);
    /* A write row of another driver. */
    if (SPK_WRITE) {
        const spk_request_t *other = spk_link_write_row(&spk_drv_soundcore, SPK_CAP_VOLUME);
        CHECK(other != NULL);
        spk_setval_t ov = valid_value(other->setting);
        CHECK_EQ(spk_link_send(&l, other, &ov, NULL), SPK_SEND_REFUSED);
    }
    /* Rows of the table that are not complete writes. */
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_NO_ENCODER], &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_NO_SETTING], &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_CAPS_DIFFER], &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_NO_DIR], &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_NO_DIR], NULL, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(l.refused, SPK_WRITE ? 8 : 7);

    /* Encoders that claim too much or refuse on their own: nothing goes out. */
    l.refused = 0;
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_LYING], &v, NULL), SPK_WRITE ? SPK_SEND_RANGE : SPK_SEND_REFUSED);
    spk_setval_t high = v;
    high.v[0] = 24;
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_STRICT], &high, NULL),
             SPK_WRITE ? SPK_SEND_RANGE : SPK_SEND_REFUSED);
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(l.refused, 2);

    /* Only the complete rows count as settable, and only with writes compiled. */
    uint32_t sup = 0, set = 0;
    spk_link_caps(&k_fake, &sup, &set);
    CHECK_EQ(set, SPK_WRITE ? B(SPK_CAP_VOLUME) : 0);
    CHECK(spk_link_write_row(&k_fake, SPK_CAP_VOLUME) == (SPK_WRITE ? &k_fake_rows[ROW_SET] : NULL));
    CHECK(spk_link_write_row(&k_fake, SPK_CAP_EQ_CURVE) == NULL);
    CHECK(spk_link_write_row(&k_fake, SPK_CAP_BATTERY) == NULL);
}

/* Values outside the row's setting are refused before the encoder runs,
 * also when the encoder itself would accept them. */
static void test_gate_out_of_range(void)
{
    spk_link_t l = { .drv = &k_fake, .tr = &k_rec };
    const spk_request_t *row = &k_fake_rows[ROW_SET];
    static const int bad[] = { -2, 31, 32, 3, 29, -1 };
    rec_reset();
    for (int r = 0; r < 2; r++) {
        const spk_request_t *rq = r ? &k_fake_rows[ROW_CARELESS] : row;
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            spk_setval_t v = valid_value(&k_fake_vol);
            v.v[0] = (int16_t)bad[i];
            CHECK_EQ(spk_link_send(&l, rq, &v, NULL), SPK_WRITE ? SPK_SEND_RANGE : SPK_SEND_REFUSED);
        }
        spk_setval_t two = valid_value(&k_fake_vol);
        two.n = 2;
        CHECK_EQ(spk_link_send(&l, rq, &two, NULL), SPK_WRITE ? SPK_SEND_RANGE : SPK_SEND_REFUSED);
    }
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(l.refused, 14);

    if (!SPK_WRITE) {
        return;
    }
    /* Edges inside the range go out with the encoded value. */
    static const int good[] = { 0, 2, 28, 30 };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        spk_setval_t v = valid_value(&k_fake_vol);
        v.v[0] = (int16_t)good[i];
        rec_reset();
        CHECK_EQ(spk_link_send(&l, row, &v, NULL), SPK_SEND_OK);
        CHECK_EQ(s_sent_len, 3);
        CHECK_EQ(s_sent[2], good[i]);
    }
}

/* A driver without write rows refuses every write and describes nothing settable. */
static const spk_request_t k_ro_rows[] = {
    { .op = 0x0001, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_BATTERY), .label = "a" },
};
static const spk_driver_t k_ro = { .name = "ro", .requests = k_ro_rows, .n_requests = 1, .build = fake_build };

static void test_driver_without_writes(void)
{
    uint32_t sup = 0, set = 1;
    spk_link_caps(&k_ro, &sup, &set);
    CHECK_EQ(sup, B(SPK_CAP_BATTERY));
    CHECK_EQ(set, 0);
    for (int c = 0; c < SPK_CAP_COUNT; c++) {
        CHECK(spk_link_write_row(&k_ro, (spk_cap_t)c) == NULL);
    }
    spk_link_t l = { .drv = &k_ro, .tr = &k_rec };
    spk_setval_t v = valid_value(&k_fake_vol);
    rec_reset();
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_SET], &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(spk_link_send(&l, &k_ro_rows[0], &v, NULL), SPK_SEND_REFUSED);
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(spk_link_send(&l, &k_ro_rows[0], NULL, NULL), SPK_SEND_OK);
    CHECK_EQ(s_sends, 1);

    /* A build without writes: no registered driver has a write row. */
    for (size_t d = 0; !SPK_WRITE && d < spk_drivers_n; d++) {
        spk_link_caps(spk_drivers[d], &sup, &set);
        CHECK_EQ(set, 0);
        for (size_t i = 0; i < spk_drivers[d]->n_requests; i++) {
            CHECK_EQ(spk_drivers[d]->requests[i].dir, SPK_REQ_READ);
        }
    }
}

static void test_plan(void)
{
    const spk_request_t *out[8];
    size_t n = spk_link_plan(&k_fake, B(SPK_CAP_VOLUME), false, out, 8);
    CHECK_EQ(n, 1);
    CHECK(out[0] == &k_fake_rows[0]);

    n = spk_link_plan(&k_fake, B(SPK_CAP_VOLUME) | B(SPK_CAP_FIRMWARE), false, out, 8);
    CHECK_EQ(n, 2);
    CHECK(out[0] == &k_fake_rows[0]);
    CHECK(out[1] == &k_fake_rows[3]);

    n = spk_link_plan(&k_fake, 0, true, out, 8);
    CHECK_EQ(n, 1);
    CHECK(out[0] == &k_fake_rows[1]);

    n = spk_link_plan(&k_fake, SPK_CAPS_ALL, true, out, 8);
    CHECK_EQ(n, 4);
    for (size_t i = 0; i < n; i++) {
        CHECK_EQ(out[i]->dir, SPK_REQ_READ);
    }
    /* Only write rows carry the curve: nothing to plan. */
    CHECK_EQ(spk_link_plan(&k_fake, B(SPK_CAP_EQ_CURVE), true, out, 8), 1);
    CHECK_EQ(spk_link_plan(&k_fake, B(SPK_CAP_EQ_CURVE), false, out, 8), 0);
    /* The limit holds. */
    CHECK_EQ(spk_link_plan(&k_fake, SPK_CAPS_ALL, true, out, 2), 2);
    CHECK_EQ(spk_link_plan(NULL, SPK_CAPS_ALL, true, out, 8), 0);

    CHECK(spk_link_read_row(&k_fake, 0x0004) == &k_fake_rows[3]);
    CHECK(spk_link_read_row(&k_fake, 0x0003) == NULL);   /* a write row is not a read */
    CHECK(spk_link_read_row(NULL, 0x0001) == NULL);
}

static void test_caps(void)
{
    uint32_t sup = 0, set = 0;
    spk_link_caps(&k_fake, &sup, &set);
    CHECK_EQ(sup, B(SPK_CAP_BATTERY) | B(SPK_CAP_VOLUME) | B(SPK_CAP_FIRMWARE) | B(SPK_CAP_SERIAL));
    spk_link_caps(NULL, &sup, &set);
    CHECK_EQ(sup, 0);
    CHECK_EQ(set, 0);

    CHECK(strcmp(spk_cap_name(SPK_CAP_MODEL), "model") == 0);
    CHECK(strcmp(spk_cap_name(SPK_CAP_EQ_CURVE), "eq_curve") == 0);
    CHECK(strcmp(spk_cap_name(SPK_CAP_COUNT), "?") == 0);
    CHECK_EQ(spk_cap_by_name("eq_preset"), SPK_CAP_EQ_PRESET);
    CHECK_EQ(spk_cap_by_name("volume"), SPK_CAP_VOLUME);
    CHECK_EQ(spk_cap_by_name("nothing"), SPK_CAP_COUNT);
    CHECK_EQ(spk_cap_by_name(NULL), SPK_CAP_COUNT);
    CHECK(strcmp(spk_set_result_name(SPK_SET_CONFIRMED), "confirmed") == 0);
    CHECK(strcmp(spk_set_result_name(SPK_SET_FAILED), "failed") == 0);
    CHECK(strcmp(spk_set_result_name((spk_set_result_t)99), "?") == 0);

    /* The first driver reads and sets the codec mode only once its optional read has answered: its codes
     * for this model are not established. */
    spk_link_caps_avail(&spk_drv_soundcore, 0, &sup, &set);
    CHECK_EQ(sup & B(SPK_CAP_HQ_CODEC), 0);
    CHECK_EQ(set & B(SPK_CAP_HQ_CODEC), 0);
    CHECK(spk_link_write_row_avail(&spk_drv_soundcore, SPK_CAP_HQ_CODEC, 0) == NULL);
}

/* Optional reads: hidden until answered, sent once per link, and a write confirmed by one follows it. */
static void test_optional_reads(void)
{
    static const spk_setting_t hq = {
        .cap = SPK_CAP_HQ_CODEC, .kind = SPK_SET_KIND_INT, .min = 0, .max = 1, .step = 1,
    };
    static const spk_request_t rows[] = {
        { .op = 0x0001, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_BATTERY), .label = "always" },
        { .op = 0x0002, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_HQ_CODEC), .label = "maybe", .optional = true },
        { .op = 0x0003, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_HQ_CODEC), .label = "set maybe",
          .setting = &hq, .encode = fake_encode, .confirm_op = 0x0002 },
        { .op = 0x0004, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "set always",
          .setting = &k_fake_vol, .encode = fake_encode, .confirm_op = 0x0001 },
        /* A write row cannot be optional: the flag on it means nothing. */
        { .op = 0x0005, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "flagged write",
          .setting = &k_fake_vol, .encode = fake_encode, .confirm_op = 0x0001, .optional = true },
    };
    const spk_driver_t d = { .name = "opt", .requests = rows, .n_requests = 5 };
    const spk_request_t *always = &rows[0], *maybe = &rows[1], *set_maybe = &rows[2], *flagged = &rows[4];
    uint32_t sup = 0, set = 0;
    spk_link_caps(&d, &sup, &set);   /* every row, as without a link */
    CHECK(sup & B(SPK_CAP_HQ_CODEC));

    spk_opt_t o = { 0 };
    CHECK(!spk_link_available(&d, maybe, o.ok));
    CHECK(!spk_link_available(&d, set_maybe, o.ok));
    CHECK(spk_link_available(&d, always, o.ok));
    CHECK(spk_link_available(&d, flagged, o.ok));
    spk_link_caps_avail(&d, o.ok, &sup, &set);
    CHECK_EQ(sup, B(SPK_CAP_BATTERY));
    CHECK_EQ(set, SPK_WRITE ? B(SPK_CAP_VOLUME) : 0u);
    CHECK(spk_link_write_row_avail(&d, SPK_CAP_HQ_CODEC, o.ok) == NULL);

    /* No answer: not sent again on this link, still hidden. */
    CHECK_EQ(spk_opt_step(&d, always, &o), SPK_OPT_SEND);
    CHECK_EQ(spk_opt_step(&d, flagged, &o), SPK_OPT_SEND);
    CHECK_EQ(spk_opt_step(&d, maybe, &o), SPK_OPT_FIRST);
    spk_opt_record(&d, maybe, &o, false);
    CHECK_EQ(spk_opt_step(&d, maybe, &o), SPK_OPT_SKIP);
    CHECK_EQ(spk_opt_step(&d, maybe, &o), SPK_OPT_SKIP);
    spk_link_caps_avail(&d, o.ok, &sup, &set);
    CHECK_EQ(sup, B(SPK_CAP_BATTERY));
    CHECK_EQ(set & B(SPK_CAP_HQ_CODEC), 0);
    /* Recording an ordinary read changes nothing. */
    spk_opt_record(&d, always, &o, false);
    CHECK_EQ(spk_opt_step(&d, always, &o), SPK_OPT_SEND);

    /* A new link tries again; an answer shows the capability and its write row. */
    memset(&o, 0, sizeof(o));
    CHECK_EQ(spk_opt_step(&d, maybe, &o), SPK_OPT_FIRST);
    spk_opt_record(&d, maybe, &o, true);
    CHECK_EQ(spk_opt_step(&d, maybe, &o), SPK_OPT_SEND);
    CHECK(spk_link_available(&d, maybe, o.ok));
    spk_link_caps_avail(&d, o.ok, &sup, &set);
    CHECK_EQ(sup, B(SPK_CAP_BATTERY) | B(SPK_CAP_HQ_CODEC));
    if (SPK_WRITE) {
        CHECK_EQ(set, B(SPK_CAP_VOLUME) | B(SPK_CAP_HQ_CODEC));
        CHECK(spk_link_write_row_avail(&d, SPK_CAP_HQ_CODEC, o.ok) == set_maybe);
        CHECK(spk_link_write_row_avail(&d, SPK_CAP_HQ_CODEC, SPK_OPT_ALL) == set_maybe);
    }
    /* Rows outside the table are never available. */
    const spk_request_t stray = rows[1];
    CHECK(!spk_link_available(&d, &stray, SPK_OPT_ALL));
    CHECK_EQ(spk_link_row_index(&d, &stray), -1);
    CHECK_EQ(spk_opt_step(&d, &stray, &o), SPK_OPT_SEND);
}

static void test_send_errors(void)
{
    spk_link_t l = { .drv = &k_fake, .tr = &k_rec };
    int err = 99;
    rec_reset();
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[ROW_UNBUILDABLE], NULL, &err), SPK_SEND_BUILD);
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(err, 0);

    s_send_result = 0x103;
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[0], NULL, &err), SPK_SEND_IO);
    CHECK_EQ(err, 0x103);
    CHECK_EQ(s_sends, 1);

    spk_link_t no_tr = { .drv = &k_fake, .tr = NULL };
    CHECK_EQ(spk_link_send(&no_tr, &k_fake_rows[0], NULL, &err), SPK_SEND_IO);
    CHECK(err != 0);

    rec_reset();
    CHECK_EQ(spk_link_send(&l, &k_fake_rows[3], NULL, &err), SPK_SEND_OK);
    CHECK_EQ(err, 0);
    CHECK_EQ(s_sent_len, 2);
    CHECK_EQ(s_sent[1], 0x04);
    CHECK_EQ(l.refused, 0);
}

/* The generic bounds check and the read-back comparison. */
static void test_setting_check_and_compare(void)
{
    static const spk_choice_t ch[] = { { 3, "a" }, { -1, "b" } };
    static const spk_setting_t choice = { .cap = SPK_CAP_EQ_PRESET, .kind = SPK_SET_KIND_CHOICE,
                                          .choices = ch, .n_choices = 2 };
    static const uint16_t hz[3] = { 100, 1000, 10000 };
    static const spk_setting_t bands = { .cap = SPK_CAP_EQ_CURVE, .kind = SPK_SET_KIND_BANDS, .min = -45,
                                         .max = 45, .step = 15, .band_hz = hz, .n_bands = 3 };
    static const spk_setting_t no_step = { .cap = SPK_CAP_VOLUME, .kind = SPK_SET_KIND_INT, .min = 0, .max = 9 };
    spk_setval_t v;
    memset(&v, 0, sizeof(v));
    v.n = 1;
    v.v[0] = 3;
    CHECK(spk_setting_check(&choice, &v));
    v.v[0] = -1;
    CHECK(spk_setting_check(&choice, &v));
    v.v[0] = 0;
    CHECK(!spk_setting_check(&choice, &v));
    CHECK(!spk_setting_check(&no_step, &v));   /* a description without a step allows nothing */
    CHECK(!spk_setting_check(NULL, &v));
    CHECK(!spk_setting_check(&choice, NULL));

    v.n = 3;
    v.v[0] = -45;
    v.v[1] = 0;
    v.v[2] = 45;
    CHECK(spk_setting_check(&bands, &v));
    v.v[1] = 10;
    CHECK(!spk_setting_check(&bands, &v));   /* not on a step */
    v.v[1] = 60;
    CHECK(!spk_setting_check(&bands, &v));
    v.v[1] = 15;
    v.n = 2;
    CHECK(!spk_setting_check(&bands, &v));

    spk_state_t st;
    memset(&st, 0, sizeof(st));
    v.n = 3;
    CHECK_EQ(spk_setting_compare(&bands, &v, &st), -1);
    st.valid = B(SPK_CAP_EQ_CURVE);
    st.v[SPK_CAP_EQ_CURVE].kind = SPK_VAL_LIST;
    st.v[SPK_CAP_EQ_CURVE].n = 3;
    st.v[SPK_CAP_EQ_CURVE].list[0] = -45;
    st.v[SPK_CAP_EQ_CURVE].list[1] = 15;
    st.v[SPK_CAP_EQ_CURVE].list[2] = 45;
    CHECK_EQ(spk_setting_compare(&bands, &v, &st), 1);
    st.v[SPK_CAP_EQ_CURVE].list[2] = 30;
    CHECK_EQ(spk_setting_compare(&bands, &v, &st), 0);
    st.v[SPK_CAP_EQ_CURVE].n = 2;
    CHECK_EQ(spk_setting_compare(&bands, &v, &st), 0);
    st.v[SPK_CAP_EQ_CURVE].kind = SPK_VAL_INT;
    CHECK_EQ(spk_setting_compare(&bands, &v, &st), -1);

    v.n = 1;
    v.v[0] = 3;
    st.valid = B(SPK_CAP_EQ_PRESET);
    st.v[SPK_CAP_EQ_PRESET].kind = SPK_VAL_INT;
    st.v[SPK_CAP_EQ_PRESET].i.v = 3;
    CHECK_EQ(spk_setting_compare(&choice, &v, &st), 1);
    st.v[SPK_CAP_EQ_PRESET].i.v = -1;
    CHECK_EQ(spk_setting_compare(&choice, &v, &st), 0);
}

/* --- One interface, two equaliser shapes ------------------------------------ */

/* A second synthetic model: five bands of -12..+12 dB in half-dB steps,
 * written as signed half-dB octets; three presets with sparse ids and no
 * custom id; a curve read back under its own code. */
static const uint16_t k_alt_hz[5] = { 60, 250, 1000, 4000, 12000 };
static const spk_choice_t k_alt_presets[] = { { 1, "warm" }, { 3, "bright" }, { 9, "night" } };
static const spk_setting_t k_alt_preset = { .cap = SPK_CAP_EQ_PRESET, .kind = SPK_SET_KIND_CHOICE,
                                            .choices = k_alt_presets, .n_choices = 3 };
static const spk_setting_t k_alt_curve = { .cap = SPK_CAP_EQ_CURVE, .kind = SPK_SET_KIND_BANDS, .min = -120,
                                           .max = 120, .step = 5, .band_hz = k_alt_hz, .n_bands = 5 };

static size_t alt_enc_preset(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (cap < 2 || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    out[0] = 0xA5;   /* the model's own prefix */
    out[1] = (uint8_t)v->v[0];
    return 2;
}

static size_t alt_enc_curve(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (cap < 5 || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    for (unsigned i = 0; i < 5; i++) {
        out[i] = (uint8_t)(int8_t)(v->v[i] / 5);   /* half-dB units */
    }
    return 5;
}

static const spk_request_t k_alt_rows[] = {
    { .op = 0x0010, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_EQ_PRESET) | B(SPK_CAP_EQ_CURVE), .label = "eq state" },
    { .op = 0x0020, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_EQ_PRESET), .label = "preset",
      .setting = &k_alt_preset, .encode = alt_enc_preset, .confirm_op = 0x0010 },
    { .op = 0x0021, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_EQ_CURVE), .label = "curve",
      .setting = &k_alt_curve, .encode = alt_enc_curve, .confirm_op = 0x0010 },
};

static const spk_driver_t k_alt = {
    .name = "alt",
    .requests = k_alt_rows,
    .n_requests = sizeof(k_alt_rows) / sizeof(k_alt_rows[0]),
    .build = fake_build,
    .eq_band_hz = k_alt_hz,
    .eq_bands = 5,
};

/*
 * What a page or console does with any driver, knowing only spk_cap.h and
 * spk_link.h: find the setting, take a value from its description, check
 * it, send it, and compare a read-back state. Returns the number of
 * settings exercised.
 */
static unsigned exercise_eq(const spk_driver_t *d)
{
    unsigned n = 0;
    for (int c = SPK_CAP_EQ_PRESET; c <= SPK_CAP_EQ_CURVE; c++) {
        const spk_request_t *row = spk_link_write_row(d, (spk_cap_t)c);
        if (row == NULL) {
            continue;
        }
        const spk_setting_t *s = row->setting;
        CHECK_EQ(s->cap, c);
        CHECK(spk_link_read_row(d, row->confirm_op) != NULL);
        spk_setval_t v;
        memset(&v, 0, sizeof(v));
        if (s->kind == SPK_SET_KIND_CHOICE) {
            CHECK(s->n_choices > 0);
            v.n = 1;
            v.v[0] = s->choices[s->n_choices - 1].id;
        } else {
            CHECK_EQ(s->kind, SPK_SET_KIND_BANDS);
            CHECK(s->n_bands > 0 && s->n_bands <= SPK_VAL_LIST_MAX && s->band_hz != NULL);
            v.n = s->n_bands;
            for (unsigned i = 0; i < s->n_bands; i++) {
                v.v[i] = (int16_t)(i % 2 ? s->max : s->min);
            }
        }
        CHECK(spk_setting_check(s, &v));
        spk_link_t l = { .drv = d, .tr = &k_rec };
        rec_reset();
        CHECK_EQ(spk_link_send(&l, row, &v, NULL), SPK_SEND_OK);
        CHECK_EQ(s_sends, 1);

        /* A value one step past the top is refused. */
        spk_setval_t over = v;
        if (s->kind == SPK_SET_KIND_BANDS) {
            over.v[0] = (int16_t)(s->max + s->step);
        } else {
            over.v[0] = 0x7FFF;
        }
        CHECK_EQ(spk_link_send(&l, row, &over, NULL), SPK_SEND_RANGE);
        CHECK_EQ(s_sends, 1);

        /* A state that holds v confirms it; one with another value does not. */
        spk_state_t st;
        memset(&st, 0, sizeof(st));
        st.valid = B(c);
        if (s->kind == SPK_SET_KIND_CHOICE) {
            st.v[c].kind = SPK_VAL_INT;
            st.v[c].i.v = v.v[0];
        } else {
            st.v[c].kind = SPK_VAL_LIST;
            st.v[c].n = v.n;
            memcpy(st.v[c].list, v.v, sizeof(v.v[0]) * v.n);
        }
        CHECK_EQ(spk_setting_compare(s, &v, &st), 1);
        if (s->kind == SPK_SET_KIND_CHOICE) {
            st.v[c].i.v = (int16_t)(v.v[0] + 1000);
        } else {
            st.v[c].list[0] = (int16_t)(v.v[0] + s->step);
        }
        CHECK_EQ(spk_setting_compare(s, &v, &st), 0);
        n++;
    }
    return n;
}

static void test_uniform_interface(void)
{
    if (!SPK_WRITE) {
        CHECK_EQ(exercise_eq(&spk_drv_soundcore), 0);
        return;
    }
    CHECK_EQ(exercise_eq(&spk_drv_soundcore), 2);
    CHECK_EQ(exercise_eq(&k_alt), 2);

    /* The second model's frames follow its own layout. */
    spk_link_t l = { .drv = &k_alt, .tr = &k_rec };
    spk_setval_t v;
    memset(&v, 0, sizeof(v));
    v.n = 5;
    static const int16_t curve[5] = { -120, -5, 0, 25, 120 };   /* -12, -0.5, 0, +2.5, +12 dB */
    memcpy(v.v, curve, sizeof(curve));
    rec_reset();
    CHECK_EQ(spk_link_send(&l, &k_alt_rows[2], &v, NULL), SPK_SEND_OK);
    static const uint8_t want[] = { 0x00, 0x21, 0xE8, 0xFF, 0x00, 0x05, 0x18 };
    CHECK_EQ(s_sent_len, sizeof(want));
    CHECK(memcmp(s_sent, want, sizeof(want)) == 0);
    /* Half-dB steps that are fine here are off-step for the first driver's 1 dB grid. */
    const spk_request_t *first = spk_link_write_row(&spk_drv_soundcore, SPK_CAP_EQ_CURVE);
    spk_setval_t nine;
    memset(&nine, 0, sizeof(nine));
    nine.n = 9;
    nine.v[3] = 25;
    CHECK(!spk_setting_check(first->setting, &nine));
    /* Preset ids are the driver's own: 9 exists here and not there, 0 there and not here. */
    spk_setval_t p;
    memset(&p, 0, sizeof(p));
    p.n = 1;
    p.v[0] = 9;
    CHECK(spk_setting_check(&k_alt_preset, &p));
    CHECK(!spk_setting_check(spk_link_write_row(&spk_drv_soundcore, SPK_CAP_EQ_PRESET)->setting, &p));
    p.v[0] = 0;
    CHECK(!spk_setting_check(&k_alt_preset, &p));
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "gate_table_rows", test_gate_table_rows },
    { "gate_forged_rows", test_gate_forged_rows },
    { "gate_out_of_range", test_gate_out_of_range },
    { "driver_without_writes", test_driver_without_writes },
    { "plan", test_plan },
    { "caps", test_caps },
    { "optional_reads", test_optional_reads },
    { "send_errors", test_send_errors },
    { "setting_check_and_compare", test_setting_check_and_compare },
    { "uniform_interface", test_uniform_interface },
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
