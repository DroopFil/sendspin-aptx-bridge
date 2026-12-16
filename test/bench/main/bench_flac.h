/*
 * FLAC decoding cases of the benchmark, and the decoder load of the
 * combined cases; see bench_flac.cpp.
 */
#ifndef BENCH_FLAC_H
#define BENCH_FLAC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* BENCH_FLAC_STREAM build: the streaming decoder against the library. */
void bench_flac_stream_matrix(void);

/* Runs every FLAC decoding case once; phase names the RESULT lines. */
void bench_flac_run_phase(const char *phase);

/*
 * Decoder load: encodes a stream at rate_hz (blocks of 150 ms) and decodes
 * it on core 1 below the encoder's priority at the pace of the audio until
 * bench_flac_load_stop(). Returns once decoding starts; false if it cannot.
 */
bool bench_flac_load_start(uint32_t rate_hz);

/* Stops the load; longest block decode (us) and blocks decoded. */
void bench_flac_load_stop(uint32_t *worst_us, uint32_t *blocks);

#ifdef __cplusplus
}
#endif

#endif /* BENCH_FLAC_H */
