/*
 * Host test of the word-wise WebSocket unmasking (ss_ws_unmask.h): equal to
 * the byte-wise rule of RFC 6455 for every start alignment, key offset and
 * length up to a few words past the alignment, and for a long payload.
 */

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "ss_ws_unmask.h"

static void reference(uint8_t *p, size_t n, const uint8_t key[4], size_t offset)
{
    for (size_t i = 0; i < n; i++) {
        p[i] ^= key[(i + offset) % 4];
    }
}

static uint8_t s_a[4096 + 8] __attribute__((aligned(4)));
static uint8_t s_b[4096 + 8] __attribute__((aligned(4)));

static void fill(size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_a[i] = s_b[i] = (uint8_t)(i * 37u + 11u);
    }
}

static void test_all_shapes(void)
{
    static const uint8_t key[4] = { 0x3c, 0xa5, 0x0f, 0xd2 };
    for (size_t align = 0; align < 4; align++) {
        for (size_t offset = 0; offset < 8; offset++) {
            for (size_t n = 0; n <= 23; n++) {
                fill(align + n + 4);
                reference(s_a + align, n, key, offset);
                ss_ws_unmask(s_b + align, n, key, offset);
                CHECK(memcmp(s_a, s_b, align + n + 4) == 0);
            }
        }
    }
}

static void test_long(void)
{
    static const uint8_t key[4] = { 0x01, 0x80, 0xff, 0x7e };
    for (size_t align = 0; align < 4; align++) {
        fill(4096 + 8);
        reference(s_a + align, 4096 + 3 - align, key, 0);
        ss_ws_unmask(s_b + align, 4096 + 3 - align, key, 0);
        CHECK(memcmp(s_a, s_b, sizeof(s_a)) == 0);
    }
}

int main(int argc, char *argv[])
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <test>\n", argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "all_shapes") == 0) {
        test_all_shapes();
    } else if (strcmp(argv[1], "long") == 0) {
        test_long();
    } else {
        fprintf(stderr, "unknown test %s\n", argv[1]);
        return 2;
    }
    return check_result(argv[1]);
}
