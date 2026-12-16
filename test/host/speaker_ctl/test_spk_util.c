/*
 * Host tests for components/speaker_ctl/spk_util.c: hex output and the
 * console's UUID input. The UUIDs are invented. Usage: test_spk_util <test name>.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "spk_util.h"

static void test_hex(void)
{
    static const uint8_t d[] = { 0x09, 0xFF, 0x00, 0xA5 };
    char out[32];
    CHECK_EQ(spk_hex(d, sizeof(d), out, sizeof(out)), 4);
    CHECK(strcmp(out, "09 ff 00 a5") == 0);
    CHECK_EQ(spk_hex(d, sizeof(d), out, 8), 2);
    CHECK(strcmp(out, "09 ff") == 0);
    CHECK_EQ(spk_hex(d, 0, out, sizeof(out)), 0);
    CHECK(strcmp(out, "") == 0);
    CHECK_EQ(spk_hex(d, sizeof(d), out, 0), 0);
}

static void test_parse_uuid(void)
{
    uint8_t u[16];
    static const uint8_t k_test[16] = { 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0x4d, 0xef,
                                        0x81, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef };
    CHECK(spk_parse_uuid("12345678-9abc-4def-8123-456789abcdef", u));
    CHECK(memcmp(u, k_test, 16) == 0);
    CHECK(spk_parse_uuid("123456789ABC4DEF8123456789ABCDEF", u));
    CHECK(memcmp(u, k_test, 16) == 0);
    static const uint8_t k_spp[16] = { 0x00, 0x00, 0x11, 0x01, 0x00, 0x00, 0x10, 0x00,
                                       0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb };
    CHECK(spk_parse_uuid("1101", u));
    CHECK(memcmp(u, k_spp, 16) == 0);
    CHECK(spk_parse_uuid("00001101", u));
    CHECK(memcmp(u, k_spp, 16) == 0);
    CHECK(!spk_parse_uuid("", u));
    CHECK(!spk_parse_uuid("110", u));
    CHECK(!spk_parse_uuid("11011", u));
    CHECK(!spk_parse_uuid("12345678-9abc-4def-8123-456789abcde", u));
    CHECK(!spk_parse_uuid("12345678x9abc-4def-8123-456789abcdef", u));
    CHECK(!spk_parse_uuid("12345678-9abc-4def-8123-456789abcdeg", u));
    CHECK(!spk_parse_uuid("123456789abc4def8123456789abcdef00", u));
    CHECK(!spk_parse_uuid(NULL, u));
}

static const struct {
    const char *name;
    void (*fn)(void);
} s_tests[] = {
    { "hex", test_hex },
    { "parse_uuid", test_parse_uuid },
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
