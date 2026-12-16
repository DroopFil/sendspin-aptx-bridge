/* Host tests of the streaming update (ota_stream.h) in both directions of
 * layout B, against a model of the stock bootloader's slot selection
 * (bootloader_utility.c: rollback on, no factory partition): a power cut at
 * every flash operation must leave a slot that starts and works, and the
 * update must succeed when repeated. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "img_build.h"
#include "ota_stream.h"
#include "sha256.h"

#define APP_SLOT  0
#define RCV_SLOT  1
#define PART      (192u * 1024u)
#define REV       100u
#define CHIP      101u

enum { ST_NEW = 0, ST_PENDING = 1, ST_VALID = 2, ST_INVALID = 3, ST_ABORTED = 4 };
#define SEQ_BLANK 0xFFFFFFFFu

typedef struct {
    uint32_t seq;
    int state;
    bool crc_ok;
} entry_t;

static uint8_t s_slot[2][PART];
static entry_t s_od[2];

/* --- Model of the bootloader and of the stock calls ------------------------------------- */

static bool image_ok(int slot, const char *project)
{
    ota_image_info_t info;
    return ota_image_check_full(s_slot[slot], PART, PART, project, &IMG_SHA, &info) == OTA_IMG_OK;
}

static bool slot_ok(int slot)
{
    return image_ok(slot, slot == APP_SLOT ? "aptx_bridge" : "aptx_recovery");
}

static bool entry_invalid(const entry_t *e)   /* bootloader_common_ota_select_invalid */
{
    return e->seq == SEQ_BLANK || e->state == ST_INVALID || e->state == ST_ABORTED;
}

static bool entry_valid(const entry_t *e)
{
    return !entry_invalid(e) && e->crc_ok;
}

static int active_entry(void)
{
    bool v0 = entry_valid(&s_od[0]), v1 = entry_valid(&s_od[1]);
    if (v0 && v1) {
        return s_od[0].seq >= s_od[1].seq ? 0 : 1;
    }
    return v0 ? 0 : v1 ? 1 : -1;
}

/* Returns the slot the bootloader starts, -1 when none. */
static int boot(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_od[i].seq != SEQ_BLANK && s_od[i].crc_ok && s_od[i].state == ST_PENDING) {
            s_od[i].state = ST_ABORTED;
        }
    }
    int start = 0;
    if (!(entry_invalid(&s_od[0]) && entry_invalid(&s_od[1]))) {
        int a = active_entry();
        if (a >= 0) {
            start = (int)((s_od[a].seq - 1) % 2);
            if (s_od[a].state == ST_NEW) {
                s_od[a].state = ST_PENDING;
            }
        }
    }
    /* load_boot_image: down from start (no factory), then up. */
    for (int i = start; i >= 0; i--) {
        if (slot_ok(i)) {
            return i;
        }
    }
    for (int i = start + 1; i < 2; i++) {
        if (slot_ok(i)) {
            return i;
        }
    }
    return -1;
}

/* esp_ota_set_boot_partition: the active entry already pointing at the
 * slot only changes state; otherwise the other sector gets the next
 * sequence number for that slot. State NEW (rollback on). */
static void set_boot(int slot)
{
    int a = active_entry();
    if (a >= 0 && (int)((s_od[a].seq - 1) % 2) == slot) {
        s_od[a].state = ST_NEW;
        return;
    }
    int next = a < 0 ? 0 : !a;
    uint32_t seq = a < 0 ? (uint32_t)slot + 1 : s_od[a].seq + 1;
    while ((seq - 1) % 2 != (uint32_t)slot) {
        seq++;
    }
    s_od[next] = (entry_t){ seq, ST_NEW, true };
}

static void mark_valid(void)       /* esp_ota_mark_app_valid_cancel_rollback */
{
    int a = active_entry();
    if (a >= 0) {
        s_od[a].state = ST_VALID;
    }
}

/* --- Flash operations with a cut ----------------------------------------------------------- */

typedef struct {
    int slot;
    uint32_t off;
    int ops, cut_at;               /* cut_at: index of the operation that loses power; -1 none */
    bool cut;
} ctx_t;

static bool cut_now(ctx_t *c)
{
    if (c->ops++ == c->cut_at) {
        c->cut = true;
        return true;
    }
    return false;
}

