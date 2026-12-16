/*
 * Stage profile and library call counts of the AAC encoder, benchmark only
 * (-DBENCH_AAC_PROFILE=ON; bench_aac_prof.c). The library's stage functions
 * and C library calls are wrapped at link time (-Wl,--wrap), so the library
 * sources stay as they are; the wrappers count calls and cycles only between
 * bench_aac_prof_begin() and bench_aac_prof_end(). Times of nested calls are
 * included in the stage that called them; the wrappers' own cost is in
 * every figure, so totals are compared with the image without the profile.
 */
#ifndef BENCH_AAC_PROF_H
#define BENCH_AAC_PROF_H

#include <stdint.h>

void bench_aac_prof_reset(void);
void bench_aac_prof_begin(void);
/* Ends one frame; total_cycles is the frame's encode time. */
void bench_aac_prof_end(uint32_t total_cycles);
/* Prints the PROFILE lines for the case. */
void bench_aac_prof_print(const char *phase, const char *name, unsigned variant, uint32_t frames);

#endif
