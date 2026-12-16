/*
 * Host tests for components/speaker_ctl/spk_set.c, the sequence of one
 * write, with a fake channel: every request goes through spk_link_send() to
 * a recording transport, and a scripted speaker answers, stays silent or
 * closes the channel at a chosen request. Covers the plain write, a write
 * the read-back does not show, nothing sent when the state before cannot be
 * read, and a setting whose write restarts the speaker with the channel
 * closing at the write, falling silent after it, or closing at the
 * read-back. Usage: test_spk_set <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "spk_driver.h"
#include "spk_link.h"
#include "spk_set.h"

#define B(c) SPK_CAP_BIT(c)

/* --- A synthetic speaker with a codec-mode switch of three choices ----------- */

static const spk_choice_t k_modes[] = { { 0, "standard" }, { 2, "hq-a" }, { 5, "hq-b" } };
static const spk_setting_t k_mode = { .cap = SPK_CAP_HQ_CODEC, .kind = SPK_SET_KIND_CHOICE,
                                      .flags = SPK_SET_F_RESTARTS | SPK_SET_F_CODECS,
                                      .choices = k_modes, .n_choices = 3 };
#if SPK_WRITE
/* The same switch on a speaker that acknowledges the write before it restarts. */
static const spk_setting_t k_mode_ack = { .cap = SPK_CAP_HQ_CODEC, .kind = SPK_SET_KIND_CHOICE,
                                          .flags = SPK_SET_F_RESTARTS | SPK_SET_F_CODECS | SPK_SET_F_ACK_RESTARTS,
                                          .choices = k_modes, .n_choices = 3 };
#endif
static const spk_setting_t k_vol = { .cap = SPK_CAP_VOLUME, .kind = SPK_SET_KIND_INT, .min = 0, .max = 10, .step = 1 };

#if SPK_WRITE
static size_t enc_one(const spk_request_t *rq, const spk_setval_t *v, const uint8_t *note, uint8_t *out, size_t cap)
{
    (void)note;
    if (cap < 1 || !spk_setting_check(rq->setting, v)) {
        return 0;
    }
    out[0] = (uint8_t)v->v[0];
    return 1;
}
#endif

static size_t build(const spk_request_t *rq, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap)
{
    if (cap < 2 + plen) {
        return 0;
    }
    out[0] = (uint8_t)(rq->op >> 8);
    out[1] = (uint8_t)rq->op;
    memcpy(&out[2], payload, plen);
    return 2 + plen;
}

#define OP_STATE 0x0010
#define OP_MODE  0x0020
#define OP_VOL   0x0021

static const spk_request_t k_rows[] = {
    { .op = OP_STATE, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_HQ_CODEC) | B(SPK_CAP_VOLUME), .label = "state" },
#if SPK_WRITE
    { .op = OP_MODE, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_HQ_CODEC), .label = "mode", .setting = &k_mode,
      .encode = enc_one, .confirm_op = OP_STATE },
    { .op = OP_VOL, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_VOLUME), .label = "volume", .setting = &k_vol,
      .encode = enc_one, .confirm_op = OP_STATE },
#endif
};

static const spk_driver_t k_drv = {
    .name = "modes",
    .requests = k_rows,
    .n_requests = sizeof(k_rows) / sizeof(k_rows[0]),
    .build = build,
};

static const spk_request_t k_rows_ack[] = {
    { .op = OP_STATE, .dir = SPK_REQ_READ, .caps = B(SPK_CAP_HQ_CODEC) | B(SPK_CAP_VOLUME), .label = "state" },
#if SPK_WRITE
    { .op = OP_MODE, .dir = SPK_REQ_WRITE, .caps = B(SPK_CAP_HQ_CODEC), .label = "mode", .setting = &k_mode_ack,
      .encode = enc_one, .confirm_op = OP_STATE },
#endif
};

static const spk_driver_t k_drv_ack = {
    .name = "modes-ack",
    .requests = k_rows_ack,
    .n_requests = sizeof(k_rows_ack) / sizeof(k_rows_ack[0]),
    .build = build,
};

/* --- The fake channel and speaker ------------------------------------------------ */

/* What the speaker does with the frame at index n of F.at (the first frame is 0). */
typedef enum {
    ACT_ANSWER = 0,   /* a read: replies with its state; a write: applies it, no echo */
    ACT_SILENT,       /* receives it, never answers */
    ACT_CLOSE,        /* receives it, then the channel closes (restart, link loss) */
    ACT_IGNORE,       /* a write: answers nothing and keeps its value */
} act_t;