static int o_begin(void *p, uint32_t size)
{
    ctx_t *c = p;
    (void)size;
    if (cut_now(c)) {
        memset(s_slot[c->slot], 0xFF, PART / 3);     /* part of the erase done */
        return -1;
    }
    memset(s_slot[c->slot], 0xFF, PART);
    c->off = 0;
    return 0;
}

static int o_write(void *p, const uint8_t *d, uint32_t len)
{
    ctx_t *c = p;
    if (cut_now(c)) {
        memcpy(s_slot[c->slot] + c->off, d, len / 2);
        return -1;
    }
    memcpy(s_slot[c->slot] + c->off, d, len);
    c->off += len;
    return 0;
}

static int o_end(void *p)
{
    ctx_t *c = p;
    if (cut_now(c)) {
        return -1;
    }
    return slot_ok(c->slot) ? 0 : -1;
}

static int o_select(void *p)
{
    ctx_t *c = p;
    if (cut_now(c)) {
        /* The otadata sector being rewritten is left unreadable. */
        int a = active_entry();
        s_od[a < 0 ? 0 : !a] = (entry_t){ 12345, ST_NEW, false };
        return -1;
    }
    set_boot(c->slot);
    return 0;
}

static const ota_stream_ops_t APP_OPS = { NULL, o_begin, o_write, o_end, o_select };
static const ota_stream_ops_t RCV_OPS = { NULL, o_begin, o_write, o_end, NULL };

/* The stream's own digest context: on the device esp_ota_end() hashes
 * separately, here image_ok() uses IMG_SHA. */
static sha256_ctx_t s_sctx;
static void s_init(void *c) { sha256_init(c); }
static void s_update(void *c, const void *d, size_t n) { sha256_update(c, d, n); }
static void s_finish(void *c, uint8_t out[32]) { sha256_finish(c, out); }
static const ota_sha256_ops_t STREAM_SHA = { s_init, s_update, s_finish, &s_sctx };

/* --- Images --------------------------------------------------------------------------------- */

static uint8_t s_img[PART];
static size_t s_img_len;

static void make(const char *project, uint32_t seed, uint16_t min_rev, uint16_t caps, size_t body)
{
    img_spec_t sp = { project, "v-x", true, caps, (uint32_t)body, seed, min_rev, 0 };
    s_img_len = img_build(&sp, s_img, sizeof(s_img));
    CHECK(s_img_len > 0);
}

static void put(int slot, const char *project, uint32_t seed)
{
    memset(s_slot[slot], 0xFF, PART);
    img_spec_t sp = { project, "old", true, slot == APP_SLOT ? BRIDGE_CAP_CONFIRMS : 0, 40000, seed, REV, 0 };
    CHECK(img_build(&sp, s_slot[slot], PART) > 0);
}

static ota_stream_cfg_t cfg_for(int slot)
{
    ota_stream_cfg_t c = {
        .project = slot == APP_SLOT ? "aptx_bridge" : "aptx_recovery",
        .caps = slot == APP_SLOT ? BRIDGE_CAP_CONFIRMS : 0,
        .chip_rev = CHIP, .rev_min = REV, .rev_max = 0, .total = (uint32_t)s_img_len, .part_size = PART,
        .sha = &STREAM_SHA, .has_sha = true,
    };
    sha256(s_img, s_img_len, c.sha256);
    return c;
}

/* Streams s_img in pieces of 1000 octets; returns the result and leaves ctx. */
static ota_stream_err_t stream(int slot, ctx_t *c, const ota_stream_cfg_t *cfg)
{
    ota_stream_ops_t ops = slot == APP_SLOT ? APP_OPS : RCV_OPS;
    ops.ctx = c;
    ota_stream_t s;
    ota_stream_start(&s, cfg, &ops);
    ota_stream_err_t e = OTA_STREAM_OK;
    for (size_t off = 0; off < s_img_len && e == OTA_STREAM_OK; off += 1000) {
        size_t n = s_img_len - off < 1000 ? s_img_len - off : 1000;
        e = ota_stream_feed(&s, s_img + off, n);
    }
    if (e == OTA_STREAM_OK) {
        e = ota_stream_finish(&s);
    }
    return e;
}

/* --- Tests ------------------------------------------------------------------------------------- */

/* State a new module or a migrated one starts with (tools/flash_plan.py
 * --init-otadata): recovery's entry behind the application's. */
