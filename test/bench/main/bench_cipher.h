/* ChaCha20-Poly1305 cases of the benchmark; see bench_cipher.c. */
#ifndef BENCH_CIPHER_H
#define BENCH_CIPHER_H

#ifdef __cplusplus
extern "C" {
#endif

/* Runs the on-chip self-test and every cipher case once; phase names the
   RESULT lines. */
void bench_cipher_run_phase(const char *phase);

#ifdef __cplusplus
}
#endif

#endif /* BENCH_CIPHER_H */