typedef struct {
    act_t at[8];
    bool open;
    bool echo;                  /* writes are acknowledged */
    const spk_driver_t *drv;    /* the driver the link sends for */
    int mode, vol;              /* the speaker's state */
    bool state_valid;           /* what the last decoded reply left in the service's state */
    int seen_mode, seen_vol;
    unsigned requests, frames;  /* requests asked for, frames that reached the transport */
    unsigned delays, delay_ms;
    unsigned codec_clears, frames_at_clear;
    unsigned drops;
    uint16_t ops[8];
} fake_t;

static fake_t F;
static unsigned s_sends;

static int rec_send(const uint8_t *data, size_t len)
{
    (void)data;
    (void)len;
    s_sends++;
    return 0;
}

static const spk_transport_t k_rec = { .name = "recorder", .send = rec_send };

static spk_io_t f_request(void *ctx, const spk_request_t *rq, const spk_setval_t *v, uint32_t timeout_ms)
{
    (void)ctx;
    (void)timeout_ms;
    F.requests++;
    if (!F.open) {
        return SPK_IO_NO_CHANNEL;
    }
    spk_link_t l = { .drv = F.drv ? F.drv : &k_drv, .tr = &k_rec };
    spk_send_t sr = spk_link_send(&l, rq, v, NULL);
    if (sr == SPK_SEND_REFUSED) {
        return SPK_IO_REFUSED;
    }
    if (sr == SPK_SEND_RANGE) {
        return SPK_IO_RANGE;
    }
    if (sr != SPK_SEND_OK) {
        return SPK_IO_FAILED;
    }
    if (F.frames < sizeof(F.ops) / sizeof(F.ops[0])) {
        F.ops[F.frames] = rq->op;
    }
    act_t a = F.frames < sizeof(F.at) / sizeof(F.at[0]) ? F.at[F.frames] : ACT_ANSWER;
    F.frames++;
    if (rq->dir == SPK_REQ_WRITE) {
        if (a != ACT_IGNORE) {
            if (rq->op == OP_MODE) {
                F.mode = v->v[0];
            } else {
                F.vol = v->v[0];
            }
        }
        if (a == ACT_CLOSE) {
            F.open = false;
            return SPK_IO_CLOSED;
        }
        return F.echo && a != ACT_IGNORE ? SPK_IO_OK : SPK_IO_TIMEOUT;   /* by default no echo */
    }
    if (a == ACT_SILENT) {
        return SPK_IO_TIMEOUT;
    }
    if (a == ACT_CLOSE) {
        F.open = false;
        return SPK_IO_CLOSED;
    }
    F.state_valid = true;
    F.seen_mode = F.mode;
    F.seen_vol = F.vol;
    return SPK_IO_OK;
}

static void f_invalidate(void *ctx, spk_cap_t cap)
{
    (void)ctx;
    (void)cap;
    F.state_valid = false;
}

static int f_compare(void *ctx, const spk_setting_t *s, const spk_setval_t *v)
{
    (void)ctx;
    spk_state_t st;
    memset(&st, 0, sizeof(st));
    if (F.state_valid) {
        st.valid = B(SPK_CAP_HQ_CODEC) | B(SPK_CAP_VOLUME);
        st.v[SPK_CAP_HQ_CODEC].kind = SPK_VAL_INT;
        st.v[SPK_CAP_HQ_CODEC].i.v = (int16_t)F.seen_mode;
        st.v[SPK_CAP_VOLUME].kind = SPK_VAL_INT;
        st.v[SPK_CAP_VOLUME].i.v = (int16_t)F.seen_vol;
    }
    return spk_setting_compare(s, v, &st);
}

static void f_delay(void *ctx, uint32_t ms)
{
    (void)ctx;
    F.delays++;
    F.delay_ms += ms;
}

static void f_codecs(void *ctx)
{
    (void)ctx;
    F.codec_clears++;
    F.frames_at_clear = F.frames;
}

static void f_drop(void *ctx)
{
    (void)ctx;
    F.drops++;
    F.open = false;
}

static const spk_set_ops_t k_ops = {
    .request = f_request,
    .invalidate = f_invalidate,
    .compare = f_compare,
    .delay = f_delay,
    .codecs_change = f_codecs,
    .drop_channel = f_drop,
};