static void initial_otadata(void)
{
    s_od[0] = (entry_t){ 3, ST_VALID, true };   /* (3-1) % 2 = 0: the application */
    s_od[1] = (entry_t){ 2, ST_VALID, true };   /* (2-1) % 2 = 1: recovery */
}

static void test_start_states(void)
{
    put(APP_SLOT, "aptx_bridge", 1);
    put(RCV_SLOT, "aptx_recovery", 2);
    initial_otadata();
    CHECK_EQ(boot(), APP_SLOT);
    /* An application that did not confirm: back to recovery by itself. */
    set_boot(APP_SLOT);
    CHECK_EQ(boot(), APP_SLOT);          /* NEW -> PENDING_VERIFY */
    CHECK_EQ(boot(), RCV_SLOT);          /* PENDING -> ABORTED; recovery's entry */
    /* Blank otadata: the application first, recovery when it is damaged. */
    s_od[0] = s_od[1] = (entry_t){ SEQ_BLANK, 0, false };
    CHECK_EQ(boot(), APP_SLOT);
    s_slot[APP_SLOT][100] ^= 1;
    CHECK_EQ(boot(), RCV_SLOT);
    s_slot[APP_SLOT][100] ^= 1;
    /* Both entries unreadable: the application first. */
    s_od[0] = (entry_t){ 7, ST_VALID, false };
    s_od[1] = (entry_t){ 8, ST_VALID, false };
    CHECK_EQ(boot(), APP_SLOT);
    /* Why both entries are written at the start: with recovery's entry
     * blank, an aborted application is started again, not recovery. */
    s_od[0] = (entry_t){ 1, ST_ABORTED, true };
    s_od[1] = (entry_t){ SEQ_BLANK, 0, false };
    CHECK_EQ(boot(), APP_SLOT);
    initial_otadata();
    s_od[0].state = ST_ABORTED;
    CHECK_EQ(boot(), RCV_SLOT);
}

static void test_refusals(void)
{
    put(APP_SLOT, "aptx_bridge", 1);
    put(RCV_SLOT, "aptx_recovery", 2);
    ctx_t c = { APP_SLOT, 0, 0, -1, false };
    ota_stream_cfg_t cfg;

    make("aptx_recovery", 5, REV, 0, 30000);           /* recovery image into the application slot */
    cfg = cfg_for(APP_SLOT);
    CHECK_EQ(stream(APP_SLOT, &c, &cfg), OTA_STREAM_IMAGE);
    make("aptx_bridge", 5, 300, BRIDGE_CAP_CONFIRMS, 30000);   /* built for revision 3 */
    cfg = cfg_for(APP_SLOT);
    cfg.chip_rev = 301;
    CHECK_EQ(stream(APP_SLOT, &c, &cfg), OTA_STREAM_REV_MISMATCH);
    make("aptx_bridge", 5, REV, 0, 30000);              /* no update support */
    cfg = cfg_for(APP_SLOT);
    CHECK_EQ(stream(APP_SLOT, &c, &cfg), OTA_STREAM_IMAGE);
    make("aptx_bridge", 5, REV, BRIDGE_CAP_CONFIRMS, 30000);
    cfg = cfg_for(APP_SLOT);
    cfg.part_size = (uint32_t)s_img_len - 1;
    CHECK_EQ(stream(APP_SLOT, &c, &cfg), OTA_STREAM_TOO_LARGE);
    CHECK_EQ(c.ops, 0);                                 /* nothing erased */
    CHECK(slot_ok(APP_SLOT));

    /* Damaged transfer: written, but not the file named; not selected. */
    initial_otadata();
    s_od[1] = (entry_t){ 4, ST_VALID, true };            /* recovery running */
    cfg = cfg_for(APP_SLOT);
    cfg.sha256[3] ^= 1;
    CHECK_EQ(stream(APP_SLOT, &c, &cfg), OTA_STREAM_SHA_MISMATCH);
    CHECK_EQ(boot(), RCV_SLOT);
    /* A short transfer. */
    cfg = cfg_for(APP_SLOT);
    cfg.total += 10;
    CHECK_EQ(stream(APP_SLOT, &c, &cfg), OTA_STREAM_SHORT);
    CHECK_EQ(boot(), RCV_SLOT);
}

