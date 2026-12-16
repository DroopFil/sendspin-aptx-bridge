/*
 * AAC cases of the encoder benchmark (-DBENCH_AAC=ON); see bench_aac.c.
 */
#ifndef BENCH_AAC_H
#define BENCH_AAC_H

/* Runs every AAC case once per variant; phase names the RESULT lines. */
void bench_aac_run_phase(const char *phase);

/*
 * The same for the cases named in `cases` (",name,name,"; NULL: all) and
 * the given variants, each on a task of core 1 at `priority`. Returns the
 * runs made. Also used by the bridge application's `bench aac` command.
 */
#include <stdbool.h>
#include <stddef.h>
int bench_aac_run(const char *phase, const char *cases, const unsigned *variants, size_t n_variants,
                  unsigned priority);
/* When set (the bridge application): asked before a case takes internal RAM
 * for the encoder (`more` octets); false refuses the case, so that a
 * benchmark cannot leave Wi-Fi and Bluetooth without internal RAM. */
extern bool (*bench_aac_internal_ok)(size_t more, size_t *free_bytes, size_t *largest);
/* Called before each run (NULL: none), and with name NULL after the last. */
extern void (*bench_aac_on_run)(const char *name, unsigned variant);
/* Name of case i, NULL past the last. */
const char *bench_aac_case_name(size_t i);

/* Logs where the encoder lies and its class sizes. */
void bench_aac_print_info(void);

#endif /* BENCH_AAC_H */