static void fake_reset(void)
{
    memset(&F, 0, sizeof(F));
    F.open = true;
    F.mode = 0;
    F.vol = 4;
    s_sends = 0;
}

static spk_set_result_t set_mode(int id)
{
    spk_setval_t v = { .n = 1 };
    v.v[0] = (int16_t)id;
    const spk_request_t *row = spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC);
    const spk_request_t *rd = row ? spk_link_read_row(&k_drv, row->confirm_op) : NULL;
    return row ? spk_set_sequence(&k_ops, row, rd, &v, NULL) : SPK_SET_NOT_SUPPORTED;
}

static spk_set_result_t set_vol(int x)
{
    spk_setval_t v = { .n = 1 };
    v.v[0] = (int16_t)x;
    const spk_request_t *row = spk_link_write_row(&k_drv, SPK_CAP_VOLUME);
    const spk_request_t *rd = row ? spk_link_read_row(&k_drv, row->confirm_op) : NULL;
    return row ? spk_set_sequence(&k_ops, row, rd, &v, NULL) : SPK_SET_NOT_SUPPORTED;
}

/* --- Tests ------------------------------------------------------------------------ */

/* The speaker applies the mode and stays connected: read, write, read-back. */
static void test_plain(void)
{
    fake_reset();
    CHECK_EQ(set_mode(5), SPK_SET_CONFIRMED);
    CHECK_EQ(F.frames, 3);
    CHECK_EQ(s_sends, 3);
    CHECK_EQ(F.ops[0], OP_STATE);
    CHECK_EQ(F.ops[1], OP_MODE);
    CHECK_EQ(F.ops[2], OP_STATE);
    CHECK_EQ(F.mode, 5);
    CHECK_EQ(F.codec_clears, 1);
    CHECK_EQ(F.frames_at_clear, 1);   /* after the read before, before the write */
    CHECK_EQ(F.drops, 0);
    CHECK(F.open);

    /* A setting without flags: the bridge's codec record is left alone. */
    fake_reset();
    CHECK_EQ(set_vol(7), SPK_SET_CONFIRMED);
    CHECK_EQ(F.codec_clears, 0);
    CHECK_EQ(F.vol, 7);
}

/* Values outside the description: nothing is sent, nothing is cleared. */
static void test_bounds(void)
{
    fake_reset();
    CHECK_EQ(set_mode(1), SPK_SET_RANGE);
    CHECK_EQ(set_mode(-1), SPK_SET_RANGE);
    CHECK_EQ(set_mode(6), SPK_SET_RANGE);
    spk_setval_t two = { .n = 2 };
    two.v[0] = 2;
    CHECK_EQ(spk_set_sequence(&k_ops, spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC), NULL, &two, NULL), SPK_SET_RANGE);
    CHECK_EQ(spk_set_sequence(&k_ops, spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC), NULL, NULL, NULL), SPK_SET_RANGE);
    CHECK_EQ(spk_set_sequence(NULL, spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC), NULL, &two, NULL), SPK_SET_NOT_SUPPORTED);
    CHECK_EQ(F.requests, 0);
    CHECK_EQ(s_sends, 0);
    CHECK_EQ(F.codec_clears, 0);
#if SPK_WRITE
    /* A copy of the row passes the sequence's own check but not the gate. */
    spk_request_t copy = k_rows[1];
    spk_setval_t v = { .n = 1 };
    v.v[0] = 2;
    CHECK_EQ(spk_set_sequence(&k_ops, &copy, NULL, &v, NULL), SPK_SET_NOT_SUPPORTED);
    CHECK_EQ(s_sends, 0);
#endif
}

/* The state before the write does not read: no write, no clearing. */
static void test_nothing_sent_without_state(void)
{
    fake_reset();
    F.at[0] = ACT_SILENT;
    CHECK_EQ(set_mode(2), SPK_SET_TIMEOUT);
    CHECK_EQ(F.frames, 1);
    CHECK_EQ(F.codec_clears, 0);
    CHECK_EQ(F.mode, 0);

    fake_reset();
    F.at[0] = ACT_CLOSE;
    CHECK_EQ(set_mode(2), SPK_SET_NO_LINK);
    CHECK_EQ(F.frames, 1);
    CHECK_EQ(F.codec_clears, 0);
    CHECK_EQ(F.drops, 0);

    fake_reset();
    F.open = false;
    CHECK_EQ(set_mode(2), SPK_SET_NO_LINK);
    CHECK_EQ(s_sends, 0);
}