/* Application update from recovery, power cut at every operation. */
static void test_app_update_cuts(void)
{
    make("aptx_bridge", 9, REV, BRIDGE_CAP_CONFIRMS, 60000);
    ota_stream_cfg_t cfg = cfg_for(APP_SLOT);
    int total = -1;
    for (int cut = -1; cut < total || total < 0; cut++) {
        put(APP_SLOT, "aptx_bridge", 1);
        put(RCV_SLOT, "aptx_recovery", 2);
        s_od[0] = (entry_t){ 3, ST_VALID, true };        /* the application's */
        s_od[1] = (entry_t){ 4, ST_VALID, true };        /* recovery, requested and confirmed itself */
        CHECK_EQ(boot(), RCV_SLOT);
        ctx_t c = { APP_SLOT, 0, 0, cut, false };
        ota_stream_err_t e = stream(APP_SLOT, &c, &cfg);
        if (cut < 0) {
            CHECK_EQ(e, OTA_STREAM_OK);
            total = c.ops;
            CHECK_EQ(boot(), APP_SLOT);                  /* on probation */
            mark_valid();
            CHECK_EQ(boot(), APP_SLOT);
            continue;
        }
        CHECK(c.cut);
        int started = boot();
        CHECK(started == RCV_SLOT || started == APP_SLOT);
        if (started == APP_SLOT) {
            /* Only a cut after the select: the new image on probation. */
            CHECK(memcmp(s_slot[APP_SLOT], s_img, s_img_len) == 0);
            mark_valid();
            continue;
        }
        /* Recovery again: confirm itself, repeat the upload. */
        mark_valid();
        ctx_t c2 = { APP_SLOT, 0, 0, -1, false };
        CHECK_EQ(stream(APP_SLOT, &c2, &cfg), OTA_STREAM_OK);
        CHECK_EQ(boot(), APP_SLOT);
        CHECK(memcmp(s_slot[APP_SLOT], s_img, s_img_len) == 0);
    }
    CHECK(total > 50);
}

/* Recovery update from the application, power cut at every operation:
 * the application always starts; the recovery slot is valid again after a
 * repeat; then a request starts the new recovery. */
static void test_recovery_update_cuts(void)
{
    make("aptx_recovery", 13, REV, 0, 50000);
    ota_stream_cfg_t cfg = cfg_for(RCV_SLOT);
    int total = -1;
    for (int cut = -1; cut < total || total < 0; cut++) {
        put(APP_SLOT, "aptx_bridge", 1);
        put(RCV_SLOT, "aptx_recovery", 2);
        initial_otadata();
        CHECK_EQ(boot(), APP_SLOT);
        entry_t before[2] = { s_od[0], s_od[1] };
        ctx_t c = { RCV_SLOT, 0, 0, cut, false };
        ota_stream_err_t e = stream(RCV_SLOT, &c, &cfg);
        CHECK(memcmp(before, s_od, sizeof(before)) == 0);   /* otadata never touched */
        if (cut < 0) {
            CHECK_EQ(e, OTA_STREAM_OK);
            total = c.ops;
        } else {
            CHECK(c.cut);
            CHECK_EQ(boot(), APP_SLOT);
            if (c.ops > 0) {
                CHECK(!slot_ok(RCV_SLOT) || c.ops == total);   /* the application must not hand over */
            }
            ctx_t c2 = { RCV_SLOT, 0, 0, -1, false };
            CHECK_EQ(stream(RCV_SLOT, &c2, &cfg), OTA_STREAM_OK);
        }
        CHECK(slot_ok(RCV_SLOT));
        set_boot(RCV_SLOT);                             /* the application asks for recovery */
        CHECK_EQ(boot(), RCV_SLOT);
        mark_valid();
        set_boot(APP_SLOT);                             /* recovery hands back */
        CHECK_EQ(boot(), APP_SLOT);
        mark_valid();
        CHECK_EQ(boot(), APP_SLOT);
    }
    CHECK(total > 40);
}

static const struct {
    const char *name;
    void (*fn)(void);
} tests[] = {
    { "stream_start_states", test_start_states },
    { "stream_refusals", test_refusals },
    { "stream_app_update_cuts", test_app_update_cuts },
    { "stream_recovery_update_cuts", test_recovery_update_cuts },
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            tests[i].fn();
            return check_result(argv[1]);
        }
    }
    fprintf(stderr, "unknown test '%s'\n", argv[1]);
    return 2;
}
