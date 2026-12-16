/*
 * BENCH_PAD: a block of never-executed code and one of read-only data of
 * BENCH_PAD_OCTETS octets each, so that a build with another pad size puts
 * the code and tables linked after them at other flash addresses and thus
 * at other positions in the flash cache. Comparing the encoder's figures
 * over a few pad sizes shows how much of them depends on that placement.
 *
 * The benchmark's CMakeLists.txt compiles this file into the freeaptx
 * library, whose read-only data the linker places before the LDAC
 * library's, so the pad moves the encoder's tables. Where the code block
 * lands relative to the encoder's code is up to the linker's section
 * order: bench_ldac_print_info() logs the addresses (which also keeps both
 * blocks in the image) and whether the code block precedes the encoder.
 */
#include <stdint.h>

#if defined(BENCH_PAD_OCTETS) && BENCH_PAD_OCTETS > 0

#define BENCH_STR2(x) #x
#define BENCH_STR(x) BENCH_STR2(x)

__asm__(".section .text.bench_pad_text,\"ax\",@progbits\n"
        ".global bench_pad_text\n"
        ".type bench_pad_text,@function\n"
        ".align 4\n"
        "bench_pad_text:\n"
        ".fill " BENCH_STR(BENCH_PAD_OCTETS) ",1,0\n"
        ".size bench_pad_text," BENCH_STR(BENCH_PAD_OCTETS) "\n"
        ".previous\n");

const uint8_t bench_pad_rodata[BENCH_PAD_OCTETS] = { 1 };

#endif