/* The speaker drops the channel as soon as it takes the write. */
static void test_restart_at_write(void)
{
    fake_reset();
    F.at[1] = ACT_CLOSE;
    CHECK_EQ(set_mode(2), SPK_SET_RESTARTING);
    CHECK_EQ(F.frames, 2);        /* no read-back on a closed channel */
    CHECK_EQ(F.requests, 2);
    CHECK_EQ(F.codec_clears, 1);
    CHECK_EQ(F.frames_at_clear, 1);
    CHECK_EQ(F.drops, 1);
    CHECK_EQ(F.delays, 0);
    CHECK(!F.open);

    /* The same with a setting that does not restart: sent, no read-back. */
    fake_reset();
    F.at[1] = ACT_CLOSE;
    CHECK_EQ(set_vol(9), SPK_SET_TIMEOUT);
    CHECK_EQ(F.frames, 2);
    CHECK_EQ(F.drops, 0);
}

/* The speaker takes the write and restarts while the read-back waits. */
static void test_restart_at_readback(void)
{
    fake_reset();
    F.at[2] = ACT_CLOSE;
    CHECK_EQ(set_mode(5), SPK_SET_RESTARTING);
    CHECK_EQ(F.frames, 3);
    CHECK_EQ(F.drops, 1);
    CHECK_EQ(F.delays, 0);

    /* Silent instead of closed (the link is still up while it restarts): the channel is dropped. */
    fake_reset();
    F.at[2] = ACT_SILENT;
    CHECK_EQ(set_mode(5), SPK_SET_RESTARTING);
    CHECK_EQ(F.frames, 3);
    CHECK_EQ(F.drops, 1);
    CHECK(!F.open);

    /* Not flagged: the same silence is a timeout, and the channel stays to the idle timer. */
    fake_reset();
    F.at[2] = ACT_SILENT;
    CHECK_EQ(set_vol(9), SPK_SET_TIMEOUT);
    CHECK_EQ(F.drops, 0);
    CHECK(F.open);

    /* The first read-back shows the old value, the second one finds the channel gone. */
    fake_reset();
    F.at[1] = ACT_IGNORE;
    F.at[3] = ACT_CLOSE;
    CHECK_EQ(set_mode(5), SPK_SET_RESTARTING);
    CHECK_EQ(F.frames, 4);
    CHECK_EQ(F.delays, 1);
    CHECK_EQ(F.delay_ms, SPK_SET_RECHECK_MS);
}

/* The speaker keeps the old value and stays connected: refused after the second look. */
static void test_refused(void)
{
    fake_reset();
    F.at[1] = ACT_IGNORE;
    CHECK_EQ(set_mode(5), SPK_SET_REFUSED);
    CHECK_EQ(F.frames, 4);
    CHECK_EQ(F.delays, 1);
    CHECK_EQ(F.drops, 0);
    CHECK_EQ(F.mode, 0);
}

/* Without a confirming read row the write is sent and stays unconfirmed. */
static void test_without_confirming_read(void)
{
    fake_reset();
    spk_setval_t v = { .n = 1 };
    v.v[0] = 2;
    CHECK_EQ(spk_set_sequence(&k_ops, spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC), NULL, &v, NULL), SPK_SET_UNCONFIRMED);
    CHECK_EQ(F.frames, 1);
    CHECK_EQ(F.codec_clears, 1);
    fake_reset();
    F.at[0] = ACT_CLOSE;
    CHECK_EQ(spk_set_sequence(&k_ops, spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC), NULL, &v, NULL), SPK_SET_RESTARTING);
    CHECK_EQ(F.drops, 1);
}

/* A speaker that acknowledges the write and then restarts: the acknowledgement is the result, nothing more
 * is sent; without the acknowledgement the read-back decides as before. */
