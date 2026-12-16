/*
 * Host tests for bt_disc_list.h: the result list of the device search for
 * display (dedup by address, name and level updates, the bound) and its
 * states (idle, searching, refused, finished).
 */

#include <stdio.h>
#include <string.h>

#include "bt_disc_list.h"

static int failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                              \
        }                                                                            \
    } while (0)

static int result(const char *name)
{
    if (failures) {
        fprintf(stderr, "%s: %d check(s) failed\n", name, failures);
        return 1;
    }
    printf("%s: PASS\n", name);
    return 0;
}

static const bt_disc_req_t READY = { .ready = true };

static void addr_of(unsigned i, uint8_t a[6])
{
    const uint8_t b[6] = { 0xaa, 0xbb, 0xcc, (uint8_t)(i >> 16), (uint8_t)(i >> 8), (uint8_t)i };
    memcpy(a, b, 6);
}

static int test_dedup(void)
{
    static bt_disc_list_t l;
    memset(&l, 0, sizeof(l));
    uint8_t a[6], b[6];
    addr_of(1, a);
    addr_of(2, b);
    CHECK(bt_disc_add(&l, a, "x", -50, 0x240404) == -1);   /* not searching: ignored */
    CHECK(bt_disc_begin(&l, &READY) == BT_DISC_WHY_NONE);
    CHECK(bt_disc_add(&l, a, "", -70, 0) == 0);             /* first report without a name */
    CHECK(bt_disc_add(&l, b, "Other", -60, 0x5a020c) == 1);
    CHECK(bt_disc_add(&l, a, "Speaker", -55, 0x240414) == 0);   /* the name arrives later */
    CHECK(l.n == 2);
    CHECK(strcmp(l.dev[0].name, "Speaker") == 0 && l.dev[0].rssi == -55 && l.dev[0].cod == 0x240414);
    /* a report without name, level or class keeps what was known */
    CHECK(bt_disc_add(&l, a, NULL, -128, 0) == 0);
    CHECK(bt_disc_add(&l, a, "", -128, 0) == 0);
    CHECK(strcmp(l.dev[0].name, "Speaker") == 0 && l.dev[0].rssi == -55 && l.dev[0].cod == 0x240414);
    /* a changed name replaces the old one */
    CHECK(bt_disc_add(&l, a, "Speaker 2", -52, 0) == 0);
    CHECK(strcmp(l.dev[0].name, "Speaker 2") == 0 && l.dev[0].rssi == -52);
    CHECK(l.n == 2 && l.dropped == 0);
    CHECK(bt_disc_find(&l, b) == &l.dev[1]);
    uint8_t c[6];
    addr_of(3, c);
    CHECK(bt_disc_find(&l, c) == NULL);
    return result("dedup");
}

static int test_overflow(void)
{
    static bt_disc_list_t l;
    memset(&l, 0, sizeof(l));
    CHECK(bt_disc_begin(&l, &READY) == BT_DISC_WHY_NONE);
    uint8_t a[6];
    for (unsigned i = 0; i < BT_DISC_LIST_MAX; i++) {
        addr_of(i, a);
        CHECK(bt_disc_add(&l, a, "d", -40, 0) == (int)i);
    }
    addr_of(1000, a);
    CHECK(bt_disc_add(&l, a, "late", -40, 0) == -1);
    CHECK(bt_disc_add(&l, a, "late", -40, 0) == -1);
    CHECK(l.n == BT_DISC_LIST_MAX && l.dropped == 2);
    /* a device already listed is still updated when the list is full */
    addr_of(3, a);
    CHECK(bt_disc_add(&l, a, "three", -30, 0) == 3 && strcmp(l.dev[3].name, "three") == 0);
    CHECK(l.dropped == 2);
    /* a new search empties the list */
    CHECK(bt_disc_end(&l, BT_DISC_WHY_NONE));
    CHECK(bt_disc_begin(&l, &READY) == BT_DISC_WHY_NONE);
    CHECK(l.n == 0 && l.dropped == 0 && l.seq == 2);
    return result("overflow");
}

static int test_names(void)
{
    static bt_disc_list_t l;
    memset(&l, 0, sizeof(l));
    CHECK(bt_disc_begin(&l, &READY) == BT_DISC_WHY_NONE);
    char longname[200];
    /* "é" repeated: two bytes each, so the bound falls inside a character */
    for (size_t i = 0; i + 2 < sizeof(longname); i += 2) {
        longname[i] = (char)0xc3;
        longname[i + 1] = (char)0xa9;
    }
    longname[sizeof(longname) - 2] = '\0';
    uint8_t a[6];
    addr_of(1, a);
    CHECK(bt_disc_add(&l, a, longname, -40, 0) == 0);
    const size_t n = strlen(l.dev[0].name);
    CHECK(n < BT_DISC_NAME_MAX && n % 2 == 0 && n >= BT_DISC_NAME_MAX - 2);
    /* quotes and control characters are stored as they came; the JSON writer escapes them */
    addr_of(2, a);
    CHECK(bt_disc_add(&l, a, "a\"b\\c\x01", -40, 0) == 1 && strcmp(l.dev[1].name, "a\"b\\c\x01") == 0);
    return result("names");
}

