/*
 * Host tests of the automatic audio buffer size (ss_buf_auto.h).
 */

#include <string.h>

#include "check.h"
#include "ss_buf_auto.h"

/* Up to 48 kHz the library's default serves. */
static void test_base_rates(void)
{
    CHECK_EQ(ss_buf_auto_kb(44100, 0), 0);
    CHECK_EQ(ss_buf_auto_kb(48000, 0), 0);
    CHECK_EQ(ss_buf_auto_kb(48000, 1), 0);
}

/* Above it the largest buffer first, then one step down per failed start. */
static void test_high_rates(void)
{
    CHECK_EQ(ss_buf_auto_kb(88200, 0), 2048);
    CHECK_EQ(ss_buf_auto_kb(96000, 0), 2048);
    CHECK_EQ(ss_buf_auto_kb(96000, 1), 1536);
}

/* After the last step the library's default, however many starts failed. */
static void test_steps_end(void)
{
    CHECK_EQ(ss_buf_auto_kb(96000, SS_BUF_AUTO_STEPS), 0);
    CHECK_EQ(ss_buf_auto_kb(96000, 100), 0);
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (strcmp(t, "base_rates") == 0) {
        test_base_rates();
    } else if (strcmp(t, "high_rates") == 0) {
        test_high_rates();
    } else if (strcmp(t, "steps_end") == 0) {
        test_steps_end();
    } else {
        return 2;
    }
    return check_result(t);
}