static void test_ack_restarts(void)
{
    fake_reset();
    F.drv = &k_drv_ack;
    F.echo = true;
    spk_setval_t v = { .n = 1 };
    v.v[0] = 2;
    const spk_request_t *row = spk_link_write_row(&k_drv_ack, SPK_CAP_HQ_CODEC);
    const spk_request_t *rd = spk_link_read_row(&k_drv_ack, OP_STATE);
    CHECK_EQ(spk_set_sequence(&k_ops, row, rd, &v, NULL), SPK_SET_RESTARTING);
    CHECK_EQ(F.frames, 2);   /* the read before and the write */
    CHECK_EQ(F.ops[1], OP_MODE);
    CHECK_EQ(F.codec_clears, 1);
    CHECK_EQ(F.frames_at_clear, 1);
    CHECK_EQ(F.drops, 1);
    /* No acknowledgement: read back as for any other write. */
    fake_reset();
    F.drv = &k_drv_ack;
    CHECK_EQ(spk_set_sequence(&k_ops, row, rd, &v, NULL), SPK_SET_CONFIRMED);
    CHECK_EQ(F.frames, 3);
    /* A setting without the flag that is acknowledged is read back too. */
    fake_reset();
    F.echo = true;
    CHECK_EQ(set_mode(5), SPK_SET_CONFIRMED);
    CHECK_EQ(F.frames, 3);
}

/* A state that forbids the value: nothing sent after the read before, with the driver's reason. */
static const char *f_blocked(void *ctx, const spk_request_t *row, const spk_setval_t *v)
{
    (void)ctx;
    (void)row;
    return v->v[0] == 5 ? "synthetic reason" : NULL;
}

static void test_blocked(void)
{
    spk_set_ops_t ops = k_ops;
    ops.blocked = f_blocked;
    const spk_request_t *row = spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC);
    const spk_request_t *rd = spk_link_read_row(&k_drv, OP_STATE);
    spk_setval_t v = { .n = 1 };
    v.v[0] = 5;
    fake_reset();
    const char *why = NULL;
    CHECK_EQ(spk_set_sequence(&ops, row, rd, &v, &why), SPK_SET_BLOCKED);
    CHECK(why != NULL && strcmp(why, "synthetic reason") == 0);
    CHECK_EQ(F.frames, 1);   /* the read before only */
    CHECK_EQ(F.codec_clears, 0);
    CHECK(strcmp(spk_set_result_name(SPK_SET_BLOCKED), "blocked") == 0);
    /* Another value passes, and the reason is cleared. */
    fake_reset();
    v.v[0] = 2;
    CHECK_EQ(spk_set_sequence(&ops, row, rd, &v, &why), SPK_SET_CONFIRMED);
    CHECK(why == NULL);
}

/* The names the console and the page show. */
static void test_names(void)
{
    CHECK(strcmp(spk_cap_name(SPK_CAP_HQ_CODEC), "hq_codec") == 0);
    CHECK_EQ(spk_cap_by_name("hq_codec"), SPK_CAP_HQ_CODEC);
    CHECK(strcmp(spk_set_result_name(SPK_SET_RESTARTING), "restarting") == 0);
    CHECK(strcmp(spk_setting_choice_name(&k_mode, 5), "hq-b") == 0);
    CHECK(spk_setting_choice_name(&k_mode, 1) == NULL);
    CHECK(spk_setting_choice_name(&k_vol, 0) == NULL);
    CHECK(spk_setting_choice_name(NULL, 0) == NULL);
}

static void test_readonly(void)
{
    /* In a build without write rows there is nothing to set. */
    CHECK(spk_link_write_row(&k_drv, SPK_CAP_HQ_CODEC) == NULL);
    fake_reset();
    CHECK_EQ(set_mode(2), SPK_SET_NOT_SUPPORTED);
    CHECK_EQ(s_sends, 0);
}

static const struct {
    const char *name;
    void (*fn)(void);
    bool needs_writes;
} s_tests[] = {
    { "plain", test_plain, true },
    { "bounds", test_bounds, true },
    { "nothing_sent_without_state", test_nothing_sent_without_state, true },
    { "restart_at_write", test_restart_at_write, true },
    { "restart_at_readback", test_restart_at_readback, true },
    { "refused", test_refused, true },
    { "without_confirming_read", test_without_confirming_read, true },
    { "ack_restarts", test_ack_restarts, true },
    { "blocked", test_blocked, true },
    { "names", test_names, false },
    { "readonly", test_readonly, false },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(s_tests) / sizeof(s_tests[0]); ++i) {
        if (strcmp(argv[1], s_tests[i].name) == 0) {
            if (strcmp(argv[1], "readonly") == 0 ? SPK_WRITE : (s_tests[i].needs_writes && !SPK_WRITE)) {
                printf("%s: not applicable in this build\n", argv[1]);
                return 0;
            }
            s_tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
