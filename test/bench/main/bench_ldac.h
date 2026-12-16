/*
 * LDAC cases of the encoder benchmark; see bench_ldac.c.
 */
#ifndef BENCH_LDAC_H
#define BENCH_LDAC_H

#include <stdint.h>

#ifndef BENCH_PAD_OCTETS
#define BENCH_PAD_OCTETS 0
#endif

/* Runs every LDAC case once; phase names the RESULT lines. */
void bench_ldac_run_phase(const char *phase);

/* Logs where the encoder and the pad (BENCH_PAD) were placed. */
void bench_ldac_print_info(void);

#if BENCH_PAD_OCTETS > 0
/* Unused code and read-only data that shift what is linked after them (bench_pad.c, built into freeaptx). */
void bench_pad_text(void);
extern const uint8_t bench_pad_rodata[BENCH_PAD_OCTETS];
#endif

#endif /* BENCH_LDAC_H */