static int test_states(void)
{
    static bt_disc_list_t l;
    memset(&l, 0, sizeof(l));
    CHECK(l.state == BT_DISC_IDLE);
    CHECK(strcmp(bt_disc_state_name(l.state), "idle") == 0);

    bt_disc_req_t r = { .ready = false };
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_NOT_READY && l.state == BT_DISC_REFUSED);
    r.ready = true;
    r.connecting = true;
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_CONNECTING && l.state == BT_DISC_REFUSED);
    r.connecting = false;
    r.streaming = true;
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_STREAMING && l.state == BT_DISC_REFUSED);
    CHECK(l.why == BT_DISC_WHY_STREAMING && l.seq == 0);

    /* a refusal keeps the earlier result */
    r.force = true;
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_NONE && l.state == BT_DISC_SEARCHING && l.seq == 1);
    uint8_t a[6];
    addr_of(1, a);
    bt_disc_add(&l, a, "s", -40, 0);
    /* a second request while it runs: refused, the search goes on */
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_RUNNING && l.state == BT_DISC_SEARCHING && l.n == 1);
    CHECK(bt_disc_end(&l, BT_DISC_WHY_INTERRUPTED) && l.state == BT_DISC_FINISHED);
    CHECK(l.why == BT_DISC_WHY_INTERRUPTED);
    CHECK(!bt_disc_end(&l, BT_DISC_WHY_NONE) && l.why == BT_DISC_WHY_INTERRUPTED);   /* only a running one */
    r.force = false;
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_STREAMING && l.n == 1 && l.state == BT_DISC_REFUSED);
    CHECK(bt_disc_add(&l, a, "t", -40, 0) == -1);   /* no reports outside a search */

    /* the stack refuses the inquiry */
    r.streaming = false;
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_NONE && l.n == 0);
    bt_disc_refuse(&l, BT_DISC_WHY_START_FAILED);
    CHECK(l.state == BT_DISC_REFUSED && l.why == BT_DISC_WHY_START_FAILED);
    CHECK(!bt_disc_end(&l, BT_DISC_WHY_NONE));

    /* the time limit */
    CHECK(bt_disc_begin(&l, &r) == BT_DISC_WHY_NONE);
    CHECK(bt_disc_end(&l, BT_DISC_WHY_TIME_LIMIT) && l.state == BT_DISC_FINISHED);

    for (int w = BT_DISC_WHY_NONE; w <= BT_DISC_WHY_TIME_LIMIT; w++) {
        CHECK(bt_disc_why_text((bt_disc_why_t)w)[0] != '?');
    }
    for (int s = BT_DISC_IDLE; s <= BT_DISC_FINISHED; s++) {
        CHECK(bt_disc_state_name((bt_disc_state_t)s)[0] != '?');
    }
    return result("states");
}

static int test_cod(void)
{
    CHECK(bt_disc_cod_is_sink(0x240414));    /* audio service, AV loudspeaker */
    CHECK(bt_disc_cod_is_sink(0x000414));    /* loudspeaker without service bits */
    CHECK(bt_disc_cod_is_sink(0x000418));    /* headphones */
    CHECK(bt_disc_cod_is_sink(0x000420));    /* car audio */
    CHECK(bt_disc_cod_is_sink(0x040400));    /* rendering service, AV uncategorised */
    CHECK(!bt_disc_cod_is_sink(0x000410));   /* microphone */
    CHECK(!bt_disc_cod_is_sink(0x5a020c));   /* phone */
    CHECK(!bt_disc_cod_is_sink(0x3c010c));   /* computer */
    CHECK(!bt_disc_cod_is_sink(0x240104));   /* audio bit, but a computer */
    CHECK(!bt_disc_cod_is_sink(0));
    return result("cod");
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(void);
    } tests[] = {
        { "dedup", test_dedup }, { "overflow", test_overflow }, { "names", test_names },
        { "states", test_states }, { "cod", test_cod },
    };
    if (argc != 2) {
        fprintf(stderr, "usage: %s TEST\n", argv[0]);
        return 2;
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(argv[1], tests[i].name) == 0) {
            return tests[i].fn();
        }
    }
    fprintf(stderr, "unknown test %s\n", argv[1]);
    return 2;
}
